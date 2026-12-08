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
#include <gtest/internal/gtest-port.h>
#include <any>
#include <mutex>
#include <string>
#include <vector>

#include "temp_file_guard.h"
#include "core/framework/utility/path.h"

/// 暴露私有成员用于单元测试
#define private public
#include "core/cli_parser.h"
#undef private
#include "core/framework/config_manager.h"

using namespace Sanitizer;

namespace SanitizerTest {

void InvalidParamCheckHelpInfo(const char* invalidInput)
{
    std::vector<const char*> argv = {
        "asan",
        invalidInput
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("Usage"), std::string::npos);
}

TEST(CliParser, pass_help_parameter_expect_get_print_help_info)
{
    std::vector<const char*> argv = {
        "asan",
        "--help"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.printHelpInfo);
}

TEST(CliParser, pass_help_parameter_expect_show_help_info)
{
    std::vector<const char*> argv = {
        "asan",
        "--help"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("Usage"), std::string::npos);
}

TEST(CliParser, pass_version_parameter_expect_get_print_version_info)
{
    std::vector<const char*> argv = {
        "asan",
        "--version"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.printVersionInfo);
}

TEST(CliParser, pass_short_version_parameter_expect_get_print_version_info)
{
    std::vector<const char*> argv = {
        "asan",
        "-V"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.printVersionInfo);
}

TEST(CliParser, pass_deprecated_short_version_parameter_expect_get_print_version_info_and_warning)
{
    std::vector<const char*> argv = {
        "asan",
        "-v"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStderr();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStderr();
    ASSERT_TRUE(cmd.printVersionInfo);
    ASSERT_EQ(capture, "WARNING: '-v' is deprecated; use '-V' instead.\n");
}

TEST(CliParser, pass_version_parameter_expect_show_version_info)
{
    std::vector<const char*> argv = {
        "asan",
        "--version"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
}

TEST(CliParser, set_loglv_warn_parameter_expect_get_loglv_warn)
{
    std::vector<const char*> argv = {
        "asan",
        "--log-level=warn"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.logLv, LogLv::WARN);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
}

TEST(CliParser, invalid_log_level_parameter_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("-log-level=1");
    InvalidParamCheckHelpInfo("-log-level=INFO");
    InvalidParamCheckHelpInfo("-log-level=\n");
}

TEST(CliParser, set_log_file_path_expect_get_same_log_file_path)
{
    std::string logfile = "./test.log";
    std::string logArg = std::string("--log-file=") + logfile;
    std::string parentPath = Path(logfile).Absolute().Parent().ToString();
    chmod(parentPath.c_str(), 0750);
    remove(logfile.c_str());

    std::vector<const char*> argv = {
        "asan",
        logArg.c_str()
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    char resolvedPath[MAX_FILE_PATH_LEN]{0};
    realpath(logfile.c_str(), resolvedPath);
    ASSERT_EQ(cmd.logFile, resolvedPath);
}

TEST(CliParser, pass_empty_prog_name_expect_get_empty_bin_cmd)
{
    std::vector<const char*> argv = {
        "asan"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.cmd.empty());
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
}

TEST(CliParser, enable_mem_check_expect_get_mem_check_mode_and_no_leak_check)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=memcheck"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.leakCheck);
}

TEST(cliParser, pass_tool_initcheck_parameter_expect_init_check_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=initcheck"
    };
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.initCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_FALSE(cmd.config.memCheck);
    EXPECT_EQ(cmd.initcheckAddressSpaceMask, InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
}

TEST(CliParser, initcheck_address_space_accepts_each_space_and_comma_separated_lists)
{
    const std::vector<std::pair<std::string, uint32_t>> cases = {
        {"stack", InitcheckAddressSpaceBit(AddressSpace::PRIVATE)},
        {"gm", InitcheckAddressSpaceBit(AddressSpace::GM)},
        {"ub", InitcheckAddressSpaceBit(AddressSpace::UB)},
        {"l0a", InitcheckAddressSpaceBit(AddressSpace::L0A)},
        {"l0b", InitcheckAddressSpaceBit(AddressSpace::L0B)},
        {"l0c", InitcheckAddressSpaceBit(AddressSpace::L0C)},
        {"l1", InitcheckAddressSpaceBit(AddressSpace::L1)},
        {"stack,gm,ub", InitcheckAddressSpaceBit(AddressSpace::PRIVATE) |
            InitcheckAddressSpaceBit(AddressSpace::GM) | InitcheckAddressSpaceBit(AddressSpace::UB)},
        {"gm,gm", InitcheckAddressSpaceBit(AddressSpace::GM)},
        {"all", INITCHECK_ALL_ADDRESS_SPACES},
        {"stack,all,gm", INITCHECK_ALL_ADDRESS_SPACES},
    };
    for (const auto &item : cases) {
        SCOPED_TRACE(item.first);
        std::vector<const char *> argv{"asan", "--initcheck-address-space", item.first.c_str(), "--tool=initcheck"};
        const auto cmd = CliParser().Parse(argv.size(), const_cast<char **>(argv.data()));
        EXPECT_FALSE(cmd.printHelpInfo);
        EXPECT_TRUE(cmd.config.initCheck);
        EXPECT_EQ(cmd.initcheckAddressSpaceMask, item.second);
    }
}

TEST(CliParser, initcheck_address_space_rejects_empty_unknown_and_malformed_values)
{
    for (const auto *value : {"", ",stack", "stack,", "gm,,ub", "private", "GM", "bt", "unknown",
            "all,unknown", "stack;gm", "stack gm"}) {
        SCOPED_TRACE(value);
        const std::string option = std::string("--initcheck-address-space=") + value;
        std::vector<const char *> argv{"asan", "--tool=initcheck", option.c_str()};
        const auto cmd = CliParser().Parse(argv.size(), const_cast<char **>(argv.data()));
        EXPECT_TRUE(cmd.printHelpInfo);
    }
}

TEST(CliParser, initcheck_address_space_does_not_enable_initcheck_for_other_tools)
{
    std::vector<const char *> argv{"asan", "--tool=racecheck", "--initcheck-address-space=gm,l1"};
    const auto cmd = CliParser().Parse(argv.size(), const_cast<char **>(argv.data()));
    EXPECT_FALSE(cmd.printHelpInfo);
    EXPECT_TRUE(cmd.config.raceCheck);
    EXPECT_FALSE(cmd.config.initCheck);
}

TEST(CliParser, enable_race_check_expect_get_race_check_mode_and_no_leak_check)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=racecheck"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.raceCheck);
    ASSERT_FALSE(cmd.config.defaultCheck);
    ASSERT_FALSE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.leakCheck);
}

TEST(cliParser, pass_tool_initcheck_and_memcheck_expect_only_two_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=initcheck",
        "--tool=memcheck"
    };
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.initCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
}

