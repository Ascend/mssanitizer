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


#include "race_alg_impl.h"
namespace Sanitizer {

RaceAlgImpl::RaceAlgImpl(KernelType kernelType, DeviceType deviceType, uint32_t blockDim)
    : RaceAlgBase(kernelType, deviceType, blockDim), unitFlag_(deviceType)
{
    uint32_t totalBlockNum = NeedExpandBlockDim(kernelType, deviceType) ? blockDim * GetMixSubBlockDim(deviceType) : 1;
    // 稀疏向量时钟：缺省分量全为 1，无需逐元素初始化
    vc_.resize(totalBlockNum * static_cast<uint8_t>(PipeType::SIZE));
    eventContainer_.Init(totalBlockNum);
    crossCoreSyncInfoContainer_.Init(totalBlockNum, kernelType, deviceType);
    memChecker_.Init(kernelType, deviceType, RaceCheckType::SINGLE_BLOCK_CHECK);
    memChecker_.SetUnitFlag(&unitFlag_);
}

RaceAlgImpl::~RaceAlgImpl()
{
    // 先等后台 stage-2 结束：它还会访问本 alg（含派生类）的解析状态与成员
    WaitFinished();
}

void RaceAlgImpl::Do(const SanEvent& event)
{
    // 阶段一 所有事件推入PIPE_S(标量流水)待执行
    if (event.type != EventType::SANITIZER_CONTROL_EVENT ||
        event.eventInfo.sanitizerControlInfo.type != SanitizerControlType::KERNEL_FINISH) {
        unitFlag_.CollectMatmul(event);
        CacheMstxCrossSet(event);
        auto blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::SINGLE_BLOCK_CHECK);
        if (!unitFlag_.QueueReset(event, eventContainer_, blockIndex)) {
            eventContainer_.Push(event, PipeType::PIPE_S, blockIndex);
        }
        return;
    }

    // 阶段二 模拟PIPE流水执行，进行竞争分析（异步：提交后台，Do 立即返回；外部调用者最后统一 WaitFinished）
    SubmitStage2([this]() {
        PipeLine pipeLine(eventContainer_);
        pipeLine.RegisterEventFunc(std::bind(&RaceAlgImpl::ProcessEvent, this, std::placeholders::_1));
        pipeLine.Run();
        memChecker_.RunAlgorithm();
    });
}

bool RaceAlgImpl::IsFinished() const
{
    return isFinished_.load(std::memory_order_acquire);
}

std::shared_ptr<std::vector<RaceDispInfo>> RaceAlgImpl::GetResult() const
{
    WaitFinished();
    return memChecker_.GetResult();
}

uint32_t RaceAlgImpl::GetRaceCount() const
{
    WaitFinished();
    return memChecker_.GetRaceCount();
}

ReturnType RaceAlgImpl::ProcessEvent(const SanEvent& event)
{
    PipeType curPipe = eventContainer_.GetPipeIndex();
    if (curPipe != event.pipe) {
        // 当事件从PIPE_S(标量流水)发射到目标PIPE上去执行时，由于发射的动作隐含了"先后"关系
        // 所以需要更新向量时间，并用更新后的向量时间包装一个"时间事件"，插入到目标PIPE中, 让PIPE_S和目标PIPE建立同步关系
        uint32_t curPipeIdx = eventContainer_.GetQueIndex();
        VectorClock::UpdateLogicTime(vc_[curPipeIdx], curPipeIdx);
        SanEvent e;
        e.type = EventType::TIME_EVENT;
        e.pipe = event.pipe;
        e.timeInfo = AllocTimeInfo(vc_[curPipeIdx]);
        auto blockIndex = GetEventBlockIndex(event, kernelType_, deviceType_, RaceCheckType::SINGLE_BLOCK_CHECK);
        eventContainer_.Push(std::move(e), e.pipe, blockIndex);
        eventContainer_.Push(event, event.pipe, blockIndex);
        return ReturnType::PROCESS_OK;
    }

    uint32_t curPipeIndex = eventContainer_.GetQueIndex();
    const auto result = unitFlag_.Replay(event, &dependencies_[curPipeIndex]);
    // PROCESS_PARTIAL 已经完成了部分块，必须先发布这些块携带的依赖，再等待同一事件继续回放。
    if (result == ReturnType::PROCESS_STALLED) {
        return result;
    }
    MergeCompleted(curPipeIndex);
    if (result != ReturnType::PROCESS_OK) {
        return result;
    }
    ReturnType processResult = ReturnType::PROCESS_OK;
    switch (event.type) {
        case EventType::SYNC_EVENT:
            processResult = ProcessSyncEvent(event);
            break;
        case EventType::MEM_EVENT:
            processResult = ProcessMemEvent(event);
            break;
        case EventType::TIME_EVENT:
            processResult = ProcessTimeEvent(event);
            break;
        case EventType::CROSS_CORE_SYNC_EVENT:
            processResult = ProcessBlockSyncEvent(event, RaceCheckType::SINGLE_BLOCK_CHECK);
            break;
        case EventType::MSTX_CROSS_SYNC_EVENT:
            processResult = ProcessMstxCrossSyncEvent(event);
            break;
        case EventType::BUF_SYNC_EVENT:
            processResult = ProcessGetRlsBufSyncEvent(event, RaceCheckType::SINGLE_BLOCK_CHECK);
            break;
        case EventType::DYNAMIC_MEM_EVENT:
            processResult = ProcessDynamicMemEvent(event);
            break;
        default:
            break;
    }
    if (processResult == ReturnType::PROCESS_OK && IsWaitEvent(event)) {
        CaptureWaited(curPipeIndex);
    }
    return processResult;
}

