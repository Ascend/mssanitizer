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


#ifndef RACE_SANITIZER_ALG_FRAMEWORK_RACE_ALG_BASE_H
#define RACE_SANITIZER_ALG_FRAMEWORK_RACE_ALG_BASE_H

#include <vector>
#include <memory>
#include <atomic>
#include <functional>
#include <future>
#include "core/framework/event_def.h"
#include "core/framework/pipe_line.h"
#include "core/framework/event_container.h"
#include "core/framework/cross_core_sync_info_container.h"
#include "core/framework/vector_clock.h"
#include "mem_event_checker.h"

namespace Sanitizer {

// 该类是竞争算法的接口类，向上对接RaceSanitizer类，向下对接具体的检测算法
class RaceAlgBase {
public:
    struct GetBufKey {
        uint32_t blockIdx;    // 当前get_buf发生的blockIdx
        uint64_t bufId;       // 当前get_buf对应的bufId
        bool operator<(const GetBufKey& other) const {
            if (blockIdx != other.blockIdx) {
                return blockIdx < other.blockIdx;
            }
            return bufId < other.bufId;
        }
    };
    RaceAlgBase(KernelType kernelType, DeviceType deviceType, uint32_t blockDim);
     // 处理算法预处理后的"事件"
    virtual void Do(const SanEvent& event) = 0;
    virtual bool IsFinished() const = 0;
    virtual std::shared_ptr<std::vector<RaceDispInfo>> GetResult() const = 0;
    virtual ~RaceAlgBase() = default;

    virtual ReturnType ProcessBlockSyncEvent(const SanEvent& event, RaceCheckType checkType) final;
    virtual void CacheMstxCrossSet(const SanEvent& event) final;
    virtual ReturnType ProcessMstxCrossSyncEvent(const SanEvent& event) final;
    virtual ReturnType ProcessGetRlsBufSyncEvent(const SanEvent& event, RaceCheckType checkType) final;
    const std::vector<CrossCoreSyncWarnInfo> &GetFlagIdWarnInfo() const;
    void ClearFlagIdWarnInfo();
    // 等待本 alg 的 stage-2（PipeLine 模拟 + RunAlgorithm）跑完（幂等，零开销于未提交时）；
    // GetResult()/GetRaceCount() 内部也会调用，确保读取结果前 stage-2 已完成
    void WaitFinished() const;
    const SanEventQueue *GetStuckQueue() const { return eventContainer_.GetStuckQueue(); }

protected:
    // 把 stage-2 提交到后台执行；body 捕获 this，执行完自动置 isFinished_
    void SubmitStage2(std::function<void()> body);
    mutable std::future<void> stage2Future_;
    mutable std::atomic<bool> isFinished_{false};
    EventContainer eventContainer_;
    CrossCoreSyncInfoContainer crossCoreSyncInfoContainer_;
    /// 缓存需要处理的MSTX_WAIT_CROSS_SYNC对应的set数量，key:pair<addr, flagId>，value:被调用的次数；
    std::map<std::pair<uint64_t, uint64_t>, uint64_t> mstxSetCrossMap_;
    // val：表示当前GetBufKey需要缓存的向量时间个数以及对应的向量时间
    std::map<GetBufKey, std::vector<VectorTime>> getRlsBufMap_;
    std::vector<VectorTime> vc_{};
    MemEventChecker memChecker_;
    // TIME_EVENT 的源 pipe 时钟快照池（SanEvent 只存指针，见 SanEvent::timeInfo）
    TimeInfoPool timeInfoPool_;
    VectorTime *AllocTimeInfo(const VectorTime &v) { return timeInfoPool_.Alloc(v); }
    void FreeTimeInfo(VectorTime *p) { timeInfoPool_.Free(p); }
    KernelType kernelType_ = KernelType::AICPU;
    DeviceType deviceType_ = DeviceType::INVALID;
    uint32_t blockDim_{};
};
}

#endif
