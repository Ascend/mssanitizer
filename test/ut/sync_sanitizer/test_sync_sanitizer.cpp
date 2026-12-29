/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2025 Huawei Technologies Co.,Ltd.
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
#include <any>
#include <mutex>
#include <tuple>
#include "sanitizer_base.h"
#include "record_pre_process.h"
#define private public
#include "sync_sanitizer.h"
#undef private

namespace {
using namespace Sanitizer;

auto g_fillSyncRecord = [](SanitizerRecord& record, uint16_t coreId = 0U, RecordType type = RecordType::SET_FLAG,
    PipeType srcPipe = PipeType::PIPE_V, PipeType dstPipe = PipeType::PIPE_MTE1, EventID eventId = EventID::EVENT_ID0) {
    record.version = RecordVersion::KERNEL_RECORD;
    record.payload.kernelRecord.recordType = type;
    auto& syncRecord = record.payload.kernelRecord.payload.syncRecord;
    syncRecord.location.blockId = coreId;
    syncRecord.src = srcPipe;
    syncRecord.dst = dstPipe;
    syncRecord.eventID = static_cast<uint64_t>(eventId);
};

TEST(SyncSanitizer, unpaired_set_flag_instruction_expect_return_synccheck_detection)
{
    Config config {};
    config.syncCheck = true;
    DeviceInfoSummary deviceInfoSummary {};
    deviceInfoSummary.device = DeviceType::ASCEND_910B1;
    auto syncSan = SanitizerFactory::GetInstance().Create(ToolType::SYNCCHECK);
    ASSERT_FALSE(syncSan->SetDeviceInfo(deviceInfoSummary, config));

    SanitizerRecord record {};
    g_fillSyncRecord(record);
    std::vector<SanEvent> events {};
    RecordPreProcess::GetInstance().Process(record, events);
    std::string msg {};
    syncSan->RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    ASSERT_TRUE(syncSan->CheckRecordBeforeProcess(record));

    SanEvent event {};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan->Do(record, events);
    ASSERT_TRUE(msg.find("Unpaired set_flag instructions detected") != std::string::npos);
}

TEST(SyncSanitizer, unpaired_set_flag_instructions_on_different_blocks_expect_all_blocks)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 2U);
    RecordPreProcess::GetInstance().Process(record, events);
    ASSERT_EQ(events.size(), 3U);

    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    ASSERT_EQ(syncSan.syncEvents_.size(), 3U);
    ASSERT_TRUE(msg.find("in block aiv(0) on device 0") != std::string::npos);
    ASSERT_TRUE(msg.find("in block aiv(1) on device 0") != std::string::npos);
    ASSERT_TRUE(msg.find("in block aiv(2) on device 0") != std::string::npos);
}

TEST(SyncSanitizer, unpaired_set_flag_instructions_on_different_blocks_expect_specified_block)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 2U);
    RecordPreProcess::GetInstance().Process(record, events);
    ASSERT_EQ(events.size(), 3U);

    SyncSanitizer syncSan {};
    syncSan.checkBlockId_ = 1U;
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    ASSERT_EQ(syncSan.syncEvents_.size(), 1U);
    ASSERT_TRUE(msg.find("in block aiv(0) on device 0") == std::string::npos);
    ASSERT_TRUE(msg.find("in block aiv(1) on device 0") != std::string::npos);
    ASSERT_TRUE(msg.find("in block aiv(2) on device 0") == std::string::npos);
}

TEST(SyncSanitizer, multi_instructions_with_no_paired_flag)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_V, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID1);
    RecordPreProcess::GetInstance().Process(record, events);

    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    ASSERT_EQ(syncSan.syncEvents_.size(), 4U);
    ASSERT_TRUE(msg.find("from PIPE_V to PIPE_MTE1") != std::string::npos);
    ASSERT_TRUE(msg.find("in block aiv(0) on device 0") != std::string::npos);
}

TEST(SyncSanitizer, multi_instructions_with_one_paired_flag)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_V, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);

    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    ASSERT_EQ(syncSan.syncEvents_.size(), 2U);
    ASSERT_TRUE(msg.find("Unpaired set_flag instructions detected") == std::string::npos);
}

