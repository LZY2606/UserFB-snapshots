# ShemuExplore — 反事实 Jcc 路径探索接口

`ShemuExplore` 是 bdshemu 在原有 `ShemuEmulate` 单路径仿真之上新增的
**反事实（counterfactual）条件跳转探索**入口。它复用同一份 x86-64 指令
解码器与仿真循环（`ShemuX86Emulate`），不另外实现指令解释器，也不构建
动态指令图。

> 该接口只解释/仿真机器码，绝不执行 Shellcode 字节。探索得到的每条路径
> 都是“在指定 Jcc 处强制走某一边”的假设路径，**不声称**该路径能由调用方
> 给出的原始寄存器/标志状态真实触发。

## 1. 支持范围与拒绝条件

当前版本只支持**本地缓冲的 x86-64 用户态**：

- `Initial->ArchType == SHEMU_ARCH_TYPE_X86`
- `Initial->Arch.X86.Mode == ND_CODE_64`
- `Initial->Arch.X86.Ring == 3`
- `Shellcode` / `Stack` / `Intbuf` 均非空，尺寸非 0；
  `IntbufSize >= ShellcodeSize + StackSize`（与旧入口一致，`Intbuf`
  前 `StackSize` 字节是栈位图，其后 `ShellcodeSize` 字节是 Shellcode 位图）。

出现以下情况时，`ShemuExplore` 明确返回 `SHEMU_ABORT_INVALID_PARAMETER`
且 `*Report == NULL`，不产生任何报告：

| 拒绝条件 | 说明 |
| --- | --- |
| `AccessMemory != NULL` | 新入口不接入外部内存回调 |
| `AccessShellcode != NULL` | 不支持 direct-mapped  Shellcode |
| `Log != NULL` | 探索自身负责确定性输出，不接 tracing 回调 |
| `Options & SHEMU_OPT_DIRECT_MAPPED_SHELL` | 仅支持本地可写缓冲 |
| `Options & SHEMU_OPT_BYPASS_SELF_WRITES` | 自写必须真实提交，来源追踪依赖它 |
| `Options & SHEMU_OPT_STOP_ON_EXPLOIT` | 探索需要跑到叶子/额度边界 |
| `Params->MaxLeaves < 1` | 最大叶子数至少为 1 |
| `JccOffsetCount > 0 && JccOffsets == NULL` | 参数矛盾 |
| `ShellcodeBase + ShellcodeSize` 或 `StackBase + StackSize` 加法溢出 | 地址区间校验 |
| 代码与栈虚拟区间重叠 | `[ShellcodeBase, +ShellcodeSize)` 与 `[StackBase, +StackSize)` 相交 |
| `Initial` / `Params` / `Report` 为空 | 基本参数校验 |

旧的 `ShemuEmulate` / `ShemuX86Emulate` 行为与能力（回调、direct-mapped、
`BYPASS_SELF_WRITES`、`STOP_ON_EXPLOIT`、Log 等）完全不变；旧上下文中新增的
内部字段 `ExploreCtl` 保持 `NULL`，所有新钩子都是空操作。

输入的 `SHEMU_CONTEXT` 及其 `Shellcode` / `Stack` / `Intbuf` 三个缓冲
**只读**：`ShemuExplore` 会深拷贝上下文与三个缓冲，报告中的所有内存都由
报告独立拥有，调用方释放输入缓冲后报告仍可正常读取，最后用
`ShemuExploreFree` 释放。

输入计数/检测字段按旧入口的初始要求准备即可（通常整体零初始化）：
`InstructionsCount`、`UniqueCount`、`NopCount`、`NullCount`、`StrLength`、
`ExtMemAccess`、`Flags`、`GprTracker`、`LoopTrack`、`Icache` 等均应为
初始状态。

## 2. API

```c
#include "bdshemu.h"   /* 已包含全部 ShemuExplore 类型与声明 */

SHEMU_STATUS ShemuExplore(
    const SHEMU_CONTEXT         *Initial,   /* 初始上下文（只读） */
    const SHEMU_EXPLORE_PARAMS  *Params,    /* 指定偏移、叶子上限、分派额度 */
    SHEMU_EXPLORE_REPORT       **Report     /* 成功时输出 owned 报告 */
    );

void ShemuExploreFree(SHEMU_EXPLORE_REPORT *Report);  /* 可为 NULL */
```

参数：

