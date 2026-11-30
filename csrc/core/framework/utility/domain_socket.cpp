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


#include "domain_socket.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <iostream>
#include <unistd.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <thread>
#include <system_error>
#include "umask_guard.h"
#include "securec.h"
#include "file_system.h"
#include "log.h"
#include "recv_fd.h"

#ifndef MSG_CMSG_CLOEXEC
#define MSG_CMSG_CLOEXEC 0
#endif

namespace {
constexpr mode_t SOCK_UMASK = 0177;
}

namespace Sanitizer {
DomainSocket::DomainSocket(std::string socketPath) : socketPath_(socketPath) { }

DomainSocket::~DomainSocket()
{
    if (sfd_ != -1) {
        close(sfd_);
    }
}

Result DomainSocket::CreateSocket()
{
    Result result;
    sfd_ = socket(AF_UNIX, SOCK_STREAM, 0);
    if (sfd_ == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("socket failed. " + ec.message());
        return result;
    }

    if (memset_s(&addr_, sizeof(addr_), 0, sizeof(addr_)) != 0) {
        result.SetError("socket struct memset_s zero failed.");
        return result;
    }
    addr_ = sockaddr_un{};
    addr_.sun_family = AF_UNIX;
    size_t minSunPathLeft = 2;
    socketPath_.copy(addr_.sun_path + 1, std::min(sizeof(addr_.sun_path) - minSunPathLeft, socketPath_.size()));

    auto timeout = timeval {};
    timeout.tv_sec = 1;
    timeout.tv_usec = 0;
    if (setsockopt(sfd_, SOL_SOCKET, SO_RCVTIMEO, &timeout,
        sizeof(timeout)) == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("setsockopt failed. " + ec.message());
        return result;
    }
    int opt = 1;
    if (setsockopt(sfd_, SOL_SOCKET, SO_PASSCRED, &opt, sizeof(opt)) == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("Socket set SO_PEERCRED failed: " + ec.message());
        return result;
    }

    return result;
}

Result DomainSocket::Clean(void)
{
    Result result;
    if (remove(addr_.sun_path) == -1 && errno != ENOENT) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("remove failed. " + ec.message());
    }
    return result;
}

DomainSocketServer::DomainSocketServer(std::string socketPath, std::size_t maxClientNum)
    : DomainSocket(socketPath), maxClientNum_(maxClientNum) { }

DomainSocketServer::~DomainSocketServer(void)
{
    for (int32_t fd : cfds_) {
        close(fd);
    }
    unlink(addr_.sun_path);
}

Result DomainSocketServer::ListenAndBind()
{
    //  for server: socket() -> bind() -> listen -> accept() -> read/write()
    Result result = CreateSocket();
    if (result.Fail()) {
        return result;
    }
    {
        UmaskGuard umaskGuard(SOCK_UMASK);
        if (bind(sfd_, reinterpret_cast<sockaddr *>(&addr_), sizeof(addr_)) == -1) {
            std::error_condition ec(errno, std::generic_category());
            result.SetError("bind failed. " + ec.message());
            return result;
        }
    }

    if (listen(sfd_, 1) == -1) { // 仅支持最多1个client
        std::error_condition ec(errno, std::generic_category());
        result.SetError("listen failed. " + ec.message());
        return result;
    }
    return result;
}

