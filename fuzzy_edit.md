# 可编辑模糊摘要 `fuzzy_edit`

`fuzzy_edit.h` / `fuzzy_edit.c` 是原 ssdeep 流式库（`fuzzy.h` / `fuzzy.c`）的
可选增量 companion。它在内存中维护一份**可拼接、可拆分的字节缓冲区**及其
可组合摘要；每次 `fuzzy_edit_splice` 之后，`fuzzy_edit_digest` 输出的字符串
与“从空 `fuzzy_new` 开始，把当前完整字节喂给 `fuzzy_update`，再用相同
flags 调 `fuzzy_digest`”逐字相同（四种 flags 组合都成立）。输出仍然是
原来的 `blocksize:component1:component2` ssdeep 字符串，不引入树根哈希。

原有的流式接口、命令行 `ssdeep`、`sanity/run.sh` 的基线与 `edit_dist`
九个旧用例均未改变。

## 1. API

```c
struct fuzzy_edit *fuzzy_edit_new(const unsigned char *data, size_t length);
void               fuzzy_edit_free(struct fuzzy_edit *self);
size_t             fuzzy_edit_size(const struct fuzzy_edit *self);
int                fuzzy_edit_splice(struct fuzzy_edit *self,
                                     size_t offset, size_t removed,
                                     const unsigned char *insert,
                                     size_t inserted);
int                fuzzy_edit_digest(struct fuzzy_edit *self,
                                     char *result, unsigned flags);
void               fuzzy_edit_stats(const struct fuzzy_edit *self,
                                    uint64_t *raw_bytes,
                                    uint64_t *node_visits);
```

- 每份缓冲区上限 `FUZZY_EDIT_MAX_LENGTH = 8 MiB`。构造时复制输入，调用方
  之后即可释放原指针；`length == 0` 时允许 `data == NULL`，非零长度不允许。
- 一次 splice 用 `inserted` 个字节替换编辑前区间 `[offset, offset+removed)`；
  `offset` 可以等于当前长度（末尾插入），`removed` 可以为 0（纯插入），
  也可以删到空。空插入允许 `insert == NULL`。
- 越界、长度溢出/超过 8 MiB、非零长度配空指针、未知 flags（只允许
  `0`、`FUZZY_FLAG_ELIMSEQ`、`FUZZY_FLAG_NOTRUNC` 及其组合）一律失败：
  构造返回 `NULL`，splice/digest 返回 `-1`。所有参数校验都在任何状态修改
  之前完成，因此失败时原文与已缓存摘要不变；digest 失败不写 `result`。
- `fuzzy_edit_free(NULL)` 安全。除 `free` 外，`self` 与输出指针由调用方
  保证有效。
- 线程安全、撤销历史、磁盘持久化均不提供（任务也不需要）。

完整用法见 `fuzzy_edit_example.c`，它同时把每一步的四种输出与原始流式
接口对照。

## 2. 为什么增量维护可以做到逐字等价

ssdeep 的分块点由两个局部机制决定：

1. **滚动哈希** `roll_state`（Adler 风格 h1/h2 + 移位异或 h3）。把
   `roll_hash` 的递推式按“最近 7 个字节”展开后，`roll_sum` 在位置 p
   只依赖窗口 `[p-6, p]`（不足 7 字节时前面补零），与更早的历史无关。
   因此某个块尺寸阶梯 i（`BS(i) = 3 << i`，i = 0..30）在位置 p 是否
   触发，是该 7 字节窗口的**局部谓词**。
2. 每个阶梯上下文里的 FNV 式 6 位哈希 `sum_hash(c,h)=sum_table[h][c&0x3f]`
   是一个只有 64 个状态的有限状态转换器；一次触发后按原规则把 `h`
   重置为 `HASH_INIT`（前 63 个输出字符内），`halfh` 只在前 32 个字符
   内重置。

