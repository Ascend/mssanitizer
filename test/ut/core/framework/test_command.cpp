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
#include <fstream>
#include <climits>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <stdexcept>
#include <experimental/filesystem>
#include <system_error>
#include <unistd.h>

#define private public
#include "utility/log.h"
#undef private

#include "command.h"
#include "core/framework/config_manager.h"
#include "core/framework/device_manager.h"
#include "record_defs.h"
#include "protocol.h"
#include "thread_manager.h"
#include "utility/serializer.h"
#include "utility/path.h"
#include "utility/umask_guard.h"

using namespace Sanitizer;
using namespace std;
namespace fs = std::experimental::filesystem;
constexpr mode_t DIR_DEFAULT_MOD = 0750;

static std::string GetTestLogPath()
{
    return std::string("/tmp/mssanitizer_cmd_") + std::to_string(::getpid()) + ".log";
}

class TestCommand : public testing::Test {
public:
    static void SetUpTestCase()
    {
        char buf[PATH_MAX];
        ssize_t len = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        ASSERT_TRUE(len > 0);
        buf[len] = 0;
        Path exePath{buf};
        TestCommand::launcherPath_ = exePath.Parent() / Path("kernel-launcher");
        ofstream outfile;
        outfile.open(TestCommand::launcherPath_.ToString().c_str(), ios::out);
    }

    static void TearDownTestCase()
    {
        std::error_code ec;
        fs::remove_all(TestCommand::launcherPath_.ToString().c_str(), ec);
    }

    void SetUp() override
    {
        dumpPath_ = "./_temp_dumpDir";
        ASSERT_EQ(mkdir(dumpPath_.c_str(), DIR_DEFAULT_MOD), 0);
        logPath_ = GetTestLogPath();
    }

    void TearDown() override
    {
        std::error_code ec;
        fs::remove_all(dumpPath_.c_str(), ec);
    }

public:
    static Path launcherPath_;
    string dumpPath_;
    string logPath_;
};

Path TestCommand::launcherPath_{""};

namespace {
struct RestoreConfig {
    Config saved{ConfigManager::Instance().Get()};
    ~RestoreConfig() { ConfigManager::Instance().Set(saved); }
};

// Keep diagnostic output and internal SAN_* logs local to this invocation.
class ScopedCommandLogCapture {
public:
    ScopedCommandLogCapture() : log_(Log::GetLog()), capture_(std::tmpfile()), savedFile_(log_->fp_),
        savedLogSizeRate_(log_->maxDebugLogSizeRate_)
    {
        log_->sLogBuff_.swap(savedBuffer_);
        log_->fp_ = capture_;
        log_->maxDebugLogSizeRate_ = 1024;
        testing::internal::CaptureStdout();
    }

    ~ScopedCommandLogCapture()
    {
        if (capturingStdout_) {
            const auto output = testing::internal::GetCapturedStdout();
            if (testing::Test::HasFailure()) {
                std::fwrite(output.data(), 1, output.size(), stdout);
            }
        }
        log_->fp_ = savedFile_;
        log_->maxDebugLogSizeRate_ = savedLogSizeRate_;
        log_->sLogBuff_.swap(savedBuffer_);
        if (capture_ != nullptr) {
            std::fclose(capture_);
        }
    }

    bool IsOpen() const { return capture_ != nullptr; }

    std::string Read()
    {
        std::string output = testing::internal::GetCapturedStdout();
        capturingStdout_ = false;
        std::fflush(capture_);
        std::rewind(capture_);
        char buffer[4096];
        while (const size_t size = std::fread(buffer, 1, sizeof(buffer), capture_)) {
            output.append(buffer, size);
        }
        return output;
    }

private:
    Log *log_;
    FILE *capture_;
    FILE *savedFile_;
    long savedLogSizeRate_;
    std::string savedBuffer_;
    bool capturingStdout_ = true;
};
} // namespace

void ResetIPCMap();

class TestCommandPackets : public TestCommand {
public:
    void SetUp() override
    {
        ResetState();
        TestCommand::SetUp();
    }

    void TearDown() override
    {
        ResetState();
        TestCommand::TearDown();
    }

private:
    static void ResetState()
    {
        ResetIPCMap();
        DeviceManager::Instance().GetSharedMemorySpans(0).GetSpans().clear();
        DeviceManager::Instance().Clear();
    }
};

