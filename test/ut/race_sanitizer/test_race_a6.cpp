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

#include "core/framework/checker.h"
#include "core/framework/cross_core_sync_info_container.h"
#include "core/framework/kernel_block.h"
#include "core/framework/pipeline_replayer.h"
#include "core/framework/platform_config.h"
#include "core/framework/record_parse.h"
#include "core/framework/runtime_context.h"
#define private public
#include "alg_framework/cross_core_race_alg_impl.h"
#include "alg_framework/single_pipe_race_alg_impl.h"
#include "race_sanitizer.h"
#undef private

namespace {
using namespace Sanitizer;

VectorTime MakeUniformVt(uint32_t v)
{
    if (v <= 1U) {
        return VectorTime{};
    }
    return VectorTime::FromFull(DenseVectorTime(66U, v));
}

SanEvent MakeUbMemEvent(BlockType blockType, uint16_t coreId, PipeType pipe, AccessType opType, uint64_t serialNo)
{
    SanEvent event{};
    event.serialNo = serialNo;
    event.type = EventType::MEM_EVENT;
    event.pipe = pipe;
    event.loc.blockType = blockType;
    event.loc.coreId = coreId;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.opType = opType;
    event.eventInfo.memInfo.vectorMask = {~0ULL, ~0ULL};
    event.eventInfo.memInfo.maskMode = MaskMode::MASK_NORM;
    event.eventInfo.memInfo.dataBits = 8U;
    event.eventInfo.memInfo.addr = 0x100;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 32U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    if (blockType == BlockType::AICUBE) {
        event.eventInfo.memInfo.hasDstCoreId = true;
        event.eventInfo.memInfo.dstCoreId = coreId;
        event.eventInfo.memInfo.dstBlockType = BlockType::AIVEC;
    }
    return event;
}

SanEvent MakeKernelFinishEvent()
{
    SanEvent event{};
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    return event;
}

class DeviceSummaryGuard {
public:
    explicit DeviceSummaryGuard(DeviceType device)
        : prevDevice_(RuntimeContext::Instance().deviceSummary_.device)
    {
        RuntimeContext::Instance().deviceSummary_.device = device;
    }
    ~DeviceSummaryGuard()
    {
        RuntimeContext::Instance().deviceSummary_.device = prevDevice_;
    }

private:
    DeviceType prevDevice_;
};

TEST(RaceSanitizerA6, block_index_mapping_1to1_vs_1to2)
{
    SanEvent aiv0{};
    aiv0.loc.blockType = BlockType::AIVEC;
    aiv0.loc.coreId = 0U;
    SanEvent aiv1{};
    aiv1.loc.blockType = BlockType::AIVEC;
    aiv1.loc.coreId = 1U;
    SanEvent aic0{};
    aic0.loc.blockType = BlockType::AICUBE;
    aic0.loc.coreId = 0U;
    SanEvent aic1{};
    aic1.loc.blockType = BlockType::AICUBE;
    aic1.loc.coreId = 1U;

    // A6 原生 1:1 -> [AIV0(0), AIC0(1), AIV1(2), AIC1(3)]
    EXPECT_EQ(GetEventExpandBlockIndex(aiv0, DeviceType::ASCEND_960_DEFAULT), 0U);
    EXPECT_EQ(GetEventExpandBlockIndex(aic0, DeviceType::ASCEND_960_DEFAULT), 1U);
    EXPECT_EQ(GetEventExpandBlockIndex(aiv1, DeviceType::ASCEND_960_DEFAULT), 2U);
    EXPECT_EQ(GetEventExpandBlockIndex(aic1, DeviceType::ASCEND_960_DEFAULT), 3U);
    EXPECT_EQ(GetEventBlockIndex(aic1, KernelType::MIX, DeviceType::ASCEND_960_DEFAULT), 3U);

    // A5 1:2 -> [AIV0(0), AIV1(1), AIC0(2), AIV2(3), AIV3(4), AIC1(5)]
    EXPECT_EQ(GetEventExpandBlockIndex(aiv0, DeviceType::ASCEND_950_DEFAULT), 0U);
    EXPECT_EQ(GetEventExpandBlockIndex(aiv1, DeviceType::ASCEND_950_DEFAULT), 1U);
    EXPECT_EQ(GetEventExpandBlockIndex(aic0, DeviceType::ASCEND_950_DEFAULT), 2U);
    EXPECT_EQ(GetEventExpandBlockIndex(aic1, DeviceType::ASCEND_950_DEFAULT), 5U);
}

TEST(RaceSanitizerA6, cross_core_sync_mode0_mode1_mode2_a6)
{
    CrossCoreSyncInfoContainer syncContainer;
    syncContainer.Init(4U, KernelType::MIX, DeviceType::ASCEND_960_DEFAULT);
    VectorTime vt;

    // Mode0: 2 个 AIV (idx 0, 2) 到齐后均收到同步
    syncContainer.SetBlockSyncInfo(0, FftsSyncMode::MODE0, 0, MakeUniformVt(2), 1);
    EXPECT_FALSE(syncContainer.GetBlockSyncInfo(0, 0, vt));
    syncContainer.SetBlockSyncInfo(0, FftsSyncMode::MODE0, 2, MakeUniformVt(4), 1);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetBlockSyncInfo(0, 0, vt));
    EXPECT_EQ(vt.Get(0), 4U);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetBlockSyncInfo(0, 2, vt));
    EXPECT_EQ(vt.Get(0), 4U);

    // Mode0: 2 个 AIC (idx 1, 3) 到齐后均收到同步
    syncContainer.SetBlockSyncInfo(1, FftsSyncMode::MODE0, 1, MakeUniformVt(3), 1);
    syncContainer.SetBlockSyncInfo(1, FftsSyncMode::MODE0, 3, MakeUniformVt(5), 1);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetBlockSyncInfo(1, 1, vt));
    EXPECT_EQ(vt.Get(0), 5U);

    // Mode1: 1:1 硬件无对端 AIV，静默忽略且不越界
    syncContainer.SetBlockSyncInfo(2, FftsSyncMode::MODE1, 0, MakeUniformVt(6), 1);
    EXPECT_FALSE(syncContainer.GetBlockSyncInfo(2, 0, vt));

    // Mode2: 相邻 2 槽 [AIV, AIC] 直接配对，不跨组
    syncContainer.SetBlockSyncInfo(3, FftsSyncMode::MODE2, 0, MakeUniformVt(7), 1);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetBlockSyncInfo(3, 1, vt));
    EXPECT_EQ(vt.Get(0), 7U);
    EXPECT_FALSE(syncContainer.GetBlockSyncInfo(3, 3, vt));

    syncContainer.SetBlockSyncInfo(4, FftsSyncMode::MODE2, 3, MakeUniformVt(8), 1);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetBlockSyncInfo(4, 2, vt));
    EXPECT_EQ(vt.Get(0), 8U);
    EXPECT_FALSE(syncContainer.GetBlockSyncInfo(4, 0, vt));
}

