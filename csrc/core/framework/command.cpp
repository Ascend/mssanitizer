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


#include "command.h"
#include <cctype>
#include <cstdio>
#include <iostream>
#include <string>
#include <functional>
#include <memory>
#include <sstream>
#include <experimental/filesystem>

#include "core/framework/config_manager.h"
#include "core/framework/device_manager.h"
#include "core/framework/kernel_binary_manager.h"
#include "core/framework/kernel_manager.h"
#include "cross_npu_checker.h"
#include "utility/umask_guard.h"
#include "utility/ustring.h"
#include "utility/serializer.h"
#include "utility/log.h"
#include "utility/path.h"
#include "utility/elf_loader.h"
#include "utility/macros.h"
#include "utility/file_system.h"
#include "checker.h"
#include "config.h"
#include "communication.h"
#include "protocol.h"
#include "thread_manager.h"
#include "platform_config.h"
#include "file_mapping.h"
#include "call_stack.h"
#include "record_defs.h"
#include "kernel_block.h"
#include "runtime_context.h"
#include "peer_access_manager.h"
#include "platform_config.h"
#include "record_format.h"
#include "ordered_packet_scheduler.h"

namespace Sanitizer {
SharedMemInfoMpType Command::sharedMemInfoMp{};
thread_local ShareeMemMpType Command::shareeMemInfoMp{};

void StubRevisionWarnings::Warn(const std::string &warning)
{
    std::lock_guard<std::mutex> lock(mutex_);
    if (warnings_.count(warning) != 0) {
        return;
    }
    constexpr std::size_t maxCachedWarnings = 64;
    if (warnings_.size() >= maxCachedWarnings) {
        if (!limitReached_) {
            limitReached_ = true;
            const std::string notice = "Too many distinct sanitizer stub version warnings; further warnings omitted.";
            std::cout << "[mssanitizer] WARNING: " << notice << std::endl;
            SAN_WARN_LOG("%s", notice.c_str());
        }
        return;
    }
    warnings_.insert(warning);
    std::cout << "[mssanitizer] WARNING: " << warning << std::endl;
    SAN_WARN_LOG("%s", warning.c_str());
}

void CheckStubRevision(const Elf &elf, StubRevisionWarnings &warnings)
{
    const std::string prefix = MSSANITIZER_STUB_REVISION_PREFIX;
    const std::string revision = STRING(__MSSANITIZER_COMMIT_REVISION__);
    bool hasRevision = false;
    constexpr std::size_t maxMismatchesPerElf = 3;
    std::size_t mismatchedCount = 0;
    for (const auto &section : elf.GetSectionHeaders()) {
        if (section.first.compare(0, prefix.size(), prefix) != 0) {
            continue;
        }
        hasRevision = true;
        if (section.first.compare(prefix.size(), std::string::npos, revision) == 0) {
            continue;
        }
        ++mismatchedCount;
        if (mismatchedCount > maxMismatchesPerElf) {
            continue;
        }
        constexpr size_t maxLoggedRevisionLength = 64;
        std::string stubRevision = section.first.substr(prefix.size(), maxLoggedRevisionLength);
        for (char &ch : stubRevision) {
            const unsigned char uc = static_cast<unsigned char>(ch);
            if (!std::isalnum(uc) && ch != '.' && ch != '_' && ch != '-') {
                ch = '?';
            }
        }
        if (section.first.size() - prefix.size() > maxLoggedRevisionLength) {
            stubRevision += "...";
        }
        std::string warning = "Sanitizer stub version mismatch: operator stub " + stubRevision +
            ", tool " + revision + ". Detection results may be inaccurate. Recompile the operator with this tool's stubs.";
        warnings.Warn(warning);
    }
    if (mismatchedCount > maxMismatchesPerElf) {
        std::string summary = "Additional " + std::to_string(mismatchedCount - maxMismatchesPerElf) +
            " mismatched sanitizer stub version section(s) omitted (total " + std::to_string(mismatchedCount) + ").";
        warnings.Warn(summary);
    }
    if (!hasRevision && elf.GetSectionHeaders().count(".init_array_sanitizer_file_mapping") != 0) {
        std::string warning = "Sanitizer stub version is unavailable; compatibility with tool " + revision +
            " cannot be verified. Recompile the operator with this tool's stubs.";
        warnings.Warn(warning);
    }
}
}
namespace {
using namespace Sanitizer;
using namespace Utility;
namespace fs = std::experimental::filesystem;
constexpr uint32_t MAX_FILE_MAPPING_BUFF_SIZE = 1024U * 1024 * 1024; // 1GB


SanitizerRecord MemoryRecordToSanitizerRecord(HostMemRecord const &hostMemRecord)
{
    RuntimeContext &ctx = RuntimeContext::Instance();
    MemOpRecord memOpRecord(hostMemRecord);
    memOpRecord.serialNo = ++ctx.serialNo_;
    memOpRecord.coreId = -1;
    memOpRecord.moduleId = -1;
    memOpRecord.srcSpace = AddressSpace::GM;
    memOpRecord.dstSpace = AddressSpace::GM;
    memOpRecord.lineNo = 0;
    memOpRecord.side = MemOpSide::HOST;

    SanitizerRecord sanitizerRecord {};
    sanitizerRecord.version = RecordVersion::MEMORY_RECORD;
    sanitizerRecord.payload.memoryRecord = memOpRecord;
    return sanitizerRecord;
}

void HandleDeviceInfo(Checker &checker, DeviceInfoSummary const &summary)
{
    SAN_INFO_LOG("Receive device summary. device:%u, blockSize:%u, blockNum:%u, deviceId:%d",
        static_cast<uint32_t>(summary.device), summary.blockSize, summary.blockNum, summary.deviceId);
    DeviceManager::Instance().Set(summary.deviceId, summary);
    RuntimeContext::Instance().deviceSummary_ = summary;
    checker.SetDeviceInfo(summary);
}

std::string GetDisplayKernelName(KernelSummary const &kernelSummary, DemangleMode demangleMode)
{
    std::string kernelName(kernelSummary.kernelName);
    if (kernelName.empty()) {
        kernelName = "unknown";
        return kernelName;
    }

    if (EndWith(kernelName, "_mix_aic") || EndWith(kernelName, "_mix_aiv")) {
        kernelName = kernelName.substr(0, kernelName.length() - 8UL);
    }

    if (demangleMode == DemangleMode::MANGLED_NAME) {
        return kernelName;
    }

    std::string demangled;
    if (!Demangle(kernelName, demangled)) {
        return kernelName;
    }

    std::string simplified;
    if (demangleMode == DemangleMode::SIMPLE_DEMANGLED_NAME) {
        if (SimplifyDemangledName(demangled, simplified)) {
            return simplified;
        }
    }

    // demangle 后的函数名中有空格，两侧增加引号保证显示清晰
    return "\"" + demangled + "\"";
}

void HandleKernelInfo(Checker &checker, CrossNpuChecker &crossNpuChecker,
                      KernelSummary const &kernelSummary, Config const &config)
{
    std::string kernelNameLog = Utility::ReplaceInvalidChar(std::string(kernelSummary.kernelName));
    SAN_INFO_LOG("Receive kernel summary. kernelName: %s, pcStartAddr:0x%lx, "
                 "blockDim:%u, kernelType:%u, isKernelWithDBI:%u",
                 kernelNameLog.c_str(), kernelSummary.pcStartAddr, kernelSummary.blockDim,
                 static_cast<uint32_t>(kernelSummary.kernelType), kernelSummary.isKernelWithDBI);

    RuntimeContext::Instance().kernelIdx_++;
    RuntimeContext::Instance().currentBlockIdx_ = 0;
    // 当前连接的跨block解码状态在收包线程上复位，不影响同线程处理的其他设备，
    // 解析已移出该线程，故 ResetAll 不能依赖解析分发路径调用。
    KernelBlock::ResetAll();
    RuntimeContext::Instance().kernelSummary_ = kernelSummary;
    RuntimeContext::Instance().kernelNameDisplay = GetDisplayKernelName(kernelSummary, config.demangleMode);
    KernelManager::Instance().Add(RuntimeContext::Instance().GetDeviceId(), kernelSummary);
    checker.SetKernelInfo(kernelSummary);
    if (auto *records = crossNpuChecker.GetRecordArrayForCollection(RuntimeContext::Instance().GetDeviceId())) {
        records->CreateNewKernel();
    }
}

void HandleHostMemRecord(Checker &checker, HostMemRecord const &record)
{
    checker.Do(MemoryRecordToSanitizerRecord(record));
}

void DispatchIpcMemRecord(Checker &checker, MemOpType opType, GMType addr, GMType size)
{
    HostMemRecord record{opType, MemInfoSrc::BYPASS, MemInfoDesc::IPC_MEMORY, 0, addr, size};
    HandleHostMemRecord(checker, record);
}

void HandleGMAddrOutOfBoundRecord(Checker &checker, GMAddrOutOfBoundRecord const &record)
{
    RuntimeContext &ctx = RuntimeContext::Instance();
    MemOpRecord memOpRecord{};
    memOpRecord.type = MemOpType::GM_ADDR_OUT_OF_BOUND;
    memOpRecord.serialNo = ++ctx.serialNo_;
    memOpRecord.coreId = -1;
    memOpRecord.moduleId = -1;
    memOpRecord.srcSpace = AddressSpace::GM;
    memOpRecord.dstSpace = AddressSpace::GM;
    memOpRecord.lineNo = 0;
    memOpRecord.dstAddr = record.outAddr;
    memOpRecord.memSize = record.outSize;
    memOpRecord.gmAddrOutOfBoundsRecord = record;

    SanitizerRecord sanitizerRecord {};
    sanitizerRecord.version = RecordVersion::MEMORY_RECORD;
    sanitizerRecord.payload.memoryRecord = memOpRecord;

    checker.Do(sanitizerRecord);
}

// IPC 注册表在不同 PID 的派发线程间共享，记录处理和调度器查询受影响 Checker 时共用此锁
std::mutex &GetIpcMutex() {
    static std::mutex mutex;
    return mutex;
}

// 映射地址属于原接收连接；同一派发线程可处理不同设备上的相同地址
ShareeMemMpType::key_type MakeIpcMappingKey(GMType address)
{
    return {RuntimeContext::Instance().rootTid_, address};
}

// 调用者持有注册表锁；返回迭代器供销毁操作在通知完使用方后移除登记
template <typename Visitor>
SharedMemInfoMpType::iterator VisitIpcSharees(const char *name, const Visitor &visit)
{
    auto &exports = Command::sharedMemInfoMp;
    auto exported = exports.find(name);
    if (exported != exports.end()) {
        for (const auto &sharee : exported->second.second) {
            visit(sharee.first, sharee.second);
        }
    }
    return exported;
}

// 调度器据此等待受影响的 Checker，并在销毁操作分发后记录它们的完成通知
std::vector<Checker *> GetIpcDestroyTargets(const IPCMemoryDestroyInfo &info)
{
    std::vector<Checker *> targets;
    std::lock_guard<std::mutex> lock(GetIpcMutex());
    VisitIpcSharees(info.name, [&targets](Checker *checker, const ShareeMemInfo &) {
        targets.push_back(checker);
    });
    return targets;
}

// 登记导出范围，供后续映射使用其逻辑长度
ResponseStatus RegisterIpcExport(const IPCMemorySetInfo &info)
{
    const auto nameForLog = Utility::FormatNameForLog(std::string(info.name));
    std::lock_guard<std::mutex> lock(GetIpcMutex());
    const auto inserted = Command::sharedMemInfoMp.insert(
        {info.name, {SharerMemInfo{info.addr, info.size}, {}}});
    if (!inserted.second) {
        SAN_WARN_LOG("Error occurs when adding shared memory to container, as its name (%s) has already existed.",
            nameForLog.c_str());
        return ResponseStatus::FAIL;
    }
    SAN_INFO_LOG("Adding shared memory to container successfully. name (%s).", nameForLog.c_str());
    return ResponseStatus::SUCCESS;
}

// 先撤销各使用方在检测器中的合法范围，再移除导出登记
ResponseStatus DestroyIpcExport(const IPCMemoryDestroyInfo &info)
{
    std::lock_guard<std::mutex> lock(GetIpcMutex());
    auto exported = VisitIpcSharees(info.name, [](Checker *checker, const ShareeMemInfo &mapping) {
        DispatchIpcMemRecord(*checker, MemOpType::FREE, mapping.addr, 0);
        SAN_INFO_LOG("Freeing sharee GM: addr:0x%lx.", mapping.addr);
    });
    if (exported == Command::sharedMemInfoMp.end()) {
        const auto nameForLog = Utility::FormatNameForLog(std::string(info.name));
        SAN_WARN_LOG("Error occurs when destroying shared memory, as its name (%s) does not existed.",
            nameForLog.c_str());
        return ResponseStatus::FAIL;
    }
    Command::sharedMemInfoMp.erase(exported);
    return ResponseStatus::SUCCESS;
}

// 登记导出方与原连接两处索引，并让该连接的 Checker 识别新映射
ResponseStatus MapIpcExport(const IPCMemoryMapInfo &info, Checker &checker, uint64_t &mappedSize)
{
    const auto key = MakeIpcMappingKey(info.addr);
    auto &mappings = Command::shareeMemInfoMp;
    if (mappings.find(key) != mappings.end()) {
        SAN_WARN_LOG("Error occurs when opening shared memory , as its address (0x%lx) has already existed.", info.addr);
        return ResponseStatus::FAIL;
    }

    std::lock_guard<std::mutex> lock(GetIpcMutex());
    auto exported = Command::sharedMemInfoMp.find(info.name);
    if (exported == Command::sharedMemInfoMp.end()) {
        const auto nameForLog = Utility::FormatNameForLog(std::string(info.name));
        SAN_WARN_LOG("Error occurs when opening shared memory, as its name (%s) does not existed.", nameForLog.c_str());
        return ResponseStatus::FAIL;
    }

    const auto size = exported->second.first.size;
    exported->second.second.insert({&checker, ShareeMemInfo{info.addr, size}});
    mappings.insert({key, info.name});
    DispatchIpcMemRecord(checker, MemOpType::MALLOC, info.addr, size);
    mappedSize = size;
    return ResponseStatus::SUCCESS;
}

// 撤销原连接的映射；导出方已销毁时只清理本连接的索引，避免再次发送 FREE
ResponseStatus UnmapIpcExport(const IPCMemoryUnmapInfo &info, Checker &checker)
{
    auto &mappings = Command::shareeMemInfoMp;
    auto mapping = mappings.find(MakeIpcMappingKey(info.addr));
    if (mapping == mappings.end()) {
        SAN_WARN_LOG("Error occurs when closing shared memory , as its addr (0x%lx) does not exist.", info.addr);
        return ResponseStatus::FAIL;
    }

    std::lock_guard<std::mutex> lock(GetIpcMutex());
    auto exported = Command::sharedMemInfoMp.find(mapping->second);
    if (exported == Command::sharedMemInfoMp.end()) {
        const auto nameForLog = Utility::FormatNameForLog(mapping->second);
        SAN_INFO_LOG("Shared memory (%s) has already been destroyed.", nameForLog.c_str());
    } else {
        DispatchIpcMemRecord(checker, MemOpType::FREE, info.addr, 0);
        exported->second.second.erase(&checker);
    }
    mappings.erase(mapping);
    return ResponseStatus::SUCCESS;
}

// 已知操作统一填充并编码回复；未知操作仍返回空消息
std::string BuildIpcReply(const IPCMemRecord &record, Checker &checker)
{
    IPCResponse response{record.type, ResponseStatus::FAIL, 0};
    switch (record.type) {
        case IPCOperationType::SET_INFO:
            response.status = RegisterIpcExport(record.setInfo);
            break;
        case IPCOperationType::DESTROY_INFO:
            response.status = DestroyIpcExport(record.destroyInfo);
            break;
        case IPCOperationType::MAP_INFO:
            response.status = MapIpcExport(record.mapInfo, checker, response.size);
            break;
        case IPCOperationType::UNMAP_INFO:
            response.status = UnmapIpcExport(record.unmapInfo, checker);
            break;
        default:
            SAN_WARN_LOG("Unknown IPC memory record type.");
            return {};
    }
    return Serialize(PacketType::IPC_RESPONSE, response);
}

void HandleKernelBlock(Checker &checker, CrossNpuChecker &crossNpuChecker,
                       Packet::BinaryPayload const &payload, Process::MsgRspFunc &msgRspFunc)
{
    RuntimeContext &runtimeContext = RuntimeContext::Instance();
    auto memInfo = static_cast<uint8_t const *>(static_cast<void const *>(payload.buf));
    auto *recordArray = crossNpuChecker.GetRecordArrayForCollection(runtimeContext.GetDeviceId());
    auto kernelBlock = KernelBlock::CreateKernelBlock(memInfo, payload.len, runtimeContext.currentBlockIdx_);
    if (kernelBlock == nullptr) {
        // 无法解析的 block 同样意味着当前 kernel 记录不完整
        runtimeContext.kernelDecodeState_->recordIncomplete = true;
        if (recordArray != nullptr) {
            recordArray->MarkCurrentKernelIncomplete();
        }
        ++runtimeContext.currentBlockIdx_;
        return;
    }

    SanitizerRecord sanitizerRecord;
    std::vector<SanitizerRecord> records;
    const size_t recordNum = kernelBlock->GetRecordNum();
    constexpr size_t FINISH_RECORD_RESERVE = 2U;
    // 为 BLOCK_FINISH 和 KERNEL_FINISH 预留位置，避免追加结束标记时触发大批次扩容复制。
    records.reserve(recordNum + FINISH_RECORD_RESERVE);
    sanitizerRecord.version = RecordVersion::KERNEL_RECORD;
    while (kernelBlock->NextSimd(sanitizerRecord.payload.kernelRecord)) {
        records.emplace_back(sanitizerRecord);
        if (recordArray != nullptr) {
            recordArray->Push(sanitizerRecord);
        }

        // 如果simd记录为SIMT_CALL，则当前记录后插入simt_entry动态记录，将记录执行序还原为发射序
        // 非目标核没有SIMT/shadow区域，不解析simt_entry，避免非目标核SIMT_CALL触发误报
        if (sanitizerRecord.payload.kernelRecord.recordType == RecordType::SIMT_CALL &&
            checker.IsTargetBlock(runtimeContext.currentBlockIdx_)) {
            if (kernelBlock->GetRecordBlockHead().blockInfo.simtEndCount !=
                kernelBlock->GetRecordBlockHead().blockInfo.simtCallCount) {
                SAN_ERROR_LOG("parse simt entry error, simtEndCount:%u, simtCallCount:%u, serialNo:%lu",
                    kernelBlock->GetRecordBlockHead().blockInfo.simtEndCount,
                    kernelBlock->GetRecordBlockHead().blockInfo.simtCallCount, RuntimeContext::Instance().serialNo_);
            } else {
                std::vector<KernelRecord> simtEntryRecords;
                if (kernelBlock->ParseSimtEntryRecord(simtEntryRecords)) {
                    // simtEntry依赖SIMT_CALL前后的simd指令，也需要参与simd指令排序，因此加入records中
                    records.reserve(records.capacity() + simtEntryRecords.size());
                    for (const auto &record : simtEntryRecords) {
                        sanitizerRecord.payload.kernelRecord = record;
                        records.emplace_back(sanitizerRecord);
                    }
                }
            }
        }
    }

    /// 当device支持simt并且是目标核的情况下才解析simt指令，否则会内存越界
    std::vector<KernelRecord> simtErrorRecords;
    if (checker.SupportSimt() && kernelBlock->SupportSimt() &&
        checker.IsTargetBlock(runtimeContext.currentBlockIdx_)) {
        kernelBlock->ParseSimtErrorRecord(simtErrorRecords);
    }

    // SIMD 记录溢出在非 SIMT 架构或非目标核上同样可能发生，且会导致 synccheck 卡死等误判，
    // 因此在所有可能的溢出源都统计完成后统一打印一次 cache-size 提示
    kernelBlock->PrintCacheSizeLogIfNeeded(checker.IsTargetBlock(runtimeContext.currentBlockIdx_));
    if (kernelBlock->HasRecordLoss()) {
        // 记录截断后事件流不完整，后续 kernel 级卡死/配对结论需降级为不确定
        runtimeContext.kernelDecodeState_->recordIncomplete = true;
        if (recordArray != nullptr) {
            recordArray->MarkCurrentKernelIncomplete();
        }
    }

    // 在线错误记录需要在记录完整性判定之后分发，确保记录不完整时 racecheck/synccheck 同样关闭检测
    for (const auto &record : simtErrorRecords) {
        sanitizerRecord.payload.kernelRecord = record;
        checker.Do(sanitizerRecord);
    }

    // report block finish
    sanitizerRecord.payload.kernelRecord.recordType = RecordType::BLOCK_FINISH;
    sanitizerRecord.payload.kernelRecord.serialNo = ++runtimeContext.serialNo_;
    records.emplace_back(sanitizerRecord);
    if (recordArray != nullptr) {
        recordArray->Push(sanitizerRecord);
    }

    // wait for next block
    ++runtimeContext.currentBlockIdx_;

    SAN_INFO_LOG("Kernel block progress: device=%d block=%u total=%lu records=%lu",
                 runtimeContext.GetDeviceId(), runtimeContext.currentBlockIdx_,
                 kernelBlock->GetTotalBlockDim(), kernelBlock->GetRecordNum());
    // report finish if this is the last block
    if (runtimeContext.currentBlockIdx_ == kernelBlock->GetTotalBlockDim()) {
        KernelRecordResponse resp{runtimeContext.currentBlockIdx_, ResponseStatus::SUCCESS};
        msgRspFunc(Serialize(PacketType::KERNEL_RECORD_RESPONSE, resp));
        sanitizerRecord.payload.kernelRecord.recordType = RecordType::KERNEL_FINISH;
        sanitizerRecord.payload.kernelRecord.serialNo = ++runtimeContext.serialNo_;
        records.emplace_back(sanitizerRecord);
        if (recordArray != nullptr) {
            recordArray->Push(sanitizerRecord);
        }
        SAN_INFO_LOG("Finish processing the last kernel block.");
    }

    checker.Do(std::move(records));
}

inline void HandleKernelBinary(Packet::BinaryPayload const &payload, BinaryBuffer::Ptr buffer,
    StubRevisionWarnings &warnings)
{
    // fd 路径下 buffer 已由 Packet 持有（mmap zero-copy）；字节流路径下退化为整块构造
    if (buffer == nullptr) {
        buffer = BinaryBuffer::FromVector(std::make_shared<const std::vector<char>>(
            payload.buf, payload.buf + payload.len));
    }
    if (buffer == nullptr) {
        SAN_ERROR_LOG("Empty kernel binary.");
        return;
    }

    KernelBinaryManager::Instance().Set(RuntimeContext::Instance().kernelSummary_.kernelName, buffer);

    auto loader = Sanitizer::ElfLoader();
    if (!loader.FromBuffer(buffer)) {
        SAN_INFO_LOG("Binary section load FAILED");
        return;
    }

    Sanitizer::Elf elf = loader.Load();
    CheckStubRevision(elf, warnings);
    std::vector<char> fileMapping = elf.ReadRawData(".init_array_sanitizer_file_mapping");
    if (fileMapping.empty()) {
        SAN_INFO_LOG("Section .init_array_sanitizer_file_mapping is empty");
        return;
    } else {
        /// 根据日志中是否有该字段判断算子是否已经插桩
        SAN_INFO_LOG("Enable sanitizer");
    }

    if (fileMapping.size() >= MAX_FILE_MAPPING_BUFF_SIZE) {
        SAN_WARN_LOG("File mapping size greater than limit, the source file name in the report will be unavailable.");
        return;
    }

    FileMapping::Instance().Load(fileMapping);
}

inline void HandleLogString(Packet::BinaryPayload const &payload)
{
    std::string str(payload.buf, payload.buf + payload.len);
    std::string strLog = Utility::ReplaceInvalidChar(str);
    SAN_INFO_LOG("HOOK: %s", strLog.c_str());
}

inline void HandleMemRegionPermission(Checker &checker, MemRegionPermissionDesc const &permission)
{
    SAN_INFO_LOG("MEM_REGION_PERMISSION, addr: 0x%lx, size: %lu, deviceId: %u, flags: %u",
                 permission.addr, permission.size, permission.deviceId, permission.flags);
    // handle shared memory regions
    if (permission.flags & MSTX_MEM_PERMISSIONS_REGION_FLAGS_SHARED) {
        auto &spans = DeviceManager::Instance().GetSharedMemorySpans(permission.deviceId);
        spans.Union({permission.addr, permission.addr + permission.size});
    }
    SanitizerRecord record{};
    record.version = RecordVersion::REGION_PERMISSION;
    record.payload.permissionDesc = permission;
    checker.Do(record);
}

} // namespace [Dummy]

