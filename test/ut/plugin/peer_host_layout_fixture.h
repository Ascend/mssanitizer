/* Copyright (c) Huawei Technologies Co., Ltd. 2026. All rights reserved. */
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

template <class BlockHead, class Info, class SimtState> constexpr std::array<size_t, 17> GetBlockInfoLayout() {
    return {{offsetof(BlockHead, blockInfo), sizeof(Info), offsetof(Info, simtEndThreadCount),
        offsetof(Info, simtEntryUseSize), offsetof(Info, simtEndCount), offsetof(Info, simtCallCount),
        offsetof(Info, blockId), offsetof(Info, blockType), offsetof(Info, vecSubBlockDim),
        offsetof(BlockHead, simtState), sizeof(SimtState), offsetof(SimtState, simtSyncThreadCount),
        offsetof(SimtState, simtEndThreadCount), offsetof(SimtState, simtEndLastThread),
        offsetof(SimtState, simtEntryUseSize), offsetof(SimtState, simtEndCount), offsetof(SimtState, hasSimtState)}};
}

// 独立 TU 使用 msopscommon 的真实协议，避免两端全局模板/枚举在同一 TU 重定义。
size_t PeerHostBufferSize(uint32_t locals, uint32_t peers, uint32_t blocks);
void PeerWriteHostBuffer(
    uint8_t *bytes, uint32_t locals, uint32_t peers, uint32_t blocks, uint32_t parameters, bool supportSimt = true);
size_t PeerHostGlobalSize();
size_t PeerHostBlockSize();
std::array<size_t, 17> PeerHostBlockInfoLayout();
void PeerMergeHostSimtBlockState(uint8_t *bytes);
size_t PeerHostLocalSize();
size_t PeerHostRangeSize();
