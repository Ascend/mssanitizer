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
#include <vector>
#include <cstring>

#define private public
#include "core/framework/kernel_block.h"
#include "core/framework/config_manager.h"
#include "core/framework/record_defs.h"
#include "core/framework/runtime_context.h"
#include "core/framework/constant.h"
#undef private

using namespace Sanitizer;

namespace {
class ScopedConfigManager {
public:
    ScopedConfigManager() : saved_(ConfigManager::Instance().Get()) {}
    ~ScopedConfigManager() { ConfigManager::Instance().Set(saved_); }
private:
    Config saved_;
};
} // namespace

class TestKernelBlock : public testing::Test {
protected:
    void SetUp() override
    {
        KernelBlock::ResetAll();
    }

    void TearDown() override
    {
        KernelBlock::ResetAll();
    }

    // 创建有效的内存缓冲区，包含有效的 RecordGlobalHead 和 RecordBlockHead
    std::vector<uint8_t> CreateValidMemBuffer(
        uint64_t &outMemSize, uint32_t blockIdx = 0, uint32_t entryRecordCount = 0) {
        // 计算最小所需大小：全局头 + 块头 + 一些记录空间
        uint64_t simdRecordsSize = 1024; // 1KB for simd records
        // GetAllThreadSize 计算的是 (simtErrorInfo.size + sizeof(SimtRecordBlockHead)) * SIMT_THREAD_MAX_SIZE
        uint64_t simtErrorInfoSize = sizeof(SimtRecordBlockHead);
        uint64_t simtSize = (simtErrorInfoSize + sizeof(SimtRecordBlockHead)) * SIMT_THREAD_MAX_SIZE;
        uint64_t shadowMemHeadSize = sizeof(ShadowMemoryRecordHead);
        uint64_t shadowMemRecordsSize = 10 * sizeof(ShadowMemoryRecord); // 10 records
        uint64_t simtEntryHeadSize = sizeof(SimtEntryBlockHead);
        // SimtEntryRecord 记录位于 SimtEntryBlockHead 之后，ParseSimtEntryRecord 用例需预留记录空间
        simtEntryHeadSize += static_cast<uint64_t>(entryRecordCount) * sizeof(OnlineShadowMemory::SimtEntryRecord);

        uint64_t totalSize = sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) +
                             simdRecordsSize + simtSize + shadowMemHeadSize +
                             shadowMemRecordsSize + simtEntryHeadSize;

        std::vector<uint8_t> buffer(totalSize, 0);

        // 设置 RecordGlobalHead
        auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buffer.data());
        globalHead->securityVal = RECORD_HEAD_SECURITY_VALUE;
        globalHead->kernelInfo.totalBlockDim = 1;
        globalHead->offsetInfo.simtErrorInfo.offset = simdRecordsSize;
        globalHead->offsetInfo.simtErrorInfo.size = simtErrorInfoSize;
        globalHead->supportSimt = true;

        // 设置 RecordBlockHead
        auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
        blockHead->recordCount = 10;
        blockHead->recordWriteCount = 5;
        blockHead->offset = simdRecordsSize;
        blockHead->writeOffset = simdRecordsSize; // writeOffset 通常等于 offset，表示 SIMT 记录区域的起始位置
        blockHead->blockInfo.blockId = blockIdx;
        blockHead->blockInfo.blockType = BlockType::AIVEC;
        blockHead->blockInfo.vecSubBlockDim = 2;

        // 设置 SimtRecordBlockHead（在 writeOffset 处）
        auto *simtHead = reinterpret_cast<SimtRecordBlockHead *>(
            buffer.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) + blockHead->writeOffset);
        simtHead->recordCount = 0;
        simtHead->recordWriteCount = 0;
        simtHead->offset = 0;
        simtHead->writeOffset = 0;

        // 设置 ShadowMemoryRecordHead
        uint64_t shadowMemOffset = sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) +
                                   blockHead->writeOffset + simtSize;
        auto *shadowHead = reinterpret_cast<ShadowMemoryRecordHead *>(buffer.data() + shadowMemOffset);
        shadowHead->type = static_cast<uint32_t>(RecordType::SIMT_ENTRY);
        shadowHead->recordCount = 10;

        // 设置 SimtEntryBlockHead
        uint64_t simtEntryOffset = shadowMemOffset + sizeof(ShadowMemoryRecordHead) + shadowMemRecordsSize;
        auto *entryHead = reinterpret_cast<SimtEntryBlockHead *>(buffer.data() + simtEntryOffset);
        entryHead->recordCount = 0;
        entryHead->recordWriteCount = 0;
        entryHead->exceedSize = 0;

        outMemSize = totalSize;
        return buffer;
    }
};

