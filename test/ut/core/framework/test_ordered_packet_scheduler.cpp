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
#include <mutex>
#include <condition_variable>
#include <chrono>
#include <future>
#include <vector>
#include <sstream>

#include "ordered_packet_scheduler.h"
#include "runtime_context.h"
#include "peer_access_manager.h"
#include "address_sanitizer/address_sanitizer.h"

using namespace Sanitizer;

// 测试场景：仅保护区越界的组内告警晚于末块到达，随后执行无错误 kernel
// 测试预期：真实告警先于当前错误摘要，下一 kernel 摘要不继承该错误
TEST(OrderedPacketScheduler, GuardReportPrecedesKernelSummaryAndDoesNotPolluteNextKernel) {
    Config config{.defaultCheck = true, .memCheck = true};
    std::stringstream output;
    Checker checker(config, false);
    checker.SetDetectionInfo(LogLv::WARN, output);
    OrderedPacketScheduler scheduler([&](OrderedPacketScheduler::Job &job) {
        auto &context = RuntimeContext::Instance();
        switch (job.packet.GetType()) {
            case PacketType::DEVICE_SUMMARY:
                context.deviceSummary_ = job.packet.GetPayload().deviceSummary;
                checker.SetDeviceInfo(context.deviceSummary_);
                break;
            case PacketType::KERNEL_SUMMARY:
                context.kernelSummary_ = job.packet.GetPayload().kernelSummary;
                context.kernelNameDisplay = context.kernelSummary_.kernelName;
                checker.SetKernelInfo(context.kernelSummary_);
                break;
            case PacketType::GM_ADDR_OUT_OF_BOUND_RECORD: {
                SanitizerRecord guard{};
                guard.version = RecordVersion::MEMORY_RECORD;
                guard.payload.memoryRecord.type = MemOpType::GM_ADDR_OUT_OF_BOUND;
                guard.payload.memoryRecord.gmAddrOutOfBoundsRecord = job.packet.GetPayload().gmAddrOutOfBoundRecord;
                checker.Do(guard);
                break;
            }
            case PacketType::KERNEL_RECORD: {
                SanitizerRecord finish{};
                finish.version = RecordVersion::KERNEL_RECORD;
                finish.payload.kernelRecord.recordType = RecordType::KERNEL_FINISH;
                finish.payload.kernelRecord.blockType = BlockType::AIVEC;
                checker.Do(std::vector<SanitizerRecord>{finish});
                break;
            }
            default:
                break;
        }
    }, [](const OrderedPacketScheduler::Job &job) {
        return job.checker->CaptureMemcheckCompletion();
    });
    auto submit = [&](uint64_t id, uint32_t sequence, Packet packet) {
        packet.SetOrderId(id);
        packet.SetGroupSequence(sequence);
        scheduler.Submit({816, std::this_thread::get_id(), &checker, std::move(packet), {}});
    };
    DeviceInfoSummary device{};
    device.device = DeviceType::ASCEND_910B1;
    device.deviceId = 0;
    submit(1, 0, Packet(device));
    KernelSummary kernel{};
    kernel.kernelType = KernelType::AIVEC;
    kernel.blockDim = 1;
    strcpy_s(kernel.kernelName, sizeof(kernel.kernelName), "guard_only");
    submit(2, 0, Packet(kernel));
    submit(3, 0, Packet(PacketType::KERNEL_REPORT_BEGIN));
    submit(3, 2, Packet(PacketType::KERNEL_RECORD, "finish"));
    submit(3, 1, Packet(GMAddrOutOfBoundRecord{0x1000, 256, 0x1100, 4}));
    submit(3, 3, Packet(PacketType::KERNEL_REPORT_END));
    strcpy_s(kernel.kernelName, sizeof(kernel.kernelName), "clean_next");
    submit(4, 0, Packet(kernel));
    submit(5, 0, Packet(PacketType::KERNEL_REPORT_BEGIN));
    submit(5, 1, Packet(PacketType::KERNEL_RECORD, "finish"));
    submit(5, 2, Packet(PacketType::KERNEL_REPORT_END));
    scheduler.Finish();
    checker.Finish();
    const auto text = output.str();
    const auto error = text.find("ERROR: illegal write of size 4");
    const auto summary = text.find("kernel guard_only. See all detected errors above.");
    const auto clean = text.find("kernel clean_next. No error detected.");
    ASSERT_NE(error, std::string::npos);
    ASSERT_NE(summary, std::string::npos);
    ASSERT_NE(clean, std::string::npos);
    EXPECT_LT(error, summary);
    EXPECT_LT(summary, clean);
    EXPECT_EQ(text.find("kernel guard_only. No error detected."), std::string::npos);
}