```c
typedef struct _SHEMU_EXPLORE_PARAMS {
    const ND_UINT64 *JccOffsets;   /* 相对 ShellcodeBase 的 Jcc 偏移数组 */
    ND_UINT32        JccOffsetCount;
    ND_UINT32        Reserved;
    ND_UINT64        MaxLeaves;    /* >= 1，最终叶子数上限 */
    ND_UINT64        MaxDispatches;/* 全局“外层指令分派”额度 */
} SHEMU_EXPLORE_PARAMS;
```

## 3. 探索语义与顺序

1. 队列初始只有根路径（初始上下文的深拷贝），FIFO 处理。
2. 一条路径由现有仿真循环从当前快照继续执行（不是从入口重放前缀）。
3. 当且仅当某个指定偏移处**实际解码出 `ND_INS_Jcc`**，且该偏移在本路径上
   尚未分叉过，才在该 Jcc 处停下并分叉：
   - 分叉点状态是“Jcc 已解码、RIP 已推进到下一指令（fall-through）”的
     共同机器状态；两个后继是该状态的两份深拷贝。
   - **不修改 RFLAGS**：两边的差异只有下一 RIP 与各自的决定记录。
   - 先把**不跳（fall-through, `Taken=0`）**子路径入队，再把**跳转
     （taken, `Taken=1`）**子路径入队；队列按 FIFO 处理。
   - 即使两个后继地址相同（例如 `Jcc rel=0`），也保留两条独立的决定记录
     和两份独立状态。
   - 该 Jcc 本次的强制决定**不经过** `ShemuX86EvalCondition` 与循环启发式
     `ShemuX86TrackLoop`。
4. 每个指定偏移在每条路径上**只分叉第一次**；之后再次遇到（例如循环回边
   再次经过该位置）按普通 Jcc 处理：使用真实标志条件与原有循环跟踪逻辑。
5. 未指定的 Jcc、`JrCXZ`、`LOOP*`、无条件跳转、`CALL`/`RET`、`REP` 串操作
   等全部仍由原仿真器执行。`REP` 的内部元素循环、单条 REP 的原有内部上限
   （基于上下文 `MaxInstructionsCount` 的计数）保持不变。
6. 每条路径的寄存器（含 RFLAGS）、段/MMX/SSE、`Instruction`、GPR 跟踪
   位图、Shellcode/Stack/Intbuf（含 SHELLBMP/STACKBMP）、`LoopTrack`、
   各类计数以及仿真循环的局部执行状态都相互独立；分叉采用快照深拷贝，
   不合并任何路径状态。

### 叶子容量（MaxLeaves）

探索树每执行一次分叉，最终叶子容量需求增加 1（初始为 1）。在某个指定
Jcc 首次命中时，若执行该分叉会使 `1 + 已执行分叉数 + 1 > MaxLeaves`，
则**省略这次分叉**：当前路径按该 Jcc 的原生具体条件继续执行，并在该叶子
的 `Omissions` 中记录一条 `SHEMU_EXPLORE_OMIT_CAPACITY`。已经入队的其它
路径（包括更早分叉产生的兄弟路径）不会被删除，仍会被处理并成为叶子。

`MaxLeaves == 1` 时不会执行任何分叉，所有指定偏移都以原生条件执行，
报告只有 1 片叶子且带省略记录。

### 全局分派额度（MaxDispatches）

额度统计**实际进入过的外层指令分派**（仿真主循环每进入一次循环体计 1）：

- 共享前缀只执行一次，因此只计一次；一次分叉处的 Jcc 本身是一次外层
  分派，计入其父段且只计一次；子路径从该 Jcc 的后继指令开始。
- `REP` 的内部元素迭代不额外扣额度（只计该 REP 指令的一次外层分派）；
  单条 REP 仍受原有的 `MaxInstructionsCount` 内部上限约束。
- 报告每片叶子的 `DispatchCount` 是**从入口沿该路径累计的成功分派数**
  （祖先段 + 本叶子段），不是 `SHEMU_CONTEXT.InstructionsCount`
  （后者是旧的尝试计数，还包含 REP 内部元素增量）。
- 额度在每次外层分派前检查；耗尽时当前正在运行的节点与队列中全部尚未
  运行的节点都保留为 `SHEMU_EXPLORE_LEAF_BUDGET` 叶子，之后不再分派任何
  指令。当前叶子的 `DispatchCount` 不含被额度挡住的那条指令；排队叶子的
  `DispatchCount` 等于其快照处的入口累计值。

