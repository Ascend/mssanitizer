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
#include <algorithm>
#include <any>
#include <array>
#include <atomic>
#include <chrono>
#include <future>
#include <cstdio>
#include <functional>
#include <mutex>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#define private public
#include "address_sanitizer.h"
#include "checker.h"
#undef private
#include "race_sanitizer.h"
#include "config.h"
#include "core/framework/initcheck_address_space.h"
#include "core/framework/config_manager.h"
#include "platform_config.h"
#include "securec.h"
#include "utility/log.h"

using namespace Sanitizer;

class ScopedInitcheckAddressSpace {
public:
    explicit ScopedInitcheckAddressSpace(uint32_t mask)
        : savedMask_(ConfigManager::Instance().GetInitcheckAddressSpaceMask())
    {
        ConfigManager::Instance().SetInitcheckAddressSpaceMask(mask);
    }
    ~ScopedInitcheckAddressSpace() { ConfigManager::Instance().SetInitcheckAddressSpaceMask(savedMask_); }
private:
    uint32_t savedMask_;
};

TEST(Checker, set_invalid_device_type_expect_run_checker_success)
{
    Config config {
        .defaultCheck = true,
        .memCheck = true,
    };
    Checker checker(config, false);
    DeviceInfoSummary deviceInfo = {};
    deviceInfo.device = DeviceType::INVALID;
    checker.SetDeviceInfo(deviceInfo);
}

TEST(Checker, set_loglv_and_path_expect_run_checker_success)
{
    Config config {
        .defaultCheck = true,
        .memCheck = true,
    };
    std::vector<DetectionInfo> detectionInfo;
    Checker checker(config, false);
    char const* logFile = "/tmp/test.log";
    checker.SetDetectionInfo(LogLv::INFO, std::cout);
    remove(logFile);
    checker.Finish();
}

SanitizerRecord CreateKernelSanRecord()
{
    SanitizerRecord sanRecord;
    sanRecord.version = RecordVersion::KERNEL_RECORD;
    BinaryOpRecord record {
        .dst = 0x23b00,
        .src0 = 0x1fc00,
        .src1 = 0x2b900,
        .location = {1, 0, 21},
        .vectorMask = {0xfc0, 0x0},
        .dstBlockStride = 1,
        .src0BlockStride = 1,
        .src1BlockStride = 1,
        .dstRepeatStride = 8,
        .src0RepeatStride = 8,
        .src1RepeatStride = 1,
        .dstBlockSize = 32,
        .src0BlockSize = 32,
        .src1BlockSize = 8,
        .repeat = 1,
        .dstBlockNum = 8,
        .src0BlockNum = 8,
        .src1BlockNum = 1,
        .dstDataBits = 32,
        .src0DataBits = 32,
        .src1DataBits = 32,
        .maskMode = MaskMode::MASK_COUNT,
        .instrName = InstrName::NONE
    };
    sanRecord.payload.kernelRecord.recordType = RecordType::BINARY_OP;
    sanRecord.payload.kernelRecord.blockType = BlockType::AIVEC;
    sanRecord.payload.kernelRecord.payload.binaryOpRecord = record;
    return sanRecord;
}

int GetDetectInfoNum(const std::string &str, const std::string &pattern = "serialNo") {
    size_t count = 0;
    size_t pos = 0;
    while ((pos = str.find(pattern, pos)) != std::string::npos) {
        ++count;
        pos += pattern.length(); // 避免重叠匹配
    }
    return count;
}

void SetCheckerContext(Checker &checker, DeviceType device, KernelType kernelType, uint32_t deviceId = 0) {
    DeviceInfoSummary deviceInfo{};
    deviceInfo.device = device;
    deviceInfo.deviceId = deviceId;
    checker.SetDeviceInfo(deviceInfo);
    KernelSummary kernelInfo{};
    kernelInfo.kernelType = kernelType;
    kernelInfo.blockDim = 1;
    checker.SetKernelInfo(kernelInfo);
}

std::shared_ptr<Checker> MakeRealChecker(Config config, std::stringstream &ss, KernelType kernelType) {
    auto checker = std::make_shared<Checker>(config, false);
    checker->SetDetectionInfo(LogLv::WARN, ss);
    SetCheckerContext(*checker, DeviceType::ASCEND_910B1, kernelType);
    return checker;
}

void SubmitRecords(Checker &checker, const std::vector<SanitizerRecord> &records, bool batch) {
    if (batch) {
        checker.Do(records);
    } else {
        for (const auto &record : records) {
            checker.Do(record);
        }
    }
}

std::shared_ptr<Checker> GetNewChecker(std::stringstream &ss)
{
    Config config{};
    config.defaultCheck = true;
    config.memCheck = true;
    config.raceCheck = true;

    auto checker = std::make_shared<Checker>(config, false);
    // 重置 notify func，防止因生命周期导致 core dump
    checker->SetDetectionInfo(LogLv::WARN, ss);
    DeviceInfoSummary deviceInfo = {};
    deviceInfo.device = DeviceType::ASCEND_910B1;
    checker->SetDeviceInfo(deviceInfo);
    KernelSummary kernelInfo = {};
    kernelInfo.blockDim = 1;
    kernelInfo.pcStartAddr = 0x1000;
    kernelInfo.kernelType = KernelType::AIVEC;
    checker->SetKernelInfo(kernelInfo);
    return checker;
}

class RecordingSanitizer final : public SanitizerBase {
public:
    void DoEvents(const SanitizerRecord &record, EventRange events) override {
        recordPointers.push_back(&record);
        rangePointers.push_back(events.begin());
        std::vector<SanEvent> copy;
        if (!events.empty()) {
            copy.assign(events.begin(), events.end());
        }
        Do(record, copy);
    }
    bool SetDeviceInfo(DeviceInfoSummary const &, Config const &) override { return true; }
    bool SetKernelInfo(KernelSummary const &) override { return true; }
    void ParseOnlineError(const KernelErrorRecord &, BlockType, uint64_t) override {}
    void RegisterNotifyFunc(const MSG_FUNC &) override {}
    void Exit() override {}
    void DisableInitCheck() override { initCheckDisabled = true; }

    void Do(const SanitizerRecord &record, const std::vector<SanEvent> &events) override {
        records.push_back(record);
        consumedEvents.emplace_back(events);
        backtraces.emplace_back(record.version == RecordVersion::MEMORY_RECORD &&
            record.payload.memoryRecord.backtrace != nullptr ? record.payload.memoryRecord.backtrace : "");
    }

    bool CheckRecordBeforeProcess(const SanitizerRecord &) override {
        if (beforeRecord) {
            beforeRecord();
        }
        ++checkRecordCount;
        return allowProcess;
    }

    std::vector<SanitizerRecord> records;
    std::vector<std::vector<SanEvent>> consumedEvents;
    std::vector<std::string> backtraces;
    size_t checkRecordCount = 0;
    bool allowProcess = true;
    bool initCheckDisabled = false;
    std::vector<const SanEvent *> rangePointers;
    std::vector<const SanitizerRecord *> recordPointers;
    std::function<void()> beforeRecord;
};

std::array<std::shared_ptr<RecordingSanitizer>, 3> MakeRecordingSanitizers() {
    return {std::make_shared<RecordingSanitizer>(), std::make_shared<RecordingSanitizer>(),
        std::make_shared<RecordingSanitizer>()};
}

SanitizerRecord MakeScalarRecord(
    RecordType recordType, BlockType blockType, AddressSpace space, uint64_t serialNo, uint64_t addr) {
    SanitizerRecord record{};
    record.version = RecordVersion::KERNEL_RECORD;
    record.payload.kernelRecord.recordType = recordType;
    record.payload.kernelRecord.blockType = blockType;
    record.payload.kernelRecord.serialNo = serialNo;
    auto &loadStoreRecord = record.payload.kernelRecord.payload.loadStoreRecord;
    loadStoreRecord.addr = addr;
    loadStoreRecord.size = 1;
    loadStoreRecord.space = space;
    loadStoreRecord.alignSize = 1;
    return record;
}

SanitizerRecord MakeScalarRecord(RecordType recordType, BlockType blockType, AddressSpace space, uint64_t serialNo) {
    return MakeScalarRecord(recordType, blockType, space, serialNo, 0x1000 + serialNo);
}

SanitizerRecord MakeMemoryRecord() {
    SanitizerRecord record{};
    record.version = RecordVersion::MEMORY_RECORD;
    record.payload.memoryRecord.type = MemOpType::MALLOC;
    record.payload.memoryRecord.dstAddr = 0x1000;
    record.payload.memoryRecord.dstSpace = AddressSpace::GM;
    record.payload.memoryRecord.memSize = 64;
    record.payload.memoryRecord.infoSrc = MemInfoSrc::RT;
    return record;
}

SanitizerRecord MakeKernelFinishRecord() {
    SanitizerRecord record{};
    record.version = RecordVersion::KERNEL_RECORD;
    record.payload.kernelRecord.recordType = RecordType::KERNEL_FINISH;
    return record;
}

// 非最后一批 kernel 记录仍在解析时，完成点不能提前宣告该批 memcheck 已结束。
TEST(Checker, memcheck_completion_waits_for_pending_batch_parse) {
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto started = entered.get_future();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto parse = checker.pipeline_.parse_;
    checker.pipeline_.parse_ = [&](ParseTask &&task) {
        if (!task.records.empty()) {
            entered.set_value();
            gate.wait();
        }
        return parse(std::move(task));
    };
    checker.Do(
        std::vector<SanitizerRecord>{MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 1)});
    const auto parsing = started.wait_for(std::chrono::seconds(3));
    auto completion = std::async(std::launch::async, [&] { checker.CaptureMemcheckCompletion().get(); });
    const auto beforeRelease = completion.wait_for(std::chrono::milliseconds(100));
    // 无论断言是否失败都先放开门闩，避免测试析构时等待解析线程而挂住。
    release.set_value();
    completion.get();
    checker.Finish();
    EXPECT_EQ(parsing, std::future_status::ready);
    EXPECT_EQ(beforeRelease, std::future_status::timeout)
        << "memcheck completion overtook a kernel batch that was still parsing";
}

// 已解析但尚未交付进消费队列，同样不应被完成点越过。
TEST(Checker, memcheck_completion_waits_for_pending_batch_handoff) {
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto started = entered.get_future();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto commit = checker.pipeline_.commit_;
    checker.pipeline_.commit_ = [&](ParseOut &&out) {
        if (!out.records.empty()) {
            entered.set_value();
            gate.wait();
        }
        commit(std::move(out));
    };
    checker.Do(
        std::vector<SanitizerRecord>{MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 1)});
    const auto handingOff = started.wait_for(std::chrono::seconds(3));
    auto completion = std::async(std::launch::async, [&] { checker.CaptureMemcheckCompletion().get(); });
    const auto beforeRelease = completion.wait_for(std::chrono::milliseconds(100));
    release.set_value();
    completion.get();
    checker.Finish();
    EXPECT_EQ(handingOff, std::future_status::ready);
    EXPECT_EQ(beforeRelease, std::future_status::timeout)
        << "memcheck completion overtook a kernel batch awaiting handoff";
}

// 对照：已经交付的任务必须等消费完成，不能只等解析结束。
TEST(Checker, memcheck_completion_waits_for_batch_consumption) {
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto started = entered.get_future();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto consumer = std::make_shared<RecordingSanitizer>();
    checker.sanitizerArr_[0] = consumer;
    checker.initWithDeviceInfoDone_[0] = true;
    consumer->beforeRecord = [&] {
        entered.set_value();
        gate.wait();
    };
    checker.Do(
        std::vector<SanitizerRecord>{MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 1)});
    const auto consuming = started.wait_for(std::chrono::seconds(3));
    auto completion = checker.CaptureMemcheckCompletion();
    const auto beforeRelease = completion.wait_for(std::chrono::milliseconds(100));
    release.set_value();
    completion.get();
    checker.Finish();
    EXPECT_EQ(consuming, std::future_status::ready);
    EXPECT_EQ(beforeRelease, std::future_status::timeout);
    EXPECT_EQ(consumer->records.size(), 1U);
}

// 获取完成点只提交标记，不能同步等待此前批次解析结束而阻塞 PID 派发线程。
TEST(Checker, capture_memcheck_completion_does_not_wait_for_batch_parse) {
    std::promise<void> entered;
    std::promise<void> release;
    auto gate = release.get_future().share();
    auto started = entered.get_future();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto parse = checker.pipeline_.parse_;
    checker.pipeline_.parse_ = [&](ParseTask &&task) {
        if (!task.records.empty()) {
            entered.set_value();
            gate.wait();
        }
        return parse(std::move(task));
    };
    checker.Do(
        std::vector<SanitizerRecord>{MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 1)});
    const auto parsing = started.wait_for(std::chrono::seconds(3));
    auto capture = std::async(std::launch::async, [&] { return checker.CaptureMemcheckCompletion(); });
    const auto returned = capture.wait_for(std::chrono::seconds(1));
    release.set_value();
    capture.get().get();
    checker.Finish();
    EXPECT_EQ(parsing, std::future_status::ready);
    EXPECT_EQ(returned, std::future_status::ready);
}

TEST(Checker, batch_parse_preserves_empty_and_multiple_event_boundaries) {
    Config config{};
    Checker checker(config, false);
    ParseTask task{};
    task.ctx.deviceInfo.device = DeviceType::ASCEND_910B1;
    task.ctx.kernelSummary.kernelType = KernelType::AIVEC;
    task.ctx.rootTid = RuntimeContext::Instance().rootTid_;
    task.records = {MakeMemoryRecord(),
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 17),
        CreateKernelSanRecord(), MakeKernelFinishRecord()};

    auto parsed = checker.ParseRecords(std::move(task));

    ASSERT_EQ(parsed.records.size(), 4U);
    ASSERT_EQ(parsed.eventOffsets.size(), parsed.records.size() + 1);
    EXPECT_EQ(parsed.eventOffsets[0], 0U);
    EXPECT_EQ(parsed.eventOffsets[1], 0U);
    EXPECT_EQ(parsed.eventOffsets[2], 1U);
    EXPECT_GT(parsed.eventOffsets[3] - parsed.eventOffsets[2], 1U);
    EXPECT_EQ(parsed.eventOffsets[4] - parsed.eventOffsets[3], 1U);
    EXPECT_EQ(parsed.eventOffsets.back(), parsed.events.size());
    EXPECT_EQ(parsed.events[0].serialNo, 17U);
    EXPECT_EQ(parsed.events.back().type, EventType::SANITIZER_CONTROL_EVENT);
}

