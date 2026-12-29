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


#include <gtest/gtest.h>

#include "alg_framework/race_alg_base.h"
#include "alg_framework/race_alg_impl.h"
#define private public
#include "alg_framework/single_pipe_race_alg_impl.h"
#undef private
#include "core/framework/platform_config.h"
#include "core/framework/record_parse.h"

namespace {
using namespace Sanitizer;

TEST(SinglePipeRaceAlgImpl, reserve_counts_only_replayed_mem_events_after_copy_split)
{
    for (const auto device : {DeviceType::ASCEND_910B1, DeviceType::ASCEND_950DT_950x}) {
        SCOPED_TRACE(static_cast<int>(device));
        SinglePipeRaceAlgImpl alg(KernelType::AIVEC, device, 1U);
        SanEvent barrier{};
        barrier.type = EventType::SYNC_EVENT;
        barrier.pipe = PipeType::PIPE_MTE2;
        barrier.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;
        for (uint64_t serial = 1U; serial <= 256U; ++serial) {
            barrier.serialNo = serial;
            alg.Do(barrier);
        }
        EXPECT_EQ(alg.queuedMemEventCount_, 0U);

        SanEvent mem{};
        mem.loc.blockType = BlockType::AIVEC;
        mem.type = EventType::MEM_EVENT;
        mem.eventInfo.memInfo = {MemType::UB, AccessType::WRITE, {~0ULL, ~0ULL}, MaskMode::MASK_NORM,
            InstrName::NONE, 8, 0x100, 1U, 32U, 1U, 1U, 1U, 0U};
        for (const auto pipe : {PipeType::PIPE_S, PipeType::PIPE_S_CAL, PipeType::PIPE_V}) {
            mem.pipe = pipe;
            mem.serialNo++;
            alg.Do(mem);
        }
        const auto vectorMemCount = IsAscend95(device) ? 0U : 1U;
        EXPECT_EQ(alg.queuedMemEventCount_, vectorMemCount);

        mem.pipe = PipeType::PIPE_MTE2;
        mem.serialNo = 257U;
        alg.Do(mem);
        EXPECT_EQ(alg.queuedMemEventCount_, vectorMemCount + 1U);
        mem.serialNo = 258U;
        mem.eventInfo.memInfo.opType = AccessType::MEMCPY_BLOCKS;
        alg.Do(mem);
        EXPECT_EQ(alg.queuedMemEventCount_, vectorMemCount + 3U);

        SanEvent finish{};
        finish.type = EventType::SANITIZER_CONTROL_EVENT;
        finish.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
        alg.Do(finish);
        EXPECT_EQ(alg.GetRaceCount(), 2U);
    }
}

TEST(SinglePipeRaceAlgImpl, race_alg_can_detect_race_events_expect_success)
{
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.type = EventType::MEM_EVENT;
    event.pipe = PipeType::PIPE_V;
    event.loc.blockType = BlockType::AIVEC;
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 1U;
    alg.Do(event);
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.serialNo = 2U;
    alg.Do(event);
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.serialNo = 3U;
    alg.Do(event);
    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 2U);
    ASSERT_EQ(alg.IsFinished(), true);
}

