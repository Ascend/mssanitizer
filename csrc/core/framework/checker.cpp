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

#include "checker.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <iterator>
#include <numeric>
#include <ostream>
#include <sstream>
#include <thread>
#include <iostream>
#include <vector>

#include "platform_config.h"
#include "record_defs.h"
#include "record_format.h"
#include "runtime_context.h"
#include "sanitizer_base.h"
#include "record_pre_process.h"
#include "kernel_block.h"
#include "file_mapping.h"
#include "error_exitcode.h"
#include "utility/ustring.h"
#include "utility/serializer.h"
#include "utility/umask_guard.h"
#include "utility/log.h"
#include "utility/cpp_future.h"
#include "pathway_filter.h"
#include "initcheck_address_space.h"
#include "config_manager.h"

namespace {

using namespace Sanitizer;

enum class SanitizerTool : uint8_t {
    MEMCHECK = 0, // 内存检测
    RACECHECK,    // 竞争检测
    INITCHECK,    // 同步检测
    SYNCCHECK,    // 同步检测
    SIZE,
};

std::ostream &operator<<(std::ostream &os, SanitizerTool tool)
{
    static const std::map<SanitizerTool, std::string> SANITIZER_TOOL_MAP = {
        {SanitizerTool::MEMCHECK,  "memcheck"},
        {SanitizerTool::RACECHECK, "racecheck"},
        {SanitizerTool::INITCHECK, "initcheck"},
        {SanitizerTool::SYNCCHECK, "synccheck"},
    };

    return FormatEnum(os, SANITIZER_TOOL_MAP, tool, "SanitizerTool");
}

std::vector<SanitizerTool> GetEnabledSanitizerTools(Config const &config)
{
    std::vector<SanitizerTool> tools;
    tools.reserve(static_cast<std::size_t>(SanitizerTool::SIZE));
    if (config.memCheck) {
        tools.emplace_back(SanitizerTool::MEMCHECK);
    }
    if (config.raceCheck) {
        tools.emplace_back(SanitizerTool::RACECHECK);
    }
    if (config.initCheck) {
        tools.emplace_back(SanitizerTool::INITCHECK);
    }
    if (config.syncCheck) {
        tools.emplace_back(SanitizerTool::SYNCCHECK);
    }
    return tools;
}

bool IsSanitizerToolSupportDBI(DeviceType deviceType, SanitizerTool tool)
{
    if (IsAscend95(deviceType) || IsAscend96(deviceType)) {
        return true;
    }
    return tool == SanitizerTool::MEMCHECK;
}

// 记录不完整时，可整条跳过消费者线程的工具。
// 注意：initcheck 与 memcheck 共用 ToolType::MEMCHECK 消费者，不能在这里返回 true，
// 否则会同时关闭 memcheck；initcheck 由 AddressSanitizer::DisableInitCheck() 单独关闭。
bool IsConsumerDisabledByIncompleteRecord(uint8_t toolIdx, bool recordIncomplete)
{
    return recordIncomplete &&
        (toolIdx == static_cast<uint8_t>(ToolType::RACECHECK) ||
         toolIdx == static_cast<uint8_t>(ToolType::SYNCCHECK));
}

} // namespace [Dummy]

