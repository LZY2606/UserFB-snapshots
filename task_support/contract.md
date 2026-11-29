公开头 opennurbs_shell_orient.h 包含 opennurbs.h 和 <vector>，声明：
```cpp
struct ON_ShellOrientationReport {
 std::vector<int> face_shell, parent, depth;
 std::vector<double> signed_volume;
};
bool ON_OrientBrepShells(ON_Brep&, double tolerance, int max_depth,
                       ON_ShellOrientationReport&, ON_TextLog* = nullptr);
```
opennurbs_shell_integrals.h 声明 `bool ON_EvaluateShellFace(const ON_BrepFace&, double u, double v, ON_3dPoint&, ON_3dVector&)`；实现放对应 .cpp。返回原域参数处位置及按 m_bRev 定向的 Su×Sv，不归一。输出失败不动。该小入口供调用方和积分路径共享真实面求值，必须由新积分模块定义并实际使用。

输入为非空、紧凑的BRep，拓扑、曲线和几何有效，允许面 m_bRev 彼此不一致；每条edge恰有两条trim、每顶点link为单圈，壳可定向。每面 FaceIsSurface，底层 ON_NurbsSurface，两轴次数1至3、夹持非周期、无奇异边、正有限权、权比不超过1e4；内部节点重数至多次数。曲面参数域任意。所有面独立浸入、壳嵌入且互不相交/相切，这两项是输入保证，不要求检测自交。不同壳最小间距至少模型包围盒对角线的1e-3。坐标绝对值≤100；每壳体积绝对值≥其包围盒对角线立方的1e-8。不要要求壳凸或各壳包围盒互不相交。面可以和其他face共享surface；任何几何、参数、edge/trim/loop/vertex索引及容差不修改。

tolerance须有限且在[1e-10,1e-4]，max_depth在[1,20]。从各个非空原节点矩形开始自适应积分；禁止把整面跨窄节点区间统一固定采样。正向体积为 1/3∫(S-o)·(Su×Sv)，o取本壳附近的平移参考以控制消减。包含测试用真实曲面上的广义绕数积分 1/(4π)∫(S-q)·(Su×Sv)/|S-q|³，在另一壳上的点q判其是否在该壳内部。必须从已统一且按体积确定朝外的壳计算绕数；不能拿不一致的原面方向直接求和。积分须能按误差细化，并对深度/2000000子域预算耗尽、非有限值或无法可靠区分0与1明确返回false；不能把未收敛当成外部。允许其他具有同样误差控制、直接对有理曲面工作的积分方法。目标体积误差≤tolerance×本壳对角线³，绕数绝对误差≤tolerance。包含判定对非凸壳同样成立；包围盒只可作外部排除，不能作肯定包含。可用独立高精度收敛结果核对，不要求给出形式化区间证明。

先从trim配对恢复每个连通壳的面向一致性，再确定每壳几何外向、包含森林和深度。shell编号按该壳最小原face编号递增，face_shell按原面编号排列；parent是最近的直接外层壳，外根-1；depth外根0。最终偶深度壳朝外，奇深度壳朝其几何内部，signed_volume带最终符号。成功后IsSolid为true、SolidOrientation为+1，表示整体材料的外向边界，不是每个分量都几何朝外。FlipFace语义及已存analysis/render/preview mesh的绕序和法线必须同步，重用面的几何不变；不要直接只改m_bRev或只设缓存。返回报告拥有独立数据。失败整份BRep及旧报告不动；成功重复调用幂等，写读3dm后仍可再次恢复。拒绝信息可写log。