TEST(cliParser, pass_tool_racecheck_and_memcheck_expect_only_two_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=racecheck",
        "--tool=memcheck"
    };
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.raceCheck);
}

TEST(cliParser, pass_tool_racecheck_and_initcheck_expect_only_two_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=racecheck",
        "--tool=initcheck"
    };
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.initCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_FALSE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.raceCheck);
}

TEST(cliParser, pass_three_tools_expect_all_modes_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=racecheck",
        "--tool=initcheck",
        "--tool=memcheck"
    };
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.initCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.raceCheck);
}

TEST(CliParser, invalid_tool_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--tool=a");
    InvalidParamCheckHelpInfo("--tool=1");
    InvalidParamCheckHelpInfo("--tool=\x1b[D");
}

TEST(CliParser, enable_mem_check_and_leak_check_expect_get_mem_check_and_leak_check_mode)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=memcheck",
        "--leak-check=yes"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.leakCheck);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(CliParser, disable_leak_check_expect_get_leak_check_mode_dsiabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--leak-check=no"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.leakCheck);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(CliParser, invalid_leak_check_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--leak-check=n");
    InvalidParamCheckHelpInfo("--leak-check=1");
    InvalidParamCheckHelpInfo("--leak-check=\u007F");
}

TEST(cliParser, pass_invalid_tool_parameter_expect_print_help_info)
{
    std::vector<const char*> argv = {
        "asan",
        "--tool=unknown-tool"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.printHelpInfo);
}

TEST(cliParser, pass_check_device_heap_parameter_expect_check_device_heap_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-device-heap=yes"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.checkDeviceHeap);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(cliParser, disable_check_device_heap_expect_check_device_heap_mode_disabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-device-heap=no"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.checkDeviceHeap);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(CliParser, invalid_check_device_heap_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--check-device-heap=y");
    InvalidParamCheckHelpInfo("--check-device-heap=1");
    InvalidParamCheckHelpInfo("--check-device-heap=\u0008");
}

TEST(cliParser, pass_check_cann_heap_parameter_expect_check_cann_heap_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-cann-heap=yes"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.checkCannHeap);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(cliParser, disable_check_cann_heap_expect_check_cann_heap_mode_disabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-cann-heap=no"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.checkCannHeap);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(CliParser, invalid_check_cann_heap_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--check_cann_heap=Y");
    InvalidParamCheckHelpInfo("--check_cann_heap=0");
    InvalidParamCheckHelpInfo("--check_cann_heap=\x08");
}