TEST_F(TestCommand, run_ls_command_expect_success)
{
    std::vector<std::string> paramList = {"/bin/ls"};
    Config config {
        .defaultCheck = true,
        .memCheck = true,
    };
    Command command(config, false, LogLv::INFO, logPath_);
    ProgramStatus status = command.Exec(paramList);
    ASSERT_FALSE(status.launchError);
    ASSERT_TRUE(status.exitedNormally);
    ASSERT_EQ(status.exitCode, 0);
}

TEST_F(TestCommand, run_false_command_expect_exit_code_one) {
    std::vector<std::string> paramList = {"/bin/false"};
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    Command command(config, false, LogLv::INFO, logPath_);
    ProgramStatus status = command.Exec(paramList);
    ASSERT_FALSE(status.launchError);
    ASSERT_TRUE(status.exitedNormally);
    ASSERT_EQ(status.exitCode, 1);
}

// 通过真实连接验证完整业务包从收包到检查队列的交付，不依赖设备硬件
TEST_F(TestCommand, receive_ordered_device_memory_and_peer_records) {
    const std::string payloadPath = dumpPath_ + "/ordered_packets.bin";
    const DeviceInfoSummary device{DeviceType::ASCEND_910_PREMIUM_A, 1, 2, 0};
    HostMemRecord memory{};
    memory.type = MemOpType::MALLOC;
    memory.dstAddr = 0x10000;
    memory.memSize = 64;
    std::string bytes = Serialize(PacketHead{PacketType::DEVICE_SUMMARY, 0, 1}, device);
    bytes += Serialize(PacketHead{PacketType::MEMORY_RECORD, 0, 2}, memory);
    bytes += Serialize(PacketHead{PacketType::PEER_ACCESS_RECORD, 0, 3}, PeerAccessRecord{0, 1, PeerAccessOp::ENABLE});
    memory.type = MemOpType::FREE;
    bytes += Serialize(PacketHead{PacketType::MEMORY_RECORD, 0, 4}, memory);
    bytes += Serialize(PacketHead{PacketType::PEER_ACCESS_RECORD, 0, 5}, PeerAccessRecord{0, 1, PeerAccessOp::DISABLE});
    memory.type = MemOpType::LOAD;
    memory.srcAddr = 0x10000;
    bytes += Serialize(PacketHead{PacketType::MEMORY_RECORD, 0, 6}, memory);
    const std::string marker = "ordered-command-delivery-complete";
    bytes += Serialize(PacketHead{PacketType::LOG_STRING, 0, 7}, static_cast<uint64_t>(marker.size())) + marker;
    {
        std::ofstream payload(payloadPath, std::ios::binary);
        ASSERT_TRUE(payload.is_open());
        payload.write(bytes.data(), bytes.size());
        ASSERT_TRUE(payload.good());
    }
    // 子进程先接收配置，再发送业务包并关闭写端；工具负责排空接收和检查工作
    const std::string client = R"(
import os, socket, sys
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
    connection.connect(('\0' + os.environ['MSOP_SOCKET_PATH']).ljust(108, '\0'))
    connection.recv(65536)
    with open(sys.argv[1], 'rb') as payload:
        connection.sendall(payload.read())
    connection.shutdown(socket.SHUT_WR)
)";
    Config config{.defaultCheck = true, .memCheck = true};
    Command command(config, false, LogLv::INFO, logPath_);
    command.Exec({"/usr/bin/python3", "-c", client, payloadPath});
    std::ifstream log(logPath_);
    const std::string output((std::istreambuf_iterator<char>(log)), std::istreambuf_iterator<char>());
    EXPECT_NE(output.find("ERROR: illegal read of size 64"), std::string::npos);
    EXPECT_NE(output.find("on device 0"), std::string::npos);
    EXPECT_NE(output.find("0x10000"), std::string::npos);
}

void ParseIPCResponse(const std::string &msg, IPCResponse &response)
{
    PacketType type;
    ASSERT_TRUE(Deserialize(msg, type));
    ASSERT_EQ(type, PacketType::IPC_RESPONSE);
    ASSERT_TRUE(Deserialize(msg.substr(sizeof(type)), response));
}

void ResetIPCMap()
{
    Command::sharedMemInfoMp.clear();
    Command::shareeMemInfoMp.clear();
}

using ForkJob = std::function<void()>;
using ForkJobList = std::vector<ForkJob>;
using ChildPidContainer = std::vector<int>;