TEST(SinglePipeRaceAlgImpl, race_alg_detect_pipe_barrier_expect_no_race)
{
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.type = EventType::MEM_EVENT;
    event.pipe = PipeType::PIPE_V;
    event.loc.blockType = BlockType::AIVEC;
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 1U;
    alg.Do(event);
    event.type = EventType::SYNC_EVENT;
    event.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;
    event.serialNo = 2U;
    alg.Do(event);
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.serialNo = 3U;
    alg.Do(event);
    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 0U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// GET_BUF(BLOCK_MODE, rlsCount>0)起同步屏障作用，前后MEM_EVENT不应检测到竞争
TEST(SinglePipeRaceAlgImpl, get_buf_block_mode_expect_no_race) {
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.pipe = PipeType::PIPE_V;
    event.loc.blockType = BlockType::AIVEC;

    // 第一条mem事件：写地址0x50
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 1U;
    alg.Do(event);

    // GET_BUF(BLOCK_MODE)，rlsCount>0表示非首个get_buf，起屏障作用
    event.type = EventType::BUF_SYNC_EVENT;
    event.eventInfo.bufSyncInfo.opType = SyncType::GET_BUF;
    event.eventInfo.bufSyncInfo.mode = BufMode::BLOCK_MODE;
    event.eventInfo.bufSyncInfo.bufId = 0;
    event.eventInfo.bufSyncInfo.rlsCount = 1U;
    event.serialNo = 2U;
    alg.Do(event);

    // 第二条mem事件：读地址0x50，union已被bufSyncInfo覆盖，需重新设置所有memInfo字段
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 3U;
    alg.Do(event);

    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 0U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// 首个GET_BUF(rlsCount==0)不具备阻塞作用，前后MEM_EVENT应检测到竞争
TEST(SinglePipeRaceAlgImpl, first_get_buf_expect_race) {
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.pipe = PipeType::PIPE_V;
    event.loc.blockType = BlockType::AIVEC;

    // 第一条mem事件：写地址0x50
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 1U;
    alg.Do(event);

    // 首个GET_BUF(BLOCK_MODE)，rlsCount==0，不起屏障作用
    event.type = EventType::BUF_SYNC_EVENT;
    event.eventInfo.bufSyncInfo.opType = SyncType::GET_BUF;
    event.eventInfo.bufSyncInfo.mode = BufMode::BLOCK_MODE;
    event.eventInfo.bufSyncInfo.bufId = 0;
    event.eventInfo.bufSyncInfo.rlsCount = 0U;
    event.serialNo = 2U;
    alg.Do(event);

    // 第二条mem事件：读地址0x50，union已被bufSyncInfo覆盖，需重新设置所有memInfo字段
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 3U;
    alg.Do(event);

    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 1U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// RLS_BUF不阻塞流水线，前后MEM_EVENT应检测到竞争
TEST(SinglePipeRaceAlgImpl, rls_buf_expect_race) {
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.pipe = PipeType::PIPE_V;
    event.loc.blockType = BlockType::AIVEC;

    // 第一条mem事件：写地址0x50
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::WRITE;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 1U;
    alg.Do(event);

    // RLS_BUF不阻塞流水线，不递增barrierNo
    event.type = EventType::BUF_SYNC_EVENT;
    event.eventInfo.bufSyncInfo.opType = SyncType::RLS_BUF;
    event.eventInfo.bufSyncInfo.bufId = 0;
    event.serialNo = 2U;
    alg.Do(event);

    // 第二条mem事件：读地址0x50，union已被bufSyncInfo覆盖，需重新设置所有memInfo字段
    event.type = EventType::MEM_EVENT;
    event.eventInfo.memInfo.opType = AccessType::READ;
    event.eventInfo.memInfo.memType = MemType::UB;
    event.eventInfo.memInfo.addr = 0x50;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 1U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    event.serialNo = 3U;
    alg.Do(event);

    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 1U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// 同一流水上两次写同一地址，中间无pipe_barrier，应检测到WAW竞争
TEST(SinglePipeRaceAlgImpl, same_pipe_write_write_without_barrier_expect_race) {
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.pipe = PipeType::PIPE_MTE2;
    event.loc.blockType = BlockType::AIVEC;

    auto fillWrite = [&event](uint64_t serialNo, uint64_t addr) {
        event.type = EventType::MEM_EVENT;
        event.eventInfo.memInfo.opType = AccessType::WRITE;
        event.eventInfo.memInfo.memType = MemType::UB;
        event.eventInfo.memInfo.addr = addr;
        event.eventInfo.memInfo.blockNum = 1U;
        event.eventInfo.memInfo.blockSize = 1024U;
        event.eventInfo.memInfo.blockStride = 1U;
        event.eventInfo.memInfo.repeatTimes = 1U;
        event.eventInfo.memInfo.repeatStride = 1U;
        event.serialNo = serialNo;
    };

    // 两次写同一UB地址，中间没有任何同步
    fillWrite(1U, 0x2e100);
    alg.Do(event);
    fillWrite(2U, 0x2e100);
    alg.Do(event);

    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 1U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// 同一流水上两次写同一地址，中间有pipe_barrier，不应检测到WAW竞争
TEST(SinglePipeRaceAlgImpl, same_pipe_write_write_with_barrier_expect_no_race) {
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_910B1, 2);
    SanEvent event;

    event.loc.coreId = 0;
    event.pipe = PipeType::PIPE_MTE2;
    event.loc.blockType = BlockType::AIVEC;

    auto fillWrite = [&event](uint64_t serialNo, uint64_t addr) {
        event.type = EventType::MEM_EVENT;
        event.eventInfo.memInfo.opType = AccessType::WRITE;
        event.eventInfo.memInfo.memType = MemType::UB;
        event.eventInfo.memInfo.addr = addr;
        event.eventInfo.memInfo.blockNum = 1U;
        event.eventInfo.memInfo.blockSize = 1024U;
        event.eventInfo.memInfo.blockStride = 1U;
        event.eventInfo.memInfo.repeatTimes = 1U;
        event.eventInfo.memInfo.repeatStride = 1U;
        event.serialNo = serialNo;
    };

    // 第一次写
    fillWrite(1U, 0x2e100);
    alg.Do(event);

    // MTE2 的流水内 pipe_barrier
    event.type = EventType::SYNC_EVENT;
    event.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;
    event.serialNo = 2U;
    alg.Do(event);

    // 第二次写同一地址
    fillWrite(3U, 0x2e100);
    alg.Do(event);

    ASSERT_EQ(alg.IsFinished(), false);
    event.type = EventType::SANITIZER_CONTROL_EVENT;
    event.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(event);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 0U);
    ASSERT_EQ(alg.IsFinished(), true);
}

// 端到端验证：MTE2 两次写同一UB地址，中间有 eventid>=8 的 set_flag/wait_flag 同步对，
// 修复前 wait_flag 被 eventId 越界校验丢弃，不会生成 MTE2 的 pipe_barrier，导致 WAW 误报；
// 修复后按硬件语义截断 eventId(8->0,9->1)，同步对正常参与检测，生成 pipe_barrier，不再误报
TEST(SinglePipeRaceAlgImpl, mte2_write_write_with_high_event_id_sync_expect_no_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;

    auto parseRecord = [&events](const KernelRecord &record) {
        SanitizerRecord sanitizerRecord;
        sanitizerRecord.version = RecordVersion::KERNEL_RECORD;
        sanitizerRecord.payload.kernelRecord = record;
        RecordParse::Parse(sanitizerRecord, events);
    };

    KernelRecord record{};
    record.blockType = BlockType::AIVEC;

    // 第一次 MTE2 写 0x2e100
    record.recordType = RecordType::MOV_ALIGN_V2;
    auto &movAlign = record.payload.movAlignRecordV2;
    movAlign.dst = 0x2e100;
    movAlign.src = 0x120000000000;
    movAlign.dstStride = 1024;
    movAlign.srcStride = 1024;
    movAlign.nBurst = 2;
    movAlign.lenBurst = 1024;
    movAlign.loop1Size = 1;
    movAlign.loop2Size = 1;
    movAlign.location.blockId = 0;
    movAlign.dstMemType = MemType::UB;
    movAlign.srcMemType = MemType::GM;
    movAlign.dataType = DataType::DATA_B16;
    record.serialNo = 100U;
    parseRecord(record);

    // 同步对1：SET_FLAG/WAIT_FLAG MTE2 -> MTE3, eventid 8
    // 注：环的起始点/终点位置取自指令 serialNo，用例必须给出单调递增的 serialNo
    record.recordType = RecordType::SET_FLAG;
    record.payload.syncRecord.location.blockId = 0;
    record.payload.syncRecord.src = PipeType::PIPE_MTE2;
    record.payload.syncRecord.dst = PipeType::PIPE_MTE3;
    record.payload.syncRecord.eventID = 8;
    record.serialNo = 101U;
    parseRecord(record);
    record.recordType = RecordType::WAIT_FLAG;
    record.serialNo = 102U;
    parseRecord(record);

    // 同步对2：SET_FLAG/WAIT_FLAG MTE3 -> MTE2, eventid 8（硬件截断后为通道 0）
    // 注：链根按"边" (src,dst,eventId) 传递；这里两对各自配对并共同构成一次闭环往返
    record.recordType = RecordType::SET_FLAG;
    record.payload.syncRecord.src = PipeType::PIPE_MTE3;
    record.payload.syncRecord.dst = PipeType::PIPE_MTE2;
    record.payload.syncRecord.eventID = 8;
    record.serialNo = 103U;
    parseRecord(record);
    record.recordType = RecordType::WAIT_FLAG;
    record.serialNo = 104U;
    parseRecord(record);

    // 第二次 MTE2 写 0x2e100
    record.recordType = RecordType::MOV_ALIGN_V2;
    movAlign.dst = 0x2e100;
    movAlign.src = 0x120000000800;
    record.serialNo = 110U;
    parseRecord(record);

    // 解析阶段应识别出 MTE2 上的闭环往返（不再注入合成 barrier，而是把"环水位线"打戳到事件上）
    bool ringRecognized = false;
    for (const auto &event : events) {
        if (event.type == EventType::SYNC_EVENT && event.pipe == PipeType::PIPE_MTE2 && event.closedRingStartSerialNo != 0U) {
            ringRecognized = true;
            break;
        }
    }
    ASSERT_TRUE(ringRecognized);

    // 将解析产物喂给单流水竞争检测，两次写同一地址不应再报 WAW
    SinglePipeRaceAlgImpl alg(KernelType::AIVEC, DeviceType::ASCEND_950DT_950x, 2);
    for (const auto &event : events) {
        alg.Do(event);
    }
    ASSERT_EQ(alg.IsFinished(), false);
    SanEvent finishEvent;
    finishEvent.type = EventType::SANITIZER_CONTROL_EVENT;
    finishEvent.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(finishEvent);
    alg.WaitFinished();
    ASSERT_EQ(alg.GetRaceCount(), 0U);
    ASSERT_EQ(alg.IsFinished(), true);

    RecordParse::ResetSyncInPipeInfo();
}

// ===== 环保护判定（环区间 + 包含关系）用例 =====
//   环：同一个 pipe 的 set 到 wait 的一次闭合往返。
//   SET 把本 pipe 已继承的起始点并入当前边，WAIT 再并入本 pipe 的继承表；含本 pipe 自身即闭环。
//   只有环区间被两条同 pipe 访存完整包含时才豁免竞争。

// MTE2 的 UB 写（MOV_ALIGN_V2，GM->UB），用于构造同址写对
KernelRecord MakeRingMte2Write(uint64_t dst, uint64_t serialNo) {
    KernelRecord record{};
    record.blockType = BlockType::AIVEC;
    record.recordType = RecordType::MOV_ALIGN_V2;
    auto &movAlign = record.payload.movAlignRecordV2;
    movAlign.dst = dst;
    movAlign.src = 0x120000000000ULL;
    movAlign.dstStride = 1024;
    movAlign.srcStride = 1024;
    movAlign.nBurst = 2;
    movAlign.lenBurst = 1024;
    movAlign.loop1Size = 1;
    movAlign.loop2Size = 1;
    movAlign.location.blockId = 0;
    movAlign.dstMemType = MemType::UB;
    movAlign.srcMemType = MemType::GM;
    movAlign.dataType = DataType::DATA_B16;
    record.serialNo = serialNo;
    return record;
}

KernelRecord MakeRingSync(RecordType type, PipeType src, PipeType dst, uint32_t eventId, uint64_t serialNo) {
    KernelRecord record{};
    record.blockType = BlockType::AIVEC;
    record.recordType = type;
    record.payload.syncRecord.location.blockId = 0;
    record.payload.syncRecord.src = src;
    record.payload.syncRecord.dst = dst;
    record.payload.syncRecord.eventID = eventId;
    record.serialNo = serialNo;
    return record;
}

void ParseRingRecord(const KernelRecord &record, std::vector<SanEvent> &events) {
    SanitizerRecord sanitizerRecord;
    sanitizerRecord.version = RecordVersion::KERNEL_RECORD;
    sanitizerRecord.payload.kernelRecord = record;
    RecordParse::Parse(sanitizerRecord, events);
}

uint64_t ClosedRingStartSerialNoOf(const std::vector<SanEvent> &events, uint64_t serialNo) {
    for (const auto &event : events) {
        if (event.serialNo == serialNo) {
            return event.closedRingStartSerialNo;
        }
    }
    return 0U;
}

uint32_t RunSinglePipeAlg(
    const std::vector<SanEvent> &events, DeviceType device = DeviceType::ASCEND_950DT_950x, bool expectStall = false) {
    struct TestAlg : SinglePipeRaceAlgImpl {
        using SinglePipeRaceAlgImpl::SinglePipeRaceAlgImpl;
        using SinglePipeRaceAlgImpl::eventContainer_;
    };
    const auto kernel = device == DeviceType::ASCEND_950DT_950x ? KernelType::AIVEC : KernelType::MIX;
    TestAlg alg(kernel, device, 2);
    for (const auto &event : events) {
        alg.Do(event);
    }
    SanEvent finishEvent;
    finishEvent.type = EventType::SANITIZER_CONTROL_EVENT;
    finishEvent.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
    alg.Do(finishEvent);
    const auto count = alg.GetRaceCount();
    EXPECT_EQ(!alg.eventContainer_.IsEmpty(), expectStall);
    return count;
}

TEST(RaceAlgImpl, unit_flag_orders_only_matched_cross_pipe_accesses) {
    struct Scenario {
        const char *name;
        uint8_t writeMode;
        uint8_t readMode;
        uint16_t rows;
        bool expectStall;
        bool repeat = false;
    };
    const Scenario scenarios[] = {
        {"two complete round trips", 3, 3, 16, false, true},
        {"both directions", 3, 3, 16, false},
        {"read only waits", 3, 2, 16, true},
        {"write only waits", 2, 3, 16, true},
        {"partial read with matching wait and release", 3, 3, 4, false},
        {"single row of one NZ fractal", 3, 3, 1, false},
        {"single row without release", 3, 2, 1, true},
    };
    for (const auto &scenario : scenarios) {
        SCOPED_TRACE(scenario.name);
        RecordParse::ResetSyncInPipeInfo();
        std::vector<SanEvent> events;
        KernelRecord multiply{};
        multiply.recordType = RecordType::MATRIX_MUL_OP;
        multiply.blockType = BlockType::AICUBE;
        multiply.serialNo = 1U;
        auto &matrix = multiply.payload.matrixMulOpRecord;
        matrix.cmatrixInitVal = true;
        matrix.dstBlockNum = 1U;
        matrix.dstBlockSize = 1024U;
        matrix.m = matrix.n = 16U;
        matrix.unitFlag = scenario.writeMode;
        ParseRingRecord(multiply, events);

        KernelRecord fix{};
        fix.recordType = RecordType::MOV_FP;
        fix.blockType = BlockType::AICUBE;
        fix.serialNo = 2U;
        auto &move = fix.payload.movFpRecord;
        move.dst = 0x120000000000;
        move.mSize = scenario.rows;
        move.nSize = 16U;
        move.dstStride = move.srcStride = 16U;
        move.quantPreBits = 32U;
        move.unitFlag = scenario.readMode;
        ParseRingRecord(fix, events);
        multiply.serialNo = 3U;
        matrix.unitFlag = scenario.repeat ? UNIT_FLAG_WAIT_AND_FLIP : UNIT_FLAG_WAIT;
        ParseRingRecord(multiply, events);
        if (scenario.repeat) {
            fix.serialNo = 4U;
            move.dst += 4096U;
            ParseRingRecord(fix, events);
            multiply.serialNo = 5U;
            ParseRingRecord(multiply, events);
            EXPECT_EQ(RunSinglePipeAlg(events, DeviceType::ASCEND_910B4), 0U);
        }

        struct TestAlg : RaceAlgImpl {
            using RaceAlgImpl::RaceAlgImpl;
            using RaceAlgImpl::eventContainer_;
        };
        TestAlg alg(KernelType::AICUBE, DeviceType::ASCEND_910B4, 1U);
        for (const auto &event : events) {
            EXPECT_NE(event.type, EventType::SYNC_EVENT);
            alg.Do(event);
        }
        SanEvent finish{};
        finish.type = EventType::SANITIZER_CONTROL_EVENT;
        finish.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
        alg.Do(finish);
        EXPECT_EQ(alg.GetRaceCount(), 0U);
        EXPECT_EQ(!alg.eventContainer_.IsEmpty(), scenario.expectStall);
    }
}

SanEvent MakeUnitFlagAccess(PipeType pipe, uint64_t serial, uint8_t mode, uint64_t addr = 0, uint32_t count = 1)
{
    SanEvent event{};
    event.type = EventType::MEM_EVENT;
    event.loc.blockType = BlockType::AICUBE;
    event.pipe = pipe;
    event.serialNo = serial;
    auto &op = event.eventInfo.memInfo;
    op.memType = MemType::L0C;
    op.opType = pipe == PipeType::PIPE_M ? AccessType::WRITE : AccessType::READ;
    op.addr = addr;
    op.blockSize = 512U;
    op.blockNum = count;
    op.blockStride = op.repeatTimes = 1U;
    op.l0cUnitFlag = mode;
    return event;
}

TEST(L0cUnitFlag, reset_markers_require_cube_and_known_capacity)
{
    EventContainer queues;
    queues.Init(1);
    SanEvent reset{};
    reset.type = EventType::REGISTER_EVENT;
    reset.eventInfo.regInfo.regType = RegisterType::FPC;
    reset.eventInfo.regInfo.regPayLoad.regVal = FPC_UNIT_FLAG_RESET;
    L0cUnitFlag known(DeviceType::ASCEND_910B4);
    L0cUnitFlag unknown(DeviceType::INVALID);
    reset.loc.blockType = BlockType::AIVEC;
    EXPECT_FALSE(known.QueueReset(reset, queues, 0));
    reset.loc.blockType = BlockType::AICUBE;
    EXPECT_FALSE(unknown.QueueReset(reset, queues, 0));
    EXPECT_TRUE(queues.IsEmpty());
    auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 1, UNIT_FLAG_WAIT);
    EXPECT_EQ(unknown.Replay(read), ReturnType::PROCESS_OK);
    EXPECT_EQ(known.Replay(read), ReturnType::PROCESS_STALLED);
    EXPECT_TRUE(known.QueueReset(reset, queues, 0));
    EXPECT_FALSE(queues.IsEmpty());
}

TEST(L0cUnitFlag, narrow_fixpipe_releases_the_whole_fractal_only_in_update_mode) {
    for (auto mode : {UNIT_FLAG_WAIT, UNIT_FLAG_WAIT_AND_FLIP}) {
        L0cUnitFlag flags(DeviceType::ASCEND_910B4);
        const auto write = MakeUnitFlagAccess(PipeType::PIPE_M, 2110, UNIT_FLAG_WAIT_AND_FLIP, 0, 2);
        auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 2116, mode);
        auto &op = read.eventInfo.memInfo;
        op.blockSize = 4;
        op.repeatTimes = 8;
        op.repeatStride = 16;
        const auto next = MakeUnitFlagAccess(PipeType::PIPE_M, 2128, UNIT_FLAG_WAIT, 0, 2);
        ASSERT_EQ(flags.Replay(write), ReturnType::PROCESS_OK);
        ASSERT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
        const bool released = mode == UNIT_FLAG_WAIT_AND_FLIP;
        EXPECT_EQ(flags.Replay(next), released ? ReturnType::PROCESS_OK : ReturnType::PROCESS_STALLED);
        EXPECT_TRUE(flags.Orders(MemEvent(write), MemEvent(read), {0, 4}));
        EXPECT_TRUE(flags.Orders(MemEvent(write), MemEvent(read), {448, 452}));
        EXPECT_EQ(flags.Orders(MemEvent(read), MemEvent(next), {0, 4}), released);
        EXPECT_EQ(flags.Orders(MemEvent(write), MemEvent(next), {0, 1024}), released);
    }
}

TEST(L0cUnitFlag, fixpipe_waits_for_each_half_even_with_different_producers) {
    for (auto mode : {UNIT_FLAG_WAIT, UNIT_FLAG_WAIT_AND_FLIP}) {
        L0cUnitFlag flags(DeviceType::ASCEND_910B4);
        const auto set = UNIT_FLAG_WAIT_AND_FLIP;
        auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 2, mode, 64);
        read.eventInfo.memInfo.blockSize = 64;
        ASSERT_EQ(flags.Replay(MakeUnitFlagAccess(PipeType::PIPE_M, 1, set)), ReturnType::PROCESS_OK);
        EXPECT_EQ(flags.Replay(read), ReturnType::PROCESS_PARTIAL);
        EXPECT_EQ(flags.Replay(read), ReturnType::PROCESS_STALLED);
        ASSERT_EQ(flags.Replay(MakeUnitFlagAccess(PipeType::PIPE_M, 3, set, 512)), ReturnType::PROCESS_OK);
        EXPECT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
        const auto next = MakeUnitFlagAccess(PipeType::PIPE_M, 4, UNIT_FLAG_WAIT, 0, 2);
        EXPECT_EQ(flags.Replay(next), mode == set ? ReturnType::PROCESS_OK : ReturnType::PROCESS_STALLED);
    }
}

