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

#include <sstream>
#include <gtest/gtest.h>

#include "core/framework/record_format.h"
#include "../data_process.h"

#define BUILD_DYNAMIC_PROBE
#define __NPU_ARCH__ 9201
#include "plugin/record_calc_instructions.h"

// 重命名桩函数为 TU 内部符号，避免与 test_cube_instructions.cpp 的 3101 实例冲突
#undef SANITIZER_REPORT
#define SANITIZER_REPORT(func, ...) \
    static void __sanitizer_report_a6_##func(EXTRA_PARAMS_DEC, ## __VA_ARGS__)
#include "plugin/ccec/dbi/probes/cube_instructions.cpp"
#undef SANITIZER_REPORT

namespace {

void VerifyMmadMxA6Record(const std::vector<uint8_t> &memInfo, DetailedDataType expectedSrc0,
    DetailedDataType expectedSrc1, uint16_t expectedSrc0Align, uint16_t expectedSrc1Align,
    uint16_t expectedSrc0Blocks, uint16_t expectedSrc1Blocks)
{
    const uint8_t *ptr = memInfo.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
    ASSERT_EQ(*reinterpret_cast<const RecordType *>(ptr), RecordType::MMAD_A5);
    const auto *rec = reinterpret_cast<const MmadA5Record *>(ptr + sizeof(RecordType));
    EXPECT_EQ(rec->src0, 0x2000ULL);
    EXPECT_EQ(rec->src1, 0x3000ULL);
    EXPECT_EQ(rec->src0Dtype, expectedSrc0);
    EXPECT_EQ(rec->src1Dtype, expectedSrc1);
    EXPECT_EQ(rec->src0AlignSize, expectedSrc0Align);
    EXPECT_EQ(rec->src1AlignSize, expectedSrc1Align);
    EXPECT_EQ(rec->src0BlockNum, expectedSrc0Blocks);
    EXPECT_EQ(rec->src1BlockNum, expectedSrc1Blocks);
    EXPECT_EQ(rec->dstBlockNum, 16U);
}

} // namespace

TEST(DbiCubeInstructionsA6, all_17_mad_mx_variants_expect_correct_records)
{
    uint64_t config{};
    SetConfByUint<11, 0>(config, 64);   // m = 64 -> 4 fractals
    SetConfByUint<23, 12>(config, 128); // k = 128 -> 4(8bit)/2(4bit)/8(16bit) fractals
    SetConfByUint<35, 24>(config, 64);  // n = 64 -> 4 fractals
    SetConfByUint<63, 63>(config, 1);
    // 高 32 位模拟 A6 MMAD_MX 打包在 Xn/Xm 中的 ScaleA/ScaleB 地址，低 32 位为 L0A/L0B 矩阵地址
    auto *packedA = reinterpret_cast<__ca__ void *>((0x400ULL << 32) | 0x2000ULL);
    auto *packedB = reinterpret_cast<__cb__ void *>((0x800ULL << 32) | 0x3000ULL);

    auto run = [&](auto &&func, DetailedDataType d0, DetailedDataType d1, uint16_t align0, uint16_t align1,
                   uint16_t b0, uint16_t b1) {
        std::vector<uint8_t> memInfo = CreateMemInfo();
        func(memInfo.data());
        VerifyMmadMxA6Record(memInfo, d0, d1, align0, align1, b0, b1);
    };

    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e1m2_e1m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E1M2, DetailedDataType::E1M2, 512U, 512U, 8U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e1m2_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E1M2, DetailedDataType::E2M1, 512U, 512U, 8U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e2m1_e1m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E2M1, DetailedDataType::E1M2, 512U, 512U, 8U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e2m1_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E2M1, DetailedDataType::E2M1, 512U, 512U, 8U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e4m3_e4m3(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E4M3, DetailedDataType::E4M3, 1024U, 1024U, 16U, 16U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e4m3_e5m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E4M3, DetailedDataType::E5M2, 1024U, 1024U, 16U, 16U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e5m2_e4m3(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E5M2, DetailedDataType::E4M3, 1024U, 1024U, 16U, 16U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e5m2_e5m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E5M2, DetailedDataType::E5M2, 1024U, 1024U, 16U, 16U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e4m3_e1m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E4M3, DetailedDataType::E1M2, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e4m3_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E4M3, DetailedDataType::E2M1, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e5m2_e1m2(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E5M2, DetailedDataType::E1M2, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e5m2_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E5M2, DetailedDataType::E2M1, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_hif4_hif4(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::HIF4, DetailedDataType::HIF4, 512U, 512U, 8U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e4m3_hif4(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E4M3, DetailedDataType::HIF4, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_e5m2_hif4(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::E5M2, DetailedDataType::HIF4, 1024U, 512U, 16U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_f16_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::F16, DetailedDataType::E2M1, 512U, 512U, 32U, 8U);
    run([&](uint8_t *m) { __sanitizer_report_a6_mad_mx_bf16_e2m1(m, 0x10, 0, nullptr, packedA, packedB, config); },
        DetailedDataType::BF16, DetailedDataType::E2M1, 512U, 512U, 32U, 8U);
}

TEST(DbiCubeInstructionsA6, hif4_format_and_data_bits_expect_correct)
{
    EXPECT_EQ(GetDataBits(DetailedDataType::HIF4), 4UL);
    EXPECT_EQ(GetAlignSizeByDataType(DetailedDataType::HIF4), 1U);
    std::ostringstream oss;
    oss << DetailedDataType::HIF4;
    EXPECT_EQ(oss.str(), "HIF4");
}