TEST(RaceSanitizerA6, cross_core_sync_mode4_a6_pairing_and_flag_truncation)
{
    CrossCoreSyncInfoContainer syncContainer;
    syncContainer.Init(4U, KernelType::MIX, DeviceType::ASCEND_960_DEFAULT);
    LocInfo loc{};
    loc.coreId = 0U;
    loc.blockType = BlockType::AICUBE;

    // 正常 0~15 配对：AIV0(0) <-> AIC0(1)
    syncContainer.SetBlockSyncInfo(3, FftsSyncMode::MODE4, 0, MakeUniformVt(4), 1, loc, 10);
    VectorTime vt;
    EXPECT_TRUE(syncContainer.GetIntraBlockSyncInfo(3, 1, vt));
    EXPECT_EQ(vt.Get(0), 4U);
    EXPECT_TRUE(syncContainer.GetFlagIdWarnInfo().empty());

    // A6 上 AIC/AIV 使用 >= 16 的 syncId 均触发告警并按低 4 bit 截断
    syncContainer.SetBlockSyncInfo(18, FftsSyncMode::MODE4, 1, MakeUniformVt(9), 1, loc, 11);
    ASSERT_EQ(syncContainer.GetFlagIdWarnInfo().size(), 1U);
    EXPECT_EQ(syncContainer.GetFlagIdWarnInfo()[0].flagId, 18U);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetIntraBlockSyncInfo(2, 0, vt));
    EXPECT_EQ(vt.Get(0), 9U);

    syncContainer.SetBlockSyncInfo(19, FftsSyncMode::MODE4, 2, MakeUniformVt(10), 1, loc, 12);
    ASSERT_EQ(syncContainer.GetFlagIdWarnInfo().size(), 2U);
    vt = MakeUniformVt(0);
    EXPECT_TRUE(syncContainer.GetIntraBlockSyncInfo(19, 3, vt));
    EXPECT_EQ(vt.Get(0), 10U);
}

