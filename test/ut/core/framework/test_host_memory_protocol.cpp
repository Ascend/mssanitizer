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
#include <type_traits>

#include "host_backtrace.h"
#include "protocol.h"
#include "utility/serializer.h"

using namespace Sanitizer;

namespace {

static_assert(std::is_trivially_copyable<MemOpRecord>::value, "Memory records must remain serializable");
static_assert(std::is_trivially_copyable<SanitizerRecord>::value, "Sanitizer records must remain serializable");

SanitizerRecord MakeHostMemoryRecord()
{
    SanitizerRecord record{};
    record.version = RecordVersion::MEMORY_RECORD;
    record.payload.memoryRecord.type = MemOpType::LOAD;
    record.payload.memoryRecord.serialNo = 42;
    record.payload.memoryRecord.dstAddr = 0x1000;
    record.payload.memoryRecord.dstSpace = AddressSpace::GM;
    record.payload.memoryRecord.memSize = 32;
    return record;
}

std::string HostMemoryMessage(std::string const &payload, uint64_t orderId = 0)
{
    return Serialize(PacketHead{PacketType::HOST_MEMORY_RECORD, 0, orderId}, static_cast<uint64_t>(payload.size())) + payload;
}

} // namespace

TEST(HostMemoryProtocol, fragmented_payload_expect_owned_stack_after_packet_copy_and_move)
{
    const std::string stack = "/tmp/app(main+0x10) [0x1234]";
    std::string message = HostMemoryMessage(Serialize(MakeHostMemoryRecord()) + stack, 42);
    MemCheckProtocol protocol;
    Packet packet;
    for (std::size_t i = 0; i < message.size(); ++i) {
        protocol.Feed(message.substr(i, 1));
        packet = protocol.GetPacket();
        EXPECT_EQ(packet.GetType(), i + 1 == message.size() ? PacketType::HOST_MEMORY_RECORD : PacketType::INVALID);
    }
    ASSERT_EQ(packet.GetType(), PacketType::HOST_MEMORY_RECORD);
    EXPECT_EQ(packet.GetOrderId(), 42U);
    EXPECT_EQ(packet.GetPayload().sanitizerRecord.payload.memoryRecord.serialNo, 42U);
    Packet copy = packet;
    EXPECT_EQ(copy.GetOrderId(), 42U);
    packet = Packet{};
    Packet moved = std::move(copy);
    EXPECT_EQ(moved.GetOrderId(), 42U);
    ASSERT_NE(moved.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace, nullptr);
    EXPECT_EQ(std::string(moved.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace), stack);
    Packet assigned;
    assigned = moved;
    EXPECT_EQ(assigned.GetOrderId(), 42U);
    moved = Packet{};
    EXPECT_EQ(std::string(assigned.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace), stack);
}

TEST(HostMemoryProtocol, interleaved_streams_expect_independent_packet_and_length_state)
{
    auto first = HostMemoryMessage(Serialize(MakeHostMemoryRecord()) + "/tmp/first(main+0x1) [0x10]");
    auto second = HostMemoryMessage(Serialize(MakeHostMemoryRecord()) + "/tmp/second(main+0x2) [0x20]");
    MemCheckProtocol firstProtocol;
    MemCheckProtocol secondProtocol;
    std::size_t split = sizeof(PacketHead) + sizeof(uint64_t) + 1;
    firstProtocol.Feed(first.substr(0, split));
    EXPECT_EQ(firstProtocol.GetPacket().GetType(), PacketType::INVALID);
    secondProtocol.Feed(second);
    auto secondPacket = secondProtocol.GetPacket();
    ASSERT_EQ(secondPacket.GetType(), PacketType::HOST_MEMORY_RECORD);
    EXPECT_NE(std::string(secondPacket.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace).find("second"),
        std::string::npos);
    firstProtocol.Feed(first.substr(split));
    auto firstPacket = firstProtocol.GetPacket();
    ASSERT_EQ(firstPacket.GetType(), PacketType::HOST_MEMORY_RECORD);
    EXPECT_NE(std::string(firstPacket.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace).find("first"),
        std::string::npos);
}

TEST(HostMemoryProtocol, invalid_payloads_expect_drop_and_continue_to_next_packet)
{
    auto kernelRecord = MakeHostMemoryRecord();
    kernelRecord.version = RecordVersion::KERNEL_RECORD;
    const std::string valid = HostMemoryMessage(Serialize(MakeHostMemoryRecord()));
    for (const auto &payload : {std::string{}, Serialize(kernelRecord),
        Serialize(MakeHostMemoryRecord()) + std::string("bad\0stack", 9)}) {
        MemCheckProtocol protocol;
        protocol.Feed(HostMemoryMessage(payload) + valid);
        auto packet = protocol.GetPacket();
        ASSERT_EQ(packet.GetType(), PacketType::HOST_MEMORY_RECORD);
        EXPECT_EQ(packet.GetPayload().sanitizerRecord.payload.memoryRecord.serialNo, 42U);
        EXPECT_EQ(packet.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace, nullptr);
        EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    }
}

TEST(HostMemoryProtocol, oversized_payload_expect_discard_across_reads_without_losing_next_packet)
{
    uint64_t size = sizeof(SanitizerRecord) + MAX_HOST_BACKTRACE_SIZE + 1;
    MemCheckProtocol protocol;
    protocol.Feed(Serialize(PacketHead{PacketType::HOST_MEMORY_RECORD}, size));
    EXPECT_EQ(protocol.GetPacket().GetType(), PacketType::INVALID);
    protocol.Feed(std::string(size, 'x') + HostMemoryMessage(Serialize(MakeHostMemoryRecord())));
    auto packet = protocol.GetPacket();
    ASSERT_EQ(packet.GetType(), PacketType::HOST_MEMORY_RECORD);
    EXPECT_EQ(packet.GetPayload().sanitizerRecord.payload.memoryRecord.serialNo, 42U);
}

TEST(HostMemoryProtocol, serialized_pointer_expect_replace_with_received_stack_or_null)
{
    auto record = MakeHostMemoryRecord();
    record.payload.memoryRecord.backtrace = reinterpret_cast<char const *>(0x1);
    for (auto type : {PacketType::SANITIZER_RECORD, PacketType::HOST_MEMORY_RECORD}) {
        MemCheckProtocol protocol;
        protocol.Feed(type == PacketType::HOST_MEMORY_RECORD ? HostMemoryMessage(Serialize(record)) :
            Serialize(PacketHead{type}, record));
        auto packet = protocol.GetPacket();
        ASSERT_EQ(packet.GetType(), type);
        EXPECT_EQ(packet.GetPayload().sanitizerRecord.payload.memoryRecord.backtrace, nullptr);
    }
}
