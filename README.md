Ray Tracing in One Weekend Book Series
====================================================================================================

| ![RT in One Weekend][cover1] | ![RT The Next Week][cover2] | ![RT The Rest of Your Life][cover3] |
|:----------------------------:|:---------------------------:|:-----------------------------------:|
|   [In One Weekend][book1]    |   [The Next Week][book2]    |   [The Rest of Your Life][book3]    |


Getting the Books
------------------
The _Ray Tracing in One Weekend_ series of books are now available to the public for free directly
from the web.

### Version 4.0.1

  - [Ray Tracing in One Weekend][web1]
  - [Ray Tracing: The Next Week][web2]
  - [Ray Tracing: The Rest of Your Life][web3]

These books have been formatted for both screen and print. For more information about printing your
own copies, or on getting PDFs of the books, see [PRINTING.md][] for more information.


Contributing
-------------
If you'd like to contribute a PR _**please read our [contribution guidelines][CONTRIBUTING]
first**_.


Project Status
---------------
If you'd like to check out the latest updates and watch our progress, we're on the `dev-patch`,
`dev-minor`, and `dev-major` branches. You can also browse our issues and milestones to see what
we're planning.

If you're interested in contributing, email us! You can find our contact info at the head of each
book. Or just start [a new discussion][discussions] or [issue][issues].


GitHub Discussions
------------------
Do you have general questions about raytracing code, issues with your own implmentation, or general
raytracing ideas you'd like to share? Check out our [GitHub discussions][discussions] forum!


Directory Structure
-------------------
The organization of this repository is meant to be simple and self-evident at a glance:

  - `books/` --
    This folder contains the three raytracing books (in HTML), and some supporting material.

  - `images/` --
    Contains all of the images and figures of the books. Can also be used to compare your
    results.

  - `style/` --
    Contains the css for the books and the site.

  - `src/` --
    Contains the source.

  - `src/<book>/` --
    Contains the final source code for each book.


Source Code
-----------
### Intent
This repository is not meant to act as its own tutorial. The source is provided so you can compare
your work when progressing through the book. We strongly recommend reading and following along with
the book to understand the source. Ideally, you'll be developing your own implementation as you go,
in order to deeply understand how a raytracer works.

### Downloading The Source Code
The [GitHub home][] for this project contains all source and documentation associated with the _Ray
Tracing in One Weekend_ book series. To clone or download the source code, see the green "Clone or
download" button in the upper right of the project home page.

### Programming Language
This book is written in C++, and uses some modern features of C++11. The language and features were
chosen to be broadly understood by the largest collection of programmers. It is not meant to
represent ideal (or optimized) C++ code.

### Implementations in Other Languages
The _Ray Tracing in One Weekend_ series has a long history of implementations in other programming
languages (see [Implementations in Other Languages][implementations]), and across different
operating systems. Feel free to add your own implementation to the list!

### Branches
In general, ongoing development, with all of the latest changes, can be found in the `dev-patch`,
`dev-minor`, and `dev-major` branches, minor and major changes, depending on the change level and
release in progress. We try to keep CHANGELOG.md up to date, so you can easily browse what's new in
each development branch. We may from time to time use additional development branches, so stay up to
date by reviewing the [CONTRIBUTING][] page.

The `release` branch contains the latest released (and live) assets. This is the branch from which
GitHub pages serves up https://raytracing.github.io/.


Building and Running
---------------------
Copies of the source are provided for you to check your work and compare against. If you wish to
build the provided source, this project uses CMake. To build, go to the root of the project
directory and run the following commands to create the debug version of every executable:

    $ cmake -B build
    $ cmake --build build

You should run `cmake -B build` whenever you change your project `CMakeLists.txt` file (like when
adding a new source file).

You can specify the target with the `--target <program>` option, where the program may be
`inOneWeekend`, `theNextWeek`, `theRestOfYourLife`, or any of the demonstration programs. By default
(with no `--target` option), CMake will build all targets.

    $ cmake --build build --target inOneWeekend

### Optimized Builds
CMake supports Release and Debug configurations. These require slightly different invocations
across Windows (MSVC) and Linux/macOS (using GCC or Clang). The following instructions will place
optimized binaries under `build/Release` and debug binaries (unoptimized and containing debug
symbols) under `build/Debug`:

