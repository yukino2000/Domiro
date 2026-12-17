# Godot `spatial`：空间着色器参考

给 3D 网格绑定空间着色器，从[着色器入门](../guides/shaders.md)的三个色块开始。这里查 `vertex()`（V）、`fragment()`（F）、`light()`（L）的数据来源、可写输出及颜色、拾取和阴影的组合限制。语义对照 [Godot 4.8 RC 的 `SHADER_SPATIAL`](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_types.cpp#L67-L267)，以 RenderingDevice Forward Mobile 为主；特例会注明对照路径。

要控制每台相机看见哪些物件，使用相机可见层；要让一个材质绘制另一台相机已拍到的景物，使用[相机纹理](../project.md#在材质中读取命名相机)。两项均在 Vulkan/WGL 用无源码成品验证。副镜头曝光的 Vulkan 对照见[相机纹理用例](../../scripts/camera-texture-smoke.ts)；环境按全局 → 项目 → 当前相机逐字段覆盖，见[环境对照](../../scripts/environment-precedence-smoke.ts)。方向光、全向灯和聚光灯的投射与接收可分别指定。

<a id="已确认的八组-spatial-效果"></a>

### 八组常用 spatial 效果

下表的 **8 组均已在 Windows / RTX 4070 Ti 上用移除着色器源码的成品逐组验收**，不是全平台发布声明。`.shader` 和 `.gdshader` 使用同一套写法；运行成品不需要 Godot 引擎。体积雾、皮肤散射和可编程粒子拖尾使用 Vulkan；皮肤散射限单采样不透明材质，平滑裁剪边缘则要求项目开启 MSAA。各节列出其他组合限制。

| 组 | 作者可选择的效果 | 默认与边界 |
|---|---|---|
| 1．雾 | [逐材质关闭雾或调整雾色](#逐材质雾)（`fog_disabled`、`FOG`）。 | 默认随场景雾；不改邻近物体、深度遮挡或拾取。 |
| 2．透明 | [叠亮、压暗、裁剪、散列和逐样本覆盖](#混合与覆盖)。 | 默认普通混合；逐样本覆盖使用相机已有的 MSAA，不强制开启。 |
| 3．遮挡 | [遮挡标记、两块移动遮罩的交集、透明材料深度预写](#render_mode-与-stencil)。 | 不允许因此隔墙点选；不改变未选用预写的普通薄纱。 |
| 4．副本数据 | [模型副本的 `INSTANCE_CUSTOM`](#顶点通道与实例数据)。 | 不复制材质；与按顶点存储的 `COLOR`、`CUSTOM0`–`CUSTOM3` 不同。 |
| 5．光照精度 | [逐顶点求光 `vertex_lighting`](#render_mode-与-stencil)。 | 默认逐像素求光；不增加灯型。 |
| 6．皮肤 | [受光处与阴影之间的皮肤漫反射扩散](#皮肤漫反射扩散vulkan)。 | 默认关闭；不是薄耳缘的背光透色，也不是模糊整个画面。 |
| 7．贴图清晰度 | [由片元请求纹理驻留精度](#着色器请求纹理清晰度)（`STREAMING_LOD`）。 | 不反馈时沿用相机策略；请求更清晰的层级不等于它已经在显存。 |
| 8．粒子拖尾 | [用空间材质逐段收窄或扭转拖尾](shader-particles.md#实例绘制和连贯拖尾)。 | 不自定义时仍画连续光带；未启用拖尾的发射器不分配历史数据。 |

**组合对照（1、4、5 组）：**两个副本共用一个模型和同一份顶点光照材质，顶点把各自的 `INSTANCE_CUSTOM` 赋给 `COLOR`。同一方向光下，两块表面分别为纯红和纯绿；片元输出四分之一强度的蓝雾 `FOG = vec4(0., 0., 1., 0.25)` 后，读回 RGB 分别为 `(225, 0, 137)`、`(0, 225, 137)`，透明度仍为 255。移走源码后，RTX 4070 Ti 上的 Vulkan 和 WGL、两种扩展名均得到了这个结果。它证明这三个选项可共用，不代表所有选项的任意组合都已验证。

各组的后端、几何及相互组合限制以对应小节为准。未列出的 Godot 系统（如 XR、相机物理曝光、区域灯、SDFGI 和 VoxelGI）不由空间着色器支持推导。

## 现在可用

| 依赖 | 阶段与内建名 | Domiro 边界 |
| --- | --- | --- |
| 数学常量 | 全阶段 `PI`、`TAU`、`E` | 编译器提供。 |
| 几何与顶点属性 | V：`VERTEX`、`NORMAL`、`UV`、`UV2`、`POSITION`；F：`VERTEX`、`NORMAL`、`UV`、`UV2`；L：`NORMAL`、`UV`、`UV2` | V 使用当前姿态下的模型局部位置/法线；F 的 `VERTEX`、F/L 的 `NORMAL` 使用视空间。`POSITION` 是裁剪空间覆盖，不能与 `ALPHA`、`discard` 或方向阴影组合。 |
| 模型顶点色 | V：可读写 `COLOR`；F：只读 `COLOR` | 来源是网格的线性 RGBA（缺省白色），在蒙皮后的同一角点进入 `vertex()`；`fragment()` 读取插值后的结果。不会自动调制 `ALBEDO` 或 `ALPHA`；shader 自行选择如何使用。 |
| 模型顶点数值 | V：只读 `CUSTOM0`–`CUSTOM3` | 分别来自网格四个独立 `vec4` 通道，无值为零。可用既有 `varying` 将选定分量送入 F。不是 `INSTANCE_CUSTOM`。 |
| 模型副本数值 | V：只读 `INSTANCE_CUSTOM` (`vec4`) | 读取当前场景实例的 `instanceCustom`，缺省全零。共用网格和材质的各副本可传不同值；这不是 `instance uniform`、顶点属性或 GPU 实例编号。 |
| 蒙皮顶点输入 | V：只读 `BONE_INDICES` (`uvec4`)、`BONE_WEIGHTS` (`vec4`) | 来自该网格实例已绑定的蒙皮和源顶点权重，而不是由姿态后的坐标反推。同一源顶点拆成不同面的角点时保持同样的骨骼输入。 |
| 变换读取 | V/F/L：`VIEW_MATRIX`、`INV_VIEW_MATRIX`、`PROJECTION_MATRIX`、`INV_PROJECTION_MATRIX`、`MODEL_MATRIX`；V/F：`MODEL_NORMAL_MATRIX`；V：`MODELVIEW_MATRIX`、`MODELVIEW_NORMAL_MATRIX` | 当前视图的相机空间和当前物件的仿射基；非均匀缩放时法线矩阵用逆转置。F/L 可读取物件矩阵，不要求编写 V。 |
| 材质与覆盖 | F：`ALBEDO`、`EMISSION`、`ALPHA`、`FRONT_FACING`、`METALLIC`、`SPECULAR`、`ROUGHNESS`；L：`ALBEDO`、`METALLIC`、`ROUGHNESS` | 普通半透明材质按 `ALPHA` 混色；启用[裁剪、散列或逐样本覆盖](#混合与覆盖)时，`ALPHA` 也可以决定哪些像素或样本保留，不等于整面都半透明。依赖视空间或光照的 `ALPHA` 有单独的准入限制，L 中不可用。受支持的不透明 F `discard` 同时影响颜色、拾取和方向阴影；Domiro 不支持 L `discard`。 |
| 直接光 | F/L：`VIEW`；F：`LIGHT_VERTEX`、`RIM`、`RIM_TINT`；F/L：`BACKLIGHT`（L 只读）；L：`LIGHT`、`LIGHT_COLOR`、`LIGHT_IS_DIRECTIONAL`、`ATTENUATION`、`SPECULAR_AMOUNT`、`DIFFUSE_LIGHT`、`SPECULAR_LIGHT` | 默认照明按 Mobile 规则计算轮廓光和背光，三项初始均为零。轮廓光按局部灯距离与光锥衰减，不乘阴影可见度；背光使用漫反射项的余量并乘阴影可见度。自定义 `light()` 替代默认光照，可读 F 设置的 `BACKLIGHT`，不会自动加这两项；`unshaded` 也不会加。`LIGHT_VERTEX` 初始为光栅片元的视空间位置；改写后影响后续 `VIEW` 及点光／聚光方向、衰减和阴影取样，不移动几何、深度或拾取。不能同时接收方向阴影，也不与 `shadow_to_opacity` 组合。 |
| 逐顶点直接光 | V：`ROUGHNESS`（仅 `vertex_lighting`） | 初值 `1.0`。控制逐顶点直接高光；F 的同名值仍控制片元阶段的材质和环境反射。 |

`cull_front` 和 `cull_disabled` 都按 Mobile 规则对背面片元翻转 `NORMAL`。旧成品的着色器已经编译，须重新打包才能采用修正。

V→F 的 `varying`（`smooth`／`flat`）与 F→L 的片元局部 varying、F/L 的材质 `sampler2D` 都是另外已接通的功能；限制见[工程文档](../project.md#godot-着色器)。不能用这些功能的通过结果证明任何未绑定的内建已可用。

### 顶点通道与实例数据

例如，材质可以把网格涂色和两个独立的数值标记用于同一个输出，而不用把涂色当作底色：

```glsl
shader_type spatial;
render_mode unshaded;

void vertex() {
    COLOR = vec4(COLOR.r * COLOR.a, CUSTOM0.x, CUSTOM1.z, 1.0);
}

void fragment() {
    ALBEDO = COLOR.rgb;
}
```

见[网格作者字段](assets.md#空间着色器顶点通道)。只在普通场景网格使用；不是粒子显示模型的属性，也不支持 `shadow_to_opacity` 组合。片元独读 `COLOR` 不要求提供 `vertex()`。用 `COLOR.a` 选择是否 `discard` 不会自动改变透明分类；若写 `ALPHA` 则仍遵守透明通道限制。

封装格式：`DOMIRO_SCENE 13` 继承较早版本；空间 shader 归档以 `vertex_channels` 位掩码声明读取需求，位 0 是 `color`，位 1–4 分别是 `custom0`–`custom3`。可选的 `ATTRS` 须在几何行扩展末尾，后跟该行掩码和按低位到高位排列的 `vec4`，每通道每有效角点/每点一个。行掩码必须是该材质声明掩码的非空子集；未封装的值按通道默认值处理。没有顶点通道的材质不需要该版本；旧成品无需补填。

离屏复验：[双后缀顶点通道脚本](../../scripts/spatial-vertex-channels-smoke.ts)和 `domiro-shader-channels-smoke` 构建目标。需要独占测试源目录、Godot 编译器和 SPIR-V 校验器；Player 渲染和 R32 验证只打开封存成品。

`BONE_INDICES` 是现有蒙皮调色板中从零开始的绑定槽（`rig.joints` 声明顺序），不是关节名字或另设的实例编号。按归一后权重降序放入四路，同权重按槽号升序，剩余槽补零。网格真正没有权重时，两项都为零；有命名权重但未绑定对应蒙皮则拒绝。索引为 UINT16，权重按 Godot Mobile 的 UNORM16 读出；超过四个正权重、索引超出范围或非零权重量化为零则拒绝，不截断。`VERTEX`、`NORMAL` 仍由现有姿态系统计算，访问这两个内建量不会再次蒙皮。

封存包需要 `DOMIRO_SCENE 16` 或更高；`ATTRS` 位 5 与位 6 分别是每角点四项 UINT16 绑定槽和四项 UNORM16 权重原码。只封存材质实际读的通道；对粒子显示网格不开放。可用同一离屏脚本加 `DOMIRO_TEST_SPATIAL_BONES=1` 检验两个后缀、Vulkan/WGL、蒙皮及拾取。

`scene.instances[].instanceCustom` 接受四个有限的有符号 binary32 分量。例如两个实例可共用一个模型和材质，分别写 `"instanceCustom":[0.1,0,0,0]` 和 `"instanceCustom":[0.6,0,0,0]`，由 `vertex()` 用 `TIME + INSTANCE_CUSTOM.x` 产生各自的动画相位。该值不继承、不随相机改变，不是动画轨道；网格位置仍照常蒙皮或随场景变换。片元可通过 `varying` 接收顶点阶段选出的数值，不直接读取此内建。粒子显示路径不使用这个场景实例字段。

读取它的封存材质必须带 `INSTANCE_CUSTOM` 标记；匹配的 `shader_model` 可带四分量，缺省全零。老版本加载器会拒绝此标记，而不会悄悄画成全零。不读取它的材质不封存或上传该数据。见[双后缀及双视图离屏脚本](../../scripts/spatial-instance-custom-smoke.ts)。

### 模型顶点点阵

在 `.mesh` 的展开编辑对象 `domiro.mesh/1` 中设置 `"primitive": "points"`，可另设 `"material": "dots.material.json"` 为整个网格选材质；默认 `triangles`，省略时仍填充普通三角面。用 `domiro mesh inspect <file.mesh>` 查看字段，不要把 JSON 写进二进制文件。点网格按源顶点 ID 各提交一次，包括无面引用的顶点。保留的 `faces`、面角 UV 缝和三角化不增加点。点经过原有模型变换、蒙皮和形态变形；默认局部法线为 +Z，初始 UV/UV2 为零。

`vertex()` 的 `POINT_SIZE` 初始是 1，单位为物理像素，写值限制为 1–64（NaN 回到 1，硬件决定最终栅格舍入）；Vulkan 的可编程大小需要 `largePoints`。`fragment()` 的 `POINT_COORD` 是真实光栅化点内坐标，左上为 `(0,0)`，不是网格 UV。两者只用于点网格。点参与视图深度和 GPU 所有权，支持不透明或现有受限的 cutout；`discard` 的像素不拥有拾取。点不提供 face 抓取授权、粒子显示网格或碰撞面；没有连线、线框或轮廓行为。

本路径不支持 `ALPHA` 混合、屏幕/深度采样材质、光照贴图、普通材质的 `normalTexture`、卡通边、三角面投影或局部灯阴影组合。随包运行不需要作者网格、shader 源或发射器。

[实机验收脚本](../../scripts/spatial-model-points-smoke.ts)接受 `PLAYER OWNERSHIP_PROBE GODOT_DIR GLSLANG_DIR`（probe 构建目标为 `domiro-shader-points-smoke`）。脚本删除作者源后，在 Windows Vulkan 和 WGL 对照 stock Player 的休止／蒙皮姿态截图及 GPU 颜色／所有权样本；不以此证明其他组合或任意显卡的片元精确舍入。

## 时间、视口与相机

空间材质只要编译结果标记了 `uses_time`，桌面 Player 就会按运行时钟请求场景更新，无须再放一条空动画。该判断看的是程序依赖，不会猜某个分支当前是否可见。若效果只在动作期间变化，想让画面结束后真正停绘，可把时间改为由有限长属性轨道驱动的 `uniform`，不要在该程序里继续读取 `TIME`。

| 内建名 | 取值与通道限制 |
| --- | --- |
| `TIME`（全阶段） | Run 的秒值，3600 秒回绕；离线成品截图默认 0。颜色、顶点捕获、拾取和支持的阴影共享该帧时间。 |
| `VIEWPORT_SIZE`（V/F/L）；`FRAGCOORD`、`SCREEN_UV`（F/L） | 当前绘制目标的物理像素尺寸；左上原点、像素中心，`SCREEN_UV = FRAGCOORD.xy / VIEWPORT_SIZE`。`FRAGCOORD.z` 为反向深度，`.w` 为裁剪 W 的倒数。拾取用同尺寸未抖动的目标，不以 ROI 矩形充当视口。 |
| `CAMERA_POSITION_WORLD`、`CAMERA_DIRECTION_WORLD`、`CAMERA_VISIBLE_LAYERS`（V/F）；`MAIN_CAM_INV_VIEW_MATRIX`（V） | 当前视图相机的位置、逆视矩阵 +Z（指向相机后方，而非 `target-eye`）、精确无符号 32 位可见层。每个独立视图中主相机就是该视图的相机，光源通道不能冒充当前视图相机。 |
| `NODE_POSITION_WORLD`、`NODE_POSITION_VIEW`（V/F） | 当前物件局部原点转换到世界、视空间；不是三角形中心或片元位置。 |
| `PROJECTION_MATRIX`、`MODELVIEW_MATRIX`、`MODELVIEW_NORMAL_MATRIX`（V 写入） | 修改后的矩阵用于实体及未抖动拾取的投影、位置和法线；不能与 `ALPHA` 或现有方向阴影路径组合。 |
| `OUTPUT_IS_SRGB`、`CLIP_SPACE_FAR`、`IS_MULTIVIEW`（全阶段）；`VIEW_INDEX`、`VIEW_MONO_LEFT`、`VIEW_RIGHT`、`EYE_OFFSET`（V/F）；`LIGHT_IS_AREA`（L） | 两个后端都采用 Mobile 的线性、反向 Z、单视图约定，依次为 `false`、`0.0`、`false`；`0`、`0`、`1`、零向量；`false`。不代表 XR 或区域灯支持。 |
| `IN_SHADOW_PASS`（V/F/L） | 方向光、Omni 和 Spot 的投影顶点与 cutout 阶段为 `true`；普通相机、R32 拾取、排序、法线/深度快照和 `light()` 为 `false`。顶点可只改变投影几何及其 UV/varying，投影范围按实际变形包围可投影的网格，包括相机外物体。独立 `castShadow` / `receiveShadow` 不变。 |

投影变形限不透明三角网格（含受限的 `discard`）；不支持与 `ALPHA`、点图元、线框、`POSITION`，或依赖活动相机/视口的顶点内建量组合。该标志不提供灯光相机矩阵：按变形后的世界几何拟合投影，仍按普通相机几何接影。视口、像素坐标或活动相机依赖的 cutout 不得用于投影；`MAIN_CAM_INV_VIEW_MATRIX` 仍指当前视图的主相机。见[双后端无源码验证](../../scripts/spatial-shadow-shape-smoke.ts)。

使用 `IN_SHADOW_PASS` 的顶点程序需要 `DOMIRO_SCENE 14` 或更高；旧版 Player 会拒绝该成品，不会把相机轮廓误当成投影轮廓。

## 未接入的阶段输入

| 内建名 | 不支持的原因 |
| --- | --- |
| `EXPOSURE`（全阶段） | Godot 读取相机的发光曝光归一化倒数；Domiro 手动曝光是最终显示倍率，不是此值。 |
| `VERTEX_ID`、`INSTANCE_ID`（V）；`TANGENT`、`BINORMAL`（V/F） | 当前绘制展开成三角角点并分批；GPU 角点索引、R32 所有者都不等于 Godot 的原始顶点或 GPU 实例索引。自定义顶点通道也不提供网格切线手性。 |
| `Z_CLIP_SCALE`（V） | 不提供此深度偏移输出。点阵、作者 `DEPTH` 和顶点 `POSITION` 不会开启它。 |
| `LIGHT_AREA_DIFFUSE_MULTIPLIER`、`LIGHT_AREA_SPECULAR_MULTIPLIER`（L） | 当前只有方向光、全向灯、聚光灯；没有区域灯，`LIGHT_IS_AREA` 恒为 `false`。 |

## 材质输出

| 内建名 | 作用与限制 |
| --- | --- |
| `NORMAL_MAP`、`NORMAL_MAP_DEPTH`（F） | 在 Vulkan/WGL 成品中验证了法线贴图、强度及镜像 UV；切线基由位置与 UV 导数求得，不是导入网格 MikkTSpace 切线。贴图改变受光，不改变轮廓、拾取或碰撞。 |
| `ANISOTROPY`、`ANISOTROPY_FLOW`（F） | 作者控制高光拉长的程度和方向。用两盏方向不同的灯在两个后端验证：纹路旋转 90°，两处亮斑强弱互换；底材覆上部分清漆仍可区分方向。 |
| `BENT_NORMAL_MAP`（F） | 指定接收环境光的方向；shader 写入切线空间编码：XY 从 `[0,1]` 映射到 `[-1,1]`，Z 由 XY 重建。它改变天空环境光的取样方向，不改变 `NORMAL` 的直接受光、轮廓、阴影或碰撞。验证使用左右不同色温的天空和相反方向的贴图。 |
| `CLEARCOAT`、`CLEARCOAT_ROUGHNESS`（F） | 漆层强度和粗糙度独立于底材；Vulkan/WGL 成品分别验证关闭、半强度、全强度和较粗糙的漆层，见 `scripts/surface-optics-smoke.ts`。 |
| `SSS_STRENGTH`（F） | 配合 `sss_mode_skin` 控制主视口面的直接漫反射扩散，见下节。它也仍是旧薄层背光透射的权重，两条路径不是同一效果。 |
| `SSS_TRANSMITTANCE_COLOR`、`SSS_TRANSMITTANCE_DEPTH`、`SSS_TRANSMITTANCE_BOOST`（F） | 默认照明下的不透明薄层背光透色，使用真实阴影深度差。方向光下薄处和厚处 RGB 为 `[166,82,25]` / `[1,0,0]`，两处 alpha 均为 255；另测了点光、聚光。它不采样相邻屏幕像素。 |
| `AO`、`AO_LIGHT_AFFECT`（F） | 前者调制间接漫反射及对应镜面遮蔽；后者控制 AO 对直接光的影响，默认 0。两者都不是自发光、透明度或阴影开关。 |
| `RADIANCE`、`IRRADIANCE`（F） | spatial 的 `vec4` 输出：RGB 是线性间接镜面／漫反射光，A 是与当前环境项的混合权重；混合后仍经材质的光照计算。不同于 `sky()` 的只读 `RADIANCE` 采样器；不需要据此增加一套反射探针系统。 |
| `FOG`（F）、`fog_disabled` | 已接通。逐片元替换／关闭雾；只改变表面 RGB。见[逐材质雾](#逐材质雾)。 |
| `PREMUL_ALPHA_FACTOR`、`ALPHA_SCISSOR_THRESHOLD`、`ALPHA_HASH_SCALE`、`ALPHA_ANTIALIASING_EDGE`、`ALPHA_TEXTURE_COORDINATE`（F） | 见[混合与覆盖](#混合与覆盖)。这些是空间材质的颜色和光栅覆盖输入，不改变物理几何。 |
| `STREAMING_LOD`（F） | 可写 `float`：真实 GPU 反馈，不是当前驻留 mip、相机距离或采样偏置。见[着色器请求纹理清晰度](#着色器请求纹理清晰度)。 |

### 着色器请求纹理清晰度

在不透明 `spatial` 材质的 `fragment()` 写 `STREAMING_LOD`，并将至少一个 `source_color` 采样器绑定为 `"uniforms":{"fabric":{"texture":"textures/fabric.tga","residency":"camera"}}`。普通字符串路径不参与反馈。可选驻留纹理限静态 TGA、边长 ≤2048，和内建驻留共用单场景 32 槽预算。每视图最多 64 个实际反馈材质（含实例覆写），取通过测试的片元中最细的请求；多个离屏相机合并下一次生产帧的需求。

值按 Godot 的 4096 参考边长归一化：`log2(4096 * uvFootprint)`。初值 `32.0`，钳制到 `[-32,32]`，较小表示需要更清晰。每张绑定纹理按自己的较短边换算为实际 mip。GPU 结果在下一逻辑帧消费，细化仍按[相机驻留](assets.md#何时启用按相机驻留)节奏上传；首帧或无反馈时仍用相机估算。换 Run 或重置清除已收集反馈，单张截图不代表已细化。

仅支持标准深度的不透明三角形；不支持 `discard`、自定义深度/投影、线框、点、粒子、模板测试或视口采样器。Vulkan 需要 `fragmentStoresAndAtomics`；OpenGL 需要 `GL_ARB_shader_image_load_store`，且当前链接色彩程序要求同场其他材质也不改变透明、裁切或自定义深度覆盖。这个接口不会启用 Godot 引擎、稀疏页或驱动显存计量。

下面是绑定 `fabric` 的**完整 shader 文件**；上文的 `uniforms` 是材质 JSON 片段，另需工程内的 `textures/fabric.tga` 和实际采样该材质的网格。反馈值根据片元 UV 的变化计算，分别在两轴估算纹理足迹，取较宽的一个。

```glsl
shader_type spatial;
render_mode unshaded;
uniform sampler2D fabric : source_color, filter_linear_mipmap, repeat_disable;

void fragment() {
    float footprint = max(length(dFdx(UV)), length(dFdy(UV)));
    STREAMING_LOD = log2(max(4096.0 * footprint, 0.000001));
    ALBEDO = texture(fabric, UV).rgb;
}
```

调试时以同一镜头和同一纹理制作不写反馈的对照，留出多个逻辑帧让上传完成。已有[无源码驻留回归](../../scripts/spatial-streaming-smoke.ts)包含无驻留绑定的拒绝用例。

### 当前镜头的场景深度

**`hint_depth_texture` 是当前相机的只读输入。** Vulkan/WGL 在透明绘制前按需采样同一视口最近的不透明表面。MSAA 取最大反向 Z 样本；没有命中为 `0`。深度不是世界距离，作者可用 [当前相机的逆投影](../project.md#读取当前相机的不透明深度) 还原。与读取屏幕颜色、改写片元 `DEPTH`、为粒子生成碰撞数据是不同能力。
深度采样器仅支持最近邻、禁用重复；左上原点与 `SCREEN_UV` 一致。WGL 在 GPU 内生成独立的深度快照；如果材质用采样结果决定 `ALPHA`，拾取复用最近一帧成功渲染时的快照，不重新采集深度。

验收对照：薄雾靠近平面时交界渐淡；把平面换远，交界随之改变；在前面放一层只做透明混合、不写深度的玻璃，不应把玻璃当成最近的不透明面。同一场景的正交和透视相机分别取自己的深度。

### 逐材质雾

不声明相关功能的 `spatial` 材质保留场景雾；`render_mode fog_disabled` 跳过该表面的场景雾，并忽略同一着色器写出的 `FOG`。在 `fragment()` 使用 `FOG` 时，取代而不是叠加场景雾：着色完成后在线性光空间执行 `mix(表面 RGB, FOG.rgb, FOG.a)`，之后才做透明混合和输出颜色变换。`FOG` 初值为 `vec4(0.0)`；着色器有使用该变量时，未写的分支不恢复场景雾。半透明光学 Alpha、可见深度和 R32 拾取仍由各自原来的规则决定。

场景体积雾仍只支持 Vulkan。存在逐材质雾的可写深度表面时，体积合成按实际可见样本的标记决定是否应用；其他物体和背景保持自己的雾策略（包括 MSAA）。无体积雾时，Vulkan 和 OpenGL 都能执行局部 `FOG` 混合。当前不支持同一材质同时覆盖雾并使用 `sss_mode_skin`。无源码像素与归属验证：[`scripts/spatial-material-fog-smoke.ts`](../../scripts/spatial-material-fog-smoke.ts)（探针目标 `domiro-spatial-material-fog-probe`）。

### 写入片元深度：`DEPTH`

在不透明、`unshaded` 的三角网格材质中，`fragment()` 可以写 `DEPTH`。这是硬件深度比较和写入，不是透明排序，也不改变模型的物理几何。数值为反向设备 Z：`1.0` 近，`0.0` 远。默认深度测试仍开启，Vulkan/WGL 的颜色和未抖动 R32 拾取使用同一片元程序；随后另一个材质通过 `hint_depth_texture` 读到的是写入后的不透明深度。

每条未 `discard` 的执行路径都必须写入有限的 `[0,1]` 值。上游未写路径没有定义；Domiro 丢弃未赋值、非有限或越界的片元，既不写颜色/深度，也不占有拾取像素，不用插值深度悄悄补当。未使用 `DEPTH` 的普通材质仍按插值深度处理。

不与同材质的 `ALPHA`、非默认混合/深度模式、stencil、点或线框、视口纹理输入、自定义照光或视空间法线/位置、`POSITION`/可写顶点矩阵、顶点 `IN_SHADOW_PASS` 分支组合。使用此材质的对象不能设置 `castShadow` 或 `receiveShadow`，不能作为粒子显示材质；场景不支持 TAA 或体积雾。另一材质读取场景深度不受同材质限制。封装场景中的材料记录必须声明 `FRAGMENT_DEPTH` 并与经认证的着色器包一致；不识别该字段的 Player 拒绝读取。

无源码验收：[`scripts/spatial-fragment-depth-smoke.ts`](../../scripts/spatial-fragment-depth-smoke.ts)，R32 探针构建目标 `domiro-fragment-depth-probe`。双后端验证平卡被横杆遮挡，写深度后仅中段反过来遮挡横杆；颠倒绘制顺序和切换相机均不改变各自正确的像素归属。深度读取材质在卡片中段、横杆和露出的背板分别输出灰阶 `224`、`196`、`170`（两个后端一致）。

### 当前镜头的不透明法线与粗糙度

[`hint_normal_roughness_texture`](../project.md#读取当前相机的不透明法线与粗糙度) 是视图输入，不是 `hint_normal`、`NORMAL_MAP` 或深度梯度。Vulkan/WGL 从实际不透明片元读取相机空间法线和材质粗糙度，MSAA 采用最近不透明深度的同一个样本；无命中以同视图深度 `0` 判定。Godot 4.8 Forward+ 在 `scene_forward_clustered.glsl` 使用 `encode24` 和带动态标记的 7 位粗糙度，`scene_forward_clustered_inc.glsl` 的 `normal_roughness_compatibility` 再归一化法线并解码粗糙度。Domiro 实现后者的作者可见约定，使用独立的 FP16 缓存，不公开 Godot 原始字节。不是对 Godot Mobile 渲染器的能力承诺。

## 混合与覆盖

- `blend_mix` 与不写混合模式相同。`blend_add` 把源色乘 `ALPHA` 后加到目标；`blend_sub` 从目标减去源色乘 `ALPHA`；`blend_mul` 用源色乘目标（**不是**按 `ALPHA` 在原色和乘积之间插值）。`blend_premul_alpha` 使用 `ONE`、`ONE_MINUS_SRC_ALPHA`，按作者提供的 RGB 合成；输出 `PREMUL_ALPHA_FACTOR = ALPHA` 可在光照后预乘，未写时乘数为 1。混合在线性颜色缓冲内完成，颜色状态不改变几何拾取的深度测试。非默认模式使用排序后的透明队列，不投影，暂不与体积雾组合。
- 写 `ALPHA_SCISSOR_THRESHOLD` 后，`ALPHA` 低于该值的片元丢弃，等于阈值仍保留。`ALPHA_HASH_SCALE` 用当前模型空间的变形后位置及片元导数计算 Godot 的散列阈值，比例须为有限正值；不是每帧随机改变遮罩。未启用边缘抗锯齿时，两种裁切模式的保留像素按不透明处理，写入深度，颜色、R32 和适用的阴影投影共享裁切公式。哈希浮点取样不承诺跨驱动逐位相同。
- `alpha_to_coverage` 和 `alpha_to_coverage_and_one` 需要工程显式启用 `"rendering": {"msaa": 4}` 等设备支持的采样数。前者用 `ALPHA` 决定实际覆盖的样本，后者还将入选样本供后续混色的 Alpha 置 1；Vulkan 的后者需设备具备 `alphaToOne`。用 `ALPHA_ANTIALIASING_EDGE` 和 `ALPHA_TEXTURE_COORDINATE` 可在剪切或散列基础上计算纹理边缘宽度（纹理坐标以 texel 为单位）。没有剪切／散列时，A2C 仍可直接用作者给出的 `ALPHA`，但不写深度。
- 对使用 A2C 的视图，颜色光栅通道同时记录实际写入样本的三角形标识和反向深度；请求 R32 后，在 GPU 上选择最近的有效样本，相同深度优先较低的样本索引。全无覆盖回到下方可见几何或空像素；更近的不透明表面继续拥有像素。不强开 MSAA，不用单样本透明度阈值猜测硬件掩码。场景没有 A2C 时不增加该附件；有 A2C 但其三角形均被该视图的可见层过滤时也不分配。

本路径使用 Godot 4.8 Mobile 的 `material_storage.cpp::blend_mode_to_blend_attachment` 和 `scene_forward_aa_inc.glsl`。支持默认深度的三角网格；带透明度的自定义覆盖限无光照、无视空间片元依赖。A2C 的逐样本拾取暂不与 TAA、体积雾、模板、深度覆写／反转／禁用／预通道、视口纹理、线框、轮廓、皮肤扩散、透明接影、非默认混合、点图元或粒子同场景使用。封装行 `SPATIAL_COVERAGE` 必须与已认证的着色器一致；单采样调用拒绝 A2C。

离屏复验：[双后缀无源码脚本](../../scripts/spatial-coverage-smoke.ts)，按 `PLAYER RENDERER PROBE GODOT_DIR GLSLANG_DIR` 传入 Windows Vulkan/WGL 构建，探针目标为 `domiro-spatial-coverage-probe`。脚本验证默认／显式 `blend_mix`、裁切和散列投影、半覆盖边缘的实际多样本归属；单采样 Renderer 对 A2C 明确返回错误。Win32 的指针抓取读取同一帧的 R32；只提供几何拾取的平台不接受 A2C 与指针抓取一起使用。

## `render_mode` 与 stencil

**物体间绘制遮罩。** 在开口网格自己的 `.gdshader` 或 `.shader` 中写 `stencil_mode write, 201;`，在鱼等需要裁切的网格材质中写 `stencil_mode read, compare_equal, 201;`。模板引用值为 `1..255`，`0` 保留为每个相机清屏时的空值；读材质必须有相同引用值的写材质。`compare_not_equal` 显示开口之外；写材质也可显式写 `compare_always`。读写材质都须使用 `ALPHA` 和默认混合/深度模式。

Vulkan/WGL 对写入网格按变形后的几何进行真实模板写入：在不透明深度测试通过处记录引用值，不改颜色或深度。随后按正常顺序混合材质；写入材质的 `ALPHA=0` 让网格只留下开口，不成为可见像素或拾取对象。读取材质的颜色和 R32 拾取使用同一模板比较；每次绘制当前相机前清空模板。重叠的写材质按场景顺序覆盖引用值，不是可叠加的位集合。不声明 stencil 的场景不分配模板附件。

普通模板场景限单采样，不与 TAA、方向／局部阴影、体积雾、粒子、点网格、卡通轮廓、透明接影或空间视口快照一起使用。不支持同一材质同时读写及其他比较。不能使用 GPU 归属的平台拒绝与指针抓取组合。

[无源码成品回归](../../scripts/spatial-stencil-smoke.ts)在 RTX 4070 Ti 上用 Vulkan/WGL 验证了星形开口移动、旧位置清除、不透明物体遮挡写入、另一相机按可见层隐藏遮罩、独立物体与无模板对照一致，以及 R32 归属随开口变化。两种后端各自的离线 Player 首帧与留存会话逐字节一致。

- **只在遮挡时显示标记**：`render_mode unshaded, depth_test_inverted;` 配合 `ALPHA`。反向 Z 使用严格 `LESS`，只在片元位于已经写入的不透明深度后面时着色；未遮挡、等深和没有挡板的片元均不显示。需要分离写入物体和显示物体时，用 `stencil_mode write_depth_fail, 201;`（写材质可以 `ALPHA=0.0`），显示材质用 `depth_test_disabled` 加 `stencil_mode read, compare_equal, 201;`。两种标记均不占用 R32，遮挡物仍可被选中。
- **两个移动遮罩取交集**：在参与遮罩的每个 `domiro.material/1` 加 `"stencilBits": true`。两个写材质分别用 `stencil_mode write, 1;` 和 `stencil_mode write, 2;`，读取材质用 `stencil_mode read, compare_equal, 3;`。写入保留其他位，读取要求指定的位全部成立；各写网格可独立移动。支持八个单比特写组，不与旧的逐字节模板或 `write_depth_fail` 混用。`stencilBits` 是 Domiro 材质扩展，不是 Godot 指令。
- **透明材质的近不透明部分先写深度**：`render_mode unshaded, depth_prepass_alpha;` 配合 `ALPHA`。按 Godot 4.8 Forward+／Compatibility 的相机阈值，在正常透明混合前只让 `ALPHA >= 0.99` 的片元写深度，不写颜色；低于阈值的透明边缘继续混合。不声明此模式的纱材质不会执行深度预通道。限默认深度和 `blend_mix` 的三角网格；不与模板、TAA、体积雾、皮肤扩散或视口快照同场景使用。物理几何不变。

以上三个配置使用严格校验的 `OCCLUSION` 封装字段。遮挡标记及透明预通道不与 alpha-to-coverage 的逐样本拾取同场景使用。RTX 4070 Ti Vulkan/WGL 的[无源码回归](../../scripts/spatial-occlusion-smoke.ts)验证了墙仍拥有标记像素、两遮罩交集随各自移动和相机可见层变化、以及预通道只挡住硬芯后面的纱而保留软边和前方纱。探针目标 `domiro-spatial-occlusion-probe`；每组离线 Player 图像与带 R32 探针的留存会话逐字节一致。

- **当前接受**：`blend_mix`、`depth_draw_opaque`、`depth_test_default`、`cull_back`、`cull_front`、`cull_disabled`、`unshaded`、`ambient_light_disabled`、`fog_disabled`、`diffuse_lambert`、`diffuse_burley`、`diffuse_lambert_wrap`、`diffuse_toon`、`specular_schlick_ggx`、`specular_toon`、`specular_disabled`。Sky 环境照明仍只在 Vulkan；`specular_disabled` 关闭直接镜面，不等于关环境反射。
- **主渲染已有数据或状态，但没有逐材质的端到端语义**：`world_vertex_coords`、`skip_vertex_transform`（待明确输出空间、光源几何捕获和排序）；`shadows_disabled`（上游关闭受阴影，不是关闭投影）；`depth_draw_always`、`depth_draw_never`（需要明确独立的深度和拾取行为）。
- **`wireframe`**：在三角网格的 spatial 材质中声明 `render_mode wireframe`，只光栅化实际三角边（含三角化的内部共享边），不填面；原网格和蒙皮不变。保留该材质的正反面剔除和默认反向 Z 深度；颜色与 R32 拾取使用同一线光栅化方式。线宽由后端的原生 1 像素线规则决定，不是外轮廓、点阵或新的线模型。Vulkan 需要 `fillModeNonSolid`。

  仅支持不透明及现有受限的 cutout 材质。不与 `ALPHA`、点图元及内建点输入、该材质的 stencil、空间视口纹理读取、粒子显示网格、`castShadow` 或 `vertex()` 的 `IN_SHADOW_PASS` 分支组合；同场景的 normal/roughness 视口快照也不支持。未声明 `wireframe` 的材质仍按原本图元绘制。无源码硬件验收：[`scripts/spatial-model-wireframe-smoke.ts`](../../scripts/spatial-model-wireframe-smoke.ts)，ownership probe 构建目标为 `domiro-shader-wireframe-smoke`。
- **`depth_test_disabled`**：仅颜色在排序后的透明队列中关闭深度读写，与 Godot 4.8 Mobile 的 `uses_alpha_pass()` 和原生深度状态一致。默认材质照常被遮挡；R32 与 CPU 抓取仍按物理遮挡处理。这不是 `DEPTH` 输出或 UI 覆盖层。[徽章示例与限制](../project.md#让徽章穿过遮挡显示)。
- **间接镜面遮蔽**：`specular_occlusion_disabled` 关闭环境镜面遮蔽，不关闭直接光、漫反射 AO 或方向性环境光取样。
- **`vertex_lighting`**：将方向、Omni 和 Spot 的直接光在三角网格顶点计算，再按透视正确方式插值漫反射与高光；默认不声明时仍逐片元求光。沿用固定 Godot Mobile 的 Lambert（可选 `diffuse_lambert_wrap`）与归一化 Blinn，`specular_disabled` 关闭直接高光。F 保留底色、金属度、镜面颜色、自发光和环境计算；F 的法线贴图不重新计算已插值的直接光。方向阴影按首盏方向光的插值占比修正；与 Mobile 一样不采样 Omni/Spot 阴影。限不透明三角形；不与自定义 `light()`、`LIGHT_VERTEX`、皮肤散射／薄层透色或粒子拖尾组合。
- **当前仍拒绝**：`ensure_correct_normals`、`debug_shadow_splits`（当前方向阴影非 Godot PSSM 分段）。各特殊管线的组合限制见对应章节。

无源码实机复验：[逐顶点照明脚本](../../scripts/spatial-vertex-lighting-smoke.ts)（`PLAYER PROBE GODOT_DIR GLSLANG_DIR`，probe 构建目标 `domiro-vertex-lighting-probe`）。RTX 4070 Ti 的 Vulkan/WGL 上，窄绿聚光灯的中心逐顶点粗网格为 0、细分网格为 169、默认逐片元粗网格为 172（8 位 sRGB）。改变光锥、全向灯距离或关闭光源不改变 R32 拾取；两个后缀各自的离线 Player 首帧与留存会话逐字节一致。

## 皮肤漫反射扩散（Vulkan）

在受光的空间材质声明 `render_mode sss_mode_skin;`，在 `fragment()` 写入 `SSS_STRENGTH`（`0` 关闭，正值上限为 `1`）。使用 Godot 4.8 Forward+ 的 11 采样 RGB 皮肤核和两向滤波。Domiro 只扩散实际已遮挡的**直接漫反射**，在真实不透明深度和皮肤掩码内采样；不扩散自发光、环境光、镜面、眼睛或背景，也不修改深度、拾取和 alpha。这比上游将自发光与漫反射并到同一附件更严格。没有启用皮肤材质的视图不分配散射附件或运行散射 pass。

支持 Vulkan 单采样受光不透明三角面。场景体积雾在散射后合成，其他材质的 `fog_disabled` 仍独立生效。皮肤材质本身不能同时声明 `FOG` / `fog_disabled` 或旧薄层 `SSS_TRANSMITTANCE_*`；不支持 OpenGL、MSAA、TAA、顶点光照、自定义投影、normal/depth 视口读取，以及需要不同不透明附件的点网格、粒子、轮廓、阴影专用面、stencil 和透明深度预写。

验收入口：[`scripts/spatial-skin-diffusion-smoke.ts`](../../scripts/spatial-skin-diffusion-smoke.ts)。
RTX 4070 Ti 无源码 Vulkan 实测：实际投影边界两侧的红通道从 `[127,0]` 变为 `[128,67]`（半强度）与 `[128,76]`（全强度）；带体积雾时从 `[111,50]` 变为 `[111,78]`。零强度与未声明模式逐字节一致；整帧蓝色自发光通道及 alpha 不变，另材质眼睛和背景像素保持不变。显式 OpenGL 拒绝执行，不会降级成无散射。

## 透明接影面（Vulkan）

- **只显示实际投影**：材质文件 `{"format":"domiro.material/1","shadowOnly":true}`。接影三角网格实例使用 `receiveShadow:true`，不设置 `castShadow`；真正的遮挡实例使用 `castShadow:true`。按普通规则启用方向阴影或本地灯阴影。在有效阴影图中取各灯遮挡率的最大值作为黑色投影的不透明度；没有投影时为透明黑，不因光源距离、环境光颜色或无灯而出现地板。普通材质不变。
- **Godot `render_mode shadow_to_opacity`**：支持带显式 `ALPHA` 的普通有光照 `fragment()`。与 Godot Mobile 相同，参与内置光照的灯用 `min(alpha, clamp(1 - attenuation, 0, 1))` 限制 Alpha，其中衰减包含实际阴影和局部灯距离／光锥；最后以着色后的漫反射环境光长度为上限。直射或环境光条件不同，视觉结果可能不同于只显示投影的标准材质：另一盏未被遮挡的方向灯可将 Alpha 降为零，无灯时也可能留下环境光限制后的 Alpha。此模式保留片元颜色与光照，不是 `shadowOnly` 的别名。
- 两种接影合成都不写入不透明深度，不取得 R32 拾取归属；后面的正常物体仍可以参与绘制和拾取。不读取桌面、其他窗口或屏幕背景。`shadowOnly:true` 不与其他材质参数同用；Godot 模式不支持 `vertex()`、自定义 `light()`、`unshaded`、`discard` 或视口纹理。两者暂不支持体积雾、点网格、粒子绘制材质或 OpenGL。

[硬件烟测](../../scripts/shadow-receiver-smoke.ts)先封包再删除作者源文件；RTX Vulkan 成品检查方向灯及 Omni 投影、移动遮挡物后旧位置 Alpha 归零、无灯／无投影物／关阴影及普通接影对照，留存 GPU 会话检查 R32 穿透。另在不切换输入桌面的 [Windows 私有桌面](../../scripts/windows-shadow-receiver-probe.py)检查正式透明窗口和实际呈现记录；RGBA 像素证据来自离屏输出，不采集桌面。

## 实现与离屏验证

现状由 [`host_spatial.hpp`](../../tooling/godot-shader/host_spatial.hpp)、[打包判定及包装器](../../cli/render-shader.ts)、[相机与绘制配置](../../runtime/shaders/scene_config.glsl)、[顶点输出](../../runtime/shaders/godot_vertex_host.glsl)、[阴影顶点阶段](../../runtime/shaders/shadow_cutout.vert) 交叉核对。Windows RTX 的[内建回归](../../scripts/spatial-bindings-smoke.ts)使用两种扩展名，打包后删除源文件；正交探针检查像素中心、两个物件的矩阵/原点、可见层最高位、单视图常量、背面法线和顶点矩阵写入。Vulkan/WGL 的留存会话还验证 `TIME=0 → 0.75 → 0` 改变颜色和 R32 归属，重播完全一致，并拒绝矩阵写入与方向阴影组合。

[透视回归](../../scripts/spatial-perspective-bindings-smoke.ts)另验证反向深度和裁剪 W 倒数、三个矩阵各自作用及顶点位移后的 cutout 孔洞。正交和透视成品在两种硬件后端上均通过；每个后端的离线 Player 输出与同后端的留存会话首帧逐字节一致。

其他 RTX 双后端验证：[模型局部几何](../../scripts/shader-model-space-smoke.ts)、[光照](../../scripts/spatial-lighting-smoke.ts)（对比 Godot Mobile）、[varying](../../scripts/spatial-varying-smoke.ts)、[cutout、R32、阴影](../../scripts/spatial-discard-smoke.ts)。
