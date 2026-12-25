/* -------------------------------------------------------------------------
 * This file is part of the MindStudio project.
 * Copyright (c) 2026 Huawei Technologies Co.,Ltd.
 * ------------------------------------------------------------------------- */

#include <cstring>
#include <gtest/gtest.h>

#define BUILD_DYNAMIC_PROBE
#define __NPU_ARCH__ 9201
#define __DAV_VEC__
#include "../data_process.h"
#include "plugin/record_move_instructions.h"

#undef SANITIZER_REPORT
#define SANITIZER_REPORT(func, ...) static void __sanitizer_report_a6_hscb_##func(EXTRA_PARAMS_DEC, ##__VA_ARGS__)
#include "plugin/ccec/dbi/probes/load_store.cpp"
#undef SANITIZER_REPORT

using namespace Sanitizer;

TEST(DbiA6HscbLoadStore, records_ld_hscb_signed_byte_offsets_and_access_widths) {
    struct ProbeCase {
        decltype(&__sanitizer_report_a6_hscb_ld_hscb_b8) probe;
        DetailedDataType type;
        uint64_t bytes;
    };
    const ProbeCase probes[] = {
        {__sanitizer_report_a6_hscb_ld_hscb_b8, DetailedDataType::B8, 1},
        {__sanitizer_report_a6_hscb_ld_hscb_b16, DetailedDataType::B16, 2},
        {__sanitizer_report_a6_hscb_ld_hscb_b32, DetailedDataType::B32, 4},
        {__sanitizer_report_a6_hscb_ld_hscb_b64, DetailedDataType::B64, 8},
    };
    struct OffsetCase {
        int64_t imm;
        uint64_t expectedAddr;
    };
    const OffsetCase offsets[] = {
        {0, 0x1000}, {4, 0x1004}, {-4, 0x0ffc}, {0xffc, 0x0ffc}, {0x7ff, 0x17ff}, {0x800, 0x0800}};
    for (const auto &probe : probes) {
        for (const auto &offset : offsets) {
            SCOPED_TRACE(::testing::Message() << "bytes=" << probe.bytes << ", imm=" << offset.imm);
            auto memInfo = CreateMemInfo();
            probe.probe(memInfo.data(), 0, 0, 0x1000, offset.imm);
            const auto *head = reinterpret_cast<const RecordBlockHead *>(memInfo.data() + sizeof(RecordGlobalHead));
            ASSERT_EQ(head->recordWriteCount, 1U);
            const auto *bytes = reinterpret_cast<const uint8_t *>(head + 1);
            RecordType type{};
            std::memcpy(&type, bytes, sizeof(type));
            ASSERT_EQ(type, RecordType::LD_DEV);
            LoadStoreRecord record{};
            std::memcpy(&record, bytes + sizeof(type), sizeof(record));
            EXPECT_EQ(record.addr, offset.expectedAddr);
            EXPECT_EQ(record.size, probe.bytes);
            EXPECT_EQ(record.space, AddressSpace::GM);
            EXPECT_EQ(record.dataType, probe.type);
        }
    }
}

TEST(DbiA6HscbLoadStore, records_atom_and_red_hscb_address_and_width) {
    struct ProbeCase {
        decltype(&__sanitizer_report_a6_hscb_red_hscb_u16) probe;
        DetailedDataType type;
        uint64_t bytes;
        RecordType recordType = RecordType::SCALAR_RED;
    };
    const ProbeCase probes[] = {
        {__sanitizer_report_a6_hscb_red_hscb_u16, DetailedDataType::U16, 2},
        {__sanitizer_report_a6_hscb_red_hscb_s16, DetailedDataType::S16, 2},
        {__sanitizer_report_a6_hscb_red_hscb_u32, DetailedDataType::U32, 4},
        {__sanitizer_report_a6_hscb_red_hscb_s32, DetailedDataType::S32, 4},
        {__sanitizer_report_a6_hscb_red_hscb_u64, DetailedDataType::U64, 8},
        {__sanitizer_report_a6_hscb_red_hscb_s64, DetailedDataType::S64, 8},
        {__sanitizer_report_a6_hscb_atom_hscb_u32, DetailedDataType::U32, 4, RecordType::SCALAR_ATOM},
        {__sanitizer_report_a6_hscb_atom_hscb_s32, DetailedDataType::S32, 4, RecordType::SCALAR_ATOM},
        {__sanitizer_report_a6_hscb_atom_hscb_u64, DetailedDataType::U64, 8, RecordType::SCALAR_ATOM},
        {__sanitizer_report_a6_hscb_atom_hscb_s64, DetailedDataType::S64, 8, RecordType::SCALAR_ATOM},
    };
    for (const auto &probe : probes) {
        SCOPED_TRACE(static_cast<unsigned>(probe.type));
        auto memInfo = CreateMemInfo();
        constexpr uint64_t addr = 0x4000;
        probe.probe(memInfo.data(), 0, 0, 1, addr);
        const auto *head = reinterpret_cast<const RecordBlockHead *>(memInfo.data() + sizeof(RecordGlobalHead));
        ASSERT_EQ(head->recordWriteCount, 1U);
        const auto *bytes = reinterpret_cast<const uint8_t *>(head + 1);
        RecordType type{};
        std::memcpy(&type, bytes, sizeof(type));
        ASSERT_EQ(type, probe.recordType);
        RedRecord record{};
        std::memcpy(&record, bytes + sizeof(type), sizeof(record));
        EXPECT_EQ(record.addr, addr);
        EXPECT_EQ(record.size, probe.bytes);
        EXPECT_EQ(record.detailedDataType, probe.type);
    }
}
