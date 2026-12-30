# MindStudio Sanitizer User Guide

<br>

## 1. Overview

MindStudio Sanitizer (an exception check tool, msSanitizer) is a tool based on AI Processors. It provides memory check, race check, uninitialization check, and synchronization check in single-operator development scenarios.

| Function    | Description                                                                                              |
| ---------- |--------------------------------------------------------------------------------------------------|
| Memory check  | During operator development, the tool can locate memory problems such as illegal read/write, multi-core corruption, non-aligned access, memory leak, and illegal release.<br>In addition, the tool can detect the memory of the CANN software stack, helping users locate the module with memory exception in the software stack.|
| Race check  | The tool helps users locate data race problems that may be caused by race risks, including intra-core races and inter-core races. Intra-core races include inter-pipeline races and intra-pipeline races.                                 |
| Uninitialization check| The tool helps users locate dirty data read problems that may be caused by uninitialized memory.                                                                 |
| Synchronization check  | The tool helps users locate synchronization failures in subsequent operators due to unpaired synchronization instructions in the preceding operators.                                                        |

Among them, memory check and race check are currently supported on Ascend 960DT series products in single-card scenarios.

---

## 2. Quick Reference

### Overview of Four Check Tools

| Check Tool| Target Issues| Quick Start Command|
| --- | --- | --- |
| memcheck (default)| Out-of-bounds access, multi-core corruption, unaligned access, memory leak, and illegal release| `mssanitizer --tool=memcheck ./application` |
| racecheck | Data races (WAW/WAR/RAW)| `mssanitizer --tool=racecheck ./application` |
| initcheck | Dirty data caused by reading uninitialized memory| `mssanitizer --tool=initcheck ./application` |
| synccheck | Synchronization failure caused by incorrect use of synchronization instructions| `mssanitizer --tool=synccheck ./application` |

### Application Scenario