TEST(L0cUnitFlag, fixpipe_only_releases_fractals_touched_by_strided_rows) {
    L0cUnitFlag flags(DeviceType::ASCEND_910B4);
    const auto write = MakeUnitFlagAccess(PipeType::PIPE_M, 1, UNIT_FLAG_WAIT_AND_FLIP, 0, 6);
    auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 2, UNIT_FLAG_WAIT_AND_FLIP, 960);
    auto &op = read.eventInfo.memInfo;
    op.blockSize = 64;
    op.repeatTimes = 2;
    op.repeatStride = 32;
    const auto next = MakeUnitFlagAccess(PipeType::PIPE_M, 3, UNIT_FLAG_WAIT, 0, 6);
    ASSERT_EQ(flags.Replay(write), ReturnType::PROCESS_OK);
    ASSERT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
    EXPECT_EQ(flags.Replay(next), ReturnType::PROCESS_PARTIAL);
    // 两次读取恰好在第一、第三个分形末尾结束，跳过中间整个分形。
    EXPECT_TRUE(flags.Orders(MemEvent(write), MemEvent(next), {0, 1024}));
    EXPECT_FALSE(flags.Orders(MemEvent(write), MemEvent(next), {1024, 2048}));
    EXPECT_TRUE(flags.Orders(MemEvent(write), MemEvent(next), {2048, 3072}));
    EXPECT_FALSE(flags.Orders(MemEvent(write), MemEvent(next), {0, 3072}));
}