namespace Sanitizer {

constexpr size_t Checker::MAX_QUEUED_BATCHES;

namespace {
constexpr uint32_t PARSE_THREADS = 8;

// 解析 worker 与 committer 都是新建线程，RuntimeContext 是 thread_local 的，
// 需各自按本任务的上下文恢复，否则收尾打印(如 DisplaySanitizerEnd)取不到 kernel 名。
void RestoreParseContext(ParseContext const &ctx) {
    RuntimeContext &rc = RuntimeContext::Instance();
    rc.deviceSummary_ = ctx.deviceInfo;
    rc.kernelSummary_ = ctx.kernelSummary;
    rc.kernelIdx_ = ctx.kernelIdx;
    rc.kernelNameDisplay = ctx.kernelNameDisplay;
    rc.rootTid_ = ctx.rootTid;
}

bool IsKernelFinishRecord(const SanitizerRecord &record) {
    return record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH;
}

// 把 kernel 记录不完整状态附加到 KERNEL_FINISH 控制事件，供依赖完整事件流的工具判断结论是否可靠
void MarkRecordIncompleteIfNeeded(const SanitizerRecord &record, bool recordIncomplete, std::vector<SanEvent> &events) {
    if (!recordIncomplete || !IsKernelFinishRecord(record)) {
        return;
    }
    for (auto &event : events) {
        if (event.type == EventType::SANITIZER_CONTROL_EVENT &&
            event.eventInfo.sanitizerControlInfo.type == SanitizerControlType::KERNEL_FINISH) {
            event.eventInfo.sanitizerControlInfo.recordIncomplete = true;
        }
    }
}
} // namespace

Checker::Checker(Config const &config, bool enableDebugLog)
    : config_(config), enableDebugLog_{enableDebugLog},
      pipeline_(
          PARSE_THREADS, 16, [this](ParseTask &&task) { return ParseRecords(std::move(task)); },
          [this](ParseOut &&out) {
              // 完成标记无设备和kernel上下文，跳过上下文恢复处理
              if (!out.memcheckCompletion) {
                  RestoreParseContext(out.ctx);
              }
              DispatchParsed(out);
          }) {
    // 后续依据不同的工具选择使能不同的sanitizer功能
    rootTid_ = RuntimeContext::Instance().rootTid_;
    auto rootTid = rootTid_;
    // Idle consumers, including disabled tools without workers, have no pending work.
    done_.fill(true);

    auto createCheckerAndThread = [this, rootTid](ToolType toolType, int index, bool enabled) {
        if (enabled) {
            sanitizerArr_[index] = SanitizerFactory::GetInstance().Create(toolType);
            if (sanitizerArr_[index]) {
                workers_.push_back(std::thread(&Checker::ConsumeRecordThread, this, index, rootTid));
            }
        }
    };
    createCheckerAndThread(ToolType::MEMCHECK, 0, config.defaultCheck);
    createCheckerAndThread(ToolType::RACECHECK, 1, config.raceCheck);
    createCheckerAndThread(ToolType::SYNCCHECK, 2, config.syncCheck);
    createCheckerAndThread(ToolType::REGISTERCHECK, 3, config.registerCheck);
}

Checker::~Checker()
{
    try {
        this->Finish();
    } catch (const std::exception &ex) {
        SAN_WARN_LOG("Got internel exception %s when checker::finish", ex.what());
    }
}

void Checker::EnqueueWork(uint8_t consumeId, WorkArgs &&args) {
    {
        std::unique_lock<std::mutex> lock(mtx_[consumeId]);
        // 按消费者限制排队批次数，避免解析快于检测时积压大批次；等待期间释放队列锁。
        producerCv_.wait(lock, [this, consumeId] { return workerArgs_[consumeId].size() < MAX_QUEUED_BATCHES; });
        done_[consumeId] = false;
        workerArgs_[consumeId].push(std::move(args));
    }
    workerCv_.notify_all();
}

inline void Checker::WaitAfterConsumed(uint8_t consumeId)
{
    {
        std::lock_guard<std::mutex> lock(mtx_[consumeId]);
        // 当前批次已处理完且队列为空才算完成，不能在出队时提前通知 kernel 检测结束。
        if (workerArgs_[consumeId].empty()) {
            done_[consumeId] = true;
        }
    }
    producerCv_.notify_all();
}

inline bool Checker::IsNeedFilterDbi(uint8_t toolIdx) const {
    // 静态插桩默认处理
    if (!isKernelWithDBI_) {
        return false;
    }

    if (IsAscend95(this->deviceType_) || IsAscend96(this->deviceType_)) {
        // 已全部改为动态插桩，都要处理
        return false;
    }

    if ((toolIdx == static_cast<uint8_t>(Sanitizer::ToolType::RACECHECK) && config_.raceCheck) ||
        (toolIdx == static_cast<uint8_t>(Sanitizer::ToolType::SYNCCHECK) && config_.syncCheck)) {
        // A2/A3：动态插桩不处理racecheck和synccheck
        return true;
    }

    return false;
}

inline bool Checker::IsNeedFilterDbi(const SanitizerRecord &record, uint8_t toolIdx) const {
    // host侧内存记录全部默认处理
    if (record.version == RecordVersion::MEMORY_RECORD) {
        return false;
    }

    return IsNeedFilterDbi(toolIdx);
}

inline bool IsTargetBlockIdx(DeviceType deviceType, int16_t checkBlockId, uint64_t blockIdx)
{
    if (HasSubBlocks(deviceType)) {
        const uint8_t vecSub = GetVecSubBlockDim(deviceType);
        const uint8_t mixSub = GetMixSubBlockDim(deviceType);
        uint64_t vecTargetBlockIdx = checkBlockId / vecSub * mixSub + checkBlockId % vecSub;
        uint64_t cubeTargetBlockIdx = checkBlockId * mixSub + vecSub;
        return blockIdx == vecTargetBlockIdx || blockIdx == cubeTargetBlockIdx;
    } else {
        return blockIdx == static_cast<uint64_t>(checkBlockId);
    }
}

bool Checker::SupportSimt() const
{
    return IsAscend95(this->deviceType_) || IsAscend96(this->deviceType_);
}

bool Checker::IsTargetBlock(uint64_t blockIdx) const
{
    return this->config_.checkBlockId == CHECK_ALL_BLOCK ||
        IsTargetBlockIdx(deviceType_, config_.checkBlockId, blockIdx);
}

void Checker::ConsumeRecordThread(uint8_t consumeId, const std::thread::id &rootTid)
{
    RuntimeContext().Instance().rootTid_ = rootTid;
    auto &que = workerArgs_[consumeId];
    uint64_t removedPathwayEventCount = 0;
    // Each consumer retains its own filtering capacity across raw batches.
    std::vector<SanEvent> filteredEvents;
    while (true) {
        WorkArgs args;
        {
            std::unique_lock<std::mutex> lock(mtx_[consumeId]);
            workerCv_.wait(lock, [&que] () { return !que.empty(); });
            args = std::move(que.front());
            que.pop();
        }
        producerCv_.notify_all();
        switch (args.eventType) {
        case BroadcastEvent::SANITIZER_RECORD_ARRIVED:
            if (args.record.version == RecordVersion::MEMORY_RECORD) {
                args.record.payload.memoryRecord.backtrace = args.backtrace.empty() ? nullptr : args.backtrace.c_str();
            }
            ConsumeRecord(consumeId, args.record, args.event, removedPathwayEventCount);
            break;
        case BroadcastEvent::KERNEL_BLOCK_ARRIVED: {
            ConsumeKernelBlock(consumeId, args, removedPathwayEventCount, filteredEvents);
            break;
        }
        case BroadcastEvent::DEVICE_INFO_UPDATED: {
            RuntimeContext::Instance().deviceSummary_ = args.deviceInfo;
            break;
        }
        case BroadcastEvent::KERNEL_SUMMARY_UPDATED: {
            RuntimeContext::Instance().kernelSummary_ = args.kernelSummary;
            removedPathwayEventCount = 0;
            break;
        }
        case BroadcastEvent::KERNEL_NAME_UPDATED: {
            RuntimeContext::Instance().kernelNameDisplay = args.kernelNameDisplay;
            break;
        }
        case BroadcastEvent::MEMCHECK_COMPLETION:
            // 标记前的内存检查已完成，通知等待该完成点的进程派发线程
            args.memcheckCompletion->set_value();
            break;
        case BroadcastEvent::STOP:
            return;
        default:
            continue;
        };

        WaitAfterConsumed(consumeId);
    };
}

void Checker::ConsumeRecord(uint8_t consumeId, const SanitizerRecord &record, std::vector<SanEvent> &events,
    uint64_t &removedPathwayEventCount) {
    const bool initialized = initWithDeviceInfoDone_[consumeId] || initWithKernelInfoDone_[consumeId];
    if (initialized && sanitizerArr_[consumeId]->CheckRecordBeforeProcess(record)) {
        const bool shouldFilter = consumeId == static_cast<uint8_t>(ToolType::MEMCHECK) ||
            consumeId == static_cast<uint8_t>(ToolType::RACECHECK);
        if (shouldFilter && record.version == RecordVersion::KERNEL_RECORD) {
            removedPathwayEventCount += PathwayFilter::FilterInPlace(record.payload.kernelRecord.recordType, events);
        }
        sanitizerArr_[consumeId]->Do(record, events);
    }

    if (record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH) {
        if (consumeId == static_cast<uint8_t>(ToolType::MEMCHECK) ||
            consumeId == static_cast<uint8_t>(ToolType::RACECHECK)) {
            ReportPathwayFilterSummary(consumeId, removedPathwayEventCount);
            removedPathwayEventCount = 0;
        }
    }
}

void Checker::ConsumeKernelBlock(uint8_t consumeId, WorkArgs &args, uint64_t &removedPathwayEventCount,
    std::vector<SanEvent> &filteredEvents) {
    // 当前任务持有共享批次，所有消费者只读借用原始事件。
    const auto &rawBatch = *args.rawBatch;
    const auto &events = rawBatch.events;
    const bool initialized = initWithDeviceInfoDone_[consumeId] || initWithKernelInfoDone_[consumeId];
    const bool shouldFilter =
        consumeId == static_cast<uint8_t>(ToolType::MEMCHECK) || consumeId == static_cast<uint8_t>(ToolType::RACECHECK);
    for (std::size_t i = 0; i < rawBatch.records.size(); ++i) {
        const auto &record = rawBatch.records[i];
        // 始终按原始偏移取切片，局部过滤不改变后续记录的位置。
        const size_t begin = rawBatch.eventOffsets[i];
        const size_t count = rawBatch.eventOffsets[i + 1] - begin;
        const auto *first = events.empty() ? nullptr : events.data() + begin;
        if (initialized && sanitizerArr_[consumeId]->CheckRecordBeforeProcess(record)) {
            EventRange range(first, count);
            if (shouldFilter && record.version == RecordVersion::KERNEL_RECORD) {
                // 未命中时直接借用原切片；命中时只复制保留事件，不修改共享输入。
                range = PathwayFilter::Filter(record.payload.kernelRecord.recordType, range, filteredEvents);
                removedPathwayEventCount += count - range.size();
            }
            sanitizerArr_[consumeId]->DoEvents(record, range);
        }
        if (record.version == RecordVersion::KERNEL_RECORD &&
            record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH && shouldFilter) {
            ReportPathwayFilterSummary(consumeId, removedPathwayEventCount);
            removedPathwayEventCount = 0;
        }
    }
}

void Checker::ReportPathwayFilterSummary(uint8_t consumeId, uint64_t removedPathwayEventCount) const {
    const char *consumer = consumeId == static_cast<uint8_t>(ToolType::MEMCHECK) ? "AddressSanitizer" : "RaceSanitizer";
    const RuntimeContext &runtimeContext = RuntimeContext::Instance();
    SAN_INFO_LOG("Pathway filter consumer:%s, kernel:%s, deviceId:%d, deviceType:%u, removed events:%llu", consumer,
        runtimeContext.kernelNameDisplay.c_str(), runtimeContext.GetDeviceId(),
        static_cast<uint32_t>(runtimeContext.deviceSummary_.device),
        static_cast<unsigned long long>(removedPathwayEventCount));
}

void Checker::SetDeviceInfo(const DeviceInfoSummary &deviceInfo) {
    pipeline_.Drain();
    this->deviceType_ = deviceInfo.device;
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (sanitizerArr_[i] != nullptr) {
            bool initDone = sanitizerArr_[i]->SetDeviceInfo(deviceInfo, config_);
            initWithDeviceInfoDone_[i] = initDone;
            WorkArgs workargs{};
            workargs.eventType = BroadcastEvent::DEVICE_INFO_UPDATED;
            workargs.deviceInfo = deviceInfo;
            EnqueueWork(i, std::move(workargs));
        }
    }
    workerCv_.notify_all();
}