原流式实现里的懒 fork（`bhend`）与降阶（`bhstart`/`rollmask`）只是在线
选择“最终 digest 用哪两个相邻阶梯”的簿记；被保留的上下文状态与“每个阶梯
从字节 0 独立演化”的结果完全一致（fork 时从父上下文克隆当前哈希，恰好
等于该阶梯独立进程在同一位置的状态）。因此本实现维护 **31 个互相独立
的阶梯事件序列**，在 digest 时用与 `fuzzy_digest` 相同的长度估计、
`dindex < 32` 回退选择 `bi`，再逐行复制 `fuzzy_digest` 的格式化与
`memcpy_eliminate_sequences` 逻辑。该“独立阶梯模型 + 相同选择/格式化”
已经过数千组对照（全部 256 个常数字节、多种长度到 8 MiB、480 组随机
splice 序列、四种 flags）与真实 `fuzzy.c` 流式输出逐字比对，并由
`sanity/edit_cases.c` 与库外慢参照持续验证。

## 3. 数据结构与“摘要合并”

### 3.1 字节绳（AVL rope）+ 可组合 FNV 映射

当前字节保存在一棵 AVL 平衡二叉绳中：

- 叶子节点 `fe_leaf` 持有至多 `FE_BLOCK = 1024` 字节的数据、该叶子内
  每个阶梯的触发位置数组（`evblob` + 每级偏移 `evoff[32]`），以及
  FNV 摘要映射。
- 每个节点（叶子与内部节点）都保存：
  - `size`：子树字节数；
  - `map[64]`：把该段字节从任意起始状态 s 处理后的 64 状态变换，
    即 `map[s] = FNV(segment, s)`；
  - `ev[31]`：子树内每个阶梯的触发事件总数。
- 叶子还为每 64 字节子块保存一份 `sub[16][64]` 映射。

映射是**可组合摘要**：相邻两段 A、B 的拼接变换为
`map_AB[s] = map_B[map_A[s]]`（`fe_map_compose`）。于是任意区间
`[lo,hi)` 从 `HASH_INIT` 开始的块哈希可以用 O(log n) 个树节点上的
映射应用得到，不需要重读区间字节；只有落在 64 字节子块之外的残余
片段（每次区间查询至多两段、每段 < 64 字节）才直接逐字节扫描并计入
`raw_bytes`。叶子内 64 字节子块的映射使这些残余也保持很小。

### 3.2 每级触发事件索引

叶子扫描一次字节（同一遍里更新 64 状态映射、滚动哈希和 31 级谓词），
记录该叶子内所有触发位置。内部节点的 `ev[i]` 是子树计数之和。据此：

- 某级的总事件数（决定 `dindex = min(E,63)` 与最终 `bi` 选择）是根
  上的一个聚合计数，O(1)；
- 第 k 个事件的全局字节位置用计数下降定位，O(log n)；
- 取某级前至多 64 个事件用剪枝的中序遍历（`ev[i]==0` 的子树整棵跳过）。

### 3.3 一次 splice 的增量流程

1. 校验参数与 8 MiB 上限（全部在修改前）。
2. 在旧绳上按偏移 `offset` 做 AVL split 得到 A 与 `tmp`；若切点落在
   叶子内部，把该叶子切成前缀/后缀两片，事件位置随字节切片平移
   （已算好的触发判定对未改动字节仍然有效）。
3. 从 A 尾部取至多 7 字节作为种子，把插入段构建成一棵平衡新绳 I
   （新叶子在同一遍扫描里建立映射与事件；首个叶子用 A 的尾部窗口
   播种滚动哈希，后续叶子用插入段自身前 7 字节播种）。
4. 对 `tmp` 在 `removed` 处第二次 split 得到 M 与 B；递归回收 M
   （被删除的叶块/内部节点按回收数付费）。
5. `join(A,I)`、`join(AI,B)` 用 AVL join 拼回并在回绕路径上重算
   `size/map/ev/height`。
