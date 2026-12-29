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


#include "race_sanitizer.h"
#include <sstream>
#include <algorithm>
#include <set>
#include "core/framework/config_manager.h"
#include "core/framework/platform_config.h"
#include "core/framework/runtime_context.h"
#include "core/framework/record_format.h"
#include "core/framework/utility/log.h"
#include "alg_framework/race_alg_factory.h"
#include "core/framework/format_converter.h"
#include "race_info_display.h"

namespace {

uint8_t inline ThreadRaceToAccessType(Sanitizer::KernelErrorType errorType, bool isSecondEvent = false)
{
    if (errorType == Sanitizer::KernelErrorType::THREAD_RW_RACE) {
        if (isSecondEvent) {
            return static_cast<uint8_t>(Sanitizer::AccessType::READ);
        }
        return static_cast<uint8_t>(Sanitizer::AccessType::WRITE);
    } else if (errorType == Sanitizer::KernelErrorType::THREAD_WR_RACE) {
        if (isSecondEvent) {
            return static_cast<uint8_t>(Sanitizer::AccessType::WRITE);
        }
        return static_cast<uint8_t>(Sanitizer::AccessType::READ);
    } else if (errorType == Sanitizer::KernelErrorType::THREAD_WW_RACE) {
        return static_cast<uint8_t>(Sanitizer::AccessType::WRITE);
    }
    return 0U;
}

// 硬同步/MSTX 核间同步事件需要同时送入 AIV/AIC 两个 checker。
bool IsCrossCoreSyncEvent(const Sanitizer::SanEvent &event) {
    if (event.type == Sanitizer::EventType::CROSS_CORE_SYNC_EVENT) {
        return true;
    }
    if (event.type != Sanitizer::EventType::MSTX_CROSS_SYNC_EVENT) {
        return false;
    }
    const auto opType = event.eventInfo.mstxCrossInfo.opType;
    return opType == Sanitizer::SyncType::MSTX_SET_CROSS || opType == Sanitizer::SyncType::MSTX_WAIT_CROSS;
}

bool HasIncompleteKernelFinish(Sanitizer::EventRange events) {
    for (const auto &event : events) {
        if (event.type == Sanitizer::EventType::SANITIZER_CONTROL_EVENT &&
            event.eventInfo.sanitizerControlInfo.type == Sanitizer::SanitizerControlType::KERNEL_FINISH &&
            event.eventInfo.sanitizerControlInfo.recordIncomplete) {
            return true;
        }
    }
    return false;
}
}

namespace Sanitizer {
enum class RaceAlgCheckBlockType: uint8_t {
    RACE_ALG_AIV_CHECK = 0U, // AIV核内检测算法
    RACE_ALG_AIC_CHECK, // AIC核内检测算法
    RACE_ALG_AIV_PIPE_CHECK, // AIV核内单一流水检测算法
    RACE_ALG_AIC_PIPE_CHECK, // AIC核内单一流水检测算法
    RACE_ALG_ALL_BLOCK_CHECK, // 核间检测算法
};

bool RaceSanitizer::SetDeviceInfo(DeviceInfoSummary const &deviceInfo, Config const &config)
{
    checkBlockId_ = config.checkBlockId;
    deviceType_ = deviceInfo.device;
    simtErrors_ = std::make_shared<std::vector<RaceDispInfo>>();
    return false;
}

bool RaceSanitizer::SetKernelInfo(KernelSummary const &kernelInfo)
{
    recordIncomplete_ = false;
    recordWindow_ = {};
    aheadDccis_.clear();
    afterDccis_.clear();
    if (simtErrors_ != nullptr) {
        simtErrors_->clear();
    }
    if (kernelInfo.kernelType == KernelType::AICPU) {
        return false;
    }
    if (kernelInfo.blockDim >= MAX_BLOCKDIM_NUMS) {
        return false;
    }
    static const std::map<RaceAlgCheckBlockType, RaceCheckType> RACE_ALG_MAP = {
        {RaceAlgCheckBlockType::RACE_ALG_AIV_CHECK, RaceCheckType::SINGLE_BLOCK_CHECK},
        {RaceAlgCheckBlockType::RACE_ALG_AIC_CHECK, RaceCheckType::SINGLE_BLOCK_CHECK},
        {RaceAlgCheckBlockType::RACE_ALG_AIV_PIPE_CHECK, RaceCheckType::SINGLE_PIPE_CHECK},
        {RaceAlgCheckBlockType::RACE_ALG_AIC_PIPE_CHECK, RaceCheckType::SINGLE_PIPE_CHECK},
        {RaceAlgCheckBlockType::RACE_ALG_ALL_BLOCK_CHECK, RaceCheckType::CROSS_BLOCK_CHECK},
    };
    for (uint8_t i = 0; i <= static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_ALL_BLOCK_CHECK); i++) {
        auto it = RACE_ALG_MAP.find(static_cast<RaceAlgCheckBlockType>(i));
        RaceCheckType checkType = it == RACE_ALG_MAP.end() ? RaceCheckType::SINGLE_BLOCK_CHECK : it->second;
        raceAlgs_[i] = RaceAlgFactory::Create(checkType, kernelInfo.kernelType, deviceType_, kernelInfo.blockDim);
    }
    return true;
}