On Windows:

```shell
$ cmake -B build
$ cmake --build build --config Release  # Create release binaries in `build\Release`
$ cmake --build build --config Debug    # Create debug binaries in `build\Debug`
```

On Linux / macOS:

```shell
# Configure and build release binaries under `build/Release`
$ cmake -B build/Release -DCMAKE_BUILD_TYPE=Release
$ cmake --build build/Release

# Configure and build debug binaries under `build/Debug`
$ cmake -B build/Debug -DCMAKE_BUILD_TYPE=Debug
$ cmake --build build/Debug
```

We recommend building and running the `Release` version (especially before the final render) for
the fastest results, unless you need the extra debug information provided by the (default) debug
build.

### CMake GUI on Windows
You may choose to use the CMake GUI when building on windows.

1. Open CMake GUI on Windows
2. For "Where is the source code:", set to location of the copied directory. For example,
   `C:\Users\Peter\raytracing.github.io`.
3. Add the folder "build" within the location of the copied directory. For example,
   `C:\Users\Peter\raytracing.github.io\build`.
4. For "Where to build the binaries", set this to the newly-created "build" directory.
5. Click "Configure".
6. For "Specify the generator for this project", set this to your version of Visual Studio.
7. Click "Done".
8. Click "Configure" again.
9. Click "Generate".
10. In File Explorer, navigate to build directory and double click the newly-created `.sln` project.
11. Build in Visual Studio.

If the project is succesfully cloned and built, you can then use the native terminal of your
operating system to simply print the image to file.

### Running The Programs

You can run the programs by executing the binaries placed in the build directory:

    $ build\Debug\inOneWeekend > image.ppm

or, run the optimized version (if you compiled with the release configuration):

    $ build\Release\inOneWeekend > image.ppm

The generated PPM file can be viewed directly as a regular computer image, if your operating system
supports this image type. If your system doesn't handle PPM files, then you should be able to find
PPM file viewers online. We like [ImageMagick][].


Corrections & Contributions
----------------------------
If you spot errors, have suggested corrections, or would like to help out with the project,
_**please review the [CONTRIBUTING][] document for the most effective way to proceed.**_



---

## 折射窗连接路径（Refractive Connector，任务扩展）

在 `src/TheRestOfYourLife/` 既有 world / BVH / material / camera 之上，新增了一条从
Lambert 接收点出发、穿过 **0–2 个有限平面折射窗**、最后到达 quad 面灯采样点的
折线连接，以及相机侧的 balance MIS 采样合并。没有新建渲染器，也没有改动
`src/InOneWeekend/`、`src/TheNextWeek/` 与既有材质的输运约定。

### 新增文件

- `src/TheRestOfYourLife/refractive_connector.h` / `.cc`：连接求解器、Jacobian、
  Fresnel 透射率与逐段可见性内联工具。全部 `double`、仅用 C++11 标准库。
- `tests/refractive_target.cpp`：三组注册测试（`solver` / `density` / `transport`），
  经 `task_support/check.h` 的 `TASK_CHECK` 与 `task_cases` / `task_case_count`
  由 `task_support/driver.c` 执行（不定义 `main`）。
- `examples/refractive_render.cpp`：真实 `camera.render` 示例，输出
  `<argv[1]>/refractive.ppm`，画面包含倾斜的两扇窗与面灯。
- `src/TheRestOfYourLife/camera.h`：新增 `set_refractive_light(...)` /
  `clear_refractive_light()` 与折射模式下的 Lambert MIS 路径（对旧路径完全附加，
  关闭时渲染结果与随机数消费不变）。

### 公开接口

