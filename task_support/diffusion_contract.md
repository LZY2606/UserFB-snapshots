# 面图扩散材质契约

这是明确的分片常量曲面输运模型，length=0仍在同一面内均匀搬移，不声明等于命中点局部BRDF的极限。几何来自绑定Scene，生命周期覆盖SurfaceDiffusion；配置和面ID列表在构造时复制。命名空间 hxa7241_minilight，新增两个头都自包含。

## 公共接口

DiffusionConfig：std::vector<std::size_t> faces；double length；Vector3f albedo；std::size_t rowCapacity。faces是Scene输入顺序面号，组内严格去重、组间不重叠；length有限非负，albedo每通道在[0,1]，rowCapacity>=1。

DiffusionRow：std::vector<std::size_t> faces（所属组原面号递增）；std::vector<double> probability（同长）；double residual。
DiffusionSample：std::size_t face；Vector3f position；double areaPdf、kernel。
DiffusionStats：std::size_t faces、adjacencies、coefficients、cachedRows；std::uint64_t solves。分别为所属组面总数、无向内边数、实际存储的稀疏矩阵非零系数个数、当前内部缓存响应行数、真实线性求解次数；不把内部稠密逆矩阵漏计到coefficients。

SurfaceDiffusion(const Scene&,const std::vector<DiffusionConfig>&)；bool contains(const Triangle*) const；DiffusionRow row(std::size_t entry) const；DiffusionSample sample(std::size_t entry,double select,double u,double v) const；double kernel(std::size_t entry,std::size_t exit) const；Vector3f albedo(std::size_t entry) const；DiffusionStats stats() const。未绑定到组的entry或越界抛invalid_argument；kernel对不同组的合法两面返回0。select/u/v是[0,1)的固定样本，sample按原面号累计probability选择，再在选中三角形真实面积上均匀采点。areaPdf=probability(j)/area(j)，kernel与kernel(entry,j)一致。sample/row/kernel查询不消费Random。

Scene新增const Triangle& getTriangle(std::size_t) const、std::size_t getTriangleCount() const；Triangle新增Vector3f getVertex(std::size_t) const；越界抛out_of_range。返回原生产对象，不另复制一份用于求交的场景。
RayTracer新增RayTracer(const Scene&,const SurfaceDiffusion&,int maxDepth)，继续由原getRadiance返回线性RGB；Camera新增void getFrame(const Scene&,const Random&,Image&,const SurfaceDiffusion&,int maxDepth) const；Image新增Vector3f getLinearPixel(int x,int y,int iterations) const，返回实际累计像素/iterations，坐标沿addToPixel，iterations>=1。越界/非法次数拒绝。

## 算子和拓扑

对组内三角面i，Ai为真实世界面积，ci为三顶点均值。仅完整共有两个精确坐标顶点的反向有向边连接两面，边长e，导通wij=e/|ci-cj|。顶点精确比较把正负零视为相同；不做近邻焊接，部分重叠边不连接。组的开边是零通量。非有限或零面积面、同向共有边、三面及以上共有一边、重合导致中心距离0均在构造时拒绝；组只使用其中的面，与组外面不连。允许折叠、开边、多连通分量；不连接的分量之间概率严格为0。

Mii=Ai；Lii=sum_j wij，Lij=-wij；B=M+length²L；F=B^-1 M。F行和为1、非负，Ai Fij=Aj Fji，因此Kij=Fij/Aj=Kji。必须保留面积因子，不能把B^-1行直接归一化当F。正常尺度下行和、面积守恒和核互易的绝对加相对误差目标2e-9，row.residual是求解Bz=e_i的相对无穷范数残差，<=1e-10。不得按固定邻域截掉长程响应。零尺度F=I。每组内部最多rowCapacity个响应行，替换缓存后重新查询仍正确；构造和算子存储稀疏，内部空间O(n+edges+rowCapacity*n)，不预计算全逆。失败不得发布部分构造对象。单线程即可。

## 路径语义

新重载maxDepth为0..12，表示剩余材质散射次数；0仍保留允许的当前发光/天空，不散射。新模式使用有限深度，不用Russian roulette。组外普通面仍作Lambert；组内命中i选择出口j和面上点y，再按j原几何法线的同拓扑侧取余弦方向。侧别由入口原法线与朝来光方向的符号决定，组的有向边一致性使其可传播。出口直接照明与余弦延续共同估计Ej(y)=integral Li(w)*cos(theta)/pi dw，非局部项是albedo*sum_j Kij*integral_Aj Ej(y) dAy；用实际areaPdf补偿K，不叠乘原reflectivity，不添加点间距离平方。位置搬移本身不查遮挡，向外影线和后继求交用原SpatialIndex，lastHit只忽略出口三角形。有限灯端点之后的几何不遮光。沿用原NEE的发光归属：相机首次命中自发光完整保留，已从上一散射点显式采过灯的延续命灯不再计同一发光项；出口不额外发射本地emitivity。天空不被该抑制吞掉。原接口行为与随机流不变。SurfaceDiffusion和Scene必须是相同绑定对象，跨Scene调用在开始渲染前拒绝。

## 入口与材料

测试通过task_support/check.h注册operator、sampling、transport三组；不定义main。固定消费者调用公共API并检查单面area=1的对角核/概率、采样密度和两个新生产重载；这只是脚手架，不提供目标实现。示例由Camera新入口实际输出Image的P6 PPM。新头源都必须非空、被编译和链接；示例缺失或本次不写输出均失败。
