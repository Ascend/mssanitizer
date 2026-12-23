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


#include "asan_action.h"
#include "core/framework/peer_access_manager.h"
#include "core/framework/record_defs.h"
#include "core/framework/config_manager.h"
#include "core/framework/initcheck_address_space.h"
#include "core/framework/runtime_context.h"
#include "mem_error_def.h"

namespace {

using namespace Sanitizer;

template <typename Action>
ErrorMsgList ExecuteAction(const MemOpRecord &record, ShadowMemory &shadowMemory, BoundsCheck &boundsCheck,
    const Config &config, bool ignoreShadowMemory)
{
    Action action(record);
    return action.doAction(shadowMemory, boundsCheck, config, ignoreShadowMemory);
}

inline void FillErrorLocInfo(MemOpRecord const &record, ErrorMsg &msg)
{
    msg.auxData.moduleId = record.moduleId;
    msg.auxData.fileName = record.fileName;
    msg.auxData.lineNo = record.lineNo;
    msg.auxData.coreId = record.coreId;
    msg.auxData.blockType = record.blockType;
    msg.auxData.pc = record.pc;
    msg.auxData.serialNo = record.serialNo;
    msg.auxData.side = record.side;
    msg.auxData.recordType = record.recordType;
    msg.auxData.backtrace = record.backtrace == nullptr ? "" : record.backtrace;
}

// 本地 GM 完全没有范围覆盖时，检查是否为获授权的合法远端地址。
bool CheckPeerAccessAddr(const MemOpRecord &record, const BoundsCheck &boundsCheck, AccessType accessType) {
    if (record.dstSpace != AddressSpace::GM) {
        return false;
    }
    if (boundsCheck.HasOverlap(record.dstSpace, record.dstAddr, record.memSize)) {
        return false;
    }
    return PeerAccessManager::Instance().CheckRemote(boundsCheck, record.dstAddr, record.memSize, accessType);
}

void CheckAccessBounds(const MemOpRecord &record, const BoundsCheck &boundsCheck, const Config &config,
    AccessType accessType, ErrorMsgList &errorMsgs)
{
    if (!config.memCheck || record.ignoreIllegalCheck) {
        return;
    }
    ErrorMsg msg = boundsCheck.Check(record.dstSpace, record.dstAddr, record.memSize, accessType);
    if (msg.isError && !CheckPeerAccessAddr(record, boundsCheck, accessType)) {
        const auto errorType = accessType == AccessType::READ ?
            MemErrorType::ILLEGAL_ADDR_READ : MemErrorType::ILLEGAL_ADDR_WRITE;
        msg.SetType(errorType, record.dstSpace, msg.auxData.badAddr.addr);
        FillErrorLocInfo(record, msg);
        errorMsgs.emplace_back(msg);
    }
}

} // namespace [Dummy]

