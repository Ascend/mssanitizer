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


#ifndef ADDRESS_SANITIZER_BOUNDS_CHECK_H
#define ADDRESS_SANITIZER_BOUNDS_CHECK_H

#include <cstdint>
#include <unordered_map>

#include "core/framework/record_defs.h"
#include "mem_error_def.h"

namespace Sanitizer {

class Bounds {
public:
    constexpr static uint32_t DEFAULT_PERMISSION = MSTX_MEM_PERMISSIONS_REGION_FLAGS_DEFAULT;

    struct Range {
        uint64_t addrL;
        uint64_t addrR;
        uint32_t permission;
    };

    virtual ErrorMsg Add(uint64_t addr, uint64_t size, uint32_t permission) = 0;
    virtual ErrorMsg Remove(uint64_t addr, uint64_t size) = 0;
    virtual ErrorMsg SetPermission(uint64_t addr, uint64_t size, uint32_t permission) = 0;
    virtual ErrorMsg Check(uint64_t addr, uint64_t size, AccessType accessType) const = 0;
    // 判断指定区间是否与当前记录的任一内存范围相交。
    virtual bool HasOverlap(uint64_t addr, uint64_t size) const = 0;
    // 查询完整范围是否存在，独立于当前读写权限
    virtual bool Contains(uint64_t addr, uint64_t size) const = 0;
    virtual ~Bounds() = default;
};

class DiscreteBounds : public Bounds {
public:
    ErrorMsg Add(uint64_t addr, uint64_t size, uint32_t permission) override;
    ErrorMsg Remove(uint64_t addr, uint64_t size) override;
    ErrorMsg SetPermission(uint64_t addr, uint64_t size, uint32_t permission) override;
    ErrorMsg Check(uint64_t addr, uint64_t size, AccessType accessType) const override;
    // 检查离散分配范围是否覆盖指定区间的任意部分。
    bool HasOverlap(uint64_t addr, uint64_t size) const override;
    bool Contains(uint64_t addr, uint64_t size) const override;

#if defined(__BUILD_TESTS__)
    // interface for ut
    std::vector<Range> &GetRanges(void) { return ranges_; }
#endif

private:
    ErrorMsg CheckOverflow(uint64_t addr, uint64_t size) const;
    ErrorMsg CheckAddrOnly(uint64_t addr) const;

private:
    std::vector<Range> ranges_;
};

class UnionBounds : public Bounds {
public:
    UnionBounds(uint64_t addr, uint64_t size) : range_{addr, addr + size, DEFAULT_PERMISSION} { }
    ErrorMsg Add(uint64_t addr, uint64_t size, uint32_t permission) override { return {}; }
    ErrorMsg Remove(uint64_t addr, uint64_t size) override { return {}; };
    ErrorMsg SetPermission(uint64_t addr, uint64_t size, uint32_t permission) override { return {}; }
    ErrorMsg Check(uint64_t addr, uint64_t size, AccessType accessType) const override;
    // 检查连续内存范围是否覆盖指定区间的任意部分。
    bool HasOverlap(uint64_t addr, uint64_t size) const override;
    bool Contains(uint64_t addr, uint64_t size) const override;

private:
    ErrorMsg CheckAddrOnly(uint64_t addr) const;

private:
    Range range_;
};

// UB 边界按 kernel 收窄为 [0, bound)，bound 由 Host 计算后下发
class BoundsCheck {
public:
    explicit BoundsCheck(bool localMemoryNeedAlloc = false);
    void Init(ChipInfo const &chipInfo, uint32_t ssbufSize = 0U);
    // 按 kernel 设置 UB 边界；0 表示不收窄，沿用芯片 UB 容量
    void SetUbBound(uint32_t ubBound);
    // 当前 UB 边界（诊断/UT）
    uint64_t UbBound() const;
    ErrorMsg Add(AddressSpace space, uint64_t addr, uint64_t size, uint32_t permission = Bounds::DEFAULT_PERMISSION);
    ErrorMsg Remove(AddressSpace space, uint64_t addr, uint64_t size);
    ErrorMsg SetPermission(AddressSpace space, uint64_t addr, uint64_t size, uint32_t permission);
    ErrorMsg Check(AddressSpace space, uint64_t addr, uint64_t size, AccessType accessType) const;
    // 查询指定地址空间内是否存在与访问区间相交的范围。
    bool HasOverlap(AddressSpace space, uint64_t addr, uint64_t size) const;
    // 查询已登记范围的完整覆盖，用于建立映射时验证范围存在性
    bool Contains(AddressSpace space, uint64_t addr, uint64_t size) const;

private:
    bool localMemoryNeedAlloc_;
    uint64_t ubSize_{};    // 平台物理 UB 容量，SetUbBound 的兜底边界
    uint64_t ubBound_{};   // 当前 UB 检测边界（诊断/UT）
    std::unordered_map<AddressSpace, std::unique_ptr<Bounds>> bounds_;
};

} // namespace Sanitizer

#endif // ADDRESS_SANITIZER_BOUNDS_CHECK_H
