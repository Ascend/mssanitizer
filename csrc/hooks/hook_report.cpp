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


#include "hook_report.h"

#include <cstdlib>
#include <memory>
#include <utility>
#include <sstream>
#include <algorithm>
#include <cstring>
#include <unistd.h>
#ifdef __linux__
#include <execinfo.h>
#include <dlfcn.h>
#include <link.h>
#endif

#include "config.h"
#include "protocol.h"
#include "record_defs.h"
#include "host_backtrace.h"
#include "platform_config.h"
#include "utility/serializer.h"
#include "utility/ustring.h"
#include "vallina_symbol.h"

namespace Sanitizer {

MemOpRecord CreateRecord(MemOpType type, const ReportAddrInfo &addrInfo)
{
    auto record = MemOpRecord {};
    record.coreId = -1; // do not care
    record.moduleId = -1; // do not care
    record.srcAddr = 0x00;
    record.srcSpace = AddressSpace::GM;
    record.dstAddr = addrInfo.addr;
    record.dstSpace = AddressSpace::GM;
    record.type = type;
    record.memSize = addrInfo.size;
    record.lineNo = static_cast<int32_t>(addrInfo.lineNo);
    record.pc = 0x00;
    record.infoSrc = addrInfo.infoSrc;
    auto fileName = addrInfo.fileName;
    if (fileName == nullptr) {
        fileName = "<unknown>";
    }
    std::string validFileName = Utility::ReplaceInvalidChar(fileName);
    /// 为防止文件名过长导致拷贝失败，限制拷贝长度
    std::size_t length = std::min(validFileName.length(), sizeof(record.fileName) - 1);
    validFileName.copy(record.fileName, length);
    record.fileName[length] = '\0';
    return record;
}

inline bool ReadSockPathFromEnv(std::string &socketPath)
{
    char const *env = getenv("MSOP_SOCKET_PATH");
    socketPath = (env == nullptr) ? "" : std::string(env);
    if (socketPath.empty()) {
        return false;
    }
    return true;
}

HookReport &HookReport::Instance(void)
{
    static HookReport ins;
    static std::mutex mtx;
    std::lock_guard<std::mutex> lock(mtx);
    if (ins.client_ == nullptr) {
        ins.InitClient();
    }
    return ins;
}

HookReport::HookReport(void)
    : pcStartAddr{}, client_(nullptr), determined_{false}, memInfoSrc_{MemInfoSrc::RT},
    deviceType_{DeviceType::INVALID} { }

bool HookReport::WriteOrdered(std::string message) {
    std::lock_guard<std::mutex> lock(sendMutex_);
    if (client_ == nullptr || sendFailed_ || message.size() < sizeof(PacketHead)) {
        return false;
    }
    PacketHead head{};
    std::memcpy(&head, message.data(), sizeof(head));
    head.orderId = nextOrderId_++;
    std::memcpy(&message[0], &head, sizeof(head));
    if (client_->Write(message).Fail()) {
        // 可能已有部分字节写出，不能重用编号或继续发送并声称检测完整
        sendFailed_ = true;
        std::cerr << "[mssanitizer] ERROR: HookReport send failed; detection result is incomplete." << std::endl;
        return false;
    }
    return true;
}

bool HookReport::InitClient(void)
{
    if (client_) {
        return true;
    }

    std::string socketPath;
    if (!ReadSockPathFromEnv(socketPath)) {
        std::cout << "Read socket path from environment FAILED" << std::endl;
        return false;
    }

    client_.reset(new CommunicationClient(socketPath)); // NOLINT(cppcoreguidelines-owning-memory)
    if (client_ == nullptr) {
        return false;
    }
    Result result = client_->ConnectToServer();
    if (result.Fail()) {
        std::cout << "Client connect to server FAILED. "
                  << result.GetDescription() << std::endl;
        client_.reset(nullptr);
        return false;
    }

    /// Recieve enable mode information
    std::string msg;
    constexpr uint32_t maxCount = 10u;
    for (uint32_t i = 0u; i < maxCount; ++i) {
        if (msg.size() >= sizeof(Config)) {
            break;
        }
        std::string buffer;
        result = client_->Read(buffer);
        if (!result.Fail()) {
            msg += buffer;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100U));
    }