TEST(cliParser, pass_check_unused_memory_parameter_expect_check_unused_memory_mode_enabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-unused-memory=yes"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_TRUE(cmd.config.checkUnusedMemory);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(cliParser, disable_check_unused_memory_parameter_expect_check_unused_memory_mode_disabled)
{
    std::vector<const char*> argv = {
        "asan",
        "--check-unused-memory=no"
    };
    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.checkUnusedMemory);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
}

TEST(CliParser, invalid_check_unused_memory_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--check-unused-memory=NO");
    InvalidParamCheckHelpInfo("--check-unused-memory=1");
    InvalidParamCheckHelpInfo("--check-unused-memory=\r");
}

TEST(CliParser, pass_test_as_prog_expect_get_bin_cmd_test)
{
    std::vector<const char*> argv = {
        "asan",
        "test"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_FALSE(cmd.cmd.empty());
    ASSERT_EQ(cmd.cmd[0], "test");
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_FALSE(cmd.config.initCheck);
    ASSERT_FALSE(cmd.config.raceCheck);
    ASSERT_FALSE(cmd.config.leakCheck);
    ASSERT_FALSE(cmd.config.checkDeviceHeap);
    ASSERT_FALSE(cmd.config.checkCannHeap);
}

TEST(CliParser, pass_empty_prog_expect_get_no_program_error)
{
    std::vector<const char*> argv = {
        "asan"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("ERROR: no program specified"), std::string::npos);
}

TEST(CliParser, pass_not_exist_prog_expect_not_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "not_exist"
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("from PATH environment FAILED"), std::string::npos);
}

