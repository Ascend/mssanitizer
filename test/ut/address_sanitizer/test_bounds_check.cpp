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

#include "address_sanitizer/bounds_check.h"
#include "address_sanitizer/mem_error_def.h"
#include "core/framework/platform_config.h"
#include "core/framework/record_defs.h"

using namespace Sanitizer;

// 测试场景：相邻分配范围具有不同权限，另有未登记空洞
// 测试预期：完整覆盖查询忽略权限，仍拒绝空洞、零长度、越界和地址溢出
TEST(BoundsCheck, ContainsDiscreteRangeIndependentlyOfPermissions) {
    DiscreteBounds bounds;
    ASSERT_FALSE(bounds.Add(0x1000, 4, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE).isError);
    ASSERT_FALSE(bounds.Add(0x1004, 4, MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ).isError);
    ASSERT_FALSE(bounds.Add(0x1010, 4, Bounds::DEFAULT_PERMISSION).isError);
    EXPECT_TRUE(bounds.Contains(0x1000, 8));
    EXPECT_TRUE(bounds.Contains(0x1002, 6));
    EXPECT_FALSE(bounds.Contains(0x1002, 7));
    EXPECT_FALSE(bounds.Contains(0x1000, 20));
    EXPECT_FALSE(bounds.Contains(0x1000, 0));
    EXPECT_FALSE(bounds.Contains(UINT64_MAX, 4));
    EXPECT_TRUE(bounds.Check(0x1000, 8, AccessType::READ).isError);
    ASSERT_FALSE(bounds.Remove(0x1000, 8).isError);
    EXPECT_FALSE(bounds.Contains(0x1000, 8));
}

// 测试场景：连续内存的完整覆盖与边界查询
// 测试预期：范围内通过，左右越界、零长度及地址溢出被拒绝
TEST(BoundsCheck, ContainsUnionRangeRespectsBoundaries) {
    UnionBounds bounds(0x1000, 16);
    EXPECT_TRUE(bounds.Contains(0x1000, 16));
    EXPECT_TRUE(bounds.Contains(0x100f, 1));
    EXPECT_FALSE(bounds.Contains(0x0fff, 2));
    EXPECT_FALSE(bounds.Contains(0x100f, 2));
    EXPECT_FALSE(bounds.Contains(0x1000, 0));
    EXPECT_FALSE(bounds.Contains(UINT64_MAX, 4));
}

// 测试场景：按地址空间查询无读写权限的 GM 分配
// 测试预期：登记范围可查询，未知地址空间及已释放范围查询失败
TEST(BoundsCheck, ContainsUsesRequestedAddressSpace) {
    BoundsCheck bounds;
    ASSERT_FALSE(bounds.Add(AddressSpace::GM, 0x1000, 16, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE).isError);
    EXPECT_TRUE(bounds.Contains(AddressSpace::GM, 0x1000, 16));
    EXPECT_FALSE(bounds.Contains(static_cast<AddressSpace>(UINT8_MAX), 0x1000, 16));
    ASSERT_FALSE(bounds.Remove(AddressSpace::GM, 0x1000, 16).isError);
    EXPECT_FALSE(bounds.Contains(AddressSpace::GM, 0x1000, 16));
}

// 测试场景：SSBUF 使用独立窗口，窗口内偏移 0 合法，超过可用大小才越界
TEST(BoundsCheck, ssbuf_uses_dedicated_window) {
    // 1C2V 每个 block 可用 3KB；容量与 0x40000 地址窗口大小是不同约束。
    EXPECT_EQ(SSBUF_SIZE, 3072U);
    ChipInfo chipInfo{};
    BoundsCheck bounds;
    bounds.Init(chipInfo, static_cast<uint32_t>(SSBUF_SIZE));
    EXPECT_FALSE(bounds.Check(AddressSpace::SSBUF, 0, 144, AccessType::READ).isError);
    EXPECT_FALSE(bounds.Check(AddressSpace::SSBUF, 3071, 1, AccessType::WRITE).isError);
    EXPECT_TRUE(bounds.Check(AddressSpace::SSBUF, 3072, 1, AccessType::READ).isError);
    EXPECT_TRUE(bounds.Check(AddressSpace::SSBUF, 3071, 2, AccessType::READ).isError);
    EXPECT_TRUE(bounds.Check(AddressSpace::SSBUF, 4096, 4, AccessType::READ).isError);
}

