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

#ifndef CORE_FRAMEWORK_PIPELINE_REPLAYER_H
#define CORE_FRAMEWORK_PIPELINE_REPLAYER_H

#include <map>
#include <unordered_map>
#include <vector>
#include <functional>
#include <cstdint>

#include "event_container.h"
#include "pipe_line.h"
#include "l0c_unit_flag.h"
#include "sync_event_data_base.h"
#include "platform_config.h"
#include "cross_core_sync_info_container.h"
#include "core/framework/barrier_database.h"
#include "core/framework/barrier_database.hpp"
#include "core/framework/event_def.h"

namespace Sanitizer {

// 回放器回调类型枚举
enum class ReplayerCallbackType : uint8_t {
    MEMORY_EVENT, // 内存事件
    ALL_DEVICE_STUCK, // 所有 device 均卡死，返回各队列首个未处理事件
};

// 流水线回放器 -- 竞争检测回放逻辑提取，剥离掉竞争检测和向量时钟更新等算法，单纯实现pipe事件的顺序回放
// 1. 所有 VectorClock::UpdateLogicTime / UpdateVectorTime 调用全部删除
// 2. PIPE 和 BUF 同步只保存计数；核间同步容器仍使用局部 VectorTime{}
// 3. 内存事件通过回调传到外部，TIME_EVENT 直接返回 PROCESS_OK
// 4. 不调用 memChecker_.RunAlgorithm()，不进行竞争检测
class PipelineReplayer {
public:
    // 初始化
    // Synccheck may compact memory runs; this mode does not emit MEMORY_EVENT callbacks.
    void Init(KernelType kernelType, DeviceType deviceType, uint32_t blockDim, bool compactMemoryRuns = false);

    // 输入：接收 SanEvent
    void Do(const SanEvent& event);

    // 是否已完成回放
    bool IsFinished() const;

    // 收集阶段统计到的内存事件总数，供外部在回放前预分配 replayedRecords_（避免 push_back 反复扩容拷贝）
    uint64_t GetMemEventCount() const;

    // 注册外部回调，用于感知事件处理顺序及卡死状态
    using EventCallback = std::function<void(ReplayerCallbackType, const SanEvent &)>;
    void RegisterCallback(const EventCallback &callback);

private:
    // 事件处理入口
    ReturnType ProcessEvent(const SanEvent& event);

    // 各类事件处理函数
    ReturnType ProcessMemEvent(const SanEvent& event);
    ReturnType ProcessSyncEvent(const SanEvent& event);
    ReturnType ProcessBlockSyncEvent(const SanEvent& event);
    ReturnType ProcessBlockSoftSyncEvent(const SanEvent& event);
    ReturnType ProcessMstxCrossSyncEvent(const SanEvent& event);
    ReturnType ProcessMstxCrossCoreBarrier(const SanEvent& event);
    ReturnType ProcessMstxCrossNpuBarrier(const SanEvent& event);
    ReturnType ProcessGetRlsBufSyncEvent(const SanEvent& event);

private:
    // 事件处理相关容器
    EventContainer eventContainer_;
    std::vector<std::unordered_map<SyncEvent, uint64_t, SyncEvent, SyncEvent>> syncDB_;
    CrossCoreSyncInfoContainer crossCoreSyncInfoContainer_;

    // 收集阶段内存事件总数（replayedRecords_ 预分配用）
    uint64_t memEventCount_ = 0U;
    L0cUnitFlag unitFlag_{DeviceType::INVALID, false};
    bool compactMemoryRuns_ = false;
    std::vector<uint8_t> lastWasMemoryRun_;

    using CrossCoreBarrierDatabase = BarrierDatabase<CrossNpuBarrierConf, uint32_t>;
    CrossCoreBarrierDatabase crossCoreBarrier_;

    // key: (blockIdx, bufId), value: 累计 rls_buf 次数
    std::map<std::pair<uint32_t, uint64_t>, uint64_t> getRlsBufMap_;
    // 辅助：各 bufId 累计已消费的 get_buf 次数，与 release 计数比对判断卡死
    std::map<std::pair<uint32_t, uint64_t>, uint64_t> getBufCount_;

    // 回放控制
    KernelType kernelType_;
    DeviceType deviceType_;
    uint32_t blockDim_;
    bool isFinished_ = false;

    // 外部回调
    EventCallback callback_;
};

// 公共部分函数，与竞争检测共用
inline bool NeedExpandBlockDim(KernelType kernelType, DeviceType deviceType)
{
    return kernelType == KernelType::MIX && HasSubBlocks(deviceType);
}

inline uint32_t GetEventExpandBlockIndex(const SanEvent &event, DeviceType deviceType = DeviceType::INVALID) {
    const uint8_t vecSub = GetVecSubBlockDim(deviceType);
    const uint8_t mixSub = GetMixSubBlockDim(deviceType);
    uint32_t aicoreIndex = event.loc.blockType == BlockType::AIVEC ? event.loc.coreId / vecSub : event.loc.coreId;
    uint32_t subBlockIndex = event.loc.blockType == BlockType::AIVEC ? event.loc.coreId % vecSub : vecSub;
    return aicoreIndex * mixSub + subBlockIndex;
}

// 仅依赖 loc 的重载：热点路径（如竞争判定里按事件算 pipe 索引）可避免构造整条 SanEvent
inline uint32_t GetEventExpandBlockIndexByLoc(const LocInfo &loc, DeviceType deviceType = DeviceType::INVALID) {
    const uint8_t vecSub = GetVecSubBlockDim(deviceType);
    const uint8_t mixSub = GetMixSubBlockDim(deviceType);
    uint32_t aicoreIndex = loc.blockType == BlockType::AIVEC ? loc.coreId / vecSub : loc.coreId;
    uint32_t subBlockIndex = loc.blockType == BlockType::AIVEC ? loc.coreId % vecSub : vecSub;
    return aicoreIndex * mixSub + subBlockIndex;
}

inline uint32_t GetEventBlockIndexByLoc(const LocInfo &loc, KernelType kernelType, DeviceType deviceType,
    RaceCheckType checkType) {
    if (!NeedExpandBlockDim(kernelType, deviceType)) {
        if (checkType == RaceCheckType::SINGLE_BLOCK_CHECK) {
            return 0U;
        }
        return loc.coreId;
    }
    return GetEventExpandBlockIndexByLoc(loc, deviceType);
}

inline uint32_t GetEventBlockIndex(const SanEvent &event, KernelType kernelType, DeviceType deviceType)
{
    if (!NeedExpandBlockDim(kernelType, deviceType)) {
        return event.loc.coreId;
    }
    return GetEventExpandBlockIndex(event, deviceType);
}

inline uint32_t GetEventBlockIndex(const SanEvent &event, KernelType kernelType, DeviceType deviceType, RaceCheckType checkType)
{
    if (!NeedExpandBlockDim(kernelType, deviceType)) {
        if (checkType == RaceCheckType::SINGLE_BLOCK_CHECK) {
            return 0U;
        }
        return event.loc.coreId;
    }
    return GetEventExpandBlockIndex(event, deviceType);
}

}  // namespace Sanitizer

#endif  // CORE_FRAMEWORK_PIPELINE_REPLAYER_H
