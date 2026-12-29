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


#include "single_pipe_race_alg_impl.h"

namespace Sanitizer {
SinglePipeRaceAlgImpl::SinglePipeRaceAlgImpl(KernelType kernelType, DeviceType deviceType, uint32_t blockDim)
    : RaceAlgBase(kernelType, deviceType, blockDim), unitFlag_(deviceType) {
    eventContainer_.Init(1U);
    memChecker_.Init(kernelType, deviceType, RaceCheckType::SINGLE_PIPE_CHECK);
    memChecker_.SetUnitFlag(&unitFlag_);
}

SinglePipeRaceAlgImpl::~SinglePipeRaceAlgImpl()
{
    // 先等后台 stage-2 结束：它还会访问本 alg（含派生类）的解析状态与成员
    WaitFinished();
}

void SinglePipeRaceAlgImpl::Do(const SanEvent& event)
{
    // 阶段一 除了PIPE_S，其他流水都有可能出现竞争行为，将事件推入对应PIPE
    if (event.type != EventType::SANITIZER_CONTROL_EVENT ||
        event.eventInfo.sanitizerControlInfo.type != SanitizerControlType::KERNEL_FINISH) {
        if (unitFlag_.QueueReset(event, eventContainer_, 0, true)) {
            return;
        }
        unitFlag_.CollectMatmul(event);
        if (event.pipe > PipeType::PIPE_S && event.pipe < PipeType::SIZE) {
            eventContainer_.Push(event, event.pipe, 0);
            if (ShouldCollectMemEvent(event)) {
                // EventContainer splits a MEMCPY_BLOCKS event into a read and a write.
                queuedMemEventCount_ += event.eventInfo.memInfo.opType == AccessType::MEMCPY_BLOCKS ? 2U : 1U;
            }
        }
        return;
    }

    // 阶段二 模拟PIPE流水执行，进行竞争分析（异步：提交后台，Do 立即返回）
    SubmitStage2([this]() {
        memChecker_.ReserveEvents(queuedMemEventCount_);
        PipeLine pipeLine(eventContainer_);
        pipeLine.RegisterEventFunc(std::bind(&SinglePipeRaceAlgImpl::ProcessEvent, this, std::placeholders::_1));
        pipeLine.Run();
        memChecker_.RunAlgorithm();
    });
}

bool SinglePipeRaceAlgImpl::IsFinished() const
{
    return isFinished_.load(std::memory_order_acquire);
}

std::shared_ptr<std::vector<RaceDispInfo>> SinglePipeRaceAlgImpl::GetResult() const
{
    WaitFinished();
    return memChecker_.GetResult();
}

uint32_t SinglePipeRaceAlgImpl::GetRaceCount() const
{
    WaitFinished();
    return memChecker_.GetRaceCount();
}

inline bool SinglePipeRaceAlgImpl::ShouldCollectMemEvent(const SanEvent &event) const
{
    // Ascend 950/960 hardware handles hazards on PIPE_V.
    return event.type == EventType::MEM_EVENT && event.pipe != PipeType::PIPE_S && event.pipe != PipeType::PIPE_S_CAL &&
        (event.pipe != PipeType::PIPE_V || (!IsAscend95(deviceType_) && !IsAscend96(deviceType_)));
}

// 在PipeLine的Process()中被调用，处理不同类型event并推入memChecker_事件集，用于最后集中检测
ReturnType SinglePipeRaceAlgImpl::ProcessEvent(const SanEvent& event)
{
    const auto result = unitFlag_.Replay(event);
    if (result != ReturnType::PROCESS_OK) {
        return result;
    }
    switch (event.type) {
        case EventType::SYNC_EVENT:
            return ProcessSyncEvent(event);
        case EventType::MEM_EVENT:
            return ShouldCollectMemEvent(event) ? ProcessMemEvent(event) : ReturnType::PROCESS_OK;
        case EventType::BUF_SYNC_EVENT:
            return ProcessBufSyncEvent(event);
        default:
            break;
    }
    return ReturnType::PROCESS_OK;
}

ReturnType SinglePipeRaceAlgImpl::ProcessMemEvent(const SanEvent& event)
{
    auto e = MemEvent(event);
    uint8_t pipeNum = static_cast<uint8_t>(event.pipe) - 1; // PIPE_S除外
    e.barrierNo = pipeBarrierNo_[pipeNum];
    // 一条指令被拆成多个事件，所以连续事件的serialNo类似10,10,11,11，需要去重后再更新pipeSerialNo
    if (pipeSerialNo_[pipeNum][0] != event.serialNo) {
        pipeSerialNo_[pipeNum][0] = event.serialNo;
        pipeSerialNo_[pipeNum][1]++;
    }
    e.pipeSerialNo = pipeSerialNo_[pipeNum][1];
    memChecker_.PushEvent(e);

    return ReturnType::PROCESS_OK;
}

ReturnType SinglePipeRaceAlgImpl::ProcessSyncEvent(const SanEvent& event)
{
    // 该函数只处理pipe_barrier
    if (event.eventInfo.syncInfo.opType != SyncType::PIPE_BARRIER) {
        return ReturnType::PROCESS_OK;
    }
    pipeBarrierNo_[static_cast<uint8_t>(event.pipe) - 1]++;
    return ReturnType::PROCESS_OK;
}

ReturnType SinglePipeRaceAlgImpl::ProcessBufSyncEvent(const SanEvent &event) {
    // GET_BUF(BLOCK_MODE)会stall流水线等待数据就绪，起到同pipe同步屏障作用；
    // RLS_BUF不阻塞流水线，不递增barrierNo，避免将跨核buffer释放误判为同pipe屏障
    if (event.eventInfo.bufSyncInfo.opType == SyncType::GET_BUF &&
        event.eventInfo.bufSyncInfo.mode == BufMode::BLOCK_MODE) {
        // 每个buf_id的第一个get_buf不具备阻塞作用，rlsCount为0表示尚无RLS_BUF，无需等待
        if (event.eventInfo.bufSyncInfo.rlsCount == 0U) {
            return ReturnType::PROCESS_OK;
        }
        pipeBarrierNo_[static_cast<uint8_t>(event.pipe) - 1]++;
    }
    return ReturnType::PROCESS_OK;
}

}  // namespace Sanitizer