// 测试场景：非 Ascend950 不注册 SSBUF 容量，不能把 0x40000 窗口放行
TEST(BoundsCheck, ssbuf_disabled_has_no_valid_window) {
    ChipInfo chipInfo{};
    BoundsCheck bounds;
    bounds.Init(chipInfo);
    EXPECT_TRUE(bounds.Check(AddressSpace::SSBUF, 0, 1, AccessType::READ).isError);
}

TEST(BoundsCheck, remote_fallback_requires_no_local_overlap) {
    DiscreteBounds bounds;
    ASSERT_FALSE(bounds.Add(0x1000, 16, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE).isError);
    EXPECT_TRUE(bounds.HasOverlap(0x1000, 8));
    EXPECT_TRUE(bounds.HasOverlap(0x1008, 16));
    EXPECT_FALSE(bounds.HasOverlap(0x1010, 8));
    EXPECT_FALSE(bounds.HasOverlap(UINT64_MAX, 8));
    EXPECT_TRUE(bounds.Check(0x1000, 8, AccessType::READ).isError);
}

TEST(BoundsCheck, discrete_bounds_add_range_overflow_uint64_max_expect_return_illegal_write)
{
    uint64_t addr = static_cast<uint64_t>(-1);
    uint64_t size = 100;
    DiscreteBounds bounds;
    ErrorMsg msg = bounds.Add(addr, size, Bounds::DEFAULT_PERMISSION);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.type, MemErrorType::ILLEGAL_ADDR_WRITE);
    ASSERT_EQ(msg.auxData.badAddr.addr, addr);
    ASSERT_EQ(msg.auxData.nBadBytes, size);
}

TEST(BoundsCheck, discrete_bounds_add_range_fuse_with_sides_expect_return_success)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add first range [0, 100]
    msg = bounds.Add(0, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    // add range [200, 300], it should insert after [0, 100]
    msg = bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    // add range [150, 200], it should fuse with [200, 300], then got range [150, 300]
    msg = bounds.Add(150, 50, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    // add range [100, 150], it should fuse with [0, 100] and [150, 300], got range [0, 300]
    msg = bounds.Add(100, 50, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    // check ranges in bounds
    ASSERT_EQ(bounds.GetRanges().size(), 1UL);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 0);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 300);
}

TEST(BoundsCheck, discrete_bounds_add_overlap_range_with_permission_expect_return_correct_ranges)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add some ranges with permission none
    msg = bounds.Add(0, 100, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_FALSE(msg.isError);
    msg = bounds.Add(200, 100, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_FALSE(msg.isError);
    msg = bounds.Add(400, 100, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_FALSE(msg.isError);
    // add range with permission default
    msg = bounds.Add(50, 400, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    // check permissions of ranges
    ASSERT_EQ(bounds.GetRanges().size(), 3);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 0);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 50);
    ASSERT_EQ(bounds.GetRanges()[0].permission, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_EQ(bounds.GetRanges()[1].addrL, 50);
    ASSERT_EQ(bounds.GetRanges()[1].addrR, 450);
    ASSERT_EQ(bounds.GetRanges()[1].permission, Bounds::DEFAULT_PERMISSION);
    ASSERT_EQ(bounds.GetRanges()[2].addrL, 450);
    ASSERT_EQ(bounds.GetRanges()[2].addrR, 500);
    ASSERT_EQ(bounds.GetRanges()[2].permission, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
}

TEST(BoundsCheck, discrete_bounds_remove_range_overflow_uint64_max_expect_return_illegal_write)
{
    uint64_t addr = static_cast<uint64_t>(-1);
    uint64_t size = 100;
    DiscreteBounds bounds;
    ErrorMsg msg = bounds.Remove(addr, size);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.type, MemErrorType::ILLEGAL_ADDR_WRITE);
    ASSERT_EQ(msg.auxData.badAddr.addr, addr);
    ASSERT_EQ(msg.auxData.nBadBytes, size);
}

TEST(BoundsCheck, discrete_bounds_remove_range_overflow_all_ranges_expect_return)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add range [0, 100]
    bounds.Add(0, 100, Bounds::DEFAULT_PERMISSION);
    // add range [200, 300]
    bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    // remove range over all ranges
    msg = bounds.Remove(400, 100);
    ASSERT_FALSE(msg.isError);
}

TEST(BoundsCheck, discrete_bounds_remove_range_out_of_range_expect_return)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add range [200, 300]
    bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    // remove range out of left bound
    msg = bounds.Remove(150, 100);
    ASSERT_FALSE(msg.isError);
    // remove range out of right bound
    msg = bounds.Remove(250, 100);
    ASSERT_FALSE(msg.isError);
}

