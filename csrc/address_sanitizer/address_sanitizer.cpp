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

#include "address_sanitizer.h"
#include "core/framework/initcheck_address_space.h"
#include "core/framework/config_manager.h"
#include "core/framework/peer_access_manager.h"

#include <vector>
#include <map>
#include <set>
#include <sstream>
#include <memory>

#include "bounds_check.h"
#include "mem_error_def.h"
#include "sanitizer_report.h"
#include "securec.h"
#include "shadow_memory.h"
#include "align_checker.h"
#include "asan_action.h"
#include "core/framework/constant.h"
#include "core/framework/record_defs.h"
#include "core/framework/file_mapping.h"
#include "core/framework/format_converter.h"
#include "core/framework/utility/cpp_future.h"
#include "core/framework/utility/path.h"
#include "core/framework/utility/ustring.h"

namespace {
Sanitizer::LogLv GetNotifyLv(const Sanitizer::MemErrorType &type)
{
    using namespace Sanitizer;
    static const std::map<MemErrorType, LogLv> ERROR_NOTIFY_LV_MAP = {
        {MemErrorType::OUT_OF_BOUNDS, LogLv::WARN},
        {MemErrorType::MISALIGNED_ACCESS, LogLv::ERROR},
        {MemErrorType::MEM_LEAK, LogLv::ERROR},
        {MemErrorType::MEM_UNUSED, LogLv::WARN},
    };
    auto iter = ERROR_NOTIFY_LV_MAP.find(type);
    if (iter != ERROR_NOTIFY_LV_MAP.end()) {
        return iter->second;
    }
    return LogLv::ERROR;
}
}