inline bool RaceSanitizer::IsTargetBlockId(uint32_t blockId)
{
    if (blockId == static_cast<uint32_t>(checkBlockId_)) {
        return true;
    }
    if (blockId == defaultCheckBlockId_ && checkBlockId_ == CHECK_ALL_BLOCK) {
        return true;
    }
    return false;
}

bool RaceSanitizer::IsTargetEvent(const SanEvent &event, BlockType targetBlockType)
{
    if (event.type == EventType::SANITIZER_CONTROL_EVENT) {
        return true;
    }

    uint32_t targetBlockId = checkBlockId_ == CHECK_ALL_BLOCK ? defaultCheckBlockId_ : checkBlockId_;
    if (event.loc.coreId == targetBlockId && event.loc.blockType == targetBlockType) {
        return true;
    }
    /// 则其他核只有硬同步和mstx核间同步事件会入队
    if (event.type == EventType::MSTX_CROSS_SYNC_EVENT &&
        (event.eventInfo.mstxCrossInfo.opType == SyncType::MSTX_SET_CROSS ||
        event.eventInfo.mstxCrossInfo.opType == SyncType::MSTX_WAIT_CROSS)) {
        return true;
    }
    return event.type == EventType::CROSS_CORE_SYNC_EVENT;
}

void RaceSanitizer::MergeSimtErrors()
{
    std::vector<RaceDispInfo> uniqueErrors;
    if (simtErrors_ == nullptr) {
        SAN_ERROR_LOG("simt errors is nullptr");
        return;
    }
    for (const auto &current : *simtErrors_) {
        bool found = false;
        for (auto &exist : uniqueErrors) {
            if (current.IsSameSimt(exist)) {
                found = true;
                exist.UpdateMinThreadLoc(current);
                break;
            }
        }
        if (!found) {
            uniqueErrors.push_back(current);
        }
    }
    simtErrors_->clear();
    simtErrors_->assign(uniqueErrors.begin(), uniqueErrors.end());
}

void RaceSanitizer::RaceSanitizerRecord(std::shared_ptr<std::vector<RaceDispInfo>> p)
{
    // build pc stack map cache
    std::set<uint64_t> pcOffsets;
    for (RaceDispInfo const &error : *p) {
        pcOffsets.insert(error.p1.pc);
        pcOffsets.insert(error.p2.pc);
    }
    CallStack::Instance().CachePcOffsets(RuntimeContext::Instance().kernelSummary_.kernelName, pcOffsets);

    for (const auto &it : *p) {
        msgFunc_(LogLv::ERROR, [&it](void) {
            std::stringstream ss;
            ss << it << std::endl;
            return DetectionInfo{ToolType::RACECHECK, ss.str()};
        });
    }
}

void RaceSanitizer::SingleBlockRaceCheck(EventRange events)
{
    const uint32_t targetBlockId = checkBlockId_ == CHECK_ALL_BLOCK ? defaultCheckBlockId_ : checkBlockId_;
    auto &aivChecker = raceAlgs_[static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_AIV_CHECK)];
    auto &aicChecker = raceAlgs_[static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_AIC_CHECK)];
    for (const auto &event : events) {
        if (event.type == EventType::SANITIZER_CONTROL_EVENT || IsCrossCoreSyncEvent(event)) {
            aivChecker->Do(event);
            aicChecker->Do(event);
            continue;
        }
        if (event.loc.coreId != targetBlockId) {
            continue;
        }
        if (event.loc.blockType == BlockType::AIVEC || event.loc.blockType == BlockType::AICORE) {
            aivChecker->Do(event);
        } else if (event.loc.blockType == BlockType::AICUBE) {
            aicChecker->Do(event);
        }
    }
}