void Checker::SetKernelInfo(const KernelSummary &kernelInfo)
{
    // 切换 kernel 上下文前排空解析流水线：确保上一 kernel 已提交的 ParseOut 全部 commit，
    // 不会在新 kernel 的 DisplaySanitizerBegin/KERNEL_SUMMARY_UPDATED 之后才被分发，导致上下文/输出错位。
    // 正常路径下上一 kernel 的 KERNEL_FINISH 已触发 Drain，这里是幂等的安全屏障。
    pipeline_.Drain();
    // Drain only completes dispatch. Old consumers must finish before any shared
    // kernel state is changed, even when the old kernel had no KERNEL_FINISH.
    if (!workers_.empty()) {
        for (uint8_t i = 0; i < TOOL_NUM; ++i) {
            if (sanitizerArr_[i] != nullptr) {
                std::unique_lock<std::mutex> lock(mtx_[i]);
                producerCv_.wait(lock, [this, i] { return done_[i]; });
            }
        }
    }
    DisplaySanitizerBegin(config_);

    isKernelWithDBI_ = kernelInfo.isKernelWithDBI;
    printMissDebugLine_ = true;
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (sanitizerArr_[i] != nullptr) {
            bool initDone = sanitizerArr_[i]->SetKernelInfo(kernelInfo);
            initWithKernelInfoDone_[i] = initDone;
            WorkArgs workargs{};
            workargs.eventType = BroadcastEvent::KERNEL_SUMMARY_UPDATED;
            workargs.kernelSummary = kernelInfo;
            EnqueueWork(i, std::move(workargs));
            workargs = WorkArgs{};
            workargs.eventType = BroadcastEvent::KERNEL_NAME_UPDATED;
            workargs.kernelNameDisplay = RuntimeContext::Instance().kernelNameDisplay;
            EnqueueWork(i, std::move(workargs));
        }
    }
    workerCv_.notify_all();
}

