# SoftGLRender

[![CMake MacOS](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_macos.yml/badge.svg)](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_macos.yml)
[![CMake Windows](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_windows.yml/badge.svg)](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_windows.yml)
[![CMake Linux](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_linux.yml/badge.svg)](https://github.com/keith2018/SoftGLRender/actions/workflows/cmake_linux.yml)

Tiny C++ software renderer/rasterizer that implements the main steps of the GPU rendering pipeline, including point,
line and polygon rasterization, texture mapping, depth testing, color blending, etc., and emulates vertex shaders and
fragment shaders using C++, 3D models (GLTF) are loaded
by [Assimp](https://github.com/assimp/assimp), and using [GLM](https://github.com/g-truc/glm) as math library. The
project also adds OpenGL and Vulkan renderers implementation, you can switch between them (Software/OpenGL/Vulkan) in
real time while running.

The purpose of this project is to provide a starting point for developers who want to learn about modern graphics
programming.

## Examples

|                               |                                |
|-------------------------------|--------------------------------|
| ![](screenshot/boombox.png)   | ![](screenshot/robot.png)      |
| ![](screenshot/helmet.png)    | ![](screenshot/glasstable.png) |
| ![](screenshot/brickwall.png) | ![](screenshot/cube.png)       |

## Features

### Software Renderer

#### Pipeline

- Vertex shading
- View Frustum culling (line & triangle)
- Perspective Correct Interpolation
- Back-Front face culling
- Point/Line/Triangle rasterization
- Fragment Shading
- Shader derivative `dFdx` `dFdy`
- Depth test & Alpha blending
- Early Z test & Reversed Z
- MSAA 4x

#### Texture Mapping

- Mipmaps generation and sampling
- Sample parameters: `Lod`, `Bias`, `Offset`
- All kinds of texture filtering & wrapping mode
- Image storage tiling and swizzling
    - Linear: pixel values are stored line by line, commonly used as image RGBA buffer
    - Tiled: block base storage, inside the block pixels are stored as `Linear`
    - Morton: block base storage, inside the block pixels are stored as morton pattern (similar to zigzag)

#### Optimization

- Multi-Threading: rasterization is block based with multi-threading support
- SIMD: barycentric coordinate calculation, shader's varying interpolation, etc.

### Viewer

- Config panel based on `imgui`
- Orbit camera controller
- Blinn-Phong shading
- PBR & IBL shading
- Skybox cubeMap & equirectangular
- Shadow mapping
- FXAA anti-aliasing
- RenderDoc in-application frame capture

## Renderer abstraction

All renderers (Software/OpenGL/Vulkan) are implemented based on this abstract renderer class:

```cpp
class Renderer {
 public:
  // framebuffer
  std::shared_ptr<FrameBuffer> createFrameBuffer(bool offscreen);

  // texture
  std::shared_ptr<Texture> createTexture(const TextureDesc &desc);

  // vertex
  std::shared_ptr<VertexArrayObject> createVertexArrayObject(const VertexArray &vertexArray);

  // shader program
  std::shared_ptr<ShaderProgram> createShaderProgram();

  // pipeline states
  std::shared_ptr<PipelineStates> createPipelineStates(const RenderStates &renderStates);

  // uniform
  std::shared_ptr<UniformBlock> createUniformBlock(const std::string &name, int size);
  std::shared_ptr<UniformSampler> createUniformSampler(const std::string &name, const TextureDesc &desc);

  // pipeline
  void beginRenderPass(std::shared_ptr<FrameBuffer> &frameBuffer, const ClearStates &states);
  void setViewPort(int x, int y, int width, int height);
  void setVertexArrayObject(std::shared_ptr<VertexArrayObject> &vao);
  void setShaderProgram(std::shared_ptr<ShaderProgram> &program);
  void setShaderResources(std::shared_ptr<ShaderResources> &uniforms);
  void setPipelineStates(std::shared_ptr<PipelineStates> &states);
  void draw();
  void endRenderPass();
};
```

## Getting Started

### Prerequisites

To build the project, you must first install the following tools:

- CMake 3.10 or higher
- Compiler environment with C++11 support

If you want to run the vulkan renderer, you need to install vulkan library as follows:

1. Download the Vulkan SDK from the official website: https://vulkan.lunarg.com/sdk/home
2. Install the SDK on your system. The installation process may vary depending on your operating system.
3. Set the environment variable VULKAN_SDK/VK_ICD_FILENAMES/VK_LAYER_PATH to the path where you installed the SDK.

### Getting the Code

To get the code for this library, you can clone the GitHub repository using the following command:

```bash
git clone https://github.com/keith2018/SoftGLRender.git
```

Alternatively, you can download the source code as a ZIP file from the GitHub repository.

### Building the Project

To build the project, navigate to the root directory of the repository and run the following commands:

```bash
mkdir build
cmake -B ./build -DCMAKE_BUILD_TYPE=Release
cmake --build ./build --config Release
```

This will generate the executable file and copy assets to directory `bin`, which you can run by executing the following
command:

```bash
cd bin/Release
./SoftGLRender
```

## Directory structure

- `assets`: GLTF models and skybox textures, `assets.json` is the index of all model & skybox materials
- `src`: Main source code directory
    - `Base`: Basic utility classes like file, hash, timer, etc.
    - `Render`: Renderer abstraction, include vertex, texture, uniform, framebuffer, etc.
        - `Software`: Software renderer implementation
        - `OpenGL`: OpenGL renderer implementation
        - `Vulkan`: Vulkan renderer implementation
    - `Viewer`: GLTF loading (based on Assimp), camera & controller, config panel, and render pass management
        - `Shader/GLSL`: GLSL shader code, for OpenGL & Vulkan renderer
        - `Shader/Software`: C++ simulation of vertex shaders and fragment shaders
- `third_party`: External libraries and assets

## Third Party Libraries

- `assimp` [https://github.com/assimp/assimp](https://github.com/assimp/assimp)
- `glfw` [https://github.com/glfw/glfw](https://github.com/glfw/glfw)
- `glm` [https://github.com/g-truc/glm](https://github.com/g-truc/glm)
- `glslang` [https://github.com/KhronosGroup/glslang](https://github.com/KhronosGroup/glslang)
- `imgui` [https://github.com/ocornut/imgui](https://github.com/ocornut/imgui)
- `json11` [https://github.com/dropbox/json11](https://github.com/dropbox/json11)
- `stb_image` [https://github.com/nothings/stb](https://github.com/nothings/stb)
- `vma` [https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator](https://github.com/GPUOpen-LibrariesAndSDKs/VulkanMemoryAllocator)

## Contributing

If you would like to contribute to the project, you are welcome to submit pull requests with bug fixes, new features, or
other improvements. Please ensure that your code is well-documented and adheres to the project's coding standards.

## License

This code is licensed under the MIT License (see [LICENSE](LICENSE)).

---

## 可编辑九系数 PRT（软件后端）

本任务在不改变原有渲染入口默认行为的前提下，为 `RendererSoft` 增加了一套可编辑的九系数预计算辐射传输
（Precomputed Radiance Transfer）。新增文件：

- `src/Render/Software/PrtTransferSoft.h` / `PrtTransferSoft.cpp`：公开接口 `SoftGL::PrtTransferSoft`
  （烘焙、只读 `coupling/sky/coefficients`、`evaluate`、稀疏 `editAlbedos`、`stats`、`draw`）。
- `src/Viewer/Shader/Software/PrtSoft.h`：`draw` 实际使用的生产 Shader（`ShaderPrt::PrtDrawVS/FS`），
  透视插值出射色后只做一次负 RGB 截零，字节量化与深度/遮挡仍走 `RendererSoft` 原生产路径。
- `checks/prt_target.cpp`：`transport / edits / integration` 三组共 9 个用例，经
  `task_support/driver.c` 注册为 `task_cases/task_case_count`，全部以 `TASK_CHECK` 断言。
- `examples/prt_edit.cpp`：代码生成凹角场景，输出 `before.ppm`、`after.ppm`（P6）与 `work.csv`。

`RendererSoft` 只做了两处**纯增量**扩展：一个烘焙私有的光栅命中监听接口
（`SoftRasterListener`，仅在烘焙时安装，普通绘制为空），以及绑定状态快照/恢复
（`snapshotBindings/restoreBindings`）。普通三角、点线、PBR、贴图与 GPU 后端行为不变。

### 离散近似（半立方体采样与权重）

对每个接收顶点 `i`，接收原点为 `O_i = P_i + offset * N_i`，法线归一化后作为接收半球。
辅助轴取 `A=(0,1,0)`（当 `|N.y|<0.9`）否则 `(1,0,0)`，令 `T=normalize(A×N)`、`B=N×T`。
每个顶点采样 5 个 `R×R`、90° 视场的半立方体视图（`R` 为 4..64 的偶数，默认 8）：

- 前面：`F=N, right=T, up=B`，全 `R×R` 像素，像素中心 `(x+0.5,y+0.5)` 对应
  `u=(2x+1)/R-1, v=(2y+1)/R-1`，方向 `normalize(N+uT+vB)`，原始权重
  `w=4/(R²π(1+u²+v²)²)`。
- 四个侧面：`F∈{T,-T,B,-B}`，`right=N×F, up=N`，只读 `y≥R/2` 的上半行，
  `z=(2y+1)/R-1`，方向 `normalize(F+u·right+z·N)`，权重
  `w=4z/(R²π(1+u²+z²)²)`。

这些权重正是像素中心网格下的 `cosθ·dω/π`（Lambert 余弦加权立体角）求积。五个面的全部
原始权重**合并求和后一次性归一**，使所有采样权重之和为 1，不做逐面归一。`R` 越大离散误差越小；
测试以独立双精度半球射线为参照，对捕获的面身份、原面重心与天空权重要求 `2e-4` 绝对误差。

SH 基严格按契约的 9 阶顺序求值（`0.28209479177387814` 常数项、`0.4886025119029199` 的
`y/z/x` 一阶项、`1.0925484305920792` 的 `xy/yz/xz`、`0.31539156525252005(3z²-1)` 与
`0.5462742152960396(x²-y²)`）。带符号 SH 系数在捕获、矩阵更新与 `evaluate` 中均不截负；
只有最终绘制 Shader 对插值后的 RGB 截负。

### 用真实 RendererSoft 捕获几何耦合

烘焙没有另写光线追踪器，也不用字节颜色编码重心：每个视图用自定义但严格对齐上述像素射线的
透视矩阵驱动真实 `RendererSoft`，完整经过顶点变换、裁剪、透视插值、三角填充与最终深度胜者
（深度测试 `LESS`、深度写开启、双面、无混合、不启用 MSAA）。每个原面使用独立的三顶点 VAO，
顶点携带 `(1,0,0)/(0,1,0)/(0,0,1)` 的原面角点重心基，经透视校正插值后由烘焙私有监听器在
**通过最终深度测试的同一提交**里记录整数原面索引与浮点原面重心。按面索引升序逐面提交并复用
同一张 `R×R` 深度附件，等价于“最近命中者胜、相等投影深度取原面索引小者”。

- 所有包含接收顶点 `i` 的原面按索引排除（避免自相交）；其余面双面遮挡。
- 最近命中为绕序背面时只吸收：该权重丢弃，不分配给 `G`，也不重分配给天空，且挡住其后所有面。
- 有效正面命中把归一权重按原面重心分配到该面三个顶点，得到非负 `G[i][j]`。
- 未命中（背景）像素把 `w·SH(d)` 累加进 `B[i][k]`（天空传输）。
- `G` 行和加背景权重不超过 1。

### 离散传输方程与求解

每通道 `c` 的九系数响应满足

```
T[i,k,c] = rho[i,c] * ( B[i,k] + sum_j G[i,j] * T[j,k,c] )
```

令 `A_c = I - diag(rho_c) G`，则 `A_c T[:,k,c] = rho_c * B[:,k]`。烘焙对 RGB 三通道各做一次
`N` 阶部分主元 LU 全分解（`stats.full_factorizations == 3`），解出 9 个 SH 带，并保存每通道
稠密逆 `H_c = A_c^{-1}` 供稀疏编辑复用。代数残差最大范数 ≤ `1e-9`（实现中通常为 `1e-14` 量级），
与测试自带稠密解的差 ≤ `1e-8` 绝对加 `1e-8` 相对。换环境光只是
`evaluate(i, env) = sum_k T[i][k] * env[k]` 的线性组合，不重新求解。

### 稀疏反照率编辑的低秩更新

`editAlbedos` 一个批次最多 4 个不同顶点；先完整校验（重复索引、越界、非有限值、反照率超出
`[0,0.8]` 一律抛 `invalid_argument`），全部通过后才发布新资源，因此非法批次不会留下半成品；
旧 `shared_ptr<const PrtTransferSoft>` 资源保持不变、可读可绘制，新资源持有独立的 `G/B/系数/逆`。
空批次与数值未变的批次合法且有效秩为 0。

设本资源当前反照率为 `rho`，批次中真正变化的 `k≤4` 行集合为 `S`、变化量 `delta_q`，则
`A' = A - diag(delta) G = A + U V^T`，其中 `U[:,q] = -delta_q e_{S_q}`、`V^T[q,:] = G[S_q,:]`。
复用保存的旧逆 `H` 做 Sherman–Morrison–Woodbury：

```
X = H U ;  Y = V^T H ;  M = I + V^T X        (k x k，唯一分解)
H' = H - X M^{-1} Y
T'[:,k,c] = H' (rho'_c * B[:,k])
```

`M` 是 `k×k` 小系统（不计入 `full_factorizations`，该计数只统计 `N` 阶全分解）。因为用更新后的
稠密逆重解全部 9 带，**所有顶点**都包含多次反射带来的变化，而不只是被编辑顶点的直接光。连续批次
在新资源上携带更新后的逆继续做秩 `k` 修正，不重新捕获、不重新全分解、不跑全量迭代。

复杂度（`N` 顶点、`F` 面、`R` 采样分辨率、`k≤4` 编辑秩）：

- 烘焙捕获：`O(5N · F · R²)` 的真实光栅工作量（每视图每非排除面一次提交）；
  求解与逆：`O(3N³ + 27N²)`；存储 `O(N² + 9N)`（`G/B/系数` 与三通道逆均为 `O(N²)`）。
- 单次编辑：每通道 `O(kN² + 9N² + k³)`，三通道合计 `O(N²(k+9) + k³)`；
  本次 `captured_views = 0`、`full_factorizations = 0`，`update_rank` 为真实变化行数。
- `stats()` 只报告**最近一次操作**的实际计数：烘焙资源为 `captured_views=5N,
  full_factorizations=3, update_rank=0`；编辑资源只报告本批次的三项。

### 绘制与状态恢复

`PrtTransferSoft::draw` 在调用方当前的离屏 RenderPass / 现有色深附件上绘制自持有网格：
按 `environment` 计算每顶点 RGB（double→float），用 `PrtSoft.h` 的生产 Shader 做透视插值，
FS 截负后由原管线做 `[0,1]` 截断与 RGBA8 字节量化；深度测试/写入与遮挡完全走原生产路径，
不清空调用方已有的颜色与深度。烘焙与绘制都在 RAII 守卫中快照并恢复调用方的程序、资源、VAO、
视口、管线状态、FBO 色深附件与监听/标签；烘焙使用私有的 `R×R` 附件，绝不借用或清除主附件。
两个资源交错绘制、以及绘制后继续使用调用方自己的 Shader/VAO，均由 `integration` 组用例验证。

### 构建与验证

```bash
bash task_support/run.sh target   # 强制编译新增头/源，运行三组用例、示例与生产基线
bash task_support/run.sh baseline  # 仅原有四个生产源 + baseline 绘制基线
```

`target` 模式依次：用 `-std=c++17` 与随附 GLM/stb/md5 编译 `PrtTransferSoft.cpp`（并强制包含
两个新头）→ 链接运行 `task_support/api_consumer.cpp` 冒烟 → 编译运行 `examples/prt_edit.cpp`
并用 `check_ppm/check_work` 校验 P6 图像与 CSV → 编译 `task_support/driver.c + checks/prt_target.cpp`
运行 9 个用例（日志需出现三个 `GROUP ... COMPLETE` 与 `TARGET_COMPLETE`）→ 运行原生产绘制基线。
示例：`./.task-build/example <输出目录>`，生成 `before.ppm/after.ppm`（240×180 P6）与
`work.csv`（含 `bake,50,3,0` 与 `edit,0,0,1` 两行真实工作量）。实现、测试与示例仅使用
C++17 标准库和随附 GLM/stb/md5，不需要窗口或外部素材。