// 测试 CreateKernelBlock 正常场景
TEST_F(TestKernelBlock, CreateKernelBlock_NormalCase)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
    EXPECT_EQ(kernelBlock->blockIdx_, 0);
    EXPECT_EQ(kernelBlock->recordGlobalHead_.securityVal, RECORD_HEAD_SECURITY_VALUE);
    EXPECT_EQ(kernelBlock->simdRecordHead_.blockInfo.blockType, BlockType::AIVEC);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->totalBlockDim, 1);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->vecSubBlockDim, 2);
}

// 测试 CreateKernelBlock 非0 blockIdx
TEST_F(TestKernelBlock, CreateKernelBlock_NonZeroBlockIdx)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 1);

    // 先创建 block 0 来设置 totalBlockDim
    uint64_t memSize0 = 0;
    auto buffer0 = CreateValidMemBuffer(memSize0, 0);
    auto kernelBlock0 = KernelBlock::CreateKernelBlock(buffer0.data(), memSize0, 0);
    ASSERT_NE(kernelBlock0, nullptr);

    auto kernelBlock1 = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 1);

    ASSERT_NE(kernelBlock1, nullptr);
    EXPECT_EQ(kernelBlock1->blockIdx_, 1);
}

// 测试 CreateKernelBlock 传入 nullptr
TEST_F(TestKernelBlock, CreateKernelBlock_NullMemInfo)
{
    auto kernelBlock = KernelBlock::CreateKernelBlock(nullptr, 1024, 0);
    EXPECT_EQ(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock memSize 过小
TEST_F(TestKernelBlock, CreateKernelBlock_SmallMemSize)
{
    std::vector<uint8_t> buffer(10, 0); // 远小于最小要求
    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), buffer.size(), 0);
    EXPECT_EQ(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock 安全校验值错误（blockIdx 0）
TEST_F(TestKernelBlock, CreateKernelBlock_InvalidSecurityValue)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    // 修改安全校验值
    auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buffer.data());
    globalHead->securityVal = 0xDEADBEEF;

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    EXPECT_EQ(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock writeOffset 超过 memSize
TEST_F(TestKernelBlock, CreateKernelBlock_WriteOffsetExceedsMemSize)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    // 修改 writeOffset 使其超过 memSize
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    blockHead->writeOffset = memSize - sizeof(RecordGlobalHead) - sizeof(RecordBlockHead) + 100;

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    EXPECT_EQ(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock shadowMemoryHead 在 memSize 范围内
TEST_F(TestKernelBlock, CreateKernelBlock_ShadowMemoryInRange)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock shadowMemoryHead 超出 memSize
TEST_F(TestKernelBlock, CreateKernelBlock_ShadowMemoryOutOfRange)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    // 修改 offsetInfo 使 shadow memory 超出范围
    auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buffer.data());
    globalHead->offsetInfo.simtErrorInfo.size = memSize; // 设置一个很大的值

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
}

// 测试 CreateKernelBlock simtEntry 在 memSize 范围内
TEST_F(TestKernelBlock, CreateKernelBlock_SimtEntryInRange)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
    EXPECT_NE(kernelBlock->simtEntryHead_, nullptr);
}

// 测试 CreateKernelBlock CUBE 类型 block
TEST_F(TestKernelBlock, CreateKernelBlock_CubeBlockType)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    // 修改 blockType 为 CUBE
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    blockHead->blockInfo.blockType = BlockType::AICUBE;

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
    EXPECT_EQ(kernelBlock->simdRecordHead_.blockInfo.blockType, BlockType::AICUBE);
    // vecSubBlockDim_ 不应该被设置（因为是 CUBE 类型）
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->vecSubBlockDim, 0);
}

// 测试 GetTotalBlockDim
TEST_F(TestKernelBlock, GetTotalBlockDim)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
    EXPECT_EQ(kernelBlock->GetTotalBlockDim(), 1);
}