### 确定性

相同输入、相同偏移集合与限制必然产生相同的叶子顺序、停止原因、决定序列、
省略记录与来源事件（FIFO + 入队顺序固定，无随机/并发/指针相关行为）。

## 4. 报告结构

```c
typedef enum _SHEMU_EXPLORE_LEAF_REASON {
    SHEMU_EXPLORE_LEAF_NATIVE = 0,  /* 仿真器自然终止（含 MaxInstructions 到限） */
    SHEMU_EXPLORE_LEAF_BUDGET = 1   /* 全局分派额度耗尽 */
} SHEMU_EXPLORE_LEAF_REASON;

typedef struct _SHEMU_EXPLORE_DECISION {
    ND_UINT64 Offset;     /* Jcc 相对 ShellcodeBase 的偏移 */
    ND_UINT64 JccRip;     /* Jcc 绝对 RIP */
    ND_UINT64 TargetRip;  /* 跳转后继绝对地址（fall RIP + 解码 rel，同仿真器回绕算术） */
    ND_UINT8  Taken;      /* 0=不跳(fall-through)，1=跳转 */
    ND_UINT8  Reserved[7];
} SHEMU_EXPLORE_DECISION;

typedef struct _SHEMU_EXPLORE_OMISSION {
    ND_UINT64 Offset;
    ND_UINT64 JccRip;
    ND_UINT32 Reason;     /* SHEMU_EXPLORE_OMIT_CAPACITY = 1 */
    ND_UINT32 Reserved;
} SHEMU_EXPLORE_OMISSION;

typedef struct _SHEMU_EXPLORE_ORIGIN {
    ND_UINT64 ExecRip;    /* 取指执行该字节的指令 RIP */
    ND_UINT64 WriterRip; /* 取指时该字节“最近一次写入指令”的 RIP（快照） */
    ND_UINT32 ByteIndex;  /* 字节在最终解码指令内的序号（< INSTRUX.Length） */
    ND_UINT8  Value;      /* 实际取到的值 */
    ND_UINT8  Reserved[3];
} SHEMU_EXPLORE_ORIGIN;

typedef struct _SHEMU_EXPLORE_LEAF {
    SHEMU_EXPLORE_LEAF_REASON Reason;
    SHEMU_STATUS              NativeStatus; /* NATIVE 叶子的仿真返回状态；BUDGET 为 0 */
    ND_UINT64                 DispatchCount;
    SHEMU_CONTEXT            *Context;      /* 独立完整终态（含私有 Code/Stack/Intbuf） */
    SHEMU_EXPLORE_DECISION   *Decisions;    /* 从入口起的强制决定序列（分叉顺序） */
    ND_UINT32                 DecisionCount;
    SHEMU_EXPLORE_OMISSION   *Omissions;
    ND_UINT32                 OmissionCount;
    SHEMU_EXPLORE_ORIGIN      *Origins;     /* 来源事件，执行先后 + 字节序号排序 */
    ND_UINT32                 OriginCount;
} SHEMU_EXPLORE_LEAF;

typedef struct _SHEMU_EXPLORE_REPORT {
    ND_UINT32        LeafCount;
    ND_UINT32        Reserved;
    SHEMU_EXPLORE_LEAF *Leaves;
    ND_UINT64        GlobalDispatches; /* 整次探索实际执行的外层分派总数 */
    ND_UINT64        ForkCount;        /* 实际展开的分叉数（省略不计） */
    ND_UINT64        MaxLeaves;
    ND_UINT64        MaxDispatches;
} SHEMU_EXPLORE_REPORT;
```

叶子顺序即 FIFO 展开完成顺序：每个分叉处先入队 fall-through 再入队 taken，
因此两分叉点程序的四片叶子决定序列依次为
`(A=0,B=0)`、`(A=0,B=1)`、`(A=1,B=0)`、`(A=1,B=1)`
（在容量/额度截断时，被省略或保留为 budget 的路径按队列位置出现）。

每片叶子可直接从 `Leaf.Context` 读取：

- 最终 RIP：`Context->Arch.X86.Registers.RegRip`
- 寄存器与 RFLAGS：`Context->Arch.X86.Registers`
- 检测标志：`Context->Flags`（`SHEMU_FLAG_*`，与旧入口同一套）
- 代码副本：`Context->Shellcode[0 .. ShellcodeSize)`
- 栈副本：`Context->Stack[0 .. StackSize)`
- 内部位图/循环跟踪等：`Context->Intbuf`、`Context->LoopTrack` 等