void Checker::TryPrintMissDebugLine()
{
    // 每个 kernel 出现第一条异常，并且缺失 debugline 信息时，打印提示
    const bool printMissDebugLine = printMissDebugLine_.exchange(false);
    if (printMissDebugLine && !RuntimeContext::Instance().kernelSummary_.hasDebugLine) {
        printf("[mssanitizer] WARN: Kernel %s missed debug_line information. Please recompile kernel "
               "with `-g' or `-gline-tables-only' option to enable callstack display.\n",
               RuntimeContext::Instance().kernelNameDisplay.c_str());
    }
}

void Checker::DisplaySanitizerBegin(Config const &config) const
{
    if (detectionOstream_ == nullptr) {
        return;
    }

    std::ostream &os = *detectionOstream_;
    RuntimeContext &runtimeContext = RuntimeContext::Instance();
    std::vector<SanitizerTool> tools = GetEnabledSanitizerTools(config);

    // 按是否支持动态插桩将用户开启的检测选项进行分组
    auto ignoredToolIt = tools.cend();
    if (runtimeContext.kernelSummary_.isKernelWithDBI) {
        ignoredToolIt = std::partition(tools.begin(), tools.end(), [this](SanitizerTool tool) {
            return IsSanitizerToolSupportDBI(deviceType_, tool);
        });
    }

    {
        std::lock_guard<std::mutex> guard(detMutex_);
        if (ignoredToolIt != tools.cbegin()) {
            os << "[mssanitizer] Start "
               << Utility::HumanReadableListFormat(tools.cbegin(), ignoredToolIt, ToString<SanitizerTool>)
               << " sanitizer on kernel " << runtimeContext.kernelNameDisplay << std::endl;
        } else {
            os << "[mssanitizer] No active sanitizer tool on kernel "
               << runtimeContext.kernelNameDisplay << "." << std::endl;
        }
    }

    if (ignoredToolIt != tools.cend()) {
        std::lock_guard<std::mutex> guard(detMutex_);
        os << "[mssanitizer] WARN: "
           << Utility::HumanReadableListFormat(ignoredToolIt, tools.cend(), ToString<SanitizerTool>)
           << " is not supported on the kernel that without "
           << "`--cce-enable-sanitizer' compiler option, thus it's temporarily ignored." << std::endl;
    }
}