```cpp
struct refractive_window {
    point3 q;          // 窗面角点
    vec3   u, v;       // 窗域: q + a*u + b*v, a,b in [0,1]；u/v 线性独立
    double eta_before; // 传播顺序（接收点 -> 灯）中该平面入射侧折射率
    double eta_after;  // 出射侧折射率
};

struct refractive_connection {
    bool                valid = false;
    std::vector<point3>   points;       // 只存各窗上的交点（接收点->灯顺序）
    vec3                direction;    // 从接收点出发的单位方向（首段）
    double              domega_darea; // 灯端单位世界面积对应接收点立体角 (>=0)
    double              transmission; // 各界面 (1-Schlick) 之积
};

refractive_connection connect_refractive(
    const point3&                       receiver,
    const point3&                       light_point,
    const vec3&                         light_normal,
    const std::vector<refractive_window>& windows);
```

求解器对每个窗把向量形式 Snell 切向守恒
`eta_before * d_in_t = eta_after * d_out_t` 写成 2 个残差方程（n 个窗共 2n 个
未知的窗坐标 a/b），用带回溯线搜索的阻尼 Newton（解析 Jacobian）求解，并从多个
初值（直线与各平面交点、域中心、网格/扰动）寻找候选根。接受的解必须：

- 各窗坐标 `a,b ∈ [0,1]`（有限窗域），所有段长为正；
- 逐窗独立回代标量 Snell（`eta_before*sin θ_in == eta_after*sin θ_out`，
  容差 ~1e-6 相对）；
- 非掠射、无全反射（入射角/出射角余弦 > 1e-5）；
- 线性化系统非奇异，且多个初值收敛到同一个唯一解；奇异/歧义/无解一律
  `valid=false` 且数值字段清零。

`domega_darea` 不是首/末段距离平方公式，而是对 **Snell 方程组做隐式微分**得到
`dz/dL`，再由首段方向对灯端两个正交切向坐标的导数取球面面积 Jacobi 行列式：
`J = |∂d/∂α × ∂d/∂β|`（灯面面积测度下 `dA = dα dβ`），因此连接点随灯端移动的
隐式导数已包含在内。空窗时退化为普通面灯几何项
`J = |dot(light_normal, receiver-light_point)| / |light_point-receiver|^3`。
测试用灯端两个方向上步长递减（1e-2→1e-5）的中心差分验证，相对误差收敛到 ~1e-11。

`transmission` 逐界面用与 `material.h` 中 `dielectric::reflectance` 完全相同的
Schlick 近似计算 `F`，取 `∏(1-F)`；与现有白色 dielectric “按 Fresnel 概率随机
选择透射分支、衰减为白色”的约定一致，**不额外乘 eta²**。

### Camera 接口与渲染合并

```cpp
void camera::set_refractive_light(
    const point3& q, const vec3& u, const vec3& v,
    const std::vector<refractive_window>& windows);
void camera::clear_refractive_light();
```

`set_refractive_light` 描述 world 中同一块单面、恒定发光的 quad
（法向取 `unit(cross(u,v))`，面积 `|cross(u,v)|`）以及对应的实际 dielectric 窗；
几何、朝向与折射率的一致性由调用方保证（示例/测试中窗 quad 与描述符同一份
q/u/v，`dielectric(1.5)` 的前表面约定对应 `eta_before=1, eta_after=1.5`）。

开启后，在 **Lambert 顶点**的每个相机样本上并行使用两条策略，并按 balance MIS
（两策略各 1 个样本，`w_i = p_i/(p_1+p_2)`）合并到同一份**灯面积测度**积分：

1. **连接 NEE**：在灯 quad 上均匀采 `L ~ 1/A`，调用 `connect_refractive`，
   贡献 `w_nee · A · ρ·(cosθ_R/π)·E·T·J·V`。
2. **余弦延续**：在 Lambert 法向按 `cosθ/π` 采方向，沿真实 world/BVH 走
   `material.scatter`（dielectric/零 fuzz 金属的随机反射/透射分支、同一
   `ray.time`），只有当路径按顺序穿过全部指定窗、以全透射链命中该配置灯面、
   且与求解链逐点/方向一致时才作为折射链样本；其灯面积密度为
   `p_cont = (cosθ_R/π) · J · T`（包含沿途离散透射概率与连接 Jacobian），
   MIS 估值 `f/p_cont` 化简为 `ρ·E`。