TEST(RaceSanitizerA6, cross_core_race_ub_same_group_and_isolation_a6)
{
    // 同组 AIC1 写 UB 与 AIV1 读 UB 无同步 -> 检出 1 条跨核 UB 竞争
    {
        CrossCoreRaceAlgImpl alg(KernelType::MIX, DeviceType::ASCEND_960_DEFAULT, 2U);
        alg.Do(MakeUbMemEvent(BlockType::AICUBE, 1U, PipeType::PIPE_FIX, AccessType::WRITE, 1U));
        alg.Do(MakeUbMemEvent(BlockType::AIVEC, 1U, PipeType::PIPE_V, AccessType::READ, 2U));
        alg.Do(MakeKernelFinishEvent());
        alg.WaitFinished();
        EXPECT_EQ(alg.GetRaceCount(), 1U);
    }

    // 跨组 AIC1 写 UB 与 AIV0 读 UB -> 物理 UB 隔离，无竞争
    {
        CrossCoreRaceAlgImpl alg(KernelType::MIX, DeviceType::ASCEND_960_DEFAULT, 2U);
        alg.Do(MakeUbMemEvent(BlockType::AICUBE, 1U, PipeType::PIPE_FIX, AccessType::WRITE, 1U));
        alg.Do(MakeUbMemEvent(BlockType::AIVEC, 0U, PipeType::PIPE_V, AccessType::READ, 2U));
        alg.Do(MakeKernelFinishEvent());
        alg.WaitFinished();
        EXPECT_EQ(alg.GetRaceCount(), 0U);
    }

    // 同组 AIC1 写 UB 后经 Mode2 同步，AIV1 再读 UB -> 无竞争
    {
        CrossCoreRaceAlgImpl alg(KernelType::MIX, DeviceType::ASCEND_960_DEFAULT, 2U);
        alg.Do(MakeUbMemEvent(BlockType::AICUBE, 1U, PipeType::PIPE_FIX, AccessType::WRITE, 1U));

        SanEvent setEvent{};
        setEvent.serialNo = 2U;
        setEvent.type = EventType::CROSS_CORE_SYNC_EVENT;
        setEvent.pipe = PipeType::PIPE_FIX;
        setEvent.loc.blockType = BlockType::AICUBE;
        setEvent.loc.coreId = 1U;
        setEvent.eventInfo.fftsSyncInfo.opType = SyncType::FFTS_SYNC;
        setEvent.eventInfo.fftsSyncInfo.dstPipe = PipeType::PIPE_FIX;
        setEvent.eventInfo.fftsSyncInfo.mode = static_cast<uint8_t>(FftsSyncMode::MODE2);
        setEvent.eventInfo.fftsSyncInfo.flagId = 1U;
        setEvent.eventInfo.fftsSyncInfo.vecSubBlockDim = 1U;
        alg.Do(setEvent);

        SanEvent waitEvent{};
        waitEvent.serialNo = 3U;
        waitEvent.type = EventType::CROSS_CORE_SYNC_EVENT;
        waitEvent.pipe = PipeType::PIPE_V;
        waitEvent.loc.blockType = BlockType::AIVEC;
        waitEvent.loc.coreId = 1U;
        waitEvent.eventInfo.fftsSyncInfo.opType = SyncType::WAIT_FLAG_DEV;
        waitEvent.eventInfo.fftsSyncInfo.dstPipe = PipeType::PIPE_V;
        waitEvent.eventInfo.fftsSyncInfo.flagId = 1U;
        waitEvent.eventInfo.fftsSyncInfo.vecSubBlockDim = 1U;
        alg.Do(waitEvent);

        alg.Do(MakeUbMemEvent(BlockType::AIVEC, 1U, PipeType::PIPE_V, AccessType::READ, 4U));
        alg.Do(MakeKernelFinishEvent());
        alg.WaitFinished();
        EXPECT_EQ(alg.GetRaceCount(), 0U);
    }
}

