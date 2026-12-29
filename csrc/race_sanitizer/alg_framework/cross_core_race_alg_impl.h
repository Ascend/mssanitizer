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


#ifndef RACE_SANITIZER_ALG_FRAMEWORK_CROSS_CORE_RACE_ALG_IMPL_H
#define RACE_SANITIZER_ALG_FRAMEWORK_CROSS_CORE_RACE_ALG_IMPL_H

#include <functional>
#include <map>

#include "race_alg_base.h"
#include "core/framework/l0c_unit_flag.h"
#include "core/framework/platform_config.h"
#include "core/framework/sync_event_data_base.h"
#include "core/framework/barrier_database.hpp"
#include "signal_database.h"

namespace Sanitizer {

// 该算法的能力和适用场景是：单算子核间数据竞争检测
class CrossCoreRaceAlgImpl : public RaceAlgBase {
public:
    CrossCoreRaceAlgImpl(KernelType kernelType, DeviceType deviceType, uint32_t blockDim);
    ~CrossCoreRaceAlgImpl() override;
    // 输入：处理算法预处理后的"事件"
    void Do(const SanEvent& event) override;
    // 输出：MemEventChecker检测出来的竞争风险信息
    std::shared_ptr<std::vector<RaceDispInfo>> GetResult() const override;
    bool IsFinished() const override;
    // 测试接口
    uint32_t GetRaceCount() const;
private:
    // 事件处理函数，根据不同的事件，处理结果定义为正常处理或阻塞。
    ReturnType ProcessEvent(const SanEvent &event);
    ReturnType ProcessMemEvent(const SanEvent& event);
    ReturnType ProcessSyncEvent(const SanEvent& event);
    ReturnType ProcessTimeEvent(const SanEvent& event);
    ReturnType ProcessBlockSoftSyncEvent(const SanEvent& event);
    ReturnType ProcessMstxSignalSetEvent(const SanEvent& event);
    ReturnType ProcessMstxSignalWaitEvent(const SanEvent& event);
    ReturnType ProcessMstxCrossCoreBarrier(const SanEvent& event);
    ReturnType ProcessMstxCrossNpuBarrier(const SanEvent& event);
    ReturnType ProcessDynamicMemEvent(const SanEvent& event);
    void MergeCompleted(uint32_t pipe);
    void CaptureWaited(uint32_t pipe);
    static bool IsWaitEvent(const SanEvent &event);
    // 跨核比较 GM 地址，Ascend95/Ascend96 还比较 UB 地址。L0C 仅用于传递同步依赖。
    inline bool NeedCrossCoreMemCheck(MemType memType) const
    {
        return memType == MemType::GM ||
            ((IsAscend95(this->deviceType_) || IsAscend96(this->deviceType_)) && memType == MemType::UB);
    }

private:
    using CrossCoreBarrierWorker = uint32_t;
    using CrossCoreBarrierDatabase = BarrierDatabase<CrossNpuBarrierConf, CrossCoreBarrierWorker>;

    L0cUnitFlag unitFlag_;
    std::unordered_map<uint32_t, L0cUnitFlag::PipeDependencies> dependencies_;
    std::vector<SyncEventDataBase> syncDB_;
    CrossCoreBarrierDatabase crossCoreBarrier_;
    // 地址型软同步上报（MstxSignalSet/MstxSignalWait）数据库；本算法实例按 kernel 创建，
    // 且 Checker 按设备连接线程创建，故同一 kernel 内地址唯一，无需再按设备分键。
    SignalDatabase signalDatabase_;
};
}

#endif