TEST(RaceAlgImpl, narrow_fixpipe_checks_only_actual_bytes_for_conflicts) {
    for (uint64_t addr : {0U, 4U}) {
        RaceAlgImpl alg(KernelType::AICUBE, DeviceType::ASCEND_910B4, 1U);
        auto seed = MakeUnitFlagAccess(PipeType::PIPE_M, 0, UNIT_FLAG_WAIT_AND_FLIP, 256);
        alg.Do(seed);
        auto write = MakeUnitFlagAccess(PipeType::PIPE_M, 1, 0, addr);
        write.eventInfo.memInfo.blockSize = 4;
        auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 2, UNIT_FLAG_WAIT_AND_FLIP);
        read.eventInfo.memInfo.blockSize = 4;
        alg.Do(write);
        alg.Do(read);
        SanEvent finish{};
        finish.type = EventType::SANITIZER_CONTROL_EVENT;
        finish.eventInfo.sanitizerControlInfo.type = SanitizerControlType::KERNEL_FINISH;
        alg.Do(finish);
        EXPECT_EQ(alg.GetRaceCount() != 0U, addr == 0U);
    }
}

TEST(L0cUnitFlag, barrier_before_set_orders_only_the_covered_range)
{
    for (auto pipe : {PipeType::PIPE_M, PipeType::PIPE_FIX}) {
        const auto peer = pipe == PipeType::PIPE_M ? PipeType::PIPE_FIX : PipeType::PIPE_M;
        L0cUnitFlag flags(DeviceType::ASCEND_910B4);
        if (pipe == PipeType::PIPE_FIX) {
            flags.Replay(MakeUnitFlagAccess(peer, 2249, UNIT_FLAG_WAIT_AND_FLIP, 0, 4));
        }
        const auto first = MakeUnitFlagAccess(pipe, 2250, UNIT_FLAG_WAIT, 0, 4);
        SanEvent barrier{};
        barrier.loc = first.loc;
        barrier.pipe = pipe;
        barrier.serialNo = 2251;
        barrier.type = EventType::SYNC_EVENT;
        barrier.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;
        const auto after = MakeUnitFlagAccess(pipe, 2252, UNIT_FLAG_WAIT, 0, 2);
        const auto read = MakeUnitFlagAccess(peer, 2270, UNIT_FLAG_WAIT_AND_FLIP, 0, 4);
        flags.Replay(first);
        flags.Replay(barrier);
        flags.Replay(after);
        flags.Replay(MakeUnitFlagAccess(pipe, 2264, UNIT_FLAG_WAIT_AND_FLIP, 0, 2));
        flags.Replay(read);
        EXPECT_TRUE(flags.Orders(MemEvent(first), MemEvent(read), {0, 1024}));
        EXPECT_FALSE(flags.Orders(MemEvent(first), MemEvent(read), {0, 2048}));
        EXPECT_FALSE(flags.Orders(MemEvent(after), MemEvent(read), {0, 1024}));
    }
}

