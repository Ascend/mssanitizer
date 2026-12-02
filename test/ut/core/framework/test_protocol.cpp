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
#include <fcntl.h>
#include <thread>

#include "fd_test_util.h"
#include "protocol.h"
#include "utility/elf_loader.h"
#include "utility/recv_fd.h"
#include "utility/serializer.h"

namespace Sanitizer {

inline bool operator==(MemOpRecord const &lhs, MemOpRecord const &rhs)
{
    constexpr std::size_t fileNameLen = sizeof(MemOpRecord::fileName);
    return
        lhs.type == rhs.type &&
        lhs.coreId == rhs.coreId &&
        lhs.moduleId == rhs.moduleId &&
        lhs.srcAddr == rhs.srcAddr &&
        lhs.dstAddr == rhs.dstAddr &&
        lhs.srcSpace == rhs.srcSpace &&
        lhs.dstSpace == rhs.dstSpace &&
        lhs.memSize == rhs.memSize &&
        lhs.lineNo == rhs.lineNo &&
        std::string(lhs.fileName, fileNameLen) == std::string(rhs.fileName, fileNameLen);
}

inline bool operator==(HostMemRecord const &lhs, HostMemRecord const &rhs)
{
    return
        lhs.type == rhs.type &&
        lhs.infoSrc == rhs.infoSrc &&
        lhs.srcAddr == rhs.srcAddr &&
        lhs.dstAddr == rhs.dstAddr &&
        lhs.memSize == rhs.memSize;
}

}  // namespace Sanitizer

using namespace Sanitizer;

TEST(Protocol, peer_access_record_round_trip) {
    PacketHead head{};
    head.type = PacketType::PEER_ACCESS_RECORD;
    PeerAccessRecord record{2, 3, PeerAccessOp::ENABLE};
    MemCheckProtocol protocol;
    protocol.Feed(Serialize(head));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(Serialize(record));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::PEER_ACCESS_RECORD);
    EXPECT_EQ(packet.GetPayload().peerAccessRecord.deviceId, 2);
    EXPECT_EQ(packet.GetPayload().peerAccessRecord.peerDeviceId, 3);
    EXPECT_EQ(packet.GetPayload().peerAccessRecord.operation, PeerAccessOp::ENABLE);
}

TEST(Protocol, ordered_packet_survives_partial_header_and_copy) {
    PacketHead head{PacketType::PEER_ACCESS_RECORD, 0, 42};
    PeerAccessRecord record{2, 3, PeerAccessOp::ENABLE};
    std::string bytes = Serialize(head, record);
    MemCheckProtocol protocol;
    for (size_t i = 0; i + 1 < bytes.size(); ++i) {
        protocol.Feed(bytes.substr(i, 1));
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    }
    protocol.Feed(bytes.substr(bytes.size() - 1));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::PEER_ACCESS_RECORD);
    EXPECT_EQ(packet.GetOrderId(), 42);
    Packet copied = packet;
    EXPECT_EQ(copied.GetOrderId(), 42);
    EXPECT_EQ(copied.GetPayload().peerAccessRecord.peerDeviceId, 3);
}

TEST(Protocol, kernel_record_binary_keeps_order_after_move) {
    MemCheckProtocol protocol;
    const std::string records("abc", 3);
    protocol.Feed(
        Serialize(PacketHead{PacketType::KERNEL_RECORD, 0, 71}, static_cast<uint64_t>(records.size())) + records);
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_RECORD);
    Packet moved = std::move(packet);
    EXPECT_EQ(moved.GetOrderId(), 71);
    EXPECT_EQ(std::string(moved.GetPayload().binary.buf, moved.GetPayload().binary.len), records);
}

TEST(Protocol, get_summary_from_protocol_expect_success_and_equal_to_packet)
{
    PacketHead header;
    header.type = PacketType::DEVICE_SUMMARY;
    DeviceInfoSummary summary{
        .device = DeviceType::ASCEND_910_PREMIUM_A,
        .blockSize = 1,
        .blockNum = 2,
    };

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(header));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(summary));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::DEVICE_SUMMARY);
    DeviceInfoSummary ret = packet.GetPayload().deviceSummary;
    ASSERT_EQ(summary.device, ret.device);
    ASSERT_EQ(summary.blockSize, ret.blockSize);
    ASSERT_EQ(summary.blockNum, ret.blockNum);
}