void syncSanitizerTestClear(std::vector<SanEvent> &events, SyncSanitizer &syncSan, std::string &msg)
{
    events.clear();
    syncSan.syncEvents_.clear();
    syncSan.pipeRedundancyEvents_.clear();
    syncSan.redundancyInfo_.clear();
    msg = "";
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_instruction_expect_return_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 2U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 2U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_continuous_set_flag_wait_flag_instruction_expect_return_multiple_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 4U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 4U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_with_pipe_barrier_instruction_expect_return_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::PIPE_BARRIER);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 2U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::PIPE_BARRIER);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 2U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") != std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_with_sync_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_V);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_V);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_with_mem_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1);
    RecordPreProcess::GetInstance().Process(record, events);

    KernelRecord loadStoreRecord{};
    loadStoreRecord.recordType = RecordType::DMA_MOV_CONV_RELU;
    loadStoreRecord.payload.dmaMovConvReluRecord.dst = 0xaa;
    loadStoreRecord.payload.dmaMovConvReluRecord.src = 0x55;
    loadStoreRecord.payload.dmaMovConvReluRecord.nBurst = 100;
    loadStoreRecord.payload.dmaMovConvReluRecord.lenBurst = 8;
    loadStoreRecord.payload.dmaMovConvReluRecord.srcStride = 8;
    loadStoreRecord.payload.dmaMovConvReluRecord.dstStride = 8;
    loadStoreRecord.payload.dmaMovConvReluRecord.location.blockId = 7;
    loadStoreRecord.payload.dmaMovConvReluRecord.crMode = ConvRelu::CRMODE_NONE;
    loadStoreRecord.payload.dmaMovConvReluRecord.srcMemType = MemType::L0C;
    loadStoreRecord.payload.dmaMovConvReluRecord.dstMemType = MemType::UB;
    loadStoreRecord.payload.dmaMovConvReluRecord.srcDataType = DataType::DATA_B16;
    loadStoreRecord.payload.dmaMovConvReluRecord.dstDataType = DataType::DATA_B16;
    SanitizerRecord sanitizerRecord;
    sanitizerRecord.version = RecordVersion::KERNEL_RECORD;
    sanitizerRecord.payload.kernelRecord = loadStoreRecord;

    RecordPreProcess::GetInstance().Process(sanitizerRecord, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 0U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_V);
    RecordPreProcess::GetInstance().Process(record, events);
    RecordPreProcess::GetInstance().Process(sanitizerRecord, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 0U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_dst_pipe_diff_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE2);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE2);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 2U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_src_pipe_diff_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 2U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_src_pipe_diff_dst_pipe_diff_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE3);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 2U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE3);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 2U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_blockid_diff_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 1U, RecordType::WAIT_FLAG);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

TEST(SyncSanitizer, redundancy_set_flag_wait_flag_eventid_diff_instruction_expect_no_synccheck_detection)
{
    SanitizerRecord record {};
    std::vector<SanEvent> events {};
    SyncSanitizer syncSan {};
    std::string msg {};
    syncSan.RegisterNotifyFunc([&msg](LogLv const&, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
    SanEvent event {};

    // set_flag
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID1);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant set_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);

    // wait_flag
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID1);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);

    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    events.emplace_back(event);
    syncSan.Do(record, events);
    std::cout << msg << std::endl;

    ASSERT_EQ(syncSan.pipeRedundancyEvents_.size(), 1U);
    ASSERT_EQ(syncSan.redundancyInfo_.size(), 0U);

    ASSERT_TRUE(msg.find("Redundant wait_flag instructions detected") == std::string::npos);
    syncSanitizerTestClear(events, syncSan, msg);
}

void InitSyncSanForStuckTest(SyncSanitizer &syncSan, std::string &msg, uint32_t blockDim = 1U) {
    syncSan.deviceType_ = DeviceType::ASCEND_910B1;
    KernelSummary ks{};
    ks.kernelType = KernelType::AIVEC;
    ks.blockDim = blockDim;
    syncSan.Init(ks);
    syncSan.RegisterNotifyFunc([&msg](LogLv const &, SanitizerBase::MSG_GEN &&gen) { msg += gen().message; });
}

