# scimesh — 软件光栅渲染库（含光场通道）

scimesh 是一个 C++17 的软件 3D 渲染库：自带向量/矩阵（包内 `src/third_party/glm`）、
图像与 PNG/PPM 读写（包内 stb）、三角形裁剪、透视插值、纹理取样、双面漫反射/环境光、
线层、文本层等能力。普通相机路径 `Renderer::render_scene()` / `render_mesh()`
保持原有行为不变。

本次新增**光场（light field）渲染通道**：`scimesh::LightFieldCamera` 与
`scimesh::Renderer::render_light_field()`，公开声明位于
[`src/core/scimesh/light_field.h`](src/core/scimesh/light_field.h)，并由
[`src/core/scimesh/renderer.h`](src/core/scimesh/renderer.h) 引入；实现位于
[`src/core/light_field.cpp`](src/core/light_field.cpp)。

---

## 1. 光场相机的世界坐标约定

`LightFieldCamera` 的所有量都在**世界坐标系**中描述，两个平面**允许不平行**。

### 孔径平面（aperture plane）

- 孔径矩形原点 `E`，单位正交轴 `R`、`T`；
- 矩形参数范围 `[s0, s1] × [t0, t1]`（`s0 == s1` 或 `t0 == t1` 时退化为一条线/一个点）；
- 分成 `Ns × Nt` 个等面积格，格 `(i, j)`（`i ∈ [0,Ns)` 沿 `R`，`j ∈ [0,Nt)` 沿 `T`）
  的中心为

```
ds = (s1 - s0) / Ns,  dt = (t1 - t0) / Nt
s_i = s0 + (i + 0.5) * ds
t_j = t0 + (j + 0.5) * dt
A_ij = E + s_i * R + t_j * T
```

范围退化为一点时所有格中心重合，所有子视图完全相同。

### 焦平面（focus plane）

- 焦平面中心 `O`，单位正交轴 `U`（对应图像向右）、`V`（对应图像向上；
  像素行号 y 向下增长），物理宽高 `fw`、`fh`（均为正）；
- 每个子视图尺寸为 `W × H`（RGBA8，与普通 `Image` 相同）；
- 像素 `(x, y)`（左上角原点、y 向下，取像素中心 `(x+0.5, y+0.5)`）对应的焦平面点为

```
B(x,y) = O
       + ((x + 0.5)/W - 0.5) * fw * U
       + (0.5 - (y + 0.5)/H)  * fh * V
```

该像素在孔径 `A` 处看到的射线就是

```
P(λ) = A + λ * (B(x,y) - A)
```

只保留 `near_lambda <= λ <= far_lambda` 的表面（`near_lambda > 0`、
`far_lambda > near_lambda`）。**`λ` 是这条射线族自己的参数，也就是自定义投影的
齐次 `w`**；它不是世界距离，也不复用中央相机的深度或透视除数。

### 合法性约束（违反即抛 `std::invalid_argument`）

- `E、R、T、O、U、V` 全部有限；`(R,T)` 与 `(U,V)` 各自单位正交；
- `Ns、Nt、W、H` 为正整数；`fw、fh > 0`；`s0 <= s1`、`t0 <= t1`；
  `near_lambda > 0` 且 `far_lambda > near_lambda`；
- 令 `n = cross(U, V)`，在**整个孔径矩形**的所有 `A` 上，
  `dot(n, O - A)` 必须同号且绝对值至少 `1e-4`（该式关于 `(s,t)` 为仿射，
  检查四个角即可）。这保证自定义投影在所有孔径下良定义。

---

## 2. API 与输出

```cpp
#include <scimesh/renderer.h>   // 已包含 scimesh/light_field.h

scimesh::Scene scene;                 // 沿用 Scene 的网格与实例变换
scene.add(mesh, modelMatrix);        // 非均匀/镜像实例同样支持

scimesh::LightFieldCamera cam;       // 按上面的坐标约定填写
cam.Ns = 8; cam.Nt = 8; cam.W = 96; cam.H = 96;
// ... E,R,T,O,U,V,fw,fh,s0,s1,t0,t1,near_lambda,far_lambda

scimesh::RenderOptions opt;           // 只取受支持的着色/光照/背景项
opt.ambient = 0.45f;
opt.lights.push_back(scimesh::Light{
    scimesh::Vec3(0.45f, 0.75f, 0.65f), scimesh::Color(1,1,1,1), 1.0f, true});
opt.background_color = scimesh::Color(1,1,1,1);

scimesh::Renderer renderer;
scimesh::LightFieldResult lf = renderer.render_light_field(scene, cam, opt);

// lf.views.size() == Ns*Nt，顺序为 views[j*Ns + i]，每张都是独立持有像素的 W×H RGBA8 Image
// lf.mean  ：W×H，每个像素/通道 = 全部子视图对应字节的算术平均后四舍五入
// lf.stats ：真实工作计数（见下）
lf.views[0].write_png("view0.png");
lf.mean.write_ppm("mean.ppm");
```