6. **右接缝修复**：编辑后新接缝 `seam = offset + inserted` 处，
   B 的前 7 个字节的滚动窗口可能包含新插入字节；这 7 个字节可能
   跨过多片极小叶子（连续 split 会产生 1 字节叶子）。`fe_rebuild_seam_walk`
   在组装后的根上剪枝遍历与窗口 `[seam, seam+7)` 相交的叶子，对每片
   用从根中取出的真实前导 7 字节重新扫描事件表，并在回绕路径上刷新
   聚合。左接缝一侧的新插入叶已在构建 I 时用 A 尾窗口正确播种；A
   末尾 6 个位置的窗口只含 A 自身字节，切分继承的事件仍然有效。
7. `fe_finalize` 用根计数选定 `bi`，并为 `bi` 与 `bi+1` 两个上下文
   重建缓存：沿该级前至多 64 个事件，用区间映射计算每个 piece 的
   FNV 字符以及普通/半长哈希的合并后缀（严格复刻原上下文在第 32/64
   个事件后的不重置规则），同时取末尾 7 字节计算终态 `roll_sum`。
8. `fuzzy_edit_digest` 只对缓存的两个上下文执行与 `fuzzy_digest`
   相同的格式化（含 ELIMSEQ/NOTRUNC 与零滚动和回退），不访问树、
   不读原文字节。重复查询（含四种 flags）只做字符串格式化，计数
   不变（测试对此有显式断言）。

读一次摘要不会改变任何摘要状态；下一次编辑的结果与“未查询过”一致。

## 4. 空间复杂度

- 字节数据本身：O(n)，且只保留**当前**字节的一份拷贝；不保存每次编辑
  的整份历史，也不为每个可能的编辑位置预算答案。
- 树节点数与叶块数均为 O(n/1024) 量级（极小叶子受每次编辑切分影响，
  但每叶至少 1 字节，节点总数仍为 O(n)；AVL 高度 O(log n)）。
- 每个节点固定开销：两个指针、`map[64]`（64 字节）、`ev[31]`
  （124 字节）等；每个叶子另有 16 个 64 字节子块映射（1 KiB）与
  事件位置数组（事件总数对良性数据约为每字节常数级，最坏按
  31 个阶梯计仍为 O(n) 个 `uint16_t`）。
- 8 MiB 上限下实际常驻内存为数十 MiB 量级；无磁盘/网络依赖。

## 5. 工作量与计数位置

`fuzzy_edit_stats` 返回从 `fuzzy_edit_new` 开始的**累计真实计数**。
测试在一次 splice 与其后四种 digest 查询前后各取一次计数，用差值
核对任务给定的界限（`n` 取编辑前后长度最大值，`k=inserted`，
`r=removed`）：

```
raw_bytes   增量 <= k + 65536
node_visits 增量 <= 256*(1+ceil(log2(1+ceil(n/1024))))
                  + 16*ceil((k+r)/1024)
```

### `raw_bytes`（被读取并用于计算摘要的原文字节次数）

在以下位置累加，同一字节被多次扫描就计多次；一次加载同时更新多个
状态（64 个映射状态、滚动哈希、31 级谓词）只计该字节一次：

- 构造与新插入叶的合并扫描：每片叶子的 `len` 计一次
  （`fe_leaf_build_summary`）；播种用的前导 ≤7 字节按实际喂入长度
  另计。
- 叶子切分时为切片重建映射的扫描（`fe_leaf_rebuild_map`，至多涉及
  两个切点叶）。
- 接缝窗口修复对相交叶子的事件重扫（`fe_leaf_rebuild_events`）与
  前导窗口拷贝（`fe_range_copy`）。
- `fe_finalize` 中区间哈希对 64 字节子块残余片段的直接扫描
  （`fe_range_apply` 叶分支）以及末尾 7 字节滚动状态提取。
- 四种 digest 查询为纯格式化，**不增加** `raw_bytes`。