TEST(Checker, parse_records_marks_kernel_finish_only_when_record_incomplete) {
    Config config{};
    Checker checker(config, false);
    for (bool recordIncomplete : {false, true}) {
        ParseTask task{};
        task.ctx.deviceInfo.device = DeviceType::ASCEND_910B1;
        task.ctx.kernelSummary.kernelType = KernelType::AIVEC;
        task.ctx.rootTid = RuntimeContext::Instance().rootTid_;
        task.ctx.recordIncomplete = recordIncomplete;
        task.records = {
            MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 17), MakeKernelFinishRecord()};

        auto parsed = checker.ParseRecords(std::move(task));

        ASSERT_EQ(parsed.events.size(), 2U);
        EXPECT_EQ(parsed.events[0].type, EventType::MEM_EVENT);
        EXPECT_EQ(parsed.events[1].type, EventType::SANITIZER_CONTROL_EVENT);
        EXPECT_EQ(parsed.events[1].eventInfo.sanitizerControlInfo.type, SanitizerControlType::KERNEL_FINISH);
        EXPECT_EQ(parsed.events[1].eventInfo.sanitizerControlInfo.recordIncomplete, recordIncomplete);
    }
}

TEST(Checker, initcheck_selection_filters_flat_events_and_preserves_record_offsets_and_finish) {
    for (uint32_t mask : {InitcheckAddressSpaceBit(AddressSpace::PRIVATE),
            InitcheckAddressSpaceBit(AddressSpace::GM) | InitcheckAddressSpaceBit(AddressSpace::UB),
            INITCHECK_ALL_ADDRESS_SPACES}) {
        Config config{};
        config.initCheck = true;
        ScopedInitcheckAddressSpace selection(mask);
        Checker checker(config, false);
        ParseTask task{};
        task.ctx.deviceInfo.device = DeviceType::ASCEND_910B1;
        task.ctx.kernelSummary.kernelType = KernelType::AIVEC;
        task.ctx.rootTid = RuntimeContext::Instance().rootTid_;
        const std::vector<AddressSpace> spaces{AddressSpace::PRIVATE, AddressSpace::GM, AddressSpace::UB,
            AddressSpace::L0A, AddressSpace::L0B, AddressSpace::L0C, AddressSpace::L1};
        for (auto space : spaces) {
            task.records.push_back(MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, space, 1, 64));
        }
        task.records.push_back(MakeKernelFinishRecord());
        const auto parsed = checker.ParseRecords(std::move(task));
        ASSERT_EQ(parsed.records.size(), spaces.size() + 1);
        ASSERT_EQ(parsed.eventOffsets.size(), parsed.records.size() + 1);
        for (size_t i = 0; i < spaces.size(); ++i) {
            EXPECT_EQ(parsed.eventOffsets[i + 1] - parsed.eventOffsets[i],
                IsInitcheckAddressSpaceEnabled(mask, spaces[i]) ? 1U : 0U);
        }
        EXPECT_EQ(parsed.eventOffsets.back(), parsed.events.size());
        ASSERT_FALSE(parsed.events.empty());
        EXPECT_EQ(parsed.events.back().type, EventType::SANITIZER_CONTROL_EVENT);
    }
}

TEST(Checker, initcheck_selection_does_not_filter_shared_parse_input_for_other_tools) {
    for (ToolType tool : {ToolType::MEMCHECK, ToolType::RACECHECK, ToolType::SYNCCHECK, ToolType::REGISTERCHECK}) {
        Config config{};
        config.initCheck = true;
        config.memCheck = tool == ToolType::MEMCHECK;
        config.raceCheck = tool == ToolType::RACECHECK;
        config.syncCheck = tool == ToolType::SYNCCHECK;
        config.registerCheck = tool == ToolType::REGISTERCHECK;
        Checker checker(config, false);
        ParseTask task{};
        task.ctx.deviceInfo.device = DeviceType::ASCEND_910B1;
        task.ctx.kernelSummary.kernelType = KernelType::AIVEC;
        task.ctx.rootTid = RuntimeContext::Instance().rootTid_;
        task.records = {MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::UB, 1),
            MakeKernelFinishRecord()};
        const auto parsed = checker.ParseRecords(std::move(task));
        ASSERT_EQ(parsed.events.size(), 2U);
        EXPECT_EQ(parsed.events[0].eventInfo.memInfo.memType, MemType::UB);
    }
}

TEST(InitcheckAddressSpace, effective_mask_matches_tool_and_scope_truth_table)
{
    std::array<Config, 6> configs{};
    for (size_t i = 0; i < configs.size() - 1; ++i) {
        configs[i].initCheck = true;
    }
    configs[1].memCheck = true;
    configs[2].raceCheck = true;
    configs[3].syncCheck = true;
    configs[4].registerCheck = true;
    configs[5].memCheck = true;
    const std::array<InitcheckFilterScope, 3> scopes{{InitcheckFilterScope::SHARED_EVENTS,
        InitcheckFilterScope::ADDRESS_SANITIZER_EVENTS, InitcheckFilterScope::INITIALIZATION_CHECK}};
    for (uint32_t mask : {0U, InitcheckAddressSpaceBit(AddressSpace::PRIVATE),
            InitcheckAddressSpaceBit(AddressSpace::GM) | InitcheckAddressSpaceBit(AddressSpace::UB),
            INITCHECK_ALL_ADDRESS_SPACES}) {
        const uint32_t all = INITCHECK_ALL_ADDRESS_SPACES;
        const uint32_t expected[6][3] = {
            {mask, mask, mask}, // initcheck-only
            {all, all, mask},   // initcheck + memcheck
            {all, mask, mask},  // initcheck + racecheck
            {all, mask, mask},  // initcheck + synccheck
            {all, mask, mask},  // initcheck + registercheck
            {all, all, 0U},     // memcheck-only
        };
        for (size_t i = 0; i < configs.size(); ++i) {
            for (size_t j = 0; j < scopes.size(); ++j) {
                EXPECT_EQ(GetEffectiveInitcheckAddressSpaceMask(configs[i], mask, scopes[j]), expected[i][j])
                    << "config=" << i << " scope=" << j << " mask=" << mask;
            }
        }
    }
}

TEST(InitcheckAddressSpace, selection_handles_dynamic_memory_and_preserves_sync_events) {
    uint32_t mask = InitcheckAddressSpaceBit(AddressSpace::PRIVATE);
    SanEvent event{};
    event.type = EventType::DYNAMIC_MEM_EVENT;
    event.eventInfo.dynamicOpInfo.dynamicType = RecordType::SIMT_ENTRY;
    event.eventInfo.dynamicOpInfo.memType = MemType::GM;
    EXPECT_FALSE(ShouldCollectInitcheckEvent(mask, event));
    mask = InitcheckAddressSpaceBit(AddressSpace::GM);
    EXPECT_TRUE(ShouldCollectInitcheckEvent(mask, event));
    event.eventInfo.dynamicOpInfo.memType = MemType::UB;
    EXPECT_FALSE(ShouldCollectInitcheckEvent(mask, event));
    event.type = EventType::SYNC_EVENT;
    EXPECT_TRUE(ShouldCollectInitcheckEvent(mask, event));
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    EXPECT_TRUE(ShouldCollectInitcheckEvent(mask, event));
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.memType = MemType::UB;
    EXPECT_TRUE(ShouldCollectInitcheckEvent(INITCHECK_ALL_ADDRESS_SPACES, event));
    EXPECT_FALSE(IsInitcheckAddressSpaceEnabled(mask, AddressSpace::UNKNOWN));
}

TEST(Checker, initcheck_reports_only_selected_spaces_in_single_and_batch_input) {
    const std::vector<AddressSpace> spaces{AddressSpace::PRIVATE, AddressSpace::GM, AddressSpace::UB,
        AddressSpace::L0A, AddressSpace::L0B, AddressSpace::L0C, AddressSpace::L1};
    for (uint32_t mask : {InitcheckAddressSpaceBit(AddressSpace::PRIVATE),
            InitcheckAddressSpaceBit(AddressSpace::GM) | InitcheckAddressSpaceBit(AddressSpace::UB),
            INITCHECK_ALL_ADDRESS_SPACES}) {
        for (bool batch : {false, true}) {
            Config config{};
            config.defaultCheck = true;
            config.initCheck = true;
            ScopedInitcheckAddressSpace selection(mask);
            std::stringstream output;
            auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
            checker->Do(MakeMemoryRecord());
            std::vector<SanitizerRecord> records;
            for (size_t i = 0; i < spaces.size(); ++i) {
                records.push_back(MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, spaces[i], i + 1, 0x1000));
            }
            records.push_back(MakeKernelFinishRecord());
            if (batch) {
                checker->Do(std::move(records));
            } else {
                for (const auto &record : records) {
                    checker->Do(record);
                }
            }
            for (auto space : spaces) {
                const auto found = output.str().find("on " + FormatAddressSpace(space)) != std::string::npos;
                EXPECT_EQ(found, IsInitcheckAddressSpaceEnabled(mask, space)) << output.str();
            }
        }
    }
}

TEST(Checker, host_selection_applies_when_initcheck_shares_events_with_other_tools) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::L1));
    for (ToolType tool : {ToolType::MEMCHECK, ToolType::RACECHECK, ToolType::SYNCCHECK, ToolType::REGISTERCHECK}) {
        Config config{};
        config.defaultCheck = true;
        config.initCheck = true;
        config.memCheck = tool == ToolType::MEMCHECK;
        config.raceCheck = tool == ToolType::RACECHECK;
        config.syncCheck = tool == ToolType::SYNCCHECK;
        config.registerCheck = tool == ToolType::REGISTERCHECK;
        std::stringstream output;
        auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
        checker->Do(std::vector<SanitizerRecord>{
            MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::L1, 1, 64),
            MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64),
            MakeKernelFinishRecord()});
        EXPECT_NE(output.str().find("uninitialized read"), std::string::npos) << output.str();
        EXPECT_NE(output.str().find("on L1"), std::string::npos) << output.str();
        EXPECT_EQ(output.str().find("on PRIVATE"), std::string::npos) << output.str();
    }
}

TEST(Checker, stack_selection_keeps_writes_needed_to_initialize_later_reads) {
    Config config{};
    config.defaultCheck = true;
    config.initCheck = true;
    std::stringstream output;
    auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64),
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64),
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::UB, 3, 64), MakeKernelFinishRecord()});
    EXPECT_EQ(output.str().find("uninitialized read"), std::string::npos) << output.str();
}

TEST(Checker, stack_streaming_filters_conversion_without_changing_other_consumers) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    const std::vector<AddressSpace> spaces{AddressSpace::PRIVATE, AddressSpace::GM, AddressSpace::UB, AddressSpace::L0A,
        AddressSpace::L0B, AddressSpace::L0C, AddressSpace::L1};
    for (ToolType tool : {ToolType::MEMCHECK, ToolType::RACECHECK, ToolType::SYNCCHECK, ToolType::REGISTERCHECK}) {
        for (bool batch : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "tool=" << static_cast<int>(tool) << " batch=" << batch);
            Config config{};
            config.defaultCheck = true;
            config.initCheck = true;
            config.memCheck = tool == ToolType::MEMCHECK;
            config.raceCheck = tool == ToolType::RACECHECK;
            config.syncCheck = tool == ToolType::SYNCCHECK;
            config.registerCheck = tool == ToolType::REGISTERCHECK;
            std::stringstream output;
            auto checker = std::make_shared<Checker>(config, false);
            checker->SetDetectionInfo(LogLv::WARN, output);
            auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
                checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
            ASSERT_NE(asan, nullptr);
            ASSERT_FALSE(asan->NeedsInitcheckReplay());
            auto other = std::make_shared<RecordingSanitizer>();
            if (tool != ToolType::MEMCHECK) {
                checker->sanitizerArr_[static_cast<size_t>(tool)] = other;
            }
            SetCheckerContext(*checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
            for (size_t i = 0; i < spaces.size(); ++i) {
                const auto record = MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, spaces[i], i + 1, 64);
                SubmitRecords(*checker, {record}, batch);
                checker->CaptureMemcheckCompletion().get();
                const bool selected = config.memCheck || spaces[i] == AddressSpace::PRIVATE;
                ASSERT_EQ(asan->replayedRecords_.size(), selected ? 1U : 0U);
                if (selected) {
                    EXPECT_EQ(asan->replayedRecords_[0].dstSpace, spaces[i]);
                }
            }
            checker->Do(MakeKernelFinishRecord());
            if (tool != ToolType::MEMCHECK) {
                ASSERT_EQ(other->consumedEvents.size(), spaces.size() + 1);
                for (size_t i = 0; i < spaces.size(); ++i) {
                    ASSERT_EQ(other->consumedEvents[i].size(), 1U);
                    EXPECT_EQ(
                        FormatConverter::MemTypeToAddrSpace(other->consumedEvents[i][0].eventInfo.memInfo.memType),
                        spaces[i]);
                }
                ASSERT_EQ(other->consumedEvents.back().size(), 1U);
                EXPECT_EQ(other->consumedEvents.back()[0].type, EventType::SANITIZER_CONTROL_EVENT);
            }
        }
    }
}

TEST(Checker, stack_selection_preserves_memcheck_errors_on_unselected_spaces) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    Config config{};
    config.defaultCheck = true;
    config.initCheck = true;
    config.memCheck = true;
    std::stringstream output;
    auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::UB, 1, 0x10000000),
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64), MakeKernelFinishRecord()});
    EXPECT_EQ(GetDetectInfoNum(output.str(), "illegal read"), 1) << output.str();
    EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 1) << output.str();
    EXPECT_NE(output.str().find("on UB"), std::string::npos) << output.str();
    EXPECT_NE(output.str().find("on PRIVATE"), std::string::npos) << output.str();
}

TEST(Checker, batch_handoff_keeps_records_without_events_for_every_consumer) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true, .syncCheck = true};
    Checker checker(config, false);
    const std::array<std::shared_ptr<RecordingSanitizer>, 3> consumers{memChecker, raceChecker, syncChecker};
    for (size_t i = 0; i < consumers.size(); ++i) {
        checker.sanitizerArr_[i] = consumers[i];
    }
    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
    checker.Do(std::vector<SanitizerRecord>{MakeMemoryRecord(),
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 23), MakeKernelFinishRecord()});

    for (const auto &consumer : consumers) {
        ASSERT_EQ(consumer->records.size(), 3U);
        ASSERT_EQ(consumer->consumedEvents.size(), 3U);
        EXPECT_EQ(consumer->checkRecordCount, 3U);
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
        ASSERT_EQ(consumer->consumedEvents[1].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[1][0].serialNo, 23U);
        ASSERT_EQ(consumer->consumedEvents[2].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[2][0].type, EventType::SANITIZER_CONTROL_EVENT);
    }
}