TEST(BoundsCheck, discrete_bounds_remove_range_inside_of_range_expect_return_success)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add range [200, 300]
    bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);

    // remove range [250, 270] wholly inside of [200, 300] will split range into
    // [200, 250] and [270, 300]
    msg = bounds.Remove(250, 20);
    ASSERT_FALSE(msg.isError);
    ASSERT_EQ(bounds.GetRanges().size(), 2UL);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 200);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 250);
    ASSERT_EQ(bounds.GetRanges()[0].permission, Bounds::DEFAULT_PERMISSION);
    ASSERT_EQ(bounds.GetRanges()[1].addrL, 270);
    ASSERT_EQ(bounds.GetRanges()[1].addrR, 300);
    ASSERT_EQ(bounds.GetRanges()[1].permission, Bounds::DEFAULT_PERMISSION);

    // remove range [200, 220] from [200, 250] will get [220, 250]
    msg = bounds.Remove(200, 20);
    ASSERT_FALSE(msg.isError);
    ASSERT_EQ(bounds.GetRanges().size(), 2UL);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 220);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 250);
    ASSERT_EQ(bounds.GetRanges()[0].permission, Bounds::DEFAULT_PERMISSION);

    // remove range [230, 250] from [220, 250] will get [220, 230]
    msg = bounds.Remove(230, 20);
    ASSERT_FALSE(msg.isError);
    ASSERT_EQ(bounds.GetRanges().size(), 2UL);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 220);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 230);
    ASSERT_EQ(bounds.GetRanges()[0].permission, Bounds::DEFAULT_PERMISSION);

    // remove range [220, 230] will erase it
    msg = bounds.Remove(220, 10);
    ASSERT_FALSE(msg.isError);
    ASSERT_EQ(bounds.GetRanges().size(), 1UL);
}

