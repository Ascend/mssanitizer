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

#include "pipeline_replayer.h"
#include "core/framework/utility/log.h"

namespace Sanitizer {

void PipelineReplayer::Init(KernelType kernelType, DeviceType deviceType, uint32_t blockDim, bool compactMemoryRuns)
{
    kernelType_ = kernelType;
    deviceType_ = deviceType;
    blockDim_ = blockDim;
    uint32_t totalBlockNum =
        NeedExpandBlockDim(kernelType, deviceType) ? blockDim * GetMixSubBlockDim(deviceType) : blockDim;
    eventContainer_.Init(totalBlockNum);
    unitFlag_ = L0cUnitFlag(deviceType, false);
    compactMemoryRuns_ = compactMemoryRuns;
    lastWasMemoryRun_.assign(compactMemoryRuns ? totalBlockNum : 0U, 0U);
    // 跨 kernel 复用需要清空，否则上一 kernel 未配对的 SET_FLAG 会满足本 kernel 的 WAIT_FLAG，造成同步问题漏报。
    syncDB_.assign(totalBlockNum, {});
    crossCoreSyncInfoContainer_.Init(totalBlockNum, kernelType, deviceType);

    getRlsBufMap_.clear();
    getBufCount_.clear();
    crossCoreBarrier_.clear();
    isFinished_ = false;
    memEventCount_ = 0U;
}

void PipelineReplayer::Do(const SanEvent& event)
{
    if (event.type != EventType::SANITIZER_CONTROL_EVENT ||
        event.eventInfo.sanitizerControlInfo.type != SanitizerControlType::KERNEL_FINISH) {
        // 压缩前统计全部输入内存事件，保证回放前预分配仍按原始事件总数计算。
        const bool isMemory = event.type == EventType::MEM_EVENT || event.type == EventType::DYNAMIC_MEM_EVENT;
        if (isMemory) {
            ++memEventCount_;
        }
        auto blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_);
        if (compactMemoryRuns_ && blockIndex < lastWasMemoryRun_.size()) {
            // 连续内存段按 block 独立维护，其他 block 的交错事件不截断本 block 的内存段。
            auto &lastWasMemory = lastWasMemoryRun_[blockIndex];
            if (unitFlag_.QueueReset(event, eventContainer_, blockIndex)) {
                lastWasMemory = 0U;
                return;
            }
            if (isMemory && !L0cUnitFlag::IsAccess(event) &&
                !(event.type == EventType::DYNAMIC_MEM_EVENT &&
                    event.eventInfo.dynamicOpInfo.memType == MemType::L0C)) {
                if (lastWasMemory) {
                    return;
                }
                lastWasMemory = 1U;
                // 保留一次原 S 队列的非阻塞出队，维持卡死判定所需的零/非零推进语义，并避免 MEMCPY_BLOCKS 拆分。
                // TIME_EVENT 固定在 S 队列，不迁移也不触发内存回调；仅压缩模式使用，默认 initcheck 回放不变。
                SanEvent marker = event;
                marker.type = EventType::TIME_EVENT;
                marker.pipe = PipeType::PIPE_S;
                marker.timeInfo = nullptr;
                eventContainer_.Push(marker, PipeType::PIPE_S, blockIndex);
                return;
            }
            lastWasMemory = 0U;
        }
        // Invalid block indices still reach Push's original diagnostic.
        eventContainer_.Push(event, PipeType::PIPE_S, blockIndex);
        return;
    }

    // KERNEL_FINISH：启动流水线回放
    PipeLine pipeLine(eventContainer_);
    pipeLine.RegisterEventFunc(
        std::bind(&PipelineReplayer::ProcessEvent, this, std::placeholders::_1));
    pipeLine.Run();

    // 若回放因卡死退出（队列非空），通知外部各队列首个未处理事件
    if (callback_ && !eventContainer_.IsEmpty()) {
        eventContainer_.ForEachFrontEvent(
            [this](const SanEvent &stuckEvent) { callback_(ReplayerCallbackType::ALL_DEVICE_STUCK, stuckEvent); });
    }

    isFinished_ = true;
}

bool PipelineReplayer::IsFinished() const
{
    return isFinished_;
}

uint64_t PipelineReplayer::GetMemEventCount() const
{
    return memEventCount_;
}

void PipelineReplayer::RegisterCallback(const EventCallback &callback) { callback_ = callback; }