TEST(Checker, single_effective_consumer_takes_raw_batch_storage_including_empty_metadata_and_finish) {
    for (bool filterOtherConsumer : {false, true}) {
        Config config{.defaultCheck = true, .memCheck = true};
        config.raceCheck = filterOtherConsumer;
        Checker checker(config, false);
        auto consumer = std::make_shared<RecordingSanitizer>();
        checker.sanitizerArr_[0] = consumer;
        checker.initWithDeviceInfoDone_[0] = true;
        checker.deviceType_ = DeviceType::ASCEND_910B1;
        checker.isKernelWithDBI_ = filterOtherConsumer;
        ParseOut out{};
        out.records = {MakeMemoryRecord(), MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 23),
            MakeKernelFinishRecord()};
        out.events.resize(2);
        out.events[0].type = EventType::MEM_EVENT;
        out.events[0].eventInfo.memInfo.memType = MemType::GM;
        out.events[1].type = EventType::SANITIZER_CONTROL_EVENT;
        out.eventOffsets = {0, 0, 1, 2};
        const auto *records = out.records.data();
        const auto *events = out.events.data();

        checker.DispatchParsed(out);

        // Dispatching finish must wait for all raw records, not just nonempty event slices.
        ASSERT_EQ(consumer->records.size(), 3U);
        ASSERT_EQ(consumer->recordPointers.size(), 3U);
        EXPECT_EQ(consumer->recordPointers[0], records);
        EXPECT_EQ(consumer->recordPointers[1], records + 1);
        EXPECT_EQ(consumer->recordPointers[2], records + 2);
        EXPECT_EQ(consumer->rangePointers[1], events);
        EXPECT_EQ(consumer->rangePointers[2], events + 1);
        EXPECT_EQ(consumer->records[0].version, RecordVersion::MEMORY_RECORD);
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
        EXPECT_EQ(consumer->records[1].payload.kernelRecord.serialNo, 23U);
        EXPECT_EQ(consumer->records[2].payload.kernelRecord.recordType, RecordType::KERNEL_FINISH);
    }
}

TEST(Checker, slow_consumer_bounds_handoff_and_releases_completion_and_finish_in_order) {
    std::promise<void> entered;
    std::promise<void> release;
    auto started = entered.get_future();
    auto gate = release.get_future().share();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto consumer = std::make_shared<RecordingSanitizer>();
    checker.sanitizerArr_[0] = consumer;
    checker.initWithDeviceInfoDone_[0] = true;
    consumer->beforeRecord = [&] {
        if (consumer->checkRecordCount == 0) {
            entered.set_value();
            gate.wait();
        }
    };
    auto dispatch = [&] {
        ParseOut out{};
        out.records = {MakeMemoryRecord()};
        out.eventOffsets = {0, 0};
        checker.DispatchParsed(out);
    };
    dispatch();
    const auto consuming = started.wait_for(std::chrono::seconds(3));
    for (size_t i = 0; i < Checker::MAX_QUEUED_BATCHES; ++i) {
        dispatch();
    }
    std::promise<void> attempting;
    auto attempted = attempting.get_future();
    auto completion = std::make_shared<std::promise<void>>();
    auto completed = completion->get_future();
    auto producer = std::async(std::launch::async, [&] {
        attempting.set_value();
        dispatch();
        ParseOut marker{};
        marker.memcheckCompletion = completion;
        checker.DispatchParsed(marker);
        ParseOut finish{};
        finish.records = {MakeKernelFinishRecord()};
        finish.eventOffsets = {0, 0};
        checker.DispatchParsed(finish);
    });
    attempted.wait();
    const auto blocked = producer.wait_for(std::chrono::milliseconds(100));
    size_t queued = 0;
    {
        std::lock_guard<std::mutex> lock(checker.mtx_[0]);
        queued = checker.workerArgs_[0].size();
    }
    const auto completionBlocked = completed.wait_for(std::chrono::milliseconds(0));
    release.set_value();
    producer.get();
    completed.get();
    checker.Finish();

    EXPECT_EQ(consuming, std::future_status::ready);
    EXPECT_EQ(blocked, std::future_status::timeout);
    EXPECT_EQ(queued, Checker::MAX_QUEUED_BATCHES);
    EXPECT_EQ(completionBlocked, std::future_status::timeout);
    ASSERT_EQ(consumer->records.size(), Checker::MAX_QUEUED_BATCHES + 3);
    EXPECT_EQ(consumer->records.back().payload.kernelRecord.recordType, RecordType::KERNEL_FINISH);
}

TEST(Checker, single_consumer_empty_batch_moves_all_three_buffers) {
    // No worker: inspect the ownership handoff before anything can consume it.
    Config config{};
    Checker checker(config, false);
    checker.sanitizerArr_[0] = std::make_shared<RecordingSanitizer>();
    ParseOut out{};
    out.records = {MakeMemoryRecord(), MakeMemoryRecord()};
    out.eventOffsets = {0, 0, 0};
    out.events.reserve(1);
    const auto *records = out.records.data();
    const auto *events = out.events.data();
    const auto *offsets = out.eventOffsets.data();

    checker.DispatchParsed(out);

    std::lock_guard<std::mutex> lock(checker.mtx_[0]);
    ASSERT_EQ(checker.workerArgs_[0].size(), 1U);
    const auto &queued = checker.workerArgs_[0].front();
    ASSERT_NE(queued.rawBatch, nullptr);
    EXPECT_EQ(queued.rawBatch->records.data(), records);
    EXPECT_EQ(queued.rawBatch->events.data(), events);
    EXPECT_EQ(queued.rawBatch->eventOffsets.data(), offsets);
    EXPECT_EQ(queued.rawBatch->records.size(), 2U);
    EXPECT_EQ(queued.rawBatch->eventOffsets, (std::vector<size_t>{0, 0, 0}));
}

TEST(Checker, two_saturated_consumers_resume_in_stages_with_shared_producer_cv) {
    std::array<std::promise<void>, 2> entered;
    std::array<std::promise<void>, 2> release;
    std::array<std::future<void>, 2> started{entered[0].get_future(), entered[1].get_future()};
    std::array<std::shared_future<void>, 2> gates{release[0].get_future().share(), release[1].get_future().share()};
    std::promise<void> firstAdvanced;
    auto advanced = firstAdvanced.get_future();
    std::promise<void> releaseFirstOverflow;
    auto overflowGate = releaseFirstOverflow.get_future().share();
    std::promise<void> secondFinished;
    auto finished = secondFinished.get_future();
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true};
    Checker checker(config, false);
    const std::array<std::shared_ptr<RecordingSanitizer>, 2> consumers{
        std::make_shared<RecordingSanitizer>(), std::make_shared<RecordingSanitizer>()};
    const size_t overflowSerial = Checker::MAX_QUEUED_BATCHES + 1;
    for (size_t i = 0; i < consumers.size(); ++i) {
        checker.sanitizerArr_[i] = consumers[i];
        checker.initWithDeviceInfoDone_[i] = true;
        consumers[i]->beforeRecord = [&, i] {
            const auto count = consumers[i]->checkRecordCount;
            if (count == 0) {
                entered[i].set_value();
                gates[i].wait();
            }
            if (i == 0 && count == overflowSerial) {
                firstAdvanced.set_value();
                overflowGate.wait();
            }
            if (i == 1 && count == overflowSerial + 1) {
                secondFinished.set_value();
            }
        };
    }
    auto dispatch = [&](size_t serial) {
        ParseOut out{};
        out.records = {MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, serial)};
        out.eventOffsets = {0, 0};
        checker.DispatchParsed(out);
    };
    dispatch(0);
    for (auto &ready : started) {
        EXPECT_EQ(ready.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    }
    for (size_t serial = 1; serial <= Checker::MAX_QUEUED_BATCHES; ++serial) {
        dispatch(serial);
    }
    auto queueSize = [&](size_t i) {
        std::lock_guard<std::mutex> lock(checker.mtx_[i]);
        return checker.workerArgs_[i].size();
    };
    const auto overflow = std::make_shared<const RawBatch>(
        RawBatch{{MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, overflowSerial)}, {0, 0}});
    std::array<std::promise<void>, 2> attempting;
    std::array<std::future<void>, 2> attempted{attempting[0].get_future(), attempting[1].get_future()};
    std::array<std::future<void>, 2> producers;
    for (size_t i = 0; i < consumers.size(); ++i) {
        producers[i] = std::async(std::launch::async, [&, i] {
            WorkArgs args{};
            args.eventType = BroadcastEvent::KERNEL_BLOCK_ARRIVED;
            args.rawBatch = overflow;
            attempting[i].set_value();
            checker.EnqueueWork(i, std::move(args));
        });
    }
    for (size_t i = 0; i < producers.size(); ++i) {
        attempted[i].wait();
        EXPECT_EQ(producers[i].wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    }
    EXPECT_EQ(queueSize(0), Checker::MAX_QUEUED_BATCHES);
    EXPECT_EQ(queueSize(1), Checker::MAX_QUEUED_BATCHES);

    // Both producers wait on the shared CV with different queue mutexes.
    release[0].set_value();
    EXPECT_EQ(advanced.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(producers[0].wait_for(std::chrono::seconds(3)), std::future_status::ready);
    EXPECT_EQ(queueSize(0), 0U);
    EXPECT_EQ(queueSize(1), Checker::MAX_QUEUED_BATCHES);
    EXPECT_EQ(producers[1].wait_for(std::chrono::milliseconds(100)), std::future_status::timeout);
    release[1].set_value();
    EXPECT_EQ(producers[1].wait_for(std::chrono::seconds(3)), std::future_status::ready);
    for (auto &producer : producers) {
        producer.get();
    }
    auto finish = std::async(std::launch::async, [&] {
        ParseOut out{};
        out.records = {MakeKernelFinishRecord()};
        out.eventOffsets = {0, 0};
        checker.DispatchParsed(out);
    });
    EXPECT_EQ(finished.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    // Finish still waits for the first consumer, although the second has drained.
    EXPECT_EQ(finish.wait_for(std::chrono::milliseconds(0)), std::future_status::timeout);
    EXPECT_EQ(queueSize(0), 1U);
    EXPECT_EQ(queueSize(1), 0U);
    releaseFirstOverflow.set_value();
    EXPECT_EQ(finish.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    finish.get();
    checker.Finish();

    for (const auto &consumer : consumers) {
        ASSERT_EQ(consumer->records.size(), overflowSerial + 2);
        EXPECT_EQ(consumer->checkRecordCount, consumer->records.size());
        for (size_t serial = 0; serial <= overflowSerial; ++serial) {
            EXPECT_EQ(consumer->records[serial].payload.kernelRecord.recordType, RecordType::STORE);
            EXPECT_EQ(consumer->records[serial].payload.kernelRecord.serialNo, serial);
        }
        EXPECT_EQ(consumer->records.back().payload.kernelRecord.recordType, RecordType::KERNEL_FINISH);
    }
}

TEST(Checker, multiple_consumers_share_read_only_events_until_last_release_and_isolate_filters) {
    // No workers: inspect all fanout buffers while they are simultaneously alive.
    Config config{};
    Checker checker(config, false);
    for (size_t i = 0; i < 4; ++i) {
        checker.sanitizerArr_[i] = std::make_shared<RecordingSanitizer>();
    }
    ParseOut out{};
    out.records = {MakeMemoryRecord(), MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 23)};
    out.eventOffsets = {0, 0, 1};
    out.events.resize(1);
    out.events[0].serialNo = 23;
    const auto *records = out.records.data();
    const auto *offsets = out.eventOffsets.data();
    const auto *events = out.events.data();

    checker.DispatchParsed(out);

    for (size_t i = 0; i < 4; ++i) {
        ASSERT_EQ(checker.workerArgs_[i].size(), 1U);
        const auto &queued = checker.workerArgs_[i].front();
        ASSERT_NE(queued.rawBatch, nullptr);
        EXPECT_EQ(queued.rawBatch, checker.workerArgs_[0].front().rawBatch);
        EXPECT_EQ(queued.rawBatch->records.data(), records);
        EXPECT_EQ(queued.rawBatch->eventOffsets.data(), offsets);
        EXPECT_EQ(queued.rawBatch->eventOffsets, (std::vector<size_t>{0, 0, 1}));
        ASSERT_EQ(queued.rawBatch->events.size(), 1U);
        EXPECT_EQ(queued.rawBatch->events.data(), events);
    }
    EXPECT_EQ(records[1].payload.kernelRecord.serialNo, 23U);

    const std::weak_ptr<const RawBatch> lifetime = checker.workerArgs_[0].front().rawBatch;
    out = ParseOut{};
    auto pending = std::move(checker.workerArgs_[3].front());
    checker.workerArgs_[3].pop();
    uint64_t removed = 0;
    std::vector<SanEvent> filteredEvents;
    for (size_t i = 0; i < 3; ++i) {
        checker.initWithDeviceInfoDone_[i] = true;
        checker.ConsumeKernelBlock(i, checker.workerArgs_[i].front(), removed, filteredEvents);
        checker.workerArgs_[i].pop();
    }
    // 最后一个消费者仍持有数据；释放后原始批次才能销毁。
    EXPECT_FALSE(lifetime.expired());
    EXPECT_EQ(pending.rawBatch->events.data(), events);
    EXPECT_EQ(pending.rawBatch->events[0].serialNo, 23U);
    EXPECT_EQ(pending.rawBatch->records.data(), records);
    EXPECT_EQ(pending.rawBatch->eventOffsets.data(), offsets);
    EXPECT_EQ(pending.rawBatch->records[1].payload.kernelRecord.serialNo, 23U);
    checker.initWithDeviceInfoDone_[3] = true;
    const auto last = std::static_pointer_cast<RecordingSanitizer>(checker.sanitizerArr_[3]);
    last->beforeRecord = [&] { EXPECT_FALSE(lifetime.expired()); };
    checker.ConsumeKernelBlock(3, pending, removed, filteredEvents);
    for (size_t i = 0; i < 4; ++i) {
        const auto consumer = std::static_pointer_cast<RecordingSanitizer>(checker.sanitizerArr_[i]);
        ASSERT_EQ(consumer->recordPointers.size(), 2U);
        EXPECT_EQ(consumer->recordPointers[0], records);
        EXPECT_EQ(consumer->recordPointers[1], records + 1);
    }
    pending = WorkArgs{};
    EXPECT_TRUE(lifetime.expired());
}

TEST(Checker, every_consumer_combination_reuses_original_event_buffer) {
    for (unsigned mask = 1; mask < (1U << TOOL_NUM); ++mask) {
        Config config{};
        Checker checker(config, false);
        size_t lastConsumer = 0;
        for (size_t i = 0; i < TOOL_NUM; ++i) {
            if ((mask & (1U << i)) != 0) {
                checker.sanitizerArr_[i] = std::make_shared<RecordingSanitizer>();
                lastConsumer = i;
            }
        }
        ParseOut out{};
        out.records = {MakeMemoryRecord()};
        out.events.resize(1);
        out.events[0].serialNo = 23;
        out.eventOffsets = {0, 1};
        const auto *events = out.events.data();
        checker.DispatchParsed(out);
        const auto &last = checker.workerArgs_[lastConsumer].front();
        const auto &buffer = last.rawBatch->events;
        EXPECT_EQ(buffer.data(), events) << mask;
        EXPECT_EQ(buffer[0].serialNo, 23U) << mask;
    }
}

TEST(Checker, single_record_production_progresses_past_capacity_before_kernel_finish) {
    std::promise<void> consumed;
    auto ready = consumed.get_future();
    Config config{.defaultCheck = true, .memCheck = true};
    Checker checker(config, false);
    auto consumer = std::make_shared<RecordingSanitizer>();
    checker.sanitizerArr_[0] = consumer;
    checker.initWithDeviceInfoDone_[0] = true;
    consumer->beforeRecord = [&] {
        if (consumer->checkRecordCount == 0) {
            consumed.set_value();
        }
    };
    for (size_t i = 0; i < Checker::MAX_QUEUED_BATCHES + 2; ++i) {
        checker.Do(MakeMemoryRecord());
    }
    EXPECT_EQ(ready.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    checker.Do(MakeKernelFinishRecord());
    EXPECT_EQ(consumer->records.size(), Checker::MAX_QUEUED_BATCHES + 3);
}

TEST(Checker, batch_with_only_empty_events_reaches_all_consumers) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto registerChecker = std::make_shared<RecordingSanitizer>();
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true, .syncCheck = true};
    config.registerCheck = true;
    Checker checker(config, false);
    const std::array<std::shared_ptr<RecordingSanitizer>, 4> consumers{
        memChecker, raceChecker, syncChecker, registerChecker};
    for (size_t i = 0; i < consumers.size(); ++i) {
        checker.sanitizerArr_[i] = consumers[i];
    }
    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
    checker.Do(std::vector<SanitizerRecord>{MakeMemoryRecord(), MakeMemoryRecord()});
    checker.Finish();

    for (const auto &consumer : consumers) {
        ASSERT_EQ(consumer->records.size(), 2U);
        ASSERT_EQ(consumer->consumedEvents.size(), 2U);
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
        EXPECT_TRUE(consumer->consumedEvents[1].empty());
        EXPECT_EQ(consumer->checkRecordCount, 2U);
    }
    ASSERT_EQ(memChecker->rangePointers.size(), 2U);
    EXPECT_EQ(memChecker->rangePointers[0], nullptr);
    EXPECT_EQ(memChecker->rangePointers[1], nullptr);
}

SanitizerRecord MakeMstxTensorRecord() {
    SanitizerRecord record{};
    record.version = RecordVersion::KERNEL_RECORD;
    record.payload.kernelRecord.recordType = RecordType::MSTX_STUB;
    record.payload.kernelRecord.blockType = BlockType::AIVEC;
    auto &mstxRecord = record.payload.kernelRecord.payload.mstxRecord;
    mstxRecord.interfaceType = InterfaceType::MSTX_VEC_UNARY_OP;
    mstxRecord.interface.mstxVecUnaryDesc.src.space = AddressSpace::UB;
    mstxRecord.interface.mstxVecUnaryDesc.src.addr = 0;
    mstxRecord.interface.mstxVecUnaryDesc.src.size = 1;
    mstxRecord.interface.mstxVecUnaryDesc.src.dataBits = 8;
    mstxRecord.interface.mstxVecUnaryDesc.dst = mstxRecord.interface.mstxVecUnaryDesc.src;
    mstxRecord.interface.mstxVecUnaryDesc.wrapper.maskMode = MaskMode::MASK_NORM;
    mstxRecord.interface.mstxVecUnaryDesc.wrapper.mask = {~0ULL, ~0ULL};
    mstxRecord.interface.mstxVecUnaryDesc.blockNum = 1;
    mstxRecord.interface.mstxVecUnaryDesc.dstBlockStride = 1;
    mstxRecord.interface.mstxVecUnaryDesc.srcBlockStride = 1;
    mstxRecord.interface.mstxVecUnaryDesc.repeatTimes = 1;
    mstxRecord.interface.mstxVecUnaryDesc.dstRepeatStride = 1;
    mstxRecord.interface.mstxVecUnaryDesc.srcRepeatStride = 1;
    return record;
}

SanitizerRecord MakeUnaryRaceRecord(uint64_t serialNo, uint64_t addr) {
    SanitizerRecord record{};
    record.version = RecordVersion::KERNEL_RECORD;
    auto &kernelRecord = record.payload.kernelRecord;
    kernelRecord.recordType = RecordType::UNARY_OP;
    kernelRecord.blockType = BlockType::AIVEC;
    kernelRecord.serialNo = serialNo;
    auto &unaryOpRecord = kernelRecord.payload.unaryOpRecord;
    unaryOpRecord.location.blockId = 0;
    unaryOpRecord.vectorMask = {~0ULL, ~0ULL};
    unaryOpRecord.maskMode = MaskMode::MASK_NORM;
    unaryOpRecord.dst = addr;
    unaryOpRecord.dstBlockNum = 1;
    unaryOpRecord.dstBlockSize = 32;
    unaryOpRecord.dstBlockStride = 1;
    unaryOpRecord.dstRepeatStride = 1;
    unaryOpRecord.dstDataBits = 8;
    unaryOpRecord.repeat = 1;
    return record;
}

std::shared_ptr<Checker> MakeRecordingChecker(const std::shared_ptr<RecordingSanitizer> &memChecker,
    const std::shared_ptr<RecordingSanitizer> &raceChecker, const std::shared_ptr<RecordingSanitizer> &syncChecker,
    const std::shared_ptr<RecordingSanitizer> &registerChecker = nullptr) {
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true, .syncCheck = true};
    config.registerCheck = registerChecker != nullptr;
    auto checker = std::make_shared<Checker>(config, false);
    checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)] = memChecker;
    checker->sanitizerArr_[static_cast<size_t>(ToolType::RACECHECK)] = raceChecker;
    checker->sanitizerArr_[static_cast<size_t>(ToolType::SYNCCHECK)] = syncChecker;
    if (registerChecker != nullptr) {
        checker->sanitizerArr_[static_cast<size_t>(ToolType::REGISTERCHECK)] = registerChecker;
    }

    SetCheckerContext(*checker, DeviceType::ASCEND_910B1, KernelType::AICUBE, 3);
    return checker;
}

