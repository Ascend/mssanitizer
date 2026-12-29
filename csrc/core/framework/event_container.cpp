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


#include "event_container.h"
#include "core/framework/utility/log.h"

namespace Sanitizer {

void EventContainer::Init(uint32_t blockNum, uint32_t deviceNum)
{
    deviceNum_ = deviceNum;
    maxBlockNum_ = blockNum;
    // 跨 kernel 复用场景下必须全部复位，否则残留事件会让 IsEmpty() 恒为 false，
    // stuckDeviceNum_ 越过 deviceNum_ 会让 IsAllDeviceStuck() 恒为 false，导致 PipeLine::Run() 死循环。
    ques_.clear();
    ques_.resize(deviceNum * blockNum * (static_cast<uint32_t>(PipeType::SIZE)));
    pipeIndex_ = 0U;
    blockIndex_ = 0U;
    deviceIndex_ = 0U;
    blockProgressCount_ = 0U;
    deviceProgressCount_ = 0U;
    isBlockStuck_ = false;
    isDeviceStuck_ = false;
    stuckDeviceNum_ = 0U;
}

// 将事件保存到对应block的PIPE队列中
void EventContainer::Push(const SanEvent &e, PipeType pipe, uint32_t blockIdx, uint32_t deviceIdx)
{
    if (blockIdx >= maxBlockNum_) {
        SAN_ERROR_LOG("Invalid blockIdx %u, serialNo %lu", blockIdx, e.serialNo);
        return;
    }
    if (deviceIdx >= deviceNum_) {
        SAN_ERROR_LOG("Invalid deviceIdx %u, serialNo %lu", deviceIdx, e.serialNo);
        return;
    }

    uint32_t pipeIndex = FlattenPipeIdx(static_cast<uint32_t>(pipe), blockIdx, deviceIdx);
    if (e.type == EventType::MEM_EVENT && e.eventInfo.memInfo.opType == AccessType::MEMCPY_BLOCKS) {
        SanEvent event = e;
        event.eventInfo.memInfo.opType = AccessType::READ;
        ques_[pipeIndex].Push(event);
        event.eventInfo.memInfo.opType = AccessType::WRITE;
        ques_[pipeIndex].Push(event);
        return;
    }
    ques_[pipeIndex].Push(e);
}

void EventContainer::Push(SanEvent &&e, PipeType pipe, uint32_t blockIdx, uint32_t deviceIdx)
{
    if (blockIdx >= maxBlockNum_ || deviceIdx >= deviceNum_) {
        SAN_ERROR_LOG("Invalid blockIdx %u / deviceIdx %u, serialNo %lu", blockIdx, deviceIdx, e.serialNo);
        return;
    }
    if (e.type == EventType::MEM_EVENT && e.eventInfo.memInfo.opType == AccessType::MEMCPY_BLOCKS) {
        // 需要 push 两条（READ/WRITE），沿用拷贝路径
        Push(static_cast<const SanEvent &>(e), pipe, blockIdx, deviceIdx);
        return;
    }
    uint32_t pipeIndex = FlattenPipeIdx(static_cast<uint32_t>(pipe), blockIdx, deviceIdx);
    ques_[pipeIndex].Push(std::move(e));
}

// 获取当前PIPE的头部事件（返回引用，调用方不得在 Pop/切换队列后继续使用）
const SanEvent &EventContainer::Front() const
{
    // Front前先判空, 判空由调用方做
    return ques_[FlattenPipeIdx(pipeIndex_, blockIndex_, deviceIndex_)].Front();
}

// 同一分形的两个 L0C 块，均用模式 3。MMAD 等 0 写完置 1，Fixpipe 等 1 读完置 0。
// 回放顺序       块 0 标志    块 1 标志    队首事件              两个计数器
// MMAD           0 -> 1       1 (等待)     部分完成，保留队首    各 +1
//   (块 0 已可读，切换到 FIX)
// Fixpipe        1 -> 0       1 -> 0       两块读完，出队        各 +1
//   (块 1 已可写，切回 M 重试)
// MMAD           0 (跳过)     0 -> 1       两块写完，出队        各 +1
// 部分完成也能解除其他流水的等待。若整轮只统计出队次数，可能误判死锁。
void EventContainer::UpdateProgressCount() {
    ++blockProgressCount_;
    ++deviceProgressCount_;
}

void EventContainer::Pop() {
    UpdateProgressCount();
    ques_[FlattenPipeIdx(pipeIndex_, blockIndex_, deviceIndex_)].Pop();
}

bool EventContainer::IsCurQueEmpty() const
{
    return ques_[FlattenPipeIdx(pipeIndex_, blockIndex_, deviceIndex_)].Empty();
}

bool EventContainer::IsCurBlockEmpty() const
{
    uint32_t startIdx = FlattenPipeIdx(0, blockIndex_, deviceIndex_);
    uint32_t endIdx = startIdx + static_cast<uint32_t>(PipeType::SIZE);
    for (auto i = startIdx; i < endIdx; ++i) {
        if (!ques_[i].Empty()) {
            return false;
        }
    }

    return true;
}

bool EventContainer::IsCurDeviceEmpty() const
{
    uint32_t startIdx = FlattenPipeIdx(0, 0, deviceIndex_);
    uint32_t endIdx = startIdx + maxBlockNum_ * static_cast<uint32_t>(PipeType::SIZE);
    for (uint32_t i = startIdx; i < endIdx; ++i) {
        if (!ques_[i].Empty()) {
            return false;
        }
    }
    return true;
}

bool EventContainer::IsNeedSwitchNextBlock() const
{
    if (isBlockStuck_) {
        return true;
    }
    return IsCurBlockEmpty();
}

bool EventContainer::IsNeedSwitchNextDevice() const
{
    return isDeviceStuck_ || IsCurDeviceEmpty();
}

bool EventContainer::IsEmpty() const
{
    for (const auto &q : ques_) {
        if (!q.Empty()) {
            return false;
        }
    }

    return true;
}

void EventContainer::CheckCurDeviceStuck()
{
    if (isDeviceStuck_) {
        ++stuckDeviceNum_;
    } else {
        // 当前 device 有处理事件，则重新计数
        stuckDeviceNum_ = 0;
    }
}

bool EventContainer::IsAllDeviceStuck() const
{
    return stuckDeviceNum_ == deviceNum_;
}

const SanEventQueue *EventContainer::GetStuckQueue() const
{
    if (IsAllDeviceStuck()) {
        for (const auto &queue : ques_) {
            if (!queue.Empty()) {
                return &queue;
            }
        }
    }
    return nullptr;
}

void EventContainer::PrintStuckSerialNo() const
{
    for (size_t i = 0; i < ques_.size(); i++) {
        if (ques_[i].Empty()) {
            continue;
        }
        SAN_INFO_LOG("Stuck pipe index %lu , serialNo %lu, remaining event count %u",
            i, ques_[i].Front().serialNo, ques_[i].Size());
    }
}

void EventContainer::ForEachFrontEvent(const std::function<void(const SanEvent &)> &func) const {
    if (!func) {
        return;
    }
    for (const auto &q : ques_) {
        if (!q.Empty()) {
            func(q.Front());
        }
    }
}

void EventContainer::SwitchToNextDevice()
{
    deviceIndex_ = (deviceIndex_ + 1U) % deviceNum_;
    blockIndex_ = 0U;
    pipeIndex_ = 0U;
    blockProgressCount_ = 0U;
    deviceProgressCount_ = 0U;
    isBlockStuck_ = false;
    isDeviceStuck_ = false;
}

void EventContainer::SwitchToNextBlock()
{
    blockIndex_ = (blockIndex_ + 1U) % maxBlockNum_;
    pipeIndex_ = 0U;
    blockProgressCount_ = 0U;
    isBlockStuck_ = false;
    // 遍历完一轮 block 后，检查当前 device 是否阻塞
    if (blockIndex_ == 0U) {
        isDeviceStuck_ = deviceProgressCount_ == 0U;
        // 当前 device 有处理过事件认为未阻塞，阻塞 device 数量重新计数
        if (!isDeviceStuck_) {
            stuckDeviceNum_ = 0;
        }
        deviceProgressCount_ = 0U;
    }
}

void EventContainer::SwitchToNextPipe()
{
    pipeIndex_ = (pipeIndex_ + 1U) % static_cast<uint32_t>(PipeType::SIZE);
    // 遍历完一轮 pipe 后，检查当前 block 是否阻塞
    if (pipeIndex_ == static_cast<uint32_t>(PipeType::PIPE_S)) {
        isBlockStuck_ = blockProgressCount_ == 0U;
        blockProgressCount_ = 0U;
    }
}

PipeType EventContainer::GetPipeIndex() const
{
    return static_cast<PipeType>(pipeIndex_);
}

uint32_t EventContainer::GetQueIndex() const
{
    return FlattenPipeIdx(pipeIndex_, blockIndex_, deviceIndex_);
}

uint32_t EventContainer::GetBlockIndex() const
{
    return blockIndex_;
}

uint32_t EventContainer::GetCurQueSize() const
{
    return ques_[(blockIndex_ * (static_cast<uint32_t>(PipeType::SIZE))) + pipeIndex_].Size();
}

uint32_t EventContainer::GetAllQueSize() const
{
    uint32_t sum = 0U;
    for (const auto &q : ques_) {
        sum += q.Size();
    }

    return sum;
}

void EventContainer::SetQueIndex(PipeType pipe)
{
    pipeIndex_ = static_cast<uint32_t>(pipe);
}

uint32_t EventContainer::FlattenPipeIdx(uint32_t pipeIdx, uint32_t blockIdx, uint32_t deviceIdx) const
{
    return deviceIdx * maxBlockNum_ * static_cast<uint32_t>(PipeType::SIZE) +
        blockIdx * static_cast<uint32_t>(PipeType::SIZE) + pipeIdx;
}

}
