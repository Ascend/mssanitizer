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

#include <gtest/gtest.h>
#include "ccec_defs.h"
#include "plugin/gather_scatter.h"

using namespace Sanitizer;

TEST(GatherScatterConfig, DecodesIndependentFields) {
    const uint64_t xm = (0x12345ULL << 32) | (1ULL << 4) | (1ULL << 5) | (0xFULL << 60);
    const uint64_t xt = 123ULL | (456ULL << 21) | (789ULL << 42) | (1ULL << 63);
    auto config = DecodeGatherScatterConfig(xm, xt);
    EXPECT_EQ(config.offsetAddr, 0x12345U);
    EXPECT_EQ(config.offsetBytes, 8U);
    EXPECT_EQ(config.burstLen, 123U);
    EXPECT_EQ(config.ubStride, 456U);
    EXPECT_EQ(config.offsetNum, 789U);
}

TEST(GatherScatterConfig, DecodesFieldBoundariesAndIgnoresReservedBits) {
    const uint64_t xm = (0x1FFFFFULL << 32) | (0x7FULL << 53) | 0xFULL;
    const uint64_t xt = (1ULL << 63) | 0x7FFFFFFFFFFFFFFFULL;
    auto config = DecodeGatherScatterConfig(xm, xt);
    EXPECT_EQ(config.offsetAddr, 0x1FFFFFU);
    EXPECT_EQ(config.offsetBytes, 4U);
    EXPECT_EQ(config.burstLen, 0x1FFFFFU);
    EXPECT_EQ(config.ubStride, 0x1FFFFFU);
    EXPECT_EQ(config.offsetNum, 0x1FFFFFU);
}