TEST(OrderedPacketScheduler, ReordersTwoConnectionsWithinOneProcess) {
    Config config{};
    Checker checkerA(config, false);
    Checker checkerB(config, false);
    std::mutex mutex;
    std::vector<uint64_t> dispatched;
    OrderedPacketScheduler scheduler([&](OrderedPacketScheduler::Job &job) {
        if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
            RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
        }
        std::lock_guard<std::mutex> lock(mutex);
        dispatched.push_back(job.packet.GetOrderId());
    }, [](const OrderedPacketScheduler::Job &job) {
        return job.checker->CaptureMemcheckCompletion();
    });
    DeviceInfoSummary summaryA{};
    DeviceInfoSummary summaryB{};
    summaryA.deviceId = 0;
    summaryB.deviceId = 1;
    Packet second(summaryB);
    second.SetOrderId(2);
    Packet first(summaryA);
    first.SetOrderId(1);
    scheduler.Submit({123, std::thread::id{}, &checkerB, std::move(second), {}});
    scheduler.Submit({123, std::this_thread::get_id(), &checkerA, std::move(first), {}});
    scheduler.Finish();
    EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2}));
}

TEST(OrderedPacketScheduler, WaitsForRelatedMemcheckCompletion) {
    Config config{};
    Checker checkerA(config, false);
    Checker checkerB(config, false);
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<uint64_t> dispatched;
    std::promise<void> allocationDone;
    std::promise<void> accessDone;
    auto allocationFuture = allocationDone.get_future().share();
    auto accessFuture = accessDone.get_future().share();
    OrderedPacketScheduler scheduler(
        [&](OrderedPacketScheduler::Job &job) {
            if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
                RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                dispatched.push_back(job.packet.GetOrderId());
            }
            cv.notify_all();
        },
        [&](const OrderedPacketScheduler::Job &job) {
            if (job.packet.GetOrderId() == 2) {
                return allocationFuture;
            }
            if (job.packet.GetOrderId() == 5) {
                return accessFuture;
            }
            std::promise<void> ready;
            ready.set_value();
            return ready.get_future().share();
        });

    const auto connectionA = std::thread::id{};
    const auto connectionB = std::this_thread::get_id();
    DeviceInfoSummary summaryA{};
    summaryA.deviceId = 0;
    DeviceInfoSummary summaryB{};
    summaryB.deviceId = 1;
    HostMemRecord allocation{};
    allocation.type = MemOpType::MALLOC;
    HostMemRecord access{};
    access.type = MemOpType::LOAD;
    HostMemRecord release{};
    release.type = MemOpType::FREE;
    auto submit = [&](uint64_t id, std::thread::id connection, Checker &checker, Packet packet) {
        packet.SetOrderId(id);
        scheduler.Submit({456, connection, &checker, std::move(packet), {}});
    };
    submit(1, connectionA, checkerA, Packet(summaryA));
    submit(2, connectionA, checkerA, Packet(allocation));
    submit(3, connectionB, checkerB, Packet(summaryB));
    submit(4, connectionB, checkerB, Packet(PeerAccessRecord{1, 0, PeerAccessOp::ENABLE}));
    submit(5, connectionB, checkerB, Packet(access));
    submit(6, connectionA, checkerA, Packet(release));

    bool reachedFour;
    {
        std::unique_lock<std::mutex> lock(mutex);
        reachedFour = cv.wait_for(lock, std::chrono::seconds(3), [&] { return dispatched.size() >= 4; });
        EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4}));
    }
    allocationDone.set_value();
    bool reachedFive;
    {
        std::unique_lock<std::mutex> lock(mutex);
        reachedFive = cv.wait_for(lock, std::chrono::seconds(3), [&] { return dispatched.size() >= 5; });
        EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4, 5}));
    }
    accessDone.set_value();
    scheduler.Finish();
    EXPECT_TRUE(reachedFour);
    EXPECT_TRUE(reachedFive);
    EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4, 5, 6}));
}