namespace {
std::string GetProgParseRslt(mode_t mode) {
    std::string tempFile = "./sanitizer_test";
    TempFileGuard guard(tempFile);
    ChangeMode(tempFile, mode);

    std::vector<const char*> argv = {
        "asan",
        tempFile.c_str()
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    return capture;
}

std::string GetProgParseRsltWithArgs(const std::vector<std::string>& extraArgs, mode_t mode = 0755) {
    std::string tempFile = "./sanitizer_test";
    TempFileGuard guard(tempFile);
    ChangeMode(tempFile, mode);

    std::vector<const char*> argv = {
        "asan"
    };
    for (const auto& arg : extraArgs) {
        argv.push_back(arg.c_str());
    }
    argv.push_back(tempFile.c_str());

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    return capture;
}
}

const char *INIT_CHECK_BLOCK_ID_CONFLICT_ERROR = "ERROR: CANNOT specify both '--tool=initcheck' and '--block-id=<id>'";

TEST(CliParser, enable_initcheck_and_block_id_expect_conflict_error)
{
    std::vector<std::string> args = {
        "--tool=initcheck",
        "--block-id=1"
    };
    std::string capture = GetProgParseRsltWithArgs(args);
    ASSERT_NE(capture.find(INIT_CHECK_BLOCK_ID_CONFLICT_ERROR), std::string::npos) << capture;
}

TEST(CliParser, enable_initcheck_without_block_id_expect_no_conflict_error)
{
    std::vector<std::string> args = {
        "--tool=initcheck"
    };
    std::string capture = GetProgParseRsltWithArgs(args);
    ASSERT_EQ(capture.find(INIT_CHECK_BLOCK_ID_CONFLICT_ERROR), std::string::npos) << capture;
}

TEST(CliParser, enable_block_id_without_initcheck_expect_no_conflict_error)
{
    std::vector<std::string> args = {
        "--block-id=1"
    };
    std::string capture = GetProgParseRsltWithArgs(args);
    ASSERT_EQ(capture.find(INIT_CHECK_BLOCK_ID_CONFLICT_ERROR), std::string::npos) << capture;
}

TEST(CliParser, enable_initcheck_and_zero_block_id_expect_conflict_error)
{
    std::vector<std::string> args = {
        "--tool=initcheck",
        "--block-id=0"
    };
    std::string capture = GetProgParseRsltWithArgs(args);
    ASSERT_NE(capture.find(INIT_CHECK_BLOCK_ID_CONFLICT_ERROR), std::string::npos) << capture;
}

TEST(CliParser, enable_initcheck_with_other_tools_and_block_id_expect_conflict_error)
{
    std::vector<std::string> args = {
        "--tool=initcheck",
        "--tool=memcheck",
        "--tool=racecheck",
        "--block-id=1"
    };
    std::string capture = GetProgParseRsltWithArgs(args);
    ASSERT_NE(capture.find(INIT_CHECK_BLOCK_ID_CONFLICT_ERROR), std::string::npos) << capture;
}

TEST(CliParser, pass_prog_with_good_perms_expect_no_error)
{
    mode_t modeToTest = 0;
    std::string && capture = GetProgParseRslt(modeToTest);
    ASSERT_EQ(capture.find("write permission"), std::string::npos);
    modeToTest = 0104;
    capture = GetProgParseRslt(modeToTest);
    ASSERT_EQ(capture.find("write permission"), std::string::npos);
    modeToTest = 0755;
    capture = GetProgParseRslt(modeToTest);
    ASSERT_EQ(capture.find("write permission"), std::string::npos);
}

TEST(CliParser, pass_prog_of_soft_link_expect_no_error)
{
    std::string tempFile = "./sanitizer_test";
    TempFileGuard guard(tempFile);
    std::string tempLinkFile = "./san_soft_link";
    symlink(tempFile.c_str(), tempLinkFile.c_str());

    std::vector<const char*> argv = {
        "asan",
        tempLinkFile.c_str()
    };

    /// Reset getopt states
    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    remove(tempLinkFile.c_str());
}

TEST(CliParser, set_max_debuglog_size_expect_correct_parse)
{
    std::vector<const char*> argv = {
        "asan",
        "--max-debuglog-size=10"
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(capture.find("is invalid, range: 1-10240 (MB), default:1024 (MB)"), std::string::npos);
}

TEST(CliParser, set_max_debuglog_size_out_of_range_expect_alarm)
{
    std::vector<const char*> argv = {
        "asan",
        "--max-debuglog-size=10241"
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("is invalid. range: 1-10240 (MB), default:1024 (MB)"), std::string::npos);
}

TEST(CliParser, invalid_max_debuglog_size_expect_show_help_info)
{
    InvalidParamCheckHelpInfo("--max-debuglog-size=10MB");
    InvalidParamCheckHelpInfo("--max-debuglog-size=10mb");
    InvalidParamCheckHelpInfo("--max-debuglog-size=\t");
}

TEST(CliParser, invalid_single_dash_option_expect_one_error)
{
    std::vector<const char*> argv = {
        "asan",
        "-log-file=log.txt"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    const char *errorStr = "unrecognized command";
    size_t pos = capture.find(errorStr);
    ASSERT_NE(pos, std::string::npos) << capture;
    pos = capture.find(errorStr, pos + 1);
    ASSERT_EQ(pos, std::string::npos);
}

TEST(CliParser, invalid_small_block_id_expect_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--block-id=-1"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("param 'block-id' contains invalid characters and is ignored"), std::string::npos);
}

TEST(CliParser, invalid_large_block_id_expect_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--block-id=201"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("--block-id param is invalid. range: [0, 200]"), std::string::npos);
}

TEST(CliParser, valid_block_id_expect_not_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--block-id=0"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(capture.find("--block-id param is invalid. range: [0, 200]"), std::string::npos);
}

TEST(CliParser, invalid_small_cache_size_expect_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--cache-size=0"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("--cache-size param is invalid. range: [1, 8192]"), std::string::npos);
}

TEST(CliParser, invalid_large_cache_size_expect_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--cache-size=8193"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("--cache-size param is invalid. range: [1, 8192]"), std::string::npos);
}

TEST(CliParser, valid_cache_size_expect_not_found_error)
{
    std::vector<const char*> argv = {
        "asan",
        "--cache-size=1"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(capture.find("--cache-size param is invalid. range: [1, 8192]"), std::string::npos);
}

TEST(CliParser, pass_valid_kernel_name_expect_ok)
{
    std::vector<const char*> argv = {
        "asan",
        "--kernel-name=Add"
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(capture.find("--kernel-name param is invalid."), std::string::npos);
}

TEST(CliParser, pass_long_kernel_name_expect_error)
{
    std::string longName;
    for (int i = 0; i < KERNEL_NAME_MAX; i ++) {
        longName.append("a");
    }
    std::string param = "--kernel-name=" + longName;
    std::vector<const char*> argv = {
        "asan",
        param.c_str(),
    };

    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("--kernel-name param is invalid."), std::string::npos);
}

// 测试场景：未传入 launch 次数窗口参数
// 测试预期：skip 和 count 均为 0，count 的 0 表示不限
TEST(CliParser, omit_launch_window_options_expect_default_values)
{
    std::vector<const char*> argv = {"mssanitizer"};
    optind = 0;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.launchSkip, 0U);
    ASSERT_EQ(cmd.config.launchCount, 0U);
}

// 测试场景：同时传入名称、跳过次数和检测次数
// 测试预期：配置字段保持输入值，供后续配置下发使用
TEST(CliParser, parse_launch_window_options_expect_preserve_configuration)
{
    std::vector<const char*> argv = {"mssanitizer", "--kernel-name=Range", "--launch-skip=2", "--launch-count=3"};
    optind = 0;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_STREQ(cmd.config.kernelName, "Range");
    ASSERT_EQ(cmd.config.launchSkip, 2U);
    ASSERT_EQ(cmd.config.launchCount, 3U);
}

// 测试场景：launch 窗口参数等于 INT64_MAX
// 测试预期：边界值按 uint64_t 配置保存且不截断
TEST(CliParser, parse_launch_window_int64_max_expect_preserve_value)
{
    std::vector<const char*> argv = {"mssanitizer", "--launch-skip=9223372036854775807",
        "--launch-count=9223372036854775807"};
    optind = 0;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    constexpr uint64_t maxValue = static_cast<uint64_t>(INT64_MAX);
    ASSERT_EQ(cmd.config.launchSkip, maxValue);
    ASSERT_EQ(cmd.config.launchCount, maxValue);
}

// 测试场景：launch-count 显式传入 0，后面跟有可执行程序
// 测试预期：参数解析失败并要求显示帮助，不能把目标程序纳入启动命令
TEST(CliParser, launch_count_zero_expect_reject_before_target_command)
{
    std::vector<const char*> argv = {"mssanitizer", "--launch-count=0", "./must_not_start"};
    optind = 0;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    const std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_TRUE(cmd.cmd.empty());
    ASSERT_NE(capture.find("--launch-count param is invalid"), std::string::npos);
}

// 测试场景：launch 参数超过 INT64_MAX
// 测试预期：参数解析失败，不保存截断后的数字
TEST(CliParser, launch_window_value_over_int64_max_expect_reject)
{
    std::vector<const char*> argv = {"mssanitizer", "--launch-skip=9223372036854775808"};
    optind = 0;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    const std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_NE(capture.find("--launch-skip param is invalid"), std::string::npos);
    ASSERT_EQ(cmd.config.launchSkip, 0U);
}

// 测试场景：launch-skip 传入负数，后面跟有可执行程序
// 测试预期：参数解析失败且目标命令未进入启动路径
TEST(CliParser, launch_skip_negative_expect_reject_before_target_command)
{
    std::vector<const char*> argv = {"mssanitizer", "--launch-skip=-1", "./must_not_start"};
    optind = 0;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    const std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_TRUE(cmd.cmd.empty());
    ASSERT_NE(capture.find("--launch-skip param is invalid"), std::string::npos);
}

// 测试场景：launch-count 含有合法数字前缀和非法尾缀
// 测试预期：完整字符串校验失败，不接受数字前缀
TEST(CliParser, launch_count_trailing_characters_expect_reject)
{
    std::vector<const char*> argv = {"mssanitizer", "--launch-count=2x"};
    optind = 0;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    const std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_NE(capture.find("--launch-count param is invalid"), std::string::npos);
}

TEST(CliParser, no_set_full_backtrace_parameter_expect_get_full_backtrace_false)
{
    std::vector<const char*> argv = {
        "asan"
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_FALSE(cmd.config.isPrintFullStack);
}

TEST(CliParser, set_full_backtrace_parameter_expect_get_full_backtrace_true)
{
    std::vector<const char*> argv = {
        "asan",
        "--full-backtrace=yes"
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.isPrintFullStack);
}

TEST(CliParser, do_not_set_demangle_mode_expect_get_default_demangle_mode_is_full_demangled_name)
{
    std::vector<const char*> argv = {
        "mssanitizer",
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.demangleMode, DemangleMode::FULL_DEMANGLED_NAME);
}

TEST(CliParser, set_demangle_mode_parameter_expect_get_correct_demangle_mode)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--demangle",
        "full"
    };

    CliParser cliParser;

    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.demangleMode, DemangleMode::FULL_DEMANGLED_NAME);

    argv[2] = "simple";
    cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.demangleMode, DemangleMode::SIMPLE_DEMANGLED_NAME);

