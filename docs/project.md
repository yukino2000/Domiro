# 我应该改哪个文件？

想让按钮变宽，改面板文件；想让它随时间移动，改动画轨道；想让外部 agent 能播放动画，声明项目动作。这三件事不需要改 Player。

已有 `.glb`／`.gltf`？先跟[资产导入与交付指南](guides/assets.md)走一遍，再按下表找对应文件。这里只列修改入口；字段类型和组合限制见[工程参考](reference/project.md)、[资产参考](reference/assets.md)和[各着色器宿主](guides/shaders.md)。

| 你想做什么 | 改哪里 | 怎样检查 |
|---|---|---|
| 换入口场景 | `domiro.project.json` 的 `application.entryScene` | `domiro scene inspect --project <目录>` 能列出实例 |
| 多放一个对象 | 场景的 `instances[]`，指定唯一 `id` 并引用模型 | 两个实例可以引用同一份模型；控制时用实例 ID |
| 改形状或贴图 | 模型列网格路径；网格的面引用材质，材质引用纹理 | 检查源数据用 `scene inspect`，看初始画面用 `scene render` |
| 自定义 GPU 材质 | 在材质 `shader` 中引用工程内的 `.gdshader` 或 `.shader`，用 `uniforms` 设置共享参数 | 见[着色器指南](guides/shaders.md)及[可运行工程](../examples/animated-uniform/domiro.project.json)；用 `scene inspect` 查看反射 |
| 换镜头或提高采样 | 工程的 `camera` 或 `cameras` / `viewports`；`rendering` 和命名 `profiles` | `domiro config describe rendering.msaa --project <目录>` 查看值和来源 |
| 布灯、选阴影或烘焙室内光照 | 入口场景的 `lights`、实例的 `castShadow` / `receiveShadow`；烘焙另用 `bakedGI` 或 `environment.reflectionProbes` | 用[光照选择表](guides/assets.md#选择光照路径)决定做实时直射、漫反射烘焙还是静态镜面反射 |
| 声明窗口与 UI | `display.surfaces` 是呈现表面；`ui.panels` 声明面板实例并引用面板文件；控件、布局、样式写在面板文件 | `scene render` 不含原生控件；用 `run --desktop` 验收 |
| 改位置、缩放、旋转或材质透明度 | 对象和属性写进 `propertyClips[].tracks[].target`，时间和值写进 `keys` | 从[可运行的属性动画示例](animation.md)开始；同一对象可以有不同轨迹 |
| 做角色关节动画或摆动饰品 | `deformation` 引用骨架、蒙皮和片段；`attachments` 挂刚体；`jointChains` 让关节随运动自然摆动；需要鼠标抓取时才加 `interaction.grabs` | [垂带示例](../examples/ribbon-chain/domiro.project.json)不含抓取授权，也能摆动 |
| 把命令公开给 agent | `actions.sources` 收集动作文件，`mcp.tools` 选择公开名称及参数，`presentation.bindings` 把动作的标记连到播放等操作 | `domiro actions list --run <id>`；没有声明的工具不会出现 |
| 让 agent 收到应用确认的提交 | 应用程序监听本地 `entry.submit` 或 `button.press`，校验后显式发布 `events.public` 中声明的事件 | `domiro events list --run <id>` 只应看到应用已发布的事件；仅编辑、点按钮或清空输入，不等于已公开提交 |
| 写运行时代码 | JS/TS 看 `behaviors`；C/C++ 帧模块看 `nativeFrame` | 两类都遵守模块能力边界，不需要靠脚本逐帧发送动画命令 |

**三个不同的名字。** 在[示例工程](../examples/property-motion/domiro.project.json)中，`card` 是面板实例 ID，`arc` 是应用起的名字（分别用作工具名和片段 ID），`property.play` 才是框架操作。它们可以不同名。`target: {"panel":"card","property":"transform.rotation"}` 指“这个实例的旋转属性”，不表示框架认识某种卡片业务。

## 配置发现：先看允许项，再看工程值

```powershell
domiro config schema
domiro config schema "ui.panels[].transform.position"
domiro config schema "panel.root.children[].scroll.axis"
domiro config schema "mesh.faces[].corners[].uv"
domiro config schema "action.plan.root.children[].op"
domiro config schema "material.uniforms.*"
domiro config schema "messages.inbound[].payloadSchema.properties.*"
domiro config list --project ./desk
domiro config effective --project ./desk --profile release
domiro config describe "ui.panels[0].transform.position" --project ./desk
domiro config describe manifest.revision --project ./desk
```

- **`schema`** 在空目录也可运行。`roots` 与打包器共用作者工程根键；`resources` 是独立文件或可复用语法的命名空间（如 `panel`、`mesh`、`material`、`rig`、`clip`、`action`、`toolSchema`），不是应写进工程的根键。结果有类型、范围、变体、来源、平台条件；单项结果的 `selector` 是匹配的目录路径，`children` 可继续查询。`constraints.shape` / `constraints.ref` 引用同一目录中的有限、可复用形状，不是外部路径。
- 路径中的 **`[]`** 代表数组元素，**`*`** 代表作者定义的键。例如 `panel.theme.styles.*.padding` 描述任意命名样式的内距，`material.uniforms.*` 描述着色器参数的作用域和类型。匹配通用规则不代表该名字已在工程或着色器中声明。配置查询不读取、枚举或编译着色器；用 `scene inspect` 核对实际的 uniform 反射，构建仍会验证引用关系。
- **`list`** 原样查看工程显式分组；**`effective`** 展示注册的标量默认值以及工程和所选 profile 的合并值。含路径分隔符的自定义键以整个对象查看，不将键拆成伪路径。都不写回文件，不验证引用资产，不要求有 Run。
- **`describe`** 用 `[0]` 等具体下标查询工程 JSON 中的值。`state` 区分 `authored`、`default`、`unset`、`generated`，`source` 解释值从何而来。资源名称如 `mesh.*` 应用 `schema` 查询：`describe` 不打开资源，也不会计算 `manifest.*` 的产物值。`conditional` 不意味着验证通过；只说明需另验平台、引用、互斥、反射等约束。编译器、Host 和 Player 仍是合法性最终判定。

这些查询不会跟随入口场景或读入引用文件，不会运行程序、调用编译器、探测显卡或启动 Run。

`domiro actions call` 默认只返回受理结果，不等待动画播完。需要跟踪动作及其关联播放时，加 `--wait`，CLI 会输出 JSON Lines 直到终态。生命周期不是业务提交回执，也不证明画面已在物理屏幕显示。业务提交以应用发布的公开事件为准。

## Godot 着色器

`.gdshader` 和 `.shader` 交给同一个 Godot 4.8 编译器。引用所在位置决定要求的 `shader_type`：网格材质是 `spatial`，面板节点是 `canvas_item`，粒子发射器是 `particles`，场景天空是 `sky`，雾体积是 `fog`，贴图传递是 `texture_blit`。模式或阶段与宿主不匹配时，构建报错；编译器能读懂的 Godot 特性不一定有 Domiro 宿主实现。

两种后缀都使用 Godot 的源预处理器处理宏、条件分支和 `#include`。活动分支只可包含工程内的 `.gdshaderinc`：路径相对于当前文件，或以 `res://` 从工程根开始；可用 `/`、ASCII 字母、数字、空格、`_`、`-` 和 `.`。禁止越过工程根、绝对路径、网络／UID 路径和符号链接。单个源码文件最多 256 KiB，每个程序最多 32 个活动依赖、25 层嵌套，包含源码合计最多 1 MiB。改动活动依赖会改变认证着色器包的摘要；`.gdshaderinc` 本身不进入成品。条件表达式限整数和布尔值，不提供引擎对象或函数。`CURRENT_RENDERER` 在打包时固定为 `RENDERER_MOBILE`，Vulkan 与 OpenGL 不会在运行时重新选择宏分支。

项目 `shaderGlobals` 声明各 Run 的全局初值，例如 `{"bits":{"type":"uvec2","value":[2147483648,4294967295]}}` 对应 `global uniform uvec2 bits;`；材质 `uniforms` 不能覆盖实例或全局 uniform。支持有限 `float`/`vecN`、真实 `bool`/`bvecN`、有符号 32 位 `int`/`ivecN` 和无符号 32 位 `uint`/`uvecN`，向量长度必须为声明的 2、3 或 4。相同属性可由[关键帧](animation.md#着色器宿主与工程全局参数)或获得授权的脚本读写；JavaScript 使用标量或等宽普通数组，`uint` 用 `0..4294967295` 的 Number，不接受 BigInt 或字符串。

同样可使用 `mat2`、`mat3`、`mat4` 作普通或全局 uniform；静态覆写、`shaderGlobals`、关键帧及 JS 属性读写均使用按列平铺的有限数值数组（长度 4、9、16）。普通矩阵 uniform 未声明初值时为单位矩阵；Godot 不接受实例矩阵声明。全局矩阵必须由项目提供初值。

使用随 CLI 提供私有 Godot 编译器和 glslang 的作者包，无需安装 Godot 编辑器或系统着色器工具。直接构建，成品无需附带原始着色器或作者工具。只构建和运行来自可信来源的工程；检查反射不等于在 GPU 上执行着色器。见[执行边界](reference/cli.md#直接执行完整性和权限)。

| `shader_type` | 宿主和阶段 | 后端与边界 |
| --- | --- | --- |
| `spatial` | 网格材质：`vertex()`、`fragment()`、逐灯 `light()`；也可选逐顶点直接光 | Vulkan、OpenGL。支持方向、全向、聚光及自定义直接光；Vulkan 还有天空和静态房间反射。覆盖、雾、颜色混合、深度与两种光照路径的组合限制见[空间着色器参考](reference/shader-spatial.md)。 |
| `canvas_item` | 主视口四边形：`vertex()`、`fragment()`、逐灯 `light()`；相机后处理；面板容器背景 | 主视口支持 Vulkan 和 OpenGL，按 `lightMask` 接收 `canvasLights`。原生面板节点仍需 Windows Vulkan，不接收主视口灯光，不给输入框文字着色。 |
| `particles` | 发射器的 `start()`、`process()` 在 GPU 上执行；可读取世界空间碰撞输入、吸引力及已提交的关节发射口位姿与速度 | 仅 Vulkan；源码决定接触和速度继承。支持体积雾；绘制与材质限制见[粒子参考](reference/shader-particles.md)。 |
| `sky` | 场景天空的 `sky()` 用于背景和方向辐射纹理；可请求半／四分辨率通道 | 仅 Vulkan；线性 HDR 辐射同时用于有光照的 `spatial` 材质。 |
| `fog` | `fog()` 对配置的体积求值，按不透明表面、混合表面及粒子的深度合成 | 仅 Vulkan；支持单采样和 MSAA 逐样本深度，不支持 TAA。详见[体积雾](fog.md)。 |
| `texture_blit` | `blit()` 对目标纹理的指定区域执行，支持多输出 | 仅 Vulkan；格式、输入和输出约束见下节。 |

明确选择后端时，不自动换后端。只支持 Vulkan 的效果在 Vulkan 不可用时会报错，不会换到 OpenGL 或 CPU 并省略效果。普通 GPU 场景用 `auto` 时的回退规则与实际设备报告见 [CLI 与交付](reference/cli.md)。

### 读取本视口已经绘制的颜色

在网格材质或主视口 `canvasItems[]` 的片元阶段声明 `uniform sampler2D scene_color : hint_screen_texture, filter_linear, repeat_disable;`，用 `texture(scene_color, SCREEN_UV)` 或偏移后的坐标读取。它不是材质纹理路径；不要在 `uniforms` 中赋值。`SCREEN_UV` 以当前完整目标的左上为原点、以物理像素中心归一化，与输出裁剪区无关。

- **Spatial（Vulkan、WGL）：** 在该视口的不透明颜色绘制完以后、透明层合成前取一次线性 HDR 快照。屏幕取样材质进入透明队列，彼此读取同一份未包含透明层的快照。`unshaded` 着色器可按作者意图偏移、染色、写入部分 `ALPHA` 或 `ALPHA=0`；不支持需要不同拾取语义的视空间透明组合、`discard`、非默认深度/混合模式或体积雾叠加。
- **相机与画布（Vulkan、OpenGL）：** `cameras[].postProcess` 引用一个 `canvasItems[].id`，用 `render_mode unshaded, blend_disabled;` 和 `hint_screen_texture`，写完整直通 RGBA。保留 `rect` 字段，但运行时以实际视口尺寸、单位变换、无裁剪执行。该项专用于引用它的相机，不再作为 HUD 重画，不可绑定输入、网页或其他贴图。强度可用已有 `shaderGlobals` 属性轨道控制。主场景显示变换后执行相机效果，再绘制 HUD；HUD 第一项可见读屏之前单独取快照，后续读者共享。原生控件和桌面像素不在取样范围内。

支持最近点、线性和对应的 mip 过滤，省略时为最近点和边缘钳制。没有读取项时不执行为该功能新增的颜色拷贝。每次绘制只读取当前目标的副本，不读取另一个相机输出；相机纹理另行声明。两种着色器源码后缀的行为相同。

### 读取当前相机的不透明深度

`spatial` 片元着色器可声明 `uniform sampler2D opaque_depth : hint_depth_texture, filter_nearest, repeat_disable;`。不在材质 `uniforms` 中绑定路径或相机。Vulkan 和 WGL 都在当前视图的不透明绘制完成后、透明绘制之前生成独立深度快照。各 MSAA 像素取最近的不透明样本。没有读者时，不创建深度快照或运行解析通道。

`.r` 是反向 Z 投影值，[0, 1] 内越大越近；`0` 表示清空／无命中（也与恰在远裁剪面的值相同）。距离由作者用当前相机的逆投影还原，正交和透视相同：

```glsl
vec4 p = INV_PROJECTION_MATRIX * vec4(
    SCREEN_UV.x * 2.0 - 1.0, 1.0 - SCREEN_UV.y * 2.0,
    texture(opaque_depth, SCREEN_UV).r, 1.0);
float opaque_view_distance = -p.z / p.w;
```

比如用相同的逆投影还原 `FRAGCOORD.z`，比较两者可制作软接触淡出。深度读者走透明队列；不着色材质可用 `ALPHA` 控制覆盖。此输入只支持最近点、边缘钳制且无 mip，不读透明物体、粒子材质、Canvas、其他相机或系统窗口，不改变物理碰撞。`discard`、非默认混合／深度模式、顶点 `POSITION`／矩阵覆盖和体积雾叠加不支持。

### 读取当前相机的不透明法线与粗糙度

`spatial` 片元可用 `hint_normal_roughness_texture` 读取同一视口最近的不透明表面。法线在**相机空间**；`sample.rgb * 2.0 - 1.0` 得到单位法线，`sample.a` 是基底材质粗糙度，不是透明度或清漆粗糙度。实际不透明绘制中的裁剪、法线贴图、作者 `NORMAL` 和 `ROUGHNESS` 决定结果；读者自身和其他透明物件不参与。要区分无命中，搭配同视图深度，不要把某个法线或粗糙度当作空值：

```glsl
shader_type spatial;
render_mode unshaded;
uniform sampler2D surface_data : hint_normal_roughness_texture, filter_nearest, repeat_disable;
uniform sampler2D opaque_depth : hint_depth_texture, filter_nearest, repeat_disable;

void fragment() {
    vec4 surface = texture(surface_data, SCREEN_UV);
    ALBEDO = vec3(surface.r, surface.g, surface.a);
    ALPHA = texture(opaque_depth, SCREEN_UV).r > 0.0 ? 1.0 : 0.0;
}
```

Vulkan 和 WGL 按需在真实不透明绘制中写入此数据。MSAA 选择最大反向 Z 对应的**同一个**样本，不平均相邻表面法线。采样只支持最近邻、边缘钳制、无 mip；没有读者的相机不分配法线／粗糙度纹理。不绑定材质文件、命名相机或其他窗口。输出遵循 Godot Forward+ 的归一化及粗糙度解码约定；不承诺与其内部 RGBA8 字节或动态对象标记一致。

WGL 在不透明绘制完成后解除写入附件的绑定，再从独立的左上原点快照采样。切换到没有可见读者的镜头时，会释放这份视图数据；拾取不会重新生成快照。

当前不与 TAA、体积雾、粒子、点网格、外轮廓、仅接影材质或 stencil 一起使用；普通不透明材质的 MASK 裁剪不等于 stencil。使用该输入的包须重新打包所有作者着色器，保证不透明着色器也包含密封输出阶段。此读取不改变桌面权限、碰撞或拾取规则；若片元按采样结果写入受支持的 `ALPHA`，拾取使用同帧同视图输入。

### 让镂空材质保留平滑边缘

使用带 Alpha 的纹理，把它绑定到材质的 `uniforms.foliage`。工程显式设置 `"rendering": {"msaa": 4}`，然后在 `.gdshader` 或 `.shader` 中编写：

```glsl
shader_type spatial;
render_mode unshaded, alpha_to_coverage_and_one;
uniform sampler2D foliage : source_color;

void fragment() {
    vec4 texel = texture(foliage, UV);
    ALBEDO = texel.rgb;
    ALPHA = texel.a;
    ALPHA_SCISSOR_THRESHOLD = 0.3;
    ALPHA_ANTIALIASING_EDGE = 0.1;
    ALPHA_TEXTURE_COORDINATE = UV * vec2(textureSize(foliage, 0));
}
```

没有 MSAA 时，移除 `alpha_to_coverage_and_one` 和两个边缘控制，保留剪切阈值即可获得硬边。需要让材质按线性空间与背景叠加或变暗时，使用 `blend_add`、`blend_sub` 或 `blend_mul`，而不是 A2C。适用范围和拾取语义见[混合与覆盖](reference/shader-spatial.md#混合与覆盖)。

### 让徽章穿过遮挡显示

只把需要透过遮挡显示的三角网格指定为此 `.gdshader` 或 `.shader` 材质；身体等其他材质不改：

```glsl
shader_type spatial;
render_mode unshaded, depth_test_disabled;

void fragment() {
    ALBEDO = vec3(0.05, 1.0, 0.25);
}
```

Vulkan 和 WGL 仍使用真实三维相机投影、裁剪、面剔除和当前姿态。此材质进入按深度排序的透明绘制队列（即使不写 `ALPHA`），在颜色通道关闭深度测试和写入，不投射深度阴影。它不是屏幕 UI，也不保证盖在其他透明物体之上。移除 `depth_test_disabled` 即恢复墙体对它的普通遮挡。

这只改变绘制。徽章在墙后时，拾取和抓取仍由挡在前面的墙决定；看得到不等于抓得到。徽章在墙前时，仍须满足普通拾取和工程显式声明的抓握规则。不能在同一材质把此模式与 stencil、线框、点图元、仅接影、视口纹理输入或自定义顶点投影覆盖组合，也不提供自由写入 `DEPTH`。

<a id="让材质读取另一台相机的画面"></a>

### 在材质中读取命名相机

在 `domiro.project.json` 声明，例如 `"cameraTextures":[{"id":"sideFeed","camera":"side","width":256,"height":128}]`；`side` 必须是同一工程 `cameras` 中的 ID，不要求绑定到任何呈现表面。然后在 `.shader` 或 `.gdshader` 中编写：

```glsl
shader_type spatial;
render_mode unshaded;
uniform sampler2D feed : source_color, filter_linear, repeat_disable;
void fragment() {
    ALBEDO = texture(feed, UV).rgb;
}
```

在此材质中绑定 `"uniforms":{"feed":{"cameraTexture":"sideFeed"}}`。`UV=(0,0)` 对应该纹理左上。它是相机当前拍到的 3D 场景：使用该镜头的投影、层掩码和已支持的环境/曝光，取同一帧已经提交的姿态、材质和灯光。输出是 sRGB 8 位颜色及直通 Alpha（`source_color` 只解码 RGB），不是场景线性 HDR、深度或桌面图像。叠在主画面上的 Canvas、原生面板、系统窗口均不在采样范围。

每个工程最多 4 个目标，每边为 1–1024 个物理像素，总计最多 1,048,576 像素。未绑定的声明不写入成品，也不会启动离屏绘制。辅助绘制排除所有读取相机纹理的网格及其阴影，不允许镜中镜或上一帧反馈；主画面仍可绘制这些网格。辅助视图不使用 TAA 历史。Vulkan 和 WGL 使用同一绑定；仅 Vulkan 的场景功能仍要求 Vulkan。此功能不开放屏幕读取或输入权限。

相机 `cullMask` 和场景实例 `renderLayers` 决定 3D 颜色与拾取可见性；用法见[相机层掩码](reference/project.md#相机)。它不影响合成器表面层，也不把来源物体变成主视图内可点击的物体。

复验：[无源码 Vulkan/WGL 像素与 R32 拾取脚本](../scripts/camera-texture-smoke.ts)。

### 在 3D 材质中显示网页

Windows/Linux x64 桌面项目可写 `"webSurfaces":[{"id":"page","entry":"web/index.html","width":800,"height":600,"spatial":true}]`，在材质中用 `"uniforms":{"feed":{"webSurface":"page"}}`，着色器如上节的 `sampler2D feed`。与 `canvasItem` 二选一。纹理来自实时离屏页面，未出帧或暂停时为透明；不变的帧复用 GPU 纹理。仅显示时也须在材质中引用声明。

需要交互可绑定 `inputComponents` 项 `{"id":"area","surface":"main","rect":[20,20,800,600],"webSurface":"page"}`。矩形是授权区域，不控制网格的位置和大小；将尺寸设为零可暂停页面。点击按已呈现相机和三角形做遮挡及透视校正，取 UV0 映射至页面。交互区域应使用真实模型变换和实体网格，不依赖自定义顶点位移、UV 扭曲、透明裁切、粒子或片元深度重写来改变命中形状。

### 空间材质

先选材质路径：**内建材质**用 `baseColorFactor`、基色纹理、卡通分档等声明形状和颜色；**作者 `spatial`** 用 `shader` 与 `uniforms` 描述，不能同时保留内建材质的基色／法线／混合字段。完整入门见[资产指南](guides/assets.md#3-更换材质灯和镜头)。

Vulkan 的着色器天空可为环境光开启的 `spatial` 提供余弦加权漫射和八层 GGX 预过滤镜面反射。`specular_disabled` 只关闭直接高光；`ambient_light_disabled` 才让该材质退出环境照明，不会隐藏天空。用[静态房间反射](reference/assets.md#静态房间反射)可在有界房间内替换镜面环境，用[烘焙漫反射 GI](reference/assets.md#烘焙漫反射-gi)处理普通不透明材质的漫反射反弹；两者不是同一个开关。项目和相机的环境／曝光写法见[工程参考](reference/project.md#环境光)。

`spatial` 的自定义 `vertex()` 可与 TAA 和方向阴影一同使用。截图用同一套变形后的几何取 8 个亚像素样本；拾取仍在像素中心执行同一顶点程序，而不是命中 TAA 的边缘混色。镜头、姿态、模型变换、纹理坐标或 uniform 改变时，交互渲染从中心样本重新累积；不以变形前的几何生成运动矢量。

方向阴影在 Vulkan 和 OpenGL 上取用 GPU 顶点程序输出的世界坐标，包括相机画面外的不透明投影物；既不沿用变形前的范围，也不依赖手填包围盒。

普通混合的无光照 `vertex()` + `ALPHA` 材质按 GPU 输出的变形后三角形中心深度从远到近混合；相交面不做逐像素重排。默认混合测试不透明深度，但不写颜色通道的深度缓冲，也不产生方向阴影。拾取执行对应的顶点和覆盖程序，在像素中心选取最近的非零覆盖片元。`POSITION` 覆盖不能与 `ALPHA` 或方向阴影组合；其他混合、覆盖和深度预写的独立约束见[空间着色器参考](reference/shader-spatial.md#混合与覆盖)。需要读取变形后坐标的场景最多支持 100 万个三角形角点，非有限坐标会报错。

`spatial` 的 `fragment()` 和 `light()` 可像 `texture(albedo_map, UV)` 一样对材质自己的 `uniform sampler2D` 采样，每个程序最多 4 个。例如，着色器声明 `uniform sampler2D albedo_map : source_color, filter_nearest, repeat_disable;` 后，在 `.mat.json` 写 `"uniforms": {"albedo_map":"textures/albedo.tga"}`。TGA 路径相对于工程根；相机纹理可用上节的对象绑定，本视口快照使用隐式槽。贴图随着色器包按内容摘要封存，运行时不重新读取源码或工程路径。

`source_color` 采样时将 RGB 从 sRGB 解码至线性，alpha 不变；无颜色提示时按线性数据采样。支持 `filter_nearest`、`filter_linear`、`filter_nearest_mipmap`、`filter_linear_mipmap` 与 `repeat_enable`／`repeat_disable`（后者钳制边缘）。普通采样器默认线性 mipmap 加重复。不支持顶点阶段采样、全局或实例 sampler、纹理路径动画或将可变的 `texture_blit` 目标绑定为普通材质 sampler。当前视口的[深度](#读取当前相机的不透明深度)、[颜色](#读取本视口已经绘制的颜色)和[法线/粗糙度](#读取当前相机的不透明法线与粗糙度)是独立的隐式输入，不是 TGA 绑定。

对数值 uniform，`uniform vec4 ink : source_color;` 接受 sRGB 数组；省略初始值时为 `[0,0,0,1]`。脚本／动画使用作者的分量值，着色器上传到线性渲染目标时只转换 RGB，不转换 alpha。`source_color, color_conversion_disabled` 保留原值；当前非 HDR 的 2D Canvas 也不做这次转换。给整数写 `hint_enum("Idle", "Active")` 是 Godot 的编辑器提示，脚本仍读写整数，不用字符串替代。

`spatial` 的不透明 `fragment()` 可直接写 `if (texture(mask, UV).r < 0.5) { discard; }`。颜色、深度、像素中心拾取和方向阴影执行同一段代码：被丢弃处不写深度，能看到和选中后面的表面，也不投影。阴影使用变形后的顶点和 `vertex()` 输出的 UV／UV2；纹理按各通道自己的像素采样足迹过滤。此组合要求 `render_mode unshaded`，不接受读取视空间输入、`FRONT_FACING`、`light()`、`ALPHA` 混合或写入裁剪空间 `POSITION`。

`spatial` 支持 Godot 的普通 `varying` 声明。`vertex()` 写入的 `float`／`vec2`–`vec4` 缺省为 `smooth`：正交投影线性插值，透视投影按裁剪空间深度校正；`flat` 取三角形首个顶点的值，不插值。整数 `int`／`uint` 及其向量从顶点传到片元时只能用 `flat`。同一套声明用于颜色、像素中心拾取及受支持的 `discard` 阴影通道；阴影在光源投影下插值。每个程序最多 7 个顶点 varying，其中 `smooth`、`flat` 各最多 4 个。

有光照的空间材质还可在 `fragment()` 写入、在自定义 `light()` 读取最多 8 个同类标量或向量；这是当前片元的数据，不经过再次插值。数组、矩阵、布尔 varying 和没有受支持写入阶段的 varying 会在打包前报错。`canvas_item` 和其他宿主不因本功能新增 varying 支持。

## 用 Godot shader 更新纹理

将下面的 `textureBlits` 字段合入 `domiro.project.json`，数组顺序就是执行顺序。每个通道引用一个 Godot 4.8 `shader_type texture_blit;` 源文件，支持 `.shader` 和 `.gdshader`。示例假设已准备好列出的资源：

```json
{
  "textureBlits": [{
    "id": "stamp",
    "shader": "paint.gdshader",
    "sources": ["brush.tga"],
    "targets": ["painted.tga"],
    "rect": [8, 4, 16, 16],
    "targetMip": 1,
    "modulate": [1, 1, 1, 1],
    "uniforms": {"strength": 0.5}
  }]
}
```

在 shader 中编写 `void blit()` 并写入 `COLOR0`。需要采样时，用 `uniform sampler2D brush : hint_blit_source0;` 引用输入。`sources` 绑定 0–4 个 TGA；用 `sources:[]` 可以直接按 UV、时间或 uniform 生成像素，不必提供占位图片。未绑定的输入槽使用 Godot RD 的白色默认纹理。`targets` 绑定 1–4 个同尺寸 TGA，顺序对应 `COLOR0…3`。`rect` 是以基础纹理为准、从左上角开始的 `[x,y,width,height]` 纹素范围。`targetMip` 默认为 0；设置非零值时，仍以基础尺寸归一化矩形，再映射到该级别的目标切片。`UV` 相对于矩形，`FRAGCOORD` 使用所写切片的像素坐标。材质的 `baseTexture` 可引用同一目标路径；后续通道也可使用带 mip 的采样器和 `textureLod` 读取该切片。同一通道不可把同一纹理同时用作输入和目标，不可重复绑定同一目标。

每个通道的多个目标必须同尺寸、同格式。按资源设置 `textureBlitFormats`，例如 `[{"texture":"painted.tga","format":"rgbah","initialColor":[2,0.25,0,1]}]`；同一路径不可重复声明，也不可声明未参与 blit 的纹理。默认 `rgba8`（线性 UNORM）；`rgbah` 和 `rgbaf` 分别用 16 位半精度和 32 位单精度浮点存储，不把高动态范围分量截断到 1。`rgba8_srgb` 和 Godot RD 一样在写入时先编码 RGB，再在 UNORM 附件上混合，alpha 不编码。后续 `blit()` 读原始存储值；普通材质的 `baseTexture` 经 sRGB 解码，`lightmap` 数据视图不解码。

可选 `initialColor` 按存储值填充目标或只读输入的所有 mip；省略时使用 TGA 像素（浮点格式保留其归一化分量）。即使存在 `initialColor`，TGA 仍必须存在并通过完整性校验，其尺寸定义资源大小。普通材质和 blit 可以引用同一个已声明路径；Canvas 纹理和 authored spatial sampler 绑定暂不接收这类资源。

目标在同一渲染会话中保留。绘制只更新目标切片的矩形内像素。非零级别写入不修改其它 mip；级别 0 写入仍重新生成整条 mip 链，包括覆盖此前直接写入的非零级别。通道在首次渲染、其 uniform 或 `TIME` 样本改变、或前序通道更新其输入时执行；未改变的呈现不会重复累加。动画目标写作 `{"textureBlit":"stamp","property":"uniforms.strength"}`，名称与类型来自 Godot 编译器；`global uniform` 不能逐通道覆盖。

目前仅 Vulkan，不回退到 OpenGL；所选格式需要设备支持对应的过滤、颜色附件及混合操作。不支持各向异性采样。成品携带内容寻址的程序和纹理，格式与初值写入经摘要验证的场景，不需要 shader 文本。直接构建和运行；配置查询和成品检查均不执行 shader。

## 面板局部指针（Windows）

在面板文件的节点上写 `"pointer": true`，例如用一行作为拖动手柄、用一个容器作为滑轨。只有命中已启用节点的鼠标主键按下才启动捕获；未启用的原生编辑控件仍负责自己的点击、选区和文字输入。捕获后，即使离开节点也会继续收到 `move` 和 `release`；失去捕获、隐藏或进入快照会发送 `cancel` 并结束捕获。

应用内部的 `pointer` 数据为 `{phase,x,y,dx,dy}`。`phase` 为 `press`、`move`、`release` 或 `cancel`；`x,y` 为节点当前局部 DIP，可能超出节点；`dx,dy` 为自按下起沿宿主坐标轴的 DIP 位移，不因被拖面板移动而重复计入。应用决定要写的属性：手柄可把按下时的位置加上 `dx,dy` 后写回面板 `transform.position`；滑轨可把 `x` 限制在滑轨范围后写入滑块节点的 `transform.position`。框架不自动移动面板或赋值，也不把指针事件发布到 Run、MCP 或 agent。透明覆盖层的空白区域仍可穿透；未捕获的模型抓取继续遵循其独立契约。

在 `behaviors.modules[].capabilities.localEvents` 中为该程序声明 `{"panel":"card","node":"handle","type":"pointer"}`。回调 `onEvent(scene, {type,data})` 还会收到 `data.panel`、`data.node`。用 `capabilities.properties` 对目标声明 `{"target":{"panel":"card","property":"transform.position"},"access":"readWrite"}`，在 `press` 用 `scene.property.get(target)` 读起点，随后用 `scene.property.set(target, [x,y])` 写入。滑块目标同样声明面板 ID 和 `node`，只需要 `write` 权限。

[从零创建工程](README.md) · [资产导入与交付](guides/assets.md) · [动画用法及坐标单位](animation.md) · [CLI 与交付](reference/cli.md) · [面板 JSON Schema](../ui-panel/panel.schema.json)
