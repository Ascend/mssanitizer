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

#ifndef CORE_FRAMEWORK_HOST_BACKTRACE_H
#define CORE_FRAMEWORK_HOST_BACKTRACE_H

#include <cstdint>
#include <ostream>
#include <string>
#include <unordered_map>
#include <vector>

namespace Sanitizer {

constexpr std::size_t MAX_HOST_BACKTRACE_SIZE = 64UL * 1024UL;

struct HostStackFrame {
    std::string elfPath;
    std::string function;
    uint64_t pcOffset{};
    uint64_t pcAddr{};
    std::string fileName;
    uint64_t line{};
    uint64_t column{};
    uint64_t symbolizerPc{};
    bool hasSymbolizerPc{};
    bool hasPcOffset{};
    char pcOffsetSign{};
};

using HostBacktraceCache = std::unordered_map<std::string, std::string>;

std::string RenderHostBacktrace(const std::string &payload, HostBacktraceCache *cache);
std::vector<HostStackFrame> ParseBacktrace(std::string const &msg);
std::ostream &FormatHostBacktrace(std::ostream &os, std::vector<HostStackFrame> stack);

} // namespace Sanitizer

#endif // CORE_FRAMEWORK_HOST_BACKTRACE_H