void Checker::DisplaySanitizerEnd(std::array<uint32_t, TOOL_NUM> const &errorCounts) const
{
    if (detectionOstream_ == nullptr) {
        return;
    }

    std::ostream &os = *detectionOstream_;
    RuntimeContext &runtimeContext = RuntimeContext::Instance();
    auto totalErrorCounts = std::accumulate(errorCounts.cbegin(), errorCounts.cend(), 0U);

    std::lock_guard<std::mutex> guard(detMutex_);
    if (totalErrorCounts > 0) {
        os << "[mssanitizer] Sanitizer finished on kernel "
           << runtimeContext.kernelNameDisplay
           << ". See all detected errors above." << std::endl;
    } else {
        os << "[mssanitizer] Sanitizer finished on kernel "
           << runtimeContext.kernelNameDisplay
           << ". No error detected." << std::endl;
    }
}

void Checker::SetDetectionInfo(const LogLv &expectLv, std::ostream &detectionOstream)
{
    detectionOstream_ = &detectionOstream;
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (sanitizerArr_[i] != nullptr) {
            auto func = [expectLv, i, &detectionOstream, this](const LogLv &lv, SanitizerBase::MSG_GEN &&gen) {
                if (IsErrorDetectionLevel(lv)) {
                    // 计入 --error-exitcode，与 --log-level 无关
                    ErrorDetectionSummary::Instance().MarkErrorDetected();
                }
                if (lv >= expectLv) {
                    TryPrintMissDebugLine();
                    ++errorCounts_[i];
                    std::lock_guard<std::mutex> guard(detMutex_);
                    detectionOstream << gen().message << std::flush;
                }
            };
            sanitizerArr_[i]->RegisterNotifyFunc(func);
        }
    }
}

