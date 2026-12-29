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


#include "cross_core_race_alg_impl.h"

namespace Sanitizer {
CrossCoreRaceAlgImpl::CrossCoreRaceAlgImpl(KernelType kernelType, DeviceType deviceType, uint32_t blockDim)
    : RaceAlgBase(kernelType, deviceType, blockDim), unitFlag_(deviceType, false) {
    uint32_t totalBlockNum =
        NeedExpandBlockDim(kernelType, deviceType) ? blockDim * GetMixSubBlockDim(deviceType) : blockDim;
    vc_.resize(totalBlockNum * static_cast<uint8_t>(PipeType::SIZE));
    eventContainer_.Init(totalBlockNum);
    syncDB_.resize(totalBlockNum);
    crossCoreSyncInfoContainer_.Init(totalBlockNum, kernelType, deviceType);
    memChecker_.Init(kernelType, deviceType, RaceCheckType::CROSS_BLOCK_CHECK);
}

CrossCoreRaceAlgImpl::~CrossCoreRaceAlgImpl()
{
    // 先等后台 stage-2 结束：它还会访问本 alg（含派生类）的解析状态与成员
    WaitFinished();
}

void CrossCoreRaceAlgImpl::Do(const SanEvent &event)
{
    if (event.type != EventType::SANITIZER_CONTROL_EVENT ||
        event.eventInfo.sanitizerControlInfo.type != SanitizerControlType::KERNEL_FINISH) {
        // L0C上的UnitFlag也带有同步关系，缺了这一环会导致GM跨核竞争检测误报，因此需要加上L0C的同步事件
        if (event.type == EventType::MEM_EVENT && !NeedCrossCoreMemCheck(event.eventInfo.memInfo.memType) &&
            !L0cUnitFlag::IsAccess(event)) {
            return;
        }
        if (event.type == EventType::DYNAMIC_MEM_EVENT && event.eventInfo.dynamicOpInfo.memType != MemType::L0C &&
            !NeedCrossCoreMemCheck(event.eventInfo.dynamicOpInfo.memType)) {
            return;
        }
        CacheMstxCrossSet(event);
        auto blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::CROSS_BLOCK_CHECK);
        // FPC 重置已为 M 和 FIX 各排入一个标记，跳过默认入队以免重复处理。
        if (!unitFlag_.QueueReset(event, eventContainer_, blockIndex)) {
            eventContainer_.Push(event, PipeType::PIPE_S, blockIndex);
        }
        return;
    }
    // 阶段二 模拟PIPE流水执行，进行竞争分析（异步：提交后台，Do 立即返回）
    SubmitStage2([this]() {
        PipeLine pipeLine(eventContainer_);
        pipeLine.RegisterEventFunc(std::bind(&CrossCoreRaceAlgImpl::ProcessEvent, this, std::placeholders::_1));
        pipeLine.Run();
        memChecker_.RunAlgorithm();
    });
}

bool CrossCoreRaceAlgImpl::IsFinished() const
{
    return isFinished_.load(std::memory_order_acquire);
}

std::shared_ptr<std::vector<RaceDispInfo>> CrossCoreRaceAlgImpl::GetResult() const
{
    WaitFinished();
    return memChecker_.GetResult();
}

