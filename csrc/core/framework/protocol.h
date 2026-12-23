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


#ifndef CORE_FRAMEWORK_PROTOCOL_H
#define CORE_FRAMEWORK_PROTOCOL_H

#include <map>
#include <string>
#include <memory>
#include <cstdint>
#include <algorithm>
#include <utility>
#include <deque>

#include "binary_buffer.h"
#include "record_defs.h"
#include "utility/result.h"
#include "utility/types.h"

namespace Sanitizer {

enum class PacketType : uint32_t {
    // 各工具通用的协议
    DEVICE_SUMMARY = 0,  // 设备信息
    KERNEL_SUMMARY,      // 算子运行时信息
    KERNEL_BINARY,       // 算子二进制
    LOG_STRING,          // 子进程日志信息
    KERNEL_BINARY_FD = 4, // The frame carries one SCM_RIGHTS descriptor.

    // sanitizer 特有的协议
    MEMORY_RECORD = 1000,  // Host 侧内存操作记录
    KERNEL_RECORD,       // kernel 侧上报的记录块
    IPC_RECORD,          // IPC 类操作记录
    MEM_REGION_PERMISSION, // 内存权限分配
    SANITIZER_RECORD,    // 用于上报 SanitizerRecord 记录
    GM_ADDR_OUT_OF_BOUND_RECORD,  // GM地址越界写记录
    PEER_ACCESS_RECORD, // ACL peerAccess 访存关系
    P2P_MAPPING_RECORD, // HCCL窗口的精确地址授权
    KERNEL_REPORT_BEGIN, // 成功同步后的回传组，占据一个全局编号
    KERNEL_REPORT_END, // 组内记录及辅助清理正常结束，无载荷
    KERNEL_REPORT_ABORT, // 回传提前结束，记录不完整，无载荷
    HOST_MEMORY_RECORD,  // 带调用栈的 Host 内存操作记录

    // 用于server向client发送的消息
    IPC_RESPONSE = 3000,
    KERNEL_RECORD_RESPONSE,

    INVALID = ~0U,
};

struct PacketHead {
    PacketType type;
    uint32_t groupSequence; // 普通包和组起点为0；组内包从1连续递增
    uint64_t orderId; // 业务包编号，Host PID 内所有设备连接共用
};

class Packet {
public:
    /// 文件映射信息载荷，用于 Packet 联合体中。因此使用在联合体中因此必须是 POD
    /// 类型，生命周期与 Packet 类相同
    struct BinaryPayload {
        uint64_t len;  // 文件映射信息缓冲区长度
        char *buf;     // 文件映射信息缓冲区指针
    };

    using KernelRecord = TaggedType<std::string, struct KernelRecordTag>;
    using KernelBinary = TaggedType<std::string, struct KernelBinaryTag>;
    using LogString = TaggedType<std::string, struct LogStringTag>;

