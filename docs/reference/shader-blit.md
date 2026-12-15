# Godot `texture_blit`：内建名称与宿主依赖

Domiro 在 Vulkan 上执行 `texture_blit` 的 `blit()`，将片元输出写入可保留的纹理，不是屏幕后处理，也不是 Godot 场景树。`.shader` 与 `.gdshader` 由同一个 Godot 4.8 前端处理；发布包只需要已编译程序、场景和纹理。作者入口见[工程配置](../project.md#用-godot-shader-更新纹理)。

如果要更新一张纹理供后续绘制使用，选 `texture_blit`；如果只要给当前四边形改色，选 [`canvas_item`](shader-canvas.md)。源槽、目标和执行顺序在项目配置中指定，不从屏幕或桌面隐式取像。编译与检查步骤见[着色器入门](../guides/shaders.md)。

下表范围是固定的 [Godot 4.8 注册表](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_types.cpp#L530-L552)。**已接通**表示有实际运行时数据或状态；验证覆盖另列，不意味着每个名称都做过独立像素试验。**上游禁用**表示 Godot 语言前端拒绝，并不是 Domiro 缺少 Vulkan 挂钩。

## 阶段、坐标和输出

| 上游名称 | Domiro 当前依赖与状态 | 验证 |
| --- | --- | --- |
| `blit()` | 唯一入口；已接通 Vulkan 片元阶段，有内置顶点阶段负责覆盖目标矩形。上游没有为该模式注册 `vertex()`、`fragment()`、`light()` 或专用阶段函数。 | 发布包由原版 Player 和独立 Renderer 执行。 |
| `TIME` | 已接通。来自 Run 起点的单调时间，按 3600 秒回绕；无时钟推进的离屏导出从 0 开始。新时间样本可触发依赖它的通道，单纯重复呈现不会重复混合。 | 单独改变离屏探针时间，蓝通道从 73 变到 121；重复同一时间帧逐字节一致。未测墙钟回绕。 |
| `PI`、`TAU`、`E` | 已接通。Godot 语言的 `float` 常量，无需运行时数据。 | 合并着色器验证了前端生成；未逐项做像素测量。 |
| `UV`、`FRAGCOORD` | 已接通。`UV` 在整个写入矩形内插值；`FRAGCOORD.xy` 是目标 mip 切片的实际像素中心，非基础纹理坐标，普通 blit 平面上的 `z/w` 均为 1。`rect` 始终以基础纹理尺寸归一化；选择 mip 时保留分数视口，不把矩形粗略舍入为整像素。 | 像素试验区分实际 `FRAGCOORD` 与局部 `UV`；在 mip 1 用 `UV.x=6/7` 的狭窄条件验证分数视口，并确认相邻像素未变。 |
| `MODULATE` | 已接通。直接读取通道 `modulate` 的四个分量，默认 `[1,1,1,1]`；框架不自动与颜色相乘。 | GPU 试验由源码选择使用其红通道。 |
| `COLOR0`、`COLOR1`、`COLOR2`、`COLOR3` | 已接通。`vec4` 依次写入 `targets`，每个输出的片元默认值为 `(0,0,0,1)`；只输出所绑定的附件。1–4 个附件必须同尺寸、同格式。矩形外保留原值。 | 四个附件写入不同 RGBA，再从四个源槽分别读回；六种模式各核对一次 RGB 和 alpha，两种文件后缀分别执行。 |

普通数学和辅助函数由同一 Godot 前端生成，不依赖额外场景数据。`texture`、`textureLod` 使用真实采样描述符，均有 GPU 验证；用相同的 `sampler2D` 槽，`textureGrad`、`textureProj`、`textureSize`、`textureQueryLevels`、`texelFetch` 已做前端探针，未逐个读取 GPU 像素。不要把 Vulkan 内部的片元阶段等同于所有 Godot 片元语法：`discard`（含辅助函数内）、`dFdx`、`dFdy`、`fwidth` 及其 `Fine/Coarse` 变体、`textureQueryLod` 在此模式由[上游前端](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_language.cpp#L9374-L9376)禁用。自定义 `varying` 不接入这个固定顶点阶段，Domiro 拒绝。

## `render_mode` 与附件混合

每个着色器至多选一个。省略时用自定义 blit 材质的上游默认值 `blend_disabled`。设 `S,D` 为源与目标 RGB，`As,Ad` 为各自 alpha；计算使用附件的存储空间。`rgba8_srgb` 的 `S` 为写入前已编码的 RGB，不编码 alpha。

| 模式 | RGB；alpha | 状态与证明 |
| --- | --- | --- |
| `blend_disabled` | `S`；`As` | 禁用混合；像素验证了后续通道复制、半精度直接写入 mip。 |
| `blend_mix` | `S×As + D×(1−As)`；`As + Ad×(1−As)` | 原生附件混合；线性与 sRGB 两条路径有像素验证。 |
| `blend_add` | `S+D`；`As+Ad` | 原生附件混合；具名 uniform 动画时逐次累加、静止时不重复执行，已有像素验证。 |
| `blend_sub` | `D−S`；`Ad−As` | 原生反向减法；四个附件的 RGB、alpha 均有像素验证。 |
| `blend_mul` | `S×D`；`As×Ad` | 原生目标因子；四个附件的 RGB、alpha 均有像素验证。 |
| `blend_premul_alpha` | `S+D×(1−As)`；`As+Ad×(1−As)` | 源码须产生预乘值；四个附件的 RGB、alpha 均有像素验证。 |

## 纹理、HDR 与当前取舍

- **已接通的资源依赖。** `hint_blit_source0`、`hint_blit_source1`、`hint_blit_source2`、`hint_blit_source3` 将局部 `sampler2D` 分别绑定到 `sources` 的四个槽。未绑定的槽是白色。固定上游 RD 实现实际绑定白纹理，虽有 API 文字写成黑色；上游 RD 要求输入数组非空，Domiro 则有意支持 `sources:[]`，可完全由 shader 生成像素。标记 `source_color` 不会给 blit 槽启用 sRGB 读解码；上游此处绑定的是原始 `rd_texture`。数值型 `source_color` uniform 的线性化是另一个机制。局部与工程全局数值 uniform 可用，不支持实例 uniform、uniform 数组或把纹理路径作为属性轨道。
- **采样状态。** 支持 `filter_nearest`、`filter_linear`、`filter_nearest_mipmap`、`filter_linear_mipmap` 与 `repeat_enable`/`repeat_disable`；默认最近点、钳边，启用 mip 时在相邻层线性插值。同一 `hint_blit_sourceN` 可以用多个不同的过滤和重复设置读取，不需要复制输入图像。每个程序最多声明 16 个纹理 uniform，源图像仍最多四个。Godot 不允许同一个自定义 sampler 形参先后接收不同过滤/重复设置的实参，分别直接调用 `texture()` 不受此限。当前没有设备各向异性采样，也没有为不带 `hint_blit_sourceN` 的普通材质 sampler 提供 blit 资源绑定。
- **格式和写入顺序。** `rgba8` 是线性 UNORM；`rgba8_srgb` 先把 RGB 编码为 sRGB，再在 UNORM 附件上混合；后续 blit 采样原始存储值，普通材质 `baseTexture` 走解码视图，`lightmap` 数据仍读取原值。`rgbah` / `rgbaf` 使用 Vulkan RGBA16F / RGBA32F，不把 HDR 截断到 1。`textureBlitFormats` 绑定到经验证的 TGA 槽，可用有限 `initialColor` 填充实际存储；纹理尺寸和资源摘要仍来自封包。写非零 mip 只改该切片；写 mip 0 仍重建整条链。不可在同一通道把一个纹理同时用作源和目标。`rgba8_srgb`/浮点格式依赖设备的实际格式、过滤和混合能力；不降级伪造。
- **范围外。** 不提供 OpenGL/CPU blit、屏幕/深度/普通 Canvas 纹理输入、AtlasTexture、额外 sampler 类型或 Godot 对象接口。可变目标不进入 Canvas 纹理与 authored spatial 的自定义 sampler；可作为普通材质纹理。没有为不存在的运行时资源生成零值或后备绘制。

## 可复核的证据与源代码

- [`scripts/texture-blit-smoke.ts`](../../scripts/texture-blit-smoke.ts) 用临时作者工程构建实际发布包，移走源码后运行 `Player --render-manifest` 和独立 Renderer，比较完整 TGA；还用同一个 Vulkan 会话探针验证动画。RTX 4070 Ti 上两种后缀的结果一致。类型用例的 sRGB/线性材质红色分别为 68/99；下游读回 `[141,99,220,255]`，未写入的 HDR mip 邻居为 `[141,99,177,255]`。着色器数值条件验证了 LOD4 保留单精度 `3.2504`、半精度 mip 1 保留 `2.5`。同时覆盖空输入、旧 mip 链、篡改/未声明资源和 Vulkan 不可用时不回退。
- 同一脚本另用六种 `blend_*` 写四个 RGBA8 附件，把各附件的 RGB 和 alpha 分开展示。读取附件的 shader 从 `.gdshaderinc` 引入采样函数；封包记录构建依赖摘要，移走源文件后仍能绘制。RTX 4070 Ti Vulkan 两种后缀均符合预期公式，整帧 SHA-256 均为 `334216c1aac978bc00427a560be722ef65ed752036a74a0b80af4683eec0af18`。这组混合验证只使用 RGBA8，不代表所有目标格式与混合模式的交叉覆盖。
- 同一测试还对源槽 0 同时指定最近点钳边、线性钳边和最近点重复，借助跨纹素边界与超出边界的坐标区分三者。Player 和独立 Renderer 对两种后缀都给出了相同的整帧。重新计算包摘要后，缺失中间绑定编号、引用第 5 个源槽、非法 include 摘要仍分别在清单检查时被拒绝。
- 上游实现：[片元输出和 sRGB](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/shaders/tex_blit.glsl)、[目标切片、源槽和时钟](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/storage_rd/texture_storage.cpp#L1743-L1855)、[混合状态](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/storage_rd/material_storage.cpp#L1348-L1405)。
- Domiro 实现：[Godot 宿主别名](../../tooling/godot-shader/host_blit.hpp)、[封包和片元包装器](../../cli/render-blit.ts)、[Vulkan 目标与采样](../../runtime/vulkan_blit.hpp)、[Player 入口和成品校验](../../player/main.cpp)。配置查询和成品检查不向 GPU 驱动提交作者着色器；离屏渲染与实际运行会执行用到的阶段。
