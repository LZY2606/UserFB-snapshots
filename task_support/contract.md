# 共享存储压缩接口与语义

新增 option `kGlslOptionCompactShared = (1<<1)`，仍调用 `glslopt_optimize`。第一版仅 OpenGL 目标 GLSL 430 compute；其他阶段/目标带此开关时返回失败结果并写明范围。无开关时不运行新 pass，保持原源码输出、反射和错误行为。输入为合法、有限、无共享数据竞争的 Shader，固定 local size；原子支持现有 uint 共享数组 atomicAdd/Exchange/CompSwap。普通图像/SSBO/算术及函数调用继续走现有管线，helper 内共享访问要在内联后参与分析。

共享对象限一维、正定长的 `shared uint name[N]`；全部原声明必须被识别，局部或 uniform 同名不会混入。其他 shared 类型、运行时长度或不支持的共享地址用法在打开开关时明确失败，不能成功后悄悄漏掉。数组下标保证有效；动态下标表达式、读取、写入和原子操作保持原位置和次数。允许编译器现有优化，不能靠关闭内联/通用优化，或把 pass 放在测试桥里替代。

## 统一的分析基准

在 `glslopt_lower_nir` 完成内联、仍有结构化 CFG 且尚未最终出 SSA 的生产 NIR 上分析；允许为分析先做必要 SSA 规范化，但不能先删除/重写用户屏障或共享访问再据其虚构生命周期。有效 cut 是执行作用域至少 Workgroup、含共享内存 AcquireRelease 语义且在已证明 workgroup-uniform 控制流下的执行屏障。GLSL `barrier()` 是候选；`memoryBarrierShared()` 单独不是 cut。不能以“所有常量条件都是一致”代替实际数据流证明。

至少识别常量、默认 uniform、WorkGroupID/NumWorkGroups 及其纯标量/向量运算的一致性，穿过局部赋值、helper 内联和循环携带值。LocalInvocationID/Index、GlobalInvocationID、shared/SSBO/image/texture读取及原子返回按可能不同处理。phi 的控制选择也须一致；循环里的条件 break/continue、提前返回或分歧分支可能使屏障不再是全组 cut。分析不确定就把该屏障保留在同一相位，不能为了节省空间改变执行或删除它。输入的实际屏障会合合法；未被证明的一致路径允许保守，列出的最小一致来源和普通结构化 uniform 循环必须识别。

为布局构造指令级 CFG，在每个有效 cut 的前后断开边，剩余图忽略边方向求连通分量，称为相位；保留被断开的有向边形成相位图。共享对象的访问相位包括所有 load、store、atomic 和尚未降低的 copy 的真实源/目的，不只读操作。对象占用集合包含访问相位，以及处在任意两个该对象访问相位之间的可达有向路径上的全部相位；同一访问相位到自身的非空回路也算，因此循环回边可扩大占用。两个对象的占用集合相交即干涉。这个有限图定义是布局契约，不能仅拿源码首末行、单线程SSA活跃性或只比较相邻阶段代替。未使用对象占用为空。

对象按 words 降序、原名逐字节升序处理，放入能与全部已放置干涉对象的半开区间不交叠的最低非负 word 偏移；不干涉对象可完全或部分重叠。word 为32位uint、对齐1。生成一块正定长 shared uint 后备数组，长度为所有原对象 offset+words 的最大值；没有共享对象则不生成。原变量名不可作为独立 shared 声明残留。动态 deref 的地址统一为 base+原索引，原子也用同一后备数组，名字避开所有用户声明。生成源码可被本库重新编译；不改 local size、图像 binding、屏障和可见副作用。

## 公开的拥有型查询

在 `src/glsl/glsl_optimizer.h` 增加以下接口及字段，整数均为 int：

```
struct glslopt_shared_desc { const char* name; int words; int offset; };
struct glslopt_shared_stats { int originalWords; int packedWords; int objectCount; int cutCount; };
int glslopt_shader_get_shared_count(glslopt_shader*);
const glslopt_shared_desc* glslopt_shader_get_shared_desc(glslopt_shader*, int);
const glslopt_shared_stats* glslopt_shader_get_shared_stats(glslopt_shader*);
```

成功开启时按原名升序列出全部原对象，名称/描述/统计由结果拥有，释放 context 后仍可读；切换多个 Shader 无共享状态。originalWords为原长度总和，packedWords为后备数组长度，objectCount为原对象数，cutCount为实际识别的静态有效cut数量；无对象时前三项为0。未开启、失败或空结果：count=0，stats及desc为空；越界desc为空。所有尺寸检查溢出并返回诊断，不用溢出截断形成错误布局。无需浮点统计字段。

新增非空生产 `src/glsl/shared_compaction.h`、`.cpp`，核心分析/布局/改写置于真实生产路径并把cpp列入原 CMake glsl_optimizer目标，公开查询必须可链接。固定消费者强制包含新头并调用新开关/查询；新头也被强制包含到新cpp编译。不得只靠新增测试自称引用了API。

## 检查和示例入口

新增 `task_tests/shared.cpp`，包含 `task_support/check.h`，无main，以task_cases注册phases/execution/compat三组，每组至少两个真实用例，成功返回0、TASK_CHECK记录实际断言。phases应覆盖线性阶段复用、动态索引、仅memory fence不复用、uniform分支/循环、含回边的占用扩大和保守分歧。execution用最小C++多invocation执行桥实际解释这些样例由生产库生成的GLSL；桥只须支持样例用到的语法，按屏障暂停/会合而非每lane整段跑完，并用不同lane推进顺序比较开关前后图像/SSBO和原子返回。独立预期应有非对称整数数据，至少一个错误复用便会改变纹素的回边例。桥属于验证，不增加为产品功能。compat覆盖非法shared类型、目标、名字冲突、原入口逐字输出和结果生命周期；不能只数声明或统计。

新增非空 `examples/shared_compaction.cpp`，编译链接生产库，可复用测试执行桥。运行 `shared_example OUTPUT` 时使用 `task_support/sample.h` 的Shader，经真实压缩编译并执行生成源码，写一张2x1浮点RGBA纹理，文本为首行 `SHARED_EXAMPLE 2 1`、后续8个按像素RGBA排列的有限数，不加其他token。同时核原Shader与压缩Shader的像素相同，失败退出非零。固定正常结果来自该小Shader的13/14红值及其余通道，脚手架只检查最小结果；其余图案在execution组自建。`task_support/check_example.cpp` 对每个分量先isfinite再比较，不允许NaN/Inf。

运行 `bash task_support/run.sh target`：清理本入口自身构建产物后重建真实库、新头/源、固定消费者、三组测试和示例；先固定API探针，再强制运行示例并核本次新产物，之后运行新测试并联跑无开关正常基线。源码中未附目标实现、目标测试或示例。`bash task_support/run.sh baseline` 仅是原有生产能力的正常探针，无“旧缺口必须永远存在”的要求。README补上开关范围与运行命令。