TEST(RaceSanitizerA6, single_pipe_race_exempts_pipe_v_on_a6)
{
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_960_DEFAULT, 1U);
    // PIPE_V 连续写读无 barrier -> A6 硬件免除单流水竞争
    alg.Do(MakeUbMemEvent(BlockType::AIVEC, 0U, PipeType::PIPE_V, AccessType::WRITE, 1U));
    alg.Do(MakeUbMemEvent(BlockType::AIVEC, 0U, PipeType::PIPE_V, AccessType::READ, 2U));
    // 对照：PIPE_MTE2 连续写读无 barrier -> 正常检出 1 条单流水竞争
    alg.Do(MakeUbMemEvent(BlockType::AIVEC, 0U, PipeType::PIPE_MTE2, AccessType::WRITE, 3U));
    alg.Do(MakeUbMemEvent(BlockType::AIVEC, 0U, PipeType::PIPE_MTE2, AccessType::READ, 4U));
    alg.Do(MakeKernelFinishEvent());
    alg.WaitFinished();
    EXPECT_EQ(alg.GetRaceCount(), 1U);
}

TEST(RaceSanitizerA6, dcci_effect_uses_64b_cacheline_on_a6)
{
    RaceSanitizer san;
    DeviceInfoSummary dev{};
    dev.device = DeviceType::ASCEND_960_DEFAULT;
    Config cfg{};
    san.SetDeviceInfo(dev, cfg);

    SanEvent event{};
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.eventInfo.memInfo.memType = MemType::GM;
    event.eventInfo.memInfo.addr = 0x1000;

    DcciRecord dcci{};
    dcci.type = DcciDstType::CACHE_LINE_OUT;
    dcci.space = AddressSpace::GM;
    dcci.entire = DcciEntireType::SINGLE_CACHE_LINE;
    dcci.addr = 0x1030;
    EXPECT_TRUE(san.DoesDcciHaveEffect(event, dcci));
    dcci.addr = 0x1040;
    EXPECT_FALSE(san.DoesDcciHaveEffect(event, dcci));
}

