# 输出分量切片接口

C++17，命名空间 M4，新生产文件 src/HLSLComponentSlice.h/.cpp：

```cpp
struct SliceRequest { std::string entry; unsigned returnMask = 15; };
struct SliceResult {
    std::string hlsl, glsl, error;
    size_t removedStatements = 0, specializedFunctions = 0;
};
bool GenerateOutputSlice(HLSLTree* source, const SliceRequest&, SliceResult&);
```

source 是现有 HLSLParser 解析的树。入口返回 float/float2/3/4，只有 in 参数，mask 的低位依次表示 xyzw（标量用位0）。mask 非零且无超出返回宽度的位。入口名、类型、参数与 semantic 保留；未选择的返回分量定义为0。hlsl 是可由现有解析器重新解析的 legacy HLSL；glsl 来自既有 GLSLGenerator 的 fragment/Version_140 生产路径。不得把原输入直接过滤成文本或使用另一套 Shader 解析器代替 typed AST 分析。实现可以增加内部分析/改写模块。

支持 float 标量及2/3/4向量、bool/int标量控制值、普通局部/全局变量、构造器、标量广播、swizzle读取及无重复分量的局部swizzle写入；+ - * /、比较、逻辑短路、条件表达式、普通及复合赋值；if/else、for、break/continue、提前return、discard；非递归helper（包括真实重载、普通in/out/inout标量或向量参数）。无数组、结构、矩阵、资源对象、内建调用、全局初始化副作用或递归。读值均已初始化、执行终止且无除零。输出实参是局部变量或无副作用的swizzle，一个调用内多个输出实参不重叠；不用规定未定义的别名行为。非只读的全局变量写入始终可观察。

分析从选中返回分量和副作用开始，按绑定身份而非同名字符串追踪：
- 局部分量覆盖杀死旧定义，读改写必须保留其真正读集合。局部同名遮蔽不得串用。构造器、广播及swizzle按分量映射；逐分量算术按实际读取传播。
- 循环后仍活跃的值、回边携带值、break/continue和提前return共同决定活跃性，须求稳定解。保留使可观察计算或副作用发生的条件与次序；死分支可以整体删除，不能任意把仍活跃的计算挪出分支、短路或循环。
- 按已绑定的被调函数及该调用需要的返回/out/inout分量形成需求上下文，同需求复用；不能把所有调用的需求简单并成全量后放弃切片。同一个helper只取.x和只取.y时，应能产生不同版本，删掉各版本独有的死纯调用。函数参数形状可保留，死输入实参用同型零替代，但先保留实参中可观察的副作用。out不依赖旧值，inout只传播仍真正需要的旧分量。副作用helper即使返回值不用也必须留下；纯helper只服务死值时必须消失。
- 入口外不可达的旧函数/全局声明须消失。不能仅把最后输出清零而保留整条死值链，也不能只改hidden顶层标记。活跃表达式不要求代数折叠或常量传播；死返回分量在各return处置零，不得残留其原来的纯调用。

结果拥有全部字符串。分析、失败和成功都不改source的节点、链、类型、绑定、semantic和hidden状态。可在独立树上生成，不能借原树暂改再假定所有退出都会恢复。相同请求确定性输出，不同请求/设备交错不串状态。空指针、缺入口、非法mask、可达的不支持节点/类型及递归返回false，清空hlsl/glsl和两个计数，error含原位置及原因；入口外不可达的不支持代码不妨碍请求。失败后仍可再次使用原树。

removedStatements计源树中局部声明或表达式语句的身份：在任何最终可达版本都无对应执行语句才计一次，不把只零化的return、隐藏的整函数、生成的临时语句计入。specializedFunctions计最终发出的非入口helper版本数。统计需由实际重写结果产生。必须至少能删掉直接死局部、被覆盖旧定义、仅供死返回分量的纯helper链；复杂结构允许保留对分析精度无关的包装，但不能把整循环或整helper作为不可分析黑盒。

## 新材料

新增 checks/slice_target.cpp，包含 task_support/check.h，注册 valueflow、calls、compat 三组 task_cases/task_case_count，以TASK_CHECK做实际断言，不定义main。必须在真实解析及生成结果上检查死定义/调用消失，并实际执行生产生成GLSL的有限子集（小型C++执行桥即可），与原Shader或独立手算比较所选分量、全局写序列及discard结果；不能只测字符串或对原AST算值。数值逐分量先isfinite再比容差。至少覆盖覆盖kill、yx重排、循环携带值需多轮、循环内break/continue、提前return、同一helper两个需求上下文、out/inout、副作用实参、同名局部、重载、失败重试和原树不变。数值误差<=1e-5绝对加1e-5相对。

新增 examples/output_slice.cpp，接收输出目录，真实解析并切片一个含helper及循环的材质，写before.glsl、after.glsl及stats.txt（包含真实计数），展示选中分量保持且死helper消失。README说明支持范围与接口；实现、新测试及示例仅用C++17标准库。