TEST(L0cUnitFlag, only_adjacent_large_k_accumulations_inherit_the_final_set)
{
    for (const auto &scenario : {"ordered", "small", "overwrite", "interrupted", "other address"}) {
        SCOPED_TRACE(scenario);
        const std::string name(scenario);
        L0cUnitFlag flags(DeviceType::ASCEND_910B4);
        auto replay = [&](const SanEvent &event) {
            flags.CollectMatmul(event);
            EXPECT_EQ(flags.Replay(event), ReturnType::PROCESS_OK);
        };
        auto first = MakeUnitFlagAccess(PipeType::PIPE_M, 1, UNIT_FLAG_WAIT, 0, 2);
        auto &op = first.eventInfo.memInfo;
        op.instrClass = InstrClass::CUBE_MATMUL;
        op.matrixM = op.matrixN = name == "small" ? 32 : 64;
        replay(first);
        auto middle = first;
        middle.serialNo = 2;
        middle.eventInfo.memInfo.opType = AccessType::MEMCPY_BLOCKS;
        if (name == "other address") {
            middle.eventInfo.memInfo.addr = 1024;
        }
        replay(middle);
        if (name == "interrupted") {
            replay(MakeUnitFlagAccess(PipeType::PIPE_M, 3, 0));
        }
        auto last = first;
        last.serialNo = 4;
        last.eventInfo.memInfo.l0cUnitFlag = UNIT_FLAG_WAIT_AND_FLIP;
        if (name != "overwrite") {
            last.eventInfo.memInfo.opType = AccessType::MEMCPY_BLOCKS;
        }
        replay(last);
        const auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 5, UNIT_FLAG_WAIT);
        replay(read);
        EXPECT_EQ(flags.Orders(MemEvent(first), MemEvent(read), {0, 512}), name == "ordered");
        EXPECT_TRUE(flags.Orders(MemEvent(last), MemEvent(read), {0, 512}));
    }
}

TEST(L0cUnitFlag, accumulation_and_single_row_handoff_apply_to_all_configured_devices) {
    for (const auto &chip : CHIP_INFO_MAP) {
        SCOPED_TRACE(static_cast<int>(chip.first));
        L0cUnitFlag flags(chip.first);
        auto first = MakeUnitFlagAccess(PipeType::PIPE_M, 1, UNIT_FLAG_WAIT, 0, 32);
        auto &op = first.eventInfo.memInfo;
        op.instrClass = InstrClass::CUBE_MATMUL;
        op.matrixM = op.matrixN = 64;
        flags.CollectMatmul(first);
        ASSERT_EQ(flags.Replay(first), ReturnType::PROCESS_OK);

        auto last = first;
        last.serialNo = 2;
        last.eventInfo.memInfo.opType = AccessType::MEMCPY_BLOCKS;
        last.eventInfo.memInfo.l0cUnitFlag = UNIT_FLAG_WAIT_AND_FLIP;
        flags.CollectMatmul(last);
        ASSERT_EQ(flags.Replay(last), ReturnType::PROCESS_OK);

        auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 3, UNIT_FLAG_WAIT_AND_FLIP);
        read.eventInfo.memInfo.blockSize = 64;
        ASSERT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
        EXPECT_TRUE(flags.Orders(MemEvent(first), MemEvent(read), {0, 64}));
        const auto next = MakeUnitFlagAccess(PipeType::PIPE_M, 4, UNIT_FLAG_WAIT, 0, 2);
        EXPECT_EQ(flags.Replay(next), ReturnType::PROCESS_OK);
        EXPECT_TRUE(flags.Orders(MemEvent(last), MemEvent(next), {512, 1024}));
    }
}

TEST(L0cUnitFlag, both_pipes_propagate_sets_across_many_round_trips)
{
    for (auto pipe : {PipeType::PIPE_FIX, PipeType::PIPE_M}) {
        L0cUnitFlag flags(DeviceType::ASCEND_910B4);
        auto observe = [&](PipeType current, uint64_t serial, uint8_t mode) {
            auto event = MakeUnitFlagAccess(current, serial, mode, 0, 2);
            flags.Replay(event);
            return MemEvent(event);
        };
        const auto peer = pipe == PipeType::PIPE_M ? PipeType::PIPE_FIX : PipeType::PIPE_M;
        if (pipe == PipeType::PIPE_FIX) {
            observe(peer, 0U, UNIT_FLAG_WAIT_AND_FLIP);
        }
        const auto first = observe(pipe, 1U, UNIT_FLAG_WAIT_AND_FLIP);
        const auto wait = observe(peer, 2U, UNIT_FLAG_WAIT);
        const auto plain = observe(peer, 3U, 0U);
        const auto middle = observe(peer, 4U, UNIT_FLAG_WAIT_AND_FLIP);
        const auto last = observe(pipe, 5U, UNIT_FLAG_WAIT_AND_FLIP);
        const auto next = observe(peer, 6U, UNIT_FLAG_WAIT);
        const Interval overlap{0, 512};
        EXPECT_TRUE(flags.Orders(first, wait, overlap));
        EXPECT_TRUE(flags.Orders(last, middle, overlap));
        EXPECT_TRUE(flags.Orders(first, last, overlap));
        EXPECT_TRUE(flags.Orders(middle, next, overlap));
        EXPECT_TRUE(flags.Orders(first, next, overlap));
        EXPECT_FALSE(flags.Orders(wait, last, overlap));
        EXPECT_FALSE(flags.Orders(first, plain, overlap));
        EXPECT_FALSE(flags.Orders(plain, last, overlap));
        for (uint64_t i = 5; i < 1005; ++i) {
            const auto current = observe(i % 2 == 0 ? pipe : peer, i + 2, UNIT_FLAG_WAIT_AND_FLIP);
            EXPECT_TRUE(flags.Orders(first, current, overlap));
            EXPECT_FALSE(flags.Orders(wait, current, overlap));
        }
    }
}

TEST(L0cUnitFlag, unit_flag_partial_progress_and_reverse_dependency) {
    L0cUnitFlag flags(DeviceType::ASCEND_910B4);
    const auto set = UNIT_FLAG_WAIT_AND_FLIP;
    const auto seed = MakeUnitFlagAccess(PipeType::PIPE_M, 1, set, 512);
    const auto write = MakeUnitFlagAccess(PipeType::PIPE_M, 2, set, 0, 2);
    const auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 3, set, 0, 2);
    ASSERT_EQ(flags.Replay(seed), ReturnType::PROCESS_OK);
    ASSERT_EQ(flags.Replay(write), ReturnType::PROCESS_PARTIAL);
    EXPECT_EQ(flags.Replay(write), ReturnType::PROCESS_STALLED);
    ASSERT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
    ASSERT_EQ(flags.Replay(write), ReturnType::PROCESS_OK);
    EXPECT_TRUE(flags.Orders(MemEvent(write), MemEvent(read), {0, 1024}));
    // 重试只写第二块。第一块已归还，可写；第二块刚置 1，可读。
    EXPECT_EQ(flags.Replay(MakeUnitFlagAccess(PipeType::PIPE_M, 4, UNIT_FLAG_WAIT)), ReturnType::PROCESS_OK);
    const auto nextRead = MakeUnitFlagAccess(PipeType::PIPE_FIX, 5, UNIT_FLAG_WAIT, 512);
    EXPECT_EQ(flags.Replay(nextRead), ReturnType::PROCESS_PARTIAL);
    EXPECT_EQ(flags.Replay(MakeUnitFlagAccess(PipeType::PIPE_M, 6, set)), ReturnType::PROCESS_OK);
    EXPECT_EQ(flags.Replay(nextRead), ReturnType::PROCESS_OK);
}

TEST(L0cUnitFlag, unit_flag_wait_before_producer) {
    L0cUnitFlag flags(DeviceType::ASCEND_910B4);
    auto read = MakeUnitFlagAccess(PipeType::PIPE_FIX, 100, UNIT_FLAG_WAIT);
    auto write = MakeUnitFlagAccess(PipeType::PIPE_M, 101, UNIT_FLAG_WAIT_AND_FLIP, 0, 2);
    EXPECT_EQ(flags.Replay(read), ReturnType::PROCESS_STALLED);
    EXPECT_EQ(flags.Replay(write), ReturnType::PROCESS_OK);
    EXPECT_EQ(flags.Replay(read), ReturnType::PROCESS_OK);
    EXPECT_TRUE(flags.Orders(MemEvent(read), MemEvent(write), {0, 512}));
}

