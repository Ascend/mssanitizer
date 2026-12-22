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

// 单独隔离架构宏，确保 recorder.h 中 SIMT_CALL 计数与第二条 cache line 刷新分支被实际编译
#define __NPU_ARCH__ 3101
#define __DAV_VEC__
#define private public
#include "plugin/recorder.h"
#undef private

using namespace Sanitizer;

// 仅目标核的 SIMT_CALL 更新调用计数与 PC 缓存，避免主机侧因 simtEndCount/simtCallCount 不一致误报
TEST(Recorder, simt_call_count_respects_target_block) {
    const auto headSize = GetRecordHeadSize(0, 0);
    const uint64_t otherBlockSize = SINGLE_CHECK_OTHER_BLOCK_CACHE_SIZE * MB_TO_BYTES + headSize;
    for (bool target : {false, true}) {
        SCOPED_TRACE(::testing::Message() << "target=" << target);
        // checkBlockId=2 时 vecTarget=4、cubeTarget=10，dumpIdx=2 为非目标核；
        // checkBlockId=0 时 dumpIdx=0 为目标核。
        std::vector<uint8_t> memory(sizeof(RecordGlobalHead) + 3 * otherBlockSize, 0);
        auto *global = reinterpret_cast<RecordGlobalHead *>(memory.data());
        global->supportSimt = true;
        global->checkParms.cacheSize = 2;
        global->checkParms.checkBlockId = target ? 0 : 2;
        if (target) {
            global->offsetInfo.simtErrorInfo.offset = headSize + 1024;
        }
        MainScalarEmptyRecord record{};
        record.location.pc = 0x1234;
        Recorder recorder(memory.data(), target ? 0 : 2);
        EXPECT_EQ(recorder.isTargetDumpBlock_, target);
        auto *block = reinterpret_cast<RecordBlockHead *>(recorder.memInfoSimdBlock_);
        recorder.DumpRecord<RecordType::SIMT_CALL>(record);
        EXPECT_EQ(block->blockInfo.simtCallCount, target ? 1U : 0U);
        EXPECT_EQ(block->blockInfo.simtCallPcArr[0], target ? 0x1234U : 0U);
    }
}
