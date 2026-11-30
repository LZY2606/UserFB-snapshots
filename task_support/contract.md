在 include/manifold/refinement_atlas.h 定义 `manifold::RefinementCorner`：`int sourceFace; bool quad; vec4 coordinates;`，从 manifold.h 提供：
```cpp
Manifold RefinePreservingSurface(int n) const;
size_t RefinementSourceFaceCount() const;
std::vector<RefinementCorner> GetRefinementCorners() const;
```
实现主入口和图谱状态放 src/refinement_atlas.cpp，加入真实生产库。n为1到16，其他值抛std::invalid_argument且输入不变。正常有效网格（含空网格）支持现有三角片和内部标记的四边片、锐边和属性缝。错误源保留原错误，不构造图谱。第一次调用把当前几何和光滑切向量作为拥有型原片来源；无切向量时记录线性片。n=1建立来源但不更改网格。之后重复此入口仅细化当前三角网，所有新位置都在原始片的复合根参数求值，不能在细化后的网格重算切向量重新拟合，也不能改成投影到源三角平面。

原片用当时GetMeshGL64的三角面编号命名。被GetHalfedges识别为一张四边片的两个原三角共用其中较小的编号，角次序沿该片边界按此编号的三角所定方向，坐标(x,y)=(coordinates.x,coordinates.y)，其余两个分量为0；三角片coordinates是对应原三角三个角的重心坐标，第四项0。每个当前面角都持有到一个原片的参数映射，共边两侧可以属于不同原片；输出map按当前GetMeshGL64的triVerts逐角顺序，长度为三角数×3，sourceFace/quad/坐标对应真实来源。三角片细分用子面重心复合根坐标，四边片保留二维参数嵌入。根片解析求值复用原有InterpTri实际使用的曲面公式，包括边上的极限、内部四边片和其两种三角表示，不能另写近似曲面。计数为不同根片数，不因再次细化增加；未持有图谱时计数0、map为空。输入、历史结果、返回map之间独立。

Subdivide已有的共边细分、逐角属性和meshRelation来源继续使用。顶点/面/属性的排序压缩以后，图谱仍须对齐当前真实面角，不能依赖排序前的下标。对属性沿用当前网格的标准插值，不把属性缝改成逐点均值。支持复制分叉和任意有限可逆仿射Transform/Translate/Rotate/Scale/Mirror：结果定义为先在原片求值再施加累计变换，尤其非均匀缩放不能先改原控制点再重新算欧氏旋转式片公式。负行列式继续遵守原有面反转与来源约定。共享的不可变根片可复用，分支的参数、变换和结果不能互相污染。CalculateNormals/SetProperties可以保持几何图谱，属性仍按其既有行为处理。

旧Refine、RefineToLength、RefineToTolerance和非仿射Warp/WarpBatch、Boolean/BatchBoolean及其运算符、Compose、Simplify、SmoothOut/SmoothByNormals都作为终止边界：它们先按旧行为作用于当前真实网格，所得结果不再持有原图谱。即使几何运算被优化成空操作，也不能继续用旧图谱覆盖这次操作。之后再次RefinePreservingSurface，以这个结果作为新的来源。GetMeshGL64不改变状态；用其重建Manifold不隐含恢复图谱。本次不增加档案/网格格式、并发编辑或粗化。不要求保留输入不支持的退化片，沿用原始库错误处理。位置及根参数必须有限；单位尺度下对独立原片参照位置误差≤1e-9。
