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

#include "l0c_unit_flag.h"
#include "vector_clock.h"
#include "core/framework/utility/log.h"

#include <algorithm>
#include <mutex>

namespace Sanitizer {
// 按设备型号取得 L0C 容量，并确定回放时是否保存用于比较访存顺序的历史。
L0cUnitFlag::L0cUnitFlag(DeviceType device, bool keepHistory) : keepHistory_(keepHistory) {
    const auto chip = CHIP_INFO_MAP.find(device);
    if (chip != CHIP_INFO_MAP.end()) {
        capacity_ = chip->second.l0cSize;
    }
}

// 每个计算核都有自己的 L0C 和 UnitFlag。不同核上的相同 L0C 地址对应各自的内存块。
// 因此按设备、kernel 和核身份分别保存回放状态，避免跨核混用标志位。
L0cUnitFlag::Scope L0cUnitFlag::GetScope(const LocInfo &loc) {
    return {loc.deviceIdx, loc.deviceId, loc.kernelIdx, loc.blockType, loc.coreId};
}

// 将连续累加中只等待的 MMAD 关联到最后一次置位的 MMAD。
// 例如两条 MMAD 满足相邻累加条件。以 L0C 上同一个结果元素为例：
// [A：算出 6，写入 L0C] --> [B：读出 6，加上本次算得的 4，写回 10]
//      模式 2，标志保持 0         模式 3，写完置 1
//                                         |
//                                         v
//                              [Fixpipe：等到 1，读出 10]
// 本函数记录 A 到 B 的关联。Fixpipe 等到 B 置 1，说明 A 的写也已完成。
void L0cUnitFlag::ObserveMatmul(State &state, const SanEvent &event) {
    const auto &op = event.eventInfo.memInfo;
    const bool isL0c = op.memType == MemType::L0C;
    // L0A/L0B 先于同序号的 L0C 到达。若这组事件还没收齐就看到另一条指令，断开累加链。
    const bool interrupted = state.hasPendingM && state.pendingM != event.serialNo;
    if (interrupted || (!isL0c && op.instrClass != InstrClass::CUBE_MATMUL)) {
        state.accumulations.clear();
    }
    if (!isL0c) {
        state.hasPendingM = true;
        state.pendingM = event.serialNo;
        return;
    }

    state.hasPendingM = false;
    const bool isLargeMatmul = IsLargeMatmulAccess(op);
    const auto &prev = state.previousMatmul;
    const bool canContinue = isLargeMatmul && op.opType == AccessType::MEMCPY_BLOCKS &&
        prev.addr == op.addr && prev.matrixM == op.matrixM && prev.matrixN == op.matrixN &&
        prev.blockNum == op.blockNum && prev.blockSize == op.blockSize && prev.blockStride == op.blockStride &&
        prev.repeatTimes == op.repeatTimes && prev.repeatStride == op.repeatStride;
    if (!state.accumulations.empty() && !canContinue) {
        state.accumulations.clear();
    }

    // 模式 2 的覆盖写可以初始化 C，成为后续累加的起点。
    if (op.l0cUnitFlag == UNIT_FLAG_WAIT && isLargeMatmul) {
        state.previousMatmul = op;
        state.accumulations.push_back(event.serialNo);
    } else if (op.l0cUnitFlag == UNIT_FLAG_WAIT_AND_FLIP) {
        // 将前序累加关联到末次 SET，供后续按实际翻转记录判断访存顺序。
        for (auto serial : state.accumulations) {
            state.accumulationSet[serial] = event.serialNo;
        }
        state.accumulations.clear();
    }
}

// 判断事件是否为携带 UnitFlag 的 L0C 访存。
bool L0cUnitFlag::IsAccess(const SanEvent &event) {
    return event.type == EventType::MEM_EVENT && event.eventInfo.memInfo.memType == MemType::L0C &&
        event.eventInfo.memInfo.l0cUnitFlag != 0 &&
        (event.pipe == PipeType::PIPE_M || event.pipe == PipeType::PIPE_FIX);
}

// 判断事件是否来自可回放的计算核，且设备的 L0C 容量已知。
bool L0cUnitFlag::CanReplay(const SanEvent &event) const {
    if (event.loc.blockType != BlockType::AICUBE && event.loc.blockType != BlockType::AICORE) {
        return false;
    }
    if (capacity_ != 0) {
        return true;
    }
    if (IsAccess(event)) {
        static std::once_flag missingCapacity;
        std::call_once(missingCapacity, [] {
            SAN_WARN_LOG("L0C capacity unavailable. UnitFlag synchronization cannot be modeled.");
        });
    }
    return false;
}

// 收到可回放的 UnitFlag 重置请求后，为 M 和 FIX 各加入一个同序号的重置标记。
// 调用方按普通访存事件的入队方式选择 direct，让重置标记排在此前已接收的访存之后。
// 同流水 racecheck 在收集事件时就按流水入队，因此传 true，将两个标记分别放入 M 和 FIX。
// 同核跨流水 racecheck、跨核 racecheck 和 synccheck 先在 PIPE_S 排队，因此用默认值 false。
// 这时两个标记也先进入 PIPE_S，回放到它们时再分别转入 M 和 FIX。
// 回放时，两条流水都处理完标记之前的事件，Reset 才清空 UnitFlag 块状态。
bool L0cUnitFlag::QueueReset(const SanEvent &event, EventContainer &queues, uint32_t block, bool direct) {
    if (event.type != EventType::REGISTER_EVENT || event.eventInfo.regInfo.regType != RegisterType::FPC ||
        (event.eventInfo.regInfo.regPayLoad.regVal & FPC_UNIT_FLAG_RESET) == 0 || !CanReplay(event)) {
        return false;
    }
    // 重置前尚未发布的累加结果，不能关联到重置后的发布。
    states_[GetScope(event.loc)].accumulations.clear();
    for (auto pipe : {PipeType::PIPE_M, PipeType::PIPE_FIX}) {
        auto marker = event;
        marker.pipe = pipe;
        queues.Push(marker, direct ? pipe : PipeType::PIPE_S, block);
    }
    return true;
}

// 清空当前块状态并开始新的重置周期，防止后续访问沿用旧周期的翻转记录。
void L0cUnitFlag::ClearBlockState(State &state) {
    state.l0cBlocks.clear();
    ++state.epoch;
    state.modelInvalid = false;
}

// 等 M 和 FIX 都到达同一次重置，再清空块状态并进入新的重置周期。
// M 先到并等待 -> FIX 到达并重置一次 -> M 重试通过
ReturnType L0cUnitFlag::Reset(State &state, const SanEvent &event) {
    auto entry = state.resets.emplace(event.serialNo, event.pipe).first;
    if (entry->second == event.pipe) {
        return ReturnType::PROCESS_STALLED;
    }
    if (entry->second == PipeType::SIZE) {
        state.resets.erase(entry);
    } else {
        ClearBlockState(state);
        entry->second = PipeType::SIZE;
    }
    return ReturnType::PROCESS_OK;
}

// 在 MEMCPY_BLOCKS 拆成读写前收集 M 流水访存，识别相邻累加。
void L0cUnitFlag::CollectMatmul(const SanEvent &event) {
    if (event.type == EventType::MEM_EVENT && event.pipe == PipeType::PIPE_M && CanReplay(event)) {
        ObserveMatmul(states_[GetScope(event.loc)], event);
    }
}

// 分发 L0C 访存和 FPC 重置，记录流水屏障，并在遇到动态 L0C 访问时清空块状态。
ReturnType L0cUnitFlag::Replay(const SanEvent &event, PipeDependencies *dependencies) {
    if (!CanReplay(event)) {
        return ReturnType::PROCESS_OK;
    }
    if (IsAccess(event)) {
        return ReplayAccess(states_[GetScope(event.loc)], event, dependencies);
    }
    if (event.type == EventType::REGISTER_EVENT && event.eventInfo.regInfo.regType == RegisterType::FPC &&
        (event.eventInfo.regInfo.regPayLoad.regVal & FPC_UNIT_FLAG_RESET) != 0) {
        return Reset(states_[GetScope(event.loc)], event);
    }
    const bool isM = event.pipe == PipeType::PIPE_M;
    if (event.type == EventType::SYNC_EVENT && event.eventInfo.syncInfo.opType == SyncType::PIPE_BARRIER &&
        (isM || event.pipe == PipeType::PIPE_FIX)) {
        states_[GetScope(event.loc)].barriers[isM ? 0U : 1U] = event.serialNo;
    } else if (event.type == EventType::DYNAMIC_MEM_EVENT && event.eventInfo.dynamicOpInfo.memType == MemType::L0C) {
        ClearBlockState(states_[GetScope(event.loc)]);
    }
    return ReturnType::PROCESS_OK;
}

// 逐块检查等待条件并完成已就绪的访问，保留等待中的块供重试。
// 例如 M 和 FIX 都用模式 3 访问同一分形的两个块。
// 回放事件          [块 0, 块 1]        结果
// M 首次尝试         [0, 1] -> [1, 1]   写完块 0，等待块 1，保留队首
// FIX 读取           [1, 1] -> [0, 0]   读完两块，事件出队
// M 重试             [0, 0] -> [0, 1]   跳过块 0，写完块 1，事件出队
ReturnType L0cUnitFlag::ReplayAccess(State &state, const SanEvent &event, PipeDependencies *dependencies) {
    const auto &op = event.eventInfo.memInfo;
    if (op.blockNum == 0 || op.blockSize == 0 || op.repeatTimes == 0 || op.addr >= capacity_) {
        // 当前记录无法建模。保留旧状态供诊断，但禁止它继续作为同步证据。
        state.modelInvalid = true;
        return ReturnType::PROCESS_OK;
    }
    if (state.l0cBlocks.empty()) {
        state.l0cBlocks.resize(capacity_ / L0C_BLOCK_BYTES);
    }
    const bool isM = event.pipe == PipeType::PIPE_M;
    const auto index = isM ? 0U : 1U;
    // FIX 同步覆盖读取触及的整个 NZ 分形。对齐和竞争检测仍使用原始访存区间。
    constexpr uint64_t fractalBytes = MMAD_FRACTAL_SIZE * MMAD_FRACTAL_SIZE * sizeof(uint32_t);
    const auto granularity = isM ? L0C_BLOCK_BYTES : fractalBytes;
    const bool flipsFlag = op.l0cUnitFlag == UNIT_FLAG_WAIT_AND_FLIP;
    bool advanced = false;
    bool waiting = false;
    MemSeries ranges(op);
    Interval range{};
    uint64_t nextBlock = 0;
    while (ranges.GetNextItv(range)) {
        if (range.end > capacity_ || range.start >= range.end) {
            state.modelInvalid = true;
            return ReturnType::PROCESS_OK;
        }
        const auto syncStart = range.start - range.start % granularity;
        const auto syncEnd = (range.end + granularity - 1) / granularity * granularity;
        nextBlock = std::max(nextBlock, syncStart);
        for (; nextBlock < syncEnd; nextBlock += L0C_BLOCK_BYTES) {
            auto &block = state.l0cBlocks[nextBlock / L0C_BLOCK_BYTES];
            // 拆出的读写事件、重复行及暂停后的重试都不能再次消费同一块。
            if (block.completed[index] == event.serialNo) {
                continue;
            }
            if (block.flipCount % 2 != index) {
                waiting = true;
                continue;
            }
            advanced = true;
            block.completed[index] = event.serialNo;
            if (dependencies && block.snapshot) {
                VectorClock::UpdateVectorTime(*block.snapshot, dependencies->completed);
            }
            const auto flipCount = block.flipCount;
            if (flipsFlag) {
                ++block.flipCount;
                block.barriers[index] = state.barriers[index];
                if (dependencies) {
                    // 当PIPE_M一条指令写入两个L0C块时，存在这种情况：
                    // M      等 GM 读完 ── 写完块 0，翻转 ── 等块 1 状态变为可写 ── 写块 1，整条完成
                    //                        │                                  ▲
                    //                        ▼                                  │
                    // FIX                  读完块 0，翻转 ── 读完块 1，翻转 ────────┘
                    //                        ↑
                    //                       此时只确定「块 0 已写完」需要用 waited 传递「GM 已读完」
                    // waited 跟流水绑定，snapshot 跟 512 B 的 L0C 块绑定。
                    // M 和 FIX 各有自己的 waited，只在各自 WAIT_FLAG 成功时更新。
                    // 哪条流水完成一个块并翻转标志，这个块的 snapshot 就保存该流水当时的 waited。
                    block.snapshot = dependencies->waited;
                }
            }
            if (keepHistory_) {
                AddSyncRange(state.syncRanges[event.serialNo],
                    {{nextBlock, nextBlock + L0C_BLOCK_BYTES}, block.barriers, state.epoch, flipCount});
            }
        }
    }
    if (!waiting) {
        return ReturnType::PROCESS_OK;
    }
    return advanced ? ReturnType::PROCESS_PARTIAL : ReturnType::PROCESS_STALLED;
}

// 保存一条指令已完成的 L0C 区间及其同步记录，供 Orders 判断两次重叠访存是否有序。
// 记录按地址排列，便于查找冲突块。新区间紧接末段且同步记录相同时，合并为一段。
void L0cUnitFlag::AddSyncRange(std::vector<SyncRange> &ranges, const SyncRange &range) {
    if (!ranges.empty() && ranges.back().flipCount == range.flipCount && ranges.back().epoch == range.epoch &&
        ranges.back().barriers == range.barriers && ranges.back().range.end == range.range.start) {
        ranges.back().range.end = range.range.end;
        return;
    }
    auto pos = std::lower_bound(ranges.begin(), ranges.end(), range.range.start,
        [](const SyncRange &item, uint64_t start) { return item.range.end <= start; });
    ranges.insert(pos, range);
}

// 对单个冲突块检查 first 是否先于 second，依据传递过来的屏障或同一重置周期内的翻转记录。
// M 写前计数为 0 -> M 写完后计数变为 1 -> FIX 读前看到计数 1
// M 确实翻转了该块，FIX 看到更大的计数，因此可证明 M 先写、FIX 后读。
bool L0cUnitFlag::OrdersBefore(const State &state, const MemEvent &first, const MemEvent &second, Interval overlap) {
    const auto right = state.syncRanges.find(second.serialNo);
    if (right == state.syncRanges.end()) {
        return false;
    }
    auto source = first.serialNo;
    bool publishes = first.memInfo.l0cUnitFlag == UNIT_FLAG_WAIT_AND_FLIP;
    if (first.memInfo.l0cUnitFlag == UNIT_FLAG_WAIT) {
        const auto set = state.accumulationSet.find(source);
        if (set != state.accumulationSet.end()) {
            source = set->second;
            publishes = true;
        }
    }
    const auto left = state.syncRanges.find(source);
    const bool hasSource = publishes && left != state.syncRanges.end();
    const auto before = [](const SyncRange &item, uint64_t start) { return item.range.end <= start; };
    const auto rhs = std::lower_bound(right->second.begin(), right->second.end(), overlap.start, before);
    if (rhs == right->second.end() || rhs->range.start > overlap.start) {
        return false;
    }
    const auto index = first.pipe == PipeType::PIPE_M ? 0U : 1U;
    if (first.pipe != second.pipe && (first.pipe == PipeType::PIPE_M || first.pipe == PipeType::PIPE_FIX) &&
        rhs->barriers[index] > first.serialNo) {
        return true;
    }
    if (!hasSource) {
        return false;
    }
    const auto lhs = std::lower_bound(left->second.begin(), left->second.end(), overlap.start, before);
    // 仅当源指令翻转过该块且目标观察到更大的翻转次数，才能证明依赖。
    return lhs != left->second.end() && lhs->range.start <= overlap.start && lhs->epoch == rhs->epoch &&
        lhs->flipCount < rhs->flipCount;
}

// 将实际冲突区间按 512 B 分块，每块都能证明任一方向有序时才返回 true。
// 块 0     A -> B
// 块 1     B -> A
// 两块都有顺序证据，整个交集通过。任一块缺少证据则返回 false。
bool L0cUnitFlag::Orders(const MemEvent &first, const MemEvent &second, Interval overlap) const {
    if (states_.empty() || first.isDynamic || second.isDynamic || first.memInfo.memType != MemType::L0C ||
        second.memInfo.memType != MemType::L0C || first.serialNo == second.serialNo || overlap.start >= overlap.end ||
        GetScope(first.loc) != GetScope(second.loc)) {
        return false;
    }
    const auto scope = states_.find(GetScope(first.loc));
    if (scope == states_.end() || overlap.end > capacity_) {
        return false;
    }
    if (scope->second.modelInvalid) {
        return false;
    }
    // 两条指令在不同块上可能分别是生产者和消费者，逐块验证两个方向。
    for (auto addr = overlap.start; addr < overlap.end;) {
        const auto end = std::min(overlap.end, addr - addr % L0C_BLOCK_BYTES + L0C_BLOCK_BYTES);
        if (!OrdersBefore(scope->second, first, second, {addr, end}) &&
            !OrdersBefore(scope->second, second, first, {addr, end})) {
            return false;
        }
        addr = end;
    }
    return true;
}
}
