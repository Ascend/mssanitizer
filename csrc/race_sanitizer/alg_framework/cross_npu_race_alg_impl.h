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

#ifndef RACE_SANITIZER_ALG_FRAMEWORK_CROSS_NPU_RACE_ALG_IMPL_H
#define RACE_SANITIZER_ALG_FRAMEWORK_CROSS_NPU_RACE_ALG_IMPL_H

#include <vector>

#include "core/framework/barrier_database.hpp"
#include "core/framework/config.h"
#include "core/framework/event_def.h"
#include "core/framework/pipe_line.h"
#include "core/framework/event_container.h"
#include "core/framework/utility/numeric.h"
#include "core/framework/cross_core_sync_info_container.h"
#include "core/framework/sync_event_data_base.h"
#include "mem_event_checker.h"
#include "signal_database.h"

namespace Sanitizer {

class CrossNpuRaceAlgImpl {
public:
    CrossNpuRaceAlgImpl();

    void Init();
    bool SetDeviceInfo(DeviceInfoSummary const &deviceInfo, Config const &config);
    bool SetKernelInfo(KernelSummary const &kernelInfo);
    void Do(const SanEvent& event);
    std::shared_ptr<std::vector<RaceDispInfo>> GetResult() const;
    bool IsFinished() const;

    // 获取/清空 mode4 场景 flag_id 非法告警信息（聚合所有设备/内核的告警）
    std::vector<CrossCoreSyncWarnInfo> GetFlagIdWarnInfo() const;
    void ClearFlagIdWarnInfo();

private:
    ReturnType ProcessSanitizerControlEvent(const SanEvent& event);
    ReturnType ProcessEvent(const SanEvent& event);
    ReturnType ProcessMemEvent(const SanEvent& event);
    ReturnType ProcessSyncEvent(const SanEvent& event);
    ReturnType ProcessTimeEvent(const SanEvent& event);
    ReturnType ProcessBlockSoftSyncEvent(const SanEvent& event);
    ReturnType ProcessBlockSyncEvent(const SanEvent& event);
    ReturnType ProcessMstxCrossSyncEvent(const SanEvent& event);
    ReturnType ProcessMstxSignalSetEvent(const SanEvent &event);
    ReturnType ProcessMstxSignalWaitEvent(const SanEvent &event);
    ReturnType ProcessMstxCrossCoreBarrier(const SanEvent &event);
    ReturnType ProcessMstxCrossNpuBarrier(const SanEvent& event);
    void CacheMstxCrossSet(const SanEvent& event);
    void CreateKernelBarrier(SanEvent event);

private:
    using MstxSetCrossMap = std::map<std::pair<uint64_t, uint64_t>, uint64_t>;
    using CrossNpuBarrierWorker = std::pair<uint32_t, uint32_t>;
    using CrossCoreBarrierWorker = uint32_t;
    using KernelBarrierWorker = std::pair<uint32_t, PipeType>;
    using CrossNpuBarrierDatabase = BarrierDatabase<CrossNpuBarrierConf, CrossNpuBarrierWorker>;
    using CrossCoreBarrierDatabase = BarrierDatabase<CrossNpuBarrierConf, CrossCoreBarrierWorker>;
    using KernelBarrierEvent = BarrierEvent<KernelBarrierWorker>;

    bool isFinished_{};
    uint32_t totalBlockNum_{};
    DeviceType deviceType_{DeviceType::INVALID};

    EventContainer eventContainer_;
    MemEventChecker memChecker_;
    SignalDatabase signalDatabase_;
    CrossNpuBarrierDatabase crossNpuBarrier_;
    // 按最大的 blockDim 数初始化 vc 和 syncDB 数组
    std::vector<VectorTime> vc_;
    // TIME_EVENT 的源 pipe 时钟快照池（SanEvent 只存指针，见 SanEvent::timeInfo）
    TimeInfoPool timeInfoPool_;
    std::vector<SyncEventDataBase> syncDB_;
    // 为每张卡上的每个 kernel 创建一份核间检测实例
    std::vector<std::vector<MstxSetCrossMap>> mstxSetCrossMap_;
    std::vector<std::vector<CrossCoreSyncInfoContainer>> crossCoreSyncInfoContainer_;
    std::vector<std::vector<CrossCoreBarrierDatabase>> crossCoreBarrier_{};
    std::vector<std::vector<KernelBarrierEvent>> kernelBarrier_{};
};

} // namespace Sanitizer

#endif // RACE_SANITIZER_ALG_FRAMEWORK_CROSS_NPU_RACE_ALG_IMPL_H