TEST(BoundsCheck, discrete_bounds_set_permission_expect_return_correct_range_permissions)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add some ranges with permission default
    msg = bounds.Add(0, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    msg = bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    msg = bounds.Add(400, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);

    // set permission none
    bounds.SetPermission(50, 400, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);

    // check permission of ranges
    ASSERT_EQ(bounds.GetRanges().size(), 5);
    ASSERT_EQ(bounds.GetRanges()[0].addrL, 0);
    ASSERT_EQ(bounds.GetRanges()[0].addrR, 50);
    ASSERT_EQ(bounds.GetRanges()[0].permission, Bounds::DEFAULT_PERMISSION);
    ASSERT_EQ(bounds.GetRanges()[1].addrL, 50);
    ASSERT_EQ(bounds.GetRanges()[1].addrR, 100);
    ASSERT_EQ(bounds.GetRanges()[1].permission, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_EQ(bounds.GetRanges()[2].addrL, 200);
    ASSERT_EQ(bounds.GetRanges()[2].addrR, 300);
    ASSERT_EQ(bounds.GetRanges()[2].permission, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_EQ(bounds.GetRanges()[3].addrL, 400);
    ASSERT_EQ(bounds.GetRanges()[3].addrR, 450);
    ASSERT_EQ(bounds.GetRanges()[3].permission, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    ASSERT_EQ(bounds.GetRanges()[4].addrL, 450);
    ASSERT_EQ(bounds.GetRanges()[4].addrR, 500);
    ASSERT_EQ(bounds.GetRanges()[4].permission, Bounds::DEFAULT_PERMISSION);
}

TEST(BoundsCheck, discrete_bounds_check_range_inside_expect_return_success)
{
    DiscreteBounds bounds;
    ErrorMsg msg;
    // add range [200, 300]
    bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);

    // check range [200, 300]
    msg = bounds.Check(200, 100, AccessType::READ);
    ASSERT_FALSE(msg.isError);
}

TEST(BoundsCheck, discrete_bounds_check_range_out_of_ranges_expect_return_illegal_access)
{
    DiscreteBounds bounds;
    ErrorMsg msg;

    // check range in empty bounds
    msg = bounds.Check(200, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 200);
    ASSERT_EQ(msg.auxData.nBadBytes, 100);

    // add range [200, 300]
    bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    // add range [400, 500]
    bounds.Add(400, 100, Bounds::DEFAULT_PERMISSION);

    // check range out of left bound
    msg = bounds.Check(150, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 150);
    ASSERT_EQ(msg.auxData.nBadBytes, 50);

    // check range out of right bound
    msg = bounds.Check(250, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 250);
    ASSERT_EQ(msg.auxData.nBadBytes, 50);

    // check range wholly out of ranges
    msg = bounds.Check(1000, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 1000);
    ASSERT_EQ(msg.auxData.nBadBytes, 100);

    // check range overlap with multiple ranges
    msg = bounds.Check(100, 1000, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 100);
    ASSERT_EQ(msg.auxData.nBadBytes, 800);
}

TEST(BoundsCheck, discrete_bounds_check_ranges_with_permission_expect_return_correct_bad_bytes)
{
    DiscreteBounds bounds;
    ErrorMsg msg;

    // add ranges with permission
    bounds.Add(100, 50, MSTX_MEM_PERMISSIONS_REGION_FLAGS_NONE);
    bounds.Add(200, 50, MSTX_MEM_PERMISSIONS_REGION_FLAGS_READ);
    bounds.Add(300, 100, MSTX_MEM_PERMISSIONS_REGION_FLAGS_WRITE);

    // check read
    msg = bounds.Check(0, 400, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 0);
    ASSERT_EQ(msg.auxData.nBadBytes, 350);

    // check write
    msg = bounds.Check(0, 400, AccessType::WRITE);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 0);
    ASSERT_EQ(msg.auxData.nBadBytes, 300);
}

TEST(BoundsCheck, union_bounds_add_and_remove_range_expect_return_success)
{
    UnionBounds bounds(200, 100);
    ErrorMsg msg;
    msg = bounds.Add(200, 100, Bounds::DEFAULT_PERMISSION);
    ASSERT_FALSE(msg.isError);
    msg = bounds.Remove(200, 100);
    ASSERT_FALSE(msg.isError);
}

TEST(BoundsCheck, union_bounds_check_range_inside_expect_return_success)
{
    UnionBounds bounds(200, 100);
    ErrorMsg msg;

    // check range [200, 300]
    msg = bounds.Check(200, 100, AccessType::READ);
    ASSERT_FALSE(msg.isError);
}

TEST(BoundsCheck, union_bounds_check_range_out_of_ranges_expect_return_illegal_access)
{
    UnionBounds bounds(200, 100);
    ErrorMsg msg;

    // check range out of left bound
    msg = bounds.Check(150, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 150);
    ASSERT_EQ(msg.auxData.nBadBytes, 50);

    // check range out of right bound
    msg = bounds.Check(250, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 250);
    ASSERT_EQ(msg.auxData.nBadBytes, 50);

    // check range wholly out of ranges
    msg = bounds.Check(1000, 100, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.auxData.badAddr.addr, 1000);
    ASSERT_EQ(msg.auxData.nBadBytes, 100);
}

TEST(BoundsCheck, bounds_check_unknown_space_expect_return_illegal_access)
{
    // UNKNOWN 空间（设备端无法归类的访问，如空指针/野指针落在 sysva 窗口保留区）
    // 需 fail-closed 上报非法访问，而不是静默放行
    BoundsCheck boundsCheck(false);
    ErrorMsg msg = boundsCheck.Check(AddressSpace::UNKNOWN, 0, 4, AccessType::READ);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.type, MemErrorType::ILLEGAL_ADDR_READ);
    ASSERT_EQ(msg.auxData.space, AddressSpace::UNKNOWN);
    ASSERT_EQ(msg.auxData.badAddr.addr, 0);
    ASSERT_EQ(msg.auxData.nBadBytes, 4);

    msg = boundsCheck.Check(AddressSpace::UNKNOWN, 0x1234, 8, AccessType::WRITE);
    ASSERT_TRUE(msg.isError);
    ASSERT_EQ(msg.type, MemErrorType::ILLEGAL_ADDR_WRITE);
    ASSERT_EQ(msg.auxData.space, AddressSpace::UNKNOWN);
    ASSERT_EQ(msg.auxData.badAddr.addr, 0x1234);
    ASSERT_EQ(msg.auxData.nBadBytes, 8);
}