void RaceSanitizer::SinglePipeRaceCheck(EventRange events)
{
    for (const auto &event : events) {
        if ((IsTargetBlockId(event.loc.coreId) && (event.loc.blockType == BlockType::AIVEC ||
            event.loc.blockType == BlockType::AICORE)) || event.type == EventType::SANITIZER_CONTROL_EVENT) {
            raceAlgs_[static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_AIV_PIPE_CHECK)]->Do(event);
        }
    }
    for (const auto &event : events) {
        if ((IsTargetBlockId(event.loc.coreId) && event.loc.blockType == BlockType::AICUBE) ||
            event.type == EventType::SANITIZER_CONTROL_EVENT) {
            raceAlgs_[static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_AIC_PIPE_CHECK)]->Do(event);
        }
    }
}

void RaceSanitizer::AllBlockRaceCheck(EventRange events)
{
    if (checkBlockId_ != CHECK_ALL_BLOCK) {
        return;
    }
    for (const auto &event : events) {
        raceAlgs_[static_cast<uint8_t>(RaceAlgCheckBlockType::RACE_ALG_ALL_BLOCK_CHECK)]->Do(event);
    }
}

bool RaceSanitizer::CheckRecordBeforeProcess(const SanitizerRecord &record)
{
    // 预处理当前仅处理KernelRecord
    if (record.version == RecordVersion::KERNEL_RECORD) {
        return true;
    }
    return false;
}

void RaceSanitizer::DoImpl(const SanitizerRecord &record, EventRange events) {
    if (recordIncomplete_ || IsMstxRecordWithTensor(record)) {
        return;
    }

    if (events.empty()) {
        return;
    }

    // 进行检测：分核内（流水间和流水内）、核间遍历events，处理后进行检测
    // 分发循环只做轻量事件入容器（stage-1）；重活（stage-2）已异步提交，见各 alg 的 Do
    SingleBlockRaceCheck(events);
    SinglePipeRaceCheck(events);
    AllBlockRaceCheck(events);

    // 等所有 alg 的 stage-2（PipeLine 模拟 + RunAlgorithm）跑完，再取结果
    for (auto &it : raceAlgs_) {
        if (it) { it->WaitFinished(); }
    }

    // 同一阻塞可能被多个算法观察到。所有回放结束后，每个 kernel 只提示一次。
    if (msgFunc_ && record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH) {
        for (const auto &alg : raceAlgs_) {
            const auto *queue = alg->GetStuckQueue();
            if (queue == nullptr) {
                continue;
            }
            const auto &event = queue->Front();
            const auto core = event.loc.coreId;
            const auto pipe = event.pipe;
            const auto serial = event.serialNo;
            const auto remaining = queue->Size();
            msgFunc_(LogLv::WARN, [core, pipe, serial, remaining] {
                std::stringstream ss;
                ss << "Racecheck results may be incomplete. Replay stalled on core " << core << ", " << pipe
                   << ", serialNo " << serial << ". Remaining events in this queue: " << remaining << std::endl;
                return DetectionInfo{ToolType::RACECHECK, ss.str()};
            });
            break;
        }
    }

    // 显示竞争结果
    for (const auto &it : raceAlgs_) {
        if (it->IsFinished()) {
            RaceSanitizerRecord(it->GetResult());
        }
    }

    // 显示simt核内线程间的竞争结果
    if (record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH) {
        MergeSimtErrors();
        RaceSanitizerRecord(simtErrors_);
        simtErrors_->clear();
    }

    // 收集并上报 mode4 场景 flag_id 非法告警
    std::vector<CrossCoreSyncWarnInfo> allWarnInfos;
    for (const auto &it : raceAlgs_) {
        if (it->IsFinished()) {
            const auto &warnInfos = it->GetFlagIdWarnInfo();
            allWarnInfos.insert(allWarnInfos.end(), warnInfos.begin(), warnInfos.end());
            it->ClearFlagIdWarnInfo();
        }
    }
    ReportFlagIdWarnInfo(allWarnInfos);
}

void RaceSanitizer::Do(const SanitizerRecord &record, const std::vector<SanEvent> &events) {
    DoEvents(record, EventRange(events));
}