TEST(Protocol, get_mem_op_record_from_protocol_expect_success_and_equal_to_packet)
{
    PacketHead summaryHeader;
    summaryHeader.type = PacketType::DEVICE_SUMMARY;
    DeviceInfoSummary summary{
        .device = DeviceType::ASCEND_910_PREMIUM_A,
        .blockSize = 1,
        .blockNum = 2,
    };

    PacketHead recordHeader;
    recordHeader.type = PacketType::SANITIZER_RECORD;
    MemOpRecord record{};
    record.coreId = 1;
    record.srcAddr = 0x1000;
    record.dstAddr = 0x2000;
    record.srcSpace = AddressSpace::GM;
    record.dstSpace = AddressSpace::UB;
    record.memSize = 0x1000;
    record.lineNo = 19;
    strncpy(record.fileName, "test.cpp", sizeof(record.fileName) - 1);

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(summaryHeader));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(summary));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::DEVICE_SUMMARY);

    protocol.Feed(Serialize(recordHeader));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    SanitizerRecord sanitizerRecord;
    sanitizerRecord.version = RecordVersion::MEMORY_RECORD;
    sanitizerRecord.payload.memoryRecord = record;
    protocol.Feed(Serialize(sanitizerRecord));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::SANITIZER_RECORD);
    ASSERT_EQ(packet.GetPayload().sanitizerRecord.version, RecordVersion::MEMORY_RECORD);
    MemOpRecord ret = packet.GetPayload().sanitizerRecord.payload.memoryRecord;
    ASSERT_EQ(record, ret);
}

TEST(Protocol, get_host_mem_record_from_protocol_expect_success_and_equal_to_packet)
{
    PacketHead summaryHeader;
    summaryHeader.type = PacketType::DEVICE_SUMMARY;
    DeviceInfoSummary summary{
        .device = DeviceType::ASCEND_910_PREMIUM_A,
        .blockSize = 1,
        .blockNum = 2,
    };

    PacketHead recordHeader;
    recordHeader.type = PacketType::MEMORY_RECORD;
    HostMemRecord record{
        .type = MemOpType::MALLOC,
        .infoSrc = MemInfoSrc::BYPASS,
        .infoDesc = MemInfoDesc::DEFAULT,
        .srcAddr = 0x1000,
        .dstAddr = 0x2000,
        .memSize = 0x1000,
    };

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(summaryHeader));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(summary));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::DEVICE_SUMMARY);

    protocol.Feed(Serialize(recordHeader));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(record));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::MEMORY_RECORD);
    HostMemRecord ret = packet.GetPayload().hostMemRecord;
    ASSERT_EQ(record, ret);
}

TEST(Packet, copy_constructor_binary_expect_deep_copy) {
    std::string binaryData = "hello_kernel_binary";
    Packet original(PacketType::KERNEL_BINARY, binaryData);
    Packet copy(original);

    ASSERT_EQ(copy.GetType(), PacketType::KERNEL_BINARY);
    ASSERT_EQ(copy.GetPayload().binary.len, original.GetPayload().binary.len);
    ASSERT_NE(copy.GetPayload().binary.buf, original.GetPayload().binary.buf);
    ASSERT_EQ(std::string(copy.GetPayload().binary.buf, copy.GetPayload().binary.len), binaryData);
}

TEST(Packet, move_constructor_binary_expect_ownership_transfer) {
    std::string binaryData = "hello_kernel_binary";
    Packet original(PacketType::KERNEL_BINARY, binaryData);
    char *originalBuf = original.GetPayload().binary.buf;

    Packet moved(std::move(original));
    ASSERT_EQ(moved.GetType(), PacketType::KERNEL_BINARY);
    ASSERT_EQ(moved.GetPayload().binary.buf, originalBuf);
    ASSERT_EQ(original.GetPayload().binary.buf, nullptr);
}

