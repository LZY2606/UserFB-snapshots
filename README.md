# micro-gl 书法笔尖（Nib Stroke）

在 micro-gl 中新增的**连续椭圆笔尖扫掠墨迹**绘制入口。一笔墨迹是一条
`NibKnot` 节点链上、五个量（中心 `x/y`、半轴 `a/b`、展开角 `angle`）按参数
`t∈[0,1]` 线性插值得到的全部椭圆（含内部）的**并集**：

- `angle` 是**展开（unwrapped）角度**，例如 `0 → 2π` 表示笔尖真的转一周，
  不会被取成最短角；跨多周（如 `0 → 4π`、单段变化不超过 `8π`）原样保留。
- 相邻节点之间是连续扫掠，不是固定数量的圆/椭圆盖章，也不是圆笔描边；
  细分量由几何变化与设备空间容差 `epsilon` 自适应决定。
- 一个节点就是一个完整椭圆；空输入不绘制、返回空网格。
- 并集天然处理原地旋转、回头、自交与绕出的孔洞；三角形互不重叠，边界环
  保留孔洞（外环逆时针、孔洞环顺时针，均为设备数值平面中的有向闭合环）。

新增公开头文件：[`include/microgl/nib_stroke.h`](include/microgl/nib_stroke.h)。
旧的 `drawPathStroke` 描边接口与基线测试保持不变。

## 几何与坐标约定

- 节点量在**用户空间**；`tessellate_nib_stroke` 与 `drawNibStroke` 接收一个
  可逆仿射矩阵 `microgl::matrix_3x3<double>`（用户空间 → 设备空间）。
- 设备空间即画布像素坐标：像素 `(px,py)` 覆盖 `[px,px+1)×[py,py+1)`，
  像素中心为 `(px+0.5, py+0.5)`，与 micro-gl 既有光栅化约定一致。
- 容差 `epsilon` 是**变换后的设备空间**尺度：旋转、非均匀缩放、剪切、镜像
  都按该尺度处理，而不是只限制用户坐标里的弦误差。

### 输入合法性（非法输入抛 `std::invalid_argument`，不产生半份结果）

| 量 | 约束 |
| --- | --- |
| `knots` | `count>0` 时指针非空；`count ≤ 32` |
| `x,y,a,b,angle` | 全部有限（`std::isfinite`） |
| `a,b` | `[0.25, 128]` |
| 每段 `angle` 变化 | `|Δangle| ≤ 8π` |
| 仿射矩阵 | 有限且行列式非零（可逆） |
| 变换后几何坐标 | 绝对值 `≤ 4096` |
| `epsilon` | 有限且 `[1/1024, 1/8]` |

`count==0` 是合法的空输入：细分返回空 `NibMesh`，`drawNibStroke` 直接返回。

## 细分入口

```cpp
#include <microgl/nib_stroke.h>

using namespace microgl;

struct NibKnot { double x, y, a, b, angle; };

struct NibVertex { double x, y; };

struct NibBoundaryLoop {
    std::vector<std::uint32_t> indices; // 指向 NibMesh::vertices 的闭合环（不重复尾点）
    bool hole = false;                  // true=孔洞环（signed_area<0，顺时针）
    double signed_area = 0.0;           // 归一化方向后的有向面积（外环>0，孔洞<0）
};

struct NibMesh {
    std::vector<NibVertex> vertices;          // 设备坐标，拥有数据，已压缩到被引用顶点
    std::vector<std::uint32_t> triangles;     // 每 3 个索引一个三角形，内部不重叠
    std::vector<NibBoundaryLoop> boundaries;  // 有向闭合环（外环在前，孔洞在后）
    double epsilon = 0.0;
    double construction_bound = 0.0;          // 自适应细分的保守误差预算（< epsilon）
    std::size_t stamp_polygons = 0;
    std::size_t stamp_vertices = 0;
    bool empty() const;
};

// 主入口（double 矩阵）；另有 template<class Number> 重载接受其他浮点矩阵。
NibMesh tessellate_nib_stroke(const NibKnot * knots, std::size_t count,
                             const matrix_3x3<double> & transform,
                             double epsilon);

// 可选：直接查询用户空间点是否属于整笔并集（解析自适应判定）。
bool nib_stroke_contains(const NibKnot * knots, std::size_t count,
                        double user_x, double user_y);
```

细分流程（全部校验通过后才构造结果）：

1. 每段按几何变化（中心平移、轴长变化、展开角旋转，经仿射后的奇异半径）与
   `epsilon` 自适应决定 `t` 采样数；每个设备椭圆再按弦矢高自适应细分为内接
   多边形（弦误差预算为 `0.20·epsilon`，`t` 间隙预算为 `0.28·epsilon`，
   `construction_bound ≈ 0.48·epsilon`）。
2. 对盖章多边形汤求边相交并分裂，按原子段两侧的并集归属分类出真实并集边界，
   追踪有向闭合环并做内外嵌套判定（孔洞保留）。
3. 外环与孔洞用最近顶点桥接成狭缝多边形，再由内置稳健耳切法生成互不重叠的
   三角形；返回前把顶点缓冲压缩到边界/三角形实际引用的点。

可从返回网格直接核对精度：`boundaries[*].indices` 上的顶点到独立椭圆族的
距离、三角形面积与环面积守恒、网格分类与独立参照在 `epsilon` 边界带外的
一致性（测试即按此核对）。

## Canvas 绘制入口 `drawNibStroke`

`nib_stroke.h` 在 `microgl::canvas` 上定义了成员模板（声明在
[`include/microgl/canvas.h`](include/microgl/canvas.h)，定义在
`nib_stroke.h`，只需 `#include <microgl/nib_stroke.h>`）：