class ResponseHandler {
public:
    static void Set(const std::string &resp)
    {
        response = resp;
    }
    static std::string response;
};
std::string ResponseHandler::response = {};

auto RespFunc = std::function<void(const std::string &)>(ResponseHandler::Set);

int DispatchForkJobs(ChildPidContainer &container, const ForkJobList &jobList)
{
    if (jobList.empty()) {
        return -1;
    }
    int pid = -1;
    for (auto job : jobList) {
        if (job == nullptr) {
            std::cout << "error happened when calling job: (nullptr)." << std::endl;
            return -1;
        }
        pid = fork();
        if (pid == 0) {
            job();
            _exit(0);
        } else if (pid > 0) {
            container.push_back(pid);
        } else {
            std::cout << "error happened when calling fork." << std::endl;
        }
    }
    return pid;
}

TEST_F(TestCommand, IPC_functions_basic)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, logPath_);
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = IPCOperationType::SET_INFO;
    constexpr uint64_t randAddr = 123;
    constexpr uint64_t randSize = 1024;
    record1.setInfo.addr = randAddr;
    record1.setInfo.size = randSize;
    strcpy_s(record1.setInfo.name, sizeof(record1.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    ChildPidContainer childPidVec{};
    auto workerJob = [&config, &checker, &ipcMemName, &randSize, this]() {
        ThreadManager threadManager(config, false, LogLv::INFO, logPath_);
        IPCResponse response;
        IPCMemRecord record3;
        record3.type = IPCOperationType::MAP_INFO;
        record3.mapInfo.addr = randAddr;
        strcpy_s(record3.mapInfo.name, sizeof(record3.mapInfo.name), ipcMemName);
        HandleIpcMemRecord(checker, record3, threadManager, RespFunc);
        auto responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record3.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);
        ASSERT_EQ(response.size, randSize);

        IPCMemRecord record4;
        record4.type = IPCOperationType::UNMAP_INFO;
        record4.unmapInfo.addr = 123;
        HandleIpcMemRecord(checker, record4, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record4.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);
    };
    ForkJobList jobList{workerJob, workerJob, workerJob};
    int pid = DispatchForkJobs(childPidVec, jobList);
    if (pid != 0) {
        int status;
        for (auto pid : childPidVec) {
            waitpid(pid, &status, 0);
        }

        IPCMemRecord record2;
        record2.type = IPCOperationType::DESTROY_INFO;
        strcpy_s(record2.destroyInfo.name, sizeof(record2.destroyInfo.name), ipcMemName);
        HandleIpcMemRecord(checker, record2, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record2.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);
        ResetIPCMap();
    }
}