// 只回归连接上下文与回复归属，不为元数据添加本设备检查完成等待
TEST(OrderedPacketScheduler, ContextAndRepliesStayWithOriginalConnection) {
    Config config{};
    Checker checker(config, false);
    std::vector<std::pair<int32_t, std::string>> replies;
    OrderedPacketScheduler scheduler([&](OrderedPacketScheduler::Job &job) {
        auto &context = RuntimeContext::Instance();
        if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
            context.deviceSummary_ = job.packet.GetPayload().deviceSummary;
        }
        EXPECT_EQ(context.pid_, 888);
        EXPECT_EQ(context.rootTid_, job.connection);
        if (job.packet.GetType() == PacketType::KERNEL_BINARY) {
            EXPECT_EQ(
                std::string(job.packet.GetPayload().binary.buf, job.packet.GetPayload().binary.len), "kernel-elf");
        }
        job.reply(std::to_string(context.GetDeviceId()) + ":" + std::to_string(job.packet.GetOrderId()));
    }, [](const OrderedPacketScheduler::Job &job) {
        return job.checker->CaptureMemcheckCompletion();
    });
    auto submit = [&](uint64_t id, int device, Packet packet) {
        packet.SetOrderId(id);
        auto connection = device == 0 ? std::this_thread::get_id() : std::thread::id{};
        scheduler.Submit({888, connection, &checker, std::move(packet), [&](std::string message) {
                              // 被调用时PID分发线程串行执行，无需额外发送线程或测试锁。
                              replies.emplace_back(RuntimeContext::Instance().GetDeviceId(), std::move(message));
                          }});
    };
    DeviceInfoSummary a{}, b{};
    a.deviceId = 0;
    b.deviceId = 1;
    submit(1, 0, Packet(a));
    submit(2, 1, Packet(b));
    HostMemRecord access{};
    access.type = MemOpType::LOAD;
    submit(3, 0, Packet(access));
    submit(4, 0, Packet(PacketType::KERNEL_BINARY, "kernel-elf"));
    submit(5, 1, Packet(KernelSummary{}));
    scheduler.Finish();
    EXPECT_EQ(replies,
        (std::vector<std::pair<int32_t, std::string>>{{0, "0:1"}, {1, "1:2"}, {0, "0:3"}, {0, "0:4"}, {1, "1:5"}}));
}

// 覆盖被移除的等待：元数据、告警、登记、无效关系变化及目标的纯访问均不阻塞旧访问
class OrderedNonConflictTest : public testing::TestWithParam<int> {};
TEST_P(OrderedNonConflictTest, DispatchesWithoutWaitingForUnrelatedWork) {
    Config config{};
    Checker checker(config, false);
    std::promise<void> release, dispatched;
    auto pending = release.get_future().share();
    auto arrived = dispatched.get_future();
    OrderedPacketScheduler scheduler(
        [&](OrderedPacketScheduler::Job &job) {
            if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
                RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
            }
            if (job.packet.GetOrderId() == 5) {
                dispatched.set_value();
            }
        },
        [&](const OrderedPacketScheduler::Job &job) {
            if (job.packet.GetOrderId() == 4) {
                return pending;
            }
            std::promise<void> ready;
            ready.set_value();
            return ready.get_future().share();
        });
    auto submit = [&](uint64_t id, int device, Packet packet) {
        packet.SetOrderId(id);
        scheduler.Submit(
            {999, device == 0 ? std::this_thread::get_id() : std::thread::id{}, &checker, std::move(packet), {}});
    };
    DeviceInfoSummary a{}, b{};
    a.deviceId = 0;
    b.deviceId = 1;
    submit(1, 0, Packet(a));
    submit(2, 1, Packet(b));
    submit(3, 0, Packet(PeerAccessRecord{0, 1, PeerAccessOp::ENABLE}));
    HostMemRecord load{};
    load.type = MemOpType::LOAD;
    submit(4, 0, Packet(load));
    switch (GetParam()) {
    case 0:
        submit(5, 0, Packet(a));
        break;
    case 1:
        submit(5, 0, Packet(KernelSummary{}));
        break;
    case 2:
        submit(5, 0, Packet(PacketType::KERNEL_BINARY, "elf"));
        break;
    case 3:
        submit(5, 0, Packet(GMAddrOutOfBoundRecord{}));
        break;
    case 4: {
        IPCMemRecord record{};
        record.type = IPCOperationType::SET_INFO;
        submit(5, 0, Packet(record));
        break;
    }
    case 5:
        submit(5, 0, Packet(PeerAccessRecord{0, 1, PeerAccessOp::ENABLE}));
        break;
    case 6:
        submit(5, 0, Packet(PeerAccessRecord{0, 2, PeerAccessOp::DISABLE}));
        break;
    case 7:
        submit(5, 1, Packet(PacketType::KERNEL_RECORD, "block"));
        break;
    default: {
        SanitizerRecord record{};
        record.version = GetParam() == 8 ? RecordVersion::KERNEL_RECORD : RecordVersion::MEMORY_RECORD;
        record.payload.kernelRecord.recordType = RecordType::LOAD;
        if (GetParam() == 9) {
            record.payload.memoryRecord.type = MemOpType::GM_ADDR_OUT_OF_BOUND;
        }
        submit(5, 1, Packet(record));
        break;
    }
    }
    const auto result = arrived.wait_for(std::chrono::seconds(3));
    release.set_value();
    scheduler.Finish();
    EXPECT_EQ(result, std::future_status::ready);
}
INSTANTIATE_TEST_CASE_P(NoPeerConflict, OrderedNonConflictTest, testing::Range(0, 10));