TEST(PipeLine, partial_progress_retries_the_head_even_without_a_pop) {
    EventContainer queues;
    queues.Init(1);
    SanEvent event{};
    event.type = EventType::MEM_EVENT;
    queues.Push(event, PipeType::PIPE_M, 0);
    PipeLine pipeline(queues);
    unsigned attempts = 0;
    pipeline.RegisterEventFunc([&attempts](const SanEvent &) {
        return ++attempts == 1 ? ReturnType::PROCESS_PARTIAL : ReturnType::PROCESS_OK;
    });
    pipeline.Run();
    EXPECT_EQ(attempts, 2U);
    EXPECT_TRUE(queues.IsEmpty());
}

TEST(SyncSanitizer, unit_flag_replay_blocks_following_instructions_until_all_blocks_complete) {
    const auto m = PipeType::PIPE_M;
    const auto fix = PipeType::PIPE_FIX;
    const auto set = UNIT_FLAG_WAIT_AND_FLIP;
    const auto keep = UNIT_FLAG_WAIT;
    auto access = [](PipeType pipe, uint64_t serial, uint8_t mode, uint64_t addr, uint32_t blocks) {
        SanEvent event{};
        event.type = EventType::MEM_EVENT;
        event.loc.blockType = BlockType::AICUBE;
        event.pipe = pipe;
        event.serialNo = serial;
        auto &op = event.eventInfo.memInfo;
        op.memType = MemType::L0C;
        op.opType = pipe == PipeType::PIPE_M ? AccessType::MEMCPY_BLOCKS : AccessType::READ;
        op.addr = addr;
        op.blockSize = 512;
        op.blockNum = blocks;
        op.blockStride = op.repeatTimes = 1;
        op.l0cUnitFlag = mode;
        return event;
    };
    auto run = [](std::vector<SanEvent> events, uint64_t stuckSerial, const char *name) {
        SyncSanitizer sync;
        std::string message;
        InitSyncSanForStuckTest(sync, message);
        SanEvent finish{};
        finish.type = EventType::SANITIZER_CONTROL_EVENT;
        finish.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
        events.push_back(finish);
        SanitizerRecord record{};
        record.version = RecordVersion::KERNEL_RECORD;
        sync.Do(record, events);
        if (stuckSerial == 0) {
            EXPECT_TRUE(sync.stuckEvents_.empty()) << message;
        } else {
            ASSERT_EQ(sync.stuckEvents_.size(), 1U) << message;
            EXPECT_EQ(sync.stuckEvents_.front().serialNo, stuckSerial);
            EXPECT_NE(message.find(name), std::string::npos);
        }
    };
    SanEvent reset{};
    reset.type = EventType::REGISTER_EVENT;
    reset.loc.blockType = BlockType::AICUBE;
    reset.serialNo = 2;
    reset.eventInfo.regInfo.regType = RegisterType::FPC;
    reset.eventInfo.regInfo.regPayLoad.regVal = FPC_UNIT_FLAG_RESET;
    run({access(m, 1, set, 0, 1), reset, access(m, 3, keep, 0, 1)}, 0, "");
    run({access(m, 1, set, 0, 1), reset, access(fix, 3, keep, 0, 1)}, 3, "UNIT_FLAG_FIX_WAIT_1");
    run({access(fix, 1, set, 0, 1), access(m, 2, set, 0, 2)}, 0, "");
    run({access(m, 1, set, 0, 2), access(fix, 2, keep, 0, 1), access(m, 3, keep, 0, 2)}, 3, "UNIT_FLAG_M_WAIT_0");
    run({access(fix, 1, keep, 0, 1)}, 1, "UNIT_FLAG_FIX_WAIT_1");
    // 只发布了半个分形，FIX 仍需等待另一半。
    run({access(m, 1, set, 0, 1), access(fix, 2, set, 0, 1)}, 2, "UNIT_FLAG_FIX_WAIT_1");
    // 分形 1 初始已发布。M 写分形 0 后等待分形 1，FIX 归还两个分形，M 重试时只写分形 1。
    run({access(m, 1, set, 1024, 2), access(m, 2, set, 0, 4), access(fix, 3, set, 0, 3), access(m, 4, keep, 0, 2),
            access(fix, 5, keep, 1024, 1)},
        0, "");
    // FIX 只归还分形 0。后续 M 不能越过序号 2，即使它自身已满足条件。
    run({access(m, 1, set, 1024, 2), access(m, 2, set, 0, 4), access(fix, 3, set, 0, 1), access(m, 4, keep, 0, 2)}, 2,
        "UNIT_FLAG_M_WAIT_0");
}