void RaceSanitizer::DoEvents(const SanitizerRecord &record, EventRange events) {
    if (record.version == RecordVersion::MEMORY_RECORD) {
        return;
    }

    if (HasIncompleteKernelFinish(events)) {
        recordIncomplete_ = true;
    }
    if (recordIncomplete_) {
        recordWindow_ = {};
        aheadDccis_.clear();
        afterDccis_.clear();
        if (simtErrors_ != nullptr) {
            simtErrors_->clear();
        }
        return;
    }

    // if checkDcci disabled, skip record window caching
    if (!ConfigManager::Instance().Get().checkDcci) {
        return DoImpl(record, events);
    }

    KernelRecord const &kernelRecord = record.payload.kernelRecord;
    // The DCCI window outlives the borrowed range and modifies its events.
    std::vector<SanEvent> ownedEvents;
    if (!events.empty()) {
        ownedEvents.assign(events.begin(), events.end());
    }
    recordWindow_.push({record, std::move(ownedEvents)});

    // clear queue
    if (kernelRecord.recordType == RecordType::BLOCK_FINISH || kernelRecord.recordType == RecordType::KERNEL_FINISH ||
        kernelRecord.recordType == RecordType::FINISH) {
        while (!recordWindow_.empty()) {
            PopWindowRecord(aheadDccis_, afterDccis_);
        }
        aheadDccis_.clear();
        afterDccis_.clear();
        return;
    }

    if (kernelRecord.recordType == RecordType::DCCI) {
        afterDccis_.push_back(kernelRecord);
    }

    if (recordWindow_.size() > MAX_WINDOW_SIZE) {
        PopWindowRecord(aheadDccis_, afterDccis_);
    }
}

void RaceSanitizer::PopWindowRecord(std::deque<KernelRecord> &aheadDccis_, std::deque<KernelRecord> &afterDccis_) {
    auto &front = recordWindow_.front();
    if (front.first.payload.kernelRecord.recordType == RecordType::DCCI) {
        aheadDccis_.push_back(front.first.payload.kernelRecord);
    } else {
        // update DCCI distance in events
        for (auto &event : front.second) {
            if (event.type != EventType::MEM_EVENT) {
                continue;
            }
            if (event.pipe != PipeType::PIPE_S && event.pipe != PipeType::PIPE_S_CAL) {
                continue;
            }
            event.eventInfo.memInfo.dcciDistance =
                NearestDcciDistance(front.first.payload.kernelRecord, event, aheadDccis_, afterDccis_);
        }
    }

    DoImpl(front.first, front.second);

    if (!aheadDccis_.empty() &&
        aheadDccis_.front().serialNo + MAX_WINDOW_SIZE < front.first.payload.kernelRecord.serialNo) {
        aheadDccis_.pop_front();
    }
    if (!afterDccis_.empty() && afterDccis_.front().serialNo == front.first.payload.kernelRecord.serialNo) {
        afterDccis_.pop_front();
    }
    recordWindow_.pop();
}

uint32_t RaceSanitizer::NearestDcciDistance(KernelRecord const &kernelRecord, SanEvent const &event,
    std::deque<KernelRecord> &aheadDccis_, std::deque<KernelRecord> &afterDccis_) const {
    if (event.eventInfo.memInfo.opType != AccessType::READ && event.eventInfo.memInfo.opType != AccessType::WRITE) {
        return 0;
    }

    if (event.eventInfo.memInfo.opType == AccessType::READ) {
        for (auto it = aheadDccis_.crbegin(); it != aheadDccis_.crend(); ++it) {
            if (DoesDcciHaveEffect(event, it->payload.dcciRecord)) {
                return kernelRecord.serialNo - it->serialNo;
            }
        }
    } else {
        for (auto it = afterDccis_.cbegin(); it != afterDccis_.cend(); ++it) {
            if (DoesDcciHaveEffect(event, it->payload.dcciRecord)) {
                return it->serialNo - kernelRecord.serialNo;
            }
        }
    }

    return 0;
}