// 模拟检查队列异常丢弃完成标记：收尾报告不完整，但不能让 future 异常终止进程
TEST(OrderedPacketScheduler, BrokenCompletionAtShutdownReportsIncomplete) {
    Checker checker(Config{}, false);
    std::shared_future<void> broken;
    {
        std::promise<void> abandoned;
        broken = abandoned.get_future().share();
    }
    testing::internal::CaptureStderr();
    OrderedPacketScheduler scheduler(
        [](OrderedPacketScheduler::Job &job) {
            RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
        },
        [&](const OrderedPacketScheduler::Job &) { return broken; });
    DeviceInfoSummary info{};
    info.deviceId = 0;
    Packet packet(info);
    packet.SetOrderId(1);
    scheduler.Submit({123, std::this_thread::get_id(), &checker, std::move(packet), {}});
    scheduler.Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("Detection incomplete"), std::string::npos);
}

// 测试场景：所有方分配未消费时到达P2PMap，访存未完成时到达所有方FREE
// 测试预期：Map等待分配完成，FREE等待使用方访存完成，而非只等入队返回
class OrderedP2PMappingTest : public testing::TestWithParam<bool> {};

TEST_P(OrderedP2PMappingTest, P2PMappingWaitsForAllocationAndProtectsReaders) {
    Config config{};
    Checker owner(config, false);
    Checker access(config, false);
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<uint64_t> dispatched;
    std::promise<void> allocationDone;
    std::promise<void> accessDone;
    auto allocationFuture = allocationDone.get_future().share();
    auto accessFuture = accessDone.get_future().share();
    OrderedPacketScheduler scheduler([&](OrderedPacketScheduler::Job &job) {
        if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
            RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
        }
        {
            std::lock_guard<std::mutex> lock(mutex);
            dispatched.push_back(job.packet.GetOrderId());
        }
        cv.notify_all();
    }, [&](const OrderedPacketScheduler::Job &job) {
        if (job.packet.GetOrderId() == 2) {
            return allocationFuture;
        }
        if (job.packet.GetOrderId() == 5) {
            return accessFuture;
        }
        std::promise<void> ready;
        ready.set_value();
        return ready.get_future().share();
    });
    DeviceInfoSummary summaryOwner{};
    summaryOwner.deviceId = 2;
    DeviceInfoSummary summaryAccess{};
    summaryAccess.deviceId = 1;
    HostMemRecord malloc{};
    malloc.type = MemOpType::MALLOC;
    HostMemRecord load{};
    load.type = MemOpType::LOAD;
    HostMemRecord free{};
    free.type = MemOpType::FREE;
    auto submit = [&](uint64_t id, bool toOwner, Packet packet) {
        packet.SetOrderId(id);
        scheduler.Submit({712, toOwner ? std::thread::id{} : std::this_thread::get_id(),
            toOwner ? &owner : &access, std::move(packet), {}});
    };
    auto memoryPacket = [&](const HostMemRecord &memory) {
        if (!GetParam()) {
            return Packet(memory);
        }
        SanitizerRecord record{};
        record.version = RecordVersion::MEMORY_RECORD;
        record.payload.memoryRecord = MemOpRecord(memory);
        return Packet(record, "/tmp/app(main+0x1) [0x10]");
    };
    submit(1, true, Packet(summaryOwner));
    submit(2, true, memoryPacket(malloc));
    submit(3, false, Packet(summaryAccess));
    submit(4, false, Packet(P2PMappingRecord{1, 2, 0x1000, 8, 0x1000}));
    submit(5, false, memoryPacket(load));
    submit(6, true, memoryPacket(free));
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(3), [&] { return dispatched.size() >= 3; }));
        EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3}));
    }
    allocationDone.set_value();
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(3), [&] { return dispatched.size() >= 5; }));
        EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4, 5}));
    }
    accessDone.set_value();
    scheduler.Finish();
    EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4, 5, 6}));
}
INSTANTIATE_TEST_CASE_P(MemoryRecordTypes, OrderedP2PMappingTest, testing::Bool());