// 测试 GetRecordBlockHead
TEST_F(TestKernelBlock, GetRecordBlockHead)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);

    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);

    ASSERT_NE(kernelBlock, nullptr);
    auto blockHead = kernelBlock->GetRecordBlockHead();
    EXPECT_EQ(blockHead.blockInfo.blockType, BlockType::AIVEC);
    EXPECT_EQ(blockHead.recordCount, 10);
}

// 测试 ParseSimtEntryRecord：设备写入顺序不保证"UB 在前、GM 在后"（实测可交错 9 段），
// 按位置切分会把 GM/UB 记录混入同一动态事件，导致事件级 memType 取首条记录 space 而失真。
// stable_partition 按记录真实 space 稳定分区后，切分出的两个动态事件应各自单空间。
TEST_F(TestKernelBlock, ParseSimtEntryRecord_InterleavedSpace_SingleSpaceEvents) {
    constexpr uint32_t kEntryCount = 4;
    uint64_t memSize = 0;
    // 4 条 SimtEntryRecord，GM 在前、UB/GM 交错：旧位置切分会把前 2 条 (GM,UB) 混为"UB事件"、
    // 后 2 条 (GM,UB) 混为"GM事件"，事件级 memType 均失真
    auto buffer = CreateValidMemBuffer(memSize, 0, kEntryCount);
    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kernelBlock, nullptr);
    ASSERT_NE(kernelBlock->simtEntryHead_, nullptr);

    // simtEntryHead_ 为 const 指针，但其指向的缓冲区本身可写；CreateKernelBlock 按
    // "simt 错误区之后"定位的真实 simtEntry 区域，才是 ParseSimtEntryRecord 读取的位置
    auto *entryHead = const_cast<SimtEntryBlockHead *>(kernelBlock->simtEntryHead_);
    entryHead->recordCount = kEntryCount;
    entryHead->recordWriteCount = kEntryCount;
    entryHead->exceedSize = 0;
    entryHead->mainScalarPc = 0;
    entryHead->threadXDim = 1024; // DecomposeThreadId 依赖线程维度配置
    entryHead->threadYDim = 1;
    entryHead->threadZDim = 1;

    using OnlineShadowMemory::MEMORY_TYPE_START_BIT;
    using OnlineShadowMemory::SimtEntryRecord;
    auto *entryRecords = reinterpret_cast<SimtEntryRecord *>(entryHead + 1);
    const uint64_t ubStatus = 1ULL << MEMORY_TYPE_START_BIT; // [30:30]=1 → UB
    const uint64_t gmStatus = 0; // [30:30]=0 → GM（协议默认）
    entryRecords[0] = SimtEntryRecord{0x1000, gmStatus, 4}; // GM 记录
    entryRecords[1] = SimtEntryRecord{0x0, ubStatus, 4}; // UB 记录
    entryRecords[2] = SimtEntryRecord{0x2000, gmStatus, 4}; // GM 记录
    entryRecords[3] = SimtEntryRecord{0x4, ubStatus, 4}; // UB 记录

    std::vector<KernelRecord> kernelRecords;
    EXPECT_TRUE(kernelBlock->ParseSimtEntryRecord(kernelRecords));

    // stable_partition 后产生两个单空间事件：UB 事件在前、GM 事件在后
    ASSERT_EQ(kernelRecords.size(), 2U);

    // UB 事件：两条记录均为 UB，首条记录 space=UB（事件级 memType 正确）
    ASSERT_EQ(kernelRecords[0].recordType, RecordType::DYNAMIC_OP);
    ASSERT_EQ(kernelRecords[0].payload.dynamicRecord.dynamicType, RecordType::SIMT_ENTRY);
    ASSERT_EQ(kernelRecords[0].payload.dynamicRecord.count, 2U);
    auto *ubRecords = reinterpret_cast<ShadowMemoryRecord *>(kernelRecords[0].payload.dynamicRecord.buffer);
    ASSERT_NE(ubRecords, nullptr);
    EXPECT_EQ(ubRecords[0].space, AddressSpace::UB);
    EXPECT_EQ(ubRecords[0].addr, 0x0U);
    EXPECT_EQ(ubRecords[1].space, AddressSpace::UB);
    EXPECT_EQ(ubRecords[1].addr, 0x4U);

    // GM 事件：两条记录均为 GM，首条记录 space=GM
    ASSERT_EQ(kernelRecords[1].recordType, RecordType::DYNAMIC_OP);
    ASSERT_EQ(kernelRecords[1].payload.dynamicRecord.dynamicType, RecordType::SIMT_ENTRY);
    ASSERT_EQ(kernelRecords[1].payload.dynamicRecord.count, 2U);
    auto *gmRecords = reinterpret_cast<ShadowMemoryRecord *>(kernelRecords[1].payload.dynamicRecord.buffer);
    ASSERT_NE(gmRecords, nullptr);
    EXPECT_EQ(gmRecords[0].space, AddressSpace::GM);
    EXPECT_EQ(gmRecords[0].addr, 0x1000U);
    EXPECT_EQ(gmRecords[1].space, AddressSpace::GM);
    EXPECT_EQ(gmRecords[1].addr, 0x2000U);
}

