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


#pragma once

#include <cstdint>
#include <memory>

#include "record_defs.h"
#include "runtime_context.h"

namespace Sanitizer {

class KernelBlock {
public:
    static std::unique_ptr<KernelBlock> CreateKernelBlock(uint8_t const *memInfo, uint64_t memSize, uint32_t blockIdx);
    void PrintCacheSizeLog(uint64_t totalSize);
    void PrintCacheSizeLogIfNeeded(bool isTargetBlock = true);
    bool NextSimd(KernelRecord &kernelRecord);
    void ParseSimtErrorRecord(std::vector<KernelRecord> &kernelRecords);
    bool ParseSimtEntryRecord(std::vector<KernelRecord> &kernelRecords);
    RecordBlockHead GetRecordBlockHead() const { return simdRecordHead_; }
    bool SupportSimt() const { return recordGlobalHead_.supportSimt; }
    uint64_t GetTotalBlockDim() const;
    uint64_t GetRecordNum() const { return simdRecordHead_.recordWriteCount; }
    bool HasRecordLoss() const { return extendCacheSize_ != 0U; }

    static void ResetAll()
    {
        *RuntimeContext::Instance().kernelDecodeState_ = KernelDecodeState{};
    }

private:
    bool ParseSimdRecord(uint8_t const *record, KernelRecord &kernelRecord);
    std::vector<uint8_t> AllocMemory(size_t size) const;

    void CacheDynamicRecord(uint8_t *startPtr, size_t recordCount, KernelRecord &kernelRecord, uint32_t offset = 0) const;

    RecordGlobalHead recordGlobalHead_ {};
    RecordBlockHead simdRecordHead_ {};
    SimtRecordBlockHead const *simtRecordHead_ {nullptr};
    SimtEntryBlockHead const *simtEntryHead_ {nullptr};
    uint8_t const *simtEntryEnd_ {nullptr};
    uint8_t const *simdRecords_ {nullptr};
    uint8_t const *simtRecords_ {nullptr};
    uint64_t simdOffset_ {};
    uint64_t simtOffset_ {};
    uint64_t recordIdx_ {};
    uint64_t extendCacheSize_{};                       // 溢出的cacheSize
    uint64_t extendRecordCount_{};                     // 溢出的记录数量
    uint32_t blockIdx_{};
};

} // namespace Sanitizer
