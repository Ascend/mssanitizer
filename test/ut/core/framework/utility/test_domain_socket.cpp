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


#include <chrono>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <gtest/gtest.h>
#include <sys/socket.h>
#include <thread>
#include <utility>
#include <vector>

#include "utility/domain_socket.h"
#include "utility/recv_fd.h"

using namespace Sanitizer;

namespace {
thread_local int nextRecvError = 0;
thread_local bool nextSendMakesNoProgress = false;
}

extern "C" ssize_t __real_recvmsg(int fd, msghdr *message, int flags);
extern "C" ssize_t __real_send(int fd, const void *data, size_t size, int flags);

extern "C" ssize_t __wrap_recvmsg(int fd, msghdr *message, int flags) {
    if (const int error = std::exchange(nextRecvError, 0)) {
        errno = error;
        return -1;
    }
    return __real_recvmsg(fd, message, flags);
}

extern "C" ssize_t __wrap_send(int fd, const void *data, size_t size, int flags) {
    if (std::exchange(nextSendMakesNoProgress, false)) {
        errno = EPIPE;
        return 0;
    }
    return __real_send(fd, data, size, flags);
}

namespace {

ssize_t SendDescriptors(int socket, const std::vector<int> &fds) {
    char marker = 'F';
    iovec io{&marker, 1};
    const size_t bytes = fds.size() * sizeof(int);
    std::vector<char> control(CMSG_SPACE(bytes));
    msghdr header{};
    header.msg_iov = &io;
    header.msg_iovlen = 1;
    header.msg_control = control.data();
    header.msg_controllen = control.size();
    auto *cmsg = CMSG_FIRSTHDR(&header);
    cmsg->cmsg_level = SOL_SOCKET;
    cmsg->cmsg_type = SCM_RIGHTS;
    cmsg->cmsg_len = CMSG_LEN(bytes);
    std::memcpy(CMSG_DATA(cmsg), fds.data(), bytes);
    return sendmsg(socket, &header, 0);
}

// 测试基础套接字的创建和销毁
TEST(DomainSocketTest, CreateSocket) {
    std::string socketPath = "/tmp/msop_connect.202511121057.12345.sock";
    Sanitizer::DomainSocket domainSocket(socketPath);
    EXPECT_EQ(!domainSocket.CreateSocket().Fail(), true);
    EXPECT_EQ(!domainSocket.Clean().Fail(), true);
}

// 测试 DomainSocketServer 的 ListenAndBind 和 Accept 功能
TEST(DomainSocketServerTest, ListenAndAcceptClient) {
    std::string socketPath = "/tmp/msop_connect.202511121057.12345.sock";
    std::size_t maxClientNum = 1;
    Sanitizer::DomainSocketServer server(socketPath, maxClientNum);

    EXPECT_EQ(!server.ListenAndBind().Fail(), true);

    // 创建客户端以测试连接
    Sanitizer::DomainSocketClient client(socketPath);
    EXPECT_EQ(!client.Connect().Fail(), true);

    Sanitizer::DomainSocketServer::ClientId clientId;
    EXPECT_EQ(!server.Accept(clientId).Fail(), true);
    EXPECT_EQ(server.GetClientNum(), 1);

    EXPECT_EQ(!server.Clean().Fail(), true);
}

// 测试 DomainSocketServer 和 DomainSocketClient 的 Read 和 Write 功能
TEST(DomainSocketServerClientTest, ServerClientReadWrite) {
    std::string socketPath = "/tmp/msop_connect.202511121057.12345.sock";
    std::size_t maxClientNum = 1;
    Sanitizer::DomainSocketServer server(socketPath, maxClientNum);
    ASSERT_EQ(!server.ListenAndBind().Fail(), true);

    Sanitizer::DomainSocketClient client(socketPath);
    ASSERT_EQ(!client.Connect().Fail(), true);

    Sanitizer::DomainSocketServer::ClientId clientId;
    ASSERT_EQ(!server.Accept(clientId).Fail(), true);

    // 测试写入和读取
    std::string writeMessage = "Hello, DomainSocket!";
    size_t sentBytes;
    EXPECT_EQ(!client.Write(writeMessage, sentBytes).Fail(), true);
    EXPECT_EQ(sentBytes, writeMessage.size());

    std::string readMessage;
    size_t receivedBytes;
    ReceivedFd receivedFd;
    EXPECT_FALSE(server.Read(clientId, readMessage, writeMessage.size(), receivedFd).Fail());
    EXPECT_EQ(readMessage, writeMessage);

    // 反向通信测试
    std::string serverMessage = "Hello from server!";
    EXPECT_EQ(!server.Write(clientId, serverMessage, sentBytes).Fail(), true);
    EXPECT_EQ(sentBytes, serverMessage.size());

    EXPECT_EQ(!client.Read(readMessage, serverMessage.size(), receivedBytes).Fail(), true);
    EXPECT_EQ(receivedBytes, serverMessage.size());
    EXPECT_EQ(readMessage, serverMessage);

    // An empty send result is not a syscall error and must not report stale errno.
    nextSendMakesNoProgress = true;
    auto noProgress = server.Write(clientId, serverMessage, sentBytes);
    EXPECT_TRUE(noProgress.Fail());
    EXPECT_EQ(sentBytes, 0U);
    EXPECT_EQ(noProgress.GetDescription(), "write failed: send made no progress");

    EXPECT_EQ(!server.Clean().Fail(), true);
}

TEST(DomainSocketServerClientTest, fd_metadata_ends_the_read_even_with_preceding_bytes) {
    const std::string path = "/tmp/msop-fd-marker-" + std::to_string(getpid()) + ".sock";
    DomainSocketServer server(path, 1);
    ASSERT_FALSE(server.ListenAndBind().Fail());
    DomainSocketClient client(path);
    ASSERT_FALSE(client.Connect().Fail());
    DomainSocketServer::ClientId clientId;
    ASSERT_FALSE(server.Accept(clientId).Fail());

    size_t sent = 0;
    ASSERT_FALSE(client.Write("ordinary", sent).Fail());
    const int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    ReceivedFd owned(fd);
    ASSERT_EQ(SendDescriptors(client.sfd_, {fd}), 1);
    ASSERT_FALSE(client.Write("rest", sent).Fail());

    std::string bytes;
    ReceivedFd receivedFd;
    ASSERT_FALSE(server.Read(clientId, bytes, 64, receivedFd).Fail());
    EXPECT_EQ(bytes, "ordinaryF");
    EXPECT_TRUE(static_cast<bool>(receivedFd));
    ASSERT_FALSE(server.Read(clientId, bytes, 64, receivedFd).Fail());
    EXPECT_EQ(bytes, "rest");
    EXPECT_FALSE(static_cast<bool>(receivedFd));

    ASSERT_EQ(shutdown(client.sfd_, SHUT_WR), 0);
    EXPECT_FALSE(server.Read(clientId, bytes, 64, receivedFd).Fail());
    EXPECT_TRUE(bytes.empty());
    EXPECT_FALSE(static_cast<bool>(receivedFd));
}

TEST(DomainSocketServerClientTest, reports_socket_read_errors_without_ending_the_stream) {
    const std::string path = "/tmp/msop-read-retry-" + std::to_string(getpid()) + ".sock";
    DomainSocketServer server(path, 1);
    DomainSocketClient client(path);
    ASSERT_FALSE(server.ListenAndBind().Fail());
    ASSERT_FALSE(client.Connect().Fail());
    DomainSocketServer::ClientId id;
    ASSERT_FALSE(server.Accept(id).Fail());
    size_t sent = 0;
    ASSERT_FALSE(client.Write("data", sent).Fail());
    std::string bytes;
    ReceivedFd receivedFd;
    for (int error : {EINTR, EAGAIN, ECONNRESET}) {
        nextRecvError = error;
        EXPECT_TRUE(server.Read(id, bytes, 64, receivedFd).Fail());
        EXPECT_TRUE(bytes.empty());
    }
    EXPECT_FALSE(server.Read(id, bytes, 64, receivedFd).Fail());
    EXPECT_EQ(bytes, "data");
}

TEST(DomainSocketServerClientTest, rejects_multiple_or_truncated_received_descriptors) {
    const int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    ReceivedFd owned(fd);
    for (size_t count : {2U, 32U}) {
        SCOPED_TRACE(count);
        const std::string path = "/tmp/msop-read-fds-" + std::to_string(getpid()) + "-" + std::to_string(count);
        DomainSocketServer server(path, 1);
        DomainSocketClient client(path);
        ASSERT_FALSE(server.ListenAndBind().Fail());
        ASSERT_FALSE(client.Connect().Fail());
        DomainSocketServer::ClientId id;
        ASSERT_FALSE(server.Accept(id).Fail());
        ASSERT_EQ(SendDescriptors(client.sfd_, std::vector<int>(count, fd)), 1);
        std::string bytes;
        ReceivedFd receivedFd;
        EXPECT_FALSE(server.Read(id, bytes, 64, receivedFd).Fail());
        EXPECT_FALSE(static_cast<bool>(receivedFd));
        EXPECT_TRUE(bytes.empty());
    }
}

} // namespace