TEST(Packet, IsBinaryPacket_expect_correct_classification) {
    ASSERT_TRUE(Packet::IsBinaryPacket(PacketType::KERNEL_BINARY));
    ASSERT_TRUE(Packet::IsBinaryPacket(PacketType::LOG_STRING));
    ASSERT_TRUE(Packet::IsBinaryPacket(PacketType::KERNEL_RECORD));
    ASSERT_FALSE(Packet::IsBinaryPacket(PacketType::DEVICE_SUMMARY));
    ASSERT_FALSE(Packet::IsBinaryPacket(PacketType::KERNEL_SUMMARY));
    ASSERT_FALSE(Packet::IsBinaryPacket(PacketType::SANITIZER_RECORD));
    ASSERT_FALSE(Packet::IsBinaryPacket(PacketType::MEMORY_RECORD));
}

TEST(Protocol, get_kernel_summary_from_protocol_expect_success) {
    PacketHead header;
    header.type = PacketType::KERNEL_SUMMARY;
    KernelSummary summary{};
    summary.blockDim = 4;
    summary.kernelType = KernelType::AICPU;
    summary.pcStartAddr = 0x5000;

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(header));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(summary));
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_SUMMARY);
    KernelSummary ret = packet.GetPayload().kernelSummary;
    ASSERT_EQ(ret.blockDim, summary.blockDim);
    ASSERT_EQ(ret.kernelType, summary.kernelType);
    ASSERT_EQ(ret.pcStartAddr, summary.pcStartAddr);
}

TEST(Protocol, get_kernel_binary_from_protocol_expect_success)
{
    PacketHead header;
    header.type = PacketType::KERNEL_BINARY;
    std::string binaryData = "hello_kernel_binary";

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(header));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);

    protocol.Feed(Serialize(static_cast<uint64_t>(binaryData.size())) + binaryData);
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
    ASSERT_EQ(packet.GetPayload().binary.len, binaryData.size());
    ASSERT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), binaryData);
}

TEST(Protocol, get_kernel_binary_from_fd_expect_zero_copy_packet)
{
    const std::string payload = "mmap-kernel-binary";
    int fd = TestUtility::CreatePayloadFd(payload);
    ASSERT_GE(fd, 0);
    const auto frame = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 17}, uint64_t{payload.size()});
    MemCheckProtocol protocol;
    protocol.Feed(frame.substr(0, 1), ReceivedFd(fd));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(frame.substr(1));
    Packet packet = protocol.GetPacket();

    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
    ASSERT_EQ(packet.GetOrderId(), 17);
    ASSERT_NE(packet.GetBinaryBuffer(), nullptr);
    ASSERT_EQ(packet.GetPayload().binary.len, payload.size());
    ASSERT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), payload);
}

TEST(Protocol, binary_byte_stream_frame_does_not_consume_next_binary_descriptor) {
    const std::string ordinary = "byte-stream";
    const std::string mapped = "fd-content";
    const int fd = TestUtility::CreatePayloadFd(mapped);
    ASSERT_GE(fd, 0);
    const auto bytes = Serialize(PacketHead{PacketType::KERNEL_BINARY, 0, 17}, uint64_t{ordinary.size()}) + ordinary;
    const auto frame = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 18}, uint64_t{mapped.size()});
    MemCheckProtocol protocol;
    protocol.Feed(bytes.substr(0, bytes.size() - 1));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(bytes.substr(bytes.size() - 1) + frame, ReceivedFd(fd));
    auto packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
    EXPECT_EQ(packet.GetOrderId(), 17);
    EXPECT_EQ(packet.GetBinaryBuffer(), nullptr);
    EXPECT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), ordinary);
    packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
    EXPECT_EQ(packet.GetOrderId(), 18);
    ASSERT_NE(packet.GetBinaryBuffer(), nullptr);
    EXPECT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), mapped);
    EXPECT_TRUE(protocol.Finish());
}