```cpp
template<typename BlendMode = blendmode::Normal,
         typename PorterDuff = porterduff::FastSourceOverOnOpaque,
         typename Sampler>
void canvas<bitmap_type, options>::drawNibStroke(
    const Sampler & sampler,
    const NibKnot * knots, std::size_t count,
    const matrix_3x3<double> & transform,
    double epsilon,
    opacity_t opacity,                 // 0..255
    double left, double top,          // 用户空间取样矩形（宽高必须为正）
    double right, double bottom);
```

渲染规则（与任务规格一致）：

- 对每个落在设备 `clipRect()` 与画布交集内的像素，使用**规则 8×8 子样本中心**
  `(px+(sx+0.5)/8, py+(sy+0.5)/8)`；覆盖判定针对**连续真实并集**的解析自适应
  椭圆扫掠（不依赖近似网格），因此三角形/盖章/路径交叉重叠不会让墨迹变深，
  同一笔内自交只计一次覆盖。
- 设备子样本 `q` 经 `transform` 求逆得到用户点 `p`，传给 sampler 的归一坐标
  严格为（**不做 y 翻转、不做裁剪钳制**，沿用 sampler 的定点约定，uv 位数与
  画布 `_2d_raster_bits_uv` 一致，64 位画布为 15 bit）：

  ```
  u = (p.x - left)   / (right - left)
  v = (p.y - top)    / (bottom - top)
  ```

  几何在画布外的部分不会改变可见子样本的坐标映射。
- 每个**被覆盖**的子样本只取色一次；透明源先预乘再对 64 个槽位平均
  （未覆盖槽位计 0），恢复 Straight RGB 与平均 alpha；`opacity` 只在最后
  经画布的合成器乘一次，然后与该像素原有颜色合成。
- 默认 `blendmode::Normal` + `porterduff::FastSourceOverOnOpaque`；
  也支持现有 `blendmode::Multiply<>`，例如：

  ```cpp
  c.drawNibStroke<blendmode::Multiply<>, porterduff::FastSourceOverOnOpaque>(
      pattern, knots, n, transform, epsilon, 255, 0, 0, W, H);
  ```

- 设备 `clipRect()`（`canvas.updateClipRect(l,t,r,b)`）生效；整笔画两次会按
  两次源-over 叠加。本次颜色测试使用 `coder::RGB888_PACKED_32` 画布
  （`canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>`）。

## 测试

新增 C++ 测试 [`task_tests/nib_cases.cpp`](task_tests/nib_cases.cpp)
（包含 `task_support/check.h`，不定义 `main`，通过
`task_cases` / `task_case_count` 注册三组共 18 个用例，全部用 `TASK_CHECK`
断言）：

- **sweep（7 例）**：单椭圆、旋转细长笔尖（0→2π，真并集为半径 `a` 的圆盘）、
  角度跨 4 周且变轴/平移、变轴、剪切、镜像（与恒等矩阵面积/环数一致）、
  epsilon 变细驱动更多细分且实测误差下降。用独立的椭圆方程判定与更细的自适应
  区间参照核对；避开 `2·epsilon` 边界扰动带的网格点分类全部一致，三角形无
  多点重叠，环面积与三角形面积守恒。
- **union（5 例）**：自交（双纽线中心路径）、绕出孔洞（十边形环 + 切向椭圆
  笔尖，环心为空且存在孔洞环）、一段按插值节点拆成两段后的覆盖不变性
  （安全带网格分类一致、面积差 <2%、环数相同）、单节点/空输入、全部非法输入
  抛 `std::invalid_argument`（含边界合法值不抛）。
- **canvas（6 例）**：Normal 不透明、半透明自交与连画两次的叠加、坐标图案
  sampler 的 uv 映射（含非满幅取样矩形与画布外几何）、设备 clip、Multiply 与
  带 alpha 源的预乘平均、空输入不改动画布。颜色与独立黄金渲染逐通道误差
  `≤ 2`。

运行（会先联跑原有描边基线 `task_support/baseline.cpp`）：

```bash
bash task_support/run.sh target
```

成功时输出每组的 `GROUP <group> cases=... checks=... COMPLETE` 与
`TARGET_COMPLETE cases=18`，并打印
`BASELINE_STROKE coverage=216 interior=0 exterior=255 clip=ok`。

仅运行旧基线：

```bash
bash task_support/run.sh baseline
```

## 示例

[`examples/nib_stroke.cpp`](examples/nib_stroke.cpp) 同时调用
`tessellate_nib_stroke`（打印网格/环统计）与 `canvas::drawNibStroke`
（主墨色扫掠 + 一枚朱红点缀），把 `RGB888_PACKED_32` 画布写成二进制 PPM
（P6）：

```bash
c++ -std=c++17 -O2 -Iinclude examples/nib_stroke.cpp -o nib_stroke
./nib_stroke nib_stroke.ppm     # 不带参数时写出 ./nib_stroke.ppm
```

已验证产物为 360×220 P6 PPM；示例编译与运行均通过。

## 变更文件

- 新增 `include/microgl/nib_stroke.h`：`NibKnot / NibMesh / NibBoundaryLoop`、
  `tessellate_nib_stroke`、解析扫掠判定、自适应细分/并集环/耳切三角化，以及
  `canvas::drawNibStroke` 的模板定义。
- 修改 `include/microgl/canvas.h`：仅前向声明 `microgl::NibKnot` 并新增
  `drawNibStroke` 成员模板声明；既有接口与实现未改动。
- 新增 `task_tests/nib_cases.cpp`、`examples/nib_stroke.cpp`、本 README。

全部实现、测试与示例均使用 C++17 与仓内源码（`microgl` 头文件、仓内
micro-tess 几何头与既有 blend/porter-duff/coder 设施），无第三方依赖。