TEST_F(TestKernelBlock, ParseSimtEntryRecord_OutOfBoundsWriteCount_ReturnsFalse) {
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0, 2);
    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kernelBlock, nullptr);
    ASSERT_NE(kernelBlock->simtEntryHead_, nullptr);

    auto *entryHead = const_cast<SimtEntryBlockHead *>(kernelBlock->simtEntryHead_);
    entryHead->recordCount = 1000000;
    entryHead->recordWriteCount = 1000000; // 远超实际报文剩余容量
    entryHead->threadXDim = 2048;
    entryHead->threadYDim = 1;
    entryHead->threadZDim = 1;

    std::vector<KernelRecord> kernelRecords;
    EXPECT_FALSE(kernelBlock->ParseSimtEntryRecord(kernelRecords));
    EXPECT_TRUE(kernelRecords.empty());
    EXPECT_EQ(kernelBlock->simtEntryHead_, nullptr);
}

TEST_F(TestKernelBlock, ParseSimtEntryRecord_ZeroThreadDim_ReturnsFalse) {
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0, 2);
    auto kernelBlock = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kernelBlock, nullptr);
    ASSERT_NE(kernelBlock->simtEntryHead_, nullptr);

    auto *entryHead = const_cast<SimtEntryBlockHead *>(kernelBlock->simtEntryHead_);
    entryHead->recordCount = 2;
    entryHead->recordWriteCount = 2;
    entryHead->threadXDim = 30;
    entryHead->threadYDim = 0; // 非法零维度
    entryHead->threadZDim = 0;

    std::vector<KernelRecord> kernelRecords;
    EXPECT_FALSE(kernelBlock->ParseSimtEntryRecord(kernelRecords));
    EXPECT_TRUE(kernelRecords.empty());
    EXPECT_EQ(kernelBlock->simtEntryHead_, nullptr);
}

// 测试 ParseSimdRecord：遍历 RecordType 各数值段，命中 map 的类型应解析成功
TEST_F(TestKernelBlock, ParseSimdRecord_AllRecordTypesInMap)
{
    KernelBlock kernelBlock;
    kernelBlock.simdRecordHead_.blockInfo.blockType = BlockType::AIVEC;
    kernelBlock.simdRecordHead_.blockInfo.vecSubBlockDim = 2;
    constexpr size_t kBufSize = 8192;
    std::vector<uint8_t> buffer(kBufSize, 0);

    const std::vector<std::pair<uint32_t, uint32_t>> kRanges = {
        {0, 17}, {100, 143}, {10000, 10016}, {20000, 20051},
        {40000, 40012}, {60000, 60001}, {70000, 70010}, {79999, 80001}, {100000, 100003},
    };
    for (auto &r : kRanges) {
        for (uint32_t v = r.first; v < r.second; ++v) {
            *reinterpret_cast<RecordType *>(buffer.data()) = static_cast<RecordType>(v);
            KernelRecord kr{};
            if (kernelBlock.ParseSimdRecord(buffer.data(), kr)) {
                EXPECT_EQ(kr.recordType, static_cast<RecordType>(v));
            }
        }
    }
}