// 填充 MSTX 跨核 set/wait 上报记录（按 interfaceType 选择对应的 union 成员）
auto g_fillMstxCrossCoreFlagRecord = [](SanitizerRecord &record, uint32_t coreId, InterfaceType type, int32_t eventId,
                                         int32_t peerCoreId, bool pipeBarrierAll = false) {
    record.version = RecordVersion::KERNEL_RECORD;
    record.payload.kernelRecord.recordType = RecordType::MSTX_STUB;
    auto &mstxRecord = record.payload.kernelRecord.payload.mstxRecord;
    mstxRecord.interfaceType = type;
    mstxRecord.bufferLens = sizeof(MstxCrossCoreWaitFlag);
    mstxRecord.location.blockId = coreId;
    mstxRecord.error = false;
    if (type == InterfaceType::MSTX_CROSS_CORE_SET_FLAG) {
        auto &flag = mstxRecord.interface.mstxCrossCoreSetFlag;
        flag.eventId = eventId;
        flag.peerCoreId = peerCoreId;
        flag.pipeBarrierAll = pipeBarrierAll;
    } else {
        auto &flag = mstxRecord.interface.mstxCrossCoreWaitFlag;
        flag.eventId = eventId;
        flag.peerCoreId = peerCoreId;
        flag.pipeBarrierAll = pipeBarrierAll;
    }
};

void PushKernelFinish(std::vector<SanEvent> &events, bool recordIncomplete = false) {
    SanEvent e{};
    e.type = EventType::SANITIZER_CONTROL_EVENT;
    e.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    e.eventInfo.sanitizerControlInfo.recordIncomplete = recordIncomplete;
    events.emplace_back(e);
}

TEST(SyncSanitizer, stuck_set_wait_pairing_expect_no_stuck_err) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_TRUE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") == std::string::npos);
}

TEST(SyncSanitizer, stuck_wait_flag_without_set_flag_expect_stuck_err) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_FALSE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") != std::string::npos);
}

TEST(SyncSanitizer, stuck_multiple_wait_flags_some_unpaired_expect_stuck_err) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    // SET + WAIT 配对成功
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    // 无配对 SET 的 WAIT → 卡死
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE3, EventID::EVENT_ID1);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_FALSE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") != std::string::npos);
}

TEST(SyncSanitizer, stuck_wait_before_its_set_in_same_core_expect_no_stuck_err) {
    // 同一核内 wait 排在它的 set 之前：多流水并行时属于正常形态（WAIT 只阻塞目的 PIPE，
    // 生产者 PIPE 会继续推进并置位）。回放必须把事件从 PIPE_S 迁移到各自 PIPE 再并发推进，
    // 否则该 SET 永远无法被消费 → 误报卡死。
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    // MTE2 先等待 MTE3 置位
    g_fillSyncRecord(record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE3, PipeType::PIPE_MTE2, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    // MTE3 稍后才 set（同一个 eventId/pipe 对）
    g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_MTE3, PipeType::PIPE_MTE2, EventID::EVENT_ID0);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_TRUE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") == std::string::npos);
}

// 场景：MSTX 跨核软同步上报（peerCoreId = -1 表示“不限制对端核”），生产者核与消费者核不同。
// 预期：不出现卡死误报。
TEST(SyncSanitizer, stuck_mstx_cross_core_wait_with_unspecified_peer_core_expect_no_stuck_err) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg, 2U);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    // 核 0 上报 set
    g_fillMstxCrossCoreFlagRecord(record, 0U, InterfaceType::MSTX_CROSS_CORE_SET_FLAG, 42, -1);
    RecordPreProcess::GetInstance().Process(record, events);
    // 核 1 上报 wait
    g_fillMstxCrossCoreFlagRecord(record, 1U, InterfaceType::MSTX_CROSS_CORE_WAIT_FLAG, 42, -1);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_TRUE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") == std::string::npos);
}