ReturnType CrossCoreRaceAlgImpl::ProcessEvent(const SanEvent &event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    if (eventContainer_.GetPipeIndex() != event.pipe) {
        // 当事件从PIPE_S(标量流水)发射到目标PIPE上去执行时，由于发射的动作隐含了"先后"关系
        // 所以需要更新向量时间，并用更新后的向量时间包装一个"时间事件"，插入到目标PIPE中,
        // 让PIPE_S和目标PIPE建立同步关系
        VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
        SanEvent e;
        e.serialNo = event.serialNo;
        e.loc.coreId = event.loc.coreId;
        e.type = EventType::TIME_EVENT;
        e.pipe = event.pipe;
        e.loc.blockType = event.loc.blockType;
        e.timeInfo = AllocTimeInfo(vc_[curPipe]);
        auto blockIdx = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::CROSS_BLOCK_CHECK);
        eventContainer_.Push(std::move(e), e.pipe, blockIdx);
        eventContainer_.Push(event, event.pipe, blockIdx);
        return ReturnType::PROCESS_OK;
    }
    // 带 UnitFlag 的静态 L0C 访存逐块交接，同时用当前流水的依赖传递向量时钟。
    const bool isUnitFlagAccess = L0cUnitFlag::IsAccess(event);
    const bool isUnitFlagResetOrDynamic = event.type == EventType::REGISTER_EVENT ||
        (event.type == EventType::DYNAMIC_MEM_EVENT && event.eventInfo.dynamicOpInfo.memType == MemType::L0C);
    ReturnType unitFlagResult = ReturnType::PROCESS_OK;
    if (isUnitFlagAccess) {
        unitFlagResult = unitFlag_.Replay(event, &dependencies_[curPipe]);
    }
    // 将寄存器事件和动态 L0C 访存交给 Replay。寄存器事件中只有 FPC 重置需要处理，等 M 和 FIX 都到达重置标记再清空块状态。
    // 动态 L0C 访存未在 UnitFlag 回放中逐块处理，因此回放器清空当前核的块状态。
    // 这两类事件无需传递向量时钟，Replay 第二个参数使用默认值 nullptr。
    if (isUnitFlagResetOrDynamic) {
        unitFlagResult = unitFlag_.Replay(event);
    }
    // PROCESS_PARTIAL 已经完成了部分块，必须先发布这些块携带的依赖，再等待同一事件继续回放。
    if (unitFlagResult == ReturnType::PROCESS_STALLED) {
        return unitFlagResult;
    }
    MergeCompleted(curPipe);
    if (unitFlagResult != ReturnType::PROCESS_OK) {
        return unitFlagResult;
    }
    // L0C 访存只用于建立 UnitFlag 同步证据。跨核竞争检查只比较 GM/UB，保持原有行为不把 L0C 当作跨核数据竞争。
    if (isUnitFlagAccess || isUnitFlagResetOrDynamic) {
        return ReturnType::PROCESS_OK;
    }
    // 当前流水即将用 FFTS_SYNC 通知其他核，或用 SET_FLAG 通知其他流水。
    // 发送前把经 UnitFlag 交接确认已完成的工作合入本流水的向量时钟，对端收到通知后也能得知这些工作已完成。
    if ((event.type == EventType::CROSS_CORE_SYNC_EVENT &&
         event.eventInfo.fftsSyncInfo.opType == SyncType::FFTS_SYNC) ||
        (event.type == EventType::SYNC_EVENT && event.eventInfo.syncInfo.opType == SyncType::SET_FLAG)) {
        auto dep = dependencies_.find(curPipe);
        if (dep != dependencies_.end()) {
            VectorClock::UpdateVectorTime(dep->second.completed, vc_[curPipe]);
        }
    }
    ReturnType result = ReturnType::PROCESS_OK;
    switch (event.type) {
        case EventType::SYNC_EVENT: result = ProcessSyncEvent(event); break;
        case EventType::MEM_EVENT: result = ProcessMemEvent(event); break;
        case EventType::TIME_EVENT: result = ProcessTimeEvent(event); break;
        case EventType::CROSS_CORE_SYNC_EVENT: result = ProcessBlockSyncEvent(event, RaceCheckType::CROSS_BLOCK_CHECK); break;
        case EventType::CROSS_CORE_SOFT_SYNC_EVENT: result = ProcessBlockSoftSyncEvent(event); break;
        case EventType::MSTX_CROSS_SYNC_EVENT: result = ProcessMstxCrossSyncEvent(event); break;
        case EventType::MSTX_SIGNAL_SET_EVENT: result = ProcessMstxSignalSetEvent(event); break;
        case EventType::MSTX_SIGNAL_WAIT_EVENT: result = ProcessMstxSignalWaitEvent(event); break;
        case EventType::MSTX_CROSS_CORE_BARRIER: result = ProcessMstxCrossCoreBarrier(event); break;
        case EventType::MSTX_CROSS_NPU_BARRIER: result = ProcessMstxCrossNpuBarrier(event); break;
        case EventType::BUF_SYNC_EVENT: result = ProcessGetRlsBufSyncEvent(event, RaceCheckType::CROSS_BLOCK_CHECK); break;
        case EventType::DYNAMIC_MEM_EVENT: result = ProcessDynamicMemEvent(event); break;
        default: break;
    }
    if (result == ReturnType::PROCESS_OK && IsWaitEvent(event)) {
        CaptureWaited(curPipe);
    }
    return result;
}

void CrossCoreRaceAlgImpl::MergeCompleted(uint32_t pipe)
{
    auto it = dependencies_.find(pipe);
    if (it != dependencies_.end()) {
        VectorClock::UpdateVectorTime(it->second.completed, vc_[pipe]);
    }
}