TEST_F(TestCommand, IPC_function_repeat_operation_expect_fail)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, logPath_);
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = IPCOperationType::SET_INFO;
    constexpr uint64_t randAddr = 123;
    constexpr uint64_t randSize = 1024;
    record1.setInfo.addr = randAddr;
    record1.setInfo.size = randSize;
    strcpy_s(record1.setInfo.name, sizeof(record1.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    responseStr = ResponseHandler::response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::FAIL);

    ChildPidContainer childPidVec{};
    auto workerJob = [&config, &checker, &ipcMemName, this]() {
        ThreadManager threadManager(config, false, LogLv::INFO, logPath_);
        IPCResponse response;
        IPCMemRecord record3;
        record3.type = IPCOperationType::MAP_INFO;
        record3.mapInfo.addr = randAddr;
        strcpy_s(record3.mapInfo.name, sizeof(record3.mapInfo.name), ipcMemName);
        HandleIpcMemRecord(checker, record3, threadManager, RespFunc);
        auto responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record3.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

        HandleIpcMemRecord(checker, record3, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record3.type);
        ASSERT_EQ(response.status, ResponseStatus::FAIL);

        IPCMemRecord record4;
        record4.type = IPCOperationType::UNMAP_INFO;
        record4.unmapInfo.addr = randAddr;
        HandleIpcMemRecord(checker, record4, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record4.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

        HandleIpcMemRecord(checker, record4, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record4.type);
        ASSERT_EQ(response.status, ResponseStatus::FAIL);
    };
    ForkJobList jobList{workerJob};
    int pid = DispatchForkJobs(childPidVec, jobList);
    if (pid != 0) {
        int status;
        for (auto pid : childPidVec) {
            waitpid(pid, &status, 0);
        }

        IPCMemRecord record2;
        record2.type = IPCOperationType::DESTROY_INFO;
        strcpy_s(record2.destroyInfo.name, sizeof(record2.destroyInfo.name), ipcMemName);
        HandleIpcMemRecord(checker, record2, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record2.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

        HandleIpcMemRecord(checker, record2, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record2.type);
        ASSERT_EQ(response.status, ResponseStatus::FAIL);
        ResetIPCMap();
    }
}

TEST(Command, IPC_function_open_without_set_expect_fail)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = IPCOperationType::MAP_INFO;
    constexpr uint64_t randAddr = 123;
    record1.mapInfo.addr = 123;
    strcpy_s(record1.mapInfo.name, sizeof(record1.mapInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::FAIL);
    ResetIPCMap();
}

TEST(Command, IPC_function_destroy_without_set_expect_fail)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = IPCOperationType::DESTROY_INFO;
    strcpy_s(record1.destroyInfo.name, sizeof(record1.destroyInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::FAIL);
    ResetIPCMap();
}

TEST(Command, IPC_function_close_without_open_expect_fail)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    IPCMemRecord record1;
    constexpr uint64_t randAddr = 123;
    record1.type = IPCOperationType::UNMAP_INFO;
    record1.unmapInfo.addr = randAddr;
    strcpy_s(record1.setInfo.name, sizeof(record1.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::FAIL);
    ResetIPCMap();
}

TEST(Command, IPC_function_unknown_type_expect_no_response)
{
    const char *ipcMemName = "SHARED_MEMORY";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = static_cast<IPCOperationType>(static_cast<uint32_t>(IPCOperationType::UNMAP_INFO) + 1);
    record1.unmapInfo.addr = 123;
    strcpy_s(record1.setInfo.name, sizeof(record1.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    ASSERT_TRUE(responseStr.empty());
}

TEST(Command, IPC_operate_the_wrong_name_expect_fail)
{
    const char *ipcMemName = "SHARED_MEMORY";
    const char *ipcMemNameWrong = "SHARED_MEMORY_WRONG";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    IPCMemRecord record1;
    record1.type = IPCOperationType::SET_INFO;
    constexpr uint64_t randAddr = 123;
    constexpr uint64_t randSize = 1024;
    record1.setInfo.addr = randAddr;
    record1.setInfo.size = randSize;
    strcpy_s(record1.setInfo.name, sizeof(record1.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, record1, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.type, record1.type);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    ChildPidContainer childPidVec{};
    auto workerJob = [&config, &checker, &ipcMemNameWrong]() {
        ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
        IPCResponse response;
        IPCMemRecord record3;
        record3.type = IPCOperationType::MAP_INFO;
        record3.mapInfo.addr = randAddr;
        strcpy_s(record3.mapInfo.name, sizeof(record3.mapInfo.name), ipcMemNameWrong);
        HandleIpcMemRecord(checker, record3, threadManager, RespFunc);
        auto responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record3.type);
        ASSERT_EQ(response.status, ResponseStatus::FAIL);
    };
    ForkJobList jobList{workerJob};
    int pid = DispatchForkJobs(childPidVec, jobList);
    if (pid != 0) {
        int status;
        for (auto pid : childPidVec) {
            waitpid(pid, &status, 0);
        }

        IPCMemRecord record2;
        record2.type = IPCOperationType::DESTROY_INFO;
        strcpy_s(record2.destroyInfo.name, sizeof(record2.destroyInfo.name), ipcMemNameWrong);
HandleIpcMemRecord(checker, record2, threadManager, RespFunc);
responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record2.type);
        ASSERT_EQ(response.status, ResponseStatus::FAIL);

        strcpy_s(record2.destroyInfo.name, sizeof(record2.destroyInfo.name), ipcMemName);
        HandleIpcMemRecord(checker, record2, threadManager, RespFunc);
        responseStr = ResponseHandler::response;
        ParseIPCResponse(responseStr, response);
        ASSERT_EQ(response.type, record2.type);
        ASSERT_EQ(response.status, ResponseStatus::SUCCESS);
        ResetIPCMap();
    }
}

static void FakeConfigFile(const Path &projectPath)
{
    Path configPath = projectPath / Path("kernel_config.bin");
    ofstream outfile;
    outfile.open(configPath.ToString().c_str(), ios::out);
}

TEST_F(TestCommand, fake_valid_dump_path_expect_detect_finish_success)
{
    Config config {};
    Command command(config, false, LogLv::INFO, logPath_);
    constexpr int loopNum = 3;
    for (size_t i = 0; i < loopNum; i++) {
        Path subDir{dumpPath_ + "/dumpData_0_" + to_string(i)};
        ASSERT_EQ(mkdir(subDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
        FakeConfigFile(subDir);
    }
    ASSERT_TRUE(DetectDumpProject(command, dumpPath_));
    ASSERT_FALSE(Path(dumpPath_).Exists());
}

TEST_F(TestCommand, fake_empty_config_dump_project_expect_detect_fail)
{
    Config config {};
    Command command(config, false, LogLv::INFO, logPath_);
    Path subDir{dumpPath_ + "/dumpData_0_0"};
    ASSERT_EQ(mkdir(subDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    ASSERT_FALSE(DetectDumpProject(command, dumpPath_));
    ASSERT_FALSE(Path(dumpPath_).Exists());
}

TEST_F(TestCommand, fake_invalid_number_in_dump_project_expect_detect_fail)
{
    Config config {};
    Command command(config, false, LogLv::INFO, logPath_);
    Path subDir{dumpPath_ + "/dumpData_a_0"};
    ASSERT_EQ(mkdir(subDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    FakeConfigFile(subDir);
    ASSERT_FALSE(DetectDumpProject(command, dumpPath_));
    ASSERT_FALSE(Path(dumpPath_).Exists());
}

TEST_F(TestCommand, fake_invalid_lower_line_in_dump_project_expect_detect_fail)
{
    Config config {};
    Command command(config, false, LogLv::INFO, logPath_);
    Path subDir{dumpPath_ + "/dump_Data_1_0"};
    ASSERT_EQ(mkdir(subDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    FakeConfigFile(subDir);
    ASSERT_FALSE(DetectDumpProject(command, dumpPath_));
    ASSERT_FALSE(Path(dumpPath_).Exists());
}

TEST_F(TestCommand, test_empty_dump_project_generated_expect_finish_ok)
{
    Config config {};
    Command command(config, false, LogLv::INFO, logPath_);
    ASSERT_FALSE(DetectDumpProject(command, dumpPath_));
    ASSERT_FALSE(Path(dumpPath_).Exists());
}

// 声明 command.cpp 中的 Sanitizer 命名空间函数（未在头文件中声明）
namespace Sanitizer {
std::vector<std::string> GetSortedProjects(const std::string &dumpPath);
}

// 覆盖 GetSortedProjects：非目录 / 无效子目录名 / 非数字 ID → 空；有效项目 → 排序
TEST_F(TestCommand, GetSortedProjects_AllPaths_expect_correct)
{
    EXPECT_TRUE(Sanitizer::GetSortedProjects("/nonexistent_path_xyz").empty());

    Path invalidDir{dumpPath_ + "/invalid_name"};
    ASSERT_EQ(mkdir(invalidDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    FakeConfigFile(invalidDir);
    EXPECT_TRUE(Sanitizer::GetSortedProjects(dumpPath_).empty());

    Path nonNumDir{dumpPath_ + "/dumpData_a_b"};
    ASSERT_EQ(mkdir(nonNumDir.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    FakeConfigFile(nonNumDir);
    EXPECT_TRUE(Sanitizer::GetSortedProjects(dumpPath_).empty());

    Path subDir1{dumpPath_ + "/dumpData_0_1"};
    Path subDir2{dumpPath_ + "/dumpData_0_0"};
    ASSERT_EQ(mkdir(subDir1.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    ASSERT_EQ(mkdir(subDir2.ToString().c_str(), DIR_DEFAULT_MOD), 0);
    FakeConfigFile(subDir1);
    FakeConfigFile(subDir2);
    auto result = Sanitizer::GetSortedProjects(dumpPath_);
    ASSERT_EQ(result.size(), 2U);
    EXPECT_TRUE(result[0].find("dumpData_0_0") != std::string::npos);
    EXPECT_TRUE(result[1].find("dumpData_0_1") != std::string::npos);
}

// 测试 IPC MAP_INFO 直接在父进程调用（覆盖 HandleHostMemRecord + MemoryRecordToSanitizerRecord）
TEST(Command, IPC_map_unmap_in_parent_expect_cover_handle_host_mem)
{
    const char *ipcMemName = "SHARED_MEM_PARENT";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, GetTestLogPath());
    Checker checker(config, false);
    ResetIPCMap();

    IPCMemRecord setRecord;
    setRecord.type = IPCOperationType::SET_INFO;
    setRecord.setInfo.addr = 0x1000;
    setRecord.setInfo.size = 4096;
    strcpy_s(setRecord.setInfo.name, sizeof(setRecord.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, setRecord, threadManager, RespFunc);

    IPCMemRecord mapRecord;
    mapRecord.type = IPCOperationType::MAP_INFO;
    mapRecord.mapInfo.addr = 0x2000;
    strcpy_s(mapRecord.mapInfo.name, sizeof(mapRecord.mapInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, mapRecord, threadManager, RespFunc);
    auto responseStr = ResponseHandler::response;
    IPCResponse response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    IPCMemRecord unmapRecord;
    unmapRecord.type = IPCOperationType::UNMAP_INFO;
    unmapRecord.unmapInfo.addr = 0x2000;
    HandleIpcMemRecord(checker, unmapRecord, threadManager, RespFunc);
    responseStr = ResponseHandler::response;
    ParseIPCResponse(responseStr, response);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    IPCMemRecord destroyRecord;
    destroyRecord.type = IPCOperationType::DESTROY_INFO;
    strcpy_s(destroyRecord.destroyInfo.name, sizeof(destroyRecord.destroyInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, destroyRecord, threadManager, RespFunc);

    ResetIPCMap();
}

// 通过真实连接覆盖内核摘要、越界记录、内存区域权限、非法KERNEL_RECORD和日志包的处理路径
TEST_F(TestCommandPackets, receive_kernel_and_boundary_packets_expect_processed)
{
    ScopedCommandLogCapture capture;
    ASSERT_TRUE(capture.IsOpen());
    const std::string payloadPath = dumpPath_ + "/kernel_and_boundary_packets.bin";
    const DeviceInfoSummary device{DeviceType::ASCEND_910_PREMIUM_A, 1, 4, 0};
    std::string bytes = Serialize(PacketHead{PacketType::DEVICE_SUMMARY, 0, 1}, device);

    auto addKernelSummary = [&bytes](uint64_t orderId, const std::string &name, bool isKernelWithDBI) {
        KernelSummary summary{};
        summary.pcStartAddr = 0x1000 + orderId;
        summary.blockDim = 1;
        summary.kernelType = KernelType::AIVEC;
        summary.isKernelWithDBI = isKernelWithDBI;
        summary.hasDebugLine = false;
        strcpy_s(summary.kernelName, sizeof(summary.kernelName), name.c_str());
        bytes += Serialize(PacketHead{PacketType::KERNEL_SUMMARY, 0, orderId}, summary);
    };
    addKernelSummary(2, "", false);
    addKernelSummary(3, "_Z3addii_mix_aic", true);
    addKernelSummary(4, "plain_kernel_name", false);
    addKernelSummary(5, "_Z3addii_mix_aiv", false);

    GMAddrOutOfBoundRecord outOfBoundRecord{0x1000, 0x100, 0x2000, 0x10};
    bytes += Serialize(PacketHead{PacketType::GM_ADDR_OUT_OF_BOUND_RECORD, 0, 6}, outOfBoundRecord);

    MemRegionPermissionDesc permission{0x3000, 0x100, 0, MSTX_MEM_PERMISSIONS_REGION_FLAGS_SHARED};
    bytes += Serialize(PacketHead{PacketType::MEM_REGION_PERMISSION, 0, 7}, permission);

    const std::string invalidBlock = "x";
    bytes += Serialize(PacketHead{PacketType::KERNEL_RECORD, 0, 8},
        static_cast<uint64_t>(invalidBlock.size())) + invalidBlock;

    const std::string marker = "kernel-and-boundary-packets-complete";
    bytes += Serialize(PacketHead{PacketType::LOG_STRING, 0, 9}, static_cast<uint64_t>(marker.size())) + marker;
    {
        std::ofstream payload(payloadPath, std::ios::binary);
        ASSERT_TRUE(payload.is_open());
        payload.write(bytes.data(), bytes.size());
        ASSERT_TRUE(payload.good());
    }

    const std::string client = R"(
import os, socket, sys
with socket.socket(socket.AF_UNIX, socket.SOCK_STREAM) as connection:
    connection.connect(('\0' + os.environ['MSOP_SOCKET_PATH']).ljust(108, '\0'))
    connection.recv(65536)
    with open(sys.argv[1], 'rb') as payload:
        connection.sendall(payload.read())
    connection.shutdown(socket.SHUT_WR)
)";
    RestoreConfig restoreConfig;
    Config config{.defaultCheck = true, .memCheck = true, .raceCheck = true, .checkCrossNpuRaces = true};
    Command command(config, false, LogLv::INFO, "");
    ProgramStatus status = command.Exec({"/usr/bin/python3", "-c", client, payloadPath});
    ASSERT_FALSE(status.launchError);
    ASSERT_TRUE(status.exitedNormally);
    ASSERT_EQ(status.exitCode, 0);

    const std::string output = capture.Read();
    EXPECT_NE(output.find("sanitizer on kernel unknown"), std::string::npos);
    EXPECT_NE(output.find("Start memcheck sanitizer on kernel \"add(int, int)\""), std::string::npos);
    EXPECT_NE(output.find("sanitizer on kernel plain_kernel_name"), std::string::npos);
    EXPECT_NE(output.find("ERROR: illegal write of size 16"), std::string::npos);
    EXPECT_NE(output.find("MemSize 1 is less than the required record protocol head size"), std::string::npos);
    EXPECT_NE(output.find("Some kernels skipped due to incomplete records"), std::string::npos);
    EXPECT_NE(output.find("HOOK: " + marker), std::string::npos);
    auto &sharedSpans = DeviceManager::Instance().GetSharedMemorySpans(0).GetSpans();
    ASSERT_EQ(sharedSpans.size(), 1U);
    EXPECT_EQ(sharedSpans.front().vmin, permission.addr);
    EXPECT_EQ(sharedSpans.front().vmax, permission.addr + permission.size);
}

// 覆盖共享内存销毁时向映射方投递 FREE、重复映射失败以及销毁后再解映射的分支
TEST_F(TestCommandPackets, IPC_destroy_with_sharee_and_unmap_after_destroy_expect_success)
{
    ScopedCommandLogCapture capture;
    ASSERT_TRUE(capture.IsOpen());
    const char *ipcMemName = "SHARED_MEM_DESTROY_WITH_SHAREE";
    Config config{
        .defaultCheck = true,
        .memCheck = true,
    };
    ThreadManager threadManager(config, false, LogLv::INFO, "");
    Checker checker(config, false);

    IPCMemRecord setRecord;
    setRecord.type = IPCOperationType::SET_INFO;
    setRecord.setInfo.addr = 0x1000;
    setRecord.setInfo.size = 4096;
    strcpy_s(setRecord.setInfo.name, sizeof(setRecord.setInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, setRecord, threadManager, RespFunc);

    IPCMemRecord mapRecord;
    mapRecord.type = IPCOperationType::MAP_INFO;
    mapRecord.mapInfo.addr = 0x2000;
    strcpy_s(mapRecord.mapInfo.name, sizeof(mapRecord.mapInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, mapRecord, threadManager, RespFunc);
    IPCResponse response;
    ParseIPCResponse(ResponseHandler::response, response);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    HandleIpcMemRecord(checker, mapRecord, threadManager, RespFunc);
    ParseIPCResponse(ResponseHandler::response, response);
    ASSERT_EQ(response.status, ResponseStatus::FAIL);

    IPCMemRecord destroyRecord;
    destroyRecord.type = IPCOperationType::DESTROY_INFO;
    strcpy_s(destroyRecord.destroyInfo.name, sizeof(destroyRecord.destroyInfo.name), ipcMemName);
    HandleIpcMemRecord(checker, destroyRecord, threadManager, RespFunc);
    ParseIPCResponse(ResponseHandler::response, response);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    IPCMemRecord unmapRecord;
    unmapRecord.type = IPCOperationType::UNMAP_INFO;
    unmapRecord.unmapInfo.addr = 0x2000;
    HandleIpcMemRecord(checker, unmapRecord, threadManager, RespFunc);
    ParseIPCResponse(ResponseHandler::response, response);
    ASSERT_EQ(response.status, ResponseStatus::SUCCESS);

    checker.Finish();
    EXPECT_NE(capture.Read().find("Freeing sharee GM: addr:0x2000"), std::string::npos);
}