// 反向用例：确实没有 set 时必须仍然报卡死，避免修复把“误报”变成“漏报”。
TEST(SyncSanitizer, stuck_mstx_cross_core_wait_with_unspecified_peer_core_without_set_expect_stuck_err) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg, 1U);

    SanitizerRecord record{};
    std::vector<SanEvent> events;
    g_fillMstxCrossCoreFlagRecord(record, 0U, InterfaceType::MSTX_CROSS_CORE_WAIT_FLAG, 42, -1);
    RecordPreProcess::GetInstance().Process(record, events);
    PushKernelFinish(events);

    syncSan.Do(record, events);

    ASSERT_FALSE(syncSan.stuckEvents_.empty());
    ASSERT_TRUE(msg.find("kernel locked up") != std::string::npos);
}

// 记录截断时抑制卡死/配对/冗余结论，完整记录时保持检出
TEST(SyncSanitizer, record_incomplete_controls_stuck_pairing_and_redundancy_diagnostics) {
    for (bool incomplete : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "incomplete=" << incomplete);
        SyncSanitizer syncSan{};
        std::string msg{};
        InitSyncSanForStuckTest(syncSan, msg, 2U);
        syncSan.checkBlockId_ = 0;

        SanitizerRecord record{};
        std::vector<SanEvent> events;
        // 重复 set 触发冗余与未配对检查，缺失配对 set 的 wait 触发卡死回放
        g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
        RecordPreProcess::GetInstance().Process(record, events);
        g_fillSyncRecord(record, 0U, RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE1, EventID::EVENT_ID0);
        RecordPreProcess::GetInstance().Process(record, events);
        g_fillSyncRecord(
            record, 0U, RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE3, EventID::EVENT_ID1);
        RecordPreProcess::GetInstance().Process(record, events);
        PushKernelFinish(events, incomplete);

        syncSan.Do(record, events);

        EXPECT_EQ(syncSan.recordIncomplete_, incomplete);
        EXPECT_EQ(msg.find("kernel locked up") == std::string::npos, incomplete);
        EXPECT_EQ(msg.find("Unpaired set_flag instructions detected") == std::string::npos, incomplete);
        EXPECT_EQ(msg.find("Redundant set_flag instructions detected") == std::string::npos, incomplete);
    }
}

// 记录截断时抑制 online sync_threads 上报，且切到下一个 kernel 时清理缓存
TEST(SyncSanitizer, truncated_record_finish_suppresses_sync_threads_report_and_clears_on_next_kernel) {
    SyncSanitizer syncSan{};
    std::string msg{};
    InitSyncSanForStuckTest(syncSan, msg, 2U);
    KernelErrorDesc desc{};
    desc.errorType = KernelErrorType::THREADS_ASYNC_IN_BLOCK;
    desc.location.blockId = 0;
    desc.payload.syncDesc.syncLocation.pc = 0x100;
    KernelErrorRecord errRecord{};
    errRecord.kernelErrorDesc = &desc;
    errRecord.errorNum = 1;
    syncSan.ParseOnlineError(errRecord, BlockType::AIVEC, 1);
    ASSERT_EQ(syncSan.syncThreadsInfo_.size(), 1U);
    SanitizerRecord record{};
    std::vector<SanEvent> events;
    PushKernelFinish(events, true);
    syncSan.Do(record, events);
    EXPECT_TRUE(syncSan.recordIncomplete_);
    EXPECT_TRUE(msg.empty());
    KernelSummary next{};
    next.kernelType = KernelType::AIVEC;
    next.blockDim = 1;
    ASSERT_TRUE(syncSan.SetKernelInfo(next));
    EXPECT_TRUE(syncSan.syncThreadsInfo_.empty());
}

// 覆盖 SetKernelInfo：AICPU 类型 / blockDim 超限 → false；正常 → true
TEST(SyncSanitizer, SetKernelInfo_AllPaths_expect_correct)
{
    auto check = [](KernelType type, uint32_t dim) {
        SyncSanitizer syncSan{};
        KernelSummary kernelInfo{};
        kernelInfo.kernelType = type;
        kernelInfo.blockDim = dim;
        return syncSan.SetKernelInfo(kernelInfo);
    };
    EXPECT_FALSE(check(KernelType::AICPU, 1));
    EXPECT_FALSE(check(KernelType::AICUBE, MAX_BLOCKDIM_NUMS));
    EXPECT_TRUE(check(KernelType::AICUBE, 1));
}

