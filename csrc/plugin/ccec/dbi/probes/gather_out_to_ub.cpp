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

#include "plugin/gather_scatter.h"
#include "plugin/recorder.h"
#include "plugin/addr_process.h"

using namespace Sanitizer;

namespace {
template <RecordType headerType, RecordType elementType, uint8_t dataBytes>
AICORE_FUNC_HEAD void RecordGatherScatter(EXTRA_PARAMS_DEC, uint64_t xd, uint64_t xn, uint64_t xm, uint64_t xt) {
    if (InvalidMemInfo(memInfo)) {
        return;
    }
#if defined(__CCE_IS_AICORE__) && __CCE_IS_AICORE__ == 1 && defined(__NPU_ARCH__) && __NPU_ARCH__ == 9201 && \
    defined(__DAV_VEC__)
    const auto blockIdx = GetBlockIdx();
    if (!IsTargetBlock(memInfo, blockIdx)) {
        return;
    }
    auto config = DecodeGatherScatterConfig(xm, xt);
    constexpr uint64_t ubSize = 384ULL * 1024;
    uint64_t available = config.offsetAddr < ubSize ? ubSize - config.offsetAddr : 0;
    uint64_t sampled = config.offsetAddr % config.offsetBytes == 0 ? available / config.offsetBytes : 0;
    if (sampled > config.offsetNum) {
        sampled = config.offsetNum;
    }
    GatherScatterRecord record{};
    record.location.blockId = blockIdx;
    SET_RECORD_LOCATION(record);
    if constexpr (headerType == RecordType::GATHER_OUT_TO_UB_HEADER) {
        record.dst = xd;
        record.src = GmAddrSubOffset(memInfo, MemType::GM, xn);
    } else {
        record.dst = GmAddrSubOffset(memInfo, MemType::GM, xd);
        record.src = xn;
    }
    record.offsetAddr = config.offsetAddr;
    record.offsetBytes = config.offsetBytes;
    record.burstLen = config.burstLen;
    record.ubStride = config.ubStride;
    record.offsetNum = config.offsetNum;
    record.sampledNum = static_cast<uint32_t>(sampled);
    record.dataBytes = dataBytes;
    Recorder recorder(memInfo, record.location.blockId);
    recorder.DumpRecord<headerType>(record);
    for (uint32_t i = 0; i < sampled; ++i) {
        record.index = i;
        if (config.offsetBytes == 4) {
            auto offsets = reinterpret_cast<__ubuf__ int32_t *>(config.offsetAddr);
            record.offset = offsets[i];
        } else {
            auto offsets = reinterpret_cast<__ubuf__ int64_t *>(config.offsetAddr);
            record.offset = offsets[i];
        }
        recorder.DumpRecord<elementType>(record);
    }
#else
    (void)xd;
    (void)xn;
    (void)xm;
    (void)xt;
    (void)pc;
#endif
}
} // namespace

#define DEFINE_GATHER_PROBE(bits, bytes) \
    SANITIZER_REPORT(gather_out_to_ub_u##bits, uint64_t xd, uint64_t xn, uint64_t xm, uint64_t xt) { \
        RecordGatherScatter<RecordType::GATHER_OUT_TO_UB_HEADER, RecordType::GATHER_OUT_TO_UB_ELEMENT, bytes>( \
            EXTRA_PARAMS, xd, xn, xm, xt); \
    }

DEFINE_GATHER_PROBE(8, 1)
DEFINE_GATHER_PROBE(16, 2)
DEFINE_GATHER_PROBE(32, 4)
DEFINE_GATHER_PROBE(64, 8)

#undef DEFINE_GATHER_PROBE

#define DEFINE_SCATTER_PROBE(bits, bytes) \
    SANITIZER_REPORT(scatter_ub_to_out_u##bits, uint64_t xd, uint64_t xn, uint64_t xm, uint64_t xt) { \
        RecordGatherScatter<RecordType::SCATTER_UB_TO_OUT_HEADER, RecordType::SCATTER_UB_TO_OUT_ELEMENT, bytes>( \
            EXTRA_PARAMS, xd, xn, xm, xt); \
    }

DEFINE_SCATTER_PROBE(8, 1)
DEFINE_SCATTER_PROBE(16, 2)
DEFINE_SCATTER_PROBE(32, 4)
DEFINE_SCATTER_PROBE(64, 8)

#undef DEFINE_SCATTER_PROBE