TEST(BoundsCheck, bounds_check_unregistered_space_expect_return_success)
{
    // BT/FB 等未建界空间保持原有放行行为，仅 INVALID 空间 fail-closed
    BoundsCheck boundsCheck(true);
    ErrorMsg msg = boundsCheck.Check(AddressSpace::BT, 0, 4, AccessType::READ);
    ASSERT_FALSE(msg.isError);
    msg = boundsCheck.Check(AddressSpace::FB, 0, 4, AccessType::WRITE);
    ASSERT_FALSE(msg.isError);
}

namespace {
ChipInfo MakeChipInfo(uint32_t ubSize)
{
    ChipInfo chipInfo{};
    chipInfo.ubSize = ubSize;
    return chipInfo;
}

} // namespace

TEST(BoundsCheck, simt_ub_bound_narrows_range)
{
    BoundsCheck boundsCheck(false);
    boundsCheck.Init(MakeChipInfo(UB_TOTAL_SIZE));
    constexpr uint64_t dcStart = 0x38000U;
    boundsCheck.SetUbBound(dcStart);
    EXPECT_EQ(boundsCheck.UbBound(), dcStart);

    EXPECT_FALSE(boundsCheck.Check(AddressSpace::UB, dcStart - 4, 4, AccessType::READ).isError);
    // 跨边界只上报越界字节
    ErrorMsg msg = boundsCheck.Check(AddressSpace::UB, dcStart - 2, 4, AccessType::WRITE);
    ASSERT_TRUE(msg.isError);
    EXPECT_EQ(msg.auxData.nBadBytes, 2U);
    msg = boundsCheck.Check(AddressSpace::UB, dcStart + 4, 1, AccessType::WRITE);
    ASSERT_TRUE(msg.isError);
    EXPECT_EQ(msg.auxData.badAddr.addr, dcStart + 4);
    // 零长度访问按首字节判定
    EXPECT_TRUE(boundsCheck.Check(AddressSpace::UB, dcStart, 0, AccessType::READ).isError);
    EXPECT_TRUE(boundsCheck.HasOverlap(AddressSpace::UB, dcStart - 1, 2));
    EXPECT_FALSE(boundsCheck.Contains(AddressSpace::UB, dcStart, 1));
}

TEST(BoundsCheck, ub_bound_none_keeps_chip_capacity)
{
    BoundsCheck boundsCheck(false);
    boundsCheck.Init(MakeChipInfo(UB_TOTAL_SIZE));
    boundsCheck.SetUbBound(UB_BOUND_NONE);   // 非 SIMT：沿用芯片容量
    EXPECT_EQ(boundsCheck.UbBound(), UB_TOTAL_SIZE);
    EXPECT_TRUE(boundsCheck.Check(AddressSpace::UB, UB_TOTAL_SIZE, 1, AccessType::READ).isError);

    // SIMT 收窄值不会越过 Data Cache 起点上限
    boundsCheck.SetUbBound(UB_PHYSICAL_BOUND + 1U);
    EXPECT_EQ(boundsCheck.UbBound(), UB_PHYSICAL_BOUND);
}

TEST(BoundsCheck, ub_bound_ignored_in_discrete_mode)
{
    BoundsCheck boundsCheck(true);
    boundsCheck.Init(MakeChipInfo(UB_TOTAL_SIZE));
    ASSERT_FALSE(boundsCheck.Add(AddressSpace::UB, 0x10000, 0x1000).isError);
    boundsCheck.SetUbBound(0x1000);
    ASSERT_FALSE(boundsCheck.Check(AddressSpace::UB, 0x10000, 4, AccessType::READ).isError);
    ASSERT_TRUE(boundsCheck.Check(AddressSpace::UB, 0x2000, 4, AccessType::READ).isError);
}
