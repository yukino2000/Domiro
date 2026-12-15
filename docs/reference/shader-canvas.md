# Godot `canvas_item`：Domiro 依赖与支持边界

想给屏幕上的四边形、按钮背景或饰物着色，先做[着色器入门](../guides/shaders.md)，再选这里的实际绘制目标。主视口四边形的完整工程见 [`canvas-item-canvas`](../../examples/canvas-item-canvas/)；原生面板背景的挂载见[面板参考](panel.md#用-canvasitem-着色)。两者都声明 `shader_type canvas_item;`，但不共享目标、灯光或快照。

本页对照 [Godot 4.8 RC `shader_types.cpp`](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_types.cpp#L270-L367) 和同一修订的 [RD Canvas GLSL](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/shaders/canvas.glsl)。「已接」代表有可执行的宿主路径，「不支持」代表不能在该工程目标上用；编译器认识同名资源不改变绑定范围。

## 三个实际执行上下文

| 上下文 | 已有输入/输出 | 边界 |
|---|---|---|
| 主视口 `canvasItems[]` | Windows 的 Vulkan 和 WGL；每项为有序四边形，带真实尺寸、仿射、视口 scissor、可选密封 TGA 和每项颜色。Windows Player 和无窗口导出可运行已封装的 GPU 阶段。 | Player 要求常规、不透明的主表面且无 3D 抓取；没有通用 Sprite/Polygon/Line/Point、CanvasLayer 或 Godot 场景树。不接收其他窗口像素。 |
| `ui.panels[].canvasShaders` | Windows Vulkan；目标是声明过样式的原生面板表面节点。尺寸、平移和裁剪来自原生布局，以面板像素为坐标；使用节点颜色或显式 `color`，在样式之上、原生子控件之下绘制。 | 无 WGL 节点路径；不着色 EDIT/IME/选区或其他 HWND。`FRAGCOORD`/`SCREEN_UV` 指面板自身，不是 Windows 桌面或主场景。离线导出不合成原生面板。 |
| 主视口 `canvasLights[]`、`canvasOccluders[]` | 至多 8 个定向光与点光，按掩码匹配四边形，定向光先于点光，种类内保持声明顺序；点光可采样真实密封 TGA。Vulkan/WGL 运行上游 `light()`，并用作者闭合轮廓计算硬阴影与解析 SDF。 | 面板不接收主场景灯、轮廓或投影。没有从图像或系统窗口提取轮廓，没有 Godot 阴影贴图、PCF 或 3D 遮挡。 |

运行时校验包内场景、编译着色器和纹理字节；派生的工作区域不是 Shader 的坐标原点。原始 `.gdshader`/`.shader` 只用于作者端编译。具名数值 `uniform`、属性轨道和 `shaderGlobals` 重用当前反射/快照；这些不是下表所说的额外纹理采样器。

## 上游阶段内建：逐组映射

同一名称出现在多个阶段时，以下列明阶段；`light()` 的公共输入取自当前片元，灯光上下文只在实际调用时存在。

| 上游阶段与名称 | 状态及真实依赖 |
|---|---|
| 全局 `TIME`；常量 `PI`、`TAU`、`E` | **已接**。`TIME` 源自 Run 经过秒数（3600 秒回卷），主场景和原生节点共享快照；确定性最终导出使用 0，不是外部引擎时间。三个数学常量由共同编译配置提供。 |
| `vertex`：`VERTEX`、`UV`、`COLOR` | **已接**。默认分别为四边形局部像素坐标、完整源纹理 UV、挂载颜色。作者改写的 UV/颜色经过插值；顶点位置的模型变换顺序由 render mode 决定。 |
| `vertex`：`MODEL_MATRIX`、`CANVAS_MATRIX`、`SCREEN_MATRIX` | **已接（四边形/节点）**。模型矩阵来自条目仿射；主场景画布矩阵由 `canvasProjection` 的 origin、zoom 生成；面板画布矩阵使用自己的坐标系。屏幕矩阵基于完整目标大小，不把裁剪或后端读回区域当成坐标原点。 |
| `vertex`、`fragment`、`light`：`TEXTURE_PIXEL_SIZE`；`fragment`、`light`：`TEXTURE` | **已接**。来自实际挂载 TGA 的倒数尺寸及采样器；未挂载时使用真实的 1×1 白纹理。颜色纹理默认线性过滤、边缘钳制。 |
| `vertex`、`fragment`：`AT_LIGHT_PASS` | **已接**。恒为 `false` 是固定修订 RD 的明确映射，而不是缺值代用；`light()` 是同片元内的调用。 |
| `vertex`：`VERTEX_ID`、`INSTANCE_ID` | **已接（四边形）**。新封装的两后端都使用 Godot RD 角点顺序：左上、左下、右下、右上，索引 `[0,1,2,0,2,3]`。每项是单实例 GPU 绘制，`INSTANCE_ID` 是实际 GPU 索引 0，不是工程条目 ID。 |
| `vertex`：`INSTANCE_CUSTOM`、`CUSTOM0`、`CUSTOM1` | **已接（非属性四边形）**。与上游该绘制路径一样初始化为零。没有粒子/MultiMesh 实例自定义数据，也没有自定义网格顶点流。 |
| `vertex`：`POINT_SIZE`；`fragment`、`light`：`POINT_COORD` | **不支持**。Canvas 宿主绘制的是四边形，不以它的 UV 冒充点图元坐标。 |
| `fragment`：`VERTEX`、`LIGHT_VERTEX` | **已接**。两者初始为插值后的画布位置，后者 Z 为 0。点光覆盖/纹理使用 `fragment()` 改写后的 `VERTEX`，点光方向使用改写后的 `LIGHT_VERTEX`。 |
| `fragment`、`light`：`FRAGCOORD`、`SCREEN_UV`、`UV`、`COLOR`；仅 `fragment`：`SCREEN_PIXEL_SIZE` | **已接**。以完整视口/面板尺寸和左上原点计算屏幕 UV；WGL 的 `gl_FragCoord` 转为左上原点，裁剪时补上区域原点。`fragment.COLOR` 是插值颜色乘实际颜色纹理；`light.COLOR` 是执行作者 `fragment()` 后、累加各灯之前的颜色。存在坐标不意味着能够读取屏幕纹理。 |
| `fragment`、`light`：`NORMAL` | **已接**。默认正 Z，或从绑定法线图解码；作者可改写，着色路径再按模型的归一化列转换并归一化。 |
| `fragment`：`NORMAL_MAP`、`NORMAL_MAP_DEPTH` | **已接**。程序输出独立于 `NORMAL`；按上游默认深度 1、反转 Y 的解码和深度混合处理。 |
| `fragment`：`NORMAL_TEXTURE`、`SPECULAR_SHININESS_TEXTURE`；`fragment`、`light`：`SPECULAR_SHININESS` | **已接**。分别绑定 `normalTexture`、`specularTexture` 密封 TGA，按线性数据采样；无绑定走平法线／白镜面纹理，`specularShininess` 控制 RGBA 乘数。默认光照含镜面项。 |
| `fragment`：`REGION_RECT` | **已接（完整源）**。完整 TGA 或白纹理对应归一化源区域 `[0,0,1,1]`，不是输出 `rect`、面板更新区或 scissor。不提供图集子区域挂载。 |
| `light`：`LIGHT_COLOR`、`LIGHT_POSITION`、`LIGHT_DIRECTION`、`LIGHT_ENERGY`、`LIGHT_IS_DIRECTIONAL`、`LIGHT_VERTEX`、`LIGHT` | **已接（主视口灯光）**。读取来自实际灯记录和片元；定向光 `LIGHT_POSITION=0` 是上游契约，点光使用位置/高度/覆盖采样和独立强度；`LIGHT` 每次初始化为零，写出的值按单灯 add/sub/mix 规则累加。只有像素进入点光覆盖或匹配定向光时才会执行。 |
| `fragment`：`SHADOW_VERTEX`；`light`：`SHADOW_MODULATE` | **已接（主视口）**。前者默认为插值位置，可改写影线采样端；后者按上游处理遮挡处的色调 RGB。只有光的 `shadowMask` 与已启用轮廓的 `mask` 相交才投影。 |
| `fragment`、`light`：`discard` | **已接**。上游允许这两阶段丢弃整个 fragment；`vertex` 中禁止。 |

## 函数、阶段接口与采样

| 上游名称/机制 | 状态及依赖 |
|---|---|
| `vertex()`、`fragment()`、`light()`；普通 Godot ShaderLanguage 运算/函数 | **已接到现有宿主**。入口、类型检查和函数体由固定版本编译器产生；纹理函数等仍依赖所引用的目标资源与 GPU stage（不是整个 Godot 全局函数表的逐项后端背书）。例如 `texture(TEXTURE, UV)` 有绑定；基于不存在的纹理或绘制拓扑的声明不会因此受支持。 |
| `texture_sdf()`、`texture_sdf_normal()`、`sdf_to_screen_uv()`、`screen_uv_to_sdf()`（`fragment`/`light`） | **已接（主视口轮廓）**。GPU 计算已启用且 `sdf` 为真的闭合轮廓有符号距离（偶奇内部为负，合并取最小值）与梯度，并使用当前 Canvas 缩放和视口尺寸的上游换算。Domiro 使用解析多边形场，不模拟 Godot 的离散 SDF 图集、分辨率或边缘采样误差。 |
| 自定义 `varying`（不是专用 built-in 条目） | **不支持**。Canvas 不接受自定义阶段接口；使用实际提供的 `UV`、`COLOR` 等内建插值值。`spatial` 的 varying 不适用于 Canvas。 |
| 具名 `sampler2D`、采样过滤/重采样（不是专用 built-in 条目） | **不支持任意材质 sampler**。用四边形或节点所挂的 `TEXTURE`、指定的法线/镜面图、主视口的灯光覆盖纹理或下面的快照提示，不能在 `uniforms` 增加额外纹理。 |
| `hint_screen_texture`（采样提示，不是 `SCREEN_UV` 的别名） | **主视口可用，原生节点禁用**。第一项有效裁剪区内的读取者之前，Vulkan/WGL 复制自有主场景底图及此前的 Canvas 绘制；后续读取者继续使用同一份快照。支持按采样器选择最近点、线性与 mip 过滤；没有 `BackBufferCopy` 节点，也不包含系统桌面、原生控件或其它 HWND。见[视口取色用法](../project.md#读取本视口已经绘制的颜色)。 |

## Render mode 及其目标依赖

| 上游 `render_mode` | 状态及依赖 |
|---|---|
| 默认及 `blend_mix` | **已接**。Canvas 片元将直通颜色预乘，Vulkan/WGL 在 Canvas 区域内用 source-over，再将预乘 patch 合成到 Domiro 的基底。是当前 2D 工作路径，不等同于 GPU 直接操作窗口或 HDR 目标。 |
| `unshaded`、`light_only` | **已接**。前者跳过逐灯；后者将原片元 alpha 乘每盏灯输出 alpha 的累计值；无对应灯时没有覆盖。默认着色且没有作者 `light()` 时，现有灯仍使用默认调制。 |
| `skip_vertex_transform`、`world_vertex_coords` | **已接**。前者跳过模型变换但仍应用画布变换；后者在作者 `vertex()` 前应用模型变换，之后不重复。 |
| `blend_premul_alpha`、`blend_add`、`blend_sub`、`blend_mul`、`blend_disabled` | **主视口 Vulkan/WGL**。真实有序主目标按 [Godot RD 的 RGB 与 alpha 方程](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/storage_rd/material_storage.cpp#L657-L718)混合；预乘模式不再乘 alpha，disabled 直接写入（包括零 alpha）。有这些模式的列表保留实际附件 RGBA。原生节点没有此目的附件，明确拒绝。材质 blend 不等于 `canvasLights[].blend`。 |

此固定版 `shader_types.cpp` 的 Canvas Item 段没有 stencil render-mode 注册；不要把 spatial 的 stencil 清单移植成 Canvas 功能。九宫格、文字/MSDF、点图元、画布组、独立 CanvasLayer 或原生控件纹理也不由上述四边形支持推得。

## 轮廓、投影与时间线

以下是场景 JSON **片段**，合并到已有主视口场景；仍需要画布项和对应灯光掩码才能看到结果。

```json
{
  "canvasProjection": { "origin": [10, 10], "zoom": 2 },
  "canvasLights": [
    { "id": "key", "kind": "point", "position": [25, 35], "size": [160, 120], "shadowMask": 1 }
  ],
  "canvasOccluders": [
    { "id": "barrier", "position": [42, 25], "points": [[0, 0], [8, 0], [8, 24], [0, 24]], "mask": 1 }
  ]
}
```

轮廓自动闭合，不重复首点；最多 8 条，每条 3–24 点，总数 64。不读取图像生成遮挡。`mask: 0` 不投射阴影，但仍可贡献 SDF；`sdf: false` 只禁用 SDF。光的 `shadowMask: 0`（默认）不投影。投影为 `screen = (canvas - origin) × zoom`，统一作用于四边形、点光和遮挡；scissor 仍是主视口像素，原生节点不随主视口投影变化。

`propertyClips[].tracks[].target` 可用 `{ "canvasLight": "key", "property": "position" }` 或 `{ "canvasOccluder": "barrier", "property": "position" }`；值是相对作者初始位置的 `[dx,dy]`，点光与轮廓独立移动，不支持定向光位置。两者可用布尔 `enabled` 阶跃轨。受控动作与声明一起密封在发布包内。

## 证据与复核

- 复验脚本：[`scripts/canvas-item-smoke.ts`](../../scripts/canvas-item-smoke.ts)；[灯光作者源码](../../examples/canvas-item-canvas/light.gdshader)原样交给 Godot 编译器。GPU 对照只使用封装成品，不依赖作者工程。另有遮罩、无光、`unshaded`、`light_only`、改动方向/位置/具名增益和默认光照对照。
- 已有 RTX 4070 Ti 原生发布验证记录（Vulkan 与 WGL 3.3，非软件）：向两块独立变换/掩码的四边形输入真实定向光和点光。两后端的 BGRA 样本分别为 `[61,71,90,255]`、`[60,51,74,255]`；无光对照均为 `[41,31,20,255]`。改变灯和具名增益，两样本变为 `[40,30,19,255]`、`[16,9,22,255]`；掩码和覆盖之外保持不变。`unshaded` 整帧等于无光，`light_only` 已知定向样本 alpha 为 204。Player 与独立渲染器在各自后端的有光/无光输出逐字节相同。
- 已有未切换私有桌面记录：Vulkan 面板目标范围内 `[111,159,68] → [45,62,74]`，邻接节点 `[38,69,103]` 不变，原生 EDIT 选区 `[2,7]` 及命中保留。WGL 的非着色面板与 EDIT 不变，主四边形具名属性和 `TIME` 仍分别影响实际像素；原生节点包在没有 Vulkan 时拒绝。受保护阶段篡改也被拒绝。
- [遮挡作者源码](../../examples/canvas-item-canvas/occlusion.gdshader)的双后端 BGRA 样本：被遮挡 `[25,107,25,255]`，改写 `SHADOW_VERTEX` 后 `[51,79,153,255]`，另一掩码光 `[153,53,51,255]` 不变；SDF 内部 `[25,25,204,255]`；片元改写 `VERTEX` 后点光覆盖 `[51,255,178,255]`。未切换的私有桌面 Run 上，轮廓运动令阴影样本 RGB `[25,107,25] → [153,89,51]`；独立点光移动改变无轮廓的采样点，轮廓禁用改变 SDF，裁剪外、相邻节点、原生 EDIT 草稿/选区/命中均不变。
- 同一双后端成品的具名通道测试读取真实法线/镜面纹理，BGRA 为 `[120,40,240,255]`。索引对角线的颜色插值、单实例属性、`skip_vertex_transform`、`world_vertex_coords` 分别由成品像素对照验证。
- 主视口五种目标混合模式的 Vulkan/WGL BGRA 一致：加 `[229,178,127,255]`、减 `[77,76,77,141]`、乘 `[92,51,20,102]`、预乘 `[230,166,102,229]`、直接写入 `[153,102,51,127]`；另测了写入零 alpha、裁剪外不变，以及两次读取在中间绘制改变附件后仍采到同一旧快照。
- 用同一封装成品比对 Player 导出与独立 `domiro-render`，两后端各自逐字节一致：基础挂载、灯光、遮挡、法线/镜面通道、混合＋快照及索引/变换共六个场景。
