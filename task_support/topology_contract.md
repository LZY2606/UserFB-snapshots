# 周期纹理拓扑接口

生产新增src/include/texture_topology.hpp与src/lib/texture_topology.cpp；CMake库源列表同步。wfc.hpp声明：
```cpp
struct TopologyProjection {
 unsigned out_width, out_height, pattern_size;
 bool periodic;
 std::vector<uint8_t> foreground;
 std::vector<unsigned> required_pixels;
};
struct TopologyOptions {uint64_t nodeLimit=100000;};
enum class TopologyStatus {success, impossible, limit};
struct TopologyStats {
 uint64_t decisions,backtracks,topologyPasses,projectedPixels;
 uint64_t forcedArticulations,windingBans,peakTrailEntries;
};
struct TopologyResult {
 TopologyStatus status;
 std::optional<Array2D<unsigned>> patterns;
 std::vector<uint8_t> mask;
 TopologyStats stats;
};
template<class T> struct TopologyImageResult {
 TopologyStatus status;
 std::optional<Array2D<T>> image;
 std::vector<uint8_t> mask;
 TopologyStats stats;
};
```
WFC增加TopologyResult run_topology(const TopologyProjection&,const TopologyOptions&,int seed) const；OverlappingWFC<T>增加TopologyImageResult<T> run_topology(const T& foregroundColor,const std::vector<std::array<unsigned,2>>& required,const TopologyOptions&,int seed) const。required中的坐标是{x,y}；模板只要求T满足原模型要求与相等比较。它从实际提取的图案构造同一projection，再调用WFC新入口、复用原to_image，不另做合成器。原API与同一对象原RNG状态均不变。

先只支持双轴周期输出，3<=宽高<=256，1<=N<=min(宽,高)，波尺寸等于输出尺寸。projection.foreground按pattern*N*N+dy*N+dx排列，取值0/1，长度必须等于图案数*N*N。required_pixels是非空的物理像素行主序编号数组，重复允许并去重，所有指定像素必须前景。非法描述符抛invalid_argument且不改对象；nodeLimit=0返回limit。当前wave所有已有禁用，包括尚在propagator队列里的变化，都属于不可撤销的根约束。

物理像素(x,y)的候选前景/背景域，等于所有覆盖该像素的锚点中尚允许图案在对应局部位置给出的0/1集合之交。覆盖按模输出尺寸算，不能只看图案左上角、把多个覆盖当多个物理顶点，或用集合之并。空域矛盾，域缩小后反禁每个覆盖锚点中不匹配的所有图案；再进入原四向兼容传播。成功的图案赋值经所有覆盖贡献重建时必须一致。

对最终前景像素构造无向四邻图，周期边也是真实边，所有前景必须在一个非空连通分量内。给有向右跨缝边(W-1,y)→(0,y)标整数位移(1,0)，向下跨缝边(x,H-1)→(x,0)标(0,1)，反向取负；普通内部边标(0,0)。任意闭合游走把这些位移相加得到绕数。所有闭合游走生成的Z²子群必须恰为Z*(1,0)：允许可缩小环，至少有一个横向生成元，不允许任何纵向或斜向绕圈。跨缝的树没有闭环，不能当作有效横环；两条不连通横环也不合法。完整前景图会有纵向环，应拒绝。

每个传播不动点必须执行这些可观察的拓扑推论，而不是只在叶子检查：(1)在可能前景图中，从必选前景所在分量剔除所有不可达的可选前景；多个必选分量不可互达则矛盾。(2)删除某可选割点会使至少两组必选前景断开，则把该点强制为前景。(3)必选前景图出现纵向非零绕数则矛盾；对每个可选像素，若加入它及其与必选邻点的边会立刻形成这种禁环，则去掉它的前景。(4)可能前景图的整数绕数子群不包含(1,0)，则本支不可能成功。必须用整数位移环信息，不能只记访问/接缝布尔值。图上推论与像素投影、原图案邻接传播交替到不动点。

上述是必要剪枝，不要求在一个传播步里实现全部拓扑约束的广义弧一致性。还不确定时，使用现有权重/熵选择方式作有穷分支搜索，矛盾则换尚未尝试候选，不靠换种子重启。decisions统计实际尝试的候选分支数并由nodeLimit限制；回溯不退回此计数和工作统计。达到额度时limit、无输出；只有搜索穷尽才impossible、无输出。success时patterns是拥有数据的原尺寸锚点赋值，mask是WH项、与图像前景色逐项相符；其他状态patterns/image为空、mask为空。固定模型、根状态、约束和seed，同一构建重复可再现；三种返回都保留原WFC、原队列及RNG。空图案域立即判不可能，不能以统计数代替实际遍历。

搜索采用可撤销变化记录：Wave的候选/熵/矛盾状态和Propagator的兼容计数/待处理队列均应正确恢复；拓扑图可以每次重建，不要求动态连通库。不能在每层保留一份全图快照，或建像素数平方的可达矩阵。一次拓扑分析的图扫描应随像素与四邻边线性增长，割点用共享遍历，不为每个像素做一次全图BFS；加点禁环可用带整数位移的森林/等效算法。投影/反禁工作随实际覆盖关系增长，工作存储与根候选数及覆盖关系线性增长。peakTrailEntries报告真实变化记录峰值；projectedPixels是实际访问的物理像素域次数，topologyPasses是图推论轮数，forcedArticulations和windingBans是对应产生的新增像素域剔除次数，backtracks是放弃已尝试分支次数，不能用配置值代替工作计数。

测试小例子需要独立枚举全部原图案赋值，而非只枚举像素并假定能由原图案生成。明确展示割点与禁环反禁至少各一次，并有首个选择无解但同根另分支有解的见证；用实际工作记录/观察接口说明分支，不以更换seed重启充数。两类几何同样像素计数而绕数不同的输入必须区分。示例由N>=2的样本生成至少16×12结果，PPM为P6、RGB仅0或255的灰阶掩码，stats.txt记录计数；颜色1映成255、其他色映成0。示例结果仍由模型的新图像入口生成，不能直接画一条横线当输出。所有新增材料只用C++17标准库。