TEST(Checker, incomplete_record_disables_race_sync_and_initcheck) {
    for (int mode = 0; mode < 3; ++mode) {
        const bool incomplete = mode != 0;
        const bool batch = mode == 2;
        SCOPED_TRACE(::testing::Message() << "incomplete=" << incomplete << ", batch=" << batch);
        auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
        auto registerChecker = std::make_shared<RecordingSanitizer>();
        auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker, registerChecker);
        checker->config_.initCheck = true;
        RuntimeContext::Instance().kernelDecodeState_->recordIncomplete = incomplete;
        if (batch) {
            checker->Do(std::vector<SanitizerRecord>{
                MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 23),
                MakeKernelFinishRecord()});
        } else {
            checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 23));
            checker->Do(MakeKernelFinishRecord());
        }
        RuntimeContext::Instance().kernelDecodeState_->recordIncomplete = false;

        EXPECT_EQ(memChecker->records.size(), 2U);
        EXPECT_EQ(memChecker->initCheckDisabled, incomplete);
        EXPECT_EQ(registerChecker->records.size(), 2U);
        EXPECT_EQ(raceChecker->records.empty(), incomplete);
        EXPECT_EQ(syncChecker->records.empty(), incomplete);
    }
}

TEST(Checker, host_backtrace_expect_owned_copy_until_async_consumption)
{
    for (bool batch : {false, true}) {
        auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
        auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);
        std::string stack = "/tmp/app(main+0x10) [0x1234]";
        const std::string expected = stack;
        auto record = MakeMemoryRecord();
        record.payload.memoryRecord.backtrace = stack.c_str();
        if (batch) {
            checker->Do(std::vector<SanitizerRecord>{record});
        } else {
            checker->Do(record);
        }
        // 消费线程等待 finish；在此期间覆盖原始栈存储。
        std::fill(stack.begin(), stack.end(), 'x');
        checker->Do(MakeKernelFinishRecord());
        checker->Finish();
        for (const auto &consumer : {memChecker, raceChecker, syncChecker}) {
            ASSERT_EQ(consumer->backtraces.size(), 2U);
            EXPECT_EQ(consumer->backtraces.front(), expected);
        }
    }
}

TEST(Checker, filters_only_mem_and_race_consumers_on_single_record) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);

    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1));
    checker->Do(MakeKernelFinishRecord());

    for (const auto &consumer : {memChecker, raceChecker, syncChecker}) {
        ASSERT_EQ(consumer->consumedEvents.size(), 2U);
    }
    for (const auto &consumer : {memChecker, raceChecker}) {
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
        ASSERT_EQ(consumer->consumedEvents[1].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[1][0].type, EventType::SANITIZER_CONTROL_EVENT);
    }
    ASSERT_EQ(syncChecker->consumedEvents[0].size(), 1U);
    EXPECT_EQ(syncChecker->consumedEvents[0][0].type, EventType::MEM_EVENT);
    ASSERT_EQ(syncChecker->consumedEvents[1].size(), 1U);
    EXPECT_EQ(syncChecker->consumedEvents[1][0].type, EventType::SANITIZER_CONTROL_EVENT);
    EXPECT_EQ(syncChecker->checkRecordCount, 2U);
}

TEST(Checker, filters_private_events_in_batch_and_preserves_order_for_other_consumers) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);

    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 1),
        MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 2),
        MakeKernelFinishRecord(),
    });

    for (const auto &consumer : {memChecker, raceChecker, syncChecker}) {
        ASSERT_EQ(consumer->consumedEvents.size(), 3U);
    }
    for (const auto &consumer : {memChecker, raceChecker}) {
        ASSERT_EQ(consumer->consumedEvents[0].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[0][0].serialNo, 1U);
        EXPECT_TRUE(consumer->consumedEvents[1].empty());
    }
    ASSERT_EQ(syncChecker->consumedEvents[0].size(), 1U);
    ASSERT_EQ(syncChecker->consumedEvents[1].size(), 1U);
    EXPECT_EQ(syncChecker->consumedEvents[0][0].serialNo, 1U);
    EXPECT_EQ(syncChecker->consumedEvents[1][0].serialNo, 2U);
    for (const auto &consumer : {memChecker, raceChecker, syncChecker}) {
        ASSERT_EQ(consumer->consumedEvents[2].size(), 1U);
        EXPECT_EQ(consumer->checkRecordCount, 3U);
    }
}

TEST(Checker, filtering_compacts_only_private_slice_and_preserves_shared_events_and_next_offset) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto registerChecker = std::make_shared<RecordingSanitizer>();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker, registerChecker);
    ParseTask task{};
    task.ctx.deviceInfo.device = DeviceType::ASCEND_910B1;
    task.records = {MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1),
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 2), MakeKernelFinishRecord()};
    auto out = checker->ParseRecords(std::move(task));
    ASSERT_EQ(out.events.size(), 3U);
    const auto retained = out.events[1];
    out.events.insert(out.events.begin() + 1, retained);
    out.eventOffsets = {0, 2, 3, 4};

    checker->DispatchParsed(out);

    for (const auto &consumer : {memChecker, raceChecker, syncChecker, registerChecker}) {
        ASSERT_EQ(consumer->consumedEvents.size(), 3U);
        ASSERT_EQ(consumer->consumedEvents[1].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[1][0].serialNo, 2U);
        ASSERT_EQ(consumer->consumedEvents[2].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[2][0].type, EventType::SANITIZER_CONTROL_EVENT);
    }
    for (const auto &consumer : {memChecker, raceChecker}) {
        ASSERT_EQ(consumer->consumedEvents[0].size(), 1U);
        EXPECT_EQ(consumer->consumedEvents[0][0].serialNo, 2U);
    }
    for (const auto &consumer : {syncChecker, registerChecker}) {
        ASSERT_EQ(consumer->consumedEvents[0].size(), 2U);
        EXPECT_EQ(consumer->consumedEvents[0][0].serialNo, 1U);
        EXPECT_EQ(consumer->consumedEvents[0][1].serialNo, 2U);
    }
}