namespace Sanitizer {

// IPC 由进程派发线程处理，checker 和回复通道均来自原连接的 Job
void HandleIpcMemRecord(Sanitizer::Checker &checker, Sanitizer::IPCMemRecord const &record, Sanitizer::ThreadManager &,
    Process::MsgRspFunc &msgRspFunc) {
    SAN_INFO_LOG("Processing IpcMemRecord type:%d.", static_cast<int>(record.type));
    auto result = BuildIpcReply(record, checker);
    msgRspFunc(result);
    std::stringstream ss;
    ss << record <<", deviceId:"<<RuntimeContext::Instance().GetDeviceId();
    SAN_INFO_LOG("%s", ss.str().c_str());
}

Command::Command(Config const &config, bool enableDebugLog, const LogLv &lv, const std::string &logFile)
    : config_{config}, enableDebugLog_{enableDebugLog}, loglv_(lv), logFile_(logFile) {
    ConfigManager::Instance().Set(config);
}

ProgramStatus Command::Exec(const ParamList &execParams) {
    Process process(config_);
    auto socketPath = process.CreateSockPath();
    // 线程管理类，负责多线程开始前和结束后的工作
    ThreadManager threadManager(config_, enableDebugLog_, loglv_, logFile_);
    KernelManager::Instance().SetDemangleMode(config_.demangleMode);

    // 原业务分发逻辑仍使用原连接的 Checker；仅改为由同 PID 的排序线程调用。
    StubRevisionWarnings stubRevisionWarnings;
    OrderedPacketScheduler scheduler(
        [&threadManager, &stubRevisionWarnings, this](OrderedPacketScheduler::Job &job) {
            // 取出 Job 的 Host PID、原连接 Checker、业务包和回复通道；完整上下文已由 Execute 恢复
            RuntimeContext::Instance().pid_ = job.pid;
            Checker &checker = *job.checker;
            auto &packet = job.packet;
            auto &msgRspFunc = job.reply;
            CallStack::Instance().SetIsPrintFullStack(config_.isPrintFullStack);
            CrossNpuChecker &crossNpuChecker = threadManager.GetCrossNpuChecker();
            switch (packet.GetType()) {
            case PacketType::DEVICE_SUMMARY:
                HandleDeviceInfo(checker, packet.GetPayload().deviceSummary);
                break;
            case PacketType::KERNEL_SUMMARY:
                HandleKernelInfo(checker, crossNpuChecker, packet.GetPayload().kernelSummary, config_);
                break;
            case PacketType::MEMORY_RECORD:
                HandleHostMemRecord(checker, packet.GetPayload().hostMemRecord);
                break;
            case PacketType::KERNEL_RECORD:
                HandleKernelBlock(checker, crossNpuChecker, packet.GetPayload().binary, msgRspFunc);
                break;
            case PacketType::IPC_RECORD:
                HandleIpcMemRecord(checker, packet.GetPayload().ipcMemRecord, threadManager, msgRspFunc);
                break;
            case PacketType::P2P_MAPPING_RECORD: {
                const auto &record = packet.GetPayload().p2pMappingRecord;
                // 记录的设备归属已由 OrderedPacketScheduler 按连接校验，不匹配的报文不会派发到这里
                if (!PeerAccessManager::Instance().ApplyMapping(job.pid, record)) {
                    SAN_ERROR_LOG("Cannot apply P2P mapping: pid=%d device=%d owner=%d addr=0x%lx size=%lu",
                        job.pid, record.deviceId, record.ownerDeviceId, record.addr, record.size);
                }
                break;
            }
            case PacketType::PEER_ACCESS_RECORD: {
                const auto &record = packet.GetPayload().peerAccessRecord;
                if (record.deviceId == RuntimeContext::Instance().GetDeviceId() &&
                    PeerAccessManager::Instance().Apply(job.pid, record)) {
                    SAN_INFO_LOG("Peer access: deviceId=%d peerDeviceId=%d operation=%u", record.deviceId,
                        record.peerDeviceId, static_cast<uint32_t>(record.operation));
                } else {
                    SAN_WARN_LOG("Invalid peer access record received");
                }
                break;
            }
            case PacketType::MEM_REGION_PERMISSION:
                HandleMemRegionPermission(checker, packet.GetPayload().memPermission);
                break;
            case PacketType::SANITIZER_RECORD:
            case PacketType::HOST_MEMORY_RECORD:
                checker.Do(packet.GetPayload().sanitizerRecord);
                break;
            case PacketType::GM_ADDR_OUT_OF_BOUND_RECORD:
                HandleGMAddrOutOfBoundRecord(checker, packet.GetPayload().gmAddrOutOfBoundRecord);
                break;
            case PacketType::KERNEL_BINARY:
                HandleKernelBinary(packet.GetPayload().binary, packet.GetBinaryBuffer(), stubRevisionWarnings);
                break;
            case PacketType::LOG_STRING:
                HandleLogString(packet.GetPayload().binary);
                break;
            default:
                break;
            }
        },
        [](const OrderedPacketScheduler::Job &job) {
            // 完成标记经解析和交付进入检查队列，由消费线程确认此前工作已检查完成
            return job.checker->CaptureMemcheckCompletion();
        },
        [](const OrderedPacketScheduler::Job &job) {
            return GetIpcDestroyTargets(job.packet.GetPayload().ipcMemRecord.destroyInfo);
        });

    // msgSplitFunc完成收包，并提交给scheduler进行排序、依赖识别和按序分发
    auto msgSplitFunc = [&threadManager, &scheduler](
                            pid_t pid, const std::string &manyMsg, ReceivedFd fd, Process::MsgRspFunc &msgRspFunc) {
        RuntimeContext::Instance().pid_ = pid;
        auto &protocol = threadManager.GetProtocol();
        if (manyMsg.empty()) {
            if (!protocol.Finish()) {
                std::fprintf(
                    stderr, "[mssanitizer] ERROR: Detection incomplete for PID %d: %s\n", pid, protocol.GetError());
                return false;
            }
            return true;
        }
        Checker &checker = threadManager.GetChecker();
        protocol.Feed(manyMsg, std::move(fd));
        while (true) {
            auto packet = protocol.GetPacket();
            if (packet.GetType() == PacketType::INVALID) {
                if (protocol.GetError() != nullptr) {
                    std::fprintf(
                        stderr, "[mssanitizer] ERROR: Detection incomplete for PID %d: %s\n", pid, protocol.GetError());
                    return false;
                }
                return true;
            }
            // 提交后接收线程可以继续读 socket 收包
            scheduler.Submit({pid, std::this_thread::get_id(), &checker, std::move(packet), msgRspFunc});
        }
    };

    process.RegisterMsgTrap(msgSplitFunc, socketPath);
    ExecCmd cmd(execParams);
    process.Launch(cmd); // 子进程结束后，Launch函数返回
    scheduler.Finish();
    sharedMemInfoMp.clear();
    threadManager.ThreadFinish();
    PeerAccessManager::Instance().Clear();
    threadManager.PostLog();
    return process.GetProgramStatus();
}

std::vector<std::string> GetSortedProjects(const std::string &dumpPath)
{
    if (!IsDir(dumpPath)) {
        SAN_INFO_LOG("No sink op need to be detected.");
        return {};
    }
    std::vector<std::pair<std::pair<int, int>, std::string>> projects;
    for (const auto &entry : fs::directory_iterator(dumpPath)) {
        std::string entryPath = entry.path();
        if (IsDir(entryPath)) {
            Path configPath{entryPath + "/kernel_config.bin"};
            if (!configPath.Exists()) {
                SAN_INFO_LOG("Invalid project, config file %s does not exist, skip detect",
                    configPath.ToString().c_str());
                continue;
            }
            std::vector<std::string> splits;
            constexpr int expectSize = 3;
            std::string projectName = Path(entryPath).Name();
            Utility::Split(projectName, std::back_inserter(splits), "_");
            std::string projectNameLog = Utility::ReplaceInvalidChar(projectName);
            if (splits.size() != expectSize) {
                SAN_INFO_LOG("Get invalid subdirectory name: %s, skip detect", projectNameLog.c_str());
                continue;
            }
            int launchId;
            int deviceId;
            constexpr int lastSecond = 2;
            if (!StoiConverter(splits.back(), launchId) ||
                !StoiConverter(splits[splits.size() - lastSecond], deviceId)) {
                SAN_INFO_LOG("Get invalid subdirectory name: %s, skip detect", projectNameLog.c_str());
                continue;
            }
            projects.push_back({{deviceId, launchId}, entryPath});
        }
    }
    std::sort(projects.begin(), projects.end());
    std::vector<std::string> pathList;
    pathList.reserve(projects.size());
    for (const auto &par: projects) {
        pathList.emplace_back(par.second);
    }
    return pathList;
}

std::string GetLauncherPath()
{
    Path exePath;
    if (!GetSelfExePath(exePath)) {
        SAN_INFO_LOG("Can not find self exe path, stop detect");
        return "";
    }
    Path launcherPath = exePath.Parent() / Path("kernel-launcher");
    if (!launcherPath.Exists()) {
        SAN_INFO_LOG("Can not find kernel launcher, stop detect");
        return "";
    }
    return launcherPath.ToString();
}

bool DetectDumpProject(Command &cmd, const std::string &dumpPath)
{
    std::shared_ptr<void> defer(nullptr, [&dumpPath](std::nullptr_t&) {
        fs::remove_all(dumpPath);
    });
    auto projectPaths = GetSortedProjects(dumpPath);
    if (projectPaths.empty()) {
        return false;
    }
    auto launcherPath = GetLauncherPath();
    if (launcherPath.empty()) {
        return false;
    }

    SAN_LOG("================= Start detect for %lu kernels. ==============", projectPaths.size());
    for (const auto &path: projectPaths) {
        Path configPath{path + "/kernel_config.bin"};
        auto name = Path(path).Name();
        std::vector<std::string> execCmd{launcherPath, "-c", configPath.ToString()};
        SAN_LOG("================= Start detect for %s project. ==============", name.c_str());
        (void)cmd.Exec(execCmd);
        SAN_LOG("================= End detect for %s project. ==============", name.c_str());
    }
    return true;
}

} // namespace Sanitizer