    union Payload {
        DeviceInfoSummary deviceSummary;
        KernelSummary kernelSummary;
        SanitizerRecord sanitizerRecord;
        HostMemRecord hostMemRecord;
        BinaryPayload binary;
        IPCMemRecord ipcMemRecord;
        MemRegionPermissionDesc memPermission;
        GMAddrOutOfBoundRecord gmAddrOutOfBoundRecord;
        PeerAccessRecord peerAccessRecord;
        P2PMappingRecord p2pMappingRecord;
    };

public:
    Packet(void) : type_{PacketType::INVALID}, payload_{} { }
    Packet(Packet const &rhs)
        : type_{rhs.type_}, orderId_{rhs.orderId_}, groupSequence_{rhs.groupSequence_}, payload_{rhs.payload_},
          binaryHolder_{rhs.binaryHolder_}, binaryBuffer_{rhs.binaryBuffer_} {
        /// 二进制载荷由 binaryHolder_ / binaryBuffer_ 持有，拷贝后重新绑定 buf 指针
        RebindBinary();
    }
    Packet(Packet &&rhs) noexcept
        : type_{rhs.type_}, orderId_{rhs.orderId_}, groupSequence_{rhs.groupSequence_}, payload_{rhs.payload_},
          binaryHolder_{std::move(rhs.binaryHolder_)}, binaryBuffer_{std::move(rhs.binaryBuffer_)} {
        /// 所有权随 binaryHolder_ / binaryBuffer_ 转移，重新绑定 buf 指针；并将被移出对象的 buf 置空，避免悬垂
        RebindBinary();
        rhs.RebindBinary();
    }
    // 无载荷的回传组控制包
    explicit Packet(PacketType type) : type_{type}, payload_{} { }
    explicit Packet(DeviceInfoSummary const &summary) : type_{PacketType::DEVICE_SUMMARY}
    {
        payload_.deviceSummary = summary;
    }
    explicit Packet(KernelSummary const &summary) : type_{PacketType::KERNEL_SUMMARY}
    {
        payload_.kernelSummary = summary;
    }
    explicit Packet(HostMemRecord const &record) : type_{PacketType::MEMORY_RECORD}
    {
        payload_.hostMemRecord = record;
    }
    explicit Packet(IPCMemRecord const &ipcMemRecord) : type_{PacketType::IPC_RECORD}
    {
        payload_.ipcMemRecord = ipcMemRecord;
    }
    // 将跨卡访问关系记录包装为协议数据包。
    explicit Packet(PeerAccessRecord const &record) : type_{PacketType::PEER_ACCESS_RECORD} {
        payload_.peerAccessRecord = record;
    }
    explicit Packet(P2PMappingRecord const &record) : type_{PacketType::P2P_MAPPING_RECORD} {
        payload_.p2pMappingRecord = record;
    }
    explicit Packet(SanitizerRecord const &record) : type_{PacketType::SANITIZER_RECORD}
    {
        payload_.sanitizerRecord = record;
        RebindBinary();
    }
    Packet(SanitizerRecord const &record, std::string backtrace)
        : type_{PacketType::HOST_MEMORY_RECORD}, binaryHolder_{std::move(backtrace)}
    {
        payload_.sanitizerRecord = record;
        RebindBinary();
    }
    explicit Packet(MemRegionPermissionDesc const &desc) : type_{PacketType::MEM_REGION_PERMISSION}
    {
        payload_.memPermission = desc;
    }
    explicit Packet(GMAddrOutOfBoundRecord const &record) : type_{PacketType::GM_ADDR_OUT_OF_BOUND_RECORD}
    {
        payload_.gmAddrOutOfBoundRecord = record;
    }
    Packet(PacketType type, std::string const &binaryData) : type_{type}, binaryHolder_{binaryData}
    {
        RebindBinary();
    }
    // 右值版本：直接 move 接管二进制，不做整块拷贝
    Packet(PacketType type, std::string &&binaryData) : type_{type}, binaryHolder_{std::move(binaryData)}
    {
        RebindBinary();
    }
    explicit Packet(KernelBinary const &kernelBinary) : Packet(PacketType::KERNEL_BINARY, kernelBinary.value) { }
    explicit Packet(KernelBinary &&kernelBinary) : Packet(PacketType::KERNEL_BINARY, std::move(kernelBinary.value)) { }
    // fd 路径：二进制已由 BinaryBuffer 持有（mmap zero-copy）
    Packet(PacketType type, BinaryBuffer::Ptr buffer) : type_{type}, binaryBuffer_{std::move(buffer)}
    {
        RebindBinary();
    }
    explicit Packet(LogString const &logString) : Packet(PacketType::LOG_STRING, logString.value) { }
    explicit Packet(LogString &&logString) : Packet(PacketType::LOG_STRING, std::move(logString.value)) { }
    explicit Packet(KernelRecord const &kernelRecord) : Packet(PacketType::KERNEL_RECORD, kernelRecord.value) { }
    explicit Packet(KernelRecord &&kernelRecord) : Packet(PacketType::KERNEL_RECORD, std::move(kernelRecord.value)) { }
    ~Packet(void) = default;

    inline static bool IsBinaryPacket(PacketType type)
    {
        return type == PacketType::KERNEL_BINARY ||
            type == PacketType::LOG_STRING || type == PacketType::KERNEL_RECORD;
    }

    Packet &operator=(Packet rhs)
    {
        Swap(rhs);
        return *this;
    }

    void Swap(Packet &rhs) noexcept
    {
        std::swap(type_, rhs.type_);
        std::swap(orderId_, rhs.orderId_);
        std::swap(groupSequence_, rhs.groupSequence_);
        std::swap(payload_, rhs.payload_);
        std::swap(binaryHolder_, rhs.binaryHolder_);
        std::swap(binaryBuffer_, rhs.binaryBuffer_);
        RebindBinary();
        rhs.RebindBinary();
    }
    PacketType GetType(void) const
    {
        return type_;
    }
    uint64_t GetOrderId() const { return orderId_; }
    void SetOrderId(uint64_t orderId) { orderId_ = orderId; }
    uint32_t GetGroupSequence() const { return groupSequence_; }
    void SetGroupSequence(uint32_t sequence) { groupSequence_ = sequence; }
    Payload const &GetPayload(void) const
    {
        return payload_;
    }
    // fd 路径下返回 mmap'd BinaryBuffer；字节流路径返回 nullptr
    BinaryBuffer::Ptr GetBinaryBuffer(void) const
    {
        return binaryBuffer_;
    }

private:
    PacketType type_;
    // 解析后的业务包号，随 Packet 拷贝或移动到按 PID 排序的队列中，供后续按顺序处理
    uint64_t orderId_{};
    uint32_t groupSequence_{}; // 随包移动，用于同一全局位置内的流式排序
    Payload payload_;
    /// 二进制载荷或 Host 调用栈的实际存储，随对象生命周期自动释放
    std::string binaryHolder_;
    /// fd 路径的二进制存储（mmap zero-copy），与 binaryHolder_ 二选一
    BinaryBuffer::Ptr binaryBuffer_;