// 事件分发
ReturnType PipelineReplayer::ProcessEvent(const SanEvent &event) {
    // 同步事件迁移到 event.pipe 对应的队列，让各 PIPE 并发推进（对齐 racecheck 的 RaceAlgImpl）。
    // 否则全部事件卡在 PIPE_S 单队列串行，"wait 排在其 set 之前"（多流水并行的正常形态：
    // set 挂生产者 PIPE、wait 挂目的 PIPE）的场景下该 set 永远消费不到，导致误报卡死。
    // synccheck 保留的 UnitFlag 访存可能阻塞，须进入目标流水。
    // initcheck 按记录顺序在 PIPE_S 回放访存，避免跨流水轮转打乱先写后读。
    const bool isMemEvent = (event.type == EventType::MEM_EVENT || event.type == EventType::DYNAMIC_MEM_EVENT);
    const PipeType curPipe = eventContainer_.GetPipeIndex();
    if ((!isMemEvent || compactMemoryRuns_) && curPipe != event.pipe &&
        static_cast<uint32_t>(event.pipe) < static_cast<uint32_t>(PipeType::SIZE)) {
        const uint32_t blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_);
        eventContainer_.Push(event, event.pipe, blockIndex);
        return ReturnType::PROCESS_OK;
    }

    // 把访存交给目标流水回放
    if (compactMemoryRuns_ && (isMemEvent || event.type == EventType::REGISTER_EVENT)) {
        return unitFlag_.Replay(event);
    }

    switch (event.type) {
        case EventType::SYNC_EVENT:
            return ProcessSyncEvent(event);
        case EventType::CROSS_CORE_SYNC_EVENT:
            return ProcessBlockSyncEvent(event);
        case EventType::CROSS_CORE_SOFT_SYNC_EVENT:
            return ProcessBlockSoftSyncEvent(event);
        case EventType::MSTX_CROSS_SYNC_EVENT:
            return ProcessMstxCrossSyncEvent(event);
        case EventType::MSTX_CROSS_CORE_BARRIER:
            return ProcessMstxCrossCoreBarrier(event);
        case EventType::MSTX_CROSS_NPU_BARRIER:
            return ProcessMstxCrossNpuBarrier(event);
        case EventType::BUF_SYNC_EVENT:
            return ProcessGetRlsBufSyncEvent(event);
        // 时间事件 —— 不涉及同步，直接通过
        case EventType::TIME_EVENT:
            return ReturnType::PROCESS_OK;
        case EventType::MEM_EVENT:
        case EventType::DYNAMIC_MEM_EVENT:
            return ProcessMemEvent(event);
        default:
            break;
    }
    return ReturnType::PROCESS_OK;
}

ReturnType PipelineReplayer::ProcessMemEvent(const SanEvent& event) {
    // 将内存事件传到外部
    if (callback_) {
        callback_(ReplayerCallbackType::MEMORY_EVENT, event);
    }
    return ReturnType::PROCESS_OK;
}

// PIPE 间同步只需判断配对，无需保存或合并 VT；每个 block 内以完整五元组匹配。
// 键包含 srcPipe、dstPipe、eventId、memType、isRetrogress，重复 SET 分别计数，每次成功 WAIT 仅消费一个。
ReturnType PipelineReplayer::ProcessSyncEvent(const SanEvent& event)
{
    auto e = SyncEvent{};
    e.info.srcPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.srcPipe);
    e.info.dstPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.dstPipe);
    e.info.eventId = static_cast<uint8_t>(event.eventInfo.syncInfo.eventId);
    e.info.memType = static_cast<uint8_t>(event.eventInfo.syncInfo.memType);
    e.info.isRetrogress = event.eventInfo.syncInfo.isRetrogress;

    uint32_t blockIdx = GetEventBlockIndex(event, kernelType_, deviceType_);

    if (event.eventInfo.syncInfo.opType == SyncType::SET_FLAG) {
        ++syncDB_[blockIdx][e];
        return ReturnType::PROCESS_OK;
    }

    if (event.eventInfo.syncInfo.opType == SyncType::WAIT_FLAG) {
        auto &syncCounts = syncDB_[blockIdx];
        auto it = syncCounts.find(e);
        if (it != syncCounts.end() && it->second != 0U) {
            --it->second;
            return ReturnType::PROCESS_OK;
        } else {
            return ReturnType::PROCESS_STALLED;
        }
    }

    return ReturnType::PROCESS_OK;
}