    if (msg.size() < sizeof(Config)) {
        std::cout << "Get device info FAILED" << std::endl;
        std::cout << msg << std::endl;
        client_.reset(nullptr);
        return false;
    }
    Config config{};
    std::copy_n(msg.data(), sizeof(Config), static_cast<char *>(static_cast<void *>(&config)));
    checkParms_.cacheSize = config.cacheSize;
    checkParms_.checkBlockId = config.checkBlockId;
    checkParms_.defaultcheck = config.defaultCheck;
    checkParms_.memcheck = config.memCheck;
    checkParms_.outOfBoundCheck = config.outOfBoundCheck;
    checkParms_.racecheck = config.raceCheck;
    checkParms_.initcheck = config.initCheck;
    checkParms_.synccheck = config.syncCheck;
    checkParms_.registerCheck = config.registerCheck;
    checkParms_.dcciCheck = config.checkDcci;
    checkParms_.gmBufferGuardSize = config.gmBufferGuardSize;
    return true;
}

bool HookReport::ReportDeviceType(DeviceType deviceType)
{
    /// Send device type head
    if (!client_) {
        std::cout << "Report device type FAILED due to uninitialized client." << std::endl;
        return false;
    }
    deviceType_ = deviceType;
    PacketHead head {PacketType::DEVICE_SUMMARY};
    auto summary = DeviceInfoSummary {};
    summary.device = deviceType;
    bool sent = WriteOrdered(Serialize(head, summary));
    if (!sent) {
        std::cout << "Report device type FAILED" << std::endl;
    }
    return sent;
}

bool HookReport::ReportKernelInfo()
{
    if (!client_) {
        std::cout << "Report device info FAILED due to uninitialized client." << std::endl;
        return false;
    }
    PacketHead head {PacketType::KERNEL_SUMMARY};
    auto summary = KernelSummary {};
    summary.blockDim = blockDim_;
    summary.kernelType = kernelInfo_.kernelType;
    bool sent = WriteOrdered(Serialize(head, summary));
    if (!sent) {
        std::cout << "Report kernel info FAILED" << std::endl;
    }
    return sent;
}

bool HookReport::ReportMalloc(const ReportAddrInfo &addrInfo, int32_t moduleId)
{
    MemOpRecord record = CreateRecord(MemOpType::MALLOC, addrInfo);
    record.moduleId = moduleId;
    return ReportMemOp(record);
}

bool HookReport::ReportFree(const ReportAddrInfo &addrInfo)
{
    MemOpRecord record = CreateRecord(MemOpType::FREE, addrInfo);
    return ReportMemOp(record);
}

bool HookReport::ReportMemset(const ReportAddrInfo &addrInfo)
{
    MemOpRecord record = CreateRecord(MemOpType::STORE, addrInfo);
    return ReportMemOp(record);
}

bool HookReport::ReportMemcpy(const ReportAddrInfo &addrInfo, uint64_t srcAddr)
{
    MemOpRecord record = CreateRecord(MemOpType::MEMCPY_BLOCKS, addrInfo);
    record.srcAddr = srcAddr;
    return ReportMemOp(record);
}

bool HookReport::ReportLoad(const ReportAddrInfo &addrInfo)
{
    MemOpRecord record = CreateRecord(MemOpType::LOAD, addrInfo);
    return ReportMemOp(record);
}

bool HookReport::ReportStore(const ReportAddrInfo &addrInfo)
{
    MemOpRecord record = CreateRecord(MemOpType::STORE, addrInfo);
    return ReportMemOp(record);
}

bool HookReport::ReportLoad(const ReportAddrInfo &addrInfo, const std::string &backtrace)
{
    return ReportMemOp(CreateRecord(MemOpType::LOAD, addrInfo), backtrace);
}

bool HookReport::ReportStore(const ReportAddrInfo &addrInfo, const std::string &backtrace)
{
    return ReportMemOp(CreateRecord(MemOpType::STORE, addrInfo), backtrace);
}

std::string HookReport::CaptureBacktrace() const
{
    return client_ == nullptr ? std::string{} : CreateBacktracePayload();
}

bool HookReport::ReportMemOp(MemOpRecord const &record)
{
    if (client_ == nullptr) {
        std::cout << "Client is NULL" << std::endl;
        return false;
    }
    return ReportMemOp(record, CreateBacktracePayload());
}

#ifdef __linux__
namespace {

bool IsInternalHookFrame(const Dl_info &info, const link_map *mapping, const link_map *selfMapping)
{
    if (info.dli_sname != nullptr) {
        constexpr char const *hookReportPrefix = "_ZN9Sanitizer10HookReport";
        constexpr char const *hookReportConstPrefix = "_ZNK9Sanitizer10HookReport";
        return std::strncmp(info.dli_sname, hookReportPrefix, std::strlen(hookReportPrefix)) == 0 ||
            std::strncmp(info.dli_sname, hookReportConstPrefix, std::strlen(hookReportConstPrefix)) == 0;
    }
    return selfMapping != nullptr && selfMapping->l_name[0] != '\0' && mapping == selfMapping;
}

} // namespace
#endif

