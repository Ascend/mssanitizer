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


#include "core/framework/record_defs.h"

#if defined(__NPU_ARCH__) && \
    (__NPU_ARCH__ == 3101 || __NPU_ARCH__ == 3510 || (__NPU_ARCH__ == 9201 && defined(ENABLE_DAV_920R1_SIMT))) && \
    defined(__DAV_VEC__)
#define SIMT_MODE  // 开启simt模式
#include "plugin/record_simt_instructions.h"
#include "plugin/addr_process.h"
using namespace Sanitizer;

SANITIZER_REPORT(thread_block_barrier)
{
    SimtRecordSyncEvent<RecordType::THREAD_BLOCK_BARRIER>(EXTRA_PARAMS);
}

#undef SIMT_MODE
#else  // NOT C310
#include "plugin/utils.h"
using namespace Sanitizer;

SANITIZER_REPORT(thread_block_barrier) {}

#endif
