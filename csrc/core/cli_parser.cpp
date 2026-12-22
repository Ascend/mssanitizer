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


#include "cli_parser.h"

#include <getopt.h>
#include <iostream>
#include <map>
#include <sys/stat.h>
#include <unistd.h>
#include <iterator>
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <dlfcn.h>
#include <csignal>
#include <cstring>
#include <limits>

#include "cli_logo.h"
#include "core/framework/config.h"
#include "core/framework/error_exitcode.h"
#include "core/framework/utility/file_system.h"
#include "core/framework/utility/macros.h"
#include "core/framework/utility/path.h"
#include "core/framework/utility/ustring.h"
#include "framework/command.h"
#include "framework/config.h"
#include "framework/config_manager.h"
#include "securec.h"

namespace {
using namespace Sanitizer;
constexpr mode_t DEFAULT_UMASK_FOR_LOG_FILE = 0177;

// 新增参数要考虑用户输入限制，如是否允许数字或特殊字符，在isInWhiteList中更新规则
enum class OptVal : int32_t {
    LOG_LEVEL = 0,
    LOG_FILE,
    LEAK_CHECK,
    CHECK_DEVICE_HEAP,
    CHECK_CANN_HEAP,
    CHECK_UNUSED_MEM,
    MAX_DEBUGLOG_SIZE,
    BLOCK_ID,
    CACHE_SIZE,
    FULL_BACKTRACE,
    KERNEL_NAME,
    DEMANGLE_MODE,
    CHECK_CROSS_NPU_RACES,
    GM_BUFFER_GUARD_SIZE,
    CHECK_DCCI,
    TRACE_NON_DEFAULT_SPR_REG,
    INITCHECK_ADDRESS_SPACE,
    ERROR_EXIT_CODE,
    LAUNCH_SKIP,
    LAUNCH_COUNT,
};

static const std::map<std::string, LogLv> LOG_LV_LOOKUP_TABLE = {
    {"info", LogLv::INFO},
    {"warn", LogLv::WARN},
    {"error", LogLv::ERROR},
};

std::vector<option> GetLongOptArray()
{
    std::vector<option> longOpts = {
        {"help", no_argument, nullptr, 'h'},
        {"version", no_argument, nullptr, 'V'},
        {"tool", required_argument, nullptr, 't'},
        {"log-level", required_argument, nullptr, static_cast<int32_t>(OptVal::LOG_LEVEL)},
        {"log-file", required_argument, nullptr, static_cast<int32_t>(OptVal::LOG_FILE)},
        {"max-debuglog-size", required_argument, nullptr, static_cast<int32_t>(OptVal::MAX_DEBUGLOG_SIZE)},
        {"leak-check", required_argument, nullptr, static_cast<int32_t>(OptVal::LEAK_CHECK)},
        {"check-unused-memory", required_argument, nullptr, static_cast<int32_t>(OptVal::CHECK_UNUSED_MEM)},
        {"check-device-heap", required_argument, nullptr, static_cast<int32_t>(OptVal::CHECK_DEVICE_HEAP)},
        {"check-cann-heap", required_argument, nullptr, static_cast<int32_t>(OptVal::CHECK_CANN_HEAP)},
        {"block-id", required_argument, nullptr, static_cast<int32_t>(OptVal::BLOCK_ID)},
        {"cache-size", required_argument, nullptr, static_cast<int32_t>(OptVal::CACHE_SIZE)},
        {"kernel-name", required_argument, nullptr, static_cast<int32_t>(OptVal::KERNEL_NAME)},
        {"launch-skip", required_argument, nullptr, static_cast<int32_t>(OptVal::LAUNCH_SKIP)},
        {"launch-count", required_argument, nullptr, static_cast<int32_t>(OptVal::LAUNCH_COUNT)},
        {"full-backtrace", required_argument, nullptr, static_cast<int32_t>(OptVal::FULL_BACKTRACE)},
        {"demangle", required_argument, nullptr, static_cast<int32_t>(OptVal::DEMANGLE_MODE)},
        {"check-cross-npu-races", required_argument, nullptr, static_cast<int32_t>(OptVal::CHECK_CROSS_NPU_RACES)},
        {"padding", required_argument, nullptr, static_cast<int32_t>(OptVal::GM_BUFFER_GUARD_SIZE)},
        {"check-dcci", required_argument, nullptr, static_cast<int32_t>(OptVal::CHECK_DCCI)},
        {"trace-non-default-spr-reg", required_argument, nullptr,
            static_cast<int32_t>(OptVal::TRACE_NON_DEFAULT_SPR_REG)},
        {"initcheck-address-space", required_argument, nullptr, static_cast<int32_t>(OptVal::INITCHECK_ADDRESS_SPACE)},
        {"error-exitcode", required_argument, nullptr, static_cast<int32_t>(OptVal::ERROR_EXIT_CODE)},
        {nullptr, 0, nullptr, 0},
    };
    return longOpts;
}

std::string GetShortOptString(const std::vector<option> &longOptArray)
{
    // 根据long option string生成short option string
    std::string shortOpt;
    for (const auto &opt : longOptArray) {
        if (opt.name == nullptr) {
            break;
        }
        if ((opt.flag == nullptr) &&
            ((opt.val >= 'a' && opt.val <= 'z') || (opt.val >= 'A' && opt.val <= 'Z'))) {
            shortOpt.append(1, static_cast<char>(opt.val));
            if (opt.has_arg == optional_argument) {
                shortOpt.append(2, ':'); // 可不跟参数使用2个冒号，如 "a::"
            } else if (opt.has_arg == required_argument) {
                shortOpt.append(1, ':'); // 必须紧跟参数使用1个冒号，如 "t:"
            } else {
                // do nothing
            }
        }
    }
    // Keep -v as a hidden compatibility alias for -V.
    shortOpt.append(1, 'v');
    return shortOpt;
}

void ParseTool(const std::string &param, UserCommand &userCommand)
{
    if (param == "memcheck") {
        userCommand.config.memCheck = true;
        userCommand.config.defaultCheck = true;
        userCommand.config.registerCheck = true;
        SAN_BUFF_INFO_LOG("Set mode param: memcheck");
    } else if (param == "racecheck") {
        userCommand.config.raceCheck = true;
        SAN_BUFF_INFO_LOG("Set mode param: racecheck");
    } else if (param == "initcheck") {
        userCommand.config.initCheck = true;
        userCommand.config.defaultCheck = true;
        SAN_BUFF_INFO_LOG("Set mode param: initcheck");
    } else if (param == "synccheck") {
        userCommand.config.syncCheck = true;
        SAN_BUFF_INFO_LOG("Set mode param: synccheck");
    } else {
        std::cout << "[mssanitizer] ERROR: --tool param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseLogLv(const std::string &param, UserCommand &userCommand)
{
    if (userCommand.config.traceNonDefaultSprReg) {
        userCommand.logLv = LogLv::INFO;
        return;
    }
    auto it = LOG_LV_LOOKUP_TABLE.find(param);
    if (it == LOG_LV_LOOKUP_TABLE.end()) {
        std::cout << "[mssanitizer] ERROR: --log-level param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    } else {
        userCommand.logLv = it->second;
        SAN_BUFF_INFO_LOG("Set log-level param: %s", it->first.c_str());
    }
}

bool IsLogFileSafe(const std::string &filepath)
{
    if (filepath.empty()) {
        return false;
    }
    auto logger = [](std::string const &msg) { std::cout <<"[mssanitizer] " << msg << std::endl; };
    if (!IsSafeLogFile(filepath, logger)) {
        std::cout << "[mssanitizer] ERROR:  Please check the log file or try "
                     "another file."
                  << std::endl;
        return false;
    }
    UmaskGuard guard{DEFAULT_UMASK_FOR_LOG_FILE};
    std::ofstream fd(filepath, std::ofstream::out | std::ofstream::trunc);
    if (!fd.is_open()) {
        std::cout << "[ERROR] Failed to open the log file. Please check the path or try another one." << std::endl;
        std::string curPathStr = Utility::ReplaceInvalidChar(filepath);
        SAN_BUFF_ERROR_LOG("Failed to set log-file: %s. Unable to the truncate log file.", curPathStr.c_str());
        return false;
    }
    return true;
}

void ParseLogFile(const std::string &param, UserCommand &userCommand)
{
    // 日志名长度校验：4096B
    if (param.size() > MAX_FILE_PATH_LEN) {
        std::cout << "[mssanitizer] WARNING: --log-file is invalid because it exceeds the maximum path length of "
                  << std::to_string(MAX_FILE_PATH_LEN) << ". Stdout will be used for logging instead."
                  << std::endl;
        return;
    }
    userCommand.logFileAvailable = false;
    if (param.empty()) {
        std::cout << "[ERROR] Empty log file." << std::endl;
        return;
    }
    Path logPath(param);
    auto logPathStr = Path(param).Resolved().ToString();
    if (!IsLogFileSafe(logPathStr)) {
        // 会导致在拉起用户程序前退出
        return;
    }
    userCommand.logFileAvailable = true;
    userCommand.logFile = logPathStr;
    std::string curPathStr = Utility::ReplaceInvalidChar(logPathStr);
    SAN_BUFF_INFO_LOG("Set log-file: %s", curPathStr.c_str());
}

void ParseBlockId(const std::string &param, UserCommand &userCommand)
{
    constexpr uint16_t maxBlockId = 200L;
    auto parseFailed = [&userCommand](void) {
        std::cout << "[mssanitizer] ERROR: --block-id param is invalid. "
                  << "range: [0, " << maxBlockId << "]" << std::endl;
        userCommand.printHelpInfo = true;
    };

    long blockId{};
    try {
        blockId = std::stol(param);
    } catch (std::exception& e) {
        return parseFailed();
    }

    if (blockId < 0 || blockId > maxBlockId) {
        return parseFailed();
    }
    userCommand.config.checkBlockId = blockId;
}

void ParseCacheSize(const std::string &param, UserCommand &userCommand)
{
    auto parseFailed = [&userCommand](void) {
        std::cout << "[mssanitizer] ERROR: --cache-size param is invalid. "
                  << "range: [1, " << MAX_RECORD_BUF_SIZE_EACH_BLOCK  << "](MB)" << std::endl;
        userCommand.printHelpInfo = true;
    };

    uint32_t cacheSize{};
    try {
        cacheSize = std::stoul(param);
    } catch (std::exception& e) {
        return parseFailed();
    }

    if (cacheSize == 0 || cacheSize > MAX_RECORD_BUF_SIZE_EACH_BLOCK) {
        return parseFailed();
    }
    userCommand.config.cacheSize = cacheSize;
}

void ParseMaxDebugLogSize(const std::string &param, UserCommand &userCommand)
{
    constexpr long maxRate = 10240L;
    auto parseFailed = [&userCommand](void) {
        std::cout << "[mssanitizer] ERROR: --max-debuglog-size param is invalid. "
                  << "range: 1-" << maxRate << " (MB), default:1024 (MB)" << std::endl;
        userCommand.printHelpInfo = true;
    };

    long rate{};
    try {
        rate = std::stol(param);
    } catch (std::exception& e) {
        return parseFailed();
    }

    if (rate <= 0 || rate > maxRate) {
        return parseFailed();
    }

    Sanitizer::Log& log = *Sanitizer::Log::GetLog();
    log.SetMaxDebugLogSizeRate(rate);
}

void SetPluginPath(UserCommand &userCommand)
{
    char buffer[PATH_MAX] = {};
    int ret = readlink("/proc/self/exe", buffer, sizeof(buffer) - 1);
    if (ret == -1) {
        std::string message = "[mssanitizer] WARN: internal error: get empty plugin path,"
            " dynamic binary instruction will be disabled";
        std::cout << message << std::endl;
        return;
    }
    Path toolPath{buffer};
    Path pluginPath = toolPath.Parent().Parent() / Path("lib64/libsanplugin_boundscheck.so");
    auto pluginPathStr = pluginPath.Resolved().ToString();
    if (pluginPathStr.length() >= sizeof(userCommand.config.pluginPath)) {
        std::string message = "[mssanitizer] WARN: the CANN path is too long, dbi will be disabled."
            " Please move the CANN to short path which length < 200 to enable dbi";
        std::cout << message << std::endl;
        return;
    }
    pluginPathStr.copy(userCommand.config.pluginPath, sizeof(userCommand.config.pluginPath) - 1);
}

std::string GetRandomDumpPath()
{
    char buf[DUMP_PATH_MAX];
    auto now = std::chrono::system_clock::now();
    std::time_t time = std::chrono::system_clock::to_time_t(now);
    size_t len = std::strftime(buf, sizeof(buf), "%Y%m%d%H%M%S", std::localtime(&time));
    std::string tempDumpDir = ".mssanitizer_tmp_" + std::string{buf, len};
    return tempDumpDir;
}

void ParseUnrecognized(const std::string &param, UserCommand &userCommand)
{
    std::cout << "[mssanitizer] ERROR: unrecognized command " << std::endl;
    userCommand.printHelpInfo = true;
}

void ParseHelp(const std::string &param, UserCommand &userCommand)
{
    userCommand.printHelpInfo = true;
    userCommand.helpExplicit = true;
}

void ParseVersion(const std::string &param, UserCommand &userCommand)
{
    userCommand.printVersionInfo = true;
}

void ParseDeprecatedVersion(const std::string &param, UserCommand &userCommand)
{
    std::cerr << "WARNING: '-v' is deprecated; use '-V' instead." << std::endl;
    ParseVersion(param, userCommand);
}

void ParseFullBacktrace(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.isPrintFullStack = true;
        SAN_BUFF_INFO_LOG("Set full-backtrace on");
    } else if (param == "no") {
        userCommand.config.isPrintFullStack = false;
    } else {
        std::cout << "[mssanitizer] ERROR: --full-backtrace param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseLeakCheckMode(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.leakCheck = true;
        SAN_BUFF_INFO_LOG("Set leak-check on");
    } else if (param == "no") {
        userCommand.config.leakCheck = false;
    } else {
        std::cout << "[mssanitizer] ERROR: --leak-check param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseCheckDeviceHeap(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.checkDeviceHeap = true;
        userCommand.config.leakCheck = true;
        SAN_BUFF_INFO_LOG("Set check-device-heap & leak-check on");
    } else if (param == "no") {
    } else {
        std::cout << "[mssanitizer] ERROR: --check-device-heap param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseCheckCannHeap(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.checkCannHeap = true;
        userCommand.config.leakCheck = true;
        SAN_BUFF_INFO_LOG("Set check-cann-heap & leak-check on");
    } else if (param == "no") {
    } else {
        std::cout << "[mssanitizer] ERROR: --check-cann-heap param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseCheckUnusedMemory(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.checkUnusedMemory = true;
        SAN_BUFF_INFO_LOG("Set check-unused-memory on");
    } else if (param == "no") {
    } else {
        std::cout << "[mssanitizer] ERROR: --check-unused-memory param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
        return;
    }
}

void ParseKernelName(const std::string &param, UserCommand &userCommand)
{
    if (param.empty()) {
        return;
    }
    if (param.length() > KERNEL_NAME_MAX - 1) {
        std::cout << "[mssanitizer] ERROR: --kernel-name param is invalid. "
                  << "require length <= " << KERNEL_NAME_MAX - 1 << std::endl;
        userCommand.printHelpInfo = true;
        return;
    }
    param.copy(userCommand.config.kernelName, KERNEL_NAME_MAX - 1);
}

void ParseLaunchWindowValue(const std::string &param, UserCommand &userCommand, bool isSkip)
{
    const std::string optionName = isSkip ? "--launch-skip" : "--launch-count";
    constexpr int64_t maxValue = std::numeric_limits<int64_t>::max();
    const int64_t minValue = isSkip ? 0 : 1;
    auto parseFailed = [&]() {
        std::cout << "[mssanitizer] ERROR: " << optionName
                  << " param is invalid. expected a decimal integer in range "
                  << minValue << "-" << maxValue << std::endl;
        userCommand.printHelpInfo = true;
    };

    // 次数只接受无符号的十进制写法，不能把 -0 当成 0
    if (param.empty() || param.front() < '0' || param.front() > '9') {
        return parseFailed();
    }

    long long value{};
    size_t parsedLen = 0;
    try {
        value = std::stoll(param, &parsedLen);
    } catch (std::exception &) {
        return parseFailed();
    }
    if (parsedLen != param.size() || value < minValue || value > maxValue) {
        return parseFailed();
    }
    (isSkip ? userCommand.config.launchSkip : userCommand.config.launchCount) = static_cast<uint64_t>(value);
}

void ParseLaunchSkip(const std::string &param, UserCommand &userCommand)
{
    ParseLaunchWindowValue(param, userCommand, true);
}

void ParseLaunchCount(const std::string &param, UserCommand &userCommand)
{
    ParseLaunchWindowValue(param, userCommand, false);
}

void ParseDemangleMode(const std::string &param, UserCommand &userCommand)
{
    if (param == "full") {
        userCommand.config.demangleMode = DemangleMode::FULL_DEMANGLED_NAME;
        SAN_BUFF_INFO_LOG("Set full demangle mode");
    } else if (param == "simple") {
        userCommand.config.demangleMode = DemangleMode::SIMPLE_DEMANGLED_NAME;
        SAN_BUFF_INFO_LOG("Set simple demangle mode");
    } else if (param == "no") {
        SAN_BUFF_INFO_LOG("Set no demangle mode");
        userCommand.config.demangleMode = DemangleMode::MANGLED_NAME;
    } else {
        std::cout << "[mssanitizer] ERROR: --demangle param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
        return;
    }
}

void ParseCheckCrossNpuRaces(const std::string &param, UserCommand &userCommand)
{
    if (param == "yes") {
        userCommand.config.checkCrossNpuRaces = true;
    } else if (param == "no") {
    } else {
        std::cout << "[mssanitizer] ERROR: --check-cross-npu-races param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
        return;
    }
}

void ParseGMBufferGuardSize(const std::string &param, UserCommand &userCommand)
{
    constexpr uint32_t minSize = 32UL;
    constexpr uint32_t maxSize = 1024UL;
    auto parseFailed = [&userCommand](void) {
        std::cout << "[mssanitizer] ERROR: --padding param is invalid. "
                  << "range: " << minSize << "-" << maxSize << " (bytes), default:32 (bytes)" << std::endl;
        userCommand.printHelpInfo = true;
    };

    long userSize{};
    try {
        userSize = std::stol(param);
    } catch (std::exception& e) {
        return parseFailed();
    }

    if (userSize < minSize || userSize > maxSize) {
        return parseFailed();
    }

    userCommand.config.gmBufferGuardSize = userSize;
}

void ParseCheckDcci(const std::string &param, UserCommand &userCommand) {
    if (param == "yes") {
        userCommand.config.checkDcci = true;
    } else if (param == "no") {
    } else {
        std::cout << "[mssanitizer] ERROR: --check-dcci param is invalid" << std::endl;
        userCommand.printHelpInfo = true;
        return;
    }
}

void ParseTraceNonDefaultSprReg(const std::string &param, UserCommand &userCommand)
{
    if (param == "vector") {
        userCommand.config.traceNonDefaultSprReg = true;
        SAN_BUFF_INFO_LOG("trace-non-default-spr-reg on");
    } else {
        std::cout << "[mssanitizer] ERROR: --trace-non-default-spr-reg param is invalid, only vector MODE is supported now" << std::endl;
        userCommand.printHelpInfo = true;
    }
}

void ParseInitcheckAddressSpace(const std::string &param, UserCommand &userCommand)
{
    static const std::map<std::string, uint32_t> spaces = {
        {"stack", InitcheckAddressSpaceBit(AddressSpace::PRIVATE)},
        {"gm", InitcheckAddressSpaceBit(AddressSpace::GM)},
        {"ub", InitcheckAddressSpaceBit(AddressSpace::UB)},
        {"l0a", InitcheckAddressSpaceBit(AddressSpace::L0A)},
        {"l0b", InitcheckAddressSpaceBit(AddressSpace::L0B)},
        {"l0c", InitcheckAddressSpaceBit(AddressSpace::L0C)},
        {"l1", InitcheckAddressSpaceBit(AddressSpace::L1)},
        {"all", INITCHECK_ALL_ADDRESS_SPACES},
    };
    uint32_t mask = 0;
    size_t begin = 0;
    do {
        const size_t end = param.find(',', begin);
        const auto it = spaces.find(param.substr(begin, end == std::string::npos ? end : end - begin));
        if (it == spaces.end()) {
            std::cout << "[mssanitizer] ERROR: --initcheck-address-space param is invalid. "
                      << "Use one or more of: stack, gm, ub, l0a, l0b, l0c, l1, all. "
                      << "Examples: \"stack,gm\"; \"all\"." << std::endl;
            userCommand.printHelpInfo = true;
            return;
        }
        mask |= it->second;
        if (end == std::string::npos) {
            break;
        }
        begin = end + 1;
    } while (true);
    userCommand.initcheckAddressSpaceMask = mask;
    userCommand.initcheckAddressSpaceSpecified = true;
}

void ParseErrorExitCode(const std::string &param, UserCommand &userCommand) {
    // 退出状态仅低 8 bit 可观测，按低 8 位截断
    constexpr long long maxExitCode = 255LL;
    auto parseFailed = [&userCommand](void) {
        std::cout << "[mssanitizer] ERROR: --error-exitcode param is invalid. "
                  << "it should be an integer" << std::endl;
        userCommand.printHelpInfo = true;
    };

    long long exitCode{};
    size_t parsedLen = 0;
    try {
        exitCode = std::stoll(param, &parsedLen);
    } catch (std::exception &) {
        return parseFailed();
    }
    // 整串必须为合法整数，避免 "5-3" 被解析成 5
    if (parsedLen != param.size()) {
        return parseFailed();
    }

    int32_t truncatedCode = static_cast<int32_t>(exitCode & maxExitCode);
    userCommand.errorExitCode = truncatedCode;
    if (exitCode < 0 || exitCode > maxExitCode) {
        SAN_BUFF_INFO_LOG("--error-exitcode %lld is truncated to %d", exitCode, truncatedCode);
    }
    SAN_BUFF_INFO_LOG("Set error-exitcode: %d", truncatedCode);
}

using ParseHandler = std::function<void(const std::string &, UserCommand &)>;
std::unordered_map<int32_t, ParseHandler>& GetCommandHandlers()
{
    static std::unordered_map<int32_t, ParseHandler> handlers = {
        {'?', ParseUnrecognized},
        {'h', ParseHelp},
        {'V', ParseVersion},
        {'v', ParseDeprecatedVersion},
        {'t', ParseTool},
        {static_cast<int32_t>(OptVal::CHECK_DEVICE_HEAP), ParseCheckDeviceHeap},
        {static_cast<int32_t>(OptVal::CHECK_CANN_HEAP), ParseCheckCannHeap},
        {static_cast<int32_t>(OptVal::LOG_LEVEL), ParseLogLv},
        {static_cast<int32_t>(OptVal::LOG_FILE), ParseLogFile},
        {static_cast<int32_t>(OptVal::LEAK_CHECK), ParseLeakCheckMode},
        {static_cast<int32_t>(OptVal::CHECK_UNUSED_MEM), ParseCheckUnusedMemory},
        {static_cast<int32_t>(OptVal::MAX_DEBUGLOG_SIZE), ParseMaxDebugLogSize},
        {static_cast<int32_t>(OptVal::BLOCK_ID), ParseBlockId},
        {static_cast<int32_t>(OptVal::CACHE_SIZE), ParseCacheSize},
        {static_cast<int32_t>(OptVal::KERNEL_NAME), ParseKernelName},
        {static_cast<int32_t>(OptVal::LAUNCH_SKIP), ParseLaunchSkip},
        {static_cast<int32_t>(OptVal::LAUNCH_COUNT), ParseLaunchCount},
        {static_cast<int32_t>(OptVal::FULL_BACKTRACE), ParseFullBacktrace},
        {static_cast<int32_t>(OptVal::DEMANGLE_MODE), ParseDemangleMode},
        {static_cast<int32_t>(OptVal::CHECK_CROSS_NPU_RACES), ParseCheckCrossNpuRaces},
        {static_cast<int32_t>(OptVal::GM_BUFFER_GUARD_SIZE), ParseGMBufferGuardSize},
        {static_cast<int32_t>(OptVal::CHECK_DCCI), ParseCheckDcci},
        {static_cast<int32_t>(OptVal::TRACE_NON_DEFAULT_SPR_REG), ParseTraceNonDefaultSprReg},
        {static_cast<int32_t>(OptVal::INITCHECK_ADDRESS_SPACE), ParseInitcheckAddressSpace},
        {static_cast<int32_t>(OptVal::ERROR_EXIT_CODE), ParseErrorExitCode},
    };

    return handlers;
}


void ParseUserCommand(const int32_t &opt, const std::string &param, UserCommand &userCommand)
{
    auto handlers = GetCommandHandlers();
    auto iter = handlers.find(opt);
    if (iter != handlers.end()) {
        iter->second(param, userCommand);
    }
}

void ParseEnvironVariables(UserCommand &userCommand) {
    const char *enableDebugLog = std::getenv("MSSANITIZER_ENABLE_DEBUG_LOG");
    if (enableDebugLog && std::string(enableDebugLog) == "1") {
        userCommand.enableDebugLog = true;
    }
}

void CommandPostProcess(UserCommand &userCommand) {
    // 当命令行没有开启任何--tool，默认开启内存检测
    if (!userCommand.config.memCheck && !userCommand.config.raceCheck && !userCommand.config.initCheck &&
        !userCommand.config.syncCheck) {
        userCommand.config.defaultCheck = true;
        userCommand.config.memCheck = true;
        userCommand.config.registerCheck = true;
        SAN_BUFF_INFO_LOG("Set default mode: memcheck");
    }

    // 如果只开启子选项，没开启主功能，子选项也不会生效，需要打屏提示用户
    if (userCommand.initcheckAddressSpaceSpecified && !userCommand.config.initCheck) {
        std::cout << "[mssanitizer] --initcheck-address-space only takes effect with --tool=initcheck."
                  << std::endl;
    }
    if (!userCommand.config.memCheck) {
        // --check-device-heap 和 --check-cann-heap 开启时会打开 --leak-check，所以合并显示，以简化逻辑
        if (userCommand.config.leakCheck) {
            std::cout << "[mssanitizer] --leak-check / --check-device-heap / --check-cann-heap are"
                      << " sub-options for memcheck, you must enable both memcheck and these,"
                      << " otherwise these options will not work." << std::endl;
        }
        if (userCommand.config.checkUnusedMemory) {
            std::cout << "[mssanitizer] --check-unused-memory is a sub-option for memcheck, you must enable"
                      << " both memcheck and this, otherwise this option will not work." << std::endl;
        }
        if (userCommand.config.traceNonDefaultSprReg) {
            std::cout << "[mssanitizer] --trace-non-default-spr-reg is a sub-option for memcheck, you must enable"
                      << " both memcheck and this, otherwise this option will not work." << std::endl;
        }
        userCommand.config.leakCheck = false;
        userCommand.config.checkDeviceHeap = false;
        userCommand.config.checkCannHeap = false;
        userCommand.config.checkUnusedMemory = false;
        userCommand.config.traceNonDefaultSprReg = false;
    }
    if (!userCommand.config.raceCheck) {
        if (userCommand.config.checkCrossNpuRaces) {
            std::cout << "[mssanitizer] --check-cross-npu-races is a sub-option for racecheck, you must enable"
                      << " both racecheck and this, otherwise this option will not work." << std::endl;
        }
        if (userCommand.config.checkDcci) {
            std::cout << "[mssanitizer] --check-dcci is a sub-option for racecheck, you must enable"
                      << " both racecheck and this, otherwise this option will not work." << std::endl;
        }
    }

    // 如果开启寄存器追踪功能，需要把检测等级设置为对应的INFO
    if (userCommand.config.memCheck && userCommand.config.traceNonDefaultSprReg && userCommand.logLv != LogLv::INFO) {
        userCommand.logLv = LogLv::INFO;
        SAN_BUFF_INFO_LOG("Set log-level param: info");
        std::cout << "[mssanitizer] --trace-non-default-spr-reg has been enabled, --log-level automatically"
                  << " sets to INFO." << std::endl;
    }
}

void ShowHelpInfo()
{
    std::cout
        << "Description:\n"
        << "  Run a program under MindStudio Sanitizer to detect memory, race,\n"
        << "  initialization, and synchronization errors on Ascend devices.\n\n"
        << "Usage:\n"
        << "  mssanitizer [options] [--] <program> [program-args]\n\n"
        << "Required arguments:\n"
        << "      <program>                                        Program executable to run.\n\n"
        << "Optional arguments:\n"
        << "      [program-args]                                   Arguments passed to the program.\n"
        << "  -h, --help                                           Show this help message.\n"
        << "  -V, --version                                        Show version information.\n"
        << "  -t, --tool {memcheck,racecheck,initcheck,synccheck}  Select the sanitizer tool [default: memcheck]\n"
        << "      --initcheck-address-space <SPACES>               Initcheck spaces: stack,gm,ub,l0a,l0b,l0c,l1,all; comma-separated [default: stack]\n"
        << "      --log-file <FILE>                                Write log messages to a file.\n"
        << "      --log-level {info,warn,error}                    Set the log level [default: warn]\n"
        << "      --max-debuglog-size <N>                          Maximum debug log file size in MB (1-10240) "
           "[default: 1024]\n"
        << "      --block-id <ID>                                  Block ID to check (0-200) [default: all]\n"
        << "      --cache-size <N>                                 Record buffer size per block in MB (1-"
        << MAX_RECORD_BUF_SIZE_EACH_BLOCK << ") [default: 100]\n"
        << "      --kernel-name <NAME>                             Check only the specified kernel.\n"
        << "      --launch-skip <N>                                Skip the first N matching kernel launches (0-"
        << std::numeric_limits<int64_t>::max() << ").\n"
        << "      --launch-count <N>                               Check at most N matching launches (1-"
        << std::numeric_limits<int64_t>::max() << "); omitted means unlimited.\n"
        << "      --full-backtrace {yes,no}                        Print Ascend C internal calls in backtraces "
           "[default: no]\n"
        << "      --demangle {full,simple,no}                      Demangle device function names [default: full]\n"
        << "      --padding <N>                                    GM safe-zone size in bytes (32-1024) [default: 32]\n"
        << "      --error-exitcode <N>                             Exit code when errors (ERROR level) are detected\n"
        << "                                                       and the program exits successfully (any integer,\n"
        << "                                                       only the low 8 bits are used) [default: 0]\n"
        << "      --leak-check {yes,no}                            Search for memory leaks at exit [default: no]\n"
        << "      --check-unused-memory {yes,no}                   Search for unused memory allocations [default: no]\n"
        << "      --check-device-heap {yes,no}                     Enable device heap checks [default: no]\n"
        << "      --check-cann-heap {yes,no}                       Enable CANN heap checks [default: no]\n"
        << "      --trace-non-default-spr-reg {vector}             Trace non-default vector register values.\n"
        << "      --check-cross-npu-races {yes,no}                 Check races across different NPUs [default: no]\n"
        << "      --check-dcci {yes,no}                            Check for missing DCCIs leading to unexpected value "
           "read from another block [default: no]\n\n"
        << "Examples:\n"
        << "  # Run the default memcheck tool.\n"
        << "  mssanitizer ./my_program\n\n"
        << "  # Run racecheck and pass arguments to the target program.\n"
        << "  mssanitizer --tool racecheck -- ./my_program --program-option\n\n"
        << "  # Check for memory leaks and save logs to a file.\n"
        << "  mssanitizer --leak-check yes --log-file ./mssanitizer.log -- ./my_program\n\n"
        << "Output:\n"
        << "  Diagnostics are written to standard output, or to <FILE> when\n"
        << "  --log-file is specified.\n\n"
        << "Troubleshooting:\n"
        << "  - \"no program specified\": provide an executable after the options.\n"
        << "  - \"unrecognized command\": use -- before program options that begin with '-'.\n";
}

std::string GetFuncInjectionRevision()
{
    std::string revision;

    Path exePath;
    if (!GetSelfExePath(exePath)) {
        return revision;
    }

    Path injectionPath = exePath.Parent().Parent() / Path("lib64/libmssanitizer_injection.so");
    if (!injectionPath.PathCanonicalize().Exists()) {
        return revision;
    }
    void *handle = dlopen(injectionPath.PathCanonicalize().ToString().c_str(), RTLD_NOW | RTLD_GLOBAL);
    if (handle == nullptr) {
        return revision;
    }

    using FuncType = char const *(*)();
    FuncType func = reinterpret_cast<FuncType>(dlsym(handle, "GetFuncInjectionRevision"));
    if (func != nullptr) {
        auto ret = func();
        if (ret != nullptr) {
            revision = ret;
        }
    }

    dlclose(handle);
    return revision;
}

bool IsValidDependencyRevision(std::string const &revision)
{
    return !revision.empty() && revision != "<unknown>" && revision != "unknown";
}

void ShowVersion()
{
    std::string const injectionRevision = GetFuncInjectionRevision();
    std::cout
        << "mssanitizer " << __PACKAGE_VERSION__ << " (" << STRING(__MSSANITIZER_COMMIT_REVISION__) << ")\n"
        << "Copyright (C) 2026 Huawei Technologies Co., Ltd.\n"
        << "License: Mulan PSL v2.\n\n"
        << "Build Info:\n"
        << "  Date : " << __MSSANITIZER_BUILD_DATE__ << "\n"
        << "  Repo : https://gitcode.com/Ascend/mssanitizer";
    if (IsValidDependencyRevision(injectionRevision)) {
        std::cout
            << "\nDependencies:\n"
            << "  msopscommon : " << injectionRevision;
    }
    std::cout << std::endl;
}

bool FindExeInPath(std::string const &exeName, Path const &dirPath, Path &exePath)
{
    std::vector<Path> filePaths;
    if (!ListDir(dirPath, std::back_inserter(filePaths))) {
        return false;
    }

    for (auto const &fpath : filePaths) {
        if (fpath.Name() != exeName) {
            continue;
        }

        struct stat fileStat{};
        if (!fpath.GetStat(fileStat)) {
            continue;
        }
        if (IsFileExecutable(fileStat)) {
            exePath = fpath;
            return true;
        }
    }

    return false;
}

bool FindExe(std::string const &exeName, Path &exePath)
{
    // 优先从当前路径下查找可执行文件
    if (FindExeInPath(exeName, Path("."), exePath)) {
        return true;
    }

    char *pathEnv = getenv("PATH");
    if (pathEnv == nullptr || std::string(pathEnv).empty()) {
        return false;
    }

    // 遍历 PATH 环境变量中的路径，并遍历每个路径下的可执行文件，如果存在
    // 可执行文件的文件名与用户输入的 exeName 一致则返回此文件路径
    std::vector<std::string> paths;
    Utility::Split(std::string(pathEnv), std::back_inserter(paths), ":");
    for (auto const &p : paths) {
        if (FindExeInPath(exeName, Path(p), exePath)) {
            return true;
        }
    }

    return false;
}

// 返回 0 表示校验通过；非 0 为 mssanitizer 应返回的错误码
int32_t ResolveExePath(UserCommand &userCommand, std::string &msg) {
    /// 检查用户命令行参数是否未指定用户程序
    if (userCommand.cmd.empty()) {
        msg = "ERROR: no program specified";
        return SANITIZER_INVALID_ARGUMENT_EXIT_CODE;
    }

    std::string &cmd = userCommand.cmd[0];
    Path exePath;
    if (cmd.find("/") == std::string::npos) {
        if (!FindExe(cmd, exePath)) {
            msg = "ERROR: find executable from PATH environment FAILED";
            return SANITIZER_LAUNCH_ERROR_EXIT_CODE;
        }
    } else {
        exePath = Path(cmd);
        if (!exePath.Exists()) {
            msg = "ERROR: program path NOT found";
            return SANITIZER_LAUNCH_ERROR_EXIT_CODE;
        }
    }

    cmd = exePath.Resolved().ToString();
    if (cmd.length() <= MAX_FILE_PATH_LEN) {
        SAN_BUFF_INFO_LOG("Resolved executable path: %s", Utility::ReplaceInvalidChar(cmd).c_str());
    } else {
        SAN_BUFF_WARN_LOG("Executable path exceeds the limit (%u), no record here", MAX_FILE_PATH_LEN);
    }

    return 0;
}

// 返回 0 表示校验通过；非 0 为 mssanitizer 应返回的错误码
int32_t CheckUserCommand(UserCommand const &userCommand, std::string &msg) {
    std::string const &cmd = userCommand.cmd[0];

    std::string fmtCmd = Utility::ReplaceInvalidChar(cmd);
    /// 检查用户程序文件状态是否读取成功
    struct stat progStat{};
    if (!Path(fmtCmd).GetStat(progStat)) {
        msg = "ERROR: FAILED to get user program (" + fmtCmd + ") stat";
        return SANITIZER_LAUNCH_ERROR_EXIT_CODE;
    }
    // 检查用户程序是否具有可执行权限
    if (!IsFileExecutable(progStat)) {
        msg = "ERROR: User program (" + fmtCmd + ") has no execute permission";
        return SANITIZER_LAUNCH_ERROR_EXIT_CODE;
    }
    if (userCommand.config.checkCannHeap && userCommand.config.checkDeviceHeap) {
        msg = "ERROR: CANNOT specify both '--check-cann-heap=yes' and '--check-device-heap=yes'";
        return SANITIZER_INVALID_ARGUMENT_EXIT_CODE;
    }
    if (userCommand.config.initCheck && userCommand.config.checkBlockId != -1) {
        msg = "ERROR: CANNOT specify both '--tool=initcheck' and '--block-id=<id>'";
        return SANITIZER_INVALID_ARGUMENT_EXIT_CODE;
    }

    return 0;
}

// 执行用户命令并返回退出码：显式 help 返回 0，参数错误打印帮助后返回参数错误码
int32_t DoUserCommand(const UserCommand &userCommand) {
    if (userCommand.printHelpInfo) {
        ShowHelpInfo();
        return userCommand.helpExplicit ? 0 : SANITIZER_INVALID_ARGUMENT_EXIT_CODE;
    }
    if (userCommand.printVersionInfo) {
        ShowVersion();
        return 0;
    }
    if (!userCommand.logFileAvailable) {
        // --log-file 非法或不可写
        return SANITIZER_INVALID_ARGUMENT_EXIT_CODE;
    }

    std::string msg;
    UserCommand resolvedCommand(userCommand);
    int32_t checkCode = ResolveExePath(resolvedCommand, msg);
    if (checkCode == 0) {
        checkCode = CheckUserCommand(resolvedCommand, msg);
    }
    if (checkCode != 0) {
        std::cout << "[mssanitizer] " << msg << std::endl;
        std::cout << "[mssanitizer] Use --help for more information" << std::endl;
        return checkCode;
    }
    ConfigManager::Instance().SetInitcheckAddressSpaceMask(resolvedCommand.initcheckAddressSpaceMask);
    if (resolvedCommand.config.initCheck && !resolvedCommand.initcheckAddressSpaceSpecified) {
        std::cout << "[mssanitizer] NOTE: initcheck now defaults to stack; use "
                  << "--initcheck-address-space=all for previous behavior." << std::endl;
    }
    Command cmd(resolvedCommand.config, resolvedCommand.enableDebugLog, resolvedCommand.logLv, resolvedCommand.logFile);
    ProgramStatus status = cmd.Exec(resolvedCommand.cmd);
    DetectDumpProject(cmd, resolvedCommand.config.dumpPath);
    return ResolveExitCode(resolvedCommand.errorExitCode, status);
}
}

void SigIntHandler(int signo)
{
    (void)signo;
    // 恢复默认处理，确保第二次ctrlc可以直接退出
    signal(SIGINT, SIG_DFL);
}

namespace Sanitizer {

// 仅用于抑制 help 场景的 logo，不能用于退出码判定：扫描的是原始 argv，
// 无法区分 --help 是工具选项还是被测程序参数
static bool IsHelpRequested(int32_t argc, char **argv) {
    for (int32_t i = 1; i < argc; ++i) {
        if (argv[i] != nullptr && (std::strcmp(argv[i], "-h") == 0 || std::strcmp(argv[i], "--help") == 0)) {
            return true;
        }
    }
    return false;
}

int32_t CliParser::Interpretor(int32_t argc, char **argv) const {
    // 主进程忽略 SIGINT 信号，确保第一次 ctrlc 后不立即退出以完成当前算子的检测
    signal(SIGINT, SigIntHandler);

    if (!IsHelpRequested(argc, argv)) {
        PrintLogo();
    }

    auto userCommand = Parse(argc, argv);
    return DoUserCommand(userCommand);
}

// 日志黑名单和长度校验
void CheckLogSecurity(const std::string& userInputStr)
{
    // 日志黑名单校验：是否包含\r、\b、\n、\f、\x08、\u0008、\u007F、\x1b[D等字符
    static const std::array<std::string, 10> logBlackList = {"\r", "\b",
        "\n", "\f", "\t", "\v", "\x08", "\u0008", "\u007F", "\x1b[D"};
    bool isInBlackList = false;
    for (auto &item : logBlackList) {
        if (userInputStr.find(item) != std::string::npos) {
            isInBlackList = true;
            break;
        }
    }
    if (userInputStr.length() <= MAX_FILE_PATH_LEN && !isInBlackList) {
        SAN_BUFF_INFO_LOG("Non-option argument: %s", userInputStr.c_str());
    } else {
        SAN_BUFF_WARN_LOG(
            "This non-option argument exceeds the length limit (%u) or contains invalid characters, no record here",
            MAX_FILE_PATH_LEN);
    }
}

inline bool IsLowerAlphabet(char ch)
{
    return (ch >= 'a' && ch <= 'z');
}

inline bool IsUpperAlphabet(char ch)
{
    return (ch >= 'A' && ch <= 'Z');
}

inline bool IsDigital(char ch)
{
    return (ch >= '0' && ch <= '9');
}

inline bool IsSymbolic(char ch)
{
    return (ch == '-' || ch == '.' || ch == '/' || ch == '_');
}

bool IsSatisfyKernelName(int32_t opt, char ch)
{
    if (opt == static_cast<int32_t>(OptVal::KERNEL_NAME)) {
        if (IsLowerAlphabet(ch) || IsUpperAlphabet(ch) || IsDigital(ch) ||
            (ch == '_') || (ch == '-')) {
            return true;
        }
    }
    return false;
}

bool IsSupportDigital(int32_t opt, char ch)
{
    // --error-exitcode 允许负数取值
    if (opt == static_cast<int32_t>(OptVal::ERROR_EXIT_CODE) && ch == '-') {
        return true;
    }
    if ((opt == static_cast<int32_t>(OptVal::LAUNCH_SKIP) ||
            opt == static_cast<int32_t>(OptVal::LAUNCH_COUNT)) && ch == '-') {
        return true;
    }
    if ((opt == static_cast<int32_t>(OptVal::LOG_FILE) || opt == static_cast<int32_t>(OptVal::MAX_DEBUGLOG_SIZE) ||
            opt == static_cast<int32_t>(OptVal::BLOCK_ID) || opt == static_cast<int32_t>(OptVal::CACHE_SIZE) ||
            opt == static_cast<int32_t>(OptVal::GM_BUFFER_GUARD_SIZE) ||
            opt == static_cast<int32_t>(OptVal::LAUNCH_SKIP) ||
            opt == static_cast<int32_t>(OptVal::LAUNCH_COUNT) ||
            opt == static_cast<int32_t>(OptVal::ERROR_EXIT_CODE)) &&
        IsDigital(ch)) {
        return true;
    }
    return false;
}

// 参数白名单校验（针对带key的参数，如-t；如果直接输入t，会被视为non-option argument）
bool IsInWhiteList(std::string& param, int32_t opt)
{
    // 入参help/version不带值，param为空，不会进入这个判断；其他参数帯值，分3种要求过滤：
    // 1.log-file只允许数字、字母和[- . / _]，2.max-debuglog-size只允许数字，3.其他只允许小写字母
    for (char ch : param) {
        if (opt == static_cast<int32_t>(OptVal::INITCHECK_ADDRESS_SPACE) &&
            (IsDigital(ch) || ch == ',')) {
            continue;
        }
        // 小写字母除了max-debuglog-size，其他所有入参都允许通过
        if (opt != static_cast<int32_t>(OptVal::MAX_DEBUGLOG_SIZE) &&
            IsLowerAlphabet(ch)) {
            continue;
        }
        // 入参log-file和max-debuglog-size允许数字
        if (IsSupportDigital(opt, ch)) {
            continue;
        }
        // 入参log-file额外允许大写字母和符号[- . / _]
        if (opt == static_cast<int32_t>(OptVal::LOG_FILE) && (IsUpperAlphabet(ch) ||
            IsSymbolic(ch))) {
            continue;
        }
        if (IsSatisfyKernelName(opt, ch)) {
            continue;
        }
        return false;
    }
    return true;
}

UserCommand CliParser::Parse(int32_t argc, char **argv) const
{
    UserCommand userCommand;
    SetPluginPath(userCommand);
    auto dumpPath = GetRandomDumpPath();
    dumpPath.copy(userCommand.config.dumpPath, dumpPath.size());

    int32_t optionIndex = 0;
    int32_t opt = 0;
    auto longOptions = GetLongOptArray();
    std::string shortOptions = GetShortOptString(longOptions);
    optind = 0;
    while ((opt = getopt_long(argc, argv, shortOptions.c_str(), longOptions.data(),
        &optionIndex)) != -1) {
        // somehow optionIndex is not always correct for short option.
        // match it on our own.
        for (uint32_t i = 0; i < longOptions.size(); ++i) {
            if (longOptions[i].val == opt) {
                optionIndex = static_cast<int32_t>(i);
                break;
            }
        }
        std::string param;
        if (optarg) {
            param = optarg;
        }
        // 不在白名单内的参数直接跳过，不解析
        if (!IsInWhiteList(param, opt)) {
            userCommand.printHelpInfo = true;
            std::cout << "[mssanitizer] ERROR: param '" << longOptions[optionIndex].name
                      << "' contains invalid characters and is ignored.\n" << std::endl;
            return userCommand;
        }
        ParseUserCommand(opt, param, userCommand);
        // 需打印help或version亦或日志文件校验不通过时，不进行其他操作
        if (userCommand.printHelpInfo || userCommand.printVersionInfo || !userCommand.logFileAvailable) {
            return userCommand;
        }
    }

    // 解析环境变量中的开关和设置
    ParseEnvironVariables(userCommand);

    // 打开默认功能，子功能失效提示
    CommandPostProcess(userCommand);

    // --log-level=error 时仅输出 ERROR 级别告警，不使能核间踩踏检测
    userCommand.config.outOfBoundCheck = userCommand.logLv != LogLv::ERROR;

    std::vector<std::string> userBinCmd;
    for (; optind < argc; optind++) {
        // 对写入日志的算子可执行文件(non-option argument)设置黑名单，只针对日志，不影响执行
        CheckLogSecurity(argv[optind]);
        userBinCmd.emplace_back(argv[optind]);
    }
    userCommand.cmd = userBinCmd;
    return userCommand;
}

}
