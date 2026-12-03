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

#ifndef CORE_UTILITY_RECV_FD_H
#define CORE_UTILITY_RECV_FD_H

#include <unistd.h>

namespace Sanitizer {

class ReceivedFd {
public:
    ReceivedFd() = default;
    explicit ReceivedFd(int fd) : fd_(fd) {}
    ~ReceivedFd() { Reset(); }
    ReceivedFd(const ReceivedFd &) = delete;
    ReceivedFd &operator=(const ReceivedFd &) = delete;
    ReceivedFd(ReceivedFd &&other) noexcept : fd_(other.Release()) {}
    ReceivedFd &operator=(ReceivedFd &&other) noexcept {
        if (this != &other) {
            Reset();
            fd_ = other.Release();
        }
        return *this;
    }
    explicit operator bool() const { return fd_ >= 0; }
    int Get() const { return fd_; }
    int Release() {
        const int fd = fd_;
        fd_ = -1;
        return fd;
    }

private:
    void Reset() {
        if (fd_ >= 0) {
            close(fd_);
        }
    }
    int fd_{-1};
};

} // namespace Sanitizer

#endif // CORE_UTILITY_RECV_FD_H