    argv[2] = "no";
    cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.demangleMode, DemangleMode::MANGLED_NAME);
}

TEST(CliParser, set_invalid_demangle_mode_parameter_expect_print_help)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--demangle",
        "invalid"
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.printHelpInfo);
}

TEST(CliParser, set_check_cross_npu_races_yes_expect_get_check_cross_npu_races_true)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--check-cross-npu-races=yes"
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.checkCrossNpuRaces);
}

TEST(CliParser, do_not_set_padding_expect_get_default_value)
{
    std::vector<const char*> argv = {
        "mssanitizer",
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, GM_BUFFER_GUARD_DFT_SIZE);
}

TEST(CliParser, set_padding_no_expect_get_valid_value)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--padding=64"  // 有效范围 32 - 1024
    };
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 64);

    std::vector<const char*> argv2 = {
        "mssanitizer",
        "--padding=1024"
    };
    cmd = cliParser.Parse(argv2.size(), const_cast<char**>(argv2.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 1024);

    std::vector<const char*> argv3 = {
        "mssanitizer",
        "--padding=32"
    };
    cmd = cliParser.Parse(argv3.size(), const_cast<char**>(argv3.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 32);
}

TEST(CliParser, set_invalid_padding_expect_get_default_value)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--padding=31"  // 有效范围 32 - 1024
    };
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 32);

    std::vector<const char*> argv2 = {
        "mssanitizer",
        "--padding=1025"
    };
    cmd = cliParser.Parse(argv2.size(), const_cast<char**>(argv2.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 32);

    std::vector<const char*> argv3 = {
        "mssanitizer",
        "--padding=a"
    };
    cmd = cliParser.Parse(argv3.size(), const_cast<char**>(argv3.data()));
    ASSERT_EQ(cmd.config.gmBufferGuardSize, 32);
}