TEST(Protocol, complete_fd_frame_without_descriptor_is_an_error) {
    const auto frame = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 17}, uint64_t{10});
    MemCheckProtocol protocol;
    protocol.Feed(frame.substr(0, 1));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(frame.substr(1));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    EXPECT_NE(protocol.GetError(), nullptr);
}

TEST(Protocol, split_fd_frames_consume_descriptors_in_order) {
    const int first = TestUtility::CreatePayloadFd("first");
    ASSERT_GE(first, 0);
    ReceivedFd firstFd(first);
    const int second = TestUtility::CreatePayloadFd("second");
    ASSERT_GE(second, 0);
    const auto a = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 1}, uint64_t{5});
    const auto b = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 2}, uint64_t{6});
    MemCheckProtocol protocol;
    protocol.Feed(a.substr(0, a.size() - 1), std::move(firstFd));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(a.substr(a.size() - 1) + b, ReceivedFd(second));
    for (const std::string expected : {"first", "second"}) {
        const auto packet = protocol.GetPacket();
        ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
        EXPECT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), expected);
    }
    EXPECT_TRUE(protocol.Finish());
}

TEST(Protocol, rejected_fd_frame_clears_descriptor_and_stops_parsing) {
    const std::string payload = "short";
    for (const auto len : {uint64_t{0}, uint64_t{payload.size() + 1}, detail::MAX_LEGAL_ELF_SEGMENT_SIZE + 1}) {
        const int fd = TestUtility::CreatePayloadFd(payload);
        ASSERT_GE(fd, 0);
        const auto frame = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 17}, len);
        MemCheckProtocol protocol;
        protocol.Feed(frame.substr(0, 1), ReceivedFd(fd));
        protocol.Feed(frame.substr(1));
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
        EXPECT_NE(protocol.GetError(), nullptr);
        EXPECT_EQ(fcntl(fd, F_GETFD), -1);
        protocol.Feed(Serialize(PacketHead{PacketType::KERNEL_BINARY, 0, 18}, uint64_t{0}));
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
        EXPECT_FALSE(protocol.Finish());
    }
}

TEST(Protocol, eof_with_partial_fd_frame_closes_descriptor) {
    const int fd = TestUtility::CreatePayloadFd("fd-content");
    ASSERT_GE(fd, 0);
    const auto frame = Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 17}, uint64_t{10});
    MemCheckProtocol protocol;
    protocol.Feed(frame.substr(0, 1), ReceivedFd(fd));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    EXPECT_FALSE(protocol.Finish());
    EXPECT_EQ(fcntl(fd, F_GETFD), -1);
}

TEST(Protocol, mmap_failure_closes_descriptor_and_stops_parsing) {
    const int backingFd = TestUtility::CreatePayloadFd("elf");
    ASSERT_GE(backingFd, 0);
    ReceivedFd backing(backingFd);
    // A write-only regular file passes fstat but cannot be mapped for reading.
    const auto path = "/proc/self/fd/" + std::to_string(backingFd);
    const int fd = open(path.c_str(), O_WRONLY | O_CLOEXEC);
    ASSERT_GE(fd, 0);
    MemCheckProtocol protocol;
    protocol.Feed(Serialize(PacketHead{PacketType::KERNEL_BINARY_FD, 0, 17}, uint64_t{3}), ReceivedFd(fd));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    EXPECT_STREQ(protocol.GetError(), "Failed to mmap kernel binary fd (length: 3)");
    EXPECT_EQ(fcntl(fd, F_GETFD), -1);
    EXPECT_FALSE(protocol.Finish());
}

TEST(Protocol, descriptor_with_only_an_ordinary_frame_is_rejected_at_eof) {
    const int fd = TestUtility::CreatePayloadFd("elf");
    ASSERT_GE(fd, 0);
    MemCheckProtocol protocol;
    protocol.Feed(Serialize(PacketHead{PacketType::LOG_STRING, 0, 17}, uint64_t{3}) + "log", ReceivedFd(fd));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::LOG_STRING);
    EXPECT_FALSE(protocol.Finish());
    EXPECT_EQ(fcntl(fd, F_GETFD), -1);
}