TEST(SinglePipeRaceAlgImpl, a5_unit_flag_tracks_l0c_for_all_fixpipe_destinations) {
    struct Scenario {
        const char *name;
        uint16_t columns;
        uint16_t matrices;
        uint8_t mode;
        bool nz2dn;
        bool reset;
        bool expectStall;
    };
    const Scenario scenarios[] = {
        {"normal", 32, 0, 3, false, false, false},
        {"keep", 32, 0, 2, false, false, true},
        {"two NZ2ND matrices", 16, 2, 3, false, false, false},
        {"two NZ2DN matrices", 16, 2, 3, true, false, false},
        {"NZ2ND tail touches all blocks", 20, 1, 3, false, false, false},
        {"normal tail touches all blocks", 20, 0, 3, false, false, false},
        {"untouched last column group", 16, 1, 3, false, false, true},
        {"reset before read", 32, 0, 3, false, true, true},
    };
    for (const auto destination : {RecordType::MOV_FP, RecordType::FIX_L0C_TO_L1, RecordType::FIX_L0C_TO_UB}) {
        SCOPED_TRACE(static_cast<int>(destination));
        for (const auto &scenario : scenarios) {
            SCOPED_TRACE(scenario.name);
            RecordParse::ResetSyncInPipeInfo();
            std::vector<SanEvent> events;
            KernelRecord multiply{};
            multiply.recordType = RecordType::MMAD_A5;
            multiply.blockType = BlockType::AICUBE;
            multiply.serialNo = 1U;
            auto &matrix = multiply.payload.mmadA5Record;
            matrix.dst = 192U * 1024U;
            matrix.dstBlockNum = 2U;
            matrix.m = 16U;
            matrix.n = 32U;
            matrix.cmatrixInitVal = true;
            matrix.unitFlag = UNIT_FLAG_WAIT_AND_FLIP;
            ParseRingRecord(multiply, events);

            if (scenario.reset) {
                KernelRecord reset{};
                reset.recordType = RecordType::SET_FPC;
                reset.blockType = BlockType::AICUBE;
                reset.serialNo = 2U;
                reset.payload.registerSetRecord.regPayLoad.regVal = FPC_UNIT_FLAG_RESET;
                ParseRingRecord(reset, events);
            }

            KernelRecord fix{};
            fix.recordType = destination;
            fix.blockType = BlockType::AICUBE;
            fix.serialNo = 3U;
            auto &move = fix.payload.movFpRecord;
            move.isC310 = true;
            move.src = matrix.dst;
            move.mSize = matrix.m;
            move.nSize = scenario.columns;
            move.srcStride = 16U;
            move.dstStride = 32U;
            move.quantPreBits = 32U;
            move.enNZ2ND = scenario.matrices != 0 && !scenario.nz2dn;
            move.enNZ2DN = scenario.nz2dn;
            move.ndNum = scenario.matrices;
            move.srcNdStride = 16U;
            move.dstNdStride = 256U;
            move.srcNzC0Stride = 1U;
            move.unitFlag = scenario.mode;
            ParseRingRecord(fix, events);
            multiply.serialNo = 4U;
            matrix.unitFlag = UNIT_FLAG_WAIT;
            ParseRingRecord(multiply, events);
            for (auto device : {DeviceType::ASCEND_950PR_9579, DeviceType::ASCEND_950DT_9571}) {
                EXPECT_EQ(RunSinglePipeAlg(events, device, scenario.expectStall) != 0U, scenario.reset);
            }
        }
    }
}

TEST(SinglePipeRaceAlgImpl, l0c_unit_flag_orders_only_the_released_overlap) {
    struct Scenario {
        const char *name;
        uint8_t publish;
        uint8_t release;
        uint8_t acquire;
        uint16_t fixColumns;
        uint16_t fixStride;
        uint64_t fixAddr;
        bool nz2nd;
        bool interveningMmad;
        bool expectRace;
        bool expectStall = false;
        bool repeatFix = false;
        bool fixAfterAcquire = false;
    };
    const Scenario scenarios[] = {
        {"release larger footprint", 3, 3, 2, 128, 64, 0, false, false, false},
        {"release exact overlap via NZ2ND", 3, 3, 3, 32, 64, 0, true, false, false},
        {"one NZ2ND tail column touches all blocks", 3, 3, 2, 17, 64, 0, true, false, false},
        {"no release", 3, 0, 2, 0, 64, 0, false, false, false, true},
        {"no publish", 2, 3, 2, 128, 64, 0, false, false, true, true},
        {"keep flag", 3, 2, 2, 128, 64, 0, false, false, false, true},
        {"unconditional overwrite", 3, 3, 0, 128, 64, 0, false, false, true},
        {"other range", 3, 3, 2, 16, 64, 65536, false, false, false, true},
        {"partly covered", 3, 3, 2, 16, 64, 0, false, false, false, true},
        {"strided footprint with a gap", 3, 3, 2, 32, 128, 0, false, false, false, true},
        {"intervening MMAD", 3, 3, 2, 128, 64, 0, false, true, true},
        {"ambiguous second Fixpipe", 3, 3, 2, 128, 64, 0, false, false, false, true, true},
        {"Fixpipe after acquire", 3, 3, 2, 128, 64, 0, false, false, false, false, false, true},
    };
    for (const auto &scenario : scenarios) {
        SCOPED_TRACE(scenario.name);
        RecordParse::ResetSyncInPipeInfo();
        std::vector<SanEvent> events;
        KernelRecord multiply{};
        multiply.recordType = RecordType::MATRIX_MUL_OP;
        multiply.blockType = BlockType::AICUBE;
        multiply.serialNo = 1U;
        auto &matrix = multiply.payload.matrixMulOpRecord;
        matrix.dstBlockNum = 32U;
        matrix.dstBlockSize = 1024U;
        matrix.m = 64U;
        matrix.n = 128U;
        matrix.unitFlag = scenario.publish;
        ParseRingRecord(multiply, events);

        if (scenario.fixColumns != 0U) {
            KernelRecord fix{};
            fix.recordType = RecordType::MOV_FP;
            fix.blockType = BlockType::AICUBE;
            fix.serialNo = scenario.fixAfterAcquire ? 5U : 2U;
            auto &move = fix.payload.movFpRecord;
            move.dst = 0x120000000000;
            move.src = scenario.fixAddr;
            move.mSize = 64U;
            move.nSize = scenario.fixColumns;
            move.dstStride = 512U;
            move.srcStride = scenario.fixStride;
            move.quantPreBits = 32U;
            move.enNZ2ND = scenario.nz2nd;
            move.ndNum = scenario.nz2nd ? 1U : 0U;
            move.unitFlag = scenario.release;
            ParseRingRecord(fix, events);
            if (scenario.repeatFix) {
                fix.serialNo = 3U;
                ParseRingRecord(fix, events);
            }
        }

        if (scenario.interveningMmad) {
            multiply.serialNo = 3U;
            matrix.unitFlag = 0U;
            ParseRingRecord(multiply, events);
        }
        multiply.serialNo = 4U;
        matrix.dstBlockNum = 8U;
        matrix.n = 32U;
        matrix.cmatrixInitVal = true;
        matrix.unitFlag = scenario.acquire;
        ParseRingRecord(multiply, events);

        if (scenario.fixAfterAcquire) {
            std::stable_sort(events.begin(), events.end(),
                [](const SanEvent &a, const SanEvent &b) { return a.serialNo < b.serialNo; });
        }
        auto count = RunSinglePipeAlg(events, DeviceType::ASCEND_910B4, scenario.expectStall);
        EXPECT_EQ(count != 0U, scenario.expectRace);
    }
}

