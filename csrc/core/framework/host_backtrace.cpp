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

#include "host_backtrace.h"

#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <cxxabi.h>
#include <unistd.h>

#include "call_stack.h"
#include "utility/ustring.h"

namespace {

using namespace Sanitizer;

bool ParseHex(std::string const &text, uint64_t &value)
{
    if (text.size() <= 2 || text.compare(0, 2, "0x") != 0) {
        return false;
    }
    std::istringstream input(text);
    input >> std::hex >> value;
    return !input.fail() && input.eof();
}

bool ParseStackFrame(std::string line, HostStackFrame &frame)
{
    auto tab = line.rfind('\t');
    if (tab != std::string::npos) {
        if (!ParseHex(line.substr(tab + 1), frame.symbolizerPc)) {
            return false;
        }
        frame.hasSymbolizerPc = true;
        line.resize(tab);
    }
    auto address = line.rfind(" [");
    if (address == std::string::npos || line.empty() || line.back() != ']') {
        return false;
    }
    if (!ParseHex(line.substr(address + 2, line.size() - address - 3), frame.pcAddr)) {
        return false;
    }
    std::string symbol = line.substr(0, address);
    auto begin = symbol.rfind('(');
    if (begin == std::string::npos) {
        frame.elfPath = symbol;
    } else {
        if (symbol.back() != ')') {
            return false;
        }
        frame.elfPath = symbol.substr(0, begin);
        std::string function = symbol.substr(begin + 1, symbol.size() - begin - 2);
        auto offset = function.rfind('+');
        if (offset == std::string::npos) {
            offset = function.rfind("-0x");
        }
        frame.function = function.substr(0, offset);
        if (offset != std::string::npos) {
            const auto value = function.substr(offset + 1);
            if (value != "0" && !ParseHex(value, frame.pcOffset)) {
                return false;
            }
            frame.hasPcOffset = true;
            if (!frame.function.empty() || function[offset] == '-') {
                frame.pcOffsetSign = function[offset];
            }
        }
    }
    if (frame.elfPath.empty()) {
        return false;
    }
    int status{};
    std::unique_ptr<char, decltype(&std::free)> demangled(
        abi::__cxa_demangle(frame.function.c_str(), nullptr, nullptr, &status), &std::free);
    constexpr std::size_t maxNameLength = 1024;
    if (status == 0 && demangled != nullptr && std::strlen(demangled.get()) <= maxNameLength) {
        frame.function = demangled.get();
    }
    return true;
}

void SymbolizeBacktrace(std::vector<HostStackFrame> &stack)
{
    std::map<std::string, std::set<uint64_t>> offsets;
    for (const auto &frame : stack) {
        if (frame.hasSymbolizerPc && access(frame.elfPath.c_str(), R_OK) == 0) {
            offsets[frame.elfPath].insert(frame.symbolizerPc);
        }
    }
    for (const auto &entry : offsets) {
        auto locations = CallStack::Instance().Symbolize(entry.first, entry.second);
        for (auto &frame : stack) {
            if (frame.elfPath != entry.first || !frame.hasSymbolizerPc) {
                continue;
            }
            auto location = locations.find(frame.symbolizerPc);
            if (location == locations.end() || location->second.empty()) {
                continue;
            }
            const auto &source = location->second.front();
            frame.fileName = source.fileName;
            frame.line = source.line;
            frame.column = source.column;
            if (!source.funcName.empty() && source.funcName != "??") {
                frame.function = source.funcName;
            }
        }
    }
}

} // namespace

namespace Sanitizer {

std::vector<HostStackFrame> ParseBacktrace(std::string const &msg)
{
    std::vector<HostStackFrame> stack;
    if (msg.size() > MAX_HOST_BACKTRACE_SIZE) {
        return stack;
    }
    std::istringstream input(msg);
    std::string line;
    while (std::getline(input, line)) {
        HostStackFrame frame;
        if (ParseStackFrame(line, frame)) {
            stack.emplace_back(std::move(frame));
        }
    }
    return stack;
}

std::ostream &FormatHostBacktrace(std::ostream &os, std::vector<HostStackFrame> stack)
{
    SymbolizeBacktrace(stack);
    const auto flags = os.flags();
    os << std::dec << std::noshowbase << std::noshowpos << std::nouppercase;
    for (std::size_t i = 0; i < stack.size(); ++i) {
        const auto &frame = stack[i];
        os << "======      #" << i << " " << Utility::ReplaceInvalidChar(frame.function);
        if (frame.hasPcOffset) {
            os << "[";
            if (frame.pcOffsetSign != '\0') {
                os << frame.pcOffsetSign;
            }
            os << "0x" << std::hex << frame.pcOffset << std::dec << "]";
        }
        if (!frame.fileName.empty() && frame.fileName != "??" && frame.line != 0) {
            os << " at " << Utility::ReplaceInvalidChar(frame.fileName) << ":" << frame.line;
            if (frame.column != 0) {
                os << ":" << frame.column;
            }
        }
        os << std::endl << "======            in " << Utility::ReplaceInvalidChar(frame.elfPath)
           << " [0x" << std::hex << frame.pcAddr << std::dec << "]" << std::endl;
    }
    os.flags(flags);
    return os;
}

std::string RenderHostBacktrace(const std::string &payload, HostBacktraceCache *cache)
{
    if (cache != nullptr) {
        auto it = cache->find(payload);
        if (it != cache->end()) {
            return it->second;
        }
    }
    auto stack = ParseBacktrace(payload);
    if (stack.empty()) {
        return {};
    }
    std::ostringstream output;
    FormatHostBacktrace(output, std::move(stack));
    auto formatted = output.str();
    constexpr std::size_t maxCachedStacks = 32;
    if (cache != nullptr && cache->size() < maxCachedStacks) {
        cache->emplace(payload, formatted);
    }
    return formatted;
}

} // namespace Sanitizer
