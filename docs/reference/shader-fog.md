# Fog 着色器：Godot 内建接口与 Domiro 对照

从[着色器入门](../guides/shaders.md)熟悉构建和离屏渲染，再用[体积雾指南](../fog.md)创建 `scene.fogVolumes[]`。本页用于查 `fog()` 计算的输入与输出，不适用于单个表面的 `spatial.FOG`。

本页对照仓库所用 Godot 4.8 编译器的 `SHADER_FOG` 注册表，列出该模式的全部 **12 个内建名称、1 个入口、0 个渲染模式**。它不涵盖通用着色语言函数的所有重载，也不等价于完整 Godot Environment。场景字段和最小示例见[体积雾作者指南](../fog.md)。

## 入口与适用范围

| 上游名称或语法 | Domiro 状态 | 实际依赖 |
|---|---|---|
| `shader_type fog; void fog()` | 支持；必须有 `fog()`，唯一的着色入口 | `domiro.scene/1` 的 `fogVolumes[].shader` 从 `.gdshader` 或 `.shader` 打包为内容寻址的 Vulkan compute 程序。每个雾体以自己的参数对视锥网格采样，不是每像素运行一次作者函数。详见 [Fog 适配器](../../tooling/godot-shader/host_fog.hpp)和 [compute 包装器](../../cli/fog-shader.ts)。 |
| Fog `render_mode` / `stencil_mode` | 无；拒绝声明 | 上游 Fog 注册表不定义模式，Domiro 也不增加模式。`disable_fog` 属于 **sky**：只让无遮蔽的天空背景不直接合成雾，不是 `fog()` 的模式，也不取消场景表面至相机之间的雾。 |
| 其他阶段或专用函数 | 无 | 没有 Fog `vertex()`、`fragment()`、`light()` 或额外的阶段辅助函数。普通作者函数可以被 `fog()` 调用；可见性与只读约束由编译器检查。 |

## 全局内建名称

| 名称 | 类型／方向 | Domiro 实际值与边界 |
|---|---|---|
| `TIME` | `float`，只读，秒 | 来自 Player 的 Run 相对时钟，每 3600 秒回绕；单帧离线渲染默认 `0`。编译器记录使用标志，打包后由 Player 持续更新需要时间的场景。不是 Godot 的 `time_scale`、暂停或可配置回绕设置；也不是粒子固定步计时。 |
| `PI` | `float`，常量 | π；共用适配器直接代入数值，无运行时依赖。 |
| `TAU` | `float`，常量 | 2π；同上。 |
| `E` | `float`，常量 | 自然对数的底；同上。 |

`TIME` 的实际链路是 [`adapter.cpp`](../../tooling/godot-shader/adapter.cpp) 的使用检测、发布包 `uses_time` 元数据、[Player 时钟](../../player/live.hpp)、[Vulkan 雾视图缓冲](../../runtime/vulkan_fog.cpp)的帧值。需要应用自定时间时，可用已有的数值 `global uniform`，不必假定 `TIME` 与模拟时间同步。

## `fog()` 的输入

| 名称 | 类型／方向 | Domiro 实际值与边界 |
|---|---|---|
| `WORLD_POSITION` | `vec3`，只读，世界单位 | 正交或透视相机的视锥网格单元中心，按相机眼点、基向量和深度重建；不是几何表面位置，也不会跟着雾体一起旋转。 |
| `OBJECT_POSITION` | `vec3`，只读，世界单位 | 当前雾体 `position`，默认 `[0,0,0]`。`world` 形状也传入该值，但它不是 `world` 采样范围的平移。 |
| `UVW` | `vec3`，只读，无量纲 | 有限雾体先把世界采样点平移至体积中心并逆旋转，再取 `clamp(local / SIZE + 0.5, 0.0, 1.0)`。`world` 返回视锥网格归一化坐标：XY 对应屏幕方向（Y 向下），Z 为平方分布的深度比例，不是 `position` 或 `size` 坐标，也不是深度缓冲值。 |
| `SIZE` | `vec3`，只读，世界单位 | `size` 的局部三轴全尺寸，默认 `[2,2,2]`；不是半尺寸、世界轴对齐包围盒，也不含旋转。`world` 传值但不按它缩放采样范围。 |
| `SDF` | `float`，只读，世界单位 | 按逆旋转后的局部点和形状计算，内部为负；`world` 固定 `-1`。有限形状是 `box`、`ellipsoid`、`cylinder`、`cone`。未使用 `SDF` 时自动乘 `1 - smoothstep(-0.1, 0.0, SDF)`；使用时由作者决定密度蒙版，但仍裁剪到旋转后的局部包围盒。不是场景碰撞体或几何体的距离场。 |