TEST(CliParser, set_check_cross_npu_races_no_expect_get_check_cross_npu_races_false)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--check-cross-npu-races=no"
    };

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_FALSE(cmd.config.checkCrossNpuRaces);
}

TEST(CliParser, set_check_dcci_yes_expect_get_check_dcci_true) {
    std::vector<const char *> argv = {"mssanitizer", "--check-dcci=yes"};

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_TRUE(cmd.config.checkDcci);
}

TEST(CliParser, set_check_dcci_no_expect_get_check_dcci_false) {
    std::vector<const char *> argv = {"mssanitizer", "--check-dcci=no"};

    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_FALSE(cmd.config.checkDcci);
}
TEST(CliParser, set_trace_non_default_spr_reg_vector_expect_trace_enabled_and_log_level_info)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--trace-non-default-spr-reg=vector"
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_NE(capture.find("automatically sets to INFO"), std::string::npos);
}

TEST(CliParser, set_trace_non_default_spr_reg_with_log_level_warn_expect_log_level_overridden_to_info)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--log-level=warn",
        "--trace-non-default-spr-reg=vector"
    };

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
    ASSERT_TRUE(cmd.config.memCheck);
}

TEST(CliParser, set_trace_non_default_spr_reg_invalid_mode_expect_print_help)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--trace-non-default-spr-reg=invalid"
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_FALSE(cmd.config.traceNonDefaultSprReg);
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_NE(capture.find("only vector MODE is supported now"), std::string::npos);
}

TEST(CliParser, set_trace_non_default_spr_reg_empty_expect_print_help)
{
    std::vector<const char*> argv = {
        "mssanitizer",
        "--trace-non-default-spr-reg="
    };

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_FALSE(cmd.config.traceNonDefaultSprReg);
    ASSERT_TRUE(cmd.printHelpInfo);
}

TEST(CliParser, default_config_expect_trace_non_default_spr_reg_false)
{
    std::vector<const char*> argv = {
        "mssanitizer"
    };

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char**>(argv.data()));
    ASSERT_FALSE(cmd.config.traceNonDefaultSprReg);
}

TEST(CliParser, trace_non_default_spr_reg_with_log_level_error_expect_overridden_to_info) {
    std::vector<const char *> argv = {"mssanitizer", "--log-level=error", "--trace-non-default-spr-reg=vector"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
}

TEST(CliParser, trace_non_default_spr_reg_before_log_level_expect_log_level_info) {
    std::vector<const char *> argv = {"mssanitizer", "--trace-non-default-spr-reg=vector", "--log-level=warn"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
}

TEST(CliParser, trace_non_default_spr_reg_with_racecheck_expect_both_enabled) {
    std::vector<const char *> argv = {
        "mssanitizer", "--tool=memcheck", "--tool=racecheck", "--trace-non-default-spr-reg=vector"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_TRUE(cmd.config.raceCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
}

TEST(CliParser, trace_non_default_spr_reg_with_leak_check_expect_both_enabled) {
    std::vector<const char *> argv = {"mssanitizer", "--leak-check=yes", "--trace-non-default-spr-reg=vector"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_TRUE(cmd.config.traceNonDefaultSprReg);
    ASSERT_TRUE(cmd.config.leakCheck);
    ASSERT_TRUE(cmd.config.defaultCheck);
    ASSERT_TRUE(cmd.config.memCheck);
    ASSERT_EQ(cmd.logLv, LogLv::INFO);
}

TEST(CliParser, trace_non_default_spr_reg_uppercase_vector_expect_print_help) {
    std::vector<const char *> argv = {"mssanitizer", "--trace-non-default-spr-reg=VECTOR"};

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_FALSE(cmd.config.traceNonDefaultSprReg);
    ASSERT_TRUE(cmd.printHelpInfo);
}

TEST(CliParser, not_set_error_exitcode_expect_default_zero) {
    std::vector<const char *> argv = {"mssanitizer"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 0);
}

TEST(CliParser, set_error_exitcode_expect_get_value) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=5"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 5);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_zero_expect_not_print_help) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=0"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 0);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_max_value_expect_get_value) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=255"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 255);
}

TEST(CliParser, set_error_exitcode_256_expect_truncated_to_zero) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=256"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 0);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_300_expect_truncated_to_44) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=300"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 44);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_large_value_expect_truncated) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=2147483648"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 0);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_non_number_expect_print_help) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=abc"};

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_NE(capture.find("--error-exitcode param is invalid"), std::string::npos);
}