`LightFieldStats` 三个随帧返回的真实计数：

| 字段 | 含义 |
| --- | --- |
| `transformed_triangles` | 所有实例源三角一次性做世界变换的数量（位置走实例矩阵，法线走实例矩阵的**逆转置**后归一化；每个源三角只计一次） |
| `aperture_tests` | 三角与孔径矩形（层次内部节点）或单个孔径（叶子）的每一次候选检查；提前拒绝也计数 |
| `raster_submissions` | 到达候选孔径后，经**原有三角形裁剪**输出并提交给原光栅器的裁剪三角数 |

### 支持与不支持的设置

通道支持：双面不透明三角形；面色 / 顶点色 / 纹理（双线性取样）；平滑或平面法线；
定向漫反射 + ambient；各视图独立深度缓冲，按 `λ` 最小取最近，等深时按
Scene 网格顺序、再按原三角编号决胜（提交顺序即该顺序，深度测试为严格更近才覆盖）。

明确不启用、遇到**非默认的不支持设置**或相应场景内容时抛
`std::invalid_argument`：文本层、线层、透明几何/颜色/纹理、雾、SSAO、
specular、`contrast != 1`、线框、`aa_samples != 1` 超采样、用户裁剪平面。
`RenderOptions::width/height` 与普通相机的 `near_plane/far_plane/projection`
对本通道不生效（子视图尺寸与 `λ` 范围由 `LightFieldCamera` 给出）；
双面是通道语义，`backface_culling` 不会导致背面被剔除。

---

## 3. 实现要点（为什么不是逐像素射线器 / 普通相机扫描）

1. **世界几何只准备一次**：遍历 `Scene` 的网格与实例变换，把每个源三角的
   世界顶点、逆转置法线（归一化）、颜色、UV、纹理指针整理成只读记录，
   并累加 `transformed_triangles`。
2. **每个孔径一个自定义投影**：对孔径中心 `A`，令
   `ex=(fw/2)U`、`ey=(fh/2)V`、`ez=O-A`，以 `M=[ex ey ez]`（列为列向量）
   的逆把世界差 `P-A` 变到 `q`，则对射线上的点有
   `q = (λ·nx, λ·ny, λ)`，其中 `(nx,ny)` 正是像素 NDC。因此齐次
   `w = q.z = λ`——投影、裁剪插值与纹理/属性所用的倒数 `w` 来自同一条射线。
   `clip.z` 把 `λ∈[near,far]` 映射到 NDC `[-1,1]`，使原有的
   `clip_triangle_near_plane()`（`z+w>=0`）恰好裁剪 `λ>=near`，深度缓冲按
   `λ` 单调排序。非平行焦平面由这个一般射影映射直接表达，**不**靠偏移普通
   透视相机的位置/朝向近似。
3. **孔径矩形层次 + 保守候选**：在 `Ns×Nt` 格上建立二叉矩形层次；
   对每个三角自根向下做“三角 × 孔径矩形”的保守包络测试（角点射影的
   分式线性极值），整块不可能命中才排除。若三角可能在某孔径处跨越
   `λ=near` 或齐次 `w=0`（裁剪会产生原始顶点包络之外的新交点），
   该块一律保留并继续下探——不会只凭几个角相机结果删面。
4. **只有候选叶子才走原光栅路径**：叶子孔径调用原裁剪器，把裁剪结果交给
   未改动的 `Rasterizer::rasterize_triangle()`（同样的屏幕重心插值、
   纹理双线性取样、`shade_pixel_multi` 漫反射/ambient、双面翻转规则），
   每提交一个裁剪三角累加 `raster_submissions`。没有另写逐像素求交渲染器，
   也没有把每个孔径当成普通相机重扫整个场景。
5. **输出独立持有像素**：每张 `Image` 拥有自己的 `RGBA8` 缓冲；
   `mean` 按跨全部子视图的同像素字节平均后 `lround`；返回值之后修改
   Scene 或销毁输入都不影响旧帧。

