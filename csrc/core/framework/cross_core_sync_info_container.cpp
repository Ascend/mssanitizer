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

#include "cross_core_sync_info_container.h"
#include "core/framework/vector_clock.h"
#include "core/framework/utility/log.h"

namespace Sanitizer {
void CrossCoreSyncInfoContainer::Init(uint32_t blockNum, KernelType kernelType, DeviceType deviceType)
{
    maxBlockNum_ = blockNum;
    kernelType_ = kernelType;
    needExpandBlockDim_ = deviceType == DeviceType::INVALID ||
        (kernelType == KernelType::MIX && HasSubBlocks(deviceType));
    defaultVecSubBlockDim_ = Sanitizer::GetVecSubBlockDim(deviceType);
    mixSubBlockDim_ = Sanitizer::GetMixSubBlockDim(deviceType);
    // 跨 kernel 复用时，残留的 set 会让本 kernel 的 wait 被过期 set 满足（导致漏报），必须整体清空：
    // semCores_ 停在上一轮未完成态会让本 kernel 的 SyncAll 直接返回 false（导致误报 pipe 阻塞）。
    blockSyncEvent_.assign(blockNum, BlockSyncEvent{});
    blockSoftSyncInfo_.assign(blockNum, BlockSoftSyncInfo{});
    mstxCrossSetMap_.clear();
    semCores_.Reset(0);
    flagIdWarnInfo_.clear();
    // 复位成芯片默认值，避免上一 kernel 的 vec 子核数残留。
    vecSubBlockDim_ = defaultVecSubBlockDim_;
}

bool CrossCoreSyncInfoContainer::IsAicBlock(uint32_t blockIndex) const
{
    if (kernelType_ == KernelType::AICUBE) {
        return true;
    } else if (kernelType_ == KernelType::MIX && needExpandBlockDim_) {
        return blockIndex % mixSubBlockDim_ == defaultVecSubBlockDim_;
    }
    return false;
}

uint32_t CrossCoreSyncInfoContainer::GetAIVCount()
{
    if (kernelType_ == KernelType::MIX && needExpandBlockDim_) {
        // vec 子核数必须用实际上报值：__mix__(0,1) 或 A6 原生 1:1 只有 1 个，按固定 2 算会让全 AIV 阻塞到齐数异常。
        uint8_t effectiveVecSub = std::min(vecSubBlockDim_, defaultVecSubBlockDim_);
        return maxBlockNum_ / mixSubBlockDim_ * effectiveVecSub;
    }
    return maxBlockNum_;
}

uint32_t CrossCoreSyncInfoContainer::GetAICCount()
{
    if (kernelType_ == KernelType::MIX && needExpandBlockDim_) {
        return maxBlockNum_ / mixSubBlockDim_;
    }
    return maxBlockNum_;
}

template <BlockType blockType>
void CrossCoreSyncInfoContainer::UpdateSyncInfoInMode0(uint8_t flagId)
{
    VectorTime vt;
    if (blockType == BlockType::AIVEC) {
        // 先获取最新向量时钟，再更新到所有block
        for (uint32_t i = 0; i < maxBlockNum_; i++) {
            if (!IsAicBlock(i) && !blockSyncEvent_[i][flagId].setVec0.empty()) {
                VectorClock::UpdateVectorTime(blockSyncEvent_[i][flagId].setVec0.front(), vt);
                blockSyncEvent_[i][flagId].setVec0.pop();
            }
        }
        for (uint32_t i = 0; i < maxBlockNum_; i++) {
            if (!IsAicBlock(i)) {
                blockSyncEvent_[i][flagId].waitVec.push(vt);
            }
        }
    } else {
        for (uint32_t block = 0; block < maxBlockNum_; ++block) {
            if (IsAicBlock(block) && !blockSyncEvent_[block][flagId].setVec0.empty()) {
                VectorClock::UpdateVectorTime(blockSyncEvent_[block][flagId].setVec0.front(), vt);
                blockSyncEvent_[block][flagId].setVec0.pop();
            }
        }
        for (uint32_t block = 0; block < maxBlockNum_; ++block) {
            if (IsAicBlock(block)) {
                blockSyncEvent_[block][flagId].waitVec.push(vt);
            }
        }
    }
}
// mode0:AIV->AIV或AIC->AIC
void CrossCoreSyncInfoContainer::SetMode0SyncInfo(uint8_t flagId, uint32_t blockIdx, const VectorTime &vectorTime)
{
    blockSyncEvent_[blockIdx][flagId].setVec0.push(vectorTime);
    uint32_t setCount = 0;
    // AIC
    if (IsAicBlock(blockIdx)) {
        for (uint32_t i = 0; i < maxBlockNum_; ++i) {
            if (IsAicBlock(i)) {
                setCount += blockSyncEvent_[i][flagId].setVec0.empty() ? 0 : 1;
            }
        }
        if (setCount == GetAICCount()) {
            UpdateSyncInfoInMode0<BlockType::AICUBE>(flagId);
        }
    } else {
        for (uint32_t i = 0; i < maxBlockNum_; i++) {
            if (!IsAicBlock(i)) {
                setCount += blockSyncEvent_[i][flagId].setVec0.empty() ? 0 : 1;
            }
        }
        if (setCount == GetAIVCount()) {
            UpdateSyncInfoInMode0<BlockType::AIVEC>(flagId);
        }
    }
}
// mode1:group内AIV->AIV
void CrossCoreSyncInfoContainer::SetMode1SyncInfo(uint8_t flagId, uint32_t blockIdx, const VectorTime &vectorTime)
{
    if ((kernelType_ == KernelType::MIX && !needExpandBlockDim_) || IsAicBlock(blockIdx) ||
        defaultVecSubBlockDim_ <= 1U) {
        return;
    }
    // 同group对端AIV blockIdx
    uint32_t aivInGroup = (defaultVecSubBlockDim_ - blockIdx % mixSubBlockDim_ - 1U) +
        blockIdx / mixSubBlockDim_ * mixSubBlockDim_;
    if (!blockSyncEvent_[aivInGroup][flagId].setVec1.empty()) {
        VectorTime blv = blockSyncEvent_[aivInGroup][flagId].setVec1.front();
        VectorClock::UpdateVectorTime(vectorTime, blv);
        blockSyncEvent_[aivInGroup][flagId].setVec1.pop();
        blockSyncEvent_[blockIdx][flagId].waitVec.push(blv);
        blockSyncEvent_[aivInGroup][flagId].waitVec.push(blv);
        return;
    }
    blockSyncEvent_[blockIdx][flagId].setVec1.push(vectorTime);
}
// mode2:AIV->AIC或AIC->AIV, 2:1 模式下 AIV->AIC 需要两个 AIV 均设置发送同步信号；1:1 模式下单对单配对
void CrossCoreSyncInfoContainer::SetMode2SyncInfo(uint8_t flagId, uint32_t blockIdx, const VectorTime &vectorTime,
                                                  uint8_t vecSubBlockDim)
{
    if (vecSubBlockDim == 0) {
        SAN_WARN_LOG("Set SyncInfo Mode 2 failed due to VecSubBlockDim error");
        return;
    }

    if (kernelType_ == KernelType::MIX && !needExpandBlockDim_) {
        return;
    }

    blockSyncEvent_[blockIdx][flagId].setVec2.push(vectorTime);

    if (defaultVecSubBlockDim_ == 1U) {
        // 硬件原生 1:1（2 槽布局 [AIV, AIC]）：相邻槽位直接配对
        uint32_t peerIdx = IsAicBlock(blockIdx) ? (blockIdx - 1U) : (blockIdx + 1U);
        if (peerIdx < maxBlockNum_) {
            blockSyncEvent_[peerIdx][flagId].waitVec.push(vectorTime);
        }
        blockSyncEvent_[blockIdx][flagId].setVec2.pop();
        return;
    }

    if (vecSubBlockDim == 1) {
        // A5 3 槽布局上的软件 1:1（vec:cube = 1:1）
        if (IsAicBlock(blockIdx)) {
            uint32_t aivInGroup = blockIdx / C220_MIX_SUB_BLOCKDIM / C220_VEC_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM +
                                  blockIdx / C220_MIX_SUB_BLOCKDIM % C220_VEC_SUB_BLOCKDIM;
            blockSyncEvent_[aivInGroup][flagId].waitVec.push(vectorTime);
            blockSyncEvent_[blockIdx][flagId].setVec2.pop();
        } else {
            uint32_t aicInGroup = C220_MIX_SUB_BLOCKDIM * (blockIdx / C220_MIX_SUB_BLOCKDIM * C220_VEC_SUB_BLOCKDIM +
                                  blockIdx % C220_MIX_SUB_BLOCKDIM) + C220_VEC_SUB_BLOCKDIM;
            blockSyncEvent_[aicInGroup][flagId].waitVec.push(vectorTime);
            blockSyncEvent_[blockIdx][flagId].setVec2.pop();
        }
    } else {
        // vec:cube = 2:1
        if (IsAicBlock(blockIdx)) {
            blockSyncEvent_[blockIdx - 1U][flagId].waitVec.push(vectorTime);
            blockSyncEvent_[blockIdx - 2U][flagId].waitVec.push(vectorTime);
            blockSyncEvent_[blockIdx][flagId].setVec2.pop();
        } else {
            uint32_t aivInGroup = (C220_VEC_SUB_BLOCKDIM - blockIdx % C220_MIX_SUB_BLOCKDIM - 1) +
                                  blockIdx / C220_MIX_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM;
            if (blockSyncEvent_[aivInGroup][flagId].setVec2.empty()) {
                return;
            }
            uint32_t aicInGroup = 2 + blockIdx / C220_MIX_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM;
            VectorTime vt = blockSyncEvent_[aivInGroup][flagId].setVec2.front();
            VectorClock::UpdateVectorTime(vectorTime, vt);
            blockSyncEvent_[aicInGroup][flagId].waitVec.push(vt);
            blockSyncEvent_[blockIdx][flagId].setVec2.pop();
            blockSyncEvent_[aivInGroup][flagId].setVec2.pop();
        }
    }
}

// mode4:AIV0->AIC, AIV1->AIC或AIC->AIV0, AIC->AIV1, AIV0/AIV1可单独触发AIC等待；A6 1:1 下 flagId 有效范围 0~15
void CrossCoreSyncInfoContainer::SetMode4SyncInfo(uint8_t syncId, uint32_t blockIdx, const VectorTime &vectorTime,
    uint8_t vecSubBlockDim, const LocInfo &loc, uint64_t serialNo)
{
    if (vecSubBlockDim == 0) {
        SAN_WARN_LOG("Set SyncInfo Mode 4 failed due to VecSubBlockDim error");
        return;
    }

    if (kernelType_ == KernelType::MIX && !needExpandBlockDim_) {
        return;
    }

    // AIV（及 A6 原生 1:1 下的 AIC）syncID 超过 15 时硬件截断高 bit，同步截断以避免死锁误报
    if ((!IsAicBlock(blockIdx) || defaultVecSubBlockDim_ == 1U) && syncId >= 16) {
        AddFlagIdWarnInfo(syncId, loc, serialNo);
        syncId = syncId & 0xF;
    }
    blockSyncEvent_[blockIdx][syncId].setVec4.push(vectorTime);
    if (defaultVecSubBlockDim_ == 1U) {
        // 硬件原生 1:1（2 槽布局 [AIV, AIC]）：相邻槽位直接配对
        uint32_t peerIdx = IsAicBlock(blockIdx) ? (blockIdx - 1U) : (blockIdx + 1U);
        if (peerIdx < maxBlockNum_) {
            blockSyncEvent_[peerIdx][syncId].intrablockwaitVec.push(vectorTime);
        }
        blockSyncEvent_[blockIdx][syncId].setVec4.pop();
        return;
    }
    if (vecSubBlockDim == 1) {
        // A5 3 槽布局上的软件 1:1（vec:cube = 1:1）
        if (IsAicBlock(blockIdx)) {
            uint32_t aivInGroup = blockIdx / C220_MIX_SUB_BLOCKDIM / C220_VEC_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM +
                                  blockIdx / C220_MIX_SUB_BLOCKDIM % C220_VEC_SUB_BLOCKDIM;
            blockSyncEvent_[aivInGroup][syncId].intrablockwaitVec.push(vectorTime);
        } else {
            uint32_t aicInGroup = C220_MIX_SUB_BLOCKDIM * (blockIdx / C220_MIX_SUB_BLOCKDIM * C220_VEC_SUB_BLOCKDIM +
                                  blockIdx % C220_MIX_SUB_BLOCKDIM) + C220_VEC_SUB_BLOCKDIM;
            blockSyncEvent_[aicInGroup][syncId].intrablockwaitVec.push(vectorTime);
        }
        blockSyncEvent_[blockIdx][syncId].setVec4.pop();
    } else {
        // vec:cube = 2:1, 该模式下AIV0/1单独与AIC配对
        if (IsAicBlock(blockIdx)) {
            if (syncId <= 15) {
                blockSyncEvent_[blockIdx - 2U][syncId].intrablockwaitVec.push(vectorTime);
            } else if (syncId >= 16 && syncId <= 31) {
                blockSyncEvent_[blockIdx - 1U][syncId - 16].intrablockwaitVec.push(vectorTime);
            }
            blockSyncEvent_[blockIdx][syncId].setVec4.pop();
        } else {
            uint32_t aicInGroup = 2 + blockIdx / C220_MIX_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM;
            uint32_t aiv0InGroup = blockIdx / C220_MIX_SUB_BLOCKDIM * C220_MIX_SUB_BLOCKDIM;
            if (blockIdx == aiv0InGroup) {
                blockSyncEvent_[aicInGroup][syncId].intrablockwaitVec.push(vectorTime);
            } else {
                blockSyncEvent_[aicInGroup][syncId + 16].intrablockwaitVec.push(vectorTime);
            }
            blockSyncEvent_[blockIdx][syncId].setVec4.pop();
        }
    }
}

void CrossCoreSyncInfoContainer::SetBlockSyncInfo(uint8_t flagId, FftsSyncMode mode, uint32_t blockIdx,
    const VectorTime &vectorTime, uint8_t vecSubBlockDim, const LocInfo &loc, uint64_t serialNo)
{

    if (flagId > MAX_FLAG_ID) {
        SAN_WARN_LOG("FlagId [%u] exceeds the valid scope.", static_cast<uint32_t>(flagId));
        return;
    }
    if (blockIdx >= maxBlockNum_) {
        return;
    }
    if (mode == FftsSyncMode::MODE0) {
        SetMode0SyncInfo(flagId, blockIdx, vectorTime);
    } else if (mode == FftsSyncMode::MODE1) {
        SetMode1SyncInfo(flagId, blockIdx, vectorTime);
    } else if (mode == FftsSyncMode::MODE2) {
        SetMode2SyncInfo(flagId, blockIdx, vectorTime, vecSubBlockDim);
    } else if (mode == FftsSyncMode::MODE4) {
        SetMode4SyncInfo(flagId, blockIdx, vectorTime, vecSubBlockDim, loc, serialNo);
    }
}

void CrossCoreSyncInfoContainer::AddFlagIdWarnInfo(uint8_t flagId, const LocInfo &loc, uint64_t serialNo)
{
    CrossCoreSyncWarnInfo warnInfo{};
    warnInfo.flagId = flagId;
    warnInfo.baseEvent.serialNo = serialNo;
    warnInfo.baseEvent.deviceId = loc.deviceId;
    warnInfo.baseEvent.kernelIdx = loc.kernelIdx;
    warnInfo.baseEvent.coreId = loc.coreId;
    warnInfo.baseEvent.blockType = loc.blockType;
    warnInfo.baseEvent.pc = loc.pc;
    warnInfo.baseEvent.fileNo = loc.fileNo;
    warnInfo.baseEvent.lineNo = loc.lineNo;
    flagIdWarnInfo_.emplace_back(warnInfo);
}

const std::vector<CrossCoreSyncWarnInfo> &CrossCoreSyncInfoContainer::GetFlagIdWarnInfo() const
{
    return flagIdWarnInfo_;
}

void CrossCoreSyncInfoContainer::ClearFlagIdWarnInfo() { flagIdWarnInfo_.clear(); }

bool CrossCoreSyncInfoContainer::GetBlockSyncInfo(uint8_t flagId, uint32_t blockIdx, VectorTime &vectorTime)
{
    if (blockIdx >= maxBlockNum_) {
        return false;
    }
    if (!blockSyncEvent_[blockIdx][flagId].waitVec.empty()) {
        VectorClock::UpdateVectorTime(blockSyncEvent_[blockIdx][flagId].waitVec.front(), vectorTime);
        blockSyncEvent_[blockIdx][flagId].waitVec.pop();
        return true;
    }
    return false;
}

bool CrossCoreSyncInfoContainer::GetIntraBlockSyncInfo(uint8_t syncId, uint32_t blockIdx, VectorTime &vectorTime)
{
    if (blockIdx >= maxBlockNum_) {
        return false;
    }
    // AIV（及 A6 原生 1:1 下的 AIC）syncID 超过 15 时硬件截断高 bit，同步截断以避免死锁误报
    if ((!IsAicBlock(blockIdx) || defaultVecSubBlockDim_ == 1U) && syncId >= 16) {
        syncId = syncId & 0xF;
    }
    if (!blockSyncEvent_[blockIdx][syncId].intrablockwaitVec.empty()) {
        VectorClock::UpdateVectorTime(blockSyncEvent_[blockIdx][syncId].intrablockwaitVec.front(), vectorTime);
        blockSyncEvent_[blockIdx][syncId].intrablockwaitVec.pop();
        return true;
    }
    return false;
}

void CrossCoreSyncInfoContainer::SetBlockSoftSyncInfo(int32_t eventID, uint32_t blockIdx, const VectorTime& vectorTime)
{
    if (blockIdx >= maxBlockNum_) {
        return;
    }
    blockSoftSyncInfo_[blockIdx].mapVectorTime[eventID] = vectorTime;
}

bool CrossCoreSyncInfoContainer::ConsumeBlockSoftSyncInfo(int32_t eventID, uint32_t blockIdx, VectorTime &vectorTime) {
    auto &map = blockSoftSyncInfo_[blockIdx].mapVectorTime;
    auto iter = map.find(eventID);
    if (iter == map.end()) {
        return false;
    }
    VectorClock::UpdateVectorTime(iter->second, vectorTime);
    map.erase(iter);
    return true;
}

bool CrossCoreSyncInfoContainer::GetBlockSoftSyncInfo(int32_t eventID, int32_t peerCoreId, VectorTime &vectorTime) {
    if (peerCoreId >= 0) {
        uint32_t waitBlockIdx = static_cast<uint32_t>(peerCoreId);
        if (waitBlockIdx >= maxBlockNum_) {
            return false;
        }
        return ConsumeBlockSoftSyncInfo(eventID, waitBlockIdx, vectorTime);
    }
    // peerCoreId < 0：上报方声明"不限制对端核"，配对只依赖 eventID（对应 MSTX 跨核 set/wait 上报接口
    // peerCoreId = -1 场景）。若仍按核号索引，-1 会被当作越界核号而永久等待，造成 IB_WAIT 误报卡死。
    // 取 blockIdx 最小者以保证回放结果确定。
    for (uint32_t blockIdx = 0; blockIdx < maxBlockNum_; ++blockIdx) {
        if (ConsumeBlockSoftSyncInfo(eventID, blockIdx, vectorTime)) {
            return true;
        }
    }
    return false;
}

bool CrossCoreSyncInfoContainer::SyncAll(uint32_t blockIdx, int32_t usedCores, uint32_t pipeIdx, VectorTime& vecTime)
{
    if (usedCores < 0 || usedCores > static_cast<int32_t>(maxBlockNum_)) {
        return false;
    }
    if (usedCores == 0) {
        usedCores = static_cast<int32_t>(GetAIVCount());
    }

    if (!semCores_.IsFinished()) {
        if (semCores_.GetCores() != usedCores) {
            // 异常情况：在一组syncAll尚未处理完成，上层调用了一个不同入参的syncAll
            return false;
        }
    } else {
        // 首次的数据重置
        semCores_.Reset(usedCores);
        for (auto& info : blockSoftSyncInfo_) {
            info.syncAll = false;
        }
    }
    if (!blockSoftSyncInfo_[blockIdx].syncAll) {
        // pipe第一次调用的syncAll，更新逻辑时间
        VectorClock::UpdateLogicTime(vecTime, pipeIdx);
        blockSoftSyncInfo_[blockIdx].syncAll = true;
        blockSoftSyncInfo_[blockIdx].pipeIdx = pipeIdx;
    }
    if (blockSoftSyncInfo_[blockIdx].syncAll && semCores_.RemainSyncAllCount() != 0) {
        return false;
    }
    return semCores_.Wait();
}

void CrossCoreSyncInfoContainer::SetMstxCrossInfo(const MstxCrossInfo &stubInfo,
    const VectorTime& vectorTime)
{
    mstxCrossSetMap_[std::make_pair(stubInfo.addr, stubInfo.flagId)].push(vectorTime);
}

bool CrossCoreSyncInfoContainer::GetMstxCrossInfo(const MstxCrossInfo &stubInfo,
    VectorTime& localBlockTime)
{
    auto pairKey = std::make_pair(stubInfo.addr, stubInfo.flagId);
    if (mstxCrossSetMap_.find(pairKey) != mstxCrossSetMap_.end()) {
        auto &vecQue = mstxCrossSetMap_[pairKey];
        if (!vecQue.empty()) {
            VectorClock::UpdateVectorTime(vecQue.front(), localBlockTime);
            vecQue.pop();
            /// vecQue弹出一个元素后，如果vecQue为空，则需要删除map中缓存的set，保证多个set/wait配对时配对正确;
            /// 如：set1 -> set2 -> wait1 -> wait2，配对规则为set1->wait1   set2->wait2
            /// 如下判断保证了弹出set1后，假设set2没有入队，则wait2会被阻塞
            if (vecQue.empty()) {
                mstxCrossSetMap_.erase(pairKey);
            }
        }
        return true;
    }
    return false;
}

void CrossCoreSyncInfoContainer::UpdateSyncAllVectorTime(std::vector<VectorTime>& vec)
{
    for (auto& info : blockSoftSyncInfo_) {
        if (!info.syncAll) {
            continue;
        }
        auto& updateVecTime = vec[info.pipeIdx];

        for (auto& otherInfo : blockSoftSyncInfo_) {
            if (info.pipeIdx == otherInfo.pipeIdx || !otherInfo.syncAll) {
                continue;
            }
            VectorClock::UpdateVectorTime(vec[otherInfo.pipeIdx], updateVecTime);
        }
    }
}

}