释放：`ShemuExploreFree(report)` 会释放每片叶子的 `Context` 及其三个缓冲、
各记录数组与报告本身；对 `NULL` 安全。

## 5. 自修改来源（Origins）追踪规则

- 每次实际提交到本地 Shellcode 缓冲的写入（`ShemuMemStore` 的 shellcode
  本地拷贝路径）都按字节更新本路径的来源表：`Written[idx]=1`、
  `WriterRip[idx]=执行该写的指令 RIP`（循环中 RIP 已推进，故用
  `RegRip - Instruction.Length` 恢复）。**写入相同值也算实际写入**，
  并刷新最近写入 RIP。
- `REP` 串操作的多次内部写入发生在同一条 REP 指令的仿真内，全部归属于
  该 REP 的 RIP。
- 取指解码完成后，只对**最终解码长度 `INSTRUX.Length` 之内**的字节生成
  来源事件；主循环为解码最多取 16 字节到 `ibytes`，但解码长度之外的预取
  字节不会被当作执行字节记录。
- 对每个“有来源”的取指字节，追加一条不可变快照事件：执行 RIP、指令内
  字节序号、实际取到的值、取指时刻的最后写入 RIP。之后再次覆盖不会改动
  已保存事件（事件是值拷贝，不是来源表指针）。同一路径中把字节恢复为
  最初值仍保留来源；兄弟路径的写入在各自独立的来源表/代码副本中，永远
  不会成为另一条路径的证据。
- 事件按追加顺序排列，即执行先后；同一条指令内按字节序号升序。

报告因此可以解释“某条路径为什么执行到被改过的代码”：例如
`mov byte [rip+x], imm` 改写了后续 `mov eax, imm32` 的立即数字节，
该叶子的 `Origins` 会给出消费指令 RIP、字节序号、取到的新值与写入指令
RIP，同时 `Context->Flags` 中的 `SHEMU_FLAG_WRITE_SELF` 与旧仿真器判定
一致。

## 6. 示例与构建

示例程序：`examples/explore_demo.c`（手写 18 字节自修改立即数程序，
指定偏移 `0x2`，打印两片叶子的决定、RIP、RAX、检测标志与来源事件）。

通过原 CMake 库构建（新增 `bdshemu/bdshemu_explore.c` 已加入 `bdshemu`
静态库，示例目标 `shemu_explore_demo` 由选项 `BDD_INCLUDE_EXAMPLES`
（默认 ON）控制）：

```bash
cmake -S . -B build -DBDD_INCLUDE_TOOL=OFF -DBDD_INCLUDE_TESTS=OFF
cmake --build build --target shemu_explore_demo -j
./build/shemu_explore_demo
```

直接用编译器链接静态库：

```bash
cc -std=c11 -Iinc examples/explore_demo.c \
   build/libbdshemu.a build/libbddisasm.a -o explore_demo
```

任务自带测试：`tests/explore_cases.c` 通过 `task_support/check.h` 的
`task_cases` 注册 `isolation` / `origins` / `limits` 三组共 14 个用例，
由 `task_support/driver.c` 驱动；`bash task_support/run.sh target` 会
编译并运行全部断言，随后仍会运行旧入口基线 `task_support/baseline.c`。

## 7. 实现位置

- `inc/bdshemu.h`：`ShemuExplore` / `ShemuExploreFree` 与全部报告类型；
  `SHEMU_CONTEXT` 末尾新增内部字段 `ExploreCtl`（旧入口保持 `NULL`）。
- `bdshemu/bdshemu_explore.c`：FIFO 队列、快照深拷贝、容量/额度记账、
  来源表与事件、报告所有权与释放、四个仿真钩子实现。
- `bdshemu/include/bdshemu_common.h`：内部钩子声明与专用返回码。
- `bdshemu/bdshemu_x86.c`：主循环顶部的分派/预算钩子、解码后的取指来源
  钩子、`ND_INS_Jcc` 分支前的分叉钩子；其余仿真逻辑未改动。
- `bdshemu/bdshemu.c`：Shellcode 本地写入提交后的来源钩子；内存读写、
  取指、位图与旧入口路径保持原样。