// 覆盖 CheckRecordBeforeProcess：非 KERNEL_RECORD → false；KERNEL_RECORD → true
TEST(SyncSanitizer, CheckRecordBeforeProcess_AllPaths_expect_correct)
{
    SyncSanitizer syncSan{};
    SanitizerRecord memRec{};
    memRec.version = RecordVersion::MEMORY_RECORD;
    EXPECT_FALSE(syncSan.CheckRecordBeforeProcess(memRec));
    SanitizerRecord kernelRec{};
    kernelRec.version = RecordVersion::KERNEL_RECORD;
    EXPECT_TRUE(syncSan.CheckRecordBeforeProcess(kernelRec));
}

// 覆盖 ParseOnlineError：null desc / SYNC_THREADS_RECORD_LOSS → 空；
// THREADS_ASYNC_IN_BLOCK → 新增；多种混合 → 仅保留 async
TEST(SyncSanitizer, ParseOnlineError_AllPaths_expect_correct)
{
    {
        SyncSanitizer syncSan{};
        KernelErrorRecord r{};
        r.kernelErrorDesc = nullptr;
        r.errorNum = 1;
        syncSan.ParseOnlineError(r, BlockType::AIVEC, 1);
        EXPECT_TRUE(syncSan.syncThreadsInfo_.empty());
    }
    {
        SyncSanitizer syncSan{};
        KernelErrorDesc desc{};
        desc.errorType = KernelErrorType::SYNC_THREADS_RECORD_LOSS;
        KernelErrorRecord r{};
        r.kernelErrorDesc = &desc;
        r.errorNum = 1;
        syncSan.ParseOnlineError(r, BlockType::AIVEC, 1);
        EXPECT_TRUE(syncSan.syncThreadsInfo_.empty());
    }
    {
        SyncSanitizer syncSan{};
        KernelErrorDesc desc{};
        desc.errorType = KernelErrorType::THREADS_ASYNC_IN_BLOCK;
        desc.location.blockId = 2;
        desc.payload.syncDesc.syncLocation.pc = 0x100;
        KernelErrorRecord r{};
        r.kernelErrorDesc = &desc;
        r.errorNum = 1;
        syncSan.ParseOnlineError(r, BlockType::AIVEC, 5);
        ASSERT_EQ(syncSan.syncThreadsInfo_.size(), 1U);
        EXPECT_EQ(syncSan.syncThreadsInfo_[0].coreId, 2U);
        EXPECT_TRUE(syncSan.syncThreadsInfo_[0].isSimt);
    }
    {
        SyncSanitizer syncSan{};
        KernelErrorDesc descs[3]{};
        descs[0].errorType = KernelErrorType::ILLEGAL_ADDR_WRITE;
        descs[1].errorType = KernelErrorType::THREADS_ASYNC_IN_BLOCK;
        descs[1].location.blockId = 1;
        descs[2].errorType = KernelErrorType::THREAD_RW_RACE;
        KernelErrorRecord r{};
        r.kernelErrorDesc = descs;
        r.errorNum = 3;
        syncSan.ParseOnlineError(r, BlockType::AIVEC, 1);
        EXPECT_EQ(syncSan.syncThreadsInfo_.size(), 1U);
    }
}

// 测试 DoRedundancyCheck：PIPE_BARRIER 直接返回；非 SYNC_EVENT 清除对应 pipe
TEST(SyncSanitizer, DoRedundancyCheck_PipeBarrierAndNonSync_expect_correct)
{
    SyncSanitizer syncSan{};
    KernelSummary kernelInfo{};
    kernelInfo.kernelType = KernelType::AICUBE;
    kernelInfo.blockDim = 1;
    syncSan.SetKernelInfo(kernelInfo);

    SanEvent barrierEvent{};
    barrierEvent.type = EventType::SYNC_EVENT;
    barrierEvent.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;
    barrierEvent.eventInfo.syncInfo.srcPipe = PipeType::PIPE_V;
    barrierEvent.eventInfo.syncInfo.dstPipe = PipeType::PIPE_MTE1;
    syncSan.DoRedundancyCheck(barrierEvent);

    SanEvent syncEvent{};
    syncEvent.type = EventType::SYNC_EVENT;
    syncEvent.eventInfo.syncInfo.opType = SyncType::SET_FLAG;
    syncEvent.eventInfo.syncInfo.srcPipe = PipeType::PIPE_V;
    syncEvent.eventInfo.syncInfo.dstPipe = PipeType::PIPE_MTE1;
    syncSan.DoRedundancyCheck(syncEvent);
    EXPECT_FALSE(syncSan.pipeRedundancyEvents_.empty());

    SanEvent memEvent{};
    memEvent.type = EventType::MEM_EVENT;
    memEvent.pipe = PipeType::PIPE_V;
    syncSan.DoRedundancyCheck(memEvent);
    EXPECT_TRUE(syncSan.pipeRedundancyEvents_.find(PipeType::PIPE_V) == syncSan.pipeRedundancyEvents_.end());
}