void CrossCoreRaceAlgImpl::CaptureWaited(uint32_t pipe)
{
    auto &waited = dependencies_[pipe].waited;
    if (!waited || !waited.unique()) {
        waited = std::make_shared<VectorTime>(vc_[pipe]);
    } else {
        *waited = vc_[pipe];
    }
}

bool CrossCoreRaceAlgImpl::IsWaitEvent(const SanEvent &event)
{
    if (event.type == EventType::SYNC_EVENT) {
        return event.eventInfo.syncInfo.opType == SyncType::WAIT_FLAG;
    }
    if (event.type == EventType::CROSS_CORE_SYNC_EVENT) {
        return event.eventInfo.fftsSyncInfo.opType == SyncType::WAIT_FLAG_DEV ||
            event.eventInfo.fftsSyncInfo.opType == SyncType::WAIT_INTRA_BLOCK;
    }
    if (event.type == EventType::MSTX_CROSS_SYNC_EVENT) {
        return event.eventInfo.mstxCrossInfo.opType == SyncType::MSTX_WAIT_CROSS;
    }
    if (event.type == EventType::MSTX_SIGNAL_WAIT_EVENT) {
        return true;
    }
    if (event.type == EventType::BUF_SYNC_EVENT) {
        return event.eventInfo.bufSyncInfo.opType == SyncType::GET_BUF;
    }
    return false;
}

ReturnType CrossCoreRaceAlgImpl::ProcessBlockSoftSyncEvent(const SanEvent& event)
{
    uint32_t blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::CROSS_BLOCK_CHECK);
    uint32_t curPipe = eventContainer_.GetQueIndex();
    auto softSyncInfo = event.eventInfo.softSyncInfo;
    if (softSyncInfo.opType == SyncType::SYNC_ALL) {
        if (!crossCoreSyncInfoContainer_.SyncAll(blockIndex, softSyncInfo.usedCores, curPipe, vc_[curPipe])) {
            return ReturnType::PROCESS_STALLED;
        }
        crossCoreSyncInfoContainer_.UpdateSyncAllVectorTime(vc_);
        return ReturnType::PROCESS_OK;
    } else if (softSyncInfo.opType == SyncType::IB_SET) {
        VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
        crossCoreSyncInfoContainer_.SetBlockSoftSyncInfo(softSyncInfo.eventID, blockIndex, vc_[curPipe]);
        return ReturnType::PROCESS_OK;
    } else if (softSyncInfo.opType == SyncType::IB_WAIT) {
        if (crossCoreSyncInfoContainer_.GetBlockSoftSyncInfo(softSyncInfo.eventID,
            softSyncInfo.waitCoreID, vc_[curPipe])) {
            return ReturnType::PROCESS_OK;
        }
    }
    return ReturnType::PROCESS_STALLED;
}

ReturnType CrossCoreRaceAlgImpl::ProcessMstxSignalSetEvent(const SanEvent& event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    signalDatabase_.Accumulate(event.eventInfo.mstxSignalSet, vc_[curPipe]);
    return ReturnType::PROCESS_OK;
}

ReturnType CrossCoreRaceAlgImpl::ProcessMstxSignalWaitEvent(const SanEvent& event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorTime vt;
    if (signalDatabase_.Wait(event.eventInfo.mstxSignalWait, vt)) {
        VectorClock::UpdateVectorTime(vt, vc_[curPipe]);
        VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
        return ReturnType::PROCESS_OK;
    }
    return ReturnType::PROCESS_STALLED;
}

ReturnType CrossCoreRaceAlgImpl::ProcessMemEvent(const SanEvent &event)
{
    // 入队前已在 Do() 早过滤 core-private 内存事件，此处无需再判
    auto e = MemEvent(event);
    e.isAtomicMode = event.isAtomicMode;
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    e.vt = vc_[curPipe];
    memChecker_.PushEvent(e);

    return ReturnType::PROCESS_OK;
}

ReturnType CrossCoreRaceAlgImpl::ProcessDynamicMemEvent(const SanEvent& event)
{
    // 入队前已在 Do() 早过滤 core-private 内存事件，此处无需再判
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    auto e = MemEvent(event);
    e.vt = vc_[curPipe];
    memChecker_.PushEvent(e);
    return ReturnType::PROCESS_OK;
}