TEST(Checker, consumer_thread_reuses_filter_storage_across_raw_batches_without_mutating_shared_input) {
    Config config{.defaultCheck = true, .memCheck = true, .syncCheck = true};
    Checker checker(config, false);
    auto memChecker = std::make_shared<RecordingSanitizer>();
    auto syncChecker = std::make_shared<RecordingSanitizer>();
    checker.sanitizerArr_[0] = memChecker;
    checker.sanitizerArr_[2] = syncChecker;
    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
    std::array<std::shared_ptr<const RawBatch>, 2> batches;
    for (size_t i = 0; i < batches.size(); ++i) {
        std::vector<SanEvent> events(i == 0 ? 129 : 2);
        for (size_t j = 0; j < events.size(); ++j) {
            auto &event = events[j];
            event.type = EventType::MEM_EVENT;
            event.loc.blockType = j == 0 ? BlockType::AICUBE : BlockType::AIVEC;
            event.pipe = PipeType::PIPE_S_CAL;
            event.eventInfo.memInfo.memType = MemType::UB;
            event.eventInfo.memInfo.opType = AccessType::WRITE;
            event.serialNo = j;
        }
        const auto count = events.size();
        batches[i] = std::make_shared<const RawBatch>(RawBatch{
            {MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, i + 1)},
            {0, count}, std::move(events)});
        for (uint8_t consumer : {uint8_t{0}, uint8_t{2}}) {
            WorkArgs args{};
            args.eventType = BroadcastEvent::KERNEL_BLOCK_ARRIVED;
            args.rawBatch = batches[i];
            checker.EnqueueWork(consumer, std::move(args));
        }
        checker.CaptureMemcheckCompletion().get();
    }
    checker.Finish();
    ASSERT_EQ(memChecker->rangePointers.size(), 2U);
    EXPECT_EQ(memChecker->rangePointers[0], memChecker->rangePointers[1]);
    ASSERT_EQ(memChecker->consumedEvents.size(), 2U);
    EXPECT_EQ(memChecker->consumedEvents[0].size(), 128U);
    EXPECT_EQ(memChecker->consumedEvents[1].size(), 1U);
    ASSERT_EQ(syncChecker->consumedEvents.size(), 2U);
    for (size_t i = 0; i < batches.size(); ++i) {
        const auto &raw = *batches[i];
        EXPECT_EQ(raw.events.size(), i == 0 ? 129U : 2U);
        EXPECT_EQ(raw.eventOffsets, (std::vector<size_t>{0, raw.events.size()}));
        EXPECT_EQ(syncChecker->rangePointers[i], raw.events.data());
        ASSERT_EQ(syncChecker->consumedEvents[i].size(), raw.events.size());
        for (size_t j = 0; j < raw.events.size(); ++j) {
            EXPECT_EQ(raw.events[j].serialNo, j);
            EXPECT_EQ(raw.events[j].loc.blockType, j == 0 ? BlockType::AICUBE : BlockType::AIVEC);
            EXPECT_EQ(syncChecker->consumedEvents[i][j].serialNo, j);
        }
        ASSERT_FALSE(memChecker->consumedEvents[i].empty());
        EXPECT_EQ(memChecker->consumedEvents[i].front().serialNo, 1U);
        EXPECT_NE(memChecker->rangePointers[i], raw.events.data());
    }
}

TEST(Checker, event_range_borrows_work_buffer_and_preserves_empty_records_and_boundaries) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);
    WorkArgs args{};
    std::vector<SanEvent> events(3);
    auto &first = events[0];
    first.type = EventType::MEM_EVENT;
    first.loc.blockType = BlockType::AIVEC;
    first.pipe = PipeType::PIPE_S_CAL;
    first.eventInfo.memInfo.memType = MemType::UB;
    first.eventInfo.memInfo.opType = AccessType::WRITE;
    first.serialNo = 17;
    events[1] = first;
    events[1].serialNo = 18;
    events[2].type = EventType::SANITIZER_CONTROL_EVENT;
    const auto *source = events.data();
    args.rawBatch = std::make_shared<const RawBatch>(
        RawBatch{{MakeMemoryRecord(), MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 17),
                     MakeKernelFinishRecord()},
            {0, 0, 2, 3}, std::move(events)});
    uint64_t removed = 0;

    for (const auto &[tool, consumer] :
        std::array<std::pair<ToolType, std::shared_ptr<RecordingSanitizer>>, 3>{{{ToolType::MEMCHECK, memChecker},
            {ToolType::RACECHECK, raceChecker}, {ToolType::SYNCCHECK, syncChecker}}}) {
        std::vector<SanEvent> filteredEvents;
        checker->ConsumeKernelBlock(static_cast<uint8_t>(tool), args, removed, filteredEvents);

        ASSERT_EQ(consumer->consumedEvents.size(), 3U);
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
        ASSERT_EQ(consumer->consumedEvents[1].size(), 2U);
        EXPECT_EQ(consumer->consumedEvents[1][0].serialNo, 17U);
        EXPECT_EQ(consumer->consumedEvents[1][1].serialNo, 18U);
        ASSERT_EQ(consumer->rangePointers.size(), 3U);
        EXPECT_EQ(consumer->rangePointers[0], source);
        EXPECT_EQ(consumer->rangePointers[1], source);
        EXPECT_EQ(consumer->rangePointers[2], source + 2);
        EXPECT_EQ(consumer->checkRecordCount, 3U);
    }
}

TEST(Checker, address_consumer_filters_before_init_pipeline_replay) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::UB));
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = false, .initCheck = true};
    Checker checker(config, false);

    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AICUBE);

    checker.Do(MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1));
    checker.Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 2));
    checker.Do(MakeKernelFinishRecord());

    auto addressSanitizer =
        std::dynamic_pointer_cast<AddressSanitizer>(checker.sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
    ASSERT_NE(addressSanitizer, nullptr);
    ASSERT_EQ(addressSanitizer->replayedRecords_.size(), 1U);
    EXPECT_EQ(addressSanitizer->replayedRecords_[0].serialNo, 2U);
    EXPECT_EQ(addressSanitizer->replayedEventCount_, 1U);
}

TEST(Checker, init_replay_merges_in_callback_order_and_clears_between_kernels) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::UB));
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = false, .initCheck = true};
    Checker checker(config, false);
    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
    auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
        checker.sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
    ASSERT_NE(asan, nullptr);

    checker.Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 11, 0x1000));
    checker.Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 12, 0x1001));
    checker.Do(MakeKernelFinishRecord());
    ASSERT_EQ(asan->replayedRecords_.size(), 1U);
    EXPECT_EQ(asan->replayedRecords_[0].dstAddr, 0x1000U);
    EXPECT_EQ(asan->replayedRecords_[0].memSize, 2U);
    EXPECT_EQ(asan->replayedRecords_[0].serialNo, 11U);
    EXPECT_EQ(asan->replayedEventCount_, 2U);

    KernelSummary next{};
    next.kernelType = KernelType::AIVEC;
    next.blockDim = 1;
    checker.SetKernelInfo(next);
    EXPECT_TRUE(asan->replayedRecords_.empty());
    EXPECT_EQ(asan->replayedEventCount_, 0U);
    checker.Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 21, 0x1002));
    checker.Do(MakeKernelFinishRecord());
    ASSERT_EQ(asan->replayedRecords_.size(), 1U);
    EXPECT_EQ(asan->replayedRecords_[0].memSize, 1U);
    EXPECT_EQ(asan->replayedRecords_[0].serialNo, 21U);
    EXPECT_EQ(asan->replayedEventCount_, 1U);
}

TEST(Checker, keeps_mstx_tensor_events_for_original_consumer_processing) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);

    checker->Do(std::vector<SanitizerRecord>{MakeMstxTensorRecord(), MakeKernelFinishRecord()});

    for (const auto &consumer : {memChecker, raceChecker}) {
        ASSERT_EQ(consumer->consumedEvents.size(), 2U);
        ASSERT_EQ(consumer->consumedEvents[0].size(), 2U);
        EXPECT_EQ(consumer->consumedEvents[0][0].type, EventType::MEM_EVENT);
        EXPECT_EQ(consumer->consumedEvents[0][1].type, EventType::MEM_EVENT);
    }
}

TEST(Checker, clears_pathway_count_when_finish_precheck_rejects_record) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);
    memChecker->allowProcess = false;

    std::vector<SanEvent> events;
    uint64_t removedPathwayEventCount = 3;
    checker->ConsumeRecord(
        static_cast<uint8_t>(ToolType::MEMCHECK), MakeKernelFinishRecord(), events, removedPathwayEventCount);

    EXPECT_EQ(removedPathwayEventCount, 0U);
    EXPECT_TRUE(memChecker->records.empty());
}

TEST(Checker, memory_record_reaches_consumer_without_pathway_filter) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);

    SanEvent retainedEvent{};
    retainedEvent.serialNo = 17;
    retainedEvent.type = EventType::MEM_EVENT;
    retainedEvent.pipe = PipeType::PIPE_S_CAL;
    retainedEvent.eventInfo.memInfo.memType = MemType::UB;
    retainedEvent.eventInfo.memInfo.opType = AccessType::WRITE;
    TimeInfoPool timeInfoPool;
    retainedEvent.timeInfo = timeInfoPool.Alloc(VectorTime{1, 2, 3});
    std::vector<SanEvent> events{retainedEvent};
    constexpr uint64_t removedPathwayEventCount = 9;
    uint64_t removed = removedPathwayEventCount;

    checker->ConsumeRecord(static_cast<uint8_t>(ToolType::MEMCHECK), MakeMemoryRecord(), events, removed);

    EXPECT_EQ(removed, removedPathwayEventCount);
    ASSERT_EQ(events.size(), 1U);
    EXPECT_EQ(events[0].serialNo, retainedEvent.serialNo);
    EXPECT_EQ(events[0].type, retainedEvent.type);
    EXPECT_EQ(events[0].pipe, retainedEvent.pipe);
    EXPECT_EQ(events[0].eventInfo.memInfo.memType, retainedEvent.eventInfo.memInfo.memType);
    EXPECT_EQ(events[0].eventInfo.memInfo.opType, retainedEvent.eventInfo.memInfo.opType);
    ASSERT_NE(events[0].timeInfo, nullptr);
    EXPECT_EQ(*events[0].timeInfo, *retainedEvent.timeInfo);
    ASSERT_EQ(memChecker->consumedEvents.size(), 1U);
    ASSERT_EQ(memChecker->consumedEvents[0].size(), 1U);
    EXPECT_EQ(memChecker->consumedEvents[0][0].serialNo, retainedEvent.serialNo);
}

TEST(Checker, address_consumer_filters_real_memcheck_path_without_suppressing_other_events) {
    std::stringstream ss;
    auto checker = MakeRealChecker(Config{.defaultCheck = true, .memCheck = true}, ss, KernelType::AICUBE);

    // Both stores target unregistered UB. The AICUBE event is filtered by the
    // pathway rule; the AIVEC event must still reach AddressSanitizer.
    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1, 0x100000));
    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::UB, 2, 0x200000));
    checker->Do(MakeKernelFinishRecord());

    const std::string message = ss.str();
    EXPECT_EQ(message.find("serialNo:1"), std::string::npos);
    EXPECT_NE(message.find("serialNo:2"), std::string::npos);
    ASSERT_NE(message.find("illegal write of size 1"), std::string::npos);
    EXPECT_EQ(message.find("illegal write of size 1"), message.rfind("illegal write of size 1"));
}

TEST(Checker, register_mapping_uses_normal_bounds_and_is_removed_after_free) {
    constexpr uint64_t base = 0x8000;
    struct Mode {
        bool batch;
        bool isKernelWithDBI;
    };
    const Mode modes[] = {{false, false}, {false, true}, {true, false}, {true, true}};
    for (const auto &mode : modes) {
        const bool batch = mode.batch;
        SCOPED_TRACE(batch);
        SCOPED_TRACE(mode.isKernelWithDBI);
        Config config{.defaultCheck = true, .memCheck = true};
        config.outOfBoundCheck = true;
        std::stringstream output;
        auto checker = MakeRealChecker(config, output, KernelType::MIX);
        KernelSummary summary{};
        summary.kernelType = KernelType::MIX;
        summary.blockDim = 2;
        summary.isKernelWithDBI = mode.isKernelWithDBI;
        checker->SetKernelInfo(summary);

        auto deviceAccess = [](RecordType type, uint64_t addr, uint64_t serialNo, uint16_t blockId) {
            auto record = MakeScalarRecord(type, BlockType::AICUBE, AddressSpace::GM, serialNo, addr);
            auto &access = record.payload.kernelRecord.payload.loadStoreRecord;
            access.size = 8;
            access.location.blockId = blockId;
            return record;
        };
        auto gmStore = MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 5, 0x1000);
        gmStore.payload.kernelRecord.payload.loadStoreRecord.size = 4;
        auto overlapping = gmStore;
        overlapping.payload.kernelRecord.serialNo = 6;
        overlapping.payload.kernelRecord.payload.loadStoreRecord.location.blockId = 1;
        auto allocation = MakeMemoryRecord();
        allocation.payload.memoryRecord.side = MemOpSide::HOST;
        checker->Do(allocation);
        auto mapping = allocation;
        mapping.payload.memoryRecord.dstAddr = base;
        mapping.payload.memoryRecord.memSize = 32;
        mapping.payload.memoryRecord.infoSrc = MemInfoSrc::BYPASS;
        mapping.payload.memoryRecord.infoDesc = MemInfoDesc::REGISTER_MAPPING;
        checker->Do(mapping);
        SubmitRecords(*checker,
            {deviceAccess(RecordType::ST_DEV, base, 1, 0), deviceAccess(RecordType::ST_DEV, base, 2, 1),
                deviceAccess(RecordType::ST_DEV, base + 28, 3, 0), deviceAccess(RecordType::ST_DEV, base + 64, 4, 0),
                gmStore, overlapping, deviceAccess(RecordType::LD_DEV, base, 7, 1), MakeKernelFinishRecord()},
            batch);
        EXPECT_NE(
            output.str().find("====== ERROR: illegal write of size 4\n======    at 0x801c on GM"), std::string::npos)
            << output.str();
        EXPECT_EQ(GetDetectInfoNum(output.str(), "illegal read"), 0) << output.str();
        EXPECT_EQ(GetDetectInfoNum(output.str(), "illegal write of size 8"), 1) << output.str();
        EXPECT_NE(output.str().find("at 0x8040 on GM"), std::string::npos) << output.str();
        EXPECT_EQ(GetDetectInfoNum(output.str(), "out of bounds of size 4"), 1) << output.str();
        EXPECT_EQ(GetDetectInfoNum(output.str(), "out of bounds of size 8"), 1) << output.str();
        EXPECT_NE(
            output.str().find("====== WARNING: out of bounds of size 8\n======    at 0x8000 on GM"), std::string::npos)
            << output.str();

        mapping.payload.memoryRecord.type = MemOpType::FREE;
        mapping.payload.memoryRecord.memSize = 0;
        checker->Do(mapping);
        SetCheckerContext(*checker, DeviceType::ASCEND_910B1, KernelType::MIX, 1);
        checker->SetKernelInfo(summary);
        SubmitRecords(*checker, {deviceAccess(RecordType::LD_DEV, base, 8, 0), MakeKernelFinishRecord()}, batch);
        EXPECT_NE(
            output.str().find("====== ERROR: illegal read of size 8\n======    at 0x8000 on GM"), std::string::npos)
            << output.str();
        checker->Finish();
    }
}