namespace Sanitizer {
AsanActionValue AsanActionFactory::CreateAsanAction(
    const MemOpRecord &record)
{
    switch (record.type) {
        case MemOpType::MALLOC:
            return AsanActionValue(record, ExecuteAction<AsanMalloc>);
        case MemOpType::FREE:
            return AsanActionValue(record, ExecuteAction<AsanFree>);
        case MemOpType::MEMCPY_BLOCKS:
            return AsanActionValue(record, ExecuteAction<AsanMemcpyBlocks>);
        case MemOpType::LOAD:
            return AsanActionValue(record, ExecuteAction<AsanLoad>);
        case MemOpType::STORE:
            return AsanActionValue(record, ExecuteAction<AsanStore>);
        default:
            return AsanActionValue(record, nullptr);
    }
}

ErrorMsgList AsanMalloc::doAction(ShadowMemory& shadowMemory, BoundsCheck &boundsCheck, const Config &config,
                                  bool ignoreShadowMemory)
{
    ErrorMsgList errorMsgs;
    if (record_.dstSpace != AddressSpace::GM) {
        return errorMsgs;
    }
    if (!ignoreShadowMemory && !shadowMemory.AddHeapBlock(record_)) {
        return errorMsgs;
    }
    // heap register之后的内存变为不可访问对于boundsCheck来说，是Remove的行为
    ErrorMsg errorMsg = record_.infoSrc == MemInfoSrc::MSTX_HEAP ?
        boundsCheck.Remove(record_.dstSpace, record_.dstAddr, record_.memSize) :
        boundsCheck.Add(record_.dstSpace, record_.dstAddr, record_.memSize, Bounds::DEFAULT_PERMISSION);
    if (errorMsg.isError) {
        FillErrorLocInfo(record_, errorMsg);
        return {errorMsg};
    }
    return errorMsgs;
}

ErrorMsgList AsanFree::doAction(ShadowMemory& shadowMemory, BoundsCheck &boundsCheck, const Config &config,
                                bool ignoreShadowMemory)
{
    ErrorMsgList errorMsgs;
    if (record_.dstSpace != AddressSpace::GM) {
        return errorMsgs;
    }

    uint64_t size{};
    ErrorMsg msg{};
    HeapBlock releasedBlock;
    const bool checkUnused = config.memCheck && config.checkUnusedMemory && !ignoreShadowMemory &&
        record_.infoSrc != MemInfoSrc::BYPASS;
    if (!ignoreShadowMemory) {
        msg = shadowMemory.FreeHeapBlock(record_, size, checkUnused ? &releasedBlock : nullptr);
        if (msg.isError) {
            msg.auxData.badAddr.addr = record_.dstAddr;
            FillErrorLocInfo(record_, msg);
            errorMsgs.emplace_back(msg);
        }
    } else {
        size = record_.infoSrc == MemInfoSrc::BYPASS ?
            shadowMemory.GetHeapBlockBypassSize(record_) : shadowMemory.GetHeapBlockSize(record_);
    }
    // heap unregister之后的内存变为可访问，对于boundsCheck来说，是Add的行为
    msg = record_.infoSrc == MemInfoSrc::MSTX_HEAP ?
        boundsCheck.Add(record_.dstSpace, record_.dstAddr, size, Bounds::DEFAULT_PERMISSION) :
        boundsCheck.Remove(record_.dstSpace, record_.dstAddr, size);
    if (msg.isError) {
        FillErrorLocInfo(record_, msg);
        errorMsgs.emplace_back(msg);
    }
    if (checkUnused && releasedBlock.len != 0) {
        auto unusedMsg = shadowMemory.CheckUnusedMem(releasedBlock);
        if (unusedMsg.isError) {
            unusedMsg.auxData.side = record_.side;
            errorMsgs.emplace_back(std::move(unusedMsg));
        }
    }

    if (ignoreShadowMemory) { return errorMsgs; }
    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(
        config, ConfigManager::Instance().GetInitcheckAddressSpaceMask(), InitcheckFilterScope::INITIALIZATION_CHECK);
    // 仅跳过未启用的 GM 影子状态更新；上面的堆和边界记账仍需执行，memcheck 也不能跳过。
    if (!config.memCheck && !IsInitcheckAddressSpaceEnabled(mask, AddressSpace::GM)) {
        return errorMsgs;
    }
    if (record_.infoSrc == MemInfoSrc::EXTRA) {
        shadowMemory.ClearBlockId(record_.dstAddr, size);
    } else {
        shadowMemory.MakeMemUndefined(record_.dstAddr, size);
    }

    return errorMsgs;
}

ErrorMsgList AsanMemcpyBlocks::doAction(ShadowMemory& shadowMemory, BoundsCheck &boundsCheck, const Config &config,
                                        bool ignoreShadowMemory)
{
    std::swap(record_.srcAddr, record_.dstAddr);
    std::swap(record_.srcSpace, record_.dstSpace);
    AsanLoad asanLoad(record_);
    ErrorMsgList readErrorMsgs = asanLoad.doAction(shadowMemory, boundsCheck, config, ignoreShadowMemory);
    std::swap(record_.srcAddr, record_.dstAddr);
    std::swap(record_.srcSpace, record_.dstSpace);
    AsanStore asanStore(record_);
    ErrorMsgList writeErrorMsgs = asanStore.doAction(shadowMemory, boundsCheck, config, ignoreShadowMemory);
    readErrorMsgs.insert(readErrorMsgs.end(), writeErrorMsgs.cbegin(), writeErrorMsgs.cend());
    return readErrorMsgs;
}

ErrorMsgList AsanLoad::doAction(ShadowMemory& shadowMemory, BoundsCheck &boundsCheck, const Config &config,
                                bool ignoreShadowMemory)
{
    ErrorMsgList errorMsgs;
    CheckAccessBounds(record_, boundsCheck, config, AccessType::READ, errorMsgs);

    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(
        config, ConfigManager::Instance().GetInitcheckAddressSpaceMask(),
        InitcheckFilterScope::INITIALIZATION_CHECK);
    if (IsInitcheckAddressSpaceEnabled(mask, record_.dstSpace) && !ignoreShadowMemory) {
        MemOpRecordForShadow memOpRecordForShadow(record_);
        ErrorMsgList loadErrors = shadowMemory.LoadNBytes(memOpRecordForShadow, config.initCheck);
        for (auto &msg : loadErrors) {
            FillErrorLocInfo(record_, msg);
        }
        errorMsgs.insert(errorMsgs.end(), loadErrors.cbegin(), loadErrors.cend());
    }
    return errorMsgs;
}

ErrorMsgList AsanStore::doAction(ShadowMemory& shadowMemory, BoundsCheck &boundsCheck, const Config &config,
                                 bool ignoreShadowMemory)
{
    ErrorMsgList errorMsgs;
    CheckAccessBounds(record_, boundsCheck, config, AccessType::WRITE, errorMsgs);

    // 写事件有两个条件需要进入 shadowmemory，一个是初始化检测，一个是多核踩踏
    // outOfBoundCheck 关闭时仍需进入以维护内存已使用状态，仅跳过踩踏检测，防止未使用内存告警误报
    const uint32_t mask = GetEffectiveInitcheckAddressSpaceMask(
        config, ConfigManager::Instance().GetInitcheckAddressSpaceMask(),
        InitcheckFilterScope::INITIALIZATION_CHECK);
    if ((IsInitcheckAddressSpaceEnabled(mask, record_.dstSpace) ||
        (config.memCheck && record_.dstSpace == AddressSpace::GM)) && !ignoreShadowMemory) {
        MemOpRecordForShadow memOpRecordForShadow(record_);
        ErrorMsgList storeErrors = shadowMemory.StoreNBytes(memOpRecordForShadow, config.memCheck,
            config.outOfBoundCheck);
        for (auto &msg : storeErrors) {
            FillErrorLocInfo(record_, msg);
        }
        errorMsgs.insert(errorMsgs.end(), storeErrors.cbegin(), storeErrors.cend());
    }
    return errorMsgs;
}

}