TEST(RaceSanitizerA6, record_parse_1to1_dst_core_and_sync_all_on_a6)
{
    DeviceSummaryGuard guard(DeviceType::ASCEND_960_DEFAULT);

    // FIX_L0C_TO_UB：A6 1:1 下不再乘 2，也不做双 AIV 拆分
    {
        SanitizerRecord sr{};
        sr.version = RecordVersion::KERNEL_RECORD;
        auto &kr = sr.payload.kernelRecord;
        kr.recordType = RecordType::FIX_L0C_TO_UB;
        kr.blockType = BlockType::AICUBE;
        auto &fp = kr.payload.movFpRecord;
        fp.location.blockId = 2U;
        fp.isC310 = true;
        fp.dst = 0x100;
        fp.src = 0x0;
        fp.dstStride = 80;
        fp.srcStride = 64;
        fp.nSize = 48;
        fp.mSize = 24;
        fp.quantPreBits = 32;
        fp.dualDstMode = 1;
        fp.subVecBlockId = 1;

        std::vector<SanEvent> events;
        RecordParse::Parse(sr, events);
        ASSERT_EQ(events.size(), 2U);
        EXPECT_TRUE(events[1].eventInfo.memInfo.hasDstCoreId);
        EXPECT_EQ(events[1].eventInfo.memInfo.dstCoreId, 2U);
        EXPECT_EQ(events[1].eventInfo.memInfo.dstBlockType, BlockType::AIVEC);
        // A6 1:1 下不应受 dualDstMode 影响而将 blockNum/repeatTimes 减半
        EXPECT_EQ(events[1].eventInfo.memInfo.blockNum, 24U * 16U);
        EXPECT_EQ(events[1].eventInfo.memInfo.repeatTimes, 3U);
    }

    // FIX_L0C_TO_UB（enNZ2ND 模式）：dualDstMode=1/2 在 A6 1:1 下同样不减半
    {
        for (uint8_t dualMode : {1U, 2U}) {
            SanitizerRecord sr{};
            sr.version = RecordVersion::KERNEL_RECORD;
            auto &kr = sr.payload.kernelRecord;
            kr.recordType = RecordType::FIX_L0C_TO_UB;
            kr.blockType = BlockType::AICUBE;
            auto &fp = kr.payload.movFpRecord;
            fp.location.blockId = 1U;
            fp.isC310 = true;
            fp.enNZ2ND = true;
            fp.ndNum = 1U;
            fp.dst = 0x100;
            fp.src = 0x0;
            fp.dstStride = 64;
            fp.srcStride = 64;
            fp.nSize = 48;
            fp.mSize = 24;
            fp.quantPreBits = 32;
            fp.dualDstMode = dualMode;

            std::vector<SanEvent> events;
            RecordParse::Parse(sr, events);
            ASSERT_EQ(events.size(), 2U);
            EXPECT_EQ(events[1].eventInfo.memInfo.dstCoreId, 1U);
            EXPECT_EQ(events[1].eventInfo.memInfo.blockNum, 48U);
            EXPECT_EQ(events[1].eventInfo.memInfo.repeatTimes, 24U);
        }
    }

    // MOV_L1_TO_UB：A6 1:1 下 dstCoreId 直接等于 AIC blockId
    {
        SanitizerRecord sr{};
        sr.version = RecordVersion::KERNEL_RECORD;
        auto &kr = sr.payload.kernelRecord;
        kr.recordType = RecordType::MOV_L1_TO_UB;
        kr.blockType = BlockType::AICUBE;
        auto &rec = kr.payload.movL1UbRecord;
        rec.location.blockId = 2U;
        rec.srcMemType = MemType::L1;
        rec.dstMemType = MemType::UB;
        rec.src = 0x200;
        rec.dst = 0x100;
        rec.nBurst = 1;
        rec.lenBurst = 1;
        rec.srcGap = 0;
        rec.dstGap = 0;
        rec.ubDestId = 1;

        std::vector<SanEvent> events;
        RecordParse::Parse(sr, events);
        ASSERT_EQ(events.size(), 2U);
        EXPECT_TRUE(events[1].eventInfo.memInfo.hasDstCoreId);
        EXPECT_EQ(events[1].eventInfo.memInfo.dstCoreId, 2U);
    }

    // SYNC_ALL_STUB：A6 下 vecSubBlockDim 为 1
    {
        SanitizerRecord sr{};
        sr.version = RecordVersion::KERNEL_RECORD;
        auto &kr = sr.payload.kernelRecord;
        kr.recordType = RecordType::SYNC_ALL_STUB;
        kr.payload.softSyncRecord.location.blockId = 1U;
        kr.payload.softSyncRecord.usedCores = 2;
        kr.payload.softSyncRecord.isAIVOnly = true;

        std::vector<SanEvent> events;
        RecordParse::Parse(sr, events);
        ASSERT_EQ(events.size(), 2U);
        EXPECT_EQ(events[0].eventInfo.fftsSyncInfo.vecSubBlockDim, 1U);
    }
}

TEST(RaceSanitizerA6, kernel_block_vec_sub_block_dim_fallback_on_a6)
{
    DeviceSummaryGuard guard(DeviceType::ASCEND_960_DEFAULT);
    KernelBlock::ResetAll();

    const uint64_t simdRecordsSize = 128U;
    const uint64_t totalSize = sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) + simdRecordsSize;
    std::vector<uint8_t> buf(totalSize, 0);
    auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buf.data());
    globalHead->securityVal = RECORD_HEAD_SECURITY_VALUE;
    globalHead->kernelInfo.totalBlockDim = 2U;
    globalHead->supportSimt = false;
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buf.data() + sizeof(RecordGlobalHead));
    blockHead->blockInfo.blockType = BlockType::AIVEC;

    // 场景1：AIV0 槽上报 vecSubBlockDim=1
    blockHead->blockInfo.vecSubBlockDim = 1U;
    auto kb1 = KernelBlock::CreateKernelBlock(buf.data(), totalSize, 0);
    ASSERT_NE(kb1, nullptr);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->totalBlockDim, 2U);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->vecSubBlockDim, 1U);

    // 场景2：AIV0 空槽（vecSubBlockDim=0），按 A6 默认值 1 兜底，不覆写为 0
    blockHead->blockInfo.vecSubBlockDim = 0U;
    auto kb2 = KernelBlock::CreateKernelBlock(buf.data(), totalSize, 0);
    ASSERT_NE(kb2, nullptr);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->vecSubBlockDim, 1U);
    EXPECT_FALSE(kb2->SupportSimt());

    // 场景3：globalHead->supportSimt 为 true 时 KernelBlock::SupportSimt() 返回 true
    globalHead->supportSimt = true;
    auto kb3 = KernelBlock::CreateKernelBlock(buf.data(), totalSize, 0);
    ASSERT_NE(kb3, nullptr);
    EXPECT_TRUE(kb3->SupportSimt());
    KernelBlock::ResetAll();
}