void RaceAlgImpl::MergeCompleted(uint32_t pipe)
{
    auto it = dependencies_.find(pipe);
    if (it != dependencies_.end()) {
        VectorClock::UpdateVectorTime(it->second.completed, vc_[pipe]);
    }
}

void RaceAlgImpl::CaptureWaited(uint32_t pipe)
{
    auto &waited = dependencies_[pipe].waited;
    if (!waited) {
        waited = std::make_shared<VectorTime>(vc_[pipe]);
    } else if (!waited.unique()) {
        waited = std::make_shared<VectorTime>(*waited);
        *waited = vc_[pipe];
    } else {
        *waited = vc_[pipe];
    }
}

ReturnType RaceAlgImpl::ProcessMemEvent(const SanEvent& event)
{
    auto e = MemEvent(event);
    // 核内原子相关的标志位不处理，会在识别pipe是否相同时被拦截
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    e.vt = vc_[curPipe];
    memChecker_.PushEvent(e);

    return ReturnType::PROCESS_OK;
}

ReturnType RaceAlgImpl::ProcessDynamicMemEvent(const SanEvent& event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    auto e = MemEvent(event);
    e.vt = vc_[curPipe];
    memChecker_.PushEvent(e);
    return ReturnType::PROCESS_OK;
}

ReturnType RaceAlgImpl::ProcessSyncEvent(const SanEvent& event)
{
    auto e = SyncEvent {};
    e.info.srcPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.srcPipe);
    e.info.dstPipe = static_cast<uint8_t>(event.eventInfo.syncInfo.dstPipe);
    e.info.eventId = static_cast<uint8_t>(event.eventInfo.syncInfo.eventId);
    e.info.memType = static_cast<uint8_t>(event.eventInfo.syncInfo.memType);
    e.info.isRetrogress = event.eventInfo.syncInfo.isRetrogress;

    // set事件，更新向量时间，设置同步标志
    if (event.eventInfo.syncInfo.opType == SyncType::SET_FLAG) {
        uint32_t curPipe = eventContainer_.GetQueIndex();
        VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
        syncDB_.Set(e, vc_[curPipe]);
        return ReturnType::PROCESS_OK;
    }

    // wait事件，查询同步标志，更新向量时钟或切换pipe
    if (event.eventInfo.syncInfo.opType == SyncType::WAIT_FLAG) {
        VectorTime vt;
        if (syncDB_.Get(e, vt)) {
            uint32_t curPipe = eventContainer_.GetQueIndex();
            VectorClock::UpdateVectorTime(vt, vc_[curPipe]);
            VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
            return ReturnType::PROCESS_OK;
        } else {
            return ReturnType::PROCESS_STALLED;
        }
    }

    return ReturnType::PROCESS_OK;
}

bool RaceAlgImpl::IsWaitEvent(const SanEvent &event)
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
    if (event.type == EventType::BUF_SYNC_EVENT) {
        return event.eventInfo.bufSyncInfo.opType == SyncType::GET_BUF;
    }
    return false;
}

ReturnType RaceAlgImpl::ProcessTimeEvent(const SanEvent& event)
{
    uint32_t curPipe = eventContainer_.GetQueIndex();
    if (event.timeInfo != nullptr) {
        VectorClock::UpdateVectorTime(*event.timeInfo, vc_[curPipe]);
        FreeTimeInfo(event.timeInfo);
    }
    VectorClock::UpdateLogicTime(vc_[curPipe], curPipe);
    return ReturnType::PROCESS_OK;
}

}  // namespace Sanitizer