ReturnType CrossCoreRaceAlgImpl::ProcessSyncEvent(const SanEvent &event)
{
    auto e = SyncEvent{};
    e.info.srcPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.srcPipe);
    e.info.dstPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.dstPipe);
    e.info.eventId = static_cast<uint8_t>(event.eventInfo.syncInfo.eventId);
    e.info.memType = static_cast<uint8_t>(event.eventInfo.syncInfo.memType);
    e.info.isRetrogress = event.eventInfo.syncInfo.isRetrogress;
    uint32_t blockIdx = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::CROSS_BLOCK_CHECK);
    uint32_t dstPipe = blockIdx * static_cast<uint32_t>(PipeType::SIZE) + static_cast<uint32_t>(event.pipe);
    // set事件，更新向量时间，设置同步标志
    if (event.eventInfo.syncInfo.opType == SyncType::SET_FLAG) {
        VectorClock::UpdateLogicTime(vc_[dstPipe], dstPipe);
        syncDB_[blockIdx].Set(e, vc_[dstPipe]);
        return ReturnType::PROCESS_OK;
    }
    // wait事件，查询同步标志，更新向量时钟或切换pipe
    if (event.eventInfo.syncInfo.opType == SyncType::WAIT_FLAG) {
        VectorTime vt;
        if (syncDB_[blockIdx].Get(e, vt)) {
            if (event.pipe == PipeType::PIPE_M || event.pipe == PipeType::PIPE_FIX) {
                // M 或 FIX 的 WAIT_FLAG 成功后，用 waited 记录这次等到的操作，供后续 UnitFlag 交接传递。
                // 若 L0C 块仍引用旧记录，先复制再更新，保留该块发布时的依赖。
                auto &waited = dependencies_[dstPipe].waited;
                if (!waited) {
                    waited = std::make_shared<VectorTime>();
                } else if (!waited.unique()) {
                    waited = std::make_shared<VectorTime>(*waited);
                }
                VectorClock::UpdateVectorTime(vt, *waited);
            }
            VectorClock::UpdateVectorTime(vt, vc_[dstPipe]);
            VectorClock::UpdateLogicTime(vc_[dstPipe], dstPipe);
            return ReturnType::PROCESS_OK;
        } else {
            return ReturnType::PROCESS_STALLED;
        }
    }
    return ReturnType::PROCESS_OK;
}

ReturnType CrossCoreRaceAlgImpl::ProcessMstxCrossCoreBarrier(const SanEvent& event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    MstxCrossCoreBarrier const &mstxCrossCoreBarrier = event.eventInfo.mstxCrossCoreBarrier;

    CrossNpuBarrierConf conf;
    conf.isAIVOnly = mstxCrossCoreBarrier.isAIVOnly;
    conf.usedDeviceNum = 1;
    conf.usedCoreNum = mstxCrossCoreBarrier.usedCoreNum;
    BarrierEvent<CrossCoreBarrierWorker> &barrierEvent = crossCoreBarrier_[conf];

    VectorTime vt;
    if (!barrierEvent.Wait(conf.usedCoreNum, event.loc.coreId, vc_[curPipe], vt)) {
        return ReturnType::PROCESS_STALLED;
    }
    VectorClock::UpdateVectorTime(vt, vc_[curPipe]);
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    return ReturnType::PROCESS_OK;
}

ReturnType CrossCoreRaceAlgImpl::ProcessMstxCrossNpuBarrier(const SanEvent& event)
{
    // 退化成核间同步
    SanEvent decayEvent(event);
    decayEvent.type = EventType::MSTX_CROSS_CORE_BARRIER;
    MstxCrossCoreBarrier &crossCoreBarrier = decayEvent.eventInfo.mstxCrossCoreBarrier;
    MstxCrossNpuBarrier const &crossNpuBarrier = event.eventInfo.mstxCrossNpuBarrier;
    crossCoreBarrier.usedCoreId = crossNpuBarrier.usedCoreId;
    crossCoreBarrier.usedCoreNum = crossNpuBarrier.usedCoreNum;
    crossCoreBarrier.isAIVOnly = crossNpuBarrier.isAIVOnly;
    crossCoreBarrier.pipeBarrierAll = crossNpuBarrier.pipeBarrierAll;
    return ProcessMstxCrossCoreBarrier(decayEvent);
}

ReturnType CrossCoreRaceAlgImpl::ProcessTimeEvent(const SanEvent &event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    if (event.timeInfo != nullptr) {
        VectorClock::UpdateVectorTime(*event.timeInfo, vc_[curPipe]);
        FreeTimeInfo(event.timeInfo);
    }
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    return ReturnType::PROCESS_OK;
}

uint32_t CrossCoreRaceAlgImpl::GetRaceCount() const
{
    WaitFinished();
    return memChecker_.GetRaceCount();
}

}  // namespace Sanitizer