Result DomainSocketServer::Accept(ClientId &id)
{
    Result result;
    if (cfds_.size() >= maxClientNum_) {
        result.SetError("over max client num. " + std::string(strerror(errno)));
        return result;
    }
    int32_t cfd = accept(sfd_, nullptr, nullptr);
    if (cfd == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("accept failed. " + ec.message());
        return result;
    }
    // 获取客户端凭证（uid/gid）
    struct ucred cred{};
    socklen_t cred_len = sizeof(cred);
    if (getsockopt(cfd, SOL_SOCKET, SO_PEERCRED, &cred, &cred_len) == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("get client SO_PEERCRED failed: " + ec.message());
        close(cfd);
        return result;
    }
    // 检查客户端凭证（uid/gid）与当前进程是否一致
    if (getuid() != cred.uid || getgid() != cred.gid) {
        result.SetError("client SO_PEERCRED check permission failed, recv id: uid=" + std::to_string(cred.uid) +
                        ", gid=" + std::to_string(cred.gid));
        close(cfd);
        return result;
    }
    {
        std::lock_guard<std::mutex> guard(cfdsMutex_);
        id = cfds_.size();
        cfds_.push_back(cfd);
        clientPids_.push_back(cred.pid);
    }
    return result;
}

std::size_t DomainSocketServer::GetClientNum() const
{
    return cfds_.size();
}

pid_t DomainSocketServer::GetClientPid(ClientId id) {
    std::lock_guard<std::mutex> guard(cfdsMutex_);
    return id < clientPids_.size() ? clientPids_[id] : -1;
}

Result DomainSocketServer::Read(ClientId id, std::string &message, size_t maxBytes, ReceivedFd &receivedFd) {
    message.clear();
    receivedFd = {};
    int32_t cfd;
    {
        std::lock_guard<std::mutex> guard(cfdsMutex_);
        if (id >= cfds_.size() || cfds_[id] == -1) {
            return Result("invalid client id");
        }
        cfd = cfds_[id];
    }

    // 复用 thread_local 缓冲，避免每次 Read 都分配（大内核二进制场景下按 MB 级分片读取）
    static thread_local std::vector<char> buffer;
    if (buffer.size() < maxBytes) {
        buffer.resize(maxBytes);
    }
    // P3：用 recvmsg 接收，以便捕获发送方经 SCM_RIGHTS 传来的内核二进制 fd（零拷贝传输）
    struct iovec iov = {};
    iov.iov_base = buffer.data();
    iov.iov_len = maxBytes;
    // 需同时容纳 SO_PASSCRED 带来的 SCM_CREDENTIALS 与 SCM_RIGHTS（若缓冲过小，fd 会被截断丢弃）
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof(struct ucred)) + CMSG_SPACE(sizeof(int))] = {};
    struct msghdr msgHdr = {};
    msgHdr.msg_iov = &iov;
    msgHdr.msg_iovlen = 1;
    msgHdr.msg_control = control;
    msgHdr.msg_controllen = sizeof(control);
    ssize_t ret = recvmsg(cfd, &msgHdr, MSG_CMSG_CLOEXEC);
    if (ret == -1) {
        return Result("recv failed. " + std::string(strerror(errno)));
    }
    bool invalidAncillary = (msgHdr.msg_flags & MSG_CTRUNC) != 0;
    for (struct cmsghdr *cmsg = CMSG_FIRSTHDR(&msgHdr); cmsg != nullptr; cmsg = CMSG_NXTHDR(&msgHdr, cmsg)) {
        if (cmsg->cmsg_level != SOL_SOCKET || cmsg->cmsg_type != SCM_RIGHTS ||
            cmsg->cmsg_len < CMSG_LEN(sizeof(int))) {
            continue;
        }
        const size_t size = cmsg->cmsg_len - CMSG_LEN(0);
        for (size_t offset = 0; offset + sizeof(int) <= size; offset += sizeof(int)) {
            int fd = -1;
            std::memcpy(&fd, CMSG_DATA(cmsg) + offset, sizeof(fd));
            ReceivedFd next(fd);
            if (receivedFd || !next) {
                invalidAncillary = true;
            } else {
                receivedFd = std::move(next);
            }
        }
    }
    if (invalidAncillary || (receivedFd && ret == 0)) {
        // 附带数据已损坏，关闭连接并向读循环返回空消息，避免继续解析后续字节。
        std::fprintf(stderr, "[mssanitizer] ERROR: Detection incomplete: Invalid or truncated IPC ancillary data\n");
        receivedFd = {};
        shutdown(cfd, SHUT_RDWR);
        return {};
    }
    message.assign(buffer.data(), static_cast<size_t>(ret));
    return {};
}

