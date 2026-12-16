/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
 *
 * MindStudio is licensed under Mulan PSL v2.
 * You can use this software according to the terms and conditions of Mulan PSL v2.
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

#include "../data_process.h"

#define BUILD_DYNAMIC_PROBE
#define __NPU_ARCH__ 9201
#include "plugin/record_move_instructions.h"
#include "plugin/record_ctrl_instructions.h"
#include "plugin/record_calc_instructions.h"
#include "plugin/record_sync_instructions.h"

#undef SANITIZER_REPORT
#define SANITIZER_REPORT(func, ...) \
    static void __sanitizer_report_a6_##func(EXTRA_PARAMS_DEC, ## __VA_ARGS__)
#include "plugin/ccec/dbi/probes/dc_preload.cpp"
#include "plugin/ccec/dbi/probes/load_store.cpp"
#include "plugin/ccec/dbi/probes/vector_instructions.cpp"
#include "plugin/ccec/dbi/probes/registers_instructions.cpp"
#undef SANITIZER_REPORT

using namespace Sanitizer;

namespace {

TEST(DbiA6Instructions, dc_preload_and_preloadi_expect_64b_aligned_addr_and_cacheline_num)
{
    uint64_t addr = 0;
    SetConfByUint<48, 25>(addr, 1);
    addr |= 0x2BULL; // 非 64B 对齐地址，期望截断低 6 位至 64B 边界
    uint64_t expectedAligned = addr & ~0x3FULL;

    auto check = [&](auto &&fn, uint8_t expectedCacheLineNum) {
        std::vector<uint8_t> memInfo = CreateMemInfo();
        fn(memInfo.data());
        const uint8_t *ptr = memInfo.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
        ASSERT_EQ(*reinterpret_cast<const RecordType *>(ptr), RecordType::DC_PRELOAD);
        const auto *rec = reinterpret_cast<const DcPreloadRecord *>(ptr + sizeof(RecordType));
        EXPECT_EQ(rec->addr, expectedAligned);
        EXPECT_EQ(rec->offset, 0);
        EXPECT_EQ(rec->cacheLineNum, expectedCacheLineNum);
        EXPECT_EQ(rec->space, AddressSpace::GM);
    };

    auto *gmAddr = reinterpret_cast<__gm__ uint64_t *>(addr);
    // 高位非零（0x105），低 6 位为 5 -> 5 + 1 = 6 条 cacheline
    check([&](uint8_t *m) { __sanitizer_report_a6_dc_preload(m, 0, 0, gmAddr, 0x105); }, 6U);
    // imm6 = 0 / 63 -> 1 / 64 条 cacheline
    check([&](uint8_t *m) { __sanitizer_report_a6_dc_preloadi(m, 0, 0, gmAddr, 0); }, 1U);
    check([&](uint8_t *m) { __sanitizer_report_a6_dc_preloadi(m, 0, 0, gmAddr, 63); }, 64U);
}

TEST(DbiA6Instructions, scalar_atom_and_red_variants_expect_correct_records)
{
    uint64_t addr = 0x1000ULL;
    auto check = [&](auto &&fn, RecordType expectedType, DetailedDataType expectedDtype, uint64_t expectedSize) {
        std::vector<uint8_t> memInfo = CreateMemInfo();
        fn(memInfo.data());
        const uint8_t *ptr = memInfo.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
        ASSERT_EQ(*reinterpret_cast<const RecordType *>(ptr), expectedType);
        const auto *rec = reinterpret_cast<const RedRecord *>(ptr + sizeof(RecordType));
        EXPECT_EQ(rec->addr, addr);
        EXPECT_EQ(rec->size, expectedSize);
        EXPECT_EQ(rec->detailedDataType, expectedDtype);
    };

    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_atom_u32(m, 0, 0, addr); },
        RecordType::SCALAR_ATOM, DetailedDataType::U32, 4U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_atom_s32(m, 0, 0, addr); },
        RecordType::SCALAR_ATOM, DetailedDataType::S32, 4U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_atom_u64(m, 0, 0, addr); },
        RecordType::SCALAR_ATOM, DetailedDataType::U64, 8U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_atom_s64(m, 0, 0, addr); },
        RecordType::SCALAR_ATOM, DetailedDataType::S64, 8U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_red_u32(m, 0, 0, addr); },
        RecordType::SCALAR_RED, DetailedDataType::U32, 4U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_red_s32(m, 0, 0, addr); },
        RecordType::SCALAR_RED, DetailedDataType::S32, 4U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_red_f16(m, 0, 0, addr); },
        RecordType::SCALAR_RED, DetailedDataType::F16, 2U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_red_bf16(m, 0, 0, addr); },
        RecordType::SCALAR_RED, DetailedDataType::BF16, 2U);
    check([&](uint8_t *m) { __sanitizer_report_a6_scalar_red_f32(m, 0, 0, addr); },
        RecordType::SCALAR_RED, DetailedDataType::FLOAT, 4U);
}

TEST(DbiA6Instructions, vector_and_register_probes_expect_enabled_on_9201)
{
    auto checkType = [](auto &&fn, RecordType expectedType) {
        std::vector<uint8_t> memInfo = CreateMemInfo();
        fn(memInfo.data());
        const uint8_t *ptr = memInfo.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
        EXPECT_EQ(*reinterpret_cast<const RecordType *>(ptr), expectedType);
    };

    checkType([](uint8_t *m) {
        __sanitizer_report_a6_vtranspose(m, 0, 0, reinterpret_cast<__ubuf__ void *>(0x200),
            reinterpret_cast<__ubuf__ void *>(0x400));
    }, RecordType::UNARY_OP);
    checkType([](uint8_t *m) { __sanitizer_report_a6_scatter_vnchwconv_b16(m, 0, 0, 0, 1, 1); },
        RecordType::SCATTERVNCHWCONV_A5);
    checkType([](uint8_t *m) { __sanitizer_report_a6_set_ctrl(m, 0, 0, 1ULL << 6); }, RecordType::SET_ATOMIC);
}

} // namespace