bool RaceSanitizer::DoesDcciHaveEffect(SanEvent const &event, DcciRecord const &dcciRecord) const {
    // only check dcci on GM
    if (dcciRecord.type == DcciDstType::CACHE_LINE_UB || dcciRecord.space != AddressSpace::GM) {
        return false;
    }
    if (event.eventInfo.memInfo.memType != MemType::GM) {
        return false;
    }

    // dcci on entire cache line always takes effect
    if (dcciRecord.entire == DcciEntireType::ENTIRE_DATA_CACHE) {
        return true;
    }

    // dcci 作用于 Scalar DCache，粒度取 AIC/AIV DCache 行大小：A2/A3(2201)、A5(3510) 与 A6(9201) 均为 64B。
    // 不是 L2 行（A2 512B、A5 128B/512B），也不是 host tiling 的 GetCacheLineSize()(256B)。
    std::size_t cacheLineSize;
    if (deviceType_ > DeviceType::ASCEND_910B_START && deviceType_ < DeviceType::ASCEND_910B_END) {
        cacheLineSize = 64;
    } else if (IsAscend95(deviceType_) || IsAscend96(deviceType_)) {
        cacheLineSize = 64;
    } else {
        SAN_WARN_LOG("Device type %u not in cache line spec map", static_cast<uint32_t>(deviceType_));
        return false;
    }
    // check if on same cache line
    return event.eventInfo.memInfo.addr / cacheLineSize == dcciRecord.addr / cacheLineSize;
}

void RaceSanitizer::ReportFlagIdWarnInfo(const std::vector<CrossCoreSyncWarnInfo> &warnInfos) {
    // 去重、缓存调用栈与打屏上报统一走公共函数
    ReportFlagIdWarnInfos(warnInfos, RuntimeContext::Instance().kernelSummary_.kernelName, msgFunc_);
}

void RaceSanitizer::ParseOnlineError(const KernelErrorRecord &record, BlockType blockType, uint64_t serialNo)
{
    if (recordIncomplete_) {
        return;
    }
    if (simtErrors_ == nullptr) {
        SAN_ERROR_LOG("simt errors is nullptr");
        return;
    }

    for (size_t errorIdx = 0; errorIdx < record.errorNum; ++errorIdx) {
        const KernelErrorDesc &kernelErrorDesc = record.kernelErrorDesc[errorIdx];
        if (kernelErrorDesc.errorType >= KernelErrorType::MAX) {
            SAN_ERROR_LOG("Unknown kernel error type: %u", static_cast<uint32_t>(kernelErrorDesc.errorType));
            continue;
        }

        if (kernelErrorDesc.errorType == KernelErrorType::THREAD_RW_RACE ||
            kernelErrorDesc.errorType == KernelErrorType::THREAD_WR_RACE ||
            kernelErrorDesc.errorType == KernelErrorType::THREAD_WW_RACE) {
            RaceDispInfo error{};
            error.isOnlineError = true;
            ErrorEvent event{};
            auto &errorDesc = kernelErrorDesc.payload.raceDesc;
            event.SetDeviceIdKernelIdx();
            event.coreId = kernelErrorDesc.location.blockId;
            event.addr = errorDesc.addr;
            event.pc = kernelErrorDesc.location.pc;
            event.fileNo = kernelErrorDesc.location.fileNo;
            event.lineNo = kernelErrorDesc.location.lineNo;
            event.blockType = blockType;
            event.isSimt = true;
            event.accessType = ThreadRaceToAccessType(kernelErrorDesc.errorType);
            event.memType = static_cast<uint8_t>(AddrSpaceToMemType(kernelErrorDesc.space));
            event.threadLoc = kernelErrorDesc.threadLoc;
            error.p1 = event;

            event.accessType = ThreadRaceToAccessType(kernelErrorDesc.errorType, true);
            event.pc = errorDesc.conflictedLocation.pc;
            event.fileNo = errorDesc.conflictedLocation.fileNo;
            event.lineNo = errorDesc.conflictedLocation.lineNo;
            event.threadLoc = errorDesc.conflictedThreadLoc;
            error.p2 = event;
            simtErrors_->emplace_back(error);
        }
    }
}

void RaceSanitizer::RegisterNotifyFunc(const MSG_FUNC &func) { msgFunc_ = func; }

void RaceSanitizer::Exit()
{
    // 兜底等待所有 alg 的 stage-2 完成
    for (auto &a : raceAlgs_) {
        if (a) { a->WaitFinished(); }
    }
}

static std::shared_ptr<SanitizerBase> CreateRaceSanitizer()
{
    return std::make_shared<RaceSanitizer>();
}

static RegisteSanitizer g_regRaceSanitizer(ToolType::RACECHECK, CreateRaceSanitizer);
}