// 测试 ParseSimdRecord：serialNo 逻辑覆盖（ELEMENT/VSEL_OP/MSTX_STUB 三组场景）
TEST_F(TestKernelBlock, ParseSimdRecord_SerialNoLogic)
{
    KernelBlock kernelBlock;
    kernelBlock.simdRecordHead_.blockInfo.blockType = BlockType::AIVEC;
    constexpr size_t kBufSize = 8192;
    std::vector<uint8_t> buffer(kBufSize, 0);

    RuntimeContext::Instance().kernelDecodeState_->lastRecordType = RecordType::VGATHER;
    uint64_t before = RuntimeContext::Instance().serialNo_;
    *reinterpret_cast<RecordType *>(buffer.data()) = RecordType::ELEMENT;
    KernelRecord kr{};
    ASSERT_TRUE(kernelBlock.ParseSimdRecord(buffer.data(), kr));
    EXPECT_EQ(RuntimeContext::Instance().serialNo_, before);
    before = RuntimeContext::Instance().serialNo_;
    *reinterpret_cast<RecordType *>(buffer.data()) = RecordType::LOAD;
    ASSERT_TRUE(kernelBlock.ParseSimdRecord(buffer.data(), kr));
    EXPECT_EQ(RuntimeContext::Instance().serialNo_, before + 1);

    RuntimeContext::Instance().kernelDecodeState_->lastRecordType = RecordType::CMPMASK_OP;
    before = RuntimeContext::Instance().serialNo_;
    *reinterpret_cast<RecordType *>(buffer.data()) = RecordType::VSEL_OP;
    ASSERT_TRUE(kernelBlock.ParseSimdRecord(buffer.data(), kr));
    EXPECT_EQ(kr.serialNo, before + 1);
    before = RuntimeContext::Instance().serialNo_;
    *reinterpret_cast<RecordType *>(buffer.data()) = RecordType::UNARY_OP;
    ASSERT_TRUE(kernelBlock.ParseSimdRecord(buffer.data(), kr));
    EXPECT_EQ(RuntimeContext::Instance().serialNo_, before + 1);

    for (auto rt : {RecordType::UNARY_OP, RecordType::DMA_MOV}) {
        RuntimeContext::Instance().kernelDecodeState_->lastRecordType = RecordType::MSTX_STUB;
        before = RuntimeContext::Instance().serialNo_;
        *reinterpret_cast<RecordType *>(buffer.data()) = rt;
        ASSERT_TRUE(kernelBlock.ParseSimdRecord(buffer.data(), kr));
        EXPECT_EQ(RuntimeContext::Instance().serialNo_, before);
    }
}

// 测试 NextSimd：空记录 / 正常解析 / 偏移超界三条路径
TEST_F(TestKernelBlock, NextSimd_AllPaths)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));

    blockHead->recordWriteCount = 0;
    blockHead->writeOffset = 0;
    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    KernelRecord kr{};
    EXPECT_FALSE(kb->NextSimd(kr));
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->lastRecordType, RecordType::BLOCK_FINISH);

    blockHead->recordWriteCount = 1;
    blockHead->writeOffset = sizeof(RecordType) + sizeof(LoadStoreRecord);
    uint8_t *simdStart = buffer.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
    *reinterpret_cast<RecordType *>(simdStart) = RecordType::LOAD;
    kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    EXPECT_TRUE(kb->NextSimd(kr));
    EXPECT_EQ(kr.recordType, RecordType::LOAD);

    kb->simdOffset_ = blockHead->writeOffset + 1;
    EXPECT_FALSE(kb->NextSimd(kr));
}

// 测试 SIMD 溢出提示：覆盖目标核、非目标核、无溢出与超过单核上限场景
TEST_F(TestKernelBlock, PrintCacheSizeLogIfNeeded_SimdOverflowPaths)
{
    auto build = [this](uint32_t blockIdx, uint64_t cacheSize, uint64_t writeCount,
        uint64_t droppedRecords, uint64_t droppedMB, std::vector<uint8_t> &buffer) {
        uint64_t memSize = 0;
        buffer = CreateValidMemBuffer(memSize, blockIdx);
        auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buffer.data());
        globalHead->supportSimt = false;
        globalHead->checkParms.cacheSize = cacheSize;
        auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
        blockHead->recordCount = writeCount + droppedRecords;
        blockHead->recordWriteCount = writeCount;
        blockHead->offset = blockHead->writeOffset + droppedMB * MB_TO_BYTES;
        auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, blockIdx);
        EXPECT_NE(kb, nullptr);
        return kb;
    };
    std::vector<uint8_t> buffer;
    auto kb = build(3, 0, 5, 4, 2, buffer);
    EXPECT_EQ(kb->extendCacheSize_, 3U);
    EXPECT_EQ(kb->extendRecordCount_, 4U);
    EXPECT_TRUE(kb->HasRecordLoss());
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    auto output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("[mssanitizer] [warning] 4 records lost in block 3"), std::string::npos);
    EXPECT_NE(output.find("please use --cache-size=3 to run the operator again."), std::string::npos);
    kb = build(1, 0, 5, 5, 2, buffer);
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded(false);
    output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("5 records lost in block 1"), std::string::npos);
    EXPECT_NE(output.find("rerun without --block-id"), std::string::npos);
    EXPECT_EQ(output.find("--cache-size="), std::string::npos);
    kb = build(0, 0, 5, 0, 0, buffer);
    EXPECT_EQ(kb->extendCacheSize_, 0U);
    EXPECT_FALSE(kb->HasRecordLoss());
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    EXPECT_TRUE(testing::internal::GetCapturedStdout().empty());
    kb = build(0, MAX_RECORD_BUF_SIZE_EACH_BLOCK, 5, 1, 1, buffer);
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("[mssanitizer] [error] 1 records lost in block 0"), std::string::npos);
    EXPECT_NE(output.find("exceed the max record buffer size for each block"), std::string::npos);
}