不满足条件的余弦样本（相机直接命中灯、从镜面出发后到达 Lambert、窗顺序不符、
途中遇到另一个漫反射面、反射分支、未命中等）回退到原有余弦路径估计，绝不复用
其它顶点或其它连接的权重；相机射线直接命中 `diffuse_light` 时仍只返回发射色。
关闭模式（或 `clear_refractive_light()` 后）走的是未修改的原始 `ray_color`
分支，测试用同种子两次渲染的 PPM 字节一致性验证了旧输出与随机数消费不变；
每个 camera 实例持有独立配置，两个实例互不影响。

### 可见性与运动

折线的每一段（`receiver→X0→…→Xn-1→light`）都用原始 `world.hit` 对**开放线段**
做遮挡检查（`refractive_open_segment_visible` /
`refractive_connection_visible`，头文件内联）：两端各留相对端点裕量，起点
（接收点自身/上一扇窗）与该段指定的远端点（目标窗或灯）不计为遮挡。窗几何
始终保留在 world 中、不会被整体排除，因此其它物体、窗框、其它同材质物体照常
遮挡；每条连接的所有段使用同一个 `ray.time`，支持 world 中的移动球
（`sphere(center1, center2, ...)`）。

### 构建与运行

无需窗口、无需外部贴图或网络。入口会强制编译新的生产头/源、三组测试与示例，
再运行原有正常渲染检查：

```bash
bash task_support/run.sh target
```

成功时依次打印 `GROUP solver/density/transport cases=… checks=… COMPLETE`、
`TARGET_COMPLETE cases=15`，并运行 `.task-build/baseline`
（输出 `BASELINE moving_bvh …`）。只跑旧检查用 `bash task_support/run.sh baseline`。

单独运行示例（输出目录由 argv[1] 传入）：

```bash
c++ -std=c++11 -O1 -DSTB_IMAGE_STATIC -I. -Isrc -Isrc/TheRestOfYourLife \
    -include src/TheRestOfYourLife/refractive_connector.h \
    examples/refractive_render.cpp \
    src/TheRestOfYourLife/refractive_connector.cc -o /tmp/example
/tmp/example /path/to/output_dir   # 生成 /path/to/output_dir/refractive.ppm
```

> 说明：`task_support/run.sh` 以 unity 方式把 `refractive_connector.cc` 文本并入
> 测试/示例 TU（与本仓库头文件中 `interval.h`/`color.h` 的非内联符号约定一致），
> 因此未把 `refractive_connector.cc` 加入 CMake 的单 `main.cc` 目标。

### 支持范围

- 0、1、2 个指定平面窗（求解器实现本身对更多窗通用，但测试与相机功能按 0–2
  验证）；输入有限、正折射率（测试覆盖 `[1,2]` 内比值）、`u/v` 线性独立、
  平面按传播顺序分隔两端点。
- 仅处理唯一的非掠射透射解；奇异/歧义/窗外/全反射等连接返回 `valid=false`。
- 新模式的渲染要求覆盖 Lambert、零 fuzz 金属、dielectric、该指定单面恒定发光
  quad 与黑背景；其它材质（如 isotropic）仍走原有 PDF 混合路径。
- 不引入 eta²、不改变既有白色 dielectric 输运约定；C++11 标准库。


[book2]:           books/RayTracingTheNextWeek.html
[book3]:           books/RayTracingTheRestOfYourLife.html
[CONTRIBUTING]:    CONTRIBUTING.md
[cover1]:          images/cover/CoverRTW1-small.jpg
[cover2]:          images/cover/CoverRTW2-small.jpg
[cover3]:          images/cover/CoverRTW3-small.jpg
[discussions]:     https://github.com/RayTracing/raytracing.github.io/discussions/
[GitHub home]:     https://github.com/RayTracing/raytracing.github.io/
[ImageMagick]:     https://imagemagick.org/
[implementations]: https://github.com/RayTracing/raytracing.github.io/wiki/Implementations
[issues]:          https://github.com/RayTracing/raytracing.github.io/issues/
[PRINTING.md]:     PRINTING.md
[web1]:            https://raytracing.github.io/books/RayTracingInOneWeekend.html
[web2]:            https://raytracing.github.io/books/RayTracingTheNextWeek.html
[web3]:            https://raytracing.github.io/books/RayTracingTheRestOfYourLife.html