TEST(SyncSanitizer, compact_replay_preserves_complete_stuck_diagnostics) {
    auto memory = [](uint32_t core, uint64_t serial, EventType type) {
        SanEvent e{};
        e.type = type;
        e.pipe = PipeType::PIPE_MTE2;
        e.serialNo = serial;
        e.loc.coreId = core;
        e.loc.blockType = BlockType::AIVEC;
        e.eventInfo.memInfo.opType = AccessType::MEMCPY_BLOCKS;
        return e;
    };
    auto wait = [](uint32_t core, PipeType pipe, uint64_t serial) {
        SanEvent e{};
        e.type = EventType::SYNC_EVENT;
        e.pipe = pipe;
        e.serialNo = serial;
        e.loc.coreId = core;
        e.loc.blockType = BlockType::AIVEC;
        e.loc.pc = 0x123400 + serial * 4;
        e.loc.lineNo = 10 + serial;
        e.eventInfo.syncInfo.opType = SyncType::WAIT_FLAG;
        e.eventInfo.syncInfo.srcPipe = PipeType::PIPE_MTE3;
        e.eventInfo.syncInfo.dstPipe = pipe;
        e.eventInfo.syncInfo.eventId = serial;
        return e;
    };
    auto waitV = wait(0, PipeType::PIPE_V, 2);
    auto waitS = wait(0, PipeType::PIPE_S, 4);
    auto waitOther = wait(1, PipeType::PIPE_S, 7);
    std::vector<SanEvent> trace = {memory(0, 1, EventType::MEM_EVENT), waitV,
        memory(0, 3, EventType::DYNAMIC_MEM_EVENT), waitS, memory(0, 5, EventType::MEM_EVENT),
        memory(1, 6, EventType::MEM_EVENT), waitOther, memory(1, 8, EventType::DYNAMIC_MEM_EVENT)};
    PushKernelFinish(trace);
    std::string baselineMessage;
    auto fields = [](const ErrorEvent &e) {
        return std::make_tuple(e.serialNo, e.deviceId, e.kernelIdx, e.coreId, e.addr, e.fileNo, e.lineNo,
            e.pc, e.accessType, e.memType, e.pipeType, e.blockType, e.threadLoc.idX, e.threadLoc.idY,
            e.threadLoc.idZ, e.threadLoc.mainScalarPc, e.isSimt, std::string(e.instructName));
    };
    std::vector<ErrorEvent> baselineErrors;
    for (bool compact : {false, true}) {
        SyncSanitizer sync;
        std::string message;
        InitSyncSanForStuckTest(sync, message, 2);
        if (!compact) {
            sync.pipelineReplayer_.Init(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
        } // The true branch uses SyncSanitizer::Init's production opt-in, without overriding it.
        SanitizerRecord record{};
        sync.Do(record, trace);
        EXPECT_EQ(sync.pipelineReplayer_.GetMemEventCount(), 5U);
        ASSERT_EQ(sync.stuckEvents_.size(), 3U);
        EXPECT_EQ(sync.stuckEvents_[0].serialNo, waitS.serialNo);
        EXPECT_EQ(sync.stuckEvents_[1].serialNo, waitV.serialNo);
        EXPECT_EQ(sync.stuckEvents_[2].serialNo, waitOther.serialNo);
        ASSERT_NE(message.find("kernel locked up"), std::string::npos);
        if (!compact) {
            baselineMessage = message;
            baselineErrors = sync.stuckEvents_;
        } else {
            EXPECT_EQ(message, baselineMessage);
            for (size_t i = 0; i < baselineErrors.size(); ++i) {
                EXPECT_EQ(fields(sync.stuckEvents_[i]), fields(baselineErrors[i]));
            }
        }
    }
}

} // namespace