// 核间硬同步 (FFTS: Mode0~4)，复用 CrossCoreSyncInfoContainer
ReturnType PipelineReplayer::ProcessBlockSyncEvent(const SanEvent& event)
{
    uint32_t blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_);
    auto& fftsInfo = event.eventInfo.fftsSyncInfo;
    VectorTime vt{};

    // 以记录里上报的 vec 子核数为准（__mix__(0,1)取1、__mix__(1,2)取2），
    // 否则全 AIV 阻塞的到齐数会算错，导致误报卡死。
    if (fftsInfo.vecSubBlockDim >= 1U && fftsInfo.vecSubBlockDim <= GetVecSubBlockDim(deviceType_)) {
        crossCoreSyncInfoContainer_.SetVecSubBlockDim(fftsInfo.vecSubBlockDim);
    }

    if (fftsInfo.opType == SyncType::FFTS_SYNC) {
        crossCoreSyncInfoContainer_.SetBlockSyncInfo(fftsInfo.flagId,
            static_cast<FftsSyncMode>(fftsInfo.mode), blockIndex, vt, fftsInfo.vecSubBlockDim, event.loc,
            event.serialNo);
        return ReturnType::PROCESS_OK;
    } else if (fftsInfo.opType == SyncType::WAIT_FLAG_DEV) {
        if (crossCoreSyncInfoContainer_.GetBlockSyncInfo(fftsInfo.flagId, blockIndex, vt)) {
            return ReturnType::PROCESS_OK;
        }
    } else if (fftsInfo.opType == SyncType::WAIT_INTRA_BLOCK) {
        if (crossCoreSyncInfoContainer_.GetIntraBlockSyncInfo(fftsInfo.flagId, blockIndex, vt)) {
            return ReturnType::PROCESS_OK;
        }
    }
    return ReturnType::PROCESS_STALLED;
}

// 核间软同步 (IB_SET / IB_WAIT / SYNC_ALL)，复用 CrossCoreSyncInfoContainer
ReturnType PipelineReplayer::ProcessBlockSoftSyncEvent(const SanEvent& event)
{
    uint32_t blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_);
    uint32_t curPipe = eventContainer_.GetQueIndex();
    auto& softSyncInfo = event.eventInfo.softSyncInfo;
    VectorTime vt{}; // SyncAll 内部会调用 UpdateLogicTime(vt, pipeIdx)；稀疏表示无尺寸约束

    if (softSyncInfo.opType == SyncType::SYNC_ALL) {
        if (!crossCoreSyncInfoContainer_.SyncAll(blockIndex, softSyncInfo.usedCores, curPipe, vt)) {
            return ReturnType::PROCESS_STALLED;
        }
        return ReturnType::PROCESS_OK;
    } else if (softSyncInfo.opType == SyncType::IB_SET) {
        crossCoreSyncInfoContainer_.SetBlockSoftSyncInfo(softSyncInfo.eventID, blockIndex, vt);
        return ReturnType::PROCESS_OK;
    } else if (softSyncInfo.opType == SyncType::IB_WAIT) {
        if (crossCoreSyncInfoContainer_.GetBlockSoftSyncInfo(softSyncInfo.eventID,
                                                             softSyncInfo.waitCoreID, vt)) {
            return ReturnType::PROCESS_OK;
        }
    }
    return ReturnType::PROCESS_STALLED;
}

// MSTX 跨核同步 (MSTX_SET_CROSS / MSTX_WAIT_CROSS)
ReturnType PipelineReplayer::ProcessMstxCrossSyncEvent(const SanEvent& event)
{
    auto& mstxCrossInfo = event.eventInfo.mstxCrossInfo;
    VectorTime vt{};

    if (mstxCrossInfo.opType == SyncType::MSTX_SET_CROSS) {
        crossCoreSyncInfoContainer_.SetMstxCrossInfo(mstxCrossInfo, vt);
        return ReturnType::PROCESS_OK;
    } else if (mstxCrossInfo.opType == SyncType::MSTX_WAIT_CROSS) {
        // "多 wait"：同一 (addr, flagId) 的 set 可能被多个 wait 观察，记录里 wait 可以多于 set。
        // 取到 set 时消费一个（保持 set1->wait1、set2->wait2 的 FIFO 配对），
        // 取不到时按 producer 的上报语义区分：
        //   - isMore=true：上报点都是"读一次 GM 就返回"的轮询/通知（KFC RcvMessageImpl、FreeUB），
        //     指令本身不阻塞流水，多出来的 wait 直接放行；
        //   - isMore=false：真实阻塞等待，必须等对应 set 回放后才放行，否则报卡死。
        // 这里不再按"全 kernel 还剩多少 set"预判：那只说明"将来还会不会有 set"，
        // 不能说明"此刻 set 到没到"，用它让 isMore 的轮询等待会永久遮住本核后续事件。
        if (crossCoreSyncInfoContainer_.GetMstxCrossInfo(mstxCrossInfo, vt)) {
            return ReturnType::PROCESS_OK;
        }
        if (mstxCrossInfo.isMore) {
            return ReturnType::PROCESS_OK;
        }
    }
    return ReturnType::PROCESS_STALLED;
}