TEST(SinglePipeRaceAlgImpl, unit_flag_requires_one_release_per_touched_fractal) {
    struct Scenario {
        const char *name;
        uint64_t secondAddr;
        uint16_t secondRows;
        uint8_t secondMode;
        uint32_t secondCore;
        bool expectStall;
    };
    const Scenario scenarios[] = {
        {"two disjoint releases", 1024, 8, 3, 0, false},
        {"same fractal twice", 512, 8, 3, 0, true},
        {"partial second fractal", 1536, 4, 3, 0, false},
        {"wait without release", 1024, 8, 2, 0, true},
        {"different core", 1024, 8, 3, 1, true},
    };
    for (const auto &scenario : scenarios) {
        SCOPED_TRACE(scenario.name);
        RecordParse::ResetSyncInPipeInfo();
        std::vector<SanEvent> events;
        KernelRecord multiply{};
        multiply.recordType = RecordType::MATRIX_MUL_OP;
        multiply.blockType = BlockType::AICUBE;
        multiply.serialNo = 1U;
        auto &matrix = multiply.payload.matrixMulOpRecord;
        matrix.dstBlockNum = 2U;
        matrix.dstBlockSize = 1024U;
        matrix.m = 32U;
        matrix.n = 16U;
        matrix.unitFlag = UNIT_FLAG_WAIT_AND_FLIP;
        ParseRingRecord(multiply, events);

        KernelRecord fix{};
        fix.recordType = RecordType::MOV_FP;
        fix.blockType = BlockType::AICUBE;
        fix.serialNo = 2U;
        auto &move = fix.payload.movFpRecord;
        move.dst = 0x120000000000;
        move.mSize = 8U;
        move.nSize = 16U;
        move.dstStride = 512U;
        move.srcStride = 16U;
        move.quantPreBits = 32U;
        move.unitFlag = UNIT_FLAG_WAIT_AND_FLIP;
        ParseRingRecord(fix, events);
        fix.serialNo = 3U;
        move.dst += 4096U;
        move.src = scenario.secondAddr;
        move.mSize = scenario.secondRows;
        move.unitFlag = scenario.secondMode;
        move.location.blockId = scenario.secondCore;
        ParseRingRecord(fix, events);

        multiply.serialNo = 4U;
        matrix.cmatrixInitVal = true;
        matrix.unitFlag = UNIT_FLAG_WAIT;
        ParseRingRecord(multiply, events);
        EXPECT_EQ(RunSinglePipeAlg(events, DeviceType::ASCEND_910B4, scenario.expectStall), 0U);
    }
}

// A×C：环两端的两条同址写被完整环保护，不应上报
TEST(SinglePipeRaceAlgImpl, ring_protects_both_ends_expect_no_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingMte2Write(0x1000U, 100U), events); // A：环之前
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 101U), events); // 起始点
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 102U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 103U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 104U), events); // 终点
    ParseRingRecord(MakeRingMte2Write(0x1000U, 105U), events); // C：环之后（与 A 同址）

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 104U), 101U); // 环 [101,104] 已闭环，水位线 = 起始点
    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 105U), 101U); // C 发射时环已闭环
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
    RecordParse::ResetSyncInPipeInfo();
}

// A×B：B 是环中间的写，A（环之前）与 B 同址 —— 环未被完整包含，应上报
TEST(SinglePipeRaceAlgImpl, ring_middle_vs_before_expect_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingMte2Write(0x1000U, 100U), events); // A：环之前
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 101U), events); // 起始点
    ParseRingRecord(MakeRingMte2Write(0x1000U, 102U), events); // B：环内
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 103U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 104U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 105U), events); // 终点

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 102U), 0U); // B 发射时环尚未闭环
    ASSERT_GE(RunSinglePipeAlg(events), 1U);
    RecordParse::ResetSyncInPipeInfo();
}

// B×C：B（环中间）与 C（环之后）同址 —— 对应现场 95981×96003 的漏报，必须上报
TEST(SinglePipeRaceAlgImpl, ring_middle_vs_after_expect_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 101U), events); // 起始点
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 102U), events);
    ParseRingRecord(MakeRingMte2Write(0x1000U, 103U), events); // B：环内
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 104U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 105U), events); // 终点
    ParseRingRecord(MakeRingMte2Write(0x1000U, 106U), events); // C：环之后（与 B 同址）

    ASSERT_GE(RunSinglePipeAlg(events), 1U);
    RecordParse::ResetSyncInPipeInfo();
}

// 不同 (src,dst) 的边 eventId 可以不同：去程边 (MTE2,MTE1) 用 eid0、回程边 (MTE1,MTE2) 用 eid1，
// 只要每条边内 set/wait 同 eid，往返即可闭合，环两端同址写不应上报
TEST(SinglePipeRaceAlgImpl, ring_closes_across_legs_with_different_eventids_expect_no_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingMte2Write(0x1000U, 100U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 101U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 102U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 1U, 103U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 1U, 104U), events);
    ParseRingRecord(MakeRingMte2Write(0x1000U, 105U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 104U), 101U); // 跨 eid 仍闭环，水位线 = 起始点
    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 105U), 101U);
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
    RecordParse::ResetSyncInPipeInfo();
}

// 同一条边上有两个未闭合起始点 o1(10)、o2(11) 时，聚合取最大起始点，
// 水位线应推进到 o2(11)，而非停在 o1(10)
TEST(SinglePipeRaceAlgImpl, ring_pairing_takes_latest_unclosed_set) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 10U), events); // o1
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 11U), events); // o2
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 12U), events); // 取 o2
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 13U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 14U), events); // 闭环

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 14U), 11U); // 取最近的 o2，而非队首的 o1
    RecordParse::ResetSyncInPipeInfo();
}

// 同一 (src,dst) 但不同 eventId 的两条边并存（eid0 的 o_stale、eid1 的 o_new）：
// wait 走 eid1 边取到 o_new，水位线应推进到 200 而非停在陈旧的 100
TEST(SinglePipeRaceAlgImpl, ring_pairs_with_latest_open_ignoring_stale_head) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_M, PipeType::PIPE_MTE1, 0U, 100U), events); // 陈旧 o_stale
    ParseRingRecord(
        MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_M, PipeType::PIPE_MTE1, 1U, 200U), events); // 最近 o_new
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_M, PipeType::PIPE_MTE1, 1U, 201U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_M, 1U, 202U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_M, 1U, 203U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 203U), 200U); // 取最近的 o_new，而非队首的 o_stale
    RecordParse::ResetSyncInPipeInfo();
}

// 现场 FA（AIV）误报根因：同一条边上较旧的 token 携带 dstPipe 的链根、较新的 token 不携带。
// 只挑一个 token（FIFO/LIFO）都会漏识别该环；必须按同一条边 (src,dst,eventId) 聚合所有 token 的链根。
TEST(SinglePipeRaceAlgImpl, ring_aggregates_roots_from_all_pending_tokens)
{
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_V, 0U, 100U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_V, 0U, 101U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE2, 0U, 102U), events); // 含 MTE2:100
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE2, 0U, 103U), events); // 不含
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_V, PipeType::PIPE_MTE2, 0U, 104U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 104U), 100U); // 聚合保留较旧 token 携带的 MTE2 链根
    RecordParse::ResetSyncInPipeInfo();
}

// 同一 pipe 连续两次 set（真实流水常见 SET,SET,WAIT,WAIT）：第二次 set 必须仍携带该 pipe 已继承的
// 链根，否则回程那一跳断链、该 pipe 的环闭不上（现场 MTE2 数百条误报即此因）。
TEST(SinglePipeRaceAlgImpl, ring_keeps_inherited_root_across_consecutive_sets)
{
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 100U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 101U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_M, 0U, 102U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 103U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 104U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 104U), 100U); // 第二次 set 仍带 MTE2:100 -> 环闭合
    RecordParse::ResetSyncInPipeInfo();
}