TEST(CliParser, set_error_exitcode_minus_two_expect_truncated_to_254) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=-2"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 254);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_minus_one_expect_truncated_to_255) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=-1"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 255);
    ASSERT_FALSE(cmd.printHelpInfo);
}

TEST(CliParser, set_error_exitcode_mixed_sign_expect_print_help) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=5-3"};

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_TRUE(cmd.printHelpInfo);
    ASSERT_NE(capture.find("--error-exitcode param is invalid"), std::string::npos);
}

TEST(CliParser, set_error_exitcode_twice_expect_last_value_wins) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=3", "--error-exitcode=9"};

    optind = 1;
    CliParser cliParser;
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    ASSERT_EQ(cmd.errorExitCode, 9);
}

TEST(CliParser, set_error_exitcode_one_expect_no_warning_output) {
    std::vector<const char *> argv = {"mssanitizer", "--error-exitcode=1"};

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    UserCommand cmd = cliParser.Parse(argv.size(), const_cast<char **>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_EQ(cmd.errorExitCode, 1);
    ASSERT_EQ(capture.find("WARNING"), std::string::npos);
}

TEST(CliParser, help_info_expect_contains_error_exitcode) {
    std::vector<const char *> argv = {"mssanitizer", "--help"};

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    cliParser.Interpretor(argv.size(), const_cast<char **>(argv.data()));
    std::string capture = testing::internal::GetCapturedStdout();
    ASSERT_NE(capture.find("--error-exitcode"), std::string::npos);
}

namespace {
int32_t RunInterpretorForExitCode(const std::vector<std::string> &args, std::string *output = nullptr) {
    std::vector<const char *> argv = {"mssanitizer"};
    for (const auto &arg : args) {
        argv.push_back(arg.c_str());
    }

    optind = 1;
    CliParser cliParser;
    testing::internal::CaptureStdout();
    int32_t exitCode = cliParser.Interpretor(argv.size(), const_cast<char **>(argv.data()));
    const auto captured = testing::internal::GetCapturedStdout();
    if (output != nullptr) {
        *output = captured;
    }
    return exitCode;
}
}

class InitcheckCliTest : public testing::Test {
protected:
    void SetUp() override { savedMask_ = ConfigManager::Instance().GetInitcheckAddressSpaceMask(); }
    void TearDown() override { ConfigManager::Instance().SetInitcheckAddressSpaceMask(savedMask_); }
    uint32_t savedMask_{};
};

TEST_F(InitcheckCliTest, interpretor_applies_explicit_space_and_restores_default_with_one_notice)
{
    ConfigManager::Instance().SetInitcheckAddressSpaceMask(INITCHECK_ALL_ADDRESS_SPACES);
    std::string output;
    EXPECT_EQ(RunInterpretorForExitCode(
        {"--tool=initcheck", "--initcheck-address-space=gm", "/bin/true"}, &output), 0);
    EXPECT_EQ(ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckAddressSpaceBit(AddressSpace::GM));
    EXPECT_EQ(output.find("initcheck now defaults to stack"), std::string::npos);

    EXPECT_EQ(RunInterpretorForExitCode({"--tool=initcheck", "/bin/true"}, &output), 0);
    EXPECT_EQ(ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckAddressSpaceBit(AddressSpace::PRIVATE));
    const std::string notice = "initcheck now defaults to stack";
    const auto first = output.find(notice);
    ASSERT_NE(first, std::string::npos) << output;
    EXPECT_EQ(output.find(notice, first + notice.size()), std::string::npos);
    EXPECT_NE(output.find("--initcheck-address-space=all for previous behavior"), std::string::npos);
}

TEST_F(InitcheckCliTest, default_notice_is_suppressed_for_explicit_selection_other_tools_and_early_returns)
{
    const std::vector<std::pair<std::vector<std::string>, int32_t>> cases = {
        {{"--tool=initcheck", "--initcheck-address-space=stack", "/bin/true"}, 0},
        {{"--tool=memcheck", "/bin/true"}, 0},
        {{"--tool=initcheck", "--help"}, 0},
        {{"--tool=initcheck", "--initcheck-address-space=invalid", "/bin/true"}, 255},
        {{"--tool=initcheck", "./not_exist_sanitizer_program"}, 1},
    };
    for (const auto &item : cases) {
        std::string output;
        EXPECT_EQ(RunInterpretorForExitCode(item.first, &output), item.second);
        EXPECT_EQ(output.find("initcheck now defaults to stack"), std::string::npos) << output;
    }
}

TEST(CliParser, memcheck_suboptions_are_disabled_without_memcheck_and_preserved_with_memcheck)
{
    const std::vector<std::pair<const char *, bool Config::*>> options = {
        {"--leak-check=yes", &Config::leakCheck},
        {"--check-device-heap=yes", &Config::checkDeviceHeap},
        {"--check-cann-heap=yes", &Config::checkCannHeap},
        {"--check-unused-memory=yes", &Config::checkUnusedMemory},
        {"--trace-non-default-spr-reg=vector", &Config::traceNonDefaultSprReg},
    };
    for (const std::string tool : {"initcheck", "racecheck", "synccheck", "memcheck"}) {
        for (const auto &option : options) {
            SCOPED_TRACE(tool + " " + option.first);
            const auto toolArg = "--tool=" + tool;
            std::vector<const char *> argv{"mssanitizer", toolArg.c_str(), option.first};
            optind = 1;
            testing::internal::CaptureStdout();
            const auto cmd = CliParser().Parse(argv.size(), const_cast<char **>(argv.data()));
            const auto output = testing::internal::GetCapturedStdout();
            EXPECT_FALSE(cmd.printHelpInfo);
            EXPECT_EQ(cmd.config.*(option.second), tool == "memcheck");
            if (tool != "memcheck") {
                EXPECT_FALSE(cmd.config.leakCheck);
                EXPECT_FALSE(cmd.config.checkDeviceHeap);
                EXPECT_FALSE(cmd.config.checkCannHeap);
                EXPECT_FALSE(cmd.config.checkUnusedMemory);
                EXPECT_FALSE(cmd.config.traceNonDefaultSprReg);
                EXPECT_NE(output.find("otherwise"), std::string::npos);
            }
        }
    }
}

TEST(CliParser, invalid_tool_argument_expect_invalid_argument_exit_code) {
    ASSERT_EQ(RunInterpretorForExitCode({"--tool=abc"}), 255);
}

TEST(CliParser, invalid_error_exitcode_argument_expect_invalid_argument_exit_code) {
    ASSERT_EQ(RunInterpretorForExitCode({"--error-exitcode=abc"}), 255);
}

TEST(CliParser, no_program_specified_expect_invalid_argument_exit_code) {
    ASSERT_EQ(RunInterpretorForExitCode({}), 255);
}

TEST(CliParser, program_not_found_expect_launch_error_exit_code) {
    ASSERT_EQ(RunInterpretorForExitCode({"./not_exist_sanitizer_program"}), 1);
    ASSERT_EQ(RunInterpretorForExitCode({"not_exist_sanitizer_command"}), 1);
}

TEST(CliParser, no_execute_permission_expect_launch_error_exit_code) {
    std::string tempFile = "./sanitizer_test_no_exec";
    TempFileGuard guard(tempFile);
    ChangeMode(tempFile, 0644);

    ASSERT_EQ(RunInterpretorForExitCode({tempFile}), 1);
}

TEST(CliParser, conflicting_heap_options_expect_invalid_argument_exit_code) {
    std::string tempFile = "./sanitizer_test_conflict";
    TempFileGuard guard(tempFile);
    ChangeMode(tempFile, 0755);

    ASSERT_EQ(RunInterpretorForExitCode({"--check-cann-heap=yes", "--check-device-heap=yes", tempFile}), 255);
}

TEST(CliParser, invalid_argument_before_help_expect_invalid_argument_exit_code) {
    // --help 出现在非法参数之后：Parse 遇错即返回，不可因原始 argv 里有 help 而吞掉参数错误
    ASSERT_EQ(RunInterpretorForExitCode({"--error-exitcode=abc", "--help"}), 255);
}

TEST(CliParser, program_help_argument_before_invalid_option_expect_invalid_argument_exit_code) {
    // -h 属于用户程序参数：不得把后续的参数错误吞成 0
    ASSERT_EQ(RunInterpretorForExitCode({"--tool=abc", "./prog", "-h"}), 255);
}

TEST(CliParser, help_requested_expect_zero_exit_code) { ASSERT_EQ(RunInterpretorForExitCode({"--help"}), 0); }

TEST(CliParser, version_requested_expect_zero_exit_code) { ASSERT_EQ(RunInterpretorForExitCode({"--version"}), 0); }
}