// 测试场景：所有方的内存写入尚未完成时，访问方提交带 scope 的 P2P 撤销事件
// 测试预期：撤销事件等待所有方写入完成后再派发，保持 writer 顺序
TEST(OrderedPacketScheduler, ScopedP2PRevocationWaitsForOwnerUpdate) {
    Config config{};
    Checker owner(config, false);
    Checker accessor(config, false);
    std::mutex mutex;
    std::condition_variable cv;
    std::vector<uint64_t> dispatched;
    std::promise<void> ownerUpdateDone;
    auto ownerUpdateFuture = ownerUpdateDone.get_future().share();
    OrderedPacketScheduler scheduler(
        [&](OrderedPacketScheduler::Job &job) {
            if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
                RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
            }
            {
                std::lock_guard<std::mutex> lock(mutex);
                dispatched.push_back(job.packet.GetOrderId());
            }
            cv.notify_all();
        },
        [&](const OrderedPacketScheduler::Job &job) {
            if (job.packet.GetOrderId() == 2) {
                return ownerUpdateFuture;
            }
            std::promise<void> ready;
            ready.set_value();
            return ready.get_future().share();
        });
    DeviceInfoSummary ownerSummary{};
    ownerSummary.deviceId = 2;
    DeviceInfoSummary accessorSummary{};
    accessorSummary.deviceId = 1;
    HostMemRecord allocation{};
    allocation.type = MemOpType::MALLOC;
    auto submit = [&](uint64_t id, bool fromOwner, Packet packet) {
        packet.SetOrderId(id);
        scheduler.Submit({713, fromOwner ? std::thread::id{} : std::this_thread::get_id(),
            fromOwner ? &owner : &accessor, std::move(packet), {}});
    };
    submit(1, true, Packet(ownerSummary));
    submit(2, true, Packet(allocation));
    submit(3, false, Packet(accessorSummary));
    submit(4, false, Packet(P2PMappingRecord{1, 2, 0x2008, 8, 0x2000, 73, true}));
    {
        std::unique_lock<std::mutex> lock(mutex);
        EXPECT_TRUE(cv.wait_for(lock, std::chrono::seconds(3), [&] { return dispatched.size() >= 3; }));
        EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3}));
    }
    ownerUpdateDone.set_value();
    scheduler.Finish();
    EXPECT_EQ(dispatched, (std::vector<uint64_t>{1, 2, 3, 4}));
}

// 测试场景：scope 为 0 的 P2P 映射撤销包到达调度器
// 测试预期：撤销包判为无效，不进入业务派发
TEST(OrderedPacketScheduler, RejectsP2PRevocationWithoutScope) {
    Config config{};
    Checker checker(config, false);
    std::vector<uint64_t> dispatched;
    OrderedPacketScheduler scheduler(
        [&](OrderedPacketScheduler::Job &job) {
            if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
                RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
            }
            dispatched.push_back(job.packet.GetOrderId());
        },
        [](const OrderedPacketScheduler::Job &) {
            std::promise<void> ready;
            ready.set_value();
            return ready.get_future().share();
        });
    DeviceInfoSummary summary{};
    summary.deviceId = 1;
    Packet summaryPacket(summary);
    summaryPacket.SetOrderId(1);
    testing::internal::CaptureStderr();
    scheduler.Submit({714, std::this_thread::get_id(), &checker, std::move(summaryPacket), {}});
    Packet revokePacket(P2PMappingRecord{1, 2, 0x2008, 8, 0x2000, 0, true});
    revokePacket.SetOrderId(2);
    scheduler.Submit({714, std::this_thread::get_id(), &checker, std::move(revokePacket), {}});
    scheduler.Finish();
    const auto errors = testing::internal::GetCapturedStderr();
    EXPECT_NE(errors.find("invalid P2P mapping record"), std::string::npos);
    EXPECT_EQ(dispatched, (std::vector<uint64_t>{1}));
}