namespace Sanitizer {

void SetBasicMemInfo(MemOpRecord &record, const SanEvent &event)
{
    record.backtrace = nullptr;
    record.serialNo = event.serialNo;
    record.type = FormatConverter::AccessTypeToMemOpType(event.eventInfo.memInfo.opType);
    record.coreId = event.loc.coreId;
    record.moduleId = -1;
    // 在kernelRecord转换成sanevent的过程中，srcAddr和dstAddr相等且srcSpace和dstSpace相等
    record.srcSpace = record.dstSpace = FormatConverter::MemTypeToAddrSpace(event.eventInfo.memInfo.memType);
    record.lineNo = event.loc.lineNo;
    record.blockType = event.loc.blockType;
    record.pc = event.loc.pc;
    // 从 SanEvent 转换来的 MemOpRecord 都是 kernel 侧的记录
    record.side = MemOpSide::KERNEL;
    record.recordType = event.recordType;
}

inline bool IsContinuousAddr(const MemOpRecord &lhs, const MemOpRecord &rhs)
{
    return (lhs.dstAddr + lhs.memSize == rhs.dstAddr) && (
            lhs.type != MemOpType::MEMCPY_BLOCKS ||
            lhs.srcAddr + lhs.memSize == rhs.srcAddr);
}

inline bool IsSameOp(const MemOpRecord &lhs, const MemOpRecord &rhs)
{
    return (lhs.type == rhs.type) && (lhs.dstSpace == rhs.dstSpace) && (
            lhs.type != MemOpType::MEMCPY_BLOCKS ||
            lhs.srcSpace == rhs.srcSpace);
}

class MemRecordSink {
public:
    explicit MemRecordSink(std::vector<MemOpRecord> &records) : records_(records) {}
    void emplace_back(const MemOpRecord &record) {
        if (!records_.empty() && IsSameOp(records_.back(), record) &&
            IsContinuousAddr(records_.back(), record)) {
            records_.back().memSize += record.memSize;
        } else {
            records_.emplace_back(record);
        }
    }
private:
    std::vector<MemOpRecord> &records_;
};

template <typename Records>
void SimtEntryToSingle(Records &records, const SanEvent &event, MemType memType) {
    MemOpRecord record{};
    record.ignoreIllegalCheck = true;
    record.isSimt = true;
    record.serialNo = event.serialNo;
    record.coreId = event.loc.coreId;
    record.blockType = event.loc.blockType;
    record.moduleId = -1;
    record.side = MemOpSide::KERNEL;
    record.dstSpace = memType == MemType::GM ? AddressSpace::GM : AddressSpace::UB;
    const auto &varInfo = event.eventInfo.dynamicOpInfo;
    const auto smRecords = reinterpret_cast<const ShadowMemoryRecord *>(varInfo.buffer);
    for (size_t i = 0; i < varInfo.count; ++i) {
        record.lineNo = smRecords[i].location.lineNo;
        record.pc = smRecords[i].location.pc;
        record.dstAddr = smRecords[i].addr;
        record.memSize = smRecords[i].size;
        record.mainScalarPc = smRecords[i].threadLoc.mainScalarPc;
        record.type = FormatConverter::AccessTypeToMemOpType(smRecords[i].accessType);
        records.emplace_back(record);
    }
}

template <typename Records>
void ProcessAndStoreMemOp(MemOpRecord &record, Records &records)
{
    if (record.type == MemOpType::MEMCPY_BLOCKS) {
        record.srcAddr = record.dstAddr;
    }
    records.emplace_back(record);
}

// MemOpInfo转为MemOpRecord，单次repeat是单条记录
template <typename Records>
void ConvertSingleRecordRepeats(const SanEvent &event, MemOpRecord &record, Records &records)
{
    MemOpInfo memInfo = event.eventInfo.memInfo;
    record.memSize = memInfo.blockStride == 1U ? memInfo.blockSize * memInfo.blockNum : memInfo.blockSize;
    uint64_t repeatStrideSize = memInfo.repeatStride * memInfo.blockSize;
    if (memInfo.repeatStride == 0) {
        record.dstAddr = memInfo.addr;
        ProcessAndStoreMemOp(record, records);
        return;
    }

    if (repeatStrideSize <= record.memSize) {
        // repeatStride小于合并后的单条repeat记录长度，则全部合为1条记录
        record.memSize = repeatStrideSize * (memInfo.repeatTimes - 1) + record.memSize;
        record.dstAddr = memInfo.addr;
        ProcessAndStoreMemOp(record, records);
        return;
    }

    if (memInfo.repeatTimes > 0x7FFF) {
        SAN_WARN_LOG("the repeat times exceed the maximum 0x7FFF, event serialNo: %lu", event.serialNo);
        memInfo.repeatTimes = 0x7FFF;
    }

    for (uint64_t repeatIdx = 0; repeatIdx < memInfo.repeatTimes; ++repeatIdx) {
        record.dstAddr = memInfo.addr + repeatIdx * repeatStrideSize;
        ProcessAndStoreMemOp(record, records);
    }
}

// MemOpInfo转为MemOpRecord，单次repeat是多条有间隔的记录
template <typename Records>
void ConvertMutiRecordRepeats(const SanEvent &event, MemOpRecord &record, Records &records)
{
    MemOpInfo memInfo = event.eventInfo.memInfo;
    if (memInfo.repeatStride == 0) {
        for (uint64_t blockIdx = 0; blockIdx < memInfo.blockNum; ++blockIdx) {
            record.dstAddr = memInfo.addr;
            record.memSize = memInfo.blockSize;
            ProcessAndStoreMemOp(record, records);
        }
    } else if (memInfo.repeatStride == 1 && memInfo.repeatTimes >= memInfo.blockStride) {
        record.dstAddr = memInfo.addr;
        record.memSize = (memInfo.blockNum - 1 + memInfo.repeatTimes) * memInfo.blockSize;
        ProcessAndStoreMemOp(record, records);
    } else if (memInfo.repeatStride == 1 && memInfo.repeatTimes < memInfo.blockStride) {
        for (uint64_t blockIdx = 0; blockIdx < memInfo.blockNum; ++blockIdx) {
            record.dstAddr = memInfo.addr + blockIdx * memInfo.blockSize * memInfo.blockStride;
            record.memSize = memInfo.repeatTimes * memInfo.blockSize;
            ProcessAndStoreMemOp(record, records);
        }
    } else if (memInfo.repeatStride == memInfo.blockStride) {
        uint64_t recortCnt = std::max(memInfo.blockNum, memInfo.repeatTimes);
        for (uint64_t blockIdx = 0; blockIdx < recortCnt; ++blockIdx) {
            record.dstAddr = memInfo.addr + blockIdx * memInfo.blockSize * memInfo.blockStride;
            record.memSize = memInfo.blockSize;
            ProcessAndStoreMemOp(record, records);
        }
    } else {
        if (memInfo.repeatTimes > 0x7FFF) {
            SAN_WARN_LOG("the repeat times exceed the maximum 0x7FFF, event serialNo: %lu", event.serialNo);
            memInfo.repeatTimes = 0x7FFF;
        }
        for (uint64_t repeatIdx = 0; repeatIdx < memInfo.repeatTimes; ++repeatIdx) {
            uint64_t repeatAddr = memInfo.addr + repeatIdx * memInfo.blockSize * memInfo.repeatStride;
            for (uint64_t blockIdx = 0; blockIdx < memInfo.blockNum; ++blockIdx) {
                record.dstAddr = repeatAddr + blockIdx * memInfo.blockStride * memInfo.blockSize;
                record.memSize = memInfo.blockSize;
                ProcessAndStoreMemOp(record, records);
            }
        }
    }
}

template <typename Records>
void ConvertMemEventRecords(const SanEvent &event, Records &records)
{
    auto& memInfo = event.eventInfo.memInfo;
    if (memInfo.repeatTimes == 0) {
        return;
    }
    MemOpRecord record{};
    SetBasicMemInfo(record, event);
    // 原内存检测解析时是按repeattimes遍历读->写->读->写；
    // 而解析成SanEvent再解析成MemOpRecords后会变成 读读读...->写写写....此处逻辑发生变动
    if (memInfo.blockStride <= 1) {
        ConvertSingleRecordRepeats(event, record, records);
    } else {
        ConvertMutiRecordRepeats(event, record, records);
    }
}

template <typename Records>
void ConvertEventRecords(const SanEvent &event, Records &records)
{
    if (event.type == EventType::MEM_EVENT) {
        ConvertMemEventRecords(event, records);
    } else if (event.type == EventType::DYNAMIC_MEM_EVENT &&
        event.eventInfo.dynamicOpInfo.dynamicType == RecordType::SIMT_ENTRY) {
        SimtEntryToSingle(records, event, event.eventInfo.dynamicOpInfo.memType);
    }
}

void AddressSanitizer::ConvertSanEventToMemOpRecords(const SanEvent &event,
    std::vector<MemOpRecord> &records)
{
    if (event.type == EventType::MEM_EVENT) {
        ConvertMemEvent(event, records);
    } else if (event.type == EventType::DYNAMIC_MEM_EVENT) {
        ConvertDynamicMemEvent(event, records);
    }
}

void AddressSanitizer::ConvertMemEvent(const SanEvent &event, std::vector<MemOpRecord> &records)
{
    ConvertMemEventRecords(event, records);
}

void AddressSanitizer::ConvertDynamicMemEvent(const SanEvent &event, std::vector<MemOpRecord> &records)
{
    auto& dynamicMemInfo = event.eventInfo.dynamicOpInfo;
    if (dynamicMemInfo.dynamicType == RecordType::SIMT_ENTRY) {
        SimtEntryToSingle(records, event, dynamicMemInfo.memType);
    }
}

void MergeRecords(std::vector<MemOpRecord> &records)
{
    if (records.empty()) {
        return;
    }
    size_t last = 0;
    for (size_t i = 1; i < records.size(); i++) {
        if (IsSameOp(records[last], records[i]) && IsContinuousAddr(records[last], records[i])) {
            records[last].memSize += records[i].memSize;
        } else {
            ++last;
            records[last] = std::move(records[i]);
        }
    }
    records.resize(last + 1);
}

AddressSanitizer::AddressSanitizer()
    : shadowMemory_{MakeUnique<ShadowMemory>()},
      msgFunc_{&AddressSanitizer::DefaultMsgFunc},
      config_{}, boundsCheckScope_{BoundsCheckScope::RUNTIME}, historyBoundsCheckScope_{BoundsCheckScope::RUNTIME} { }

AddressSanitizer::~AddressSanitizer() {
    // manager 不拥有本对象，销毁前先撤销登记。
    if (pid_ >= 0) {
        PeerAccessManager::Instance().UnregisterDevice(this);
    }
}

// AddressSanitizer的具体实现
bool AddressSanitizer::SetDeviceInfo(DeviceInfoSummary const &deviceInfo, Config const &config)
{
    if (pid_ < 0) {
        pid_ = RuntimeContext::Instance().pid_;
    }
    // 初始化会更新内存范围表，需与其他设备的远端范围查询互斥
    std::unique_lock<std::recursive_mutex> peerLock;
    if (pid_ >= 0) {
        peerLock = std::unique_lock<std::recursive_mutex>(PeerAccessManager::Instance().Mutex());
        // 同一设备重复上报摘要时保留映射；切换设备时撤销原设备登记
        if (mappingDeviceId_ != deviceInfo.deviceId) {
            PeerAccessManager::Instance().UnregisterDevice(this);
        }
    }
    mappingDeviceId_ = deviceInfo.deviceId;
    config_ = config;
    initCheckDisabled_.store(false);
    // init shadow memory by chipType
    auto it = CHIP_INFO_MAP.find(deviceInfo.device);
    if (it == CHIP_INFO_MAP.end()) {
        SAN_WARN_LOG("The soc type %u is invalid ", static_cast<uint32_t>(deviceInfo.device));
        if (pid_ >= 0) {
            PeerAccessManager::Instance().UnregisterDevice(this);
        }
        return false;
    }

    AlignChecker::Instance().SetDeviceType(deviceInfo.device);
    deviceType_ = deviceInfo.device;
    ChipInfo chipInfo = it->second;
    const uint32_t ssbufSize = IsAscend95(deviceInfo.device) ? static_cast<uint32_t>(SSBUF_SIZE) : 0U;
    boundsCheckRuntime_.Init(chipInfo, ssbufSize);
    boundsCheckDfx_.Init(chipInfo, ssbufSize);
    bool ready = shadowMemory_->Init(deviceInfo.device, chipInfo);
    if (ready && pid_ >= 0 && deviceInfo.deviceId >= 0) {
        PeerAccessManager::Instance().RegisterDevice(
            pid_, deviceInfo.deviceId, this, &boundsCheckRuntime_, &boundsCheckDfx_);
    } else if (pid_ >= 0) {
        PeerAccessManager::Instance().UnregisterDevice(this);
    }
    return ready;
}

bool AddressSanitizer::CheckExistingGmRange(uint64_t addr, uint64_t size, AccessType accessType) const {
    const BoundsCheck &bounds = boundsCheckScope_ == BoundsCheckScope::DFX ? boundsCheckDfx_ : boundsCheckRuntime_;
    return !bounds.Check(AddressSpace::GM, addr, size, accessType).isError;
}

bool AddressSanitizer::ContainsGmRange(uint64_t addr, uint64_t size) const {
    return boundsCheckRuntime_.Contains(AddressSpace::GM, addr, size);
}

bool AddressSanitizer::SetKernelInfo(KernelSummary const &kernelInfo)
{
    initCheckDisabled_.store(false);
    replayedRecords_.clear();
    replayedEventCount_ = 0;
    // 上一 kernel 可能没有 KERNEL_FINISH 就切换到新上下文（Checker::SetKernelInfo 允许），
    // 与 PRIVATE 一样在切换点清理跨 kernel 状态，避免旧 kernel 的 GM 归属泄漏到新 kernel 的首次写入。
    if (config_.memCheck && config_.outOfBoundCheck &&
        shadowMemory_ != nullptr && shadowMemory_->IsReady()) {
        shadowMemory_->ReleaseGmOwnership();
    }
    // PRIVATE 在块内流式检测（即使同时回放其它空间），首个 block 到来前清除上次 kernel 的状态。
    if (StreamsPrivateMemory() && shadowMemory_->IsReady()) {
        shadowMemory_->ResetPrivateMemory();
    }
    // 按 kernel 应用 UB 边界（SIMT 收窄到 Data Cache 起点，0 表示沿用芯片 UB 容量）
    boundsCheckRuntime_.SetUbBound(kernelInfo.ubBound);
    boundsCheckDfx_.SetUbBound(kernelInfo.ubBound);
    pipelineReplayer_.Init(kernelInfo.kernelType, deviceType_, kernelInfo.blockDim);
    pipelineReplayer_.RegisterCallback([this](ReplayerCallbackType type, const SanEvent &event) {
        if (type == ReplayerCallbackType::MEMORY_EVENT) {
            if (IsInitCheckEnabled()) {
                ++replayedEventCount_;
                MemRecordSink sink(replayedRecords_);
                ConvertEventRecords(event, sink);
            }
        }
    });
    return false;
}

void AddressSanitizer::AlertGMAddrOutOfBoundError(MemOpRecord memoryRecord)
{
    ErrorMsg errorMsg; // 当前host侧无获取pc和调用栈能力，暂时不填充LocInfo

    errorMsg.type = MemErrorType::GM_ADDR_OUT_OF_BOUND;
    errorMsg.auxData.badAddr.addr = memoryRecord.gmAddrOutOfBoundsRecord.outAddr;
    errorMsg.auxData.nBadBytes = memoryRecord.gmAddrOutOfBoundsRecord.outSize;
    errorMsg.auxData.baseAddr.addr = memoryRecord.gmAddrOutOfBoundsRecord.userAddr;
    errorMsg.auxData.baseSize = memoryRecord.gmAddrOutOfBoundsRecord.userSize;
    errorMsg.auxData.serialNo = memoryRecord.serialNo;

    msgFunc_(LogLv::ERROR, [&errorMsg](void) {
        std::stringstream ss;
        ss << ReducedErrorMsg{errorMsg, {}, {}, {}} << std::endl;
        return DetectionInfo{ToolType::MEMCHECK, ss.str()};
    });
}

bool AddressSanitizer::CheckRecordBeforeProcess(const SanitizerRecord &record) {
    if (shadowMemory_ == nullptr || !shadowMemory_->IsReady()) {
        SAN_WARN_LOG("Shadow memory has NOT been initialized. Device type is missing or unsupported");
        return false;
    }

    if (record.version == RecordVersion::MEMORY_RECORD) {
        // Host 记录可能修改 GM 范围或切换查询表，需与远端查询互斥
        std::unique_lock<std::recursive_mutex> peerLock;
        if (pid_ >= 0) {
            peerLock = std::unique_lock<std::recursive_mutex>(PeerAccessManager::Instance().Mutex());
        }
        if (record.payload.memoryRecord.type == MemOpType::GM_ADDR_OUT_OF_BOUND) {
            AlertGMAddrOutOfBoundError(record.payload.memoryRecord);
            return false;
        }

        const auto &memory = record.payload.memoryRecord;
        if (pid_ >= 0 && (memory.infoSrc == MemInfoSrc::ACL || memory.infoSrc == MemInfoSrc::RT) &&
            (memory.type == MemOpType::MALLOC || memory.type == MemOpType::FREE)) {
            PeerAccessManager::Instance().RevokeMappingsOfAllocation(pid_, mappingDeviceId_, memory.dstAddr);
        }
        this->BeforeScopeSwitch(record.payload.memoryRecord);
        this->DoMemOpRecord(record.payload.memoryRecord, false);
        this->AfterScopeSwitch(record.payload.memoryRecord);
        return false;
    }

    if (record.version == RecordVersion::KERNEL_RECORD) {
        if (record.payload.kernelRecord.recordType == RecordType::BLOCK_FINISH) {
            // 回放共享空间时 chip 状态在每个 block 结束即失效；PRIVATE 若走块内流式，
            // 必须先处理 BLOCK_FINISH 刷出的尾部事件，重置延后到 DoEvents。
            if (!IsInitCheckEnabled() || NeedsInitcheckReplay()) {
                shadowMemory_->ResetChipMemory();
            }
            if (!IsInitCheckEnabled() || !StreamsPrivateMemory()) {
                shadowMemory_->ResetPrivateMemory();
            }
            return true;
        }
        bool atomicEnabled;
        if (FormatConverter::GetAtomicFlag(record.payload.kernelRecord, atomicEnabled)) {
            shadowMemory_->SetAtomic(atomicEnabled);
            return false;
        }
    }
    return true;
}

void AddressSanitizer::ReportErrorMsg()
{
    auto const &errorList = this->errorBuffer_.GetBuffer();

    // LOAD_L1_2D 按整 512B 数据分形读，当源地址包含未按 cube 粒度对齐产生的 padding 行、
    // 以及前序装载指令 burst 间的 dstGap 空洞时，会产生未初始化告警，经决策需要屏蔽
    static const std::set<RecordType> uninitCheckSkipInstrs = {
        RecordType::LOAD_L1_2D,
    };

    // build pc stack map cache
    std::set<uint64_t> pcOffsets;
    for (ReducedErrorMsg const &error : errorList) {
        pcOffsets.insert(error.errorMsg.auxData.pc);
    }
    CallStack::Instance().CachePcOffsets(RuntimeContext::Instance().kernelSummary_.kernelName, pcOffsets);

    const bool initCheckDisabled = initCheckDisabled_.load();
    for (ReducedErrorMsg const &error : errorList) {
        // 仅屏蔽“未初始化读”告警，其它类型（越界/对齐等）照常上报；
        // initcheck 因记录不完整被关闭时，过滤已残留的未初始化告警。
        if (error.errorMsg.type == MemErrorType::UNINITIALIZED_READ &&
            (initCheckDisabled ||
             (config_.initCheck && uninitCheckSkipInstrs.count(error.errorMsg.auxData.recordType) != 0))) {
            continue;
        }
        msgFunc_(GetNotifyLv(error.errorMsg.type), [&error](void) {
            std::stringstream ss;
            ss << error << std::endl;
            return DetectionInfo{ToolType::MEMCHECK, ss.str()};
        });
    }
}

bool AddressSanitizer::SwitchToScope(BoundsCheckScope scope)
{
    if (scope == boundsCheckScope_) {
        return false;
    }
    boundsCheckScope_ = scope;
    return true;
}

ErrorMsgList AddressSanitizer::ScopeDoAction(AsanAction& action)
{
    const Config config = GetEffectiveConfig();
    switch (boundsCheckScope_) {
        case AddressSanitizer::BoundsCheckScope::DFX:
            return action.doAction(*shadowMemory_, boundsCheckDfx_, config, false);
        case AddressSanitizer::BoundsCheckScope::BYPASS: {
            // bypass第一次处理时先忽略shadowMemory，保证boundsCheck free时能获取到size，以防漏报；
            ErrorMsgList dfxError = action.doAction(*shadowMemory_, boundsCheckDfx_, config, true);
            ErrorMsgList rtError = action.doAction(*shadowMemory_, boundsCheckRuntime_, config, false);
            dfxError.reserve(dfxError.size() + rtError.size());
            dfxError.insert(dfxError.end(), rtError.begin(), rtError.end());
            return dfxError;
        }
        default:
            return action.doAction(*shadowMemory_, boundsCheckRuntime_, config, false);
    }
}

AddressSanitizer::BoundsCheckScope AddressSanitizer::MemInfoToScope(MemInfoSrc infoSrc)
{
    switch (infoSrc) {
        case MemInfoSrc::EXTRA:
        case MemInfoSrc::MANUAL:
            return BoundsCheckScope::DFX;
        case MemInfoSrc::BYPASS:
            return BoundsCheckScope::BYPASS;
        default:
            return BoundsCheckScope::RUNTIME;
    }
}

std::string AddressSanitizer::ScopeToString(BoundsCheckScope scope)
{
    switch (scope) {
        case AddressSanitizer::BoundsCheckScope::DFX: return "DFX";
        case AddressSanitizer::BoundsCheckScope::BYPASS: return "BYPASS";
        default: return "RT";
    }
}

void AddressSanitizer::UpdateHeapInfo(MemOpRecord const &record)
{
    if (record.infoSrc != MemInfoSrc::MSTX_HEAP) {
        return;
    }
    if (record.type == MemOpType::MALLOC) {
        mstxHeapCacheMap_[record.dstAddr]++;
    }
    if (record.type == MemOpType::FREE) {
        auto it = mstxHeapCacheMap_.find(record.dstAddr);
        if (it != mstxHeapCacheMap_.cend()) {
            if (it->second <= 1U) {
                mstxHeapCacheMap_.erase(it);
            } else {
                it->second--;
            }
        }
    }
}

void AddressSanitizer::BeforeScopeSwitch(MemOpRecord const &record)
{
    // 根据信息来源切换到对应的上下文
    auto infoSrc = record.infoSrc;
    historyBoundsCheckScope_ = boundsCheckScope_;
    UpdateHeapInfo(record);
    auto scope = MemInfoToScope(infoSrc);
    if (this->SwitchToScope(scope)) {
        SAN_INFO_LOG("Bounds check before switches to scope %s, serialNo:%lu, memInfoSrc:%s",
            ScopeToString(scope).c_str(), record.serialNo, MemInfoSrcToString(record.infoSrc).c_str());
    }
}

void AddressSanitizer::AfterScopeSwitch(MemOpRecord const &record)
{
    // 如果heap没有被unregister，并且当前信息来说是extra，则以RUNTIME的scope为准；
    if (record.infoSrc == MemInfoSrc::EXTRA && !mstxHeapCacheMap_.empty()) {
        if (this->SwitchToScope(BoundsCheckScope::RUNTIME)) {
            SAN_INFO_LOG("Bounds check after switches to scope RT, serialNo:%lu, memInfoSrc:%s",
                         record.serialNo, MemInfoSrcToString(record.infoSrc).c_str());
        }
    }

    // 处理完 DFX 的内存释放信息后，需要退化到 RUNTIME 上下文
    if ((record.infoSrc == MemInfoSrc::EXTRA || record.infoSrc == MemInfoSrc::MANUAL) &&
        record.type == MemOpType::FREE) {
        if (this->SwitchToScope(BoundsCheckScope::RUNTIME)) {
            SAN_INFO_LOG("Bounds check after scope decays to RT after free");
        }
    }
    if (record.infoSrc == MemInfoSrc::BYPASS) {
        if (this->SwitchToScope(historyBoundsCheckScope_)) {
            SAN_INFO_LOG("Bounds check after switches to scope %s, serialNo:%lu, memInfoSrc:%s",
                ScopeToString(historyBoundsCheckScope_).c_str(), record.serialNo,
                MemInfoSrcToString(record.infoSrc).c_str());
        }
    }
}

size_t AddressSanitizer::GetRecordsNum(EventRange events) const
{
    size_t numRecords = 0;
    for (auto& event : events) {
        if (event.type == EventType::MEM_EVENT) {
            const auto &memInfo = event.eventInfo.memInfo;
            if (memInfo.repeatTimes > 0x7FFF) {
                continue;
            }
            if (memInfo.blockStride <= 1) {
                numRecords += memInfo.repeatTimes;
            } else {
                numRecords += memInfo.repeatTimes * memInfo.blockNum;
            }
        } else if (event.type == EventType::DYNAMIC_MEM_EVENT) {
            const auto &varInfo = event.eventInfo.dynamicOpInfo;
            if (varInfo.dynamicType == RecordType::SIMT_ENTRY) {
                numRecords += varInfo.count;
            }
        }
    }
    return numRecords;
}

void AddressSanitizer::SetPermission(MemRegionPermissionDesc const &desc)
{
    // 仅权限更新需要与远端查询互斥，普通 kernel 访问检查不持有进程级锁
    std::unique_lock<std::recursive_mutex> peerLock;
    if (pid_ >= 0) {
        peerLock = std::unique_lock<std::recursive_mutex>(PeerAccessManager::Instance().Mutex());
    }
    if (boundsCheckScope_ == BoundsCheckScope::RUNTIME || boundsCheckScope_ == BoundsCheckScope::BYPASS) {
        boundsCheckRuntime_.SetPermission(AddressSpace::GM, desc.addr, desc.size, desc.flags);
    }
    if (boundsCheckScope_ == BoundsCheckScope::DFX || boundsCheckScope_ == BoundsCheckScope::BYPASS) {
        boundsCheckDfx_.SetPermission(AddressSpace::GM, desc.addr, desc.size, desc.flags);
    }
}

void AddressSanitizer::ConvertEventsToRecords(EventRange events, std::vector<MemOpRecord> &records) {
    size_t numRecords = GetRecordsNum(events);
    records.reserve(numRecords);
    if (IsInitCheckEnabled()) {
        // Preserve append-and-merge behavior for an existing prefix.
        MergeRecords(records);
        MemRecordSink sink(records);
        for (const auto &event : events) {
            ConvertEventRecords(event, sink);
        }
    } else {
        for (const auto &event : events) {
            ConvertSanEventToMemOpRecords(event, records);
        }
        MergeRecords(records);
    }
}

void AddressSanitizer::ReportAfterKernelFinish() {
    this->ReportErrorMsg();
    AlignChecker::Instance().Notify();
    this->errorBuffer_.Clear();
    // GM 的跨核归属只在单个 kernel 内有意义：kernel 结束后归还，避免下一个 kernel 复用同一段 GM 时
    // 把合法的跨核写误判为踩踏（多 stream 真并发写同一段 GM 由 racecheck 负责）。
    if (config_.memCheck && config_.outOfBoundCheck &&
        shadowMemory_ != nullptr && shadowMemory_->IsReady()) {
        shadowMemory_->ReleaseGmOwnership();
    }
}

void AddressSanitizer::CheckNonDefaultReg(const SanEvent &event) {
    if (event.type == EventType::MEM_EVENT && event.eventInfo.memInfo.instrName != InstrName::NONE &&
        (event.eventInfo.memInfo.vectorMask.mask0 != ~0ULL || event.eventInfo.memInfo.vectorMask.mask1 != ~0ULL)) {
        ErrorMsg errorMsg;
        errorMsg.type = MemErrorType::NON_DEFAULT_REG;
        errorMsg.auxData.vectorMask.mask0 = event.eventInfo.memInfo.vectorMask.mask0;
        errorMsg.auxData.vectorMask.mask1 = event.eventInfo.memInfo.vectorMask.mask1;
        errorMsg.auxData.maskMode = event.eventInfo.memInfo.maskMode;
        errorMsg.auxData.serialNo = event.serialNo;
        errorMsg.auxData.pc = event.loc.pc;
        errorMsg.auxData.instrName = event.eventInfo.memInfo.instrName;

        msgFunc_(LogLv::INFO, [&errorMsg](void) {
            std::stringstream ss;
            ss << ReducedErrorMsg{errorMsg, {}, {}, {}} << std::endl;
            return DetectionInfo{ToolType::MEMCHECK, ss.str()};
        });
    }
}

void AddressSanitizer::Do(const SanitizerRecord &record, const std::vector<SanEvent> &events) {
    DoEvents(record, EventRange(events));
}

bool AddressSanitizer::IsInitCheckEnabled() const {
    return config_.initCheck && !initCheckDisabled_.load();
}

Config AddressSanitizer::GetEffectiveConfig() const {
    Config config = config_;
    if (initCheckDisabled_.load()) {
        config.initCheck = false;
    }
    return config;
}

void AddressSanitizer::DisableInitCheck() {
    initCheckDisabled_.store(true);
}

bool AddressSanitizer::NeedsInitcheckReplay() const {
    // scalar PRIVATE 访问已有块内程序序；选中其他地址空间时仍需同步回放。
    const Config config = GetEffectiveConfig();
    if (!config.initCheck) {
        return false;
    }
    const uint32_t mask = ConfigManager::Instance().GetInitcheckAddressSpaceMask();
    return (mask & ~InitcheckAddressSpaceBit(AddressSpace::PRIVATE)) != 0U;
}

bool AddressSanitizer::StreamsPrivateMemory() const {
    // PRIVATE 为核内私有数据，块内即有程序序，不需要跟随共享空间同步回放。
    const Config config = GetEffectiveConfig();
    if (!config.initCheck) {
        return false;
    }
    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(config,
        ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckFilterScope::ADDRESS_SANITIZER_EVENTS);
    return IsInitcheckAddressSpaceEnabled(mask, AddressSpace::PRIVATE);
}

void AddressSanitizer::DoEvents(const SanitizerRecord &record, EventRange events) {
    if (record.version == RecordVersion::REGION_PERMISSION) {
        return SetPermission(record.payload.permissionDesc);
    }

    const Config effectiveConfig = GetEffectiveConfig();
    const bool replay = NeedsInitcheckReplay();
    const bool streamPrivate = StreamsPrivateMemory();
    // PRIVATE 即使在回放模式下也按块流式处理，尾部事件处理完后再清理块内状态。
    const bool streamingBlockFinish = streamPrivate &&
        record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::BLOCK_FINISH;
    if (events.empty()) {
        if (streamingBlockFinish) {
            // 即使当前 block 无事件，也不能让初始化状态泄漏到下一 block。
            shadowMemory_->ResetChipMemory();
            shadowMemory_->ResetPrivateMemory();
        }
        return;
    }

    if (IsMstxRecordWithTensor(record)) {
        std::vector<MemOpRecord> records;
        ConvertEventsToRecords(events, records);
        DoWithLocalTensor(record.payload.kernelRecord.payload.mstxRecord, records);
        if (record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH) {
            ReportAfterKernelFinish();
        }
        return;
    }

    for (const auto &event : events) {
        // 同一条指令会被拆成多个event（读和写），特殊情况下还会被拆成多条记录（vgather）
        // 但是“非默认寄存器值”对一条指令只需要检测一次，因此用serialNo过滤重复值
        if (config_.traceNonDefaultSprReg && event.serialNo != preSerialNo_) {
            CheckNonDefaultReg(event);
        }
        preSerialNo_ = event.serialNo;
    }

    // 共享空间初始化检测需按同步关系回放；PRIVATE 为核内私有数据，块内即有程序序，始终流式处理。
    if (replay) {
        const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(
            effectiveConfig, ConfigManager::Instance().GetInitcheckAddressSpaceMask(),
            InitcheckFilterScope::ADDRESS_SANITIZER_EVENTS);
        if (streamPrivate) {
            // 按记录块隔离 PRIVATE 记录，避免与跨指令的相邻记录合并后报告错误的源码位置。
            streamedPrivateRecords_.clear();
        }
        // 复用当前记录块的合并缓冲；PRIVATE 记录不进入回放。
        MemRecordSink privateSink(streamedPrivateRecords_);
        // 回放结束前预留转换结果容量，避免逐条追加导致大缓冲区反复扩容。
        for (const auto &event : events) {
            // 多工具共享解析结果时，仅在当前 initcheck 消费者中选择地址空间。
            if (!ShouldCollectInitcheckEvent(mask, event)) {
                continue;
            }
            if (streamPrivate && event.type == EventType::MEM_EVENT &&
                FormatConverter::MemTypeToAddrSpace(event.eventInfo.memInfo.memType) == AddressSpace::PRIVATE) {
                ConvertEventRecords(event, privateSink);
                continue;
            }
            if (event.type == EventType::SANITIZER_CONTROL_EVENT &&
                event.eventInfo.sanitizerControlInfo.type == SanitizerControlType::KERNEL_FINISH) {
                replayedRecords_.reserve(pipelineReplayer_.GetMemEventCount());
            }
            pipelineReplayer_.Do(event);
        }
        // 原地检测 PRIVATE，不等待整 kernel 回放。
        for (MemOpRecord const &r : streamedPrivateRecords_) {
            this->DoMemOpRecord(r, true);
        }
        streamedPrivateRecords_.clear();
        if (pipelineReplayer_.IsFinished()) {
            for (MemOpRecord const &r : replayedRecords_) {
                this->DoMemOpRecord(r, true);
            }
            ReportAfterKernelFinish();
        }
        if (streamingBlockFinish) {
            shadowMemory_->ResetChipMemory();
            shadowMemory_->ResetPrivateMemory();
        }
        return;
    }

    // 仅复用当前批次的转换缓冲区，不累计整 kernel 的内存访问记录。
    replayedRecords_.clear();
    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(effectiveConfig,
        ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckFilterScope::ADDRESS_SANITIZER_EVENTS);
    if (mask == INITCHECK_ALL_ADDRESS_SPACES) {
        ConvertEventsToRecords(events, replayedRecords_);
    } else {
        // 仅过滤当前消费者的输入，不修改其他工具所需的事件；未选中事件也不参与容量预估。
        MemRecordSink sink(replayedRecords_);
        for (const auto &event : events) {
            if (ShouldCollectInitcheckEvent(mask, event)) {
                ConvertEventRecords(event, sink);
            }
        }
    }
    for (MemOpRecord const &r : replayedRecords_) {
        this->DoMemOpRecord(r, true);
    }

    if (streamingBlockFinish) {
        // 尾部事件检测完成后再清理状态，避免将同一 block 的先前写入误判为未初始化。
        shadowMemory_->ResetChipMemory();
        shadowMemory_->ResetPrivateMemory();
    }

    if (record.version == RecordVersion::KERNEL_RECORD &&
        record.payload.kernelRecord.recordType == RecordType::KERNEL_FINISH) {
        ReportAfterKernelFinish();
    }
}

inline void AddLocalTensorBound(BoundsCheck &boundsCheck, MstxTensorDesc const &tensor)
{
    if (tensor.space == AddressSpace::GM) {
        return;
    }
    boundsCheck.Add(tensor.space, tensor.addr, tensor.size * tensor.dataBits / BITS_EACH_BYTE,
                    Bounds::DEFAULT_PERMISSION);
}

void AddressSanitizer::DoWithLocalTensor(const MstxRecord &record, const std::vector<MemOpRecord> &records)
{
    BoundsCheck boundsCheckR(true); // 用于检查读 tensor 越界
    BoundsCheck boundsCheckW(true); // 用于检查写 tensor 越界

    if (record.interfaceType == InterfaceType::MSTX_VEC_UNARY_OP) {
        AddLocalTensorBound(boundsCheckR, record.interface.mstxVecUnaryDesc.src);
        AddLocalTensorBound(boundsCheckW, record.interface.mstxVecUnaryDesc.dst);
    } else if (record.interfaceType == InterfaceType::MSTX_VEC_BINARY_OP) {
        AddLocalTensorBound(boundsCheckR, record.interface.mstxVecBinaryDesc.src0);
        AddLocalTensorBound(boundsCheckR, record.interface.mstxVecBinaryDesc.src1);
        AddLocalTensorBound(boundsCheckW, record.interface.mstxVecBinaryDesc.dst);
    } else if (record.interfaceType == InterfaceType::MSTX_DATA_COPY) {
        AddLocalTensorBound(boundsCheckR, record.interface.mstxDataCopyDesc.src);
        AddLocalTensorBound(boundsCheckW, record.interface.mstxDataCopyDesc.dst);
    } else if (record.interfaceType == InterfaceType::MSTX_DATA_COPY_PAD) {
        AddLocalTensorBound(boundsCheckR, record.interface.mstxDataCopyPadDesc.src);
        AddLocalTensorBound(boundsCheckW, record.interface.mstxDataCopyPadDesc.dst);
    } else if (record.interfaceType == InterfaceType::MSTX_DATA_COPY_PAD_V2) {
        AddLocalTensorBound(boundsCheckR, record.interface.mstxDataCopyPadV2Desc.src);
        AddLocalTensorBound(boundsCheckW, record.interface.mstxDataCopyPadV2Desc.dst);
    }

    const Config config = GetEffectiveConfig();
    for (MemOpRecord const& r : records) {
        if (r.type != MemOpType::LOAD && r.type != MemOpType::STORE) {
            SAN_WARN_LOG("Invalid MemOpType %s in local tensor address sanitizer", ToString(r.type).c_str());
            continue;
        }
        if (r.dstSpace == AddressSpace::GM) {
            // GlobalTensor 当前长度不准确，不做 tensor 越界检测
            continue;
        }

        BoundsCheck &boundsCheck = r.type == MemOpType::LOAD ? boundsCheckR : boundsCheckW;
        auto action = AsanActionFactory::CreateAsanAction(r);
        ErrorMsgList errors = action.doAction(*shadowMemory_, boundsCheck, config, true);
        for (auto const &error : errors) {
            this->errorBuffer_.Add(error);
        }
    }
}

void AddressSanitizer::ParseOnlineError(const KernelErrorRecord &record, BlockType blockType, uint64_t serialNo)
{
    if (record.kernelErrorDesc == nullptr) {
        SAN_ERROR_LOG("kernelErrorDesc is nullptr");
        return;
    }
    ErrorMsg error{};
    error.isError = true;
    error.auxData.blockType = blockType;
    error.auxData.serialNo = serialNo;
    error.auxData.side = MemOpSide::KERNEL;
    error.auxData.isSimt = true;
    error.auxData.displayThread = true;

    for (size_t errorIdx = 0; errorIdx < record.errorNum; ++errorIdx) {
        const KernelErrorDesc &kernelErrorDesc = record.kernelErrorDesc[errorIdx];
        if (kernelErrorDesc.errorType == KernelErrorType::THREAD_OVERLAP) {
            SAN_INFO_LOG("shadow memory thread(%u,%u,%u) l1StartAddr=0x%lx l2StartAddr=0x%lx l2MemStatusAddr=0x%lx(maxAddr)",
                error.auxData.threadLoc.idX, error.auxData.threadLoc.idY, error.auxData.threadLoc.idZ,
                kernelErrorDesc.l1StartAddr, kernelErrorDesc.l2StartAddr, kernelErrorDesc.l2MemStatusAddr);
            if (kernelErrorDesc.l2StartAddr >= kernelErrorDesc.l2MemStatusAddr || kernelErrorDesc.l2StartAddr < kernelErrorDesc.l1StartAddr) {
                SAN_INFO_LOG("====== invalid l2StartAddr=0x%lu", kernelErrorDesc.l2StartAddr);
            }
            if (kernelErrorDesc.l2StartAddr % 8 != 0) {
                SAN_INFO_LOG("====== unaligned l2StartAddr=0x%lu", kernelErrorDesc.l2StartAddr);
            }
        }

        if (kernelErrorDesc.errorType >= KernelErrorType::MAX) {
            SAN_ERROR_LOG("Unknown kernel error type: %u", static_cast<uint32_t>(kernelErrorDesc.errorType));
            continue;
        }

        error.auxData.lineNo = kernelErrorDesc.location.lineNo;
        std::string filePath = FileMapping::Instance().Query(kernelErrorDesc.location.fileNo).fileName;
        error.auxData.fileName = Utility::ReplaceInvalidChar(Path(filePath).Name());
        error.auxData.space = kernelErrorDesc.space;
        error.auxData.pc = kernelErrorDesc.location.pc;
        error.auxData.coreId = kernelErrorDesc.location.blockId;
        error.auxData.threadLoc = kernelErrorDesc.threadLoc;
        if (kernelErrorDesc.errorType == KernelErrorType::ILLEGAL_ADDR_READ ||
            kernelErrorDesc.errorType == KernelErrorType::ILLEGAL_ADDR_WRITE) {
            error.type = kernelErrorDesc.errorType == KernelErrorType::ILLEGAL_ADDR_READ ?
                MemErrorType::ILLEGAL_ADDR_READ :  MemErrorType::ILLEGAL_ADDR_WRITE;
            auto &errorDesc = kernelErrorDesc.payload.illegalDesc;
            error.auxData.badAddr.addr = errorDesc.addr;
            error.auxData.nBadBytes = errorDesc.illegalSize;
            this->errorBuffer_.Add(error);
        } else if (kernelErrorDesc.errorType == KernelErrorType::MISALIGNED_ACCESS) {
            error.type = MemErrorType::MISALIGNED_ACCESS;
            auto &errorDesc = kernelErrorDesc.payload.misAlignDesc;
            error.auxData.badAddr.addr = errorDesc.addr;
            error.auxData.nBadBytes = errorDesc.misAlignSize;
            this->errorBuffer_.Add(error);
        } else if (kernelErrorDesc.errorType == KernelErrorType::THREAD_OVERLAP) {
            error.type = MemErrorType::OUT_OF_BOUNDS;
            auto &errorDesc = kernelErrorDesc.payload.overLapDesc;
            error.auxData.badAddr.addr = errorDesc.addr;
            error.auxData.nBadBytes = errorDesc.overLapSize;
            error.auxData.conflictedThreadLoc = errorDesc.conflictedThreadLoc;
            this->errorBuffer_.Add(error);
        }
    }
}

void AddressSanitizer::DoMemOpRecord(MemOpRecord const &record, bool reduce)
{
    auto action = AsanActionFactory::CreateAsanAction(record);
    if (!action.IsValid()) {
        SAN_WARN_LOG("Failed to create action");
        return;
    }

    ErrorMsgList errorTypes = ScopeDoAction(action);

    for (ErrorMsg const &error : errorTypes) {
        if (reduce) {
            this->errorBuffer_.Add(error);
            continue;
        }
        msgFunc_(GetNotifyLv(error.type), [&error](void) {
            std::stringstream ss;
            ss << ReducedErrorMsg{error, {}, {}, {}} << std::endl;
            return DetectionInfo{ToolType::MEMCHECK, ss.str()};
        });
    }
}

void AddressSanitizer::RegisterNotifyFunc(const MSG_FUNC& func)
{
    msgFunc_ = func;
    AlignChecker::Instance().RegisterNotifyFunc(func);
}

void AddressSanitizer::Exit()
{
    auto notifyFuncReclaim = [this](int*) {
        if (this->msgFunc_ != nullptr) {
            AlignChecker::Instance().UnregisterNotifyFunc();
            this->msgFunc_ = nullptr;
        }
    };
    std::shared_ptr<int> notifyFuncReclaimer(nullptr, notifyFuncReclaim);
    if (!shadowMemory_) {
        SAN_INFO_LOG("ShadowMemory is not initialized yet");
        return;
    }

    if (config_.memCheck && config_.checkUnusedMemory) {
        SummaryUnusedHeapCheck();
    }

    if (config_.leakCheck) {
        SummaryLeakCheck();
    } else {
        // 未启用leak check则直接退出
        SAN_INFO_LOG("Leak check is not enabled");
    }
}

void AddressSanitizer::SummaryUnusedHeapCheck()
{
    std::stringstream ss1;
    ErrorMsgList errNoUse = shadowMemory_->CheckUnusedHeap();
    HostBacktraceCache cache;
    for (auto &error : errNoUse) {
        PrintUnusedMem(ss1, ReducedErrorMsg{std::move(error), {}, {}, {}}, &cache) << std::endl;
    }
    UnusedHeap badHeap = shadowMemory_->GetUnusedHeap();
    if ((badHeap.blockNum > 0U) && (msgFunc_ != nullptr)) {
        ss1 << "====== SUMMARY: " << badHeap.bytesNotUse << "byte(s) unused memory in " <<
            badHeap.blockNum << " allocation(s)" << std::endl << std::endl;
        msgFunc_(LogLv::WARN, [&ss1](void) {
           return DetectionInfo{ToolType::MEMCHECK, ss1.str()};
        });
    }
}

void AddressSanitizer::SummaryLeakCheck()
{
    // 检查内存泄漏情况
    auto msgs = shadowMemory_->DoLeakCheck();
    if (msgs.empty()) {
        return;
    }

    std::stringstream ss;
    ss << "====== ERROR: LeakCheck: detected memory leaks" << std::endl << std::endl;
    uint64_t lenSum = 0U;
    HostBacktraceCache cache;
    for (auto &msg : msgs) {
        lenSum += msg.auxData.nBadBytes;
        PrintMemLeak(ss, ReducedErrorMsg{std::move(msg), {}, {}, {}}, &cache) << std::endl;
    }
    ss << "====== SUMMARY: " << lenSum << " byte(s) leaked in " << msgs.size() << " allocation(s)" << std::endl;
    if (msgFunc_ != nullptr) {
        msgFunc_(GetNotifyLv(MemErrorType::MEM_LEAK), [&ss](void) {
            return DetectionInfo{ToolType::MEMCHECK, ss.str()};
        });
        msgFunc_ = nullptr;
    }
}

static std::shared_ptr<SanitizerBase> CreateAddressSanitizer()
{
    return std::make_shared<AddressSanitizer>();
}

static RegisteSanitizer g_regAddressSanitizer(ToolType::MEMCHECK, CreateAddressSanitizer);

}
