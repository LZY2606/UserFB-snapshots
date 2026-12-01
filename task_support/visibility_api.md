# 投影会话接口

在 vcg::tri 命名空间提供下列公开类型。接口约束，不包含生产实现。

- ProjectionFrame：四个 vcg::Point3d 字段 origin、u、v、depth；默认原点与正交 XYZ 轴。要求有限正交单位右手架（点积/长度容差1e-10）。投影 x/y 为 P-origin 对 u/v 的点积，深度对 depth 的点积，较小者在前。
- VisibilityVertex：uint64_t id；std::array<double,2> xy。
- VisibilityHalfedge：uint64_t id、origin、twin、next、cell。origin 指向顶点，cell=0 为无穷外域；twin 的 origin 等于自身 next 的 origin。每边恰两条反向半边，无悬挂边。外域可多环，next 仍有效。
- VisibilityCell：uint64_t id；std::vector<uint64_t> loops（每环首半边）；std::vector<size_t> stack（覆盖源面容器下标，从近到远，等深按下标）。loops[0] 为外环，其余为孔；无空栈有限胞元。
- VisibilityStats：std::vector<size_t> faces_read（本次读取源面几何/属性的有序去重集合）；uint64_t full_rebuilds、pair_tests、cell_splits、cell_merges，均统计真实工作。构造/reset 才可 full_rebuilds 非零；本接口没有 reset，update 必须为零。
- VisibilityOverlay：非模板生产类型，实际存有平面拓扑。const 方法 vertices()/halfedges()/cells() 分别返回 const std::map<uint64_t,相应记录>&；cell_count() 返回 size_t；covered_area() 返回 double（有限胞元面积之和）；stats() 返回 const VisibilityStats&。上述查询都在 projected_visibility.cpp 中定义并实际读取该会话状态；不是另一个展示对象。
- template<class Mesh> class ProjectedVisibility：构造 ProjectedVisibility(const Mesh&,const ProjectionFrame&)；void update(const Mesh&,const std::vector<size_t>& dirty_faces)；uint64_t version() const；const VisibilityOverlay& overlay() const；void export_mesh(Mesh& out,std::vector<size_t>& face_source,std::vector<std::array<std::array<double,3>,3>>& corner_bary) const。export_mesh 清空/替换 out，不修改源；source 与 out 别名应拒绝。模板负责真实VCG源/导出绑定，.cpp中的Overlay负责持续拓扑。

构造提交版本1，成功update包括空通知都递增1；空通知不读源面。胞元/顶点/半边ID从1单调分配，不复用；边界环坐标、覆盖栈均没变的胞元保留ID（环的起点及循环方向不作为变化）。未触及的平面拓扑记录保持身份。可见导出只输出各胞元stack[0]，投影内部不重叠，覆盖并集恰等于所有非退化投影面的并集；带孔胞元不能被扇形填孔。输出的三角内边可新增，边界不能越过已有分点。out 的源面下标、三个重心和面角WT一一对应；WT.N()是源面的纹理编号，WT.P()为源角插值。输出真实位置以重心插值，法线由VCG UpdateNormal重算，所有数值必须有限。输出可按来源面分别持有顶点，不要求把不连续层或跨源面属性焊在一起。

Mesh组件见 mesh.hpp，须同时支持同组件float坐标网格。三维坐标/WT有限，绝对值<=1000；每张活跃三角三维面积正，三个WT.N()相同且非负。可以开放、空间相交或重叠，无流形限制。投影面积为0的面忽略。源容器大小/连接固定，可有删除空槽及IsD切换；构造保存几何与属性快照。几何正交投影事件在单位尺度下非重合事件间距>=1e-7，精确共点/共边和共面等深仍支持。双精度坐标和重心误差<=1e-9，float网格放宽至1e-5。不要求病态近退化输入、bad_alloc原子恢复或并发写同会话。非法数据、尺寸变更或脏面越界抛std::invalid_argument，已提交拓扑/版本/ID不变。

update 的实际源面读取限于dirty以及其旧/新投影与别的活跃三角有正面积交叠的面。不能靠遍历全源、复制全安排、保留旧对象再完整重建来达到稳定ID。可读已缓存的空间索引/候选拓扑，不把全源扫描伪记成局部。faces_read 必须对应实际源读取，空通知为空。未通知的源变化不支持；源容器可比会话活得短，构造后不依赖源指针，update接收同槽布局的下一份网格。