TEST(Checker, dbi_initcheck_uses_register_mapping_store_record) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::GM));
    constexpr uint64_t controlBase = 0x8000;
    constexpr uint64_t controlSize = 32;
    constexpr uint64_t readSize = 8;
    for (bool batch : {false, true}) {
        for (bool reportStore : {false, true}) {
            SCOPED_TRACE(batch);
            SCOPED_TRACE(reportStore);
            std::stringstream output;
            auto checker = MakeRealChecker(Config{.defaultCheck = true, .initCheck = true}, output, KernelType::MIX);
            KernelSummary summary{};
            summary.kernelType = KernelType::MIX;
            summary.blockDim = 2;
            summary.isKernelWithDBI = true;
            checker->SetKernelInfo(summary);

            auto allocation = MakeMemoryRecord();
            allocation.payload.memoryRecord.side = MemOpSide::HOST;
            checker->Do(allocation);
            auto mapping = allocation;
            mapping.payload.memoryRecord.dstAddr = controlBase;
            mapping.payload.memoryRecord.memSize = controlSize;
            mapping.payload.memoryRecord.infoSrc = MemInfoSrc::BYPASS;
            mapping.payload.memoryRecord.infoDesc = MemInfoDesc::REGISTER_MAPPING;
            checker->Do(mapping);
            if (reportStore) {
                auto init = mapping;
                init.payload.memoryRecord.type = MemOpType::STORE;
                checker->Do(init);
            }

            auto controlRead = MakeScalarRecord(
                RecordType::LD_DEV, BlockType::AICUBE, AddressSpace::GM, 1, controlBase + controlSize - readSize);
            controlRead.payload.kernelRecord.payload.loadStoreRecord.size = readSize;
            auto ordinaryRead = MakeScalarRecord(
                RecordType::LOAD, BlockType::AICUBE, AddressSpace::GM, 2, allocation.payload.memoryRecord.dstAddr);
            SubmitRecords(*checker, {controlRead, ordinaryRead, MakeKernelFinishRecord()}, batch);

            EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), reportStore ? 1 : 2) << output.str();
            EXPECT_EQ(output.str().find("at 0x8018 on GM") != std::string::npos, !reportStore) << output.str();
            EXPECT_NE(output.str().find("at 0x1000 on GM"), std::string::npos) << output.str();
        }
    }
}

TEST(Checker, address_consumer_reports_real_mstx_tensor_bounds_error) {
    std::stringstream ss;
    auto checker = MakeRealChecker(Config{.defaultCheck = true, .memCheck = true}, ss, KernelType::AIVEC);

    // The descriptor advertises one byte while the parsed vector operation is
    // one 32-byte block, so the real local-tensor bounds path must report both
    // the source read and destination write.
    checker->Do(std::vector<SanitizerRecord>{MakeMstxTensorRecord(), MakeKernelFinishRecord()});

    const std::string message = ss.str();
    EXPECT_NE(message.find("illegal read of size 31"), std::string::npos);
    EXPECT_NE(message.find("illegal write of size 31"), std::string::npos);
}

TEST(Checker, race_consumer_keeps_real_unfiltered_aivec_race) {
    std::stringstream ss;
    auto checker = MakeRealChecker(Config{.raceCheck = true}, ss, KernelType::AIVEC);

    checker->Do(MakeUnaryRaceRecord(1, 0x1000));
    checker->Do(MakeUnaryRaceRecord(2, 0x1000));
    checker->Do(MakeKernelFinishRecord());

    EXPECT_NE(ss.str().find("Potential WAW hazard detected"), std::string::npos) << ss.str();
}

TEST(Checker, race_consumer_filters_real_target_pathway_before_race_algorithm) {
    std::stringstream ss;
    auto checker = MakeRealChecker(Config{.raceCheck = true}, ss, KernelType::AICUBE);

    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1, 0x1000));
    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 2, 0x1000));
    checker->Do(MakeKernelFinishRecord());

    EXPECT_EQ(ss.str().find("Potential"), std::string::npos);
}

TEST(Checker, register_consumer_receives_original_pathway_input) {
    auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
    auto registerChecker = std::make_shared<RecordingSanitizer>();
    auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker, registerChecker);

    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1), MakeKernelFinishRecord()});

    for (const auto &consumer : {memChecker, raceChecker}) {
        ASSERT_EQ(consumer->consumedEvents.size(), 2U);
        EXPECT_TRUE(consumer->consumedEvents[0].empty());
    }
    ASSERT_EQ(registerChecker->consumedEvents.size(), 2U);
    ASSERT_EQ(registerChecker->consumedEvents[0].size(), 1U);
    EXPECT_EQ(registerChecker->consumedEvents[0][0].type, EventType::MEM_EVENT);
    EXPECT_EQ(registerChecker->consumedEvents[0][0].serialNo, 1U);
}

std::string ReadLogFile(FILE *file) {
    if (file == nullptr || std::fflush(file) != 0 || std::fseek(file, 0, SEEK_END) != 0) {
        return {};
    }
    const long size = std::ftell(file);
    if (size <= 0 || std::fseek(file, 0, SEEK_SET) != 0) {
        return {};
    }
    std::string contents(static_cast<size_t>(size), '\0');
    const size_t readSize = std::fread(&contents[0], 1, contents.size(), file);
    contents.resize(readSize);
    return contents;
}

TEST(Checker, pathway_summary_is_independent_per_consumer_and_cleared_per_kernel) {
    Log *log = Log::GetLog();
    FILE *capture = std::tmpfile();
    ASSERT_NE(capture, nullptr);
    FILE *oldFile = log->fp_;
    const std::string oldKernelName = RuntimeContext::Instance().kernelNameDisplay;
    log->fp_ = capture;

    RuntimeContext::Instance().kernelNameDisplay = "pathway-filter-first";
    {
        auto [memChecker, raceChecker, syncChecker] = MakeRecordingSanitizers();
        auto checker = MakeRecordingChecker(memChecker, raceChecker, syncChecker);

        // Give the two consumers different precheck outcomes so a shared
        // counter would be observable in the summary lines. The first
        // kernel has two matching events for AddressSanitizer and none for
        // RaceSanitizer.
        raceChecker->allowProcess = false;
        checker->Do(std::vector<SanitizerRecord>{
            MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 1),
            MakeScalarRecord(RecordType::STORE, BlockType::AICUBE, AddressSpace::UB, 2),
            MakeKernelFinishRecord(),
        });

        RuntimeContext::Instance().kernelNameDisplay = "pathway-filter-second";
        KernelSummary kernelInfo{};
        kernelInfo.kernelType = KernelType::AICUBE;
        kernelInfo.blockDim = 1;
        checker->SetKernelInfo(kernelInfo);
        // No pathway event is sent for the second kernel: its finish must
        // still emit a zero summary exactly once for each consumer.
        checker->Do(MakeKernelFinishRecord());
    }

    const std::string logs = ReadLogFile(capture);
    log->fp_ = oldFile;
    std::fclose(capture);
    RuntimeContext::Instance().kernelNameDisplay = oldKernelName;

    for (const auto *consumer : {"AddressSanitizer", "RaceSanitizer"}) {
        EXPECT_EQ(GetDetectInfoNum(logs, "consumer:" + std::string(consumer)), 2U);
    }
    const struct {
        const char *consumer;
        const char *kernel;
        uint64_t removedEvents;
    } expected[] = {
        {"AddressSanitizer", "pathway-filter-first", 2},
        {"RaceSanitizer", "pathway-filter-first", 0},
        {"AddressSanitizer", "pathway-filter-second", 0},
        {"RaceSanitizer", "pathway-filter-second", 0},
    };
    for (const auto &summary : expected) {
        const std::string prefix =
            "consumer:" + std::string(summary.consumer) + ", kernel:" + summary.kernel + ", deviceId:3";
        EXPECT_EQ(GetDetectInfoNum(logs, prefix), 1U);
        EXPECT_NE(logs.find(prefix + ", deviceType:"), std::string::npos);
        EXPECT_NE(logs.find(prefix + ", deviceType:2, removed events:" + std::to_string(summary.removedEvents)),
            std::string::npos);
    }
}

TEST(Checker, set_multi_detect_then_fake_record_run_single_data_expect_normal) {
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);
    SanitizerRecord kernelSanRecord = CreateKernelSanRecord();
    checker->Do(kernelSanRecord);
    checker->Finish();
    size_t matchCnt = GetDetectInfoNum(ss.str());
    ASSERT_EQ(matchCnt, 0);
    if (auto func = std::dynamic_pointer_cast<AddressSanitizer>(
        checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)])) {
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 0);
    }
}

TEST(Checker, set_multi_detect_then_fake_many_records_and_run_parallel_expect_normal)
{
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);

    SanitizerRecord kernelSanRecord = CreateKernelSanRecord();
    constexpr int repeatTimes = 10000;
    for (int i = 0; i < repeatTimes; i++) {
        checker->Do(kernelSanRecord);
    }
    SanitizerRecord lastSanRecord = CreateKernelSanRecord();
    lastSanRecord.payload.kernelRecord.recordType = RecordType::KERNEL_FINISH;
    checker->Do(lastSanRecord);
    size_t matchCnt = GetDetectInfoNum(ss.str());
    ASSERT_EQ(matchCnt, 0);
    checker->Finish();
    if (auto func = std::dynamic_pointer_cast<AddressSanitizer>(
        checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)])) {
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 0);
    }
}

TEST(Checker, set_multi_detect_then_no_finish_record_and_run_parallel_expect_private_queue_empty)
{
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);
    SanitizerRecord kernelSanRecord = CreateKernelSanRecord();

    constexpr int repeatTimes = 1000;
    for (int i = 0; i < repeatTimes; i++) {
        checker->Do(kernelSanRecord);
    }
    checker->Finish();
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (checker->sanitizerArr_[i] != nullptr) {
            ASSERT_TRUE(checker->workerArgs_[i].empty());
        }
    }
}

namespace {
Sanitizer::UnaryOpRecord GenUnaryOpRecord()
{
    Sanitizer::UnaryOpRecord unaryOpRecord = {
        .dst = 0x102,
        .src = 0x204,
        .location = {1, 0, 21},
        .vectorMask = {0xffffffffffffffff, 0xffffffffffffffff},
        .dstBlockSize = 4,
        .srcBlockSize = 4,
        .dstBlockStride = 1,
        .srcBlockStride = 1,
        .dstRepeatStride = 8,
        .srcRepeatStride = 8,
        .repeat = 1,
        .dstBlockNum = 8,
        .srcBlockNum = 8,
        .dstDataBits = 16,
        .srcDataBits = 32,
        .maskMode = MaskMode::MASK_NORM,
        .instrName = InstrName::NONE
    };
    return unaryOpRecord;
}
}  // namespace

TEST(Checker, test_element_alignment_for_310p_expect_no_misalignment)
{
    std::stringstream ss;

    Config config{};
    config.defaultCheck = true;
    config.memCheck = true;
    config.raceCheck = false;

    auto checker = std::make_shared<Checker>(config, false);
    checker->SetDetectionInfo(LogLv::WARN, ss);
    DeviceInfoSummary deviceInfo = {};
    deviceInfo.device = DeviceType::ASCEND_310P;
    checker->SetDeviceInfo(deviceInfo);
    SanitizerRecord record;
    record.version = Sanitizer::RecordVersion::KERNEL_RECORD;
    auto &kernelRecord = record.payload.kernelRecord;
    kernelRecord.recordType = Sanitizer::RecordType::UNARY_OP;
    kernelRecord.blockType = Sanitizer::BlockType::AICORE;
    kernelRecord.payload.unaryOpRecord = std::move(GenUnaryOpRecord());
    checker->Do(record);
    kernelRecord.payload.unaryOpRecord.dstDataBits = 8;
    kernelRecord.payload.unaryOpRecord.dst = 0x101;
    kernelRecord.payload.unaryOpRecord.maskMode = MaskMode::MASK_COUNT;
    kernelRecord.payload.unaryOpRecord.vectorMask = {0x10, 0x0};
    checker->Do(record);
    kernelRecord.recordType = RecordType::BLOCK_FINISH;
    checker->Do(record);
    kernelRecord.recordType = RecordType::KERNEL_FINISH;
    checker->Do(record);
    checker->Finish();
    ASSERT_EQ(ss.str().find("misalign"), std::string::npos);
}

TEST(Checker, test_element_alignment_for_910b_expect_misalignment)
{
    std::stringstream ss;

    Config config{};
    config.defaultCheck = true;
    config.memCheck = true;
    config.raceCheck = false;

    auto checker = std::make_shared<Checker>(config, false);
    checker->SetDetectionInfo(LogLv::WARN, ss);
    DeviceInfoSummary deviceInfo = {};
    deviceInfo.device = DeviceType::ASCEND_910B1;
    checker->SetDeviceInfo(deviceInfo);
    SanitizerRecord record;
    record.version = Sanitizer::RecordVersion::KERNEL_RECORD;
    auto &kernelRecord = record.payload.kernelRecord;
    kernelRecord.recordType = Sanitizer::RecordType::UNARY_OP;
    kernelRecord.blockType = Sanitizer::BlockType::AICORE;
    kernelRecord.payload.unaryOpRecord = std::move(GenUnaryOpRecord());
    checker->Do(record);
    kernelRecord.recordType = RecordType::BLOCK_FINISH;
    checker->Do(record);
    kernelRecord.recordType = RecordType::KERNEL_FINISH;
    checker->Do(record);
    checker->Finish();
    ASSERT_NE(ss.str().find("misalign"), std::string::npos);
}

TEST(Checker, test_online_mem_check_expect_got_error)
{
    std::stringstream ss;

    Config config{};
    config.defaultCheck = true;
    config.memCheck = true;
    config.raceCheck = false;

    auto checker = std::make_shared<Checker>(config, false);
    checker->SetDetectionInfo(LogLv::WARN, ss);
    DeviceInfoSummary deviceInfo = {};
    deviceInfo.device = DeviceType::ASCEND_910B1;
    checker->SetDeviceInfo(deviceInfo);
    SanitizerRecord record;
    record.version = Sanitizer::RecordVersion::KERNEL_RECORD;
    auto &kernelRecord = record.payload.kernelRecord;
    kernelRecord.recordType = Sanitizer::RecordType::ONLINE_ERROR;
    kernelRecord.blockType = Sanitizer::BlockType::AICORE;
    Sanitizer::KernelErrorRecord errorRecord{};
    errorRecord.errorNum = 1;
    errorRecord.recordType = RecordType::SIMT_STG;
    errorRecord.recordSize = sizeof(SimtLoadStoreRecord);
    KernelErrorDesc errorDesc{};
    errorDesc.errorType = KernelErrorType::ILLEGAL_ADDR_WRITE;
    errorDesc.location.pc = 0x12;
    errorDesc.location.fileNo = 12;
    errorDesc.location.lineNo = 15;
    errorDesc.payload.illegalDesc.illegalSize = 10;
    errorDesc.payload.illegalDesc.addr = 0x100;
    errorDesc.space = Sanitizer::AddressSpace::GM;
    errorRecord.kernelErrorDesc = &errorDesc;
    SimtLoadStoreRecord simtRecord{};
    errorRecord.record = reinterpret_cast<void *>(&simtRecord);

    kernelRecord.payload.kernelErrorRecord = errorRecord;
    checker->Do(record);
    checker->Finish();
    if (auto func = std::dynamic_pointer_cast<AddressSanitizer>(
        checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)])) {
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 1);
        auto errorMsg = func->errorBuffer_.GetBuffer()[0];
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 1);
    }
}

