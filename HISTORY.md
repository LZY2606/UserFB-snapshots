# 可逆调试模式（x86emu_history_*）

可逆调试模式让调用者用现有指令执行器一次执行一条指令，并把已经走过的指令
逐条撤回，而无需每次从开头重新运行。它只在库内的内存模型上工作：不执行宿主
机器码、不访问真实端口，也不是一个新的命令行产品。

## 1. 基本用法

```c
int r;

if(x86emu_history_enable(emu) != 0) abort();   /* 干净指令边界上启用空历史 */

r = x86emu_history_step(emu);                  /* 恰好执行一条指令 */
if(r == X86EMU_HIST_OK)    { /* 普通完成 */ }
if(r == X86EMU_HIST_HLT)   { /* 该指令执行 HLT，CPU 进入 halted */ }
if(r == X86EMU_HIST_PERM)  { /* 访存权限失败，整步已撤销 */ }
if(r == X86EMU_HIST_BARRIER) { /* 外部副作用屏障，什么都没执行 */ }

r = x86emu_history_back(emu);                  /* 撤回最近一条 */
if(r == X86EMU_HIST_EMPTY) { /* 没有可退的历史 */ }

x86emu_history_disable(emu);                   /* 关闭，普通 run 行为不变 */
```

一条指令包含它的全部前缀；带 REP/REPNE 前缀的字符串指令（MOVS/CMPS/STOS
等）整体算一步。

## 2. 可以撤回的状态

历史保存的是**变化记录**，不是每步克隆整个 emulator，也不复制整页地址空间。

### 2.1 CPU 状态（定长前像）

每个历史条目保存一份定长的寄存器前像，撤回时整体还原：

- 通用寄存器 EAX/EBX/ECX/EDX、ESP/EBP/ESI/EDI、EIP（含 8/16/32 位别名）；
- EFLAGS；
- 段寄存器选择子、base、limit、acc（ES/CS/SS/DS/FS/GS）以及 LDT/TR；
- GDT/IDT base/limit、CRx、DRx；
- MSR 数组内容及其访问权限字节；
- 指令边界上的 halted（`_MODE_HALTED`）状态。

因此算术、分支、near call/ret、栈读写、MOVS/CMPS/STOS 等都能前进后退；
HLT 之后也能后退，再前进得到相同的寄存器与停止状态。

### 2.2 内存数据与访问属性（稀疏前像）

内存只记录**本步实际触碰过的字节**，每个触碰位置保留旧数据字节和旧属性
字节各一个：

- 数据字节（`page->data`）；
- 完整属性字节（`page->attr`），即权限位、`VALID`、`ACC_R/W/X`、
  `ACC_INVALID` 一并还原。读和取指只改属性，这些变化同样被记录，撤回时
  不会只把数据写回去而漏掉访问位；
- `x86emu_mem_t.invalid` 标志随每步前像保存。

同一字节在一步内被多次改写（例如一条 REP 反复写同一存储，或两个客体页
映射到同一段宿主存储）时，只保留**第一次触碰时的旧值**，撤回按记录逆序
恢复，最终得到真正的指令前内容。撤回直接写内部存储，不走公共写接口，因此
不会额外制造写访问记录。

### 2.3 页的物化与外部映射

- 某步才被惰性物化的稀疏页，撤回后恢复成**未物化**状态（释放库内分配的
  属性/数据数组）；
- 通过 `x86emu_set_page()` 安装的外部映射按**原位**恢复：撤回只还原被
  改动的字节和属性，或把“此前不存在、本步才映射”的页拆除，不会把外部
  缓冲区替换成库内分配的副本。

### 2.4 权限失败的事务语义

访存权限失败按调试事务处理：报告 `X86EMU_HIST_PERM`，撤销这一整步暂存的
全部改变，不把半条指令发布到历史里。REP 先写了若干字节才碰到不可写位置
时，寄存器（如 CX/DI）、已写字节、VALID/访问位、invalid 标志都恢复到指令
前；此前已成功提交的步骤仍然可以继续后退。这是调试入口自己的约定，不改变
普通 `x86emu_run()` 的错误语义。