TEST(Protocol, pending_byte_stream_length_is_per_instance) {
    const PacketHead head{PacketType::KERNEL_BINARY, 0, 17};
    MemCheckProtocol incomplete;
    incomplete.Feed(Serialize(head, uint64_t{100}) + "incomplete");
    EXPECT_EQ(incomplete.GetPacket().GetType(), PacketType::INVALID);

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(head, uint64_t{3}) + "elf");
    const auto packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
    EXPECT_EQ(packet.GetPayload().binary.len, 3);
    EXPECT_TRUE(protocol.Finish());
    EXPECT_FALSE(incomplete.Finish());
}

TEST(Protocol, get_kernel_binary_with_oversized_length_expect_invalid_packet)
{
    PacketHead header;
    header.type = PacketType::KERNEL_BINARY;
    // 长度字段超过 kernel object 上限，应被安全校验拦截
    uint64_t oversize = detail::MAX_LEGAL_ELF_SEGMENT_SIZE + 1UL;

    MemCheckProtocol protocol;
    protocol.Feed(Serialize(header, oversize));
    Packet packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::INVALID);
    const auto expected = "Binary data length (" + std::to_string(oversize) + ") exceeds the max kernel object size (" +
        std::to_string(detail::MAX_LEGAL_ELF_SEGMENT_SIZE) + "), closing the connection.";
    EXPECT_STREQ(protocol.GetError(), expected.c_str());
}

namespace Sanitizer {
// 在每个字节边界暂停，确认半包绝不会提交；随后粘连的普通包也应保持原编号。
TEST(Protocol, ordered_binary_and_normal_packets_at_every_byte_boundary) {
    // 与实际接收模型一致：一条连接在独立接收线程解析，避免其它异常包测试的线程状态。
    std::thread([] {
        const std::string data = "peer-binary";
        const std::string binary =
            Serialize(PacketHead{PacketType::KERNEL_BINARY, 0, 17}, static_cast<uint64_t>(data.size())) + data;
        const PeerAccessRecord relation{0, 1, PeerAccessOp::ENABLE};
        const std::string normal = Serialize(PacketHead{PacketType::PEER_ACCESS_RECORD, 0, 18}, relation);
        for (size_t split = 1; split < binary.size(); ++split) {
            SCOPED_TRACE(split);
            MemCheckProtocol protocol;
            protocol.Feed(binary.substr(0, split));
            EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
            protocol.Feed(binary.substr(split) + normal);
            auto packet = protocol.GetPacket();
            ASSERT_EQ(packet.GetType(), PacketType::KERNEL_BINARY);
            EXPECT_EQ(packet.GetOrderId(), 17);
            EXPECT_EQ(std::string(packet.GetPayload().binary.buf, packet.GetPayload().binary.len), data);
            packet = protocol.GetPacket();
            EXPECT_EQ(packet.GetType(), PacketType::PEER_ACCESS_RECORD);
            EXPECT_EQ(packet.GetOrderId(), 18);
            EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
        }
        MemCheckProtocol protocol;
        for (size_t i = 0; i < normal.size(); ++i) {
            protocol.Feed(normal.substr(i, 1));
            auto packet = protocol.GetPacket();
            EXPECT_EQ(packet.GetType(), i + 1 == normal.size() ? PacketType::PEER_ACCESS_RECORD : PacketType::INVALID);
            if (i + 1 == normal.size()) {
                EXPECT_EQ(packet.GetOrderId(), 18);
            }
        }
    }).join();
}
} // namespace Sanitizer