TEST(Checker, error_buffer_skip_zero_size_error_at_choke_point) {
    // 兜底：ErrorBuffer::Add 是所有 error 报告的唯一汇聚点，这里统一过滤 nBadBytes==0 的
    // 损坏/未初始化 error（覆盖 onlineError 之外的 DoMemOpRecord/align/bounds 等所有路径），
    // 防止 "illegal write of size 0" 之类的无意义误报。
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);
    if (auto func = std::dynamic_pointer_cast<AddressSanitizer>(
            checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)])) {
        // 1) 损坏/未初始化 error（nBadBytes==0）应被跳过
        ErrorMsg zeroError{};
        zeroError.auxData.blockType = BlockType::AIVEC;
        zeroError.auxData.coreId = 0;
        func->errorBuffer_.Add(zeroError);
        ASSERT_TRUE(func->errorBuffer_.GetBuffer().empty());

        // 2) 有效 error（nBadBytes>0）正常入桶并归并 aiv
        ErrorMsg validError{};
        validError.isError = true;
        validError.type = MemErrorType::ILLEGAL_ADDR_WRITE;
        validError.auxData.blockType = BlockType::AIVEC;
        validError.auxData.coreId = 0;
        validError.auxData.nBadBytes = 4;
        func->errorBuffer_.Add(validError);
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 1);
    }
}

TEST(Checker, error_buffer_keep_illegal_free_error) {
    // ILLEGAL_FREE 无字节大小语义（nBadBytes 保持构造默认值 0），
    // 不能被 nBadBytes==0 的兜底过滤误丢，否则回放/reduce 下 illegal free/double free 会漏报。
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);
    if (auto func = std::dynamic_pointer_cast<AddressSanitizer>(
            checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)])) {
        ErrorMsg illegalFree{};
        illegalFree.isError = true;
        illegalFree.type = MemErrorType::ILLEGAL_FREE;
        illegalFree.auxData.blockType = BlockType::AIVEC;
        illegalFree.auxData.coreId = 0;
        illegalFree.auxData.badAddr.addr = 0x61;
        illegalFree.auxData.space = AddressSpace::GM;
        func->errorBuffer_.Add(illegalFree);
        ASSERT_EQ(func->errorBuffer_.GetBuffer().size(), 1);
    }
}

namespace {
// 构造一条 MEMORY_RECORD，并将其 serialNo 置为 KERNEL_FINISH 的枚举值。
// 由于 SanitizerRecord.payload 是 union，KernelRecord.recordType（offset 0, uint32_t）
// 与 MemOpRecord.serialNo（offset 0, uint64_t）的低 32 位共享同一块内存。
// 若不先校验 record.version 就读取 kernelRecord.recordType，会读到 KERNEL_FINISH，
// 从而误触发 kernel 结束分支（重置 errorCounts_、打印 "Sanitizer finished"）。
SanitizerRecord CreateMemoryRecordMimickingKernelFinish() {
    SanitizerRecord record{};
    record.version = RecordVersion::MEMORY_RECORD;
    record.payload.memoryRecord.serialNo = static_cast<uint64_t>(RecordType::KERNEL_FINISH);
    record.payload.memoryRecord.type = MemOpType::MALLOC;
    record.payload.memoryRecord.dstAddr = 0x1000;
    record.payload.memoryRecord.dstSpace = AddressSpace::GM;
    record.payload.memoryRecord.memSize = 0x100;
    return record;
}
} // namespace

TEST(Checker, non_kernel_record_should_not_trigger_kernel_finish_branch) {
    // 单条：非 KERNEL_RECORD 版本的记录即使其 union 内存恰好等于 KERNEL_FINISH，
    // 也不应进入 kernel 结束分支。
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);

    constexpr uint32_t seedErrorCount = 7;
    checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)] = seedErrorCount;

    SanitizerRecord record = CreateMemoryRecordMimickingKernelFinish();
    checker->Do(record);

    // 结束分支会通过 swap 将 errorCounts_ 清零；未进入则保持 seedErrorCount。
    ASSERT_EQ(checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)], seedErrorCount);
    // DisplaySanitizerEnd 仅在结束分支调用，不应出现 "Sanitizer finished"。
    ASSERT_EQ(ss.str().find("Sanitizer finished"), std::string::npos);

    checker->Finish();
}

TEST(Checker, non_kernel_record_in_batch_should_not_trigger_kernel_finish_branch) {
    // 批量：以非 KERNEL_RECORD 记录作为 back() 时，同样不应误判为 kernel 结束。
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);

    constexpr uint32_t seedErrorCount = 7;
    checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)] = seedErrorCount;

    std::vector<SanitizerRecord> records{CreateMemoryRecordMimickingKernelFinish()};
    checker->Do(std::move(records));

    ASSERT_EQ(checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)], seedErrorCount);
    ASSERT_EQ(ss.str().find("Sanitizer finished"), std::string::npos);

    checker->Finish();
}

TEST(Checker, kernel_finish_record_still_resets_error_counts) {
    // KERNEL_RECORD + KERNEL_FINISH 仍应正常进入结束分支并清零 errorCounts_。
    std::stringstream ss;
    std::shared_ptr<Checker> checker = GetNewChecker(ss);

    constexpr uint32_t seedErrorCount = 7;
    checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)] = seedErrorCount;

    SanitizerRecord record = CreateKernelSanRecord();
    record.payload.kernelRecord.recordType = RecordType::KERNEL_FINISH;
    checker->Do(record);

    ASSERT_EQ(checker->errorCounts_[static_cast<size_t>(ToolType::MEMCHECK)], 0U);
    ASSERT_NE(ss.str().find("Sanitizer finished"), std::string::npos);

    checker->Finish();
}

TEST(Checker, private_stream_checks_access_order_and_partial_initialization) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    struct Scenario {
        RecordType first;
        RecordType second;
        uint64_t readSize;
        size_t badBytes;
    };
    const Scenario scenarios[] = {{RecordType::LOAD, RecordType::STORE, 1, 1},
        {RecordType::STORE, RecordType::LOAD, 1, 0}, {RecordType::STORE, RecordType::LOAD, 4, 3}};
    for (bool batch : {false, true}) {
        for (const auto &scenario : scenarios) {
            SCOPED_TRACE(::testing::Message() << "batch=" << batch << " badBytes=" << scenario.badBytes);
            std::stringstream output;
            auto checker = MakeRealChecker(Config{.defaultCheck = true, .initCheck = true}, output, KernelType::AIVEC);
            std::vector<SanitizerRecord> records{
                MakeScalarRecord(scenario.first, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64),
                MakeScalarRecord(scenario.second, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64)};
            for (auto &record : records) {
                if (record.payload.kernelRecord.recordType == RecordType::LOAD) {
                    record.payload.kernelRecord.payload.loadStoreRecord.size = scenario.readSize;
                }
            }
            SubmitRecords(*checker, records, batch);
            checker->CaptureMemcheckCompletion().get();
            auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
                checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
            ASSERT_NE(asan, nullptr);
            const auto &errors = asan->errorBuffer_.GetBuffer();
            ASSERT_EQ(errors.size(), scenario.badBytes == 0 ? 0U : 1U);
            if (!errors.empty()) {
                EXPECT_EQ(errors[0].errorMsg.type, MemErrorType::UNINITIALIZED_READ);
                EXPECT_EQ(errors[0].errorMsg.auxData.nBadBytes, scenario.badBytes);
                EXPECT_EQ(errors[0].errorMsg.auxData.space, AddressSpace::PRIVATE);
            }
            checker->Do(MakeKernelFinishRecord());
            EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), scenario.badBytes == 0 ? 0 : 1);
        }
    }
}

TEST(Checker, private_stream_empty_event_block_finish_still_retires_stack) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    std::stringstream output;
    auto checker = MakeRealChecker(Config{.defaultCheck = true, .initCheck = true}, output, KernelType::AIVEC);
    checker->Do(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64));
    checker->CaptureMemcheckCompletion().get();
    auto asan =
        std::dynamic_pointer_cast<AddressSanitizer>(checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
    ASSERT_NE(asan, nullptr);
    auto blockFinish = MakeKernelFinishRecord();
    blockFinish.payload.kernelRecord.recordType = RecordType::BLOCK_FINISH;
    blockFinish.payload.kernelRecord.blockType = BlockType::AIVEC;
    ASSERT_TRUE(asan->CheckRecordBeforeProcess(blockFinish));
    const std::vector<SanEvent> empty;
    asan->DoEvents(blockFinish, EventRange(empty));
    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64), MakeKernelFinishRecord()});

    EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 1) << output.str();
}

TEST(Checker, private_stream_kernel_start_resets_stack_without_block_finish) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    std::stringstream output;
    auto checker = MakeRealChecker(Config{.defaultCheck = true, .initCheck = true}, output, KernelType::AIVEC);
    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64), MakeKernelFinishRecord()});
    EXPECT_EQ(GetDetectInfoNum(output.str()), 0) << output.str();

    KernelSummary next{};
    next.kernelType = KernelType::AIVEC;
    next.blockDim = 1;
    checker->SetKernelInfo(next);
    checker->Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64), MakeKernelFinishRecord()});
    EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 1) << output.str();
    EXPECT_NE(output.str().find("on PRIVATE"), std::string::npos) << output.str();
}

TEST(Checker, kernel_switch_handles_initial_idle_consumers_and_no_workers) {
    for (bool enabled : {false, true}) {
        Config config{};
        config.defaultCheck = enabled;
        config.initCheck = enabled;
        Checker checker(config, false);
        EXPECT_TRUE(std::all_of(checker.done_.begin(), checker.done_.end(), [](bool done) { return done; }));
        // Also exercise the inspection-only test setup: a sanitizer without a worker.
        checker.sanitizerArr_[0] = std::make_shared<RecordingSanitizer>();
        KernelSummary kernel{};
        kernel.kernelType = KernelType::AIVEC;
        kernel.blockDim = 1;
        checker.SetKernelInfo(kernel);
        checker.SetKernelInfo(kernel);
        checker.Finish();
    }
}

TEST(Checker, kernel_switch_waits_for_every_old_consumer_even_if_next_kernel_filters_it) {
    std::array<std::promise<void>, 2> entered;
    std::array<std::promise<void>, 2> release;
    std::array<std::future<void>, 2> started{entered[0].get_future(), entered[1].get_future()};
    std::array<std::shared_future<void>, 2> gates{release[0].get_future().share(), release[1].get_future().share()};
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true};
    Checker checker(config, false);
    std::array<std::shared_ptr<RecordingSanitizer>, 2> consumers{
        std::make_shared<RecordingSanitizer>(), std::make_shared<RecordingSanitizer>()};
    for (size_t i = 0; i < consumers.size(); ++i) {
        checker.sanitizerArr_[i] = consumers[i];
        consumers[i]->beforeRecord = [&, i] {
            entered[i].set_value();
            gates[i].wait();
        };
    }
    SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
    checker.Do(std::vector<SanitizerRecord>{
        MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, 1)});
    for (auto &ready : started) {
        EXPECT_EQ(ready.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    }
    KernelSummary next{};
    next.kernelType = KernelType::AIVEC;
    next.blockDim = 1;
    next.isKernelWithDBI = true;
    auto switching = std::async(std::launch::async, [&] { checker.SetKernelInfo(next); });
    const auto bothBlocked = switching.wait_for(std::chrono::milliseconds(100));
    release[0].set_value();
    checker.CaptureMemcheckCompletion().get();
    const auto raceStillBlocked = switching.wait_for(std::chrono::milliseconds(100));
    release[1].set_value();
    switching.get();
    checker.Finish();
    EXPECT_EQ(bothBlocked, std::future_status::timeout);
    EXPECT_EQ(raceStillBlocked, std::future_status::timeout);
    for (const auto &consumer : consumers) {
        ASSERT_EQ(consumer->records.size(), 1U);
        EXPECT_EQ(consumer->records[0].payload.kernelRecord.recordType, RecordType::STORE);
    }
}

class GatedAddressSanitizer final : public AddressSanitizer {
public:
    bool SetKernelInfo(const KernelSummary &kernel) override {
        const bool result = AddressSanitizer::SetKernelInfo(kernel);
        ++kernelUpdates;
        return result;
    }
    void DoEvents(const SanitizerRecord &record, EventRange events) override {
        if (beforeEvents) {
            beforeEvents(record);
        }
        observedKernels.push_back(kernelUpdates.load());
        AddressSanitizer::DoEvents(record, events);
    }
    std::atomic<unsigned> kernelUpdates{0};
    std::vector<unsigned> observedKernels;
    std::function<void(const SanitizerRecord &)> beforeEvents;
};

TEST(Checker, kernel_switch_waits_for_old_store_and_load_without_kernel_finish) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    for (bool batch : {false, true}) {
        SCOPED_TRACE(batch);
        std::promise<void> entered;
        std::promise<void> release;
        auto started = entered.get_future();
        auto gate = release.get_future().share();
        std::stringstream output;
        Checker checker(Config{.defaultCheck = true, .initCheck = true}, false);
        auto asan = std::make_shared<GatedAddressSanitizer>();
        checker.sanitizerArr_[0] = asan;
        checker.SetDetectionInfo(LogLv::WARN, output);
        SetCheckerContext(checker, DeviceType::ASCEND_910B1, KernelType::AIVEC);
        asan->beforeEvents = [&](const SanitizerRecord &record) {
            if (record.payload.kernelRecord.serialNo == 1) {
                entered.set_value();
                gate.wait();
            }
        };
        SubmitRecords(checker, {
            MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64),
            MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 128)}, batch);
        const auto consuming = started.wait_for(std::chrono::seconds(3));
        KernelSummary next{};
        next.kernelType = KernelType::AIVEC;
        next.blockDim = 1;
        const auto context = RuntimeContext::Instance().rootTid_;
        auto switching = std::async(std::launch::async, [&] {
            RuntimeContext::Instance().rootTid_ = context;
            checker.SetKernelInfo(next);
        });
        const auto blocked = switching.wait_for(std::chrono::milliseconds(100));
        const auto updatesBeforeRelease = asan->kernelUpdates.load();
        release.set_value();
        switching.get();
        EXPECT_EQ(consuming, std::future_status::ready);
        EXPECT_EQ(blocked, std::future_status::timeout);
        EXPECT_EQ(updatesBeforeRelease, 1U);
        ASSERT_EQ(asan->observedKernels, (std::vector<unsigned>{1, 1}));
        // The old LOAD must be diagnosed before switching, and the old STORE must
        // not initialize the new kernel's stack. No finish record separates them.
        ASSERT_EQ(asan->errorBuffer_.GetBuffer().size(), 1U);
        EXPECT_EQ(asan->errorBuffer_.GetBuffer()[0].errorMsg.auxData.serialNo, 2U);
        SubmitRecords(checker, {
            MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 3, 64),
            MakeKernelFinishRecord()}, batch);
        EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 2) << output.str();
        EXPECT_EQ(asan->observedKernels, (std::vector<unsigned>{1, 1, 2, 2}));
        checker.Finish();
    }
}