namespace {
// 使用真实排序入口和可控消费者完成点，精确模拟多连接的回传交错
class KernelReportSchedulerTest : public testing::Test {
protected:
    Config config{};
    Checker owner{config, false};
    Checker accessor{config, false};
    std::mutex mutex;
    std::promise<void> initialized;
    std::vector<std::pair<uint64_t, uint32_t>> dispatched;
    std::unique_ptr<OrderedPacketScheduler> scheduler;
    std::function<void(const Packet &)> onDispatch;
    std::function<std::shared_future<void>(const Packet &)> onCompletion;

    void SetUp() override {
        scheduler.reset(new OrderedPacketScheduler([this](OrderedPacketScheduler::Job &job) {
            if (job.packet.GetType() == PacketType::DEVICE_SUMMARY) {
                RuntimeContext::Instance().deviceSummary_ = job.packet.GetPayload().deviceSummary;
            }
            if (onDispatch) { onDispatch(job.packet); }
            std::lock_guard<std::mutex> lock(mutex);
            dispatched.emplace_back(job.packet.GetOrderId(), job.packet.GetGroupSequence());
        }, [this](const OrderedPacketScheduler::Job &job) {
            if (job.packet.GetOrderId() == 3) {
                // 初始化包的回调已不再读取测试处理函数后，才允许用例安装处理函数
                std::promise<void> ready;
                ready.set_value();
                initialized.set_value();
                return ready.get_future().share();
            }
            if (onCompletion) { return onCompletion(job.packet); }
            std::promise<void> done;
            done.set_value();
            return done.get_future().share();
        }));
        DeviceInfoSummary a{}, b{};
        a.deviceId = 0;
        b.deviceId = 1;
        Submit(1, 0, true, Packet(a));
        Submit(2, 0, false, Packet(b));
        Submit(3, 0, false, Packet(PeerAccessRecord{1, 0, PeerAccessOp::ENABLE}));
        ASSERT_EQ(initialized.get_future().wait_for(std::chrono::seconds(3)), std::future_status::ready);
    }

    void Submit(uint64_t id, uint32_t sequence, bool fromOwner, Packet packet) {
        packet.SetOrderId(id);
        packet.SetGroupSequence(sequence);
        scheduler->Submit({815, fromOwner ? std::thread::id{} : std::this_thread::get_id(),
            fromOwner ? &owner : &accessor, std::move(packet), {}});
    }
    HostMemRecord Memory(MemOpType type, MemInfoSrc source = MemInfoSrc::BYPASS) {
        HostMemRecord record{};
        record.type = type;
        record.infoSrc = source;
        return record;
    }
};
}