测试中的独立参考实现（双精度 Möller–Trumbore + 重心插值）直接从上述
`A、B` 生成射线，用于核对投影、倾斜焦平面、非均匀镜像实例、跨眼/近面裁剪、
纹理、相交遮挡与空场景；远离轮廓和等深切换的像素每通道误差不超过 2。

---

## 4. 构建与运行

需要 C++17 编译器（仓库内依赖仅为 `src/third_party` 下的 glm 与 stb，
无需联网或安装包）。

### 4.1 官方任务入口

```bash
# 构建 src/core/*.cpp 与 task_support/baseline，并运行基线自检
bash task_support/run.sh baseline

# 目标模式：构建全部核心对象 + 示例，编译并运行
# task_tests/light_field_cases.cpp（含 projection/visibility/pruning 三组），
# 校验三组 GROUP 标记与 TARGET_COMPLETE，最后再跑基线
bash task_support/run.sh target
```

`task_support/build.sh` 会用
`c++ -std=c++17 -O2 -Isrc/core -Isrc/third_party -I.`
编译 `src/core/*.cpp`、`task_support/baseline.cpp` 以及
`examples/light_field.cpp`（产物在 `.task-build/`）。

测试文件 **不定义 `main`**，它通过 `task_support/check.h` 的
`TASK_CHECK` 与 `task_cases[]/task_case_count` 注册表，由
`task_support/driver.c` 驱动；三组各有多个用例，覆盖：

- `projection`：倾斜焦平面 + 纹理的双精度射线核对、焦平面内容跨视图不动、
  离焦视差、退化点孔径所有视图一致、坐标助手公式、全部参数/不支持设置抛错、
  非均匀镜像实例；
- `visibility`：前景遮挡/露出的逐视图真实深度核对、跨眼平面与近面裁剪、
  空场景、mean 逐字节均值与所有权/生命周期、双面 ambient + 定向漫反射；
- `pruning`：32×32 孔径 + 64 个互不相交小三角的分桶，独立投影穷举校准
  每三角覆盖 ≤8 孔径，断言 `transformed_triangles==64`、
  `aperture_tests<=160*64`、`raster_submissions<=32*64`，且层次结果与
  1024 个单孔径穷举渲染逐字节一致；另用倾斜焦平面 + 齐次 `w` 跨零候选块
  检查保守性（与 256 个单孔径穷举一致）。

### 4.2 示例

```bash
bash task_support/build.sh
# 产物 .task-build/light_field_example；参数为输出目录（默认当前目录）
.task-build/light_field_example examples/output
```

示例生成带前景遮挡（红色大三角 + 蓝色近孔径标记）与 18° 倾斜焦平面
（程序化棋盘纹理 + 红/绿锚点）的 8×8 光场：

- `examples/output/light_field_mosaic.png`：8×8 子视图拼图（768×768）；
- `examples/output/light_field_mean.ppm`：96×96 均值图；
- 标准输出打印真实计数，例如
  `transformed_triangles=4 aperture_tests=454 raster_submissions=222`。

也可以手动编译任意测试/示例：

```bash
c++ -std=c++17 -O2 -Isrc/core -Isrc/third_party -I. \
    task_support/driver.c task_tests/light_field_cases.cpp \
    .task-build/*.o -o .task-build/target
.task-build/target
```

### 4.3 普通渲染不受影响

原有基线自检（`task_support/baseline.cpp`）仍验证最近不透明三角、背景、
投影足迹以及 `render_triangles_raw` 与 `render_scene` 共用几何管线；
`bash task_support/run.sh target` 末尾会执行 `.task-build/baseline`。

---

## 5. 新增/修改文件清单

| 文件 | 说明 |
| --- | --- |
| `src/core/scimesh/light_field.h` | `LightFieldCamera` / `LightFieldStats` / `LightFieldResult` 与坐标内联助手（公开声明） |
| `src/core/light_field.cpp` | 光场通道实现：校验、世界几何准备、自定义 `w=λ` 投影、矩形层次与保守候选、复用裁剪/光栅路径、mean |
| `src/core/scimesh/renderer.h` | 引入 `light_field.h` 并声明 `Renderer::render_light_field` |
| `task_tests/light_field_cases.cpp` | projection/visibility/pruning 三组共 10 个注册用例 + 双精度射线参考 |
| `examples/light_field.cpp` | 倾斜焦平面 + 前景遮挡示例，输出拼图与 mean.ppm 并打印计数 |
| `task_support/build.sh` | 增加示例的编译步骤 |
| `README.md` | 本说明 |
