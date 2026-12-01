# PRT 软件接口与离散模型

全部名字在 SoftGL。公开头 PrtTransferSoft.h 可独立包含；PrtSoft.h 是实际绘制使用的生产Shader头，不是空转发头。仅新增接口，原入口默认行为不变。

- `PrtVertexSoft { glm::dvec3 position,normal,albedo; }`，`PrtMeshSoft { std::vector<PrtVertexSoft> vertices; std::vector<std::array<size_t,3>> faces; }`。位置是世界空间，法线归一后作为接收半球，绕序定义面的正面，反照率RGB均在[0,0.8]。
- `PrtBakeSettings { unsigned resolution=8; double offset=0.001, farDistance=100; }`。R为4..64的偶数，offset有限正；farDistance有限且大于最大顶点间距+2*offset。N为1..128；索引合法、无重复角和退化面，所有几何有限，法线非零。非法输入抛invalid_argument，不改调用方状态。
- `PrtTransferSoft::bake(RendererSoft&, const PrtMeshSoft&, const PrtBakeSettings&)` 返回 `std::shared_ptr<const PrtTransferSoft>`。
- 只读 `size_t vertexCount() const`、`double coupling(size_t i,size_t j) const`、`std::array<double,9> sky(size_t i) const`；coupling是下述G，sky是B，索引非法抛out_of_range。
- `std::array<glm::dvec3,9> coefficients(size_t i) const`，`glm::dvec3 evaluate(size_t i,const std::array<glm::dvec3,9>& environment) const`。第k项含RGB三通道，环境表示世界空间辐亮度SH，不重复卷积。
- `editAlbedos(const std::vector<std::pair<size_t,glm::dvec3>>&) const` 返回新的同类型const共享资源，批次至多4个不同顶点，重复索引/越界/非法反照率抛invalid_argument，空批次合法；真实值未变不算有效秩。不修改旧资源。
- `stats() const` 返回含 `size_t captured_views, full_factorizations, update_rank` 的结构。bake计算本次视图数及实际N阶分解次数；edit只报告本次工作，不继承旧统计。计数必须覆盖实际执行，不得漏记变相从头求解。
- `void draw(RendererSoft&,const glm::mat4& worldToClip,const std::array<glm::dvec3,9>& environment) const`。worldToClip有限；通过现有离屏RenderPass向现有色深附件绘制自持有网格，透视插值出射色后一次截负及字节量化。临时使用双面、深度测试/写入、无混合的三角Shader，再恢复调用方原程序/资源/VAO/视口/管线；不清已有附件。bake同样恢复所有绑定，不能借用或清除主附件。GPU后端不改。

每个接收顶点i的原点是 Pi+offset*Ni，所有包含i的原面排除于该顶点的捕获。其余面双面遮挡；第一命中的背面只吸收，不穿透到下一面。近面offset/4，远面farDistance；相等投影深度取原face索引小的。在RendererSoft真实裁剪、透视插值、最终深度通过的同一提交里记录原face与原三角重心，不能把先到达但后来被遮的片元计入G。不启用MSAA。ID和重心是独立浮点/整数记录，不以RGBA8近似。新增记录机制可封装为烘焙私有模式，原普通绘制必须不受影响。

取辅助轴 A=(0,1,0)（abs(N.y)<0.9），否则(1,0,0)，T=normalize(A×N)，B=N×T。前面F=N、right=T、up=B；侧面F依次T,-T,B,-B，right=N×F、up=N。五视图都是R×R、90度，像素取(x+0.5,y+0.5)，屏幕y与up同向。前面方向normalize(N+u*T+v*B)，u=(2*x+1)/R-1，v=(2*y+1)/R-1；四侧只读y>=R/2，方向normalize(F+u*right+z*N)，z=(2*y+1)/R-1。原始权重前面为4/(R²*pi*(1+u²+v²)²)，侧面为4*z/(R²*pi*(1+u²+z²)²)。全五面权重合在一起归一为1，不能逐面归一。

每条有效正面命中将归一权重按原面重心分配到三个顶点，得到非负Gij，背面命中不分配；背景权重乘世界方向的SH基累加到Bik。G行和加背景权重不超过1，不把背面损失重分配。SH基顺序：[0.28209479177387814, 0.4886025119029199*y, 0.4886025119029199*z, 0.4886025119029199*x, 1.0925484305920792*x*y, 1.0925484305920792*y*z, 0.31539156525252005*(3*z*z-1), 1.0925484305920792*x*z, 0.5462742152960396*(x*x-y*y)]。

每通道c的出射响应解满足 `T[i,k,c] = rho[i,c] * ( B[i,k] + sum_j G[i,j]*T[j,k,c] )`。保留带符号SH系数，不在迭代/矩阵更新或evaluate中截负；evaluate为每通道sum_k T*environment。代数残差最大范数不超过1e-9，测试与独立稠密解差不超过1e-8绝对加1e-8相对。捕获G/B与独立射线的权重参照允许2e-4绝对误差，并选远离边/等深切换的输入。

bake可做三通道全矩阵分解，内存O(N²+9N)。edit复用不可变G/B与旧逆作用，做真正的k行低秩修正，复杂度O(N²*(k+9)+k³)，本次captured_views和full_factorizations必须均为0；允许分解小k阶修正系统。不能靠复制旧结果、只更新直接光、重新捕获、重新全分解或全量固定点迭代满足接口。环境改变只线性组合，不重解。新旧资源与输入数组独立，连续编辑不积累明显数值漂移；用残差检查真实更新结果。几何改变需要重新bake。

示例CSV表头为phase,captured_views,full_factorizations,update_rank，至少含bake和edit两行；edit行前两项0、有效秩正。图像与CSV都写入命令参数给出的新目录。