// 测试场景：FREE 先到，旧 launch 的辅助登记和指令块晚到且局部顺序交错
// 测试预期：整组在 FREE 前按局部号处理，后续新访问仍在 FREE 后处理
TEST_F(KernelReportSchedulerTest, LateBlocksAndAuxiliaryRecordsPrecedeFree) {
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    Submit(6, 0, false, Packet(PacketType::KERNEL_RECORD, "new-launch"));
    Submit(4, 3, false, Packet(PacketType::KERNEL_RECORD, "old-launch"));
    Submit(4, 1, false, Packet(Memory(MemOpType::MALLOC)));
    Submit(4, 4, false, Packet(Memory(MemOpType::FREE)));
    Submit(4, 2, false, Packet(Memory(MemOpType::STORE)));
    Submit(4, 5, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_EQ(dispatched, (std::vector<std::pair<uint64_t, uint32_t>>{
        {1, 0}, {2, 0}, {3, 0}, {4, 1}, {4, 2}, {4, 3}, {4, 4}, {5, 0}, {6, 0}}));
}

// 测试场景：EXTRA 参数登记与初始化、指令块和清理交错到达，真实 Host FREE 提前到达
// 测试预期：保留 EXTRA 来源，按 MALLOC、STORE、指令块、FREE 回放后才处理真实 Host FREE
TEST_F(KernelReportSchedulerTest, ExtraRecordsKeepSourceAndPrecedeKernelAndHostFree) {
    std::vector<MemOpType> operations;
    onDispatch = [&](const Packet &packet) {
        if (packet.GetType() == PacketType::MEMORY_RECORD && packet.GetGroupSequence() != 0) {
            const auto &record = packet.GetPayload().hostMemRecord;
            EXPECT_EQ(record.infoSrc, MemInfoSrc::EXTRA);
            operations.push_back(record.type);
        } else if (packet.GetType() == PacketType::KERNEL_RECORD) {
            EXPECT_EQ(operations, (std::vector<MemOpType>{MemOpType::MALLOC, MemOpType::STORE}));
        }
    };
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    Submit(4, 3, false, Packet(PacketType::KERNEL_RECORD, "extra-parameter-access"));
    Submit(4, 4, false, Packet(Memory(MemOpType::FREE, MemInfoSrc::EXTRA)));
    Submit(4, 2, false, Packet(Memory(MemOpType::STORE, MemInfoSrc::EXTRA)));
    Submit(4, 1, false, Packet(Memory(MemOpType::MALLOC, MemInfoSrc::EXTRA)));
    Submit(4, 5, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_EQ(operations, (std::vector<MemOpType>{MemOpType::MALLOC, MemOpType::STORE, MemOpType::FREE}));
    EXPECT_EQ(dispatched,
        (std::vector<std::pair<uint64_t, uint32_t>>{{1, 0}, {2, 0}, {3, 0}, {4, 1}, {4, 2}, {4, 3}, {4, 4}, {5, 0}}));
}

// 测试场景：末块处理会回复发送端，发送端收到回执后才发送 END
// 测试预期：不等待 END 即派发末块；END 后的 FREE 仍等待真实消费者完成
TEST_F(KernelReportSchedulerTest, StreamsLastBlockBeforeEndAndWaitsForConsumption) {
    std::promise<void> blockDispatched, consumed, freeDispatched;
    auto blockFuture = blockDispatched.get_future();
    auto consumedFuture = consumed.get_future().share();
    auto freeFuture = freeDispatched.get_future();
    onDispatch = [&](const Packet &packet) {
        if (packet.GetType() == PacketType::KERNEL_RECORD) { blockDispatched.set_value(); }
        if (packet.GetOrderId() == 5) { freeDispatched.set_value(); }
    };
    onCompletion = [&](const Packet &packet) {
        if (packet.GetType() == PacketType::KERNEL_RECORD) { return consumedFuture; }
        std::promise<void> ready;
        ready.set_value();
        return ready.get_future().share();
    };
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "last-block"));
    EXPECT_EQ(blockFuture.wait_for(std::chrono::seconds(3)), std::future_status::ready);
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_END));
    EXPECT_EQ(freeFuture.wait_for(std::chrono::milliseconds(50)), std::future_status::timeout);
    consumed.set_value();
    scheduler->Finish();
    EXPECT_EQ(freeFuture.wait_for(std::chrono::seconds(0)), std::future_status::ready);
}

// 测试场景：两个设备的回传组交错到达，较晚组先收齐
// 测试预期：全局号仍决定两组先后，组内号不会成为第二套全局顺序
TEST_F(KernelReportSchedulerTest, InterleavedGroupsKeepGlobalOrder) {
    Submit(5, 0, true, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(5, 1, true, Packet(PacketType::KERNEL_RECORD, "later"));
    Submit(5, 2, true, Packet(PacketType::KERNEL_REPORT_END));
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "earlier"));
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_EQ(dispatched, (std::vector<std::pair<uint64_t, uint32_t>>{
        {1, 0}, {2, 0}, {3, 0}, {4, 1}, {5, 1}}));
}

// 测试场景：回拷提前返回，连接正常并发送 ABORT，随后还有普通 Host 记录
// 测试预期：打印检测不完整，结束当前组并允许后号记录处理
TEST_F(KernelReportSchedulerTest, AbortReportsIncompleteAndClosesGroup) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "partial"));
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_ABORT));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("kernel report aborted"), std::string::npos);
    EXPECT_EQ(dispatched.back(), std::make_pair(uint64_t{5}, uint32_t{0}));
}

// 测试场景：进程收尾时活动组缺少 END 或一个局部序号
// 测试预期：报告不完整并停止，不越过缺失位置派发后号 FREE
TEST_F(KernelReportSchedulerTest, MissingSequenceAtFinishDoesNotReleaseLaterPackets) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_END));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("missing orderId"), std::string::npos);
    EXPECT_EQ(dispatched.size(), 3);
}

// 测试场景：另一连接伪用活动组的局部编号
// 测试预期：拒绝派发该记录并报告连接归属不匹配
TEST_F(KernelReportSchedulerTest, RejectsGroupDataFromAnotherConnection) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, true, Packet(PacketType::KERNEL_RECORD, "wrong-device"));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("connection mismatch"), std::string::npos);
    EXPECT_EQ(dispatched.size(), 3);
}