void DomainSocketServer::ShutdownClient(ClientId id) {
    std::lock_guard<std::mutex> guard(cfdsMutex_);
    if (id < cfds_.size() && cfds_[id] >= 0) {
        shutdown(cfds_[id], SHUT_RDWR);
    }
}

Result DomainSocketServer::Write(ClientId id, const std::string &message, size_t &sentBytes)
{
    Result result;
    int32_t cfd;
    {
        std::lock_guard<std::mutex> guard(cfdsMutex_);
        if (id >= cfds_.size() || cfds_[id] == -1) {
            result.SetError("invalid client id ");
            return result;
        }
        cfd = cfds_[id];
    }

    auto buffer = message.data();
    auto size = message.size();
    ssize_t ret;
    sentBytes = 0;

    while (size > 0) {
        // 对端关闭时 write 可能触发 SIGPIPE；用 MSG_NOSIGNAL 避免终止进程。
        // ret > 0 为本次发送字节数，ret == 0 为无进展，ret < 0 为出错。
        ret = send(cfd, buffer, size, MSG_NOSIGNAL);
        if (ret <= 0) {
            result.SetError(
                ret == 0 ? "write failed: send made no progress" : "write failed. " + std::string(strerror(errno)));
            break;
        }
        size_t writeBytes = static_cast<size_t>(ret);
        sentBytes += writeBytes;
        size -= writeBytes;
        buffer += writeBytes;
    }
    return result;
}

DomainSocketClient::DomainSocketClient(std::string socketPath) : DomainSocket(socketPath) {}

DomainSocketClient::~DomainSocketClient(void) { }

Result DomainSocketClient::Connect()
{
    // for client: socket() -> connect() -> read/write()
    Result result = CreateSocket();
    if (result.Fail()) {
        std::cerr<<"Error in create socket:"<<strerror(errno)<<"(errno:"<<errno<<")"<<std::endl;
        return result;
    }
    // client uses socket sfd_ for read/write operation
    if (connect(sfd_, reinterpret_cast<sockaddr *>(&addr_), sizeof(addr_)) == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("connect failed. " + ec.message());
        return result;
    }
    return result;
}

Result DomainSocketClient::Read(std::string &message, uint64_t maxBytes, size_t &receivedBytes)
{
    Result result;
    if (sfd_ == -1) {
        result.SetError("connect failed. ");
        return result;
    }

    static thread_local std::vector<char> buffer;
    if (buffer.size() < maxBytes) {
        buffer.resize(maxBytes);
    }
    ssize_t ret = read(sfd_, buffer.data(), maxBytes);
    if (ret == -1) {
        std::error_condition ec(errno, std::generic_category());
        result.SetError("read failed. " + ec.message());
        return result;
    }
    receivedBytes = static_cast<size_t>(ret);
    message.assign(buffer.data(), receivedBytes);
    return result;
}

Result DomainSocketClient::Write(const std::string &message, size_t &sentBytes)
{
    Result result;
    if (sfd_ == -1) {
        result.SetError("connect failed. ");
        return result;
    }

    auto buffer = message.data();
    auto size = message.size();
    ssize_t ret;
    sentBytes = 0;

    while (size > 0) {
        ret = write(sfd_, buffer, size);
        if (ret == -1) {
            // 如果write返回-1，则直接返回，sentBytes返回已发送字节数
            std::error_condition ec(errno, std::generic_category());
            result.SetError("write failed. " + ec.message());
            break;
        }
        // 发送成功，ret为已发送字节数
        size_t writeBytes = static_cast<size_t>(ret);
        sentBytes += writeBytes;
        size -= writeBytes;
        buffer += writeBytes;
    }

    return result;
}

}
