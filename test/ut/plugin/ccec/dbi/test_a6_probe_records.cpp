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

#include <cstring>
#include <gtest/gtest.h>

#define BUILD_DYNAMIC_PROBE
#define __NPU_ARCH__ 9201
#include "../data_process.h"
#include "plugin/record_calc_instructions.h"
#include "plugin/record_move_instructions.h"
#include "plugin/addr_process.h"
#include "plugin/record_mstx_instructions.h"

// Compile the actual probe bodies with local names; the UT binary also links the A5 probes.
#undef SANITIZER_REPORT
#define SANITIZER_REPORT(name, ...) void name(EXTRA_PARAMS_DEC, __VA_ARGS__)
namespace {
#include "plugin/ccec/dbi/probes/cube_instructions.cpp"
#include "plugin/ccec/dbi/probes/load_store.cpp"
#undef SANITIZER_REPORT

template <typename Payload> void ReadOneRecord(const std::vector<uint8_t> &mem, RecordType expected, Payload &payload) {
    const auto *head = reinterpret_cast<const RecordBlockHead *>(mem.data() + sizeof(RecordGlobalHead));
    ASSERT_EQ(head->recordWriteCount, 1U);
    ASSERT_EQ(head->writeOffset, sizeof(RecordType) + sizeof(Payload));
    const auto *bytes = reinterpret_cast<const uint8_t *>(head + 1);
    RecordType actual{};
    std::memcpy(&actual, bytes, sizeof(actual));
    ASSERT_EQ(actual, expected);
    std::memcpy(&payload, bytes + sizeof(actual), sizeof(payload));
}

TEST(A6ProbeRecords, mixed_mad_records_preserve_addresses_types_and_fractal_counts) {
    using Type = DetailedDataType;
    struct Case {
        decltype(&mad_s8s4_c310) probe;
        Type a, b;
        unsigned aBlocks, bBlocks;
    };
    const Case cases[] = {
        {mad_s8s4_c310, Type::S8, Type::S4, 16, 8},
        {mad_f16s4_c310, Type::F16, Type::S4, 32, 8},
        {mad_f16s8_c310, Type::F16, Type::S8, 32, 16},
        {mad_f16e4m3_c310, Type::F16, Type::E4M3, 32, 16},
        {mad_bf16s4_c310, Type::BF16, Type::S4, 32, 8},
        {mad_bf16s8_c310, Type::BF16, Type::S8, 32, 16},
        {mad_bf16e4m3_c310, Type::BF16, Type::E4M3, 32, 16},
    };
    constexpr uint64_t config = 64ULL | (128ULL << 12) | (64ULL << 24); // m=64, k=128, n=64
    for (const auto &entry : cases) {
        SCOPED_TRACE(::testing::Message() << "src types: " << int(entry.a) << ", " << int(entry.b));
        auto mem = CreateMemInfo();
        entry.probe(mem.data(), 0x80, 0, reinterpret_cast<void *>(0x2000), reinterpret_cast<void *>(0x4000),
            reinterpret_cast<void *>(0x6000), config);
        MmadA5Record record{};
        ASSERT_NO_FATAL_FAILURE(ReadOneRecord(mem, RecordType::MMAD_A5, record));
        EXPECT_EQ(record.location.pc, 0x80U);
        EXPECT_EQ(record.dst, 0x2000U);
        EXPECT_EQ(record.src0, 0x4000U);
        EXPECT_EQ(record.src1, 0x6000U);
        EXPECT_EQ(record.src0Dtype, entry.a);
        EXPECT_EQ(record.src1Dtype, entry.b);
        EXPECT_EQ(record.src0BlockNum, entry.aBlocks);
        EXPECT_EQ(record.src1BlockNum, entry.bBlocks);
        EXPECT_EQ(record.dstBlockNum, 16U);
    }
}

TEST(A6ProbeRecords, scalar_red_records_preserve_type_and_access_width) {
    using Type = DetailedDataType;
    struct Case {
        decltype(&scalar_red_u32) probe;
        Type type;
        unsigned bytes;
    };
    const Case cases[] = {{scalar_red_u32, Type::U32, 4}, {scalar_red_s32, Type::S32, 4},
        {scalar_red_f16, Type::F16, 2}, {scalar_red_bf16, Type::BF16, 2}, {scalar_red_f32, Type::FLOAT, 4}};
    for (const auto &entry : cases) {
        SCOPED_TRACE(static_cast<unsigned>(entry.type));
        auto mem = CreateMemInfo();
        entry.probe(mem.data(), 0x80, 0, 0x4000);
        RedRecord record{};
        ASSERT_NO_FATAL_FAILURE(ReadOneRecord(mem, RecordType::SCALAR_RED, record));
        EXPECT_EQ(record.location.pc, 0x80U);
        EXPECT_EQ(record.addr, 0x4000U);
        EXPECT_EQ(record.detailedDataType, entry.type);
        EXPECT_EQ(record.size, entry.bytes);
    }
}
} // namespace