// 测试场景：真实 ACL FREE 尝试使用组内序号，随后合法组包使用同一序号
// 测试预期：真实 Host 事件不能借用组号；合法回传仍能结束
TEST_F(KernelReportSchedulerTest, RejectsRealHostEventsInsideGroup) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, false, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    Submit(4, 1, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("invalid or duplicate"), std::string::npos);
    EXPECT_EQ(dispatched.size(), 3);
}

// 测试场景：真实跨设备范围在旧组回传前收到 FREE，新访问在 FREE 后到达
// 测试预期：旧组访问真实范围合法，FREE 后的新访问仍由地址检查器报非法读取
TEST_F(KernelReportSchedulerTest, RealPeerRangeIsValidForOldGroupAndInvalidAfterFree) {
    auto &manager = PeerAccessManager::Instance();
    manager.Clear();
    const auto savedPid = RuntimeContext::Instance().pid_;
    RuntimeContext::Instance().pid_ = 815;
    AddressSanitizer target, source;
    DeviceInfoSummary info{};
    info.device = DeviceType::ASCEND_910B1;
    Config checks{.defaultCheck = true, .memCheck = true};
    info.deviceId = 0;
    ASSERT_TRUE(target.SetDeviceInfo(info, checks));
    info.deviceId = 1;
    ASSERT_TRUE(source.SetDeviceInfo(info, checks));
    auto memoryRecord = [](MemOpType type) {
        SanitizerRecord record{};
        record.version = RecordVersion::MEMORY_RECORD;
        record.payload.memoryRecord.type = type;
        record.payload.memoryRecord.infoSrc = MemInfoSrc::ACL;
        record.payload.memoryRecord.dstSpace = AddressSpace::GM;
        record.payload.memoryRecord.dstAddr = 0x1000;
        record.payload.memoryRecord.memSize = 16;
        return record;
    };
    target.CheckRecordBeforeProcess(memoryRecord(MemOpType::MALLOC));
    ASSERT_TRUE(manager.Apply(815, {1, 0, PeerAccessOp::ENABLE}));
    std::string messages;
    source.RegisterNotifyFunc([&](LogLv const &, SanitizerBase::MSG_GEN &&gen) { messages += gen().message; });
    std::vector<bool> illegal;
    onDispatch = [&](const Packet &packet) {
        if (packet.GetType() == PacketType::KERNEL_RECORD) {
            messages.clear();
            source.CheckRecordBeforeProcess(memoryRecord(MemOpType::LOAD));
            illegal.push_back(messages.find("illegal read") != std::string::npos);
        } else if (packet.GetOrderId() == 5) {
            target.CheckRecordBeforeProcess(memoryRecord(MemOpType::FREE));
        }
    };
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(5, 0, true, Packet(Memory(MemOpType::FREE, MemInfoSrc::ACL)));
    Submit(6, 0, false, Packet(PacketType::KERNEL_RECORD, "new-access"));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "old-access"));
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_EQ(illegal, (std::vector<bool>{false, true}));
    RuntimeContext::Instance().pid_ = savedPid;
}

// 测试场景：组已收到全部现有块，进程结束时没有任何待派发包但缺 END
// 测试预期：仍识别为未结束的组，不能因 pending 为空当作完整回传
TEST_F(KernelReportSchedulerTest, OpenGroupWithoutPendingPacketsIsIncomplete) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "partial"));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("missing orderId"), std::string::npos);
    EXPECT_EQ(dispatched.back(), std::make_pair(uint64_t{4}, uint32_t{1}));
}

// 测试场景：同一局部序号被重复提交，结束标记随后到达
// 测试预期：重复包只报错一次，不重复消费原记录，合法组可以结束
TEST_F(KernelReportSchedulerTest, DuplicateLocalSequenceIsNotDispatchedTwice) {
    testing::internal::CaptureStderr();
    Submit(4, 0, false, Packet(PacketType::KERNEL_REPORT_BEGIN));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "one"));
    Submit(4, 1, false, Packet(PacketType::KERNEL_RECORD, "duplicate"));
    Submit(4, 2, false, Packet(PacketType::KERNEL_REPORT_END));
    scheduler->Finish();
    EXPECT_NE(testing::internal::GetCapturedStderr().find("invalid or duplicate"), std::string::npos);
    EXPECT_EQ(dispatched.size(), 4);
}