| Development Scenario| Reference Section|
| --- | --- |
| Directly calling kernel functions through `<<<>>>`| [4.1 Kernel Launch](#41-kernel-launch)|
| Calling `aclnn` single-operator APIs| [4.2 Single-Operator API Calling Scenario](#42-single-operator-api-calling-scenario)|
| Integrating operators in the PyTorch framework (TorchAir graph mode, and so on)| [4.3 PyTorch Framework Adaptation Scenario](#43-pytorch-framework-adaptation-scenario)|
| Triton-Ascend operators| [4.4 Triton Operator Calling Scenario](#44-triton-operator-calling-scenario)|

### Most Frequently Used Options

| Options| Function| Example|
| --- | --- | --- |
| --tool/-t | Specifies the check tool (memcheck by default).| `-t racecheck` |
| --leak-check=yes | Enables memory leak check.| `--leak-check=yes` |
| --check-unused-memory=yes | Enables the check for unused allocated memory.| `--check-unused-memory=yes` |
| --log-file | Exports the report to a file.| `--log-file=result.log` |
| --kernel-name | Checks only the operator with the specified name (fuzzy match supported).| `--kernel-name="add"` |
| --launch-skip / --launch-count | Selects a check window among launches matching the kernel name.| `--kernel-name=Range --launch-skip=2 --launch-count=3` |
| --block-id | Checks only the specified block (single-block debugging mode).| `--block-id=0` |
| --full-backtrace=yes | Shows the complete call stack of the AscendC API.| `--full-backtrace=yes` |

> [!NOTE]
>
> For details about other options, see [7.2 Options](#72-options).

## 3. Usage Process

The standard process of using msSanitizer to check operator exceptions is as follows:

1. **Select an application scenario**: Determine the running mode based on your development environment. For details, see [4. Application Scenarios](#4-application-scenarios).
2. **(Optional) Configure compilation options**: If full check and call stack information are required, recompile the operator. For details, see [5. (Optional) Configuring Operator Compilation Options](#5-optional-configuring-operator-compilation-options).
3. **Run the check**: Run the `mssanitizer` command to start the check. For details, see [6. Check Functions](#6-check-functions) and [7. Commands and Options](#7-commands-and-options).
4. **Interpret the report**: Refer to the exception report output in the console to identify and resolve the issues. For details, see "Interpreting the Exception Report" in each section.

### Selecting launches by name and count in multi-stream programs

For a multi-stream program in one process, use `--kernel-name` to match the underlying kernel name, then use `--launch-skip` and `--launch-count` to choose the check window. For example:

```shell
mssanitizer --kernel-name=Range --launch-skip=2 --launch-count=3 bash run_train.sh
```

The count is per process and shared across its devices, streams, and threads. Launches whose names do not match are not counted, and launches outside the window continue to execute. The tool uses its existing synchronization flow on the current stream. Concurrent checked launches on one device may wait for the preceding check to finish; cross-stream and cross-device dependencies remain the application's responsibility. This feature checks each selected regular kernel launch independently and does not preserve the original overlap between checked launches on one device.

> [!NOTE]
>
> You are advised to run memcheck (memory check) first to ensure that the operator program has no memory exception, and then run racecheck, initcheck, or synccheck as required.

For details about event filtering for pathways that the hardware does not support and the meaning of the `removed events` log, see the [Pathway Event Filtering User Guide](./pathway_filter_user_guide.md).

## 4. Application Scenarios

### 4.1 Kernel Launch

If you directly call the kernel function through `<<<>>>` for testing, run the check tool as follows:

```shell
mssanitizer --tool=memcheck ./add_npu
```

> [!NOTE]
>
> When the custom operators are launched through `<<<>>>` and integrated by torch, the GM is managed in memory pool mode by default, which may cause inaccurate out-of-bounds check results. Therefore, you need to set the following environment variable to disable the memory pool before the check to obtain more accurate check results:
>
> ```shell
> export PYTORCH_NO_NPU_MEMORY_CACHING=1
> ```

### 4.2 Single-Operator API Calling Scenario

1. In the single-operator API calling (aclnn) scenario, use the check tool to start the operator API run script. For example:

    ```shell
    mssanitizer --tool=memcheck bash run.sh
    ```

2. When calling an API with the `aclnn` prefix, run the following command to pass the `acl.json` file through the `aclInit` API to ensure the accuracy of memory check:

    ```c
    auto ret = aclInit("./acl.json"); // The content of acl.json file is {"dump":{"dump_scene":"lite_exception"}}
    ```

### 4.3 PyTorch Framework Adaptation Scenario

1. In PyTorch graph mode (TorchAir), the check can be performed only when no compilation option is added to msSanitizer. For details, see [5. (Optional) Configuring Operator Compilation Options](#5-optional-configuring-operator-compilation-options).
2. In PyTorch graph mode (TorchAir), the Ascend IR graph execution mode and aclgraph graph execution mode are supported. For details, see "PyTorch Graph Mode (TorchAir)" > "Reduce-Overhead Mode" > "Configuring the Reduce-Overhead Mode" in the [TorchNPU](https://www.hiascend.com/document/detail/en/Pytorch/720/modthirdparty/torchairuseguide/torchair_00015.html).
3. For details about the PyTorch framework calling scenario, see "PyTorch Framework Feature Guide" > "Custom Operator Adaptation Development" > "OpPlugin-based Operator Adaptation Development" in [TorchNPU](https://www.hiascend.com/document/detail/en/Pytorch/latest/ptmoddevg/Frameworkfeatures/docs/en/framework_feature_guide_pytorch/adaptation_overview_opplugin.md). For details, see "Checking Operators Called by PyTorch APIs" in [Basic Cases](../best_practices/mssanitizer_basic_cases.md).

### 4.4 Triton Operator Calling Scenario

#### Prerequisites

- The Triton and Triton-Ascend plugins have been installed and configured. For details, see [Triton-Ascend project repository](https://gitcode.com/Ascend/triton-ascend).
- **Atlas inference products are not supported.**

#### Configuring Environment Variables

To ensure check accuracy and avoid cache interference, set the following environment variables before running the program:

| Environment Variable| Description|
| --- | --- |
| TRITON_ALWAYS_COMPILE=1 | Forcibly recompiles the Triton operator to avoid using the cached old version.|
| PYTORCH_NO_NPU_MEMORY_CACHING=1 | Disables the NPU memory pool mechanism of PyTorch to prevent it from interfering with the memory check result.|
| TRITON_ENABLE_SANITIZER=1 | Enables the check tool.|

> [!NOTE]
>
> In a Triton scenario, PyTorch is used to create tensors. In the PyTorch framework, the GM is managed in memory pool mode by default, which interferes with memory check. Therefore, the memory cache must be disabled to ensure the validity of the check.

For details, see section "Detecting Triton Operators" in [Basic Cases](../best_practices/mssanitizer_basic_cases.md).

## 5. (Optional) Configuring Operator Compilation Options

You can determine whether to modify the compilation options and recompile the operator as required. On Ascend 960DT series products, memory check and race check support full dynamic binary instrumentation, so full check is available without modifying the compilation options. The details of the two scenarios are as follows.

### 5.1 Modification Not Required (Quick Identification)

- **Instruction check scope:** GM-related transfer instructions
- **Exception check scope:** Only invalid read/write and unaligned access in memory check are supported. The call stack information is not displayed in the exception report.
- **Application scenario**: The functions supported in this scenario are limited. It is applicable only to quickly identify invalid read/write and unaligned access exceptions in operator memory.

> [!NOTE]
>
> - In this scenario, the optimization level of the operator must be `O2`, and the `-q` option must be added in the operator linking phase to retain the symbol relocation information. Otherwise, the check function will fail.
> - This scenario is not applicable to Atlas inference products.
> - This scenario applies only to the operator kernel launch scenario.

### 5.2 Modification Required (Full Check)

- **Instruction check scope:** all instructions
- **Exception check scope:** Full check is supported. After the `-g` option is added to the compilation options, the call stack information is displayed in the exception report.
- **Application scenario:** Quickly locate the abnormal operator by not adding compilation options, and then add compilation options to perform full check on the abnormal operator.

To enable full check, modify the compilation options by referring to [Enabling Full Check](./compile_option_config.md) and recompile the operator.

## 6. Check Functions

> [!NOTE]
>
> Exception report level description.
>
> Exception reports are classified into the following levels:
>
> - **WARNING**: This level indicates an unclear risk. Possible exceptions, such as multi-core corruption and unused memory allocation, depend on the real situation. The risk of multi-core corruption involves operations on the same memory block by multiple cores. You can avoid this risk by means of inter-core synchronization. Therefore, you need to determine, in combination with race check, whether the risk is eliminated. If a race alarm also exists for the address corresponding to the multi-core corruption, the multi-core corruption risk does exist. If no race exists, inter-core synchronization exists to avoid the risk, and you can ignore this WARNING. Currently, the WARNING-level report of multi-core corruption can be generated only for inter-core synchronization of the atomic type.
> - **ERROR**: This is the highest severity level of exceptions, which are deterministic memory errors, such as invalid read/write, memory leak, unaligned access, memory not initialized, and contention exceptions. It is strongly recommended that you check for exceptions at this level.

### 6.1 Memory Check

Memory check is used to detect exceptions during program running. It can detect and report memory access exceptions such as out-of-bounds issues related to the external memory (global memory) and internal memory (local memory) and unaligned memory during operator running.

#### 6.1.1 Memory Exception Types

The following table lists memory exception types supported by memory check, including illegal memory read/write, multi-core corruption, unaligned access, memory leak, illegal release, and allocated memory unused.

**Table 1** Memory exception types

| Exception| Description| Location| Address Space|
| --- | --- | --- | --- |
| [Illegal Read/Write](#6131-illegal-readwrite)| This exception occurs when unallocated memory is accessed.| Kernel, Host| GM, UB, L0{A,B,C}, L1|
| [Multi-Core Corruption](#6132-multi-core-corruption)| This exception occurs when the AI Core accesses overlapped memory.| Kernel | GM |
| [Unaligned Access](#6133-unaligned-access)| This exception occurs when the address transferred by DMA (responsible for transferring data between the global memory and local memory) is not aligned with the minimum memory access granularity.| Kernel | GM, UB, L0{A,B,C}, L1|
| [Illegal Release](#6135-illegal-release)| This exception occurs when the memory address that is not allocated or has been released is released.| Host | GM |
| [Memory Leak](#6134-memory-leak)| This exception occurs when the memory usage keeps increasing during program running after the allocated memory is not released after being used.| Host | GM |
| [Allocated Memory Unused](#6136-allocated-memory-unused)| This exception occurs when memory is not used after being allocated.| Kernel, Host| GM |
| [Ascend 950PR and 950DT SIMT unit exception](#6137-ascend-950pr-and-950dt-simt-unit-exception)| Displays the thread where the exception occurs in the SIMT architecture.| Kernel | GM|
| [Inter-Thread Corruption](#6138-inter-thread-corruption)| This exception occurs when threads in the AI Core access overlapped memory.| Kernel | GM |
| [Register Alarm](#6139-register-alarm)| If the register value is not restored to the default value, an alarm is generated, indicating that there is residual register value.| Kernel | GM |
| [GM Memory Safe Area Out-of-Bounds Write](#61310-gm-memory-safe-area-out-of-bounds-write)| When the aicpu tiling downshift function is used, the out-of-bounds write behavior of the tiling function may occur.| Host | GM |

#### 6.1.2 Enabling Memory Check

When msSanitizer is running, the memory check function (`memcheck`) is enabled by default. In the command, `application` indicates the user program.

| Function| Command|
| --- | --- |
| Explicitly specifies memory check. By default, illegal read/write, multi-core corruption, unaligned access, and illegal release checks are enabled.| `mssanitizer --tool=memcheck application`|
| Manually enables memory leak check in addition to the memcheck check items.| `mssanitizer --tool=memcheck --leak-check=yes application` |
| Manually enables the check for unused allocated memory in addition to the memcheck check items.| `mssanitizer --tool=memcheck --check-unused-memory=yes application`|

> [!NOTE]
>
> - After the user program is complete, an exception report is displayed on the GUI.
> - When you use a framework such as PyTorch to access an operator, the framework may use a memory pool to manage the GM. However, the memory pool usually allocates a large amount of the GM at a time and reuses the memory during running. In this case, if you check the operator and record all memory allocation and release information about the GM, the check may be inaccurate due to the memory management mode of the memory pool. Therefore, the check tool provides APIs for manually reporting the GM allocation information so that you can manually report the GM range used by an operator when the operator is called. For details about the APIs, see the `SanitizerReportMalloc` and `SanitizerReportFree` APIs in [MindStudio Sanitizer External API Reference](../api_reference/mssanitizer_api_reference.md).
> - msSanitizer also supports the invalid read and write check for the `AllReduce`, `AllGather`, `ReduceScatter`, and `AlltoAll` APIs of Atlas A2 products and the `AllGather`, `ReduceScatter`, and `AlltoAllV` APIs of Atlas A3 products. For details, see "Advanced APIs" > "HCCL" > "HCCL Kernel APIs" in [Ascend C Operator Development APIs](https://www.hiascend.com/document/redirect/CannCommercialAscendCApi).
> - msSanitizer can also check invalid read and write operations of MC2 operators.
> - Currently, Ascend 950PR and 950DT products support GM/UB/L1/L0A/L0B/L0C in memory check. Other types are not supported.
> - Currently, memory check in the UB address space uses the physical upper limit as the available space by default.

#### 6.1.3 Interpreting a Memory Exception Report

The memory check exception report contains multiple types of exception information. The following provides some examples about simple exception information to help you understand the information in the exception report.

##### 6.1.3.1 Illegal Read/Write

An illegal read/write exception occurs when an operator program accesses unallocated memory through a read or write operation. This error usually occurs in the GM or on-chip memory. The GM exception occurs because the allocated GM size is inconsistent with the actual access range by the operator program. The on-chip memory exception occurs because the access range of the operator program exceeds the upper limit of the hardware capacity.

```text
====== ERROR: illegal read of size 224  // Basic error information, including invalid read/write type (invalid read or invalid write) and invalid access bytes
======    at 0x12c0c0015000 on GM in add_custom_kernel  // Memory location where the exception occurs, including kernel function name, address space, and memory address. The memory address refers to the start address in a memory access
======    in block aiv(0) on device 0  // Block index of the Vector core corresponding to the exception code
======    code in pc current 0x77c (serialNo:10) // PC pointer where the exception occurs and sequence number of the API call behavior
======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:58:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:58:9
======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:443:5
======    #3 illegal_read_and_write/add_custom.cpp:18:5
```

In the preceding example, the 0x12c0c0015000 address on GM is illegally read, and the instruction that causes the exception corresponds to line 18 in the operator implementation file `add_custom.cpp`.

> [!NOTE]
>
> If no compilation option is added, the following call stack information is not displayed in the exception report:
>
> ```text
> ======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:58:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
> ======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:58:9
> ======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:443:5
> ======    #3 illegal_read_and_write/add_custom.cpp:18:5
> ```

##### 6.1.3.2 Multi-Core Corruption

 AI Core is the compute core within the AI processor. The AI processor contains multiple AI Cores, and operator execution takes place on these AI Cores. During computation, these AI Cores transfer data to and from GM. In the absence of explicit inter-core synchronization, a multi-core corruption may occur when the GM regions accessed by multiple cores overlap, and at least one core performs a write operation to the overlapped address. Here we use the concept of ownership to ensure that no corruption occurs between multiple cores. Once a memory region has been written to by a given core, that memory region becomes owned by that core. Any access to this memory region by another core will result in an out-of-bounds exception.

```text
====== WARNING: out of bounds of size 256  // Basic error information, including the number of corrupted bytes
======    at 0x12c0c00150fc on GM when writing data in add_custom_kernel  // Memory location where the exception occurs, including kernel function name, address space, and memory address. The memory address refers to the start address in a memory access
======    in block aiv(9) on device 0  // Block index of the Vector core corresponding to the exception code
======    code in pc current 0x7b8 (serialNo:22)  // PC pointer where the exception occurs and sequence number of the API call behavior
======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:103:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:155:9
======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:461:5
======    #3 out_of_bound/add_custom.cpp:21:5
```

In the preceding example, a total of 256 bytes are corrupted, and multi-core corruption occurs when the 0x12c0c00150fc address in the GM is accessed. In addition, the instruction that causes the exception corresponds to line 21 in the operator implementation file `add_custom.cpp`.

##### 6.1.3.3 Unaligned Access

Ascend AI Processor integrates multiple types of memory. When accessed via DMA, different memory types may have varying minimum access granularities depending on the specific processor. If the memory address being accessed is not aligned with the corresponding minimum access granularity, issues such as data or AI Core exceptions may occur. Access alignment check can output alignment exception information when an alignment problem occurs.

```text
====== ERROR: misaligned access of size 13  // Basic error information, including the number of bytes pertaining to the alignment exception
======    at 0x6 on UB in add_custom_kernel   // Memory location where the exception occurs, including kernel function name, address space, and memory address
======    in block aiv(0) on device 0  // Block index of the Vector core corresponding to the exception code
======    code in pc current 0x780 (serialNo:33)  // PC pointer where the exception occurs and sequence number of the API call behavior
======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:103:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:155:9
======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:461:5
======    #3 illegal_align/add_custom.cpp:18:5
```

In the preceding example, the alignment exception occurs on 13 bytes when the 0x6 address on the UB is accessed. The instruction that causes this exception corresponds to line 18 in the operator implementation file `add_custom.cpp`.

> [!NOTE]
>
> If no compilation option is added, the following call stack information is not displayed in the exception report:
>
> ```text
> ======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:103:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
> ======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:155:9
> ======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:461:5
> ======    #3 illegal_align/add_custom.cpp:18:5
> ```

##### 6.1.3.4 Memory Leak

Memory check can check memory leak on the device. This problem is usually caused by developers' failure to correctly free the memory allocated by AscendCL APIs. Memory allocation is not performed in local memory. Therefore, memory leak occurs only in the GM. You can enable memory leak check by specifying the CLI option `--leak-check=yes`.

```text
====== ERROR: LeakCheck: detected memory leaks     // Memory leak occurs
======    Direct leak of 100 byte(s)      // Information about the leaked memory
======      at 0x124080013000 on GM allocated in add_custom.cpp:14 (serialNo:37)
======    Direct leak of 1000 byte(s)
======      at 0x124080014000 on GM allocated in add_custom.cpp:15 (serialNo:55)
====== SUMMARY: 1100 byte(s) leaked in 2 allocation(s)     // Summary of memory leaks, including the number of memory leaks and the number of leaked bytes
```

In the preceding example, the first piece of memory leak information includes the address space, memory address, memory size, and code location. The code location points to the file name and line number of the call that allocates the memory.

##### 6.1.3.5 Illegal Release

Illegal release refers to the release of an unassigned or released address, which usually occurs on the GM.

```text
====== ERROR: illegal free()     // Basic error information, indicating that an illegal release exception occurs
======    at 0x124080013000 on GM      // Memory location where the exception occurs, including the address space and memory address
======    code in add_custom.cpp:84 (serialNo:63)    // Code location when the exception occurs, including the file name, line number, and sequence number of the API call behavior
```

In the preceding example, the 0x124080013000 address in the GM is illegally released, and the instruction that causes the exception corresponds to line 84 in the operator implementation file `add_custom.cpp`.

##### 6.1.3.6 Allocated Memory Unused

This exception occurs when memory that is allocated during operator running has never been used until the operation running ends. This exception is generally caused by incorrect memory access by an operator or flawed operator logic, and it often occurs in the GM.

```text
====== WARNING: Unused memory of 1000 byte(s)     // Basic error information, indicating that an allocated memory unused exception is detected
======    at 0x1240c0016000 on GM                    // Memory location where the exception occurs, including the address space and memory address
======    code in add_custom.cpp:2 (serialNo:69)   // Code location where the exception occurs, including the file name, line number, and sequence number of the API call behavior
====== SUMMARY: 1100byte(s) unused memory in 2 allocation(s) // Summary of unused memory, including the number of unused memory blocks and bytes
```

##### 6.1.3.7 Ascend 950PR and 950DT SIMT Unit Exception

In the SIMT architecture, the location of the thread where the exception occurs is also provided. The thread ID starts from 0. For example, the following exception occurs at the thread whose ID X=1, ID Y=0, and ID Z=0. When the SIMT unit of the Ascend 950PR and 950DT products is abnormal, the error information is displayed as follows:

```text
====== ERROR: illegal read of size 4
======    at 0x300000018ffc on GM in vec_add
======    by thread (1,0,0) in block aiv(0-1) on device 0
======    code in pc current 0x178 (serialNo:16)
======    #0 ${ASCEND_HOME_PATH}/illegal_read_and_write_simt_gm_float/kernel.cpp:16:21
```

##### 6.1.3.8 Inter-Thread Corruption

In the SIMT architecture, when programming with multiple threads, improper handling of GM accesses may result in multiple threads writing data to the same memory address simultaneously, leading to a memory corruption issue between threads. The check mechanism operates similarly to multi-core corruption check. Once a given thread writes to a memory block for the first time, the memory block is considered exclusively owned by that thread. If any other thread attempts to write to that memory location, an out-of-bounds exception occurs.

```text
====== WARNING: out of bounds of size 4
======    at 0x300000056000 on GM when writing data in vec_add
======    by thread (1,0,0) in block aiv(0) on device 0
======    code in pc current 0xd8 (serialNo:16)
======    #0 vec_add_simt.cpp:20:12
```

##### 6.1.3.9 Register Alarm

When the operator finishes running, if a register is found not to have its default value, an alarm is generated to notify the user. The alert displays the name of the non-reset register, the associated core number, the operator name, the expected default value, and the current actual value.

```text
[mssanitizer]Warning:Register XXX was not reset to default in block aiv(XXX) on kernel XXX. Expected default value is (XXX), but current value is (XXX)
```

When you enable `--trace-non-default-spr-reg=vector` on the CLI, the tool traces all instructions that use non-default registers at runtime and displays the code call stack and register values corresponding to these instructions. Because the alarm level of this function is INFO, the tool sets `--log-level` to `info`. Even if you set `--log-level` to another level (for example, `error`) on the CLI, `--log-level` becomes `info` as long as `--trace-non-default-spr-reg=vector` is enabled.

```text
====== INFO: VADD is using non-default mask. MaskMode: Counter, MaskHigh: 0x0, MaskLow: 0x64
======    in kernel vec_add on device 0
======    code in pc current 0x198 (serialNo:17)
======    #0 vec_add.cpp:26:5
```

> [!NOTE]
>
> Currently, only memory check supports register alarms.
> The `--trace-non-default-spr-reg=vector` function currently supports only Atlas A2 products and Atlas A3 products.

##### 6.1.3.10 GM Memory Safe Area Out-of-Bounds Write

When you develop a custom operator that uses the aicpu tiling downshift function, out-of-bounds write behavior may occur in the tiling function. When the check tool launches the operator, it determines whether an out-of-bounds write occurs by checking the buffer content, and reports an alarm if an out-of-bounds exception occurs. Currently, the alarm displays the memory address and the out-of-bounds length.

```text
====== ERROR: illegal write of size 16 byte(s)
======    Access to 0x12c0c0017010 on GM is 16 byte(s) after the nearest allocation at 0x12c0c0016000 of size 4096 byte(s)
======
    in MyAicpuKernel on device 0
```

> [!NOTE]
>
> GM memory safe area out-of-bounds write does not support detection in memory pool scenarios.
> Currently, only Atlas A2 products, Atlas A3 products, and Ascend 950PR and 950DT products are supported.

### 6.2 Race Check

Race check is used to resolve memory access race in a parallel computing environment. In the Ascend AI Processor architecture, the external storage and internal storage are usually used as temporary buffers to store data being processed. The external storage or internal storage can be accessed by multiple pipelines at the same time, and the external storage can be accessed by multiple cores. If the operator program does not correctly process inter-core, inter-pipeline, or intra-pipeline synchronization, data race may occur.

#### 6.2.1 Race Exception Types

Memory race occurs when two memory events, at least one of which is a write event, attempt to access the same memory block, with results that do not conform to the expected order of execution. This exception causes a data race, which causes the execution or output of the program to depend on the order in which memory events are actually executed. The race check function can identify the following typical memory races:

**Table 2** Memory race types

| Exception| Description| Location| Address Space|
| --- | --- | --- | --- |
| Write-After-Write(WAW) | This exception may occur when two memory events attempt to write to the same memory block. As a result, the memory result value depends on the actual access sequence of the two memory events.| Kernel | GM, UB, L0{A,B,C}, L1|
| Write-After-Read(WAR) | This exception may occur when two memory events (one memory read event and one memory write event) attempt to access the same memory block. The write operation event is actually executed before the read operation event, and the read memory value is not the expected start value.| Kernel | GM, UB, L0{A,B,C}, L1|
| Read-After-Write(RAW) | This exception may occur when two memory events (one memory read event and one memory write event) attempt to access the same memory block. The read operation event is actually executed before the write operation event, and the read memory value is not updated.| Kernel | GM, UB, L0{A,B,C}, L1|

When race check identifies an exception, you can modify the program to ensure that the exception does not exist. In the case of "write before read" or "read before write", the sequence is determined based on the value of `serialNo`. The task with a smaller `serialNo` is executed first on `PIPE_S`.

#### 6.2.2 Enabling Race Check

When running the msSanitizer tool, run the following command to enable race check (`racecheck`). In the command, `application` indicates the user program:

```shell
mssanitizer --tool=racecheck application
```

Run the following command to additionally enable cross-NPU race check:

```shell
mssanitizer --tool=racecheck --check-cross-npu-races=yes application
```

> [!NOTE]
>
> - Race check does not check for memory errors. You are advised to perform memory check first to ensure that the operator program can be executed properly and runs without exceptions.
> - After the user program is complete, an exception report is displayed on the GUI.
> - After the tool is started, the tool run log file `mssanitizer_{TIMESTAMP}_{PID}.log` is automatically generated in the current directory.

#### 6.2.3 Interpreting a Race Exception Report

Race check outputs information to describe the memory race access risks between pipes of the operator.

- The following example indicates that there is a write-before-read race risk on the UB within the Vector core of AI Core 0. The PIPE_MTE2 pipeline writes to the 0x0 address, and this operation corresponds to line 17 in the operator implementation file `add_custom.cpp`. The PIPE_MTE3 pipeline reads the 0x0 address, and this operation corresponds to line 22 in the operator implementation file `add_custom.cpp`.

    ```text
    ====== ERROR: Potential RAW hazard detected at GM in kernel_float on device 0: // Race event type, abnormal memory block information, and name of the kernel function where race occurs
    ======    PIPE_MTE2 Write at RAW()+0x0 in block 0 (aiv) on device 0 at pc current 0xa98 (serialNo:14)  // Detailed information about the race event, including the pipe where the event is located, operation type, memory access start address, core type, AI Core information, PC pointer executed by the code, and sequence number of the API call behavior
    ======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:58:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
    ======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:58:9
    ======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:443:5
    ======    #3 Racecheck/add_custom.cpp:17:5
    ======    PIPE_MTE3 Read at RAW()+0x0 in block 0 (aiv) on device 0 at pc current 0xad4 (serialNo:17)
    ======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:103:9
    ======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:155:9
    ======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:461:5
    ======    #3 Racecheck/add_custom.cpp:22:5
    ```

- The following example indicates a write-write race risk on the GM in the operator program. The PIPE_MTE3 pipelines of core 0 on device 0 and device 1 both write to the 0x12c0c0017000 address. This operation corresponds to line 39 in the operator implementation file `kernel.cpp`.

    ```text
    ====== ERROR: Potential WAW hazard detected at GM in kernel:
    ======    PIPE_MTE3 Write at WAW()+0x12c0c0017000 in block 0 (aiv) on device 1 at pc current 0x1038 (serialNo:16)
    ======    #0 cross_npu_check/race_when_lack_of_cross_core_sync/kernel.cpp:39:9
    ======    PIPE_MTE3 Write at WAW()+0x12c0c0017000 in block 0 (aiv) on device 0 at pc current 0x1038 (serialNo:16)
    ======    #0 cross_npu_check/race_when_lack_of_cross_core_sync/kernel.cpp:39:9
    ```

- The following example shows that a write-write race occurs between Thread (0,0,0) and Thread (0,0,1) at line 88 in `kernel.cpp`, and both threads write data to the 0x0 UB address of core 0. This race check function supports only memory races in the GM or UB space.

    ```text
    ====== ERROR: Potential WAW hazard detected at UB in vec_add_5 on device 0:
    ======    Write Thread(0,0,0) at WAW()+0x0 in block 0(aiv) on device 0 at pc current 0xcc8
    ======    #0 racecheck/simt/inner_core/ub_error/kernel.cpp:88:13
    ======    Write Thread(0,0,1) at WAW()+0x0 in block 0(aiv) on device 0 at pc current 0xcc8
    ======    #0 racecheck/simt/inner_core/ub_error/kernel.cpp:88:13
    ```

### 6.3 Uninitialization Check

Uninitialization check is an important memory security protection mechanism designed to identify and prevent memory exceptions caused by uninitialized variables.

#### 6.3.1 Uninitialization Exception Types

**Table 3** Uninitialization exception types

| Exception| Description| Location| Address Space|
| --- | --- | --- | --- |
| Uninitialization| After memory allocation, the memory is in the uninitialized state. The memory is not written and the uninitialized value is directly read.| Kernel, Host| GM, UB, L1, L0{ABC}, stack space|

#### 6.3.2 Enabling Uninitialization Check

When running the msSanitizer tool, run the following command to enable the uninitialization check function (`initcheck`):

```shell
mssanitizer --tool=initcheck application   // Application indicates the user program
```

By default, the tool checks only the stack space (`stack`, corresponding to PRIVATE). Use `--initcheck-address-space` to specify the check scope. The supported address spaces are `stack`, `gm`, `ub`, `l0a`, `l0b`, `l0c`, `l1`, and `all`. Separate multiple address spaces with commas. This option takes effect only when `--tool=initcheck` is enabled. The check capability is still limited by the address spaces that the chip supports.

**Upgrade note:** Earlier versions checked all supported address spaces by default. The current version changes the default to check only the stack space. If you do not explicitly specify a check scope, the tool prompts you once before it starts the check. To retain the checks that earlier versions performed on spaces such as GM, UB, L1, and L0, add `--initcheck-address-space=all`. An uninitialized read in an address space that is not selected does not generate an uninitialization check report, and therefore does not trigger the exit code set by `--error-exitcode`.

```shell
mssanitizer --tool=initcheck --initcheck-address-space=stack,gm application
mssanitizer --tool=initcheck --initcheck-address-space=all application
```

> [!NOTE]
>
> - After the tool is started, the tool run log file `mssanitizer_{TIMESTAMP}_{PID}.log` is automatically generated in the current directory.
> - Due to hardware restrictions, some instructions support data transfer only in blocks. If the actual data volume involved in the computation is not an integer multiple of the block size, some invalid data (dirty data) may be inevitably imported. This may trigger tool initialization anomaly reports. You need to determine whether the dirty data affects the computation result.
> - Accurate uninitialization check results require that no data race exists. Because initialization is essentially a write-before-read operation, the uninitialization check results may be inaccurate if a memory read/write race exists. Therefore, you are advised to resolve race problems before performing the uninitialization check.
> - Currently, only Atlas A2 products, Atlas A3 products, and Ascend 950PR and 950DT products are supported.
> - Ascend 950PR and 950DT products do not support uninitialization check in the UB address space.

#### 6.3.3 Interpreting an Uninitialized Memory Exception Report

The uninitialization exception report contains multiple types of exception information. The following provides some examples about simple exception information to help you understand the information in the exception report.

Abnormal scenarios where initialization is not performed are as follows: The operator reads the allocated but uninitialized memory in the GM, UB, L1, L0{ABC}, and stack space.

The following example shows an uninitialized read of 224 bytes on the kernel side of the operator program. The read occurs on the GM and corresponds to line 18 in the code `add_custom.cpp`.

```text
====== ERROR: uninitialized read of size 224  // Basic error information, including the number of uninitialized bytes that are read
======    at 0x12c0c0015000 on GM in add_custom_kernel  // Memory location where the exception occurs, including kernel function name, address space, and memory address. The memory address refers to the start address in a memory access
======    in block aiv(0) on device 0  // Block index of the Vector core corresponding to the exception code
======    code in pc current 0x77c (serialNo:10) // PC pointer where the exception occurs and sequence number of the API call behavior
======    #0 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/impl/dav_c220/kernel_operator_data_copy_impl.h:58:9  // The following is the code call stack where the exception occurs, including the file name, line number, and column number
======    #1 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:58:9
======    #2 ${ASCEND_HOME_PATH}/compiler/tikcpp/tikcfw/inner_interface/inner_kernel_operator_data_copy_intf.cppm:443:5
======    #3 uninitialized_read/add_custom.cpp:18:5
```

### 6.4 Synchronization Check

During the development of an Ascend C operator, `SetFlag` and `WaitFlag` must be used in pairs. The synchronization check function is used to find the unpaired `SetFlag` instructions in the operator.

A redundant `SetFlag` instruction does not directly cause a race problem of the current operator, but changes the status of the hardware counter. This may subsequently cause a synchronization instruction pairing error of subsequent operators. If the subsequent operators do not race with each other, no error is reported during race check. However, the counter change of preceding operators may cause actual contention. The synchronization check function can effectively identify redundant `SetFlag` instructions in the preceding operators, preventing the subsequent operators from being affected.

If there are redundant `SetFlag` instructions, and two or more redundant `SetFlag` instructions exist, synchronization check will trigger both matching exceptions and redundancy exceptions.

For Ascend 950PR and 950DT products, the SIMT unit also supports the inter-thread synchronization instruction `__syncthreads()`, which synchronizes all threads in a block so that subsequent instructions are executed only after all threads reach the synchronization point. Therefore, you must not specify that only some threads execute `__syncthreads()`. The synchronization check function identifies such behavior and reports an error to remind you that a synchronization exception exists.

> [!NOTE]
>
> - When synchronization check is enabled independently, memory check and race check are not performed. Therefore, you are advised to enable memory check and race check first. If no exception is reported during race check but operator race occurs, you can use synchronization detection to check the preceding operators.
> - A redundant `WaitFlag` instruction blocks the subsequent instructions of the current operator, causing the operator to stop running. In this case, developers can detect problems without tool prompts.
> - Currently, only Atlas A2 products, Atlas A3 products, and Ascend 950PR and 950DT products are supported.

#### 6.4.1 Synchronization Exception Types

**Table 4** Synchronization exception types

| Exception| Description| Location|
| --- | --- | --- |
| Synchronization check| Unpaired `SetFlag` synchronization instructions will cause counter status errors, even if they do not directly affect the functionality of the current operator. Synchronization instruction pairing of subsequent operators may be disturbed, furthermore, computational precision of the subsequent operators is affected.| Kernel |
| Redundancy check| If two `set_flag` instructions with identical parameters (`pipe` and `eventId`) are written and no operation is performed on the target pipe, all subsequent operator synchronization instructions will fail to pair, leading to exceptions.| Kernel |
| Operator hang check| The operator hangs because synchronization instructions such as `wait_flag`/`wait_flag_dev` are incorrectly used. Operator hang check displays the instruction at the location of the stuck pipeline and the call stack.| Kernel |
| Thread synchronization check| The `__syncthreads()` synchronization instruction is incorrectly used in the operator, failing to synchronize all threads.| Kernel |

#### 6.4.2 Enabling Synchronization Check

When running the msSanitizer tool, run the following command to enable synchronization check (`synccheck`):

```shell
mssanitizer --tool=synccheck application // Application indicates the user program
```

> [!NOTE]
>
> - After the tool is started, the tool run log file `mssanitizer_{TIMESTAMP}_{PID}.log` is automatically generated in the current directory.
> - After the user program is complete, an exception report is displayed on the GUI.

#### 6.4.3 Interpreting a Synchronization Exception Report

##### 6.4.3.1 Synchronization Check

The synchronization check exception report lists the information about the unpaired `SetFlag` instructions in each operator in sequence, including the source flow, target flow, and specific location.

    ```text
    ====== WARNING: Unpaired set_flag instructions detected  // Unpaired set_flag instruction detected
    ======    from PIPE_S to PIPE_MTE3 in kernel  // Identifies the synchronization from PIPE_S to PIPE_MTE3. PIPE_MTE3 waits for PIPE_S
    ======    in block aiv(0) on device 1  // The exception code corresponds to the block index and device number of the Vector core. In this example, the block index is 0 and the device number is 1
    ======    code in pc current 0x2c94 (serialNo:31) // PC pointer of the current exception and sequence number of the API call behavior
    ======    #0 /home/Ascend/compiler/tikcpp/tikcfw/impl/kernel_event.h:785:13  // The following is the call stack of the code where the exception occurs, including the file name, line number, and column number
    ======    #1 /home/Ascend/compiler/tikcpp/tikcfw/interface/kernel_common.h:150:5
    ======    #2 /home/test/ascendc_test_syncall/kernel.cpp:26:9
    ```

##### 6.4.3.2 Redundancy Check

If redundant `SetFlag` instructions exist, all subsequent operator synchronization instructions fail to pair, leading to exceptions.

```text
====== WARNING: Redundant set_flag instructions detected
======    from PIPE_S to PIPE_MTE3 in kernel
======    in block aiv(0) on device 1
======    code in pc current 0x1330 (serialNo:15)
======    #0 /data/XXX/kernel.cpp:20:5
```

##### 6.4.3.3 Operator Hang Check

- When you use Ctrl-C to terminate the operator, the tool prompts that the operator has been terminated, and you can press Ctrl-C again to terminate the tool.

    ```text
    Ctrl-C received. Running kernel will be killed, and you can press Ctrl-C again to force quit.
    ```

- When the operator terminated by Ctrl-C stops running, the tool prints the operator process exit information.

    ```text
    user program /date/XXX/test_fatbin exited by signal(2)
    ```

- Operator hang alarm

    ```text
    ====== ERROR: Sync error detected kernel locked up at
    ======
    ======    WAIT_FLAG in kernel
    ======    by PIPE_V in block aiv(0) on device 1
    ======    code in pc current 0xc4 (serialNo:9)
    ======    #0 /date/XXX/synccheck/single_core_vec_ctrlc/kernel.cpp:9:5
    ======
    ======    WAIT_FLAG in kernel
    ======    by PIPE_MTE2 in block aiv(0) on device 1
    ======    code in pc current 0xc4 (serialNo:7)
    ======    #0 /date/XXX/synccheck/single_core_vec_ctrlc/kernel.cpp:7:5
    ======
    ======    WAIT_FLAG in kernel
    ======    by PIPE_MTE3 in block aiv(0) on device 1
    ======    code in pc current 0x88 (serialNo:8)
    ======    #0 /date/XXX/synccheck/single_core_vec_ctrlc/kernel.cpp:8:5
    ======
    ====== SUMMARY: 3 pipe(s) locked up.
    ```

##### 6.4.3.4 Thread Synchronization Check

If the SIMT unit of the Ascend 950PR and 950DT products incorrectly uses the `__syncthreads()` synchronization instruction, a thread synchronization check alarm is triggered, and the tool prints information about all threads that have not reached the synchronization point.

```text
====== ERROR: Sync error detected. Divergent thread(s) in vec_add
======    by thread(0,0,0) in block aiv(0) on device 0
======    code in pc current 0x1d8 (serialNo:16)
======    #0 /data/xxx/kernel.cpp:82:9
```

## 7. Commands and Options

### 7.1 Command Syntax

You can run the following command to call msSanitizer:

```shell
mssanitizer [<options>] [--] <user_program> [<user_options>]
```

The configuration of each part is described as follows:

1. `options`: CLI options of the tool. For details about the options and their default arguments, see [7.2 Options](#72-options).
2. `user_program`: user operator program
3. `user_options`: CLI options of the user program
4. `--`: If the program to be loaded contains CLI options, use `--` to separate the tool from the user program before the program, for example, `mssanitizer -- application parameter1 parameter2 ...`.

### 7.2 Options

**Table 1: Common options**

| Option| Description| Value| Mandatory (Yes or No)|
| --- | --- | --- | --- |
| -V, --version| Queries the msSanitizer version information.<br>-V: A standard version parameter.<br>-v: A compatibility parameter that does not affect old scripts, but is no longer displayed in the help information.| - | No|
| -t, --tool| Specifies the sub-tool for exception check.| `memcheck`: memory check (default)<br>`racecheck`: race check<br>`initcheck`: uninitialization check<br>`synccheck`: synchronization check| No|
| --log-file | Exports the check report to a file.| `{file_name}`, for example, `test_log`<br>Note:<br>Only digits, uppercase letters, lowercase letters, and the following special characters are supported -./_.<br>To prevent log leakage, you are advised to restrict the file permission to ensure that only authorized personnel can access the file.<br>The tool exports the report to the `test_log` file in overwriting mode. If the `test_log` file contains content, the content will be cleared. You are advised to specify an empty file for exporting the report.| No|
| --log-level | Specifies the output level of the check report.| `info`: outputs check results at the INFO, WARNING, and ERROR levels.<br>`warn` (default): outputs check results at the WARNING and ERROR levels.<br>`error`: outputs check results at the ERROR level.| No|
| --max-debuglog-size | Specifies the maximum size of a single debug log file output by the check tool.| The value is an integer ranging from 1 to 10240, in MB.<br>Defaults to 1024.<br>Note:<br>`--max-debuglog-size=100` indicates that the maximum size of a debug log file is 100 MB.| No|
| --block-id | Enables the single-block check function or not.| The value is an integer ranging from 0 to 200.<br>Cannot be enabled at the same time as uninitialization check.<br>Disabled:<br>Memory check, uninitialization check, and synchronization check: all blocks are checked by default.<br>Race check: By default, inter-core check covers all blocks, while intra-core check covers race within and between the pipelines of block 0.<br>Enabled:<br>Memory check and synchronization check: Specified blocks are checked.<br>Race check: Inter-core check is not performed. The race within and between the pipelines of a specified block is checked.| No|
| --cache-size | Specifies the GM size of a single block.| The value is an integer ranging from 1 to 8192, in MB.<br>The default value for a single block is 100 MB, indicating that a single block can be allocated with 100 MB of memory.<br>Note:<br>When single-block check is enabled, the maximum value of `--cache-size` is 8192 MB. If single-block check is disabled, the maximum value of `--cache-size` is (24 × 1024/Number of blocks).<br>If the value of `--cache-size` does not meet the requirements, the exception check tool will print a message prompting you to reset the value of `--cache-size`. For details, see the description of the msSanitizer tool prompting that `--cache-size` is abnormal in the MindStudio Sanitizer FAQs.| No|
| --kernel-name | Specifies the name of the operator to be checked.| Partial strings within operator names can be used for fuzzy matching. If this option is not specified, the system checks all operators scheduled during the execution of the program by default.<br>For example, to check operators named `abcd` and `bcd` at the same time, you can set `--kernel-name="bc"`. The system will automatically identify and check all operators containing the string "bc".| No|
| --launch-skip | Skips the first N regular kernel launches matching the name.| Decimal integer from 0 to 9223372036854775807; defaults to 0. The count is per process and shared across devices, streams, and threads.| No|
| --launch-count | Checks at most N matching launches after the skipped launches.| Decimal positive integer from 1 to 9223372036854775807. If omitted, the count is unlimited. Explicit 0, negative, non-numeric, or out-of-range values are command-line errors and the target program does not start. The target continues running after the limit is reached.| No|
| --full-backtrace | Displays the call stack backtrace within the AscendC API.| `yes`: Displays the complete call stack backtrace.<br>`no` (default): Does not display the call stack of the AscendC API.| No|
| --demangle | Sets the demangle mode for displaying function names in the output.| `full` (default): Displays the complete demangled function name.<br>`simple`: Displays only the function name, excluding the return value and parameter list.<br>`no`: Displays the function name that is not demangled.| No|
| --padding | Specifies the length of the GM memory safe area.| The value is an integer ranging from 32 to 1024, in bytes.<br>Defaults to 32.| No|
| --error-exitcode | Specifies the exit code of msSanitizer when the operator program returns success and the tool detects an error-type exception.| The value is an integer, truncated to the lower 8 bits (only the lower 8 bits of a process exit code are valid).<br>Defaults to 0, indicating that the tool exit code is not changed.<br>Note:<br>This option takes effect only for error-type exceptions (those whose reports start with ERROR) and not for warning-type exceptions.<br>If the operator program itself returns a non-zero value, the tool exit code is the same as that of the operator program, and this option does not take effect.| No|
| -h, --help| Outputs help information.| - | No|

> [!NOTE]
>
> The msSanitizer exit codes are as follows:
>
> - `255`: Tool parameter or configuration error (invalid option value, conflict between mutually exclusive options, invalid log file, no program to be checked is specified, and so on).
> - `1`: The operator program fails to start (the program does not exist, it does not have execute permission, or process creation fails, and so on).

**Table 2: Memory check options**

| Option| Description| Value| Mandatory (Yes or No)|
| --- | --- | --- | --- |
| --initcheck-address-space | Specifies the address space for the uninitialization check. This option takes effect only for `initcheck`, and multiple values are separated by commas.| `stack` (default), `gm`, `ub`, `l0a`, `l0b`, `l0c`, `l1`, `all`| No|
| --check-unused-memory | Enables the check for unused allocated memory.| `yes`/`no` (default)| No|
| --leak-check | Enables memory leak check.| `yes`/`no` (default)| No|
| --check-device-heap | Enables device memory check.| `yes`/`no` (default)| No|
| --check-cann-heap | Enables memory check for the CANN software stack.| `yes`/`no` (default)| No|
| --trace-non-default-spr-reg | Tracks instructions that use non-default registers.| `vector`<br>Note:<br>Currently, only vector instructions are supported. This function must be enabled together with memcheck. If memcheck is not enabled, this function does not take effect.| No|

**Table 3: Race check options**

| Option| Description| Value| Mandatory (Yes or No)|
| --- | --- | --- | --- |
| --check-cross-npu-races | Enables cross-NPU race check.| `yes`/`no` (default)| No|
| --check-dcci | Enables DCCI missing check.| `yes`/`no` (default)| No|

> [!NOTE]
>
> - After `--check-device-heap` or `--check-cann-heap` is enabled, the kernel will not be checked.
> - The device memory check and CANN software stack memory check cannot be enabled at the same time. If they are enabled at the same time, the error message `CANNOT specify both '--check-cann-heap=yes' and '--check-device-heap=yes'` is displayed.
> - Uninitialization check must check all blocks and does not support the single-block check function. If they are enabled at the same time, the error message `CANNOT specify both '--tool=initcheck' and '--block-id=<id>'` is displayed.
> - After `--check-dcci` is enabled, race check enables only the DCCI missing check sub-function and no longer performs the main data race check function.
> - Programs that are recompiled by using the API header file provided by msSanitizer can be used only for leak check on AscendCL-series APIs and cannot be used for leak check on device APIs.

### 7.3 Rules for Combining Check Functions

The exception check tool provides four check functions: memory check (`memcheck`), race check (`racecheck`), uninitialization check (`initcheck`), and synchronization check (`synccheck`). Multiple check functions can be combined and enabled based on the following principles:

- Multiple check functions can be enabled at the same time by specifying the `--tool` option for multiple times. For example, you can run the following command to enable memory check and race check at the same time:

    ```shell
    mssanitizer -t memcheck -t racecheck ./application
    ```

- If you enable the sub-option corresponding to a check function, you also need to enable the corresponding check function. Otherwise, the sub-option does not take effect. For example, if you enable the cross-NPU race sub-option corresponding to race check, you also need to enable the race check function:

    ```shell
    mssanitizer -t racecheck --check-cross-npu-races=yes ./application
    ```

- Specifically, if no check function is specified, memory check is enabled by default:

    ```shell
    mssanitizer ./application
    ```

    The preceding command is equivalent to:

    ```shell
    mssanitizer -t memcheck ./application
    ```

    Therefore, in this case, the sub-option also takes effect:

    ```shell
    mssanitizer --trace-non-default-spr-reg=vector ./application
    ```

### 7.4 CLI Parameter Auto-Completion

The exception check tool provides CLI parameter auto-completion. Before using this function, ensure that the `bash-completion` package is installed on the system to support auto-completion in bash.

Run the following command to activate auto-completion in the current shell session:

```shell
source ${ASCEND_HOME_PATH}/tools/mssanitizer/bin/mssanitizer-bash-completion
```

Copy the auto-completion script to the user-level bash completion directory. Auto-completion is activated automatically when you log in to a shell session:

```shell
# Ensure that the bash completion directory is created
mkdir -p ~/.local/share/bash-completion/completions
# Copy the mssanitizer auto-completion script
cp ${ASCEND_HOME_PATH}/tools/mssanitizer/bin/mssanitizer-bash-completion ~/.local/share/bash-completion/completions/mssanitizer
```

After activation, press `<TAB>` once to complete a unique candidate, or press `<TAB>` twice to list all candidates:

```shell
$ mssanitizer --
--block-id             --check-cann-heap      --check-unused-memory  --full-backtrace       --kernel-name          --log-file             --max-debuglog-size    --version
--cache-size           --check-device-heap    --demangle             --help                 --leak-check           --log-level            --tool
$ mssanitizer --log-level
error  info   warn
```

### 7.5 Output File Description

| Result File| Description|
| --- | --- |
| mssanitizer_{TIMESTAMP}_{PID}.log | msSanitizer logs generated in the `mindstudio_sanitizer_log` directory during the running of the tool. `TIMESTAMP` indicates the current timestamp, and `PID` indicates the PID of the current check tool.|
| kernel.{PID}.o | Operator cache files that are generated in the current directory during the running of the msSanitizer tool. `PID` indicates the PID of the current check tool. The operator cache files are used to parse the abnormal call stack. In normal cases, the operator cache file is automatically cleared when msSanitizer exits. When msSanitizer exits abnormally (for example, terminated by pressing **Ctrl+C**), the operator cache files are retained in the file system. The operator cache file contains the debug information of the operator. You are advised to restrict the access permission of other users to the file, and delete the file as soon as possible after the check tool is executed.|
| tmp_{PID}_{TIMESTAMP} | Temporary folder that is generated in the current directory during the running of the msSanitizer tool. `PID` indicates the PID of the current check tool, and `TIMESTAMP` indicates the current timestamp. This folder is used to generate the operator kernel binary file. In normal cases, the folder is automatically cleared when the msSanitizer exits. When the environment variable `export INJ_LOG_LEVEL=0` is used to enable the debug log function or the tool exits abnormally (for example, the tool is stopped by pressing **Ctrl+C**), the folder is retained in the file system for debugging. This folder contains the operator debug information. You are advised to restrict the access permission of other users to the folder, and delete it as soon as possible after the debugging is complete.|

## 8. Restrictions and Precautions

1. msSanitizer does not support the check of multi-thread operators and vector instructions that use masks.
2. After `--check-device-heap` or `--check-cann-heap` is enabled, the kernel will not be checked.
3. The device memory check and CANN software stack memory check cannot be enabled at the same time. If they are enabled at the same time, the error message `CANNOT specify both '--check-cann-heap=yes' and '--check-device-heap=yes'` is displayed.
4. Uninitialization check must check all blocks and does not support the single-block check function. If they are enabled at the same time, the error message `CANNOT specify both '--tool=initcheck' and '--block-id=<id>'` is displayed.
5. After `--check-dcci` is enabled, race check analyzes only DCCI missing and does not display race check results other than DCCI missing.
6. Programs that are recompiled by using the API header file provided by msSanitizer can be used only for memory leak check on AscendCL APIs and cannot be used on device APIs.
7. msSanitizer currently supports the check of operators whose `blockDim` is less than 100.
8. The tool cannot yet detect the read and write behavior of vector computation instructions in SIMD VF functions on the UB for Ascend 950PR and 950DT products. Therefore, uninitialization check for Ascend 950PR and 950DT products does not support the UB space for now.
9. The tool does not support exception check for operators launched by configuring CCUs through aclnn for now.
10. The tool does not support identifying the shared memory provided by HCCL for now.
11. When an operator uses the `asc_atomic_inc`, `asc_atomic_dec`, `WaitPreBlockCalc`, and `GroupBarrier::Wait` APIs, race check reports read/write races because these APIs use a software synchronization mechanism internally. This message is a benign alarm and does not affect the actual running result of the operator.
12. In SIMT scenarios, adding the `--cce-disable-vf-stack-reserved-ubuf` compilation option during compilation causes instrumentation to fail. This is expected compiler behavior and limits the detection capabilities of msSanitizer. Avoid adding this compilation option in detection scenarios.