TEST(RaceSanitizerA6, checker_support_simt_on_a6_and_a5)
{
    Config config{};
    config.raceCheck = true;
    Checker checker(config, false);
    std::stringstream ss;
    checker.SetDetectionInfo(LogLv::WARN, ss);

    DeviceInfoSummary deviceInfo{};
    deviceInfo.device = DeviceType::ASCEND_910B1;
    checker.SetDeviceInfo(deviceInfo);
    EXPECT_FALSE(checker.SupportSimt());

    deviceInfo.device = DeviceType::ASCEND_950_DEFAULT;
    checker.SetDeviceInfo(deviceInfo);
    EXPECT_TRUE(checker.SupportSimt());

    deviceInfo.device = DeviceType::ASCEND_960DT_961BY;
    checker.SetDeviceInfo(deviceInfo);
    EXPECT_TRUE(checker.SupportSimt());

    deviceInfo.device = DeviceType::ASCEND_960_DEFAULT;
    checker.SetDeviceInfo(deviceInfo);
    EXPECT_TRUE(checker.SupportSimt());
    checker.Finish();
}

TEST(RaceSanitizerA6, max_aicore_num_covers_a6_160_cores)
{
    EXPECT_EQ(A6_MAXCORE_NUM, 160);
    EXPECT_EQ(MAX_AICORE_NUM, A6_MAXCORE_NUM);
    RecordGlobalHead head{};
    EXPECT_EQ(sizeof(head.registers) / sizeof(head.registers[0]), static_cast<size_t>(A6_MAXCORE_NUM));
    EXPECT_EQ(sizeof(RecordGlobalHead) % 64UL, 0UL);
    EXPECT_EQ(A6_UB_SIZE, CHIP_INFO_MAP.at(DeviceType::ASCEND_960_DEFAULT).ubSize);
}

TEST(RaceSanitizerA6, pure_aic_mode0_sync_on_a6)
{
    CrossCoreSyncInfoContainer container;
    container.Init(2U, KernelType::AICUBE, DeviceType::ASCEND_960_DEFAULT);

    // 仅第 1 个纯 AIC block 上报 set 时未到齐，wait 不应成功
    container.SetBlockSyncInfo(0U, FftsSyncMode::MODE0, 0U, MakeUniformVt(3U), 1U);
    VectorTime out = MakeUniformVt(0U);
    EXPECT_FALSE(container.GetBlockSyncInfo(0U, 0U, out));
    EXPECT_FALSE(container.GetBlockSyncInfo(0U, 1U, out));

    // 第 2 个纯 AIC block 到齐后，两个 block 的 wait 都应成功并合入双方时钟
    container.SetBlockSyncInfo(0U, FftsSyncMode::MODE0, 1U, MakeUniformVt(5U), 1U);
    VectorTime out0 = MakeUniformVt(0U);
    VectorTime out1 = MakeUniformVt(0U);
    EXPECT_TRUE(container.GetBlockSyncInfo(0U, 0U, out0));
    EXPECT_TRUE(container.GetBlockSyncInfo(0U, 1U, out1));
    EXPECT_EQ(out0.Get(0U), 5U);
    EXPECT_EQ(out1.Get(0U), 5U);
}

} // namespace