// 水位线随迭代推进：连续多轮往返时水位线应取最新一轮起始点（取 max），而非停在首轮；
// 否则循环体里后续各轮之间的同址访问会被误报
TEST(SinglePipeRaceAlgImpl, ring_watermark_advances_across_rounds) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 10U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 11U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 12U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 13U), events); // 第 1 轮闭环
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 14U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 15U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 16U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 17U), events); // 第 2 轮闭环

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 13U), 10U); // 第 1 轮：水位线 = 10
    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 17U), 14U); // 第 2 轮：水位线推进到 14（取 max）
    RecordParse::ResetSyncInPipeInfo();
}

// 现场 FA 用例：M↔MTE1 往返中，去程边 (M→MTE1) 用 eid0、回程边 (MTE1→M) 用 eid1；每条边内 set/wait 同 eid。
// 环应闭合在 M 上（水位线 = 起始点 95169），保护 M 上同址的 95168×95177。
// 护栏：跨边 eid 不同不影响闭环（边由 (src,dst,eventId) 确定）。
TEST(SinglePipeRaceAlgImpl, ring_closes_when_leg_eventids_differ_expect_no_race) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_M, PipeType::PIPE_MTE1, 0U, 95169U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 95170U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 95171U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_M, PipeType::PIPE_MTE1, 0U, 95172U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_M, 1U, 95175U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_M, 1U, 95176U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 95176U), 95169U);
    RecordParse::ResetSyncInPipeInfo();
}

// 三方环：MTE2→MTE1→MTE3→MTE2，每跳 set 都在其 wait 之后，整条链闭合在 MTE2 上 → 环 [1,6]
// 护栏：配对不能收窄成"两腿方向对"，否则会丢掉长度 >=3 的环
TEST(SinglePipeRaceAlgImpl, transitive_three_pipe_ring_is_recognized) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 1U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 2U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE3, 0U, 3U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE3, 0U, 4U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE3, PipeType::PIPE_MTE2, 0U, 5U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE3, PipeType::PIPE_MTE2, 0U, 6U), events);

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 6U), 1U);
    RecordParse::ResetSyncInPipeInfo();
}

// 一次往返的两条 leg 所在 pipe 都应识别出环（等价于旧"两条 pipe 都命中"的要求）
TEST(SinglePipeRaceAlgImpl, pairwise_round_trip_recognized_on_both_pipes) {
    RecordParse::ResetSyncInPipeInfo();
    std::vector<SanEvent> events;
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 1U), events);
    ParseRingRecord(MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 2U), events);
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 3U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE1, PipeType::PIPE_MTE2, 0U, 4U), events); // MTE2 环 [1,4]
    ParseRingRecord(MakeRingSync(RecordType::SET_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 5U), events);
    ParseRingRecord(
        MakeRingSync(RecordType::WAIT_FLAG, PipeType::PIPE_MTE2, PipeType::PIPE_MTE1, 0U, 6U), events); // MTE1 环 [3,6]

    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 4U), 1U);
    ASSERT_EQ(ClosedRingStartSerialNoOf(events, 6U), 3U);
    RecordParse::ResetSyncInPipeInfo();
}

// 构造 PIPE_M 上一条写回 L0C 的矩阵乘访存事件
SanEvent MakeMmadL0cEvent(uint64_t serialNo, uint64_t addr, uint16_t m, uint16_t n,
                          InstrClass instrClass = InstrClass::CUBE_MATMUL,
                          AccessType opType = AccessType::WRITE)
{
    SanEvent event;
    event.loc.coreId = 0;
    event.loc.blockType = BlockType::AICUBE;
    event.type = EventType::MEM_EVENT;
    event.pipe = PipeType::PIPE_M;
    event.serialNo = serialNo;
    event.eventInfo.memInfo.opType = opType;
    event.eventInfo.memInfo.memType = MemType::L0C;
    event.eventInfo.memInfo.instrClass = instrClass;
    event.eventInfo.memInfo.matrixM = m;
    event.eventInfo.memInfo.matrixN = n;
    event.eventInfo.memInfo.addr = addr;
    event.eventInfo.memInfo.blockNum = 1U;
    event.eventInfo.memInfo.blockSize = 32U;
    event.eventInfo.memInfo.blockStride = 1U;
    event.eventInfo.memInfo.repeatTimes = 1U;
    event.eventInfo.memInfo.repeatStride = 1U;
    return event;
}

// 大规模 mmad 沿 K 轴累加同一 L0C，应豁免
TEST(SinglePipeRaceAlgImpl, large_mmad_k_accum_expect_no_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U),
        MakeMmadL0cEvent(2U, 0x100, 64U, 64U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
}

// 阈值取 (m/16)*(n/16)>=10，160/16 恰好等于 10，应豁免
TEST(SinglePipeRaceAlgImpl, mmad_threshold_boundary_expect_no_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 160U, 16U),
        MakeMmadL0cEvent(2U, 0x100, 160U, 16U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
}

// (m/16)*(n/16) 小于阈值的 mmad 之间仍按原逻辑检测
TEST(SinglePipeRaceAlgImpl, small_mmad_k_accum_expect_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 32U, 32U),
        MakeMmadL0cEvent(2U, 0x100, 32U, 32U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 1U);
}

// 仅一侧达到规模阈值时不豁免
TEST(SinglePipeRaceAlgImpl, one_side_large_mmad_expect_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U),
        MakeMmadL0cEvent(2U, 0x100, 32U, 32U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 1U);
}

// 非矩阵乘指令的 L0C 写不受豁免影响
TEST(SinglePipeRaceAlgImpl, non_mmad_l0c_write_expect_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U, InstrClass::UNKNOWN),
        MakeMmadL0cEvent(2U, 0x100, 64U, 64U, InstrClass::UNKNOWN),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 1U);
}

// 两条大规模 mmad 之间隔着其它 PIPE_M 指令（pipeSerialNo 差大于 1）时不豁免
TEST(SinglePipeRaceAlgImpl, non_adjacent_large_mmad_expect_race)
{
    SanEvent middle = MakeMmadL0cEvent(2U, 0x200, 64U, 64U, InstrClass::UNKNOWN);
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U),
        middle,
        MakeMmadL0cEvent(3U, 0x100, 64U, 64U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 1U);
}

// 小规模 mmad 之间存在 pipe_barrier 时，由原有 barrierNo 逻辑豁免
TEST(SinglePipeRaceAlgImpl, small_mmad_with_pipe_barrier_expect_no_race)
{
    SanEvent barrier;
    barrier.loc.coreId = 0;
    barrier.loc.blockType = BlockType::AICUBE;
    barrier.type = EventType::SYNC_EVENT;
    barrier.pipe = PipeType::PIPE_M;
    barrier.serialNo = 2U;
    barrier.eventInfo.syncInfo.opType = SyncType::PIPE_BARRIER;

    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 32U, 32U),
        barrier,
        MakeMmadL0cEvent(3U, 0x100, 32U, 32U),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
}

// L0C 的 MEMCPY_BLOCKS 被拆成 READ+WRITE 两条事件后仍应豁免
TEST(SinglePipeRaceAlgImpl, mmad_memcpy_blocks_split_l0c_expect_no_race)
{
    std::vector<SanEvent> events = {
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U, InstrClass::CUBE_MATMUL, AccessType::READ),
        MakeMmadL0cEvent(1U, 0x100, 64U, 64U, InstrClass::CUBE_MATMUL, AccessType::WRITE),
        MakeMmadL0cEvent(2U, 0x100, 64U, 64U, InstrClass::CUBE_MATMUL, AccessType::READ),
        MakeMmadL0cEvent(2U, 0x100, 64U, 64U, InstrClass::CUBE_MATMUL, AccessType::WRITE),
    };
    ASSERT_EQ(RunSinglePipeAlg(events), 0U);
}
}
