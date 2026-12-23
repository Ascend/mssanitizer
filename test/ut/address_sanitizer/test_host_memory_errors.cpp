/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of the Mulan PSL v2.
 * You may obtain a copy of Mulan PSL v2 at:
 *
 *          http://license.coscl.org.cn/MulanPSL2
 *
 * THIS SOFTWARE IS PROVIDED ON AN "AS IS" BASIS, WITHOUT WARRANTIES OF ANY KIND,
 * EITHER EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO NON-INFRINGEMENT,
 * MERCHANTABILITY OR FIT FOR A PARTICULAR PURPOSE.
 * See the Mulan PSL v2 for more details.
 * ------------------------------------------------------------------------- */

#include <gtest/gtest.h>
#include <algorithm>

#include "address_sanitizer.h"

using namespace Sanitizer;

namespace {

SanitizerRecord HostRecord(MemOpType type, const std::string &backtrace, uint64_t serialNo)
{
    SanitizerRecord record{};
    record.version = RecordVersion::MEMORY_RECORD;
    auto &memory = record.payload.memoryRecord;
    memory.type = type;
    memory.serialNo = serialNo;
    memory.moduleId = -1;
    memory.dstAddr = 0x1000;
    memory.dstSpace = AddressSpace::GM;
    memory.memSize = 32;
    memory.infoSrc = MemInfoSrc::ACL;
    memory.backtrace = backtrace.c_str();
    return record;
}

std::shared_ptr<SanitizerBase> HostErrorChecker(Config const &config, std::string &output)
{
    auto sanitizer = SanitizerFactory::GetInstance().Create(ToolType::MEMCHECK);
    DeviceInfoSummary device{};
    device.device = DeviceType::ASCEND_910B1;
    if (!sanitizer->SetDeviceInfo(device, config)) {
        ADD_FAILURE() << "Failed to initialize host error checker";
    }
    sanitizer->RegisterNotifyFunc([&output](LogLv const &, SanitizerBase::MSG_GEN &&message) {
        output += message().message;
    });
    return sanitizer;
}

} // namespace

TEST(HostMemoryErrors, illegal_read_write_and_free_expect_captured_call_site)
{
    for (auto type : {MemOpType::LOAD, MemOpType::STORE, MemOpType::FREE}) {
        Config config{};
        config.memCheck = true;
        std::string output;
        auto sanitizer = HostErrorChecker(config, output);
        const std::string stack = "/tmp/app(TriggerError+0x10) [0x1234]";
        EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(HostRecord(type, stack, 7)));
        sanitizer->Exit();
        EXPECT_NE(output.find("host backtrace (serialNo:7)"), std::string::npos);
        EXPECT_NE(output.find("TriggerError[+0x10]"), std::string::npos);
    }
}

TEST(HostMemoryErrors, leak_at_exit_expect_owned_allocation_stack)
{
    Config config{};
    config.memCheck = true;
    config.leakCheck = true;
    std::string output;
    auto sanitizer = HostErrorChecker(config, output);
    std::string stack = "/tmp/app(AllocateLeak+0x10) [0x1234]";
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(HostRecord(MemOpType::MALLOC, stack, 7)));
    std::fill(stack.begin(), stack.end(), 'x');
    sanitizer->Exit();
    EXPECT_NE(output.find("allocated in host backtrace (serialNo:7)"), std::string::npos);
    EXPECT_NE(output.find("AllocateLeak[+0x10]"), std::string::npos);
}

TEST(HostMemoryErrors, unused_memory_at_free_expect_allocation_stack_and_serial_number)
{
    Config config{};
    config.memCheck = true;
    config.checkUnusedMemory = true;
    std::string output;
    auto sanitizer = HostErrorChecker(config, output);
    std::string allocation = "/tmp/app(AllocateUnused+0x10) [0x1234]";
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(HostRecord(MemOpType::MALLOC, allocation, 7)));
    std::fill(allocation.begin(), allocation.end(), 'x');
    const std::string release = "/tmp/app(ReleaseUnused+0x10) [0x2345]";
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(HostRecord(MemOpType::FREE, release, 8)));
    sanitizer->Exit();
    EXPECT_NE(output.find("Unused memory of 32 byte(s)"), std::string::npos);
    EXPECT_NE(output.find("host backtrace (serialNo:7)"), std::string::npos);
    EXPECT_NE(output.find("AllocateUnused[+0x10]"), std::string::npos);
    EXPECT_EQ(output.find("ReleaseUnused"), std::string::npos);
}

TEST(HostMemoryErrors, unused_mstx_region_at_free_expect_region_size_and_allocation_stack)
{
    Config config{};
    config.memCheck = true;
    config.checkUnusedMemory = true;
    std::string output;
    auto sanitizer = HostErrorChecker(config, output);
    const std::string backingStack = "/tmp/app(AllocateBacking+0x10) [0x1234]";
    auto backing = HostRecord(MemOpType::MALLOC, backingStack, 1);
    auto &backingMemory = backing.payload.memoryRecord;
    backingMemory.memSize = 128;
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(backing));

    auto heap = backing;
    heap.payload.memoryRecord.infoSrc = MemInfoSrc::MSTX_HEAP;
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(heap));

    const std::string regionStack = "/tmp/app(AllocateRegion+0x10) [0x2345]";
    auto region = HostRecord(MemOpType::MALLOC, regionStack, 7);
    auto &memory = region.payload.memoryRecord;
    memory.infoSrc = MemInfoSrc::MSTX_REGION;
    memory.rootAddr = backingMemory.dstAddr;
    memory.dstAddr = backingMemory.dstAddr + 32;
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(region));

    memory.type = MemOpType::FREE;
    memory.serialNo = 8;
    memory.backtrace = nullptr;
    EXPECT_FALSE(sanitizer->CheckRecordBeforeProcess(region));
    EXPECT_NE(output.find("Unused memory of 32 byte(s)"), std::string::npos);
    EXPECT_NE(output.find("host backtrace (serialNo:7)"), std::string::npos);
    EXPECT_NE(output.find("AllocateRegion[+0x10]"), std::string::npos);
    EXPECT_EQ(output.find("AllocateBacking"), std::string::npos);
    sanitizer->Exit();
}

TEST(HostMemoryErrors, repeated_allocations_expect_shared_owned_stack)
{
    HeapBlockManager heap;
    std::string allocation = "/tmp/app(Allocate+0x10) [0x1234]";
    auto record = HostRecord(MemOpType::MALLOC, allocation, 7);
    auto &memory = record.payload.memoryRecord;
    ASSERT_TRUE(heap.AddHeapBlock(memory));
    memory.dstAddr += 32;
    ASSERT_TRUE(heap.AddHeapBlock(memory));
    std::fill(allocation.begin(), allocation.end(), 'x');

    const auto &blocks = heap.GetHeapBlocks();
    const auto &first = blocks.at(0x1000);
    const auto &second = blocks.at(0x1020);
    ASSERT_NE(first.backtrace, nullptr);
    EXPECT_EQ(first.backtrace, second.backtrace);
    EXPECT_EQ(second.GetBacktrace(), "/tmp/app(Allocate+0x10) [0x1234]");
}
