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

#include "pipe_line.h"
#include "core/framework/utility/log.h"

namespace Sanitizer {
void PipeLine::RegisterEventFunc(const EventFunc &f)
{
    func_ = f;
}

void PipeLine::Run()
{
    while ((pipeState_ != PipeState::EXIT) && (pipeState_ != PipeState::EXCEPTION)) {
        switch (pipeState_) {
            case PipeState::CHECK_ALL_DEVICE:
                pipeState_ = CheckAllDevice();
                break;
            case PipeState::CHECK_CUR_DEVICE:
                pipeState_ = CheckCurDevice();
                break;
            case PipeState::CHECK_CUR_BLOCK:
                pipeState_ = CheckCurBlock();
                break;
            case PipeState::CHECK_CUR_PIPE:
                pipeState_ = CheckCurPipe();
                break;
            case PipeState::PROCESS_EVENT:
                pipeState_ = Process();
                break;
            case PipeState::EXIT:
            case PipeState::EXCEPTION:
            default:
                pipeState_ = PipeState::EXCEPTION;
                break;
        }
    }
}

PipeState PipeLine::CheckAllDevice()
{
    return (events_.IsEmpty()) ? PipeState::EXIT : PipeState::CHECK_CUR_DEVICE;
}

PipeState PipeLine::CheckCurDevice()
{
    if (!events_.IsNeedSwitchNextDevice()) {
        return PipeState::CHECK_CUR_BLOCK;
    }
    events_.CheckCurDeviceStuck();
    if (events_.IsAllDeviceStuck()) {
        SAN_ERROR_LOG("The pipe line is in the infinite loop!");
        events_.PrintStuckSerialNo();
        return PipeState::EXCEPTION;
    }
    events_.SwitchToNextDevice();
    return PipeState::CHECK_ALL_DEVICE;
}

PipeState PipeLine::CheckCurBlock()
{
    if (!events_.IsNeedSwitchNextBlock()) {
        return PipeState::CHECK_CUR_PIPE;
    }
    events_.SwitchToNextBlock();
    return PipeState::CHECK_CUR_DEVICE;
}

PipeState PipeLine::CheckCurPipe()
{
    if (events_.IsCurQueEmpty()) {
        events_.SwitchToNextPipe();
        return PipeState::CHECK_CUR_BLOCK;
    }
    return PipeState::PROCESS_EVENT;
}

PipeState PipeLine::Process()
{
    // 引用绑定，避免每个事件都整块拷贝 SanEvent（记录多时是热点）；Pop 前该引用有效
    const SanEvent &event = events_.Front();
    if (!func_) {
        return PipeState::EXCEPTION;
    }
    const auto result = func_(event);
    if (result == ReturnType::PROCESS_PARTIAL) {
        events_.UpdateProgressCount();
    }
    if (result == ReturnType::PROCESS_OK) {
        events_.Pop();
        return PipeState::CHECK_CUR_PIPE;
    } else {
        events_.SwitchToNextPipe();
        return PipeState::CHECK_CUR_BLOCK;
    }
}
}