// 记录不完整时仅关闭 initcheck，保留 memcheck 继续检测。
void Checker::DisableInitCheckOnIncompleteRecord(bool recordIncomplete)
{
    if (!recordIncomplete || !config_.initCheck) {
        return;
    }
    const uint8_t memCheckIdx = static_cast<uint8_t>(ToolType::MEMCHECK);
    if (sanitizerArr_[memCheckIdx] != nullptr) {
        sanitizerArr_[memCheckIdx]->DisableInitCheck();
    }
}

void Checker::ParseOnlineError(const SanitizerRecord &record)
{
    const auto &kernelRecord = record.payload.kernelRecord;
    const bool recordIncomplete = RuntimeContext::Instance().kernelDecodeState_->recordIncomplete;
    uint8_t memCheckIdx = static_cast<uint8_t>(ToolType::MEMCHECK);
    if (sanitizerArr_[memCheckIdx] != nullptr) {
        sanitizerArr_[memCheckIdx]->ParseOnlineError(kernelRecord.payload.kernelErrorRecord,
            kernelRecord.blockType, kernelRecord.serialNo);
    }
    uint8_t raceCheckIdx = static_cast<uint8_t>(ToolType::RACECHECK);
    if (sanitizerArr_[raceCheckIdx] != nullptr &&
        !IsConsumerDisabledByIncompleteRecord(raceCheckIdx, recordIncomplete)) {
        sanitizerArr_[raceCheckIdx]->ParseOnlineError(kernelRecord.payload.kernelErrorRecord,
            kernelRecord.blockType, kernelRecord.serialNo);
    }
    uint8_t syncCheckIdx = static_cast<uint8_t>(ToolType::SYNCCHECK);
    if (sanitizerArr_[syncCheckIdx] != nullptr &&
        !IsConsumerDisabledByIncompleteRecord(syncCheckIdx, recordIncomplete)) {
        sanitizerArr_[syncCheckIdx]->ParseOnlineError(kernelRecord.payload.kernelErrorRecord,
            kernelRecord.blockType, kernelRecord.serialNo);
    }

    std::stringstream ss;
    ss << record << ", deviceId:" << RuntimeContext::Instance().GetDeviceId();
    SAN_LOG("%s", ss.str().c_str());
}

void Checker::Do(const SanitizerRecord &record)
{
    std::lock_guard<std::mutex> lk(doMutex_);
    pipeline_.Drain();
    const bool recordIncomplete = RuntimeContext::Instance().kernelDecodeState_->recordIncomplete;
    DisableInitCheckOnIncompleteRecord(recordIncomplete);
    /// 解析在线检测的异常结果
    if (record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::ONLINE_ERROR) {
        ParseOnlineError(record);
        return;
    }
    std::vector<SanEvent> events;
    RecordPreProcess::GetInstance().Process(record, events);
    MarkRecordIncompleteIfNeeded(record, recordIncomplete, events);
    uint8_t activeToolNum = 0;
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (!IsNeedFilterDbi(record, i) && sanitizerArr_[i] != nullptr &&
            !IsConsumerDisabledByIncompleteRecord(i, recordIncomplete)) {
            ++activeToolNum;
        }
    }
    const bool canMoveEvent = (activeToolNum <= 1);
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (IsNeedFilterDbi(record, i) || IsConsumerDisabledByIncompleteRecord(i, recordIncomplete)) {
            continue;
        }
        if (sanitizerArr_[i] != nullptr) {
            WorkArgs workargs{};
            workargs.eventType = BroadcastEvent::SANITIZER_RECORD_ARRIVED;
            workargs.record = record;
            if (record.version == RecordVersion::MEMORY_RECORD && record.payload.memoryRecord.backtrace != nullptr) {
                workargs.backtrace = record.payload.memoryRecord.backtrace;
            }
            workargs.event = canMoveEvent ? std::move(events) : events;
            EnqueueWork(i, std::move(workargs));
        }
    }
    if (record.version != RecordVersion::KERNEL_RECORD ||
        record.payload.kernelRecord.recordType != RecordType::KERNEL_FINISH) {
        workerCv_.notify_all();
    } else {
        workerCv_.notify_all();
        for (uint8_t i = 0; i < TOOL_NUM; ++i) {
            if (sanitizerArr_[i] == nullptr) {
                continue;
            }
            if (IsNeedFilterDbi(record, i)) {
                continue;
            }
            std::unique_lock<std::mutex> lock(mtx_[i]);
            producerCv_.wait(lock, [this, i] () { return done_[i]; });
        }
        printMissDebugLine_ = false;
        auto errorCounts = decltype(errorCounts_){};
        std::swap(errorCounts, errorCounts_);
        DisplaySanitizerEnd(errorCounts);
        KernelBlock::ResetAll();
    }

    if (enableDebugLog_) {
        std::stringstream ss;
        ss << record << ", deviceId:" << RuntimeContext::Instance().GetDeviceId();
        SAN_LOG("%s", ss.str().c_str());
    }
}