本地采样、形状距离和合成是不同步骤。[网格定义](../../runtime/shaders/fog_grid.glsl)固定 Z 为 64 层，XY 各为 `ceil(输出像素 / 8)` 限制在 `[16,96]`。深度从相机近裁剪面按平方分布到 `min(far, 64)`，单位为相机前向世界深度；近裁剪面已达上限时没有有效雾区间。上游可配置的世界雾深度分布、时域重投影和任意节点仿射变换，不属于这些名称的 Domiro 实现。

## `fog()` 的输出

每次调用前都置零。写入任一输出的非有限值会丢弃该雾体对该单元的此次贡献。

| 名称 | 类型／方向 | Domiro 实际作用 |
|---|---|---|
| `DENSITY` | `float`，可写 | 乘形状蒙版后限制至 `[-64,64]`；绝对值不超过 `0.001` 不积累。负密度可抵消其它体积的密度，不产生负的散射或自发光。视线积分不使用负的净密度。 |
| `ALBEDO` | `vec3`，可写，线性 RGB | 散射颜色，逐分量积累 `clamp(ALBEDO * clamp(density, 0, 1), 0, 1)`。积分还会乘固定环境分量和主方向光颜色／强度；未连接点光、聚光或阴影图，不是材质表面的 `ALBEDO`。 |
| `EMISSION` | `vec3`，可写，线性 RGB | 不依赖灯光的自发光，逐分量积累 `clamp(EMISSION * clamp(density, 0, 1), 0, 4)`。没有正密度时，仅赋颜色不会产生可见光。 |

[合成器](../../runtime/shaders/fog_integrate.glsl)按不透明深度或透明／粒子片元深度截断沿视线的积分，再用透射率与场景合成。**这些深度、灯光和光学合成参数是宿主依赖，不是 `fog()` 的额外内建变量**。只用 Vulkan；MSAA 要求设备的深度输入附件和逐样本着色支持。当前无 TAA；透明层排序不是逐像素无序透明。

## 选择取样位置与资源

- `TIME` 使用 Run 帧时钟，不提供 Godot 时钟控制；`UVW`、`SDF` 和 `WORLD_POSITION` 使用本页的视锥取样和有限刚体形状，不从当前表面片元取得。
- **Fog 不绑定采样器**，包括 `sampler2D`、`sampler3D`、数组和全局 sampler。宿主在合成时读取的场景深度不是 `fog()` 的作者输入；局部灯和阴影也不是可用资源。
- 不支持 Fog `instance uniform`、varying、`discard`、Godot Environment 体积光照、体积阴影与时域重投影。`FRAGCOORD` 属于其他宿主。可用体积的 `uniforms` 和项目的 `shaderGlobals` 传入数字、向量和矩阵；16 槽规则见[体积雾指南](../fog.md)。

## 核查证据

- **注册表和编译器：** Godot 源 `servers/rendering/shader_types.cpp` 的 `SHADER_FOG` 段与 [Domiro Fog 适配器](../../tooling/godot-shader/host_fog.hpp)逐项核对。单个 `fog()` 同时引用表中全部名称，实际编译产物包含 9 个 `domiro_*` 映射、3 个字面常量及 `usesTime`／`usesSdf`。缺失入口、Fog 渲染模式、跨阶段 varying、局部 `sampler2D`／`sampler3D` 和 `instance uniform` 的拒绝单独探测。
- **无源码 GPU：** 在 RTX 4070 Ti（Vulkan 1.4.351，无软件回退）重渲染三个已有发布包，帧均与原证据逐字节相同：45° 有限雾体（世界坐标／局部 `UVW` 与 `SDF`／不透明遮挡），两个体积程序的 4× MSAA（散射、自发光、密度和重叠/遮挡），以及雾、透明网格和粒子混合合成。复验脚本：[旋转](../../scripts/fog-orientation-smoke.ts)、[多体积](../../scripts/fog-shader-smoke.ts)、[透明和粒子](../../scripts/fog-translucency-smoke.ts)。原验证未启动桌面 Run；`TIME` 的动态帧更新核查了源码链路和编译标志，未单独验证活动时钟的 GPU 输出。
