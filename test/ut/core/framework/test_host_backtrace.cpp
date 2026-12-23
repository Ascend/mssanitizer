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
#include <sstream>
#include <unordered_set>

#include "host_backtrace.h"
#include "mem_error_def.h"

using namespace Sanitizer;

TEST(HostBacktrace, parse_frames_expect_demangled_function_and_elf_offset)
{
    auto stack = ParseBacktrace("/tmp/app(_ZN4demo5AllocEv+0x20) [0x1234]\t0x234\n"
        "/lib/libc.so(malloc+0x10) [0xabcd]\n");
    ASSERT_EQ(stack.size(), 2U);
    EXPECT_EQ(stack[0].elfPath, "/tmp/app");
    EXPECT_EQ(stack[0].function, "demo::Alloc()");
    EXPECT_TRUE(stack[0].hasPcOffset);
    EXPECT_EQ(stack[0].pcOffset, 0x20U);
    EXPECT_EQ(stack[0].pcAddr, 0x1234U);
    EXPECT_TRUE(stack[0].hasSymbolizerPc);
    EXPECT_EQ(stack[0].symbolizerPc, 0x234U);
    EXPECT_EQ(stack[1].function, "malloc");
    EXPECT_FALSE(stack[1].hasSymbolizerPc);
}

TEST(HostBacktrace, unknown_symbol_and_failed_demangle_expect_keep_address_and_name)
{
    auto stack = ParseBacktrace("/tmp/app(+0x100) [0x1234]\n"
        "/tmp/app(not_a_mangled_name+0x10) [0x1244]\n/lib/libc.so [0x1254]");
    ASSERT_EQ(stack.size(), 3U);
    EXPECT_TRUE(stack[0].function.empty());
    EXPECT_EQ(stack[0].pcOffset, 0x100U);
    EXPECT_EQ(stack[1].function, "not_a_mangled_name");
    EXPECT_EQ(stack[2].elfPath, "/lib/libc.so");
    EXPECT_FALSE(stack[2].hasPcOffset);
    EXPECT_EQ(stack[2].pcAddr, 0x1254U);
}

TEST(HostBacktrace, malformed_and_oversized_frames_expect_skip_without_throwing)
{
    for (const char *line : {"", "invalid", "/tmp/app(foo+0x) [0x1]",
        "/tmp/app(foo+0x2) [bad]", "/tmp/app(foo+0x2) [0x1", "/tmp/app(foo+0x2 [0x1]",
        "/tmp/app(foo+0x2) [0x1]\tbad", "/tmp/app(foo+0x10000000000000000) [0x1]"}) {
        EXPECT_TRUE(ParseBacktrace(line).empty()) << line;
    }
    EXPECT_TRUE(ParseBacktrace(std::string(MAX_HOST_BACKTRACE_SIZE + 1, 'x')).empty());
    EXPECT_EQ(ParseBacktrace("invalid\n/tmp/app(main+0x1) [0x42]\n").size(), 1U);
}

TEST(HostBacktrace, format_valid_frames_expect_continuous_indices_and_hex_addresses)
{
    auto stack = ParseBacktrace("/tmp/app(main+0x10) [0x42]\ninvalid\n/tmp/app(+0xfd4) [0x1234]\n"
        "/tmp/app(zero+0) [0x44]\n/tmp/app(before-0x2) [0x46]");
    ASSERT_EQ(stack.size(), 4U);
    stack[0].fileName = "main.cpp";
    stack[0].line = 12;
    std::ostringstream output;
    output << std::hex << std::showbase;
    FormatHostBacktrace(output, std::move(stack));
    EXPECT_EQ(output.str(),
        "======      #0 main[+0x10] at main.cpp:12\n"
        "======            in /tmp/app [0x42]\n"
        "======      #1 [0xfd4]\n"
        "======            in /tmp/app [0x1234]\n"
        "======      #2 zero[+0x0]\n"
        "======            in /tmp/app [0x44]\n"
        "======      #3 before[-0x2]\n"
        "======            in /tmp/app [0x46]\n");
}

