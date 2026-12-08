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


#ifndef __CORE_CONFIG_H__
#define __CORE_CONFIG_H__

#include <cstdint>
#include <vector>
#include <string>

#include "record_defs.h"
#include "utility/log.h"

namespace Sanitizer {

/// 检测工具类型
enum class ToolType : uint8_t {
    MEMCHECK = 0,    // 内存检测
    RACECHECK,       // 竞争检测
    SYNCCHECK,       // 同步检测
    REGISTERCHECK,   // 寄存器默认值检测
    SIZE,
};

enum class DemangleMode : uint8_t {
    FULL_DEMANGLED_NAME = 0,
    SIMPLE_DEMANGLED_NAME,
    MANGLED_NAME,
};

// result of all sanitizers
struct DetectionInfo {
    ToolType type;
    std::string message;
};

constexpr uint16_t PLUGIN_PATH_MAX = 256;

constexpr uint32_t InitcheckAddressSpaceBit(AddressSpace space)
{
    return space >= AddressSpace::PRIVATE && space <= AddressSpace::FB ?
        (1U << static_cast<uint32_t>(space)) : 0U;
}

constexpr uint32_t INITCHECK_ALL_ADDRESS_SPACES =
    (1U << (static_cast<uint32_t>(AddressSpace::FB) + 1U)) - 1U;

/// 检测算法相关配置
/// 检测工具开始运行时，工具端会将此配置发送给桩函数用于使能相关的桩接口
/// 因此需要保证此结构体为 trivial 类型
struct Config {
    bool defaultCheck;
    bool memCheck;
    bool raceCheck;
    bool initCheck;
    bool syncCheck;
    bool registerCheck;
    bool checkDeviceHeap;
    bool checkCannHeap;
    bool leakCheck;
    bool checkUnusedMemory;
    bool checkCrossNpuRaces;
    bool checkDcci;
    bool isPrintFullStack{false};
    bool outOfBoundCheck{false};          // 是否开启核间踩踏，--log-level=error 时不使能
    bool traceNonDefaultSprReg{false};
    int16_t checkBlockId = -1;            // -1代表默认检查所有核的记录
    uint32_t cacheSize = 100;             // 默认大小为100M
    DemangleMode demangleMode{DemangleMode::FULL_DEMANGLED_NAME};
    char pluginPath[PLUGIN_PATH_MAX];
    char kernelName[KERNEL_NAME_MAX];
    char dumpPath[DUMP_PATH_MAX];
    uint32_t gmBufferGuardSize = GM_BUFFER_GUARD_DFT_SIZE;
    uint64_t launchSkip{0};  // 名称匹配后的跳过次数
    uint64_t launchCount{0}; // 检测次数，0 表示不限
};

/// 用户命令结构体，用于承载用户命令行参数的解析结果
struct UserCommand {
    bool printHelpInfo{false};
    // 仅当用户显式请求 --help/-h 时为 true；因参数错误而打印帮助时保持 false
    bool helpExplicit{false};
    bool printVersionInfo{false};
    bool enableDebugLog{false};
    bool logFileAvailable{true};
    bool initcheckAddressSpaceSpecified{false};
    LogLv logLv{LogLv::WARN};
    Config config{};
    // 仅在主机使用，stack 对应 PRIVATE，不参与 Config 通信。
    uint32_t initcheckAddressSpaceMask = InitcheckAddressSpaceBit(AddressSpace::PRIVATE);
    std::string logFile;
    std::vector<std::string> cmd;
    int32_t errorExitCode{0}; // --error-exitcode，0 表示不改变工具退出码
};

}  // namespace Sanitizer

#endif  // __CORE_CONFIG_H__
