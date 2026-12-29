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

#ifndef RACE_SANITIZER_L0C_UNIT_FLAG_H
#define RACE_SANITIZER_L0C_UNIT_FLAG_H

#include <array>
#include <map>
#include <tuple>
#include <unordered_map>
#include <vector>
#include "core/framework/platform_config.h"
#include "mem_series.h"
#include "pipe_line.h"

namespace Sanitizer {
// 业务侧规则：(m/16)*(n/16) < 10 时在相邻 mmad 间插 asc_sync_pipe(PIPE_M)，>= 10 时不插
constexpr uint32_t MMAD_FRACTAL_SIZE = 16U;
constexpr uint32_t MMAD_K_ACCUM_MIN_FRACTAL_NUM = 10U;

inline bool IsLargeMatmulAccess(const MemOpInfo &op) {
    if (op.instrClass != InstrClass::CUBE_MATMUL) {
        return false;
    }
    return (op.matrixM / MMAD_FRACTAL_SIZE) * (op.matrixN / MMAD_FRACTAL_SIZE) >= MMAD_K_ACCUM_MIN_FRACTAL_NUM;
}

class L0cUnitFlag {
public:
    struct PipeDependencies {
        std::shared_ptr<VectorTime> waited;
        VectorTime completed;
    };
    explicit L0cUnitFlag(DeviceType device, bool keepHistory = true);
    static bool IsAccess(const SanEvent &event);
    // 为 FPC 发出的 UnitFlag 重置请求安排回放。成功添加重置标记时返回 true。
    bool QueueReset(const SanEvent &event, EventContainer &queues, uint32_t block, bool direct = false);
    void CollectMatmul(const SanEvent &event);
    ReturnType Replay(const SanEvent &event, PipeDependencies *dependencies = nullptr);
    // overlap 由调用方按实际访存求交，逐块检查交集上的同步关系。
    bool Orders(const MemEvent &first, const MemEvent &second, Interval overlap) const;

private:
    // Ascend C Tensor API《unit_flag》为 L0C 中每个 512 B 的 memory block 定义一个标志位。
    static constexpr uint64_t L0C_BLOCK_BYTES = 512U;
    using Scope = std::tuple<uint32_t, uint32_t, uint32_t, BlockType, uint32_t>;
    using Barriers = std::array<uint64_t, 2>;
    struct Block {
        // 初值为 0，偶数可写、奇数可读。每次翻转时递增，区分多轮交接。
        uint64_t flipCount = 0;
        std::array<uint64_t, 2> completed{UINT64_MAX, UINT64_MAX};
        Barriers barriers{};
        std::shared_ptr<VectorTime> snapshot;
    };
    struct SyncRange {
        Interval range;
        Barriers barriers;
        uint64_t epoch;
        uint64_t flipCount;
    };
    struct State {
        std::vector<Block> l0cBlocks;
        uint64_t epoch = 0;
        // 记录异常后，停止使用旧的翻转证据，直到显式 reset 建立新周期。
        bool modelInvalid = false;
        std::unordered_map<uint64_t, PipeType> resets;
        // 一条指令可以在不同的 L0C 内存块上接入不同的同步链。
        std::unordered_map<uint64_t, std::vector<SyncRange>> syncRanges;
        Barriers barriers{};
        bool hasPendingM = false;
        uint64_t pendingM = 0;
        MemOpInfo previousMatmul{};
        std::vector<uint64_t> accumulations;
        std::unordered_map<uint64_t, uint64_t> accumulationSet;
    };
    bool CanReplay(const SanEvent &event) const;
    static Scope GetScope(const LocInfo &loc);
    static void ObserveMatmul(State &state, const SanEvent &event);
    static void ClearBlockState(State &state);
    static ReturnType Reset(State &state, const SanEvent &event);
    ReturnType ReplayAccess(State &state, const SanEvent &event, PipeDependencies *dependencies);
    static void AddSyncRange(std::vector<SyncRange> &ranges, const SyncRange &range);
    static bool OrdersBefore(const State &state, const MemEvent &first, const MemEvent &second, Interval overlap);
    bool keepHistory_;
    uint64_t capacity_ = 0;
    std::map<Scope, State> states_;
};
}
#endif