TEST(HostBacktrace, all_host_memory_errors_expect_stack_in_report)
{
    for (auto type : {MemErrorType::ILLEGAL_ADDR_READ, MemErrorType::ILLEGAL_ADDR_WRITE,
        MemErrorType::ILLEGAL_FREE, MemErrorType::MEM_LEAK, MemErrorType::MEM_UNUSED}) {
        ErrorMsg msg;
        msg.SetType(type, AddressSpace::GM, 0x1000);
        msg.auxData.nBadBytes = 32;
        msg.auxData.serialNo = 7;
        msg.auxData.fileName = "legacy.cpp";
        msg.auxData.lineNo = 42;
        msg.auxData.backtrace = "/tmp/app(_ZN4demo5AllocEv+0x20) [0x1234]";
        std::ostringstream output;
        output << ReducedErrorMsg{msg, {}, {}, {}};
        EXPECT_NE(output.str().find("host backtrace (serialNo:7)"), std::string::npos);
        EXPECT_NE(output.str().find("#0 demo::Alloc()[+0x20]"), std::string::npos);
        EXPECT_NE(output.str().find("legacy.cpp:42"), std::string::npos);
        if (type == MemErrorType::MEM_LEAK) {
            EXPECT_NE(output.str().find("allocated in host backtrace"), std::string::npos);
        }
    }
}

TEST(HostBacktrace, absent_or_invalid_payload_expect_classic_location)
{
    ErrorMsg msg;
    msg.auxData.fileName = "legacy.cpp";
    msg.auxData.lineNo = 42;
    for (const char *payload : {"", "invalid frame"}) {
        msg.auxData.backtrace = payload;
        std::ostringstream output;
        PrintLocationInfo(output, msg);
        EXPECT_NE(output.str().find("code in legacy.cpp:42"), std::string::npos);
        EXPECT_EQ(output.str().find("host backtrace"), std::string::npos);
    }
}

TEST(HostBacktrace, different_host_call_sites_expect_distinct_error_keys)
{
    ErrorMsg first;
    first.SetType(MemErrorType::ILLEGAL_ADDR_READ, AddressSpace::GM, 0x1000);
    first.auxData.backtrace = "/tmp/app(first+0x1) [0x10]";
    ErrorMsg second = first;
    second.auxData.backtrace = "/tmp/app(second+0x1) [0x20]";
    std::unordered_set<ErrorMsg, ErrorMsg, ErrorMsg> errors;
    errors.insert(first);
    errors.insert(second);
    EXPECT_EQ(errors.size(), 2U);
}

TEST(HostBacktrace, host_backtrace_and_device_pc_expect_both_locations)
{
    ErrorMsg msg;
    msg.auxData.serialNo = 9;
    msg.auxData.pc = 0x65c;
    msg.auxData.backtrace = "/tmp/app(launch+0x10) [0x1234]";
    std::ostringstream output;
    PrintLocationInfo(output, msg);
    EXPECT_NE(output.str().find("code in host backtrace (serialNo:9)"), std::string::npos);
    EXPECT_NE(output.str().find("#0 launch[+0x10]"), std::string::npos);
    EXPECT_NE(output.str().find("code in pc current 0x65c (serialNo:9)"), std::string::npos);
}

TEST(HostBacktrace, missing_elf_path_expect_keep_frame_without_source)
{
    auto rendered = RenderHostBacktrace("/nonexistent/missing.so(foo+0x10) [0x1234]\t0x10\n", nullptr);
    EXPECT_NE(rendered.find("#0 foo[+0x10]"), std::string::npos);
    EXPECT_NE(rendered.find("in /nonexistent/missing.so [0x1234]"), std::string::npos);
    EXPECT_EQ(rendered.find(" at "), std::string::npos);
}