// 测试 SIMT 架构下 SIMD 记录只占部分 cache 时，额外 cache 按实际可用区比例换算
TEST_F(TestKernelBlock, CreateKernelBlock_SimtSimdOverflowCacheSize)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);
    auto *globalHead = reinterpret_cast<RecordGlobalHead *>(buffer.data());
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    globalHead->supportSimt = true;
    globalHead->checkParms.cacheSize = 100;
    globalHead->offsetInfo.blockHeadSize = sizeof(RecordBlockHead);
    globalHead->offsetInfo.simtErrorInfo.offset = sizeof(RecordBlockHead) + 30 * MB_TO_BYTES;
    blockHead->recordCount = 10;
    blockHead->recordWriteCount = 5;
    blockHead->offset = blockHead->writeOffset + 3 * MB_TO_BYTES;
    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    EXPECT_EQ(kb->extendCacheSize_, 10U); // 3MB / (30/100) = 10MB
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    EXPECT_NE(testing::internal::GetCapturedStdout().find("please use --cache-size=110"),
        std::string::npos);
}

// 测试 SIMT entry 溢出：exceedSize 按字节换算为 cache-size 与丢弃记录数
TEST_F(TestKernelBlock, ParseSimtEntryRecord_ExceedSize)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    blockHead->recordCount = 5;
    blockHead->recordWriteCount = 5;
    blockHead->offset = blockHead->writeOffset;
    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    ASSERT_NE(kb->simtEntryHead_, nullptr);
    auto *entryHead = const_cast<SimtEntryBlockHead *>(kb->simtEntryHead_);
    entryHead->recordCount = 0; entryHead->recordWriteCount = 0;
    entryHead->exceedSize = sizeof(SimtEntryBlockHead) + 3 * sizeof(OnlineShadowMemory::SimtEntryRecord);
    std::vector<KernelRecord> records;
    ASSERT_TRUE(kb->ParseSimtEntryRecord(records));
    EXPECT_EQ(kb->extendRecordCount_, 3U);
    EXPECT_EQ(kb->extendCacheSize_, 1U);
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    const std::string output = testing::internal::GetCapturedStdout();
    EXPECT_NE(output.find("[mssanitizer] [warning] 3 records lost in block 0"), std::string::npos);
    EXPECT_NE(output.find("please use --cache-size=1 to run the operator again."), std::string::npos);
}