std::string HookReport::CreateBacktracePayload(void)
{
#ifdef __linux__
    constexpr int maxFrames = 16;
    constexpr int captureDepth = 24;
    void *frames[captureDepth];
    const int depth = backtrace(frames, captureDepth);
    Dl_info selfInfo{};
    link_map *selfMapping = nullptr;
    if (depth > 0) {
        dladdr1(frames[0], &selfInfo, reinterpret_cast<void **>(&selfMapping), RTLD_DL_LINKMAP);
    }
    std::string payload;
    link_map *lastMapping = nullptr;
    std::unique_ptr<char, decltype(&std::free)> resolved(nullptr, &std::free);
    bool skippingInternal = true;
    int keptFrames = 0;
    for (int i = 1; i < depth && keptFrames < maxFrames; ++i) {
        Dl_info info{};
        link_map *mapping = nullptr;
        const bool found = dladdr1(frames[i], &info, reinterpret_cast<void **>(&mapping), RTLD_DL_LINKMAP) != 0 &&
            mapping != nullptr;
        if (skippingInternal) {
            if (found && IsInternalHookFrame(info, mapping, selfMapping)) {
                continue;
            }
            skippingInternal = false;
        }
        const auto returnPc = reinterpret_cast<uintptr_t>(frames[i]);
        std::ostringstream frame;
        frame << std::hex;
        bool canSymbolize = false;
        if (found && info.dli_fname != nullptr && info.dli_fname[0] != '\0') {
            if (mapping != lastMapping) {
                const char *elfPath = mapping->l_name[0] == '\0' ? "/proc/self/exe" : info.dli_fname;
                const bool hasAbsolutePath = elfPath != nullptr && elfPath[0] == '/';
                resolved.reset(hasAbsolutePath ? realpath(elfPath, nullptr) : nullptr);
                lastMapping = mapping;
            }
            canSymbolize = resolved != nullptr;
            frame << (canSymbolize ? resolved.get() : info.dli_fname) << '(';
            if (info.dli_sname != nullptr) {
                frame << info.dli_sname;
            }
            const auto symbolPc = info.dli_sname == nullptr ? static_cast<uintptr_t>(mapping->l_addr) :
                reinterpret_cast<uintptr_t>(info.dli_saddr);
            if (symbolPc != 0 || info.dli_sname != nullptr) {
                const bool positive = returnPc >= symbolPc;
                frame << (positive ? '+' : '-') << std::showbase
                      << (positive ? returnPc - symbolPc : symbolPc - returnPc) << std::noshowbase;
            }
            frame << ") ";
        }
        frame << '[';
        if (returnPc != 0) {
            frame << "0x" << returnPc;
        } else {
            frame << "(nil)";
        }
        frame << ']';
        if (canSymbolize) {
            // l_addr 是加载偏移；ET_EXEC 为 0，PIE/共享库为运行时加载基址。
            uint64_t pc = returnPc - mapping->l_addr;
            if (pc != 0) {
                --pc; // backtrace 返回调用后的地址，定位到调用指令所在行。
            }
            frame << '\t' << "0x" << pc;
        }
        std::string line = frame.str();
        if (payload.size() + line.size() + 1 > MAX_HOST_BACKTRACE_SIZE) {
            break;
        }
        payload += line + '\n';
        ++keptFrames;
    }
    return payload;
#else
    return {};
#endif
}

bool HookReport::ReportMemOp(MemOpRecord const &record, std::string const &backtrace)
{
    if (client_ == nullptr) {
        std::cout << "Client is NULL" << std::endl;
        return false;
    }

    PacketHead head {PacketType::HOST_MEMORY_RECORD};
    auto sanitizerRecord = SanitizerRecord {};
    sanitizerRecord.version = RecordVersion::MEMORY_RECORD;
    sanitizerRecord.payload.memoryRecord = record;
    sanitizerRecord.payload.memoryRecord.serialNo = serialNo_++;
    sanitizerRecord.payload.memoryRecord.backtrace = nullptr;
    if (backtrace.size() > MAX_HOST_BACKTRACE_SIZE) {
        return false;
    }
    std::string payload = Serialize(sanitizerRecord) + backtrace;
    return WriteOrdered(Serialize(head, static_cast<uint64_t>(payload.size())) + payload);
}

