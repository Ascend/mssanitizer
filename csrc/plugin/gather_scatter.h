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

#ifndef PLUGIN_GATHER_SCATTER_H
#define PLUGIN_GATHER_SCATTER_H

#include "plugin/utils.h"

namespace Sanitizer {

struct GatherScatterConfig {
    uint64_t offsetAddr;
    uint32_t burstLen;
    uint32_t ubStride;
    uint32_t offsetNum;
    uint8_t offsetBytes;
};

AICORE_FUNC_HEAD GatherScatterConfig DecodeGatherScatterConfig(uint64_t xm, uint64_t xt) {
    GatherScatterConfig config{};
    config.offsetAddr = GetUintFromConf<52, 32>(xm);
    config.offsetBytes = GetUintFromConf<4>(xm) ? 8 : 4;
    config.burstLen = GetUintFromConf<20, 0>(xt);
    config.ubStride = GetUintFromConf<41, 21>(xt);
    config.offsetNum = GetUintFromConf<62, 42>(xt);
    return config;
}

} // namespace Sanitizer

#endif // PLUGIN_GATHER_SCATTER_H