// MSTX 核间 Barrier，复用 BarrierDatabase
ReturnType PipelineReplayer::ProcessMstxCrossCoreBarrier(const SanEvent& event)
{
    auto& barrier = event.eventInfo.mstxCrossCoreBarrier;

    CrossNpuBarrierConf conf;
    conf.isAIVOnly = barrier.isAIVOnly;
    conf.usedDeviceNum = 1;
    conf.usedCoreNum = barrier.usedCoreNum;

    BarrierEvent<uint32_t>& barrierEvent = crossCoreBarrier_[conf];

    VectorTime vtSelf{};
    VectorTime vtGlobal;
    if (!barrierEvent.Wait(conf.usedCoreNum, event.loc.coreId, vtSelf, vtGlobal)) {
        return ReturnType::PROCESS_STALLED;
    }
    return ReturnType::PROCESS_OK;
}

// 卡间同步
ReturnType PipelineReplayer::ProcessMstxCrossNpuBarrier(const SanEvent& event)
{
    // 退化成核间同步（与原版逻辑一致）
    SanEvent decayEvent(event);
    decayEvent.type = EventType::MSTX_CROSS_CORE_BARRIER;
    MstxCrossCoreBarrier& crossCoreBarrier = decayEvent.eventInfo.mstxCrossCoreBarrier;
    MstxCrossNpuBarrier const &crossNpuBarrier = event.eventInfo.mstxCrossNpuBarrier;
    crossCoreBarrier.usedCoreId = crossNpuBarrier.usedCoreId;
    crossCoreBarrier.usedCoreNum = crossNpuBarrier.usedCoreNum;
    crossCoreBarrier.isAIVOnly = crossNpuBarrier.isAIVOnly;
    crossCoreBarrier.pipeBarrierAll = crossNpuBarrier.pipeBarrierAll;
    return ProcessMstxCrossCoreBarrier(decayEvent);
}

// BUF 同步：累计 release 次数 + 1 表示可用总容量，其中 1 是隐含的初始 buffer。
// rlsCount 是累计 release 门槛，getBufCount_ 则追踪已消费容量；两项条件需同时满足。
// 阻塞模式 GET 成功只增加消费次数，不扣减累计 release 次数，以保留后续 rlsCount 判断所需的历史。
ReturnType PipelineReplayer::ProcessGetRlsBufSyncEvent(const SanEvent& event)
{
    uint32_t blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_);
    const auto& bufSync = event.eventInfo.bufSyncInfo;
    auto bufKey = std::make_pair(blockIndex, bufSync.bufId);

    if (bufSync.opType == SyncType::GET_BUF && bufSync.mode == BufMode::BLOCK_MODE) {
        auto it = getRlsBufMap_.find(bufKey);
        uint64_t consumed = getBufCount_[bufKey];
        uint64_t available = (it == getRlsBufMap_.cend() ? 0 : it->second) + 1;

        if (bufSync.rlsCount == 0U) {
            if (consumed + 1 > available) {
                return ReturnType::PROCESS_STALLED;
            }
            ++getBufCount_[bufKey];

            // 每个buf_id的第一个get_buf，不具备阻塞作用
            return ReturnType::PROCESS_OK;
        }
        if (it == getRlsBufMap_.cend() || it->second < bufSync.rlsCount || consumed + 1 > available) {
            return ReturnType::PROCESS_STALLED;
        }
        ++getBufCount_[bufKey];
        return ReturnType::PROCESS_OK;
    } else if (bufSync.opType == SyncType::RLS_BUF) {
        ++getRlsBufMap_[bufKey];
    }
    return ReturnType::PROCESS_OK;
}

} // namespace Sanitizer