bool HookReport::Report(SanitizerRecord &sanitizerRecord)
{
    if (sanitizerRecord.version == RecordVersion::MEMORY_RECORD) {
        return ReportMemOp(sanitizerRecord.payload.memoryRecord);
    }
    if (client_ == nullptr) {
        std::cout << "Client is NULL" << std::endl;
        return false;
    }
    if (sanitizerRecord.version == RecordVersion::KERNEL_RECORD) {
        sanitizerRecord.payload.kernelRecord.serialNo = serialNo_++;
    }
    PacketHead head {PacketType::SANITIZER_RECORD};
    return WriteOrdered(Serialize(head, sanitizerRecord));
}

bool HookReport::ReportKernelBinary(std::vector<char> const &binary)
{
    if (client_ == nullptr) {
        std::cout << "Client is NULL" << std::endl;
        return false;
    }

    PacketHead head {PacketType::KERNEL_BINARY};
    std::string buffer = Serialize<PacketHead, uint64_t>(head, binary.size());
    buffer += std::string(binary.data(), binary.size());
    return WriteOrdered(std::move(buffer));
}

bool HookReport::ReportLogString(std::string const &logString)
{
    if (client_ == nullptr) {
        std::cout << "Client is NULL" << std::endl;
        return false;
    }

    PacketHead head {PacketType::LOG_STRING};
    std::string buffer = Serialize<PacketHead, uint64_t>(head, logString.size());
    buffer += logString;
    return WriteOrdered(std::move(buffer));
}

bool HookReport::ReportBufferedMemOp(MemOpType opType, const ReportAddrInfo &addrInfo, MemInfoSrc memInfoSrc) {
    /// 如果当前来源已确定，则直接上报
    if (determined_) {
        if (memInfoSrc != memInfoSrc_) {
            return true;
        }
        switch (opType) {
        case MemOpType::MALLOC:
            return ReportMalloc(addrInfo);
        case MemOpType::FREE:
            return ReportFree(addrInfo);
        case MemOpType::LOAD:
            return ReportLoad(addrInfo);
        case MemOpType::STORE:
            return ReportStore(addrInfo);
        default:
            return false;
        }
    }

    /// 根据优先级规则更新当前采用的 MemInfoFrom
    if (memInfoSrc < memInfoSrc_) {
        return true;
    }
    memInfoSrc_ = memInfoSrc;

    /// 当前来源未确定则将记录缓存
    MemOpRecord record = CreateRecord(opType, addrInfo);
    recordBuffer_.push_back({record, client_ == nullptr ? std::string{} : CreateBacktracePayload()});
    return true;
}

bool HookReport::ReportMalloc(uint64_t addr, uint64_t size, MemInfoSrc memInfoSrc) {
    return ReportBufferedMemOp(MemOpType::MALLOC, ReportAddrInfo{addr, size, memInfoSrc}, memInfoSrc);
}

bool HookReport::ReportFree(uint64_t addr, MemInfoSrc memInfoSrc) {
    return ReportBufferedMemOp(MemOpType::FREE, ReportAddrInfo{addr, memInfoSrc}, memInfoSrc);
}

bool HookReport::ReportLoad(uint64_t addr, uint64_t size, MemInfoSrc memInfoSrc)
{
    return ReportBufferedMemOp(MemOpType::LOAD, ReportAddrInfo{addr, size, memInfoSrc}, memInfoSrc);
}

bool HookReport::ReportStore(uint64_t addr, uint64_t size, MemInfoSrc memInfoSrc)
{
    return ReportBufferedMemOp(MemOpType::STORE, ReportAddrInfo{addr, size, memInfoSrc}, memInfoSrc);
}

void HookReport::DetermineMemInfoSrc(void)
{
    determined_ = true;

    /// emit all buffered records
    for (auto const &p : recordBuffer_) {
        if (p.record.infoSrc == memInfoSrc_) {
            ReportMemOp(p.record, p.backtrace);
        }
    }

    recordBuffer_.clear();
}

void HookReport::SetBlockDim(uint32_t blockDim)
{
    blockDim_ = blockDim;
}

DeviceType HookReport::GetDeviceType(void)
{
    return deviceType_;
}

void HookReport::SetKernelType(KernelType kernelType)
{
    kernelInfo_.kernelType = kernelType;
}

KernelInfo HookReport::GetKernelInfo(void)
{
    return kernelInfo_;
}

CheckParmsInfo HookReport::GetCheckParms(void)
{
    return checkParms_;
}

}  // namespace Sanitizer