// 测试不同工具配置下的 cache-size 提示级别与关闭检测说明
TEST_F(TestKernelBlock, PrintCacheSizeLogIfNeeded_ToolConfigs)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 3);
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    blockHead->recordCount = 9;
    blockHead->recordWriteCount = 5;
    blockHead->offset = blockHead->writeOffset + 2 * MB_TO_BYTES;
    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 3);
    ASSERT_NE(kb, nullptr);
    auto printWithConfig = [&kb](bool mem, bool race, bool sync, bool init) {
        ScopedConfigManager guard;
        auto &config = ConfigManager::Instance().Get();
        config.memCheck = mem;
        config.raceCheck = race;
        config.syncCheck = sync;
        config.initCheck = init;
        testing::internal::CaptureStdout();
        kb->PrintCacheSizeLogIfNeeded();
        return testing::internal::GetCapturedStdout();
    };
    struct ToolCase { bool mem, race, sync, init; const char *expect; };
    const ToolCase cases[] = {
        {false, true, false, false, "racecheck detection is disabled"},
        {false, false, true, false, "synccheck detection is disabled"},
        {true, false, false, true, "initcheck detection is disabled"},
        {false, true, true, false, "racecheck and synccheck detection is disabled"},
        {true, true, false, true, "racecheck and initcheck detection is disabled"},
        {true, false, true, true, "synccheck and initcheck detection is disabled"},
        {true, true, true, true, "racecheck, synccheck and initcheck detection is disabled"},
    };
    for (const auto &c : cases) {
        auto output = printWithConfig(c.mem, c.race, c.sync, c.init);
        EXPECT_NE(output.find("[mssanitizer] [error] 4 records lost in block 3"), std::string::npos)
            << output;
        EXPECT_NE(output.find("cache-size is insufficient"), std::string::npos) << output;
        EXPECT_NE(output.find(c.expect), std::string::npos) << output;
        EXPECT_EQ(output.find("memcheck detection is disabled"), std::string::npos) << output;
        EXPECT_NE(output.find("please use --cache-size=3 to run the operator again."),
            std::string::npos) << output;
    }
    auto output = printWithConfig(true, false, false, false);
    EXPECT_NE(output.find("[mssanitizer] [warning] 4 records lost in block 3"), std::string::npos)
        << output;
    EXPECT_NE(output.find("please use --cache-size=3 to run the operator again."), std::string::npos)
        << output;
    EXPECT_EQ(output.find("detection is disabled"), std::string::npos) << output;
}

TEST_F(TestKernelBlock, GatherScatterElementsShareOnlyTheirInstructionSerial) {
    const RecordType types[] = {RecordType::GATHER_OUT_TO_UB_HEADER, RecordType::GATHER_OUT_TO_UB_ELEMENT,
        RecordType::GATHER_OUT_TO_UB_ELEMENT, RecordType::GATHER_OUT_TO_UB_HEADER,
        RecordType::SCATTER_UB_TO_OUT_ELEMENT, RecordType::SCATTER_UB_TO_OUT_HEADER,
        RecordType::SCATTER_UB_TO_OUT_ELEMENT};
    const uint64_t serialDeltas[] = {1, 1, 1, 2, 3, 4, 4};
    constexpr size_t recordBytes = sizeof(RecordType) + sizeof(GatherScatterRecord);
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);
    constexpr size_t streamStart = sizeof(RecordGlobalHead) + sizeof(RecordBlockHead);
    ASSERT_GE(buffer.size(), streamStart + sizeof(types) / sizeof(types[0]) * recordBytes);
    auto *blockHead = reinterpret_cast<RecordBlockHead *>(buffer.data() + sizeof(RecordGlobalHead));
    blockHead->recordWriteCount = sizeof(types) / sizeof(types[0]);
    blockHead->writeOffset = blockHead->recordWriteCount * recordBytes;
    auto *cursor = buffer.data() + streamStart;
    GatherScatterRecord payload{};
    payload.burstLen = 32;
    for (const auto type : types) {
        std::memcpy(cursor, &type, sizeof(type));
        std::memcpy(cursor + sizeof(type), &payload, sizeof(payload));
        cursor += recordBytes;
    }

    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    auto &context = RuntimeContext::Instance();
    const auto before = context.serialNo_;
    KernelRecord record{};
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); ++i) {
        ASSERT_TRUE(kb->NextSimd(record));
        EXPECT_EQ(record.recordType, types[i]);
        EXPECT_EQ(record.serialNo, before + serialDeltas[i]);
        EXPECT_EQ(record.payload.gatherScatterRecord.burstLen, 32U);
    }
    EXPECT_FALSE(kb->NextSimd(record));
}