## 3. 外部副作用屏障

下列指令可能观察或改变宿主，在**调用任何处理器之前**就返回
`X86EMU_HIST_BARRIER`，CPU 和内存保持步进前状态，不会先产生副作用再假装
撤回：

- 端口 I/O：`IN/OUT`（立即数或 DX）、`INS/OUTS`；
- 外部中断：`INT n`、`INT3`、`INTO`、`INT1/ICEBP`，以及指令执行中挂起的
  软件/故障中断；
- `CPUID`、`RDMSR`、`WRMSR`、`RDTSC`、`RDPMC` 等会调用已安装处理器或
  读取时间戳的指令。

屏障通过只计数、不做 I/O 的回调验证：回调永远不会被调用，端口统计也不变。

## 4. 分支与历史失效

- 后退到某条边界后修改**普通寄存器**再 `step`，会形成一条新分支；被放弃
  的旧“未来”立即释放，不能再用于恢复。
- 历史期间通过官方 setter 更换映射、权限或处理器（`x86emu_set_page`、
  `x86emu_set_perm`、`x86emu_set_*_handler`），以及 `x86emu_reset()`、
  `x86emu_run()`、公共内存读写（`x86emu_read_*`/`x86emu_write_*`）和
  `x86emu_reset_access_stats()`，都会让已有历史失效并释放记录。
- 调试期间不允许调用者直接改内存或内部指针；只允许在指令边界修改普通
  寄存器。需要观察内存时使用 `x86emu_history_peek()`。

## 5. 无副作用观察：x86emu_history_peek

```c
void x86emu_history_peek(x86emu_t *emu, unsigned addr, unsigned len,
                         unsigned char *data, unsigned char *attr);
```

把一段范围的数据字节和属性字节复制到调用者缓冲（任一缓冲可为 `NULL`）。
它不改变任何访问位、不物化页；尚未分配的字节返回 `0xff` 和该页默认属性。

## 6. 统计接口

`x86emu_history_get_stats()` 返回 `x86emu_history_stats_t`：

| 字段 | 含义 |
| --- | --- |
| `enabled` | 可逆模式是否启用 |
| `depth` | 当前保留的历史条目数 |
| `data_bytes` | 当前保留的数据字节前像总数 |
| `attr_bytes` | 当前保留的属性字节前像总数 |
| `page_events` | 页物化/映射类变化记录数 |
| `steps` | 累计 step 尝试次数 |
| `perm_fails` | 因权限失败回滚的步数 |
| `barriers` | 在屏障处停止的步数 |

前像计数只随实际触碰的字节增长：额外映入 1 MiB 但完全不访问时，一条两字节
写入不会让这部分前像变大；后退释放条目时，保留的字节计数随之下降。

## 7. 明确不支持/不进入回放状态的内容

- 日志缓冲（`x86emu_log` 等）与墙上时间、真实 TSC 不进入可回放状态；
- 浮点与 SIMD 指令不在要求支持的可逆子集内；
- 启用时若已安装自定义 memio 或 code handler，`x86emu_history_enable()`
  直接失败；
- 关闭模式后，普通 `x86emu_run()` 保持原有行为，不受历史机制影响。

## 8. 头文件接口一览

见 `include/x86emu.h`：

```c
int  x86emu_history_enable(x86emu_t *emu);
int  x86emu_history_disable(x86emu_t *emu);
int  x86emu_history_step(x86emu_t *emu);
int  x86emu_history_back(x86emu_t *emu);
void x86emu_history_peek(x86emu_t *emu, unsigned addr, unsigned len,
                         unsigned char *data, unsigned char *attr);
void x86emu_history_get_stats(x86emu_t *emu, x86emu_history_stats_t *stats);
```

契约测试见 `test/history_contract.c`，经 `baseline/contract.h` 的
`contract_add` 注册到 `instructions`、`memory`、`barriers`、`branching`
四组，由 `baseline/run.sh target` 构建并校验。