void Checker::Do(std::vector<SanitizerRecord> records) {
    if (records.empty()) {
        return;
    }
    if (std::any_of(records.begin(), records.end(), [](const SanitizerRecord &record) {
        return record.version == RecordVersion::MEMORY_RECORD && record.payload.memoryRecord.backtrace != nullptr;
    })) {
        for (const auto &record : records) {
            Do(record);
        }
        return;
    }
    // 与本提交前的同步语义保持一致：批量以 KERNEL_FINISH 结尾时，等解析、分发与该 kernel 的
    // 消费全部结束后再返回，调用方可立即观察到检测结果。
    const bool endsWithKernelFinish = records.back().version == RecordVersion::KERNEL_RECORD &&
        records.back().payload.kernelRecord.recordType == RecordType::KERNEL_FINISH;
    RuntimeContext &ctx = RuntimeContext::Instance();
    ParseTask task;
    task.records = std::move(records);
    task.ctx.deviceInfo = ctx.deviceSummary_;
    task.ctx.kernelSummary = ctx.kernelSummary_;
    task.ctx.kernelIdx = ctx.kernelIdx_;
    task.ctx.kernelNameDisplay = ctx.kernelNameDisplay;
    task.ctx.rootTid = rootTid_;
    task.ctx.recordIncomplete = ctx.kernelDecodeState_->recordIncomplete;
    pipeline_.Submit(std::move(task));

    if (endsWithKernelFinish) {
        pipeline_.Drain();
    }
}

ParseOut Checker::ParseRecords(ParseTask &&task) {
    ParseOut out;
    out.memcheckCompletion = std::move(task.memcheckCompletion);
    // 遇到完成标记直接透传，不按普通记录解析
    if (out.memcheckCompletion) {
        return out;
    }
    // 池线程的 RuntimeContext 是 thread_local 的，需先恢复本任务的 device/kernel 上下文，解析输出才正确
    RestoreParseContext(task.ctx);

    out.ctx = std::move(task.ctx);
    out.records = std::move(task.records);
    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(
        config_, ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckFilterScope::SHARED_EVENTS);
    if (mask == INITCHECK_ALL_ADDRESS_SPACES) {
        out.events.reserve(out.records.size());
    }
    out.eventOffsets.reserve(out.records.size() + 1);
    out.eventOffsets.push_back(0);
    std::vector<SanEvent> recordEvents;
    recordEvents.reserve(4U);
    for (const auto &record : out.records) {
        // 解析当前记录，复用临时缓冲区的容量。
        recordEvents.clear();
        RecordPreProcess::GetInstance().Process(record, recordEvents);
        MarkRecordIncompleteIfNeeded(record, out.ctx.recordIncomplete, recordEvents);
        if (mask != INITCHECK_ALL_ADDRESS_SPACES) {
            // 单工具时在写入扁平缓冲区前过滤，避免缓存、复制和回放未选中的内存事件。
            recordEvents.erase(std::remove_if(recordEvents.begin(), recordEvents.end(),
                [mask](const SanEvent &event) { return !ShouldCollectInitcheckEvent(mask, event); }),
                recordEvents.end());
        }

        // 将当前记录的事件按原顺序移动追加到一维事件数组。
        const auto moveBegin = std::make_move_iterator(recordEvents.begin());
        const auto moveEnd = std::make_move_iterator(recordEvents.end());
        out.events.insert(out.events.end(), moveBegin, moveEnd);

        // 保存当前记录的结束偏移；没有事件时与上一个偏移相同。
        out.eventOffsets.push_back(out.events.size());
    }
    return out;
}