`k` 个插入字节在新叶扫描中恰好计一次（映射与事件同遍完成）；其余
重扫被约束在接缝附近的常数个 1 KiB 叶块与少量子块残余内，65536 的
余量对应约 64 个 1 KiB 块的预算。删除本身不重读被删字节。

### `node_visits`（为定位、摘要计算、拆分、拼接、平衡或回收而访问的
结构节点，重复访问重复计）

计数点包括：

- AVL split/join/balance/旋转与 `fe_recompute`：每个进入的节点、
  每次聚合重算各计一次；
- 回收被删子树：`fe_free_tree` 每个释放的节点计一次（删除按被回收
  的叶/内部节点数付费）；
- 构造平衡树时每个新建内部节点经 `fe_node_new_internal`→
  `fe_recompute` 计一次，每个新叶在构建摘要时计一次；
- 区间映射查询 `fe_range_apply`、区间拷贝 `fe_range_copy`：每个
  进入的树节点计一次；
- 事件定位 `fe_event_kth`（每级 O(log n)）、事件收集
  `fe_collect_walk`（剪枝后只走含事件的子树与前 64 个事件路径）；
- 接缝修复遍历 `fe_rebuild_seam_walk`（按窗口范围剪枝，只访问
  接缝附近 O(log n + 窗口内叶数) 个节点）及其回绕聚合。

复杂度结构：定位与对数路径重算是 O(log(n/1024))；编辑跨度内新建/
回收的 1 KiB 叶块数是 O((k+r)/1024)；digest 阶段只重建选中的两个
上下文（每级至多 64 个事件 + 常数次区间查询），与总长度不成正比，
且结果被缓存——四种 flags 查询和随后的重复查询不再访问任何树节点。
题给公式中的对数项系数 256 与每千字节编辑块 16 次访问是宽松上界；
在 `sanity/edit_cases.c` 的 work 组（1/2/4/8 MiB、固定种子 LCG 与
长零串、等长替换/前端插入/大片删除再插回）中实测差值均显著低于
界限（例如 8 MiB LCG 的 4096 字节等长替换约 `vis+≈2941 / 限 3968`、
`raw+≈9592 / 限 69632`；262144 字节插回约 `vis+≈3827 / 限 12032`
量级；1 字节极限编辑在 ~8 MiB 下访问比最高约 0.82）。这些数字是
运行时由计数器打印的实测值，不是用常数代替工作量分析。

## 6. 构建与测试

- `bash sanity/run.sh baseline`：只跑原有流式基线与 `edit_dist`
  九个旧用例（起始行为）。
- `bash sanity/run.sh target`：编译新模块与 `sanity/edit_cases.c`
  （固定包装 `sanity/harness.c` 依次调用 `compat`、`splices`、
  `boundaries`、`work` 四组并经 `CHECK_CHECK` 断言），通过
  `sanity/check-output.sh` 校验四组输出，然后运行原流式基线与
  `edit_dist` 测试，最后打印 `SSDEEP_EDIT_TEST_OK`。
- 自动化构建清单 `Makefile.am` 已把 `fuzzy_edit.c` 加入
  `libfuzzy_la_SOURCES` 与 Windows DLL 源列表 `fuzzy_dll_SOURCES_`，
  把 `fuzzy_edit.h` 加入 `include_HEADERS`；`fuzzy_edit_example.c`
  作为 `noinst_PROGRAMS` 示例并加入 `EXTRA_DIST` 与 Windows 打包
  拷贝列表。
- 全部实现、测试、示例均为 C99 + 标准库（`fuzzy_edit.c` 额外复用
  原库自带的 `sum_table.h` 常量表以保证哈希逐位一致），不引入运行期
  下载或服务依赖。

## 7. 已知边界

- 单缓冲区 ≤ 8 MiB；更大的合法调用直接失败，不做截断。
- 非线程安全；多线程使用需调用方自行加锁。
- 不提供撤销历史与持久化；需要时可由调用方在编辑前后自行保存
  `fuzzy_edit` 之外的字节副本（API 不暴露内部原文指针）。