TEST(Checker, private_stream_mstx_buffered_load_is_checked_before_block_reset) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    for (bool initialized : {false, true}) {
        SCOPED_TRACE(initialized);
        std::stringstream output;
        auto checker = MakeRealChecker(Config{.defaultCheck = true, .initCheck = true}, output, KernelType::AIVEC);
        auto wait = MakeMstxTensorRecord();
        auto &mstx = wait.payload.kernelRecord.payload.mstxRecord;
        mstx = {};
        mstx.interfaceType = InterfaceType::MSTX_WAIT_CROSS_SYNC;
        mstx.bufferLens = sizeof(MstxCrossRecord);
        mstx.interface.mstxCrossRecord.addr = 0x300;
        mstx.interface.mstxCrossRecord.pipe = PipeType::PIPE_V;
        mstx.interface.mstxCrossRecord.flagId = 2;
        mstx.interface.mstxCrossRecord.isMore = true;
        auto blockFinish = MakeKernelFinishRecord();
        blockFinish.payload.kernelRecord.recordType = RecordType::BLOCK_FINISH;
        blockFinish.payload.kernelRecord.blockType = BlockType::AIVEC;
        std::vector<SanitizerRecord> records;
        if (initialized) {
            records.push_back(MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64));
        }
        // One parse task keeps thread-local repeated-wait buffering on one worker.
        records.insert(records.end(),
            {wait, MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64), wait,
                blockFinish});
        checker->Do(std::move(records));
        checker->CaptureMemcheckCompletion().get();
        auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
            checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
        ASSERT_NE(asan, nullptr);
        const auto &errors = asan->errorBuffer_.GetBuffer();
        ASSERT_EQ(errors.size(), initialized ? 0U : 1U);
        if (!initialized) {
            EXPECT_EQ(errors[0].errorMsg.type, MemErrorType::UNINITIALIZED_READ);
            EXPECT_EQ(errors[0].errorMsg.auxData.space, AddressSpace::PRIVATE);
        } else {
            checker->Do(MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 3, 64));
            checker->CaptureMemcheckCompletion().get();
            ASSERT_EQ(asan->errorBuffer_.GetBuffer().size(), 1U);
            EXPECT_EQ(asan->errorBuffer_.GetBuffer()[0].errorMsg.auxData.serialNo, 3U);
        }
        checker->Do(MakeKernelFinishRecord());
        EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 1) << output.str();
    }
}

TEST(Checker, private_stream_atomic_gm_transitions_preserve_pure_memcheck_overlap_diagnostics) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    auto store = [](uint64_t serial, uint64_t addr, uint16_t core) {
        auto record = MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::GM, serial, addr);
        auto &access = record.payload.kernelRecord.payload.loadStoreRecord;
        access.location.blockId = core;
        access.location.lineNo = serial;
        return record;
    };
    auto atomic = [](uint64_t serial, AtomicMode mode) {
        SanitizerRecord record{};
        record.version = RecordVersion::KERNEL_RECORD;
        record.payload.kernelRecord.recordType = RecordType::SET_ATOMIC;
        record.payload.kernelRecord.blockType = BlockType::AIVEC;
        record.payload.kernelRecord.serialNo = serial;
        record.payload.kernelRecord.payload.atomicModeRecord.mode = mode;
        return record;
    };
    auto allocation = MakeMemoryRecord();
    allocation.payload.memoryRecord.side = MemOpSide::HOST;
    // Each disabled store conflicts with the owner established before enabling atomic mode.
    const std::array<std::vector<SanitizerRecord>, 4> phases{{
        {allocation, MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 1, 64),
            MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 2, 64), store(3, 0x1000, 0),
            atomic(4, AtomicMode::F32), store(5, 0x1000, 1)},
        {atomic(6, AtomicMode::NONE), store(7, 0x1000, 1)},
        {store(8, 0x1008, 0), atomic(9, AtomicMode::F16), store(10, 0x1008, 1)},
        {atomic(11, AtomicMode::NONE), store(12, 0x1008, 1)},
    }};
    const std::array<size_t, 4> expectedCounts{0, 1, 1, 2};
    std::array<std::vector<std::string>, 4> baseline;
    for (bool batch : {false, true}) {
        for (bool initcheck : {false, true}) {
            SCOPED_TRACE(batch);
            SCOPED_TRACE(initcheck);
            Config config{.defaultCheck = true, .memCheck = true};
            config.initCheck = initcheck;
            config.outOfBoundCheck = true;
            std::stringstream output;
            auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
            auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
                checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
            ASSERT_NE(asan, nullptr);
            for (size_t phase = 0; phase < phases.size(); ++phase) {
                SCOPED_TRACE(phase);
                SubmitRecords(*checker, phases[phase], batch);
                checker->CaptureMemcheckCompletion().get();
                EXPECT_TRUE(asan->CheckExistingGmRange(0x1000, 64, AccessType::WRITE));
                const auto errors = asan->errorBuffer_.GetBuffer();
                ASSERT_EQ(errors.size(), expectedCounts[phase]);
                std::vector<std::string> diagnostics;
                for (size_t i = 0; i < errors.size(); ++i) {
                    const auto &error = errors[i].errorMsg;
                    EXPECT_EQ(error.type, MemErrorType::OUT_OF_BOUNDS);
                    EXPECT_EQ(error.auxData.space, AddressSpace::GM);
                    EXPECT_EQ(error.auxData.badAddr.addr, i == 0 ? 0x1000U : 0x1008U);
                    EXPECT_EQ(error.auxData.nBadBytes, 1U);
                    EXPECT_EQ(error.auxData.serialNo, i == 0 ? 7U : 12U);
                    EXPECT_EQ(error.auxData.lineNo, error.auxData.serialNo);
                    EXPECT_EQ(error.auxData.coreId, 1U);
                    EXPECT_EQ(error.auxData.blockType, BlockType::AIVEC);
                    EXPECT_EQ(error.auxData.recordType, RecordType::STORE);
                    EXPECT_EQ(error.auxData.side, MemOpSide::KERNEL);
                    std::stringstream diagnostic;
                    diagnostic << errors[i];
                    diagnostics.push_back(diagnostic.str());
                }
                if (!batch && !initcheck) {
                    baseline[phase] = diagnostics;
                } else {
                    EXPECT_EQ(diagnostics, baseline[phase]);
                }
            }
            checker->Do(MakeKernelFinishRecord());
            EXPECT_EQ(GetDetectInfoNum(output.str(), "out of bounds of size 1"), 2) << output.str();
            EXPECT_EQ(output.str().find("illegal write"), std::string::npos) << output.str();
            EXPECT_EQ(output.str().find("uninitialized read"), std::string::npos) << output.str();
        }
    }
}

TEST(Checker, private_stream_dynamic_simt_preserves_pure_memcheck_diagnostics) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    std::array<ShadowMemoryRecord, 3> memory{};
    for (size_t i = 0; i < memory.size(); ++i) {
        memory[i].addr = i == 2 ? 64 : 0x1000;
        memory[i].size = 4;
        memory[i].space = i == 2 ? AddressSpace::UB : AddressSpace::GM;
        memory[i].accessType = i == 2 ? AccessType::READ : AccessType::WRITE;
        memory[i].location.blockId = i == 1 ? 1 : 0;
        memory[i].location.lineNo = 20 + i;
        memory[i].location.pc = 0x200 + i;
        memory[i].threadLoc.mainScalarPc = 0x300 + i;
    }
    std::vector<SanitizerRecord> dynamicRecords;
    for (size_t i = 0; i < memory.size(); ++i) {
        SanitizerRecord record{};
        record.version = RecordVersion::KERNEL_RECORD;
        auto &kernel = record.payload.kernelRecord;
        kernel.recordType = RecordType::DYNAMIC_OP;
        kernel.blockType = BlockType::AIVEC;
        kernel.serialNo = 10 + i;
        kernel.payload.dynamicRecord.count = 1;
        kernel.payload.dynamicRecord.dynamicType = RecordType::SIMT_ENTRY;
        kernel.payload.dynamicRecord.buffer = &memory[i];
        dynamicRecords.push_back(record);
    }
    std::string baseline;
    for (bool batch : {false, true}) {
        for (bool initcheck : {false, true}) {
            SCOPED_TRACE(::testing::Message() << "batch=" << batch << " initcheck=" << initcheck);
            Config config{.defaultCheck = true, .memCheck = true};
            config.initCheck = initcheck;
            config.outOfBoundCheck = true;
            std::stringstream output;
            auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
            auto allocation = MakeMemoryRecord();
            allocation.payload.memoryRecord.side = MemOpSide::HOST;
            checker->Do(allocation);
            SubmitRecords(*checker, dynamicRecords, batch);
            checker->CaptureMemcheckCompletion().get();
            auto asan = std::dynamic_pointer_cast<AddressSanitizer>(checker->sanitizerArr_[0]);
            ASSERT_NE(asan, nullptr);
            const auto errors = asan->errorBuffer_.GetBuffer();
            ASSERT_EQ(errors.size(), 1U);
            const auto &error = errors[0].errorMsg;
            EXPECT_EQ(error.type, MemErrorType::OUT_OF_BOUNDS);
            EXPECT_EQ(error.auxData.space, AddressSpace::GM);
            EXPECT_EQ(error.auxData.badAddr.addr, 0x1000U);
            EXPECT_EQ(error.auxData.nBadBytes, 4U);
            EXPECT_EQ(error.auxData.serialNo, 11U);
            EXPECT_EQ(error.auxData.lineNo, 21U);
            EXPECT_EQ(error.auxData.coreId, 1U);
            EXPECT_EQ(error.auxData.pc, 0x201U);
            EXPECT_EQ(error.auxData.blockType, BlockType::AIVEC);
            EXPECT_EQ(error.auxData.side, MemOpSide::KERNEL);
            EXPECT_TRUE(error.auxData.isSimt);
            std::stringstream diagnostic;
            diagnostic << errors[0];
            if (!batch && !initcheck) {
                baseline = diagnostic.str();
            } else {
                EXPECT_EQ(diagnostic.str(), baseline);
            }
            SubmitRecords(*checker, {
                MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, 30, 64),
                MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 31, 64),
                MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 32, 128),
                MakeKernelFinishRecord()}, batch);
            EXPECT_EQ(GetDetectInfoNum(output.str(), "out of bounds of size 4"), 1) << output.str();
            EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), initcheck ? 1 : 0) << output.str();
            EXPECT_EQ(output.str().find("on UB"), std::string::npos) << output.str();
            checker->Finish();
        }
    }
}

TEST(Checker, private_stream_does_not_queue_whole_kernel_before_finish) {
    ScopedInitcheckAddressSpace selection(InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    for (bool memcheck : {false, true}) {
        SCOPED_TRACE(memcheck);
        Config config{.defaultCheck = true, .initCheck = true};
        config.memCheck = memcheck;
        std::stringstream output;
        auto checker = MakeRealChecker(config, output, KernelType::AIVEC);
        auto asan = std::dynamic_pointer_cast<AddressSanitizer>(
            checker->sanitizerArr_[static_cast<size_t>(ToolType::MEMCHECK)]);
        ASSERT_NE(asan, nullptr);
        for (size_t batch = 0; batch < 3; ++batch) {
            const uint64_t serial = 4 * batch + 1;
            checker->Do(std::vector<SanitizerRecord>{
                MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, serial, 64),
                MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, serial + 1, 64),
                MakeScalarRecord(RecordType::STORE, BlockType::AIVEC, AddressSpace::PRIVATE, serial + 2, 128),
                MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, serial + 3, 128)});
            checker->CaptureMemcheckCompletion().get();
            EXPECT_EQ(asan->pipelineReplayer_.GetMemEventCount(), 0U);
            EXPECT_EQ(asan->pipelineReplayer_.eventContainer_.GetAllQueSize(), 0U);
            EXPECT_EQ(asan->replayedEventCount_, 0U);
            EXPECT_LE(asan->replayedRecords_.size(), 1U);
            EXPECT_TRUE(asan->errorBuffer_.GetBuffer().empty());
        }
        // A fresh offset must already be diagnosed, not merely discarded with the stream.
        checker->Do(MakeScalarRecord(RecordType::LOAD, BlockType::AIVEC, AddressSpace::PRIVATE, 7000, 192));
        checker->CaptureMemcheckCompletion().get();
        ASSERT_EQ(asan->errorBuffer_.GetBuffer().size(), 1U);
        EXPECT_EQ(asan->errorBuffer_.GetBuffer()[0].errorMsg.type, MemErrorType::UNINITIALIZED_READ);
        checker->Do(MakeKernelFinishRecord());
        EXPECT_EQ(GetDetectInfoNum(output.str(), "uninitialized read"), 1) << output.str();
    }
}

TEST(Checker, initcheck_replay_requires_a_selected_nonprivate_space) {
    const uint32_t stack = InitcheckAddressSpaceBit(AddressSpace::PRIVATE);
    const uint32_t ub = InitcheckAddressSpaceBit(AddressSpace::UB);
    for (uint32_t mask : {0U, stack, ub, stack | ub, INITCHECK_ALL_ADDRESS_SPACES}) {
        ScopedInitcheckAddressSpace selection(mask);
        for (bool memcheck : {false, true}) {
            SCOPED_TRACE(mask);
            SCOPED_TRACE(memcheck);
            AddressSanitizer asan;
            asan.config_.initCheck = true;
            asan.config_.memCheck = memcheck;
            EXPECT_EQ(asan.NeedsInitcheckReplay(), (mask & ~stack) != 0U);
        }
    }
}