// 测试 ParseSimtErrorRecord：空记录 / 正常解析 / 溢出三条路径
TEST_F(TestKernelBlock, ParseSimtErrorRecord_AllPaths)
{
    uint64_t memSize = 0;
    auto buffer = CreateValidMemBuffer(memSize, 0);
    auto *simtHead = reinterpret_cast<SimtRecordBlockHead *>(
        buffer.data() + sizeof(RecordGlobalHead) + sizeof(RecordBlockHead) + 1024);

    simtHead->recordWriteCount = 0;
    auto kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    std::vector<KernelRecord> records;
    kb->ParseSimtErrorRecord(records);
    EXPECT_TRUE(records.empty());

    simtHead->recordWriteCount = 1;
    simtHead->recordCount = 1;
    simtHead->offset = sizeof(RecordType) + sizeof(LoadStoreRecord);
    simtHead->writeOffset = sizeof(RecordType) + sizeof(LoadStoreRecord);
    uint8_t *simtRecStart = reinterpret_cast<uint8_t *>(simtHead + 1);
    *reinterpret_cast<RecordType *>(simtRecStart) = RecordType::SIMT_LD;
    kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    records.clear();
    kb->ParseSimtErrorRecord(records);
    EXPECT_FALSE(records.empty());

    simtHead->recordWriteCount = 0;
    simtHead->recordCount = 100;
    simtHead->offset = 1024;
    simtHead->writeOffset = 0;
    kb = KernelBlock::CreateKernelBlock(buffer.data(), memSize, 0);
    ASSERT_NE(kb, nullptr);
    records.clear();
    testing::internal::CaptureStdout();
    kb->ParseSimtErrorRecord(records);
    EXPECT_TRUE(testing::internal::GetCapturedStdout().empty());
    EXPECT_GT(kb->extendCacheSize_, 0U);
    testing::internal::CaptureStdout();
    kb->PrintCacheSizeLogIfNeeded();
    EXPECT_NE(testing::internal::GetCapturedStdout().find("please use --cache-size="),
        std::string::npos);
}

// 测试 CacheDynamicRecord：基础缓存
TEST_F(TestKernelBlock, CacheDynamicRecord_BasicAndOffset)
{
    KernelBlock kernelBlock;
    kernelBlock.simdRecordHead_.blockInfo.blockType = BlockType::AIVEC;

    std::vector<ShadowMemoryRecord> records(4);
    for (size_t i = 0; i < records.size(); ++i) {
        records[i].addr = i * 16;
        records[i].size = 8;
    }
    KernelRecord kr{};
    kernelBlock.CacheDynamicRecord(reinterpret_cast<uint8_t *>(records.data()), records.size(), kr);
    EXPECT_EQ(kr.payload.dynamicRecord.count, records.size());
    auto *cached = reinterpret_cast<ShadowMemoryRecord *>(kr.payload.dynamicRecord.buffer);
    for (size_t i = 0; i < records.size(); ++i) {
        EXPECT_EQ(cached[i].addr, records[i].addr);
    }

    std::vector<ShadowMemoryRecord> records2(6);
    for (size_t i = 0; i < records2.size(); ++i) {
        records2[i].addr = i * 16;
        records2[i].size = 8;
    }
    KernelRecord kr2{};
    kernelBlock.CacheDynamicRecord(reinterpret_cast<uint8_t *>(records2.data()), 3, kr2,
                                   2 * sizeof(ShadowMemoryRecord));
    EXPECT_EQ(kr2.payload.dynamicRecord.count, 3U);
    auto *cached2 = reinterpret_cast<ShadowMemoryRecord *>(kr2.payload.dynamicRecord.buffer);
    EXPECT_EQ(cached2[0].addr, records2[2].addr);
    EXPECT_EQ(cached2[2].addr, records2[4].addr);
}

// 测试场景：两个连接交错解析，第二个连接开始新核并复位解码状态
// 测试预期：第一个连接仍保留结束判定所需的总核数及动态记录缓存
TEST_F(TestKernelBlock, interleaved_connections_keep_decode_state)
{
    auto saved = RuntimeContext::Instance();
    uint64_t size = 0;
    auto buffer = CreateValidMemBuffer(size, 0);
    auto firstBlock = KernelBlock::CreateKernelBlock(buffer.data(), size, 0);
    ASSERT_NE(firstBlock, nullptr);
    RuntimeContext first = RuntimeContext::Instance();
    first.kernelDecodeState_->dynamicMemorys.push_back({1, 2, 3});
    RuntimeContext::Instance() = RuntimeContext{};
    KernelBlock::ResetAll();
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->totalBlockDim, 0U);
    RuntimeContext::Instance() = first;
    EXPECT_EQ(firstBlock->GetTotalBlockDim(), 1U);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->vecSubBlockDim, 2U);
    ASSERT_EQ(RuntimeContext::Instance().kernelDecodeState_->dynamicMemorys.size(), 1U);
    EXPECT_EQ(RuntimeContext::Instance().kernelDecodeState_->dynamicMemorys[0][2], 3U);
    RuntimeContext::Instance() = saved;
}