// 测试场景：带作用域的 P2P 映射和撤销报文经分段接收并复制 Packet
// 测试预期：顺序号、作用域及撤销标记完整保留，scope 0 的普通映射标记为非撤销
TEST(Protocol, P2PMappingRoundTripAndCopy) {
    // 与真实接收模型及已有半包测试一致，一条连接使用独立接收线程
    std::thread([] {
        PacketHead head{PacketType::P2P_MAPPING_RECORD, 0, 51};
        P2PMappingRecord record{1, 2, 0x1008, 8, 0x1000, 0, false};
        MemCheckProtocol protocol;
        const auto bytes = Serialize(head) + Serialize(record);
        protocol.Feed(bytes.substr(0, bytes.size() - 1));
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
        protocol.Feed(bytes.substr(bytes.size() - 1));
        Packet original = protocol.GetPacket();
        Packet packet(original);
        ASSERT_EQ(packet.GetType(), PacketType::P2P_MAPPING_RECORD);
        EXPECT_EQ(packet.GetOrderId(), 51);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.deviceId, 1);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.ownerDeviceId, 2);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.addr, 0x1008);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.size, 8);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.ownerAddr, 0x1000);
        EXPECT_EQ(packet.GetPayload().p2pMappingRecord.scope, 0);
        EXPECT_FALSE(packet.GetPayload().p2pMappingRecord.revoke);

        P2PMappingRecord revokeRecord{1, 2, 0x1008, 8, 0x1000, 73, true};
        const auto revokeBytes = Serialize(PacketHead{PacketType::P2P_MAPPING_RECORD, 0, 52}) + Serialize(revokeRecord);
        protocol.Feed(revokeBytes);
        Packet revokePacket = protocol.GetPacket();
        Packet revokeCopy(revokePacket);
        ASSERT_EQ(revokeCopy.GetType(), PacketType::P2P_MAPPING_RECORD);
        EXPECT_EQ(revokeCopy.GetOrderId(), 52);
        EXPECT_EQ(revokeCopy.GetPayload().p2pMappingRecord.scope, 73);
        EXPECT_TRUE(revokeCopy.GetPayload().p2pMappingRecord.revoke);
    }).join();
}

// 测试场景：回传组控制头、辅助记录和指令块逐字节到达，Packet 经复制移动赋值
// 测试预期：无载荷控制包不吞后续字节，全局号与组内号及二进制载荷完整保留
TEST(Protocol, KernelReportGroupRoundTripAtEveryByte) {
    std::thread([] {
        HostMemRecord memory{};
        memory.type = MemOpType::MALLOC;
        memory.infoSrc = MemInfoSrc::BYPASS;
        const std::string body = "block-records";
        const std::string messages = Serialize(PacketHead{PacketType::KERNEL_REPORT_BEGIN, 0, 101}) +
            Serialize(PacketHead{PacketType::MEMORY_RECORD, 1, 101}, memory) +
            Serialize(PacketHead{PacketType::KERNEL_RECORD, 2, 101}, uint64_t{body.size()}) + body +
            Serialize(PacketHead{PacketType::KERNEL_REPORT_END, 3, 101}) +
            Serialize(PacketHead{PacketType::KERNEL_REPORT_ABORT, 1, 102});
        MemCheckProtocol protocol;
        std::vector<Packet> packets;
        for (const char byte : messages) {
            protocol.Feed(std::string(1, byte));
            auto packet = protocol.GetPacket();
            if (packet.GetType() != PacketType::INVALID) {
                Packet copy(packet);
                Packet moved(std::move(copy));
                packet = moved;
                packets.push_back(std::move(packet));
            }
        }
        ASSERT_EQ(packets.size(), 5);
        const std::vector<PacketType> types{PacketType::KERNEL_REPORT_BEGIN, PacketType::MEMORY_RECORD,
            PacketType::KERNEL_RECORD, PacketType::KERNEL_REPORT_END, PacketType::KERNEL_REPORT_ABORT};
        for (size_t i = 0; i < packets.size(); ++i) {
            EXPECT_EQ(packets[i].GetType(), types[i]);
            EXPECT_EQ(packets[i].GetOrderId(), i == 4 ? 102 : 101);
            EXPECT_EQ(packets[i].GetGroupSequence(), i == 4 ? 1 : i);
        }
        EXPECT_EQ(std::string(packets[2].GetPayload().binary.buf, packets[2].GetPayload().binary.len), body);
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    }).join();
}
