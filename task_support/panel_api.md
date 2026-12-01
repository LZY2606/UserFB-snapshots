# 闭环刚性面板接口

公开 CommonJS folds.createPanelFold(source,{root,hinges})，从原 packages/modeling/src/index.js 导出；folds/index.js 同样导出它。rigidPanelState.js 导出类 RigidPanelState（module.exports = RigidPanelState），会话 solver() 返回其实际持久实例。

hinges 中每项 {a,b,edgeA,edgeB} 为两个源多边形下标和各自有向边的起始角下标。a 边的两个端点须和 b 边的末端/起端分别一致，边长非零；同一面边最多一个铰链，重复面不允许自铰接。图连通，根 root 合法。面序、角序及编号贯穿整个会话，未列出的接触边不自动成为铰链。轴方向由 a 面 edgeA 从起端到末端定义，并随 a 板的刚体变换运动。面法线用原绕序单位法线；二面角是 atan2(axis dot (n_a cross n_b), n_a dot n_b)，正负不能用绝对值代替。

输入是1至24块有限、凸、正面积平面多边形，每面3至8角，最多48铰链，可有多环及共享面。源 geom3 的惰性变换须有限、可逆，先在独立快照上物化；之后物化的面板是 rest。全局非均匀缩放/剪切允许，只要所得板面仍合法。支持的驱动路径避开 ±pi 的分支切口和机构秩变化，所有铰链角在 (-pi+0.05,pi-0.05)；驱动与闭合约束共同确定当前解支的局部唯一姿态，允许其他装配支存在。无需处理奇异起点、物理动力学、自碰撞及板厚。

会话方法：version() 返回整数，构造为1；geometry() 返回独立拥有的 geom3；panelTransforms() 返回每面一个16项列主序矩阵的独立数组，矩阵从物化 rest 世界点变到当前世界点，初始全为identity，根始终identity；angles() 返回按hinges顺序的有符号角数组；solver() 返回构造时同一个 RigidPanelState。

advance(targets, options={})，targets 为 {hinge,angle} 数组，是本段硬驱动的绝对角度，不在列表的角自由。重复hinge或非有限/越界值抛 TypeError/RangeError。options 有正有限 tolerance（默认1e-9）、正整数 maxIterations（默认100）、正整数 maxSteps（默认128），及 (0,0.25] 的 maxAngleStep（默认0.1弧度）。maxIterations 是整次调用总的非线性校正迭代预算，maxSteps 是接受的延续子步预算；对本段驱动从当前角到目标做线性参数路径，每个接受子步的全部铰链角变化不超过maxAngleStep。实现可自选预测校正/秩揭示线性代数，但必须从当前姿态延续，不能把所有预算只当作最终静态求解上限。输入约定可由局部正则路径达到的目标必须正常前进；不要求在预算不足或实际无解时保证成功。

advance 返回 {ok,reason,diagnostics}。成功完整提交最终状态，version递增1；同一目标允许0次校正但仍提交下一版本。失败返回ok=false和非空原因；source/rest、geometry、矩阵、角度、版本和solver的已提交diagnostics均保持先前值，返回对象可携带本次失败诊断。空目标合法，保原姿态。非法参数抛异常且保持已提交状态。根固定，所有板变换的旋转须正交且det=+1，不能用剪切/缩放改善闭合；共享端点和硬角残差达容差才成功。对尺度D=max(1,rest包围盒对角线)，closureResidual为每条铰链两端最大世界距离/D；angleResidual为驱动角的最大绝对误差。总容差同时约束二者，rigidity误差<=1e-9。长度/角容差不能以NaN通过。

RigidPanelState 的 panelCount()、hingeCount() 返回数量；diagnostics() 返回独立记录 {closureResidual,angleResidual,iterations,acceptedSteps,converged}，前两者有限非负，计数为非负整数，converged是bool。报告须由真实闭合/角度和工作计算，初始诊断converged=true、残差<=tolerance；成功后的最后报告converged=true，失败不会覆盖旧报告。这些公开方法必须实际调用，不以声明或示例打印代替状态。

geometry() 保留面板/角点顺序以及geometry.color、polygon.color（若存在），输出变换为identity，所有点属于当前姿态。每次返回的对象、嵌套坐标及颜色都独立；修改源、hinges或旧返回数组不能影响会话。逐面刚体变换后法线/平面缓存必须和新面同源，measureArea、poly3.plane、geom3.toPolygons及旧普通transform都能直接消费结果。原模型即使有已物化或未物化缓存，也不能因会话构造被写穿。测试应逐板检查所有角点间距离及变换正交性，不把总面积或报告残差当独立证明。