    void RebindBinary(void)
    {
        if ((type_ == PacketType::SANITIZER_RECORD || type_ == PacketType::HOST_MEMORY_RECORD) &&
            payload_.sanitizerRecord.version == RecordVersion::MEMORY_RECORD) {
            payload_.sanitizerRecord.payload.memoryRecord.backtrace =
                binaryHolder_.empty() ? nullptr : binaryHolder_.c_str();
            return;
        }
        if (!IsBinaryPacket(type_)) {
            return;
        }
        if (binaryBuffer_ != nullptr) {
            payload_.binary.len = binaryBuffer_->size();
            payload_.binary.buf = binaryBuffer_->empty()
                ? nullptr
                : const_cast<char *>(binaryBuffer_->data()); // NOLINT(cppcoreguidelines-pro-type-const-cast)
            return;
        }
        payload_.binary.len = binaryHolder_.size();
        payload_.binary.buf = binaryHolder_.empty() ? nullptr : &binaryHolder_[0];
    }
};

// Protocol类接收数据，根据协议解包
class Protocol {
public:
    Protocol() = default;
    virtual ~Protocol() = default;
    void Feed(std::string const &msg) { Feed(msg, ReceivedFd{}); }
    virtual void Feed(std::string const &msg, ReceivedFd fd) = 0;
    virtual Packet GetPacket(void) = 0;
    virtual const char *GetError() const = 0;
    virtual bool Finish() = 0;
};

/*
    MemCheckProtocol类在使能mem_check时创建，用于在内存检测模式下解析从客户端传回的数据
    +------+                   +------+
    |      | ----------------> |      |
    |server|                   |client|
    |      | <---------------- |      |
    +------+                   +------+
    server与client按照如下顺序交互：
step 1       -------传递信息头----->        告知使能模式
step 2       <------传递信息头------        回传设备信息、桩版本号、记录的blockSize等信息
step 3       <---传递host记录-------        回传host侧记录，作为单独一个block
step 4       <---传递device侧记录---        回传device侧记录，每个核的操作记录存放在一个
                                            block中，server接收到全部block后开始解析记录
step 5       <---传递free记录-------        单条传输host侧的free记录

注：
    1. step3,4中服务端按照如下协议提取记录：
       [block-malloc][记录1][记录2][...][block-core0][记录1][记录2]...[block-core1][记录1]
       [记录2]...[block-core2]...
    2. 若测试程序具有多个核函数，则每个核函数会重复一次step2~5
*/
class MemCheckProtocol : public Protocol {
public:
    MemCheckProtocol();
    ~MemCheckProtocol() override = default;
    using Protocol::Feed;
    void Feed(std::string const &msg, ReceivedFd fd) override;
    Packet GetPacket(void) override;
    const char *GetError() const override { return error_.empty() ? nullptr : error_.c_str(); }
    bool Finish() override;

private:
    bool GetPacketHead(PacketHead &head) const;
    bool GetBinaryData(std::string &data);
    Packet GetPayLoad(PacketHead head);

    template <typename TriviallyCopyableT>
    Packet GetTriviallyCopyable(void);
    template <typename BinaryDataT>
    Packet GetBinaryDataPacket(void);

    Packet GetKernelBinaryPacket(void);
    Packet GetHostMemoryPacket(void);
    inline bool CheckBinarySize(uint64_t size);
    void Fail(std::string reason);

    class Extractor;
    std::shared_ptr<Extractor> extractor_;
    PacketHead head_{PacketType::INVALID, 0, 0};
    uint64_t binarySize_{0};
    uint64_t bytesToDiscard_{0};
    bool discardPacket_{false};
    std::deque<ReceivedFd> binaryFds_;
    std::string error_;
};

enum class ResponseStatus : uint32_t { SUCCESS = 0, FAIL = 1000 };

struct IPCResponse {
    IPCOperationType type;
    ResponseStatus status;
    // MAP成功时返回导出方的逻辑窗口长度，供注入侧在线检测使用
    uint64_t size;
};

struct KernelRecordResponse {
    uint32_t blockIdx;
    ResponseStatus status;
};

} // namespace Sanitizer
#endif