void Checker::DispatchParsed(ParseOut &out) {
    // 解析结果按提交顺序交付，到达此标记时，此前任务的解析结果已全部交付
    // 将标记转为广播事件，接在此前的内存检查工作之后，由消费线程处理并通知完成
    if (out.memcheckCompletion) {
        const auto index = static_cast<uint8_t>(ToolType::MEMCHECK);
        WorkArgs args{};
        args.eventType = BroadcastEvent::MEMCHECK_COMPLETION;
        args.memcheckCompletion = std::move(out.memcheckCompletion);
        EnqueueWork(index, std::move(args));
        return;
    }
    auto &records = out.records;
    const bool isKernelFinish = !records.empty() && records.back().version == RecordVersion::KERNEL_RECORD &&
        records.back().payload.kernelRecord.recordType == RecordType::KERNEL_FINISH;
    DisableInitCheckOnIncompleteRecord(out.ctx.recordIncomplete);
    // 整批事件只读共享；消费者仅在实际过滤事件时生成局部副本。
    const auto rawBatch = std::make_shared<const RawBatch>(
        RawBatch{std::move(out.records), std::move(out.eventOffsets), std::move(out.events)});
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (IsNeedFilterDbi(i) || IsConsumerDisabledByIncompleteRecord(i, out.ctx.recordIncomplete)) {
            continue;
        }
        if (sanitizerArr_[i] != nullptr) {
            WorkArgs workargs{};
            workargs.eventType = BroadcastEvent::KERNEL_BLOCK_ARRIVED;
            workargs.rawBatch = rawBatch;
            EnqueueWork(i, std::move(workargs));
        }
    }

    if (isKernelFinish) {
        workerCv_.notify_all();
        for (uint8_t i = 0; i < TOOL_NUM; ++i) {
            if (sanitizerArr_[i] == nullptr) {
                continue;
            }
            if (IsNeedFilterDbi(i)) {
                continue;
            }
            std::unique_lock<std::mutex> lock(mtx_[i]);
            producerCv_.wait(lock, [this, i]() { return done_[i]; });
        }
        printMissDebugLine_ = false;
        auto errorCounts = decltype(errorCounts_){};
        std::swap(errorCounts, errorCounts_);
        DisplaySanitizerEnd(errorCounts);
    } else {
        workerCv_.notify_all();
    }

    if (enableDebugLog_) {
        for (const auto &record : rawBatch->records) {
            std::stringstream ss;
            ss << record << ", deviceId:" << RuntimeContext::Instance().GetDeviceId();
            SAN_LOG("%s", ss.str().c_str());
        }
    }
}

void Checker::Finish()
{
    // The caller must stop external producers first; this is not a closing protocol.
    // 先等所有已提交的 block 解析并分发完成，再停解析流水线
    pipeline_.Drain();
    pipeline_.Shutdown();
    if (!workers_.empty()) {
        for (uint8_t i = 0; i < TOOL_NUM; ++i) {
            if (sanitizerArr_[i] != nullptr) {
                WorkArgs workargs{};
                workargs.eventType = BroadcastEvent::STOP;
                EnqueueWork(i, std::move(workargs));
            }
        }
        workerCv_.notify_all();
        for (auto &worker: workers_) {
            worker.join();
        }
        workers_.clear();
    }
    // dump mem leak errors
    for (uint8_t i = 0; i < TOOL_NUM; ++i) {
        if (sanitizerArr_[i] != nullptr) {
            sanitizerArr_[i]->Exit();
        }
    }
}

std::shared_future<void> Checker::CaptureMemcheckCompletion() {
    // 创建检查完成通知：promise 留给消费线程，shared_future 供派发线程等待
    auto completion = std::make_shared<std::promise<void>>();
    auto ready = completion->get_future().share();
    const auto index = static_cast<uint8_t>(ToolType::MEMCHECK);
    // memcheck 未使能时直接返回已完成的 future，无阻塞行为
    if (sanitizerArr_[index] == nullptr) {
        completion->set_value();
        return ready;
    }

    // 将无需解析的完成标记提交到解析流水线，随此前任务按提交顺序进入内存检查消费队列
    // 消费线程处理到标记后才通知完成；此处返回通知，不等待此前检查结束
    ParseTask task{};
    task.memcheckCompletion = std::move(completion);
    pipeline_.Submit(std::move(task));
    return ready;
}

} // namespace Sanitizer
