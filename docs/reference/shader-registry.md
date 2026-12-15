# Godot 着色器：宿主与名称索引

先用[着色器入门](../guides/shaders.md)检查自己的工程，再到本页按 `shader_type` 和阶段查名字。表格对照固定 Godot 4.8 修订 `a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28`：[宿主注册表](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_types.cpp#L67-L554) · [通用函数签名](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_language.cpp#L2471-L3593) · [Domiro 绑定入口](assets.md#着色器不是编辑器或通用-godot-场景)。`.shader` 与 `.gdshader` 共用本表；**上游注册项不等于 Domiro 支持项**。

## 按效果找入口

空间材质常用的雾、覆盖、遮挡、实例数据、顶点照明、皮肤散射、纹理驻留和粒子拖尾见[八组空间效果](shader-spatial.md#八组常用-spatial-效果)。以下是其他常见目标；请进入分项页面核对具体后端与组合。

| 作者要做的事 | 可以使用的入口与边界 |
|---|---|
| 让玻璃扭曲后面的物体、把另一角度的画面画到镜面上 | 提供 **Domiro 自己的视口**已绘制画面，以及按需渲染的另一台相机纹理。不是桌面截图、内置镜子特效或自动追踪离屏光线。 |
| 金属物件从厨房移到卧室，映出的房间随之变化 | Vulkan 成品支持按房间保存的静态反射环境。参与的有环境光照的空间材质按实例原点选房间；范围外仍用天空，移动的人不会更新已经保存的倒影。这是间接镜面反射，不是漫反射 GI。见[静态房间反射](assets.md#静态房间反射)。 |
| 红墙把间接光反弹到白柜门上 | `domiro build` 可从静态场景烘焙一跳间接漫反射。静态物体用各自的 UV2，移动物体采样世界空间光照网格。Vulkan 成品中，白柜门随红墙／蓝墙变色，遮住反弹光后恢复黑色。金属的房间反射独立，不需要一起开。**不纳入 SDFGI、VoxelGI。** 见[独立开关验证](../../scripts/baked-gi-smoke.ts)。 |
| 角色被墙挡住时仍显示身上的徽章 | 指定材质可忽略遮挡绘制；普通材质照常。Vulkan/WGL 成品里徽章在墙后可见，但同一点拾取返回墙；徽章在墙前才返回徽章。见[空间深度模式](shader-spatial.md#render_mode-与-stencil)。 |
| 平面画成球后，用球面而非卡片的深度挡住细杆 | `DEPTH` 改写片元深度而不跳过遮挡。Vulkan/WGL 成品中卡片中央遮住细杆，两端仍可见；独立深度纹理读取实际结果，R32 与可见物件一致。不生成可碰撞的几何。见[成品验证](../../scripts/spatial-fragment-depth-smoke.ts)。 |
| 让薄雾贴近桌面时柔和淡出 | 空间材质可按需读取**当前相机**已绘制的不透明场景深度（`hint_depth_texture`）。深度不是颜色或以米计的距离，作者可按该相机的投影还原位置；不包含桌面、其他镜头或物理碰撞。 |
| 给同色纸盒的折边描线 | 可按需读取当前镜头最近的不透明表面的朝向和粗糙度（`hint_normal_roughness_texture`）。是否描线由 shader 决定；不采集系统桌面，不用深度梯度冒充真实表面朝向。无读取者时不分配这张纹理。 |
| 让同一物体只在某个镜头中出现 | 每台相机可筛选哪些 3D 物体入镜，默认不区分相机；对象不需要复制。不是操作系统窗口或桌面合成层。 |
| 把监视器镜头拍暗、不影响主镜头 | 每台相机可选手动曝光；不改动灯光或材质，不默认提供自动测光。 |
| 让皮包显出压花、拉长金属高光、给底材上漆、让薄耳缘透光 | 法线贴图只改变受光；各向异性控制高光方向；清漆是独立表层；薄材质背光不等于能看穿模型。均由作者按材质选用。 |
| 用一份模型做尾尖发光、星点或全息线框 | 作者可给顶点涂色，由 shader 决定如何使用渐变；模型也可选只画随姿态移动的顶点，或只画三角边。两种画法不填面，也不影响默认实心模型。 |
| 分别标记裙摆的摆动幅度和遇水程度 | 作者可单独保存逐顶点的数值，由 shader 决定含义。它们不占用顶点颜色，未使用的模型不分配这些通道；不等于每个模型实例各有一份数值。 |
| 让游动的鱼只出现在移动的星形开口里 | 一个 3D 物体可给指定的其他物体做绘制遮罩，不剪掉几何或改变碰撞，也不遮罩无关角色。 |
| 用 2D 灯笼照出窗框的影子 | 作者标记挡光轮廓，由灯和轮廓的相对位置产生遮挡。不是让每张图片自动挡光。 |
| 在 3D 场景使用太阳、灯泡或手电筒 | 支持方向光、全向灯和聚光灯，不支持区域灯。发光材质不等于面光源。局部灯可逐灯开启动态阴影；实例分别选择投射和接收，默认关闭。关闭受影不等于不受光。 |
| 在桌宠脚下只留下活动的影子 | 作者可让指定接影材质本身不可见；影子移开后，原位置恢复透明，不出现一块方形地板。只绘制到 Domiro 自己的窗口。 |
| 让影子展开翅膀，而角色本身不变 | 同一份模型和材质，shader 可在投影时使用不同的顶点形状（`IN_SHADOW_PASS`）。角色和拾取仍用可见形状；按物体开启投射和接收的规则不变。 |
| 让项目或某个镜头改变环境照明 | 环境值按字段从全局默认、项目到当前相机覆盖。普通材质设置自己的颜色和受光方式，不复制整套环境设置；特殊表面效果由 shader 实现。 |
| 画花瓣、光带或雨滴 | 按发射器选图片或自定义模型与材质；拖尾另行开启，不开启不保留轨迹。可指定模型挡住粒子；移动或旋转复用原形，只有作者为它开启随形变更新才追踪变形后的表面。碰撞后的表现由程序决定。 |
| 移动时吐出的泡泡带一点向前的速度 | shader 可读取**发射位置**的实际世界速度（`EMITTER_VELOCITY`）；作者决定新粒子取多少。它不是粒子的当前速度，框架也不自动拖着已经发出的泡泡走。 |
| 远景先显示小图，靠近后再看清纹理 | [按相机驻留](assets.md#何时启用按相机驻留)由作者为纹理开启，默认一次装好。不透明空间材质可以额外用真实 GPU 反馈 `STREAMING_LOD` 请求细化；快速换镜头时可能暂时显示低清版本。 |
| 让帽檐下的开口朝向暖色天空 | [`BENT_NORMAL_MAP`](shader-spatial.md#材质输出)改变环境光的取样方向；不改变手电照射下的直接受光、轮廓或碰撞。 |

## 先看依赖，再看名字

|依赖链|当前真实提供者与边界|检查方法|
|---|---|---|
|语言 → 类型、常量、数学函数 → 目标着色语言|沿用上游解析与类型检查；具体重载还取决于 GLSL 版本、阶段、sampler 和驱动。|保留一致语义，区分前端通过与能实际打包。|
|Run 时钟、视口、相机、模型 → 阶段输入|空间 `TIME`、物理像素视口/坐标、当前镜头和物件数据都有绑定。|明确变量属于哪个通道；主相机数据不等于逐灯阴影相机，最终曝光不等于 Godot 的自发光归一化。|
|网格、实例、姿态 → 顶点 → 插值 → 片元|位置、法线、双 UV、逐角点颜色和自定义数值都有真实输入；蒙皮后的位置与原始骨骼索引和权重各自提供，不能用其一反推另一项。|三角角点顺序、物体拾取编号都不能冒充上游顶点或实例编号。|
|材质、灯、环境 → 片元输出 → 着色/深度/阴影/拾取|方向光、天空环境光、透明、遮罩都有 GPU 实证。空间 AO 输出不是屏幕空间 AO 系统，空间 `RADIANCE` 输出也不是 sky 的 `RADIANCE` 采样器。|改覆盖或深度时，验证颜色和拾取；有对应阴影通道时同时核对投影。|
|2D 四边形/原生面板 → Canvas 像素与光|主视口和 Windows 原生面板有不同的尺寸、快照和灯光来源；原生控件文字不是任意可采样的画布。|先选挂载目标。`REGION_RECT` 是源纹理区域，不是输出裁剪矩形。|
|粒子发射器 → 固定步模拟 → 每粒子状态/碰撞/子发射|选择实际关节作为发射源时，着色器可读已提交姿态的世界变换与速度；静止或初始速度为零。已有粒子不会自动跟着发射源移动。|参见[粒子](shader-particles.md)的取样时点和作用域。|
|天空/雾/纹理拷贝 → 环境、体积场或纹理附件|三类均有专用 Vulkan 宿主，分别限制灯光选择、取样范围与附件格式。|先查分项参考，不要拿普通材质的绑定规则套到这些宿主。|
|数据没有对应宿主 → 无法运行|例如 XR 双眼场景；普通单目相机不是双眼。|不用名称相近的变量或常量填补缺失语义。|

### 从上游名字查到成品

1. **找名字和阶段。** 例如 `spatial.fragment` 的 `UV`：先确认上游允许，再查宿主传来的确实是网格插值 UV。
2. **查输入究竟是什么。** `BONE_INDICES`、`BONE_WEIGHTS` 是原始绑定信息，但空间顶点的 `VERTEX` 已经蒙皮；不要在程序里自动蒙皮一次。
3. **有写入就验证它影响的结果。** 例如改写 `MODELVIEW_MATRIX` 要让新位置可见并可拾取、旧位置留空；方向阴影等组合另有独立约束。
4. **确认资源来源。** 房间反射使用封包烘焙环境，另一台相机纹理使用实际相机；同样能看到室内画面不代表两个输入可以互换。

**语言与资源的边界**：宏、条件编译、相对或 `res://` 的 `.gdshaderinc` 由构建前端处理；`uniform` 的数值、矩阵、纹理绑定还受目标宿主与数据格式约束，不能从变量计数推导。见[编译器与包含约束](../../tooling/godot-shader/README.md)、[材质与 uniform](assets.md#着色器不是编辑器或通用-godot-场景)。`hint_screen_texture`、`hint_depth_texture` 是采样器提示，不是注册表漏掉的阶段变量；需要由同一视口在正确时点提供附件，不能用随包普通纹理或桌面截图替代。

## 数量与读法

6 种类型、183 个全局去重的变量/常量拼写、317 条“类型 × 阶段 × 名称”注册；62 个 render_mode 选项（按宿主累计），另有 spatial 的 10 个 stencil_mode 选项。阶段专用函数 5 个名字、10 条注册；通用函数 127 个名字、751 行重载登记（含构造函数）。这些是上游分母，**不是通过率**。

|类型|阶段内注册行数|类型内不同变量名|render_mode 选项|逐项依赖与现状|
|---|---:|---:|---:|---|
|`spatial`|136|95|38|[分项说明](shader-spatial.md)|
|`canvas_item`|54|39|10|[分项说明](shader-canvas.md)|
|`particles`|66|40|4|[分项说明](shader-particles.md)|
|`sky`|38|38|4|[分项说明](shader-sky.md)|
|`fog`|12|12|0|[分项说明](shader-fog.md)|
|`texture_blit`|11|11|6|[分项说明](shader-blit.md)|

### 各宿主怎么选

|宿主|适合用来做什么|查阅时注意|
|---|---|---|
|`spatial`|给 3D 网格着色，提供模型、相机及光照数据，可以在支持的组合下控制覆盖、深度或阴影轮廓。|主相机和阴影通道的视图不是一份；改变几何时要检查画面和可见像素的归属。|
|`canvas_item`|四边形顶点编号和对角线已对齐。点光覆盖纹理采用片元改写后的 `VERTEX`；法线、镜面纹理和显式遮挡轮廓有对应输入。|主场景四边形和原生面板子节点不是同一绘制目标，不能把原生控件背后的桌面当作可采样纹理。|
|`particles`|`INTERPOLATE_TO_END`、`AMOUNT_RATIO`、静态发射器变换均已绑定。随已提交关节移动的发射器提供出生时可读的世界速度。|这是输入，不会强制改变每个粒子的运动；速度是否继承和继承多少由作者决定。|
|`sky`|38 个名字均有映射；`RADIANCE` 使用八面体纹理存储，支持的取样路径有成品像素对照，显式梯度 `textureGrad(RADIANCE,…)` 在打包时拒绝。|能用 `texture` 不等于 cubemap 的所有重载都满足原语义。应分开标明角度、过滤、通道和后端限制。|
|`fog`|12 个名字都有数据来源，无专用阶段函数、无渲染模式。体积坐标、形状距离、密度等已接。|自定义体积纹理绑定、环境体积光和时间重投影是其他能力，不是漏掉 `DENSITY` 或 `SDF`。|
|`texture_blit`|11 个名字、6 种混合模式均有映射；同一源槽可以用不同过滤和重复策略读取。颜色、HDR、mip 切片、多个输出均有 Vulkan 成品验收。|上游限制同一自定义 sampler 形参混用不同采样状态；`discard` 和片元导数也不是这个版本 `blit()` 的可用能力。|

## 名称索引（上游原名）

按上游注册顺序与声明分组。global/constants 对该类型共享，不重复展开到各入口。下表的「可写」指在上游注册表中不是 const；是否产生效果还要查分项说明的阶段、读写方向及后端限制。

### spatial

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`、`EXPOSURE`|
|global|bool|只读|`IN_SHADOW_PASS`|
|constants|float|只读|`PI`、`TAU`、`E`、`CLIP_SPACE_FAR`|
|constants|bool|只读|`OUTPUT_IS_SRGB`、`IS_MULTIVIEW`|
|vertex|vec3|可写|`VERTEX`、`NORMAL`、`TANGENT`、`BINORMAL`|
|vertex|vec4|可写|`POSITION`、`COLOR`|
|vertex|vec2|可写|`UV`、`UV2`|
|vertex|float|可写|`POINT_SIZE`、`Z_CLIP_SCALE`、`ROUGHNESS`|
|vertex|int|只读|`INSTANCE_ID`、`VERTEX_ID`、`VIEW_INDEX`、`VIEW_MONO_LEFT`、`VIEW_RIGHT`|
|vertex|vec4|只读|`INSTANCE_CUSTOM`、`BONE_WEIGHTS`、`CUSTOM0`、`CUSTOM1`、`CUSTOM2`、`CUSTOM3`|
|vertex|uvec4|只读|`BONE_INDICES`|
|vertex|mat4|只读|`MODEL_MATRIX`、`VIEW_MATRIX`、`INV_VIEW_MATRIX`、`INV_PROJECTION_MATRIX`、`MAIN_CAM_INV_VIEW_MATRIX`|
|vertex|mat3|只读|`MODEL_NORMAL_MATRIX`|
|vertex|mat4|可写|`PROJECTION_MATRIX`、`MODELVIEW_MATRIX`|
|vertex|mat3|可写|`MODELVIEW_NORMAL_MATRIX`|
|vertex|vec2|只读|`VIEWPORT_SIZE`|
|vertex|vec3|只读|`NODE_POSITION_WORLD`、`CAMERA_POSITION_WORLD`、`CAMERA_DIRECTION_WORLD`、`NODE_POSITION_VIEW`、`EYE_OFFSET`|
|vertex|uint|只读|`CAMERA_VISIBLE_LAYERS`|
|fragment|vec3|只读|`VERTEX`、`VIEW`、`NODE_POSITION_WORLD`、`CAMERA_POSITION_WORLD`、`CAMERA_DIRECTION_WORLD`、`NODE_POSITION_VIEW`、`EYE_OFFSET`|
|fragment|vec3|可写|`LIGHT_VERTEX`、`NORMAL`、`TANGENT`、`BINORMAL`、`NORMAL_MAP`、`BENT_NORMAL_MAP`、`ALBEDO`、`BACKLIGHT`、`EMISSION`|
|fragment|vec4|只读|`FRAGCOORD`、`COLOR`|
|fragment|bool|只读|`FRONT_FACING`|
|fragment|float|可写|`NORMAL_MAP_DEPTH`、`PREMUL_ALPHA_FACTOR`、`ALPHA`、`METALLIC`、`SPECULAR`、`ROUGHNESS`、`RIM`、`RIM_TINT`、`CLEARCOAT`、`CLEARCOAT_ROUGHNESS`、`ANISOTROPY`、`SSS_STRENGTH`、`SSS_TRANSMITTANCE_DEPTH`、`SSS_TRANSMITTANCE_BOOST`、`AO`、`AO_LIGHT_AFFECT`、`DEPTH`、`ALPHA_SCISSOR_THRESHOLD`、`ALPHA_HASH_SCALE`、`ALPHA_ANTIALIASING_EDGE`、`STREAMING_LOD`|
|fragment|vec2|只读|`UV`、`UV2`、`SCREEN_UV`、`POINT_COORD`、`VIEWPORT_SIZE`|
|fragment|vec2|可写|`ANISOTROPY_FLOW`、`ALPHA_TEXTURE_COORDINATE`|
|fragment|vec4|可写|`SSS_TRANSMITTANCE_COLOR`、`FOG`、`RADIANCE`、`IRRADIANCE`|
|fragment|uint|只读|`CAMERA_VISIBLE_LAYERS`|
|fragment|int|只读|`VIEW_INDEX`、`VIEW_MONO_LEFT`、`VIEW_RIGHT`|
|fragment|mat4|只读|`MODEL_MATRIX`、`VIEW_MATRIX`、`INV_VIEW_MATRIX`、`PROJECTION_MATRIX`、`INV_PROJECTION_MATRIX`|
|fragment|mat3|只读|`MODEL_NORMAL_MATRIX`|
|light|mat4|只读|`MODEL_MATRIX`、`VIEW_MATRIX`、`INV_VIEW_MATRIX`、`PROJECTION_MATRIX`、`INV_PROJECTION_MATRIX`|
|light|vec2|只读|`VIEWPORT_SIZE`、`UV`、`UV2`、`SCREEN_UV`|
|light|vec4|只读|`FRAGCOORD`|
|light|vec3|只读|`NORMAL`、`VIEW`、`LIGHT`、`LIGHT_COLOR`、`LIGHT_AREA_DIFFUSE_MULTIPLIER`、`LIGHT_AREA_SPECULAR_MULTIPLIER`、`ALBEDO`、`BACKLIGHT`|
|light|float|只读|`SPECULAR_AMOUNT`、`ATTENUATION`、`METALLIC`、`ROUGHNESS`|
|light|bool|只读|`LIGHT_IS_DIRECTIONAL`、`LIGHT_IS_AREA`|
|light|vec3|可写|`DIFFUSE_LIGHT`、`SPECULAR_LIGHT`|
|light|float|可写|`ALPHA`|

- `render_mode`：`blend_mix`、`blend_add`、`blend_sub`、`blend_mul`、`blend_premul_alpha`、`depth_draw_opaque`、`depth_draw_always`、`depth_draw_never`、`depth_prepass_alpha`、`depth_test_default`、`depth_test_disabled`、`depth_test_inverted`、`sss_mode_skin`、`cull_back`、`cull_front`、`cull_disabled`、`unshaded`、`wireframe`、`diffuse_lambert`、`diffuse_lambert_wrap`、`diffuse_burley`、`diffuse_toon`、`specular_schlick_ggx`、`specular_toon`、`specular_disabled`、`skip_vertex_transform`、`world_vertex_coords`、`ensure_correct_normals`、`shadows_disabled`、`ambient_light_disabled`、`shadow_to_opacity`、`vertex_lighting`、`particle_trails`、`alpha_to_coverage`、`alpha_to_coverage_and_one`、`debug_shadow_splits`、`fog_disabled`、`specular_occlusion_disabled`。
- `stencil_mode`：`read`、`write`、`write_depth_fail`、`compare_always`、`compare_less`、`compare_equal`、`compare_less_or_equal`、`compare_greater`、`compare_not_equal`、`compare_greater_or_equal`。

### canvas_item

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`|
|constants|float|只读|`PI`、`TAU`、`E`|
|vertex|vec2|可写|`VERTEX`、`UV`|
|vertex|vec4|可写|`COLOR`|
|vertex|float|可写|`POINT_SIZE`|
|vertex|mat4|只读|`MODEL_MATRIX`、`CANVAS_MATRIX`、`SCREEN_MATRIX`|
|vertex|vec4|只读|`INSTANCE_CUSTOM`、`CUSTOM0`、`CUSTOM1`|
|vertex|int|只读|`INSTANCE_ID`、`VERTEX_ID`|
|vertex|bool|只读|`AT_LIGHT_PASS`|
|vertex|vec2|只读|`TEXTURE_PIXEL_SIZE`|
|fragment|vec2|可写|`VERTEX`、`SHADOW_VERTEX`|
|fragment|vec3|可写|`LIGHT_VERTEX`、`NORMAL`、`NORMAL_MAP`|
|fragment|vec4|只读|`FRAGCOORD`、`SPECULAR_SHININESS`、`REGION_RECT`|
|fragment|float|可写|`NORMAL_MAP_DEPTH`|
|fragment|vec2|只读|`UV`、`TEXTURE_PIXEL_SIZE`、`SCREEN_UV`、`SCREEN_PIXEL_SIZE`、`POINT_COORD`|
|fragment|vec4|可写|`COLOR`|
|fragment|sampler2d|只读|`TEXTURE`、`NORMAL_TEXTURE`、`SPECULAR_SHININESS_TEXTURE`|
|fragment|bool|只读|`AT_LIGHT_PASS`|
|light|vec4|只读|`FRAGCOORD`、`COLOR`、`SPECULAR_SHININESS`、`LIGHT_COLOR`|
|light|vec3|只读|`NORMAL`、`LIGHT_POSITION`、`LIGHT_DIRECTION`、`LIGHT_VERTEX`|
|light|vec2|只读|`UV`、`SCREEN_UV`、`TEXTURE_PIXEL_SIZE`、`POINT_COORD`|
|light|float|只读|`LIGHT_ENERGY`|
|light|bool|只读|`LIGHT_IS_DIRECTIONAL`|
|light|vec4|可写|`LIGHT`、`SHADOW_MODULATE`|
|light|sampler2d|只读|`TEXTURE`|

- `render_mode`：`skip_vertex_transform`、`blend_mix`、`blend_add`、`blend_sub`、`blend_mul`、`blend_premul_alpha`、`blend_disabled`、`unshaded`、`light_only`、`world_vertex_coords`。
- fragment 专用函数：`texture_sdf`、`sdf_to_screen_uv`、`texture_sdf_normal`、`screen_uv_to_sdf`。
- light 专用函数：`texture_sdf`、`sdf_to_screen_uv`、`texture_sdf_normal`、`screen_uv_to_sdf`。

### particles

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`|
|constants|float|只读|`PI`、`TAU`、`E`|
|start|vec4|可写|`COLOR`、`CUSTOM`、`USERDATA1`、`USERDATA2`、`USERDATA3`、`USERDATA4`、`USERDATA5`、`USERDATA6`|
|start|vec3|可写|`VELOCITY`|
|start|float|可写|`MASS`|
|start|bool|可写|`ACTIVE`|
|start|mat4|可写|`TRANSFORM`|
|start|float|只读|`LIFETIME`、`DELTA`、`INTERPOLATE_TO_END`、`AMOUNT_RATIO`|
|start|uint|只读|`NUMBER`、`INDEX`、`RANDOM_SEED`、`FLAG_EMIT_POSITION`、`FLAG_EMIT_ROT_SCALE`、`FLAG_EMIT_VELOCITY`、`FLAG_EMIT_COLOR`、`FLAG_EMIT_CUSTOM`|
|start|mat4|只读|`EMISSION_TRANSFORM`|
|start|vec3|只读|`EMITTER_VELOCITY`|
|start|bool|只读|`RESTART_POSITION`、`RESTART_ROT_SCALE`、`RESTART_VELOCITY`、`RESTART_COLOR`、`RESTART_CUSTOM`|
|process|vec4|可写|`COLOR`、`CUSTOM`、`USERDATA1`、`USERDATA2`、`USERDATA3`、`USERDATA4`、`USERDATA5`、`USERDATA6`|
|process|vec3|可写|`VELOCITY`|
|process|float|可写|`MASS`|
|process|bool|可写|`ACTIVE`|
|process|bool|只读|`RESTART`、`COLLIDED`|
|process|mat4|可写|`TRANSFORM`|
|process|float|只读|`LIFETIME`、`DELTA`、`INTERPOLATE_TO_END`、`COLLISION_DEPTH`、`AMOUNT_RATIO`|
|process|uint|只读|`NUMBER`、`INDEX`、`RANDOM_SEED`、`FLAG_EMIT_POSITION`、`FLAG_EMIT_ROT_SCALE`、`FLAG_EMIT_VELOCITY`、`FLAG_EMIT_COLOR`、`FLAG_EMIT_CUSTOM`|
|process|mat4|只读|`EMISSION_TRANSFORM`|
|process|vec3|只读|`EMITTER_VELOCITY`、`COLLISION_NORMAL`、`ATTRACTOR_FORCE`|

- `render_mode`：`collision_use_scale`、`disable_force`、`disable_velocity`、`keep_data`。
- start 专用函数：`emit_subparticle`。
- process 专用函数：`emit_subparticle`。

### sky

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`、`LIGHT0_ENERGY`、`LIGHT0_SIZE`、`LIGHT1_ENERGY`、`LIGHT1_SIZE`、`LIGHT2_ENERGY`、`LIGHT2_SIZE`、`LIGHT3_ENERGY`、`LIGHT3_SIZE`|
|constants|float|只读|`PI`、`TAU`、`E`|
|global|vec3|只读|`POSITION`、`LIGHT0_DIRECTION`、`LIGHT0_COLOR`、`LIGHT1_DIRECTION`、`LIGHT1_COLOR`、`LIGHT2_DIRECTION`、`LIGHT2_COLOR`、`LIGHT3_DIRECTION`、`LIGHT3_COLOR`|
|global|samplercube|只读|`RADIANCE`|
|global|bool|只读|`AT_HALF_RES_PASS`、`AT_QUARTER_RES_PASS`、`AT_CUBEMAP_PASS`、`LIGHT0_ENABLED`、`LIGHT1_ENABLED`、`LIGHT2_ENABLED`、`LIGHT3_ENABLED`|
|sky|vec3|可写|`COLOR`|
|sky|float|可写|`ALPHA`|
|sky|vec3|只读|`EYEDIR`|
|sky|vec2|只读|`SCREEN_UV`、`SKY_COORDS`|
|sky|vec4|只读|`FRAGCOORD`、`HALF_RES_COLOR`、`QUARTER_RES_COLOR`|
|sky|vec4|可写|`FOG`|

- `render_mode`：`use_half_res_pass`、`use_quarter_res_pass`、`disable_fog`、`use_debanding`。

### fog

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`|
|constants|float|只读|`PI`、`TAU`、`E`|
|fog|vec3|只读|`WORLD_POSITION`、`OBJECT_POSITION`、`UVW`、`SIZE`|
|fog|float|只读|`SDF`|
|fog|vec3|可写|`ALBEDO`、`EMISSION`|
|fog|float|可写|`DENSITY`|

无专用渲染模式、模板测试模式或阶段辅助函数。

### texture_blit

|上游阶段|注册类型|上游限定|精确名称|
|---|---|---|---|
|global|float|只读|`TIME`|
|constants|float|只读|`PI`、`TAU`、`E`|
|blit|vec4|只读|`FRAGCOORD`、`MODULATE`|
|blit|vec2|只读|`UV`|
|blit|vec4|可写|`COLOR0`、`COLOR1`、`COLOR2`、`COLOR3`|

- `render_mode`：`blend_mix`、`blend_add`、`blend_sub`、`blend_mul`、`blend_disabled`、`blend_premul_alpha`。

## 通用函数全部名称

[按类型、后端和资源条件审阅](shader-intrinsics.md)。下面是固定版本的 127 个拼写；函数名出现不等于每个阶段、每种 sampler 类型或每个重载都能在本后端执行。

- `abs`、`acos`、`acosh`、`all`、`any`、`asin`、`asinh`、`atan`、`atanh`、`bitCount`、`bitfieldExtract`、`bitfieldInsert`
- `bitfieldReverse`、`bool`、`bvec2`、`bvec3`、`bvec4`、`ceil`、`clamp`、`cos`、`cosh`、`cross`、`dFdx`、`dFdxCoarse`
- `dFdxFine`、`dFdy`、`dFdyCoarse`、`dFdyFine`、`degrees`、`determinant`、`distance`、`dot`、`equal`、`exp`、`exp2`、`faceforward`
- `findLSB`、`findMSB`、`float`、`floatBitsToInt`、`floatBitsToUint`、`floor`、`fma`、`fract`、`frexp`、`fwidth`、`fwidthCoarse`、`fwidthFine`
- `greaterThan`、`greaterThanEqual`、`imulExtended`、`int`、`intBitsToFloat`、`inverse`、`inversesqrt`、`isinf`、`isnan`、`ivec2`、`ivec3`、`ivec4`
- `ldexp`、`length`、`lessThan`、`lessThanEqual`、`log`、`log2`、`mat2`、`mat3`、`mat4`、`matrixCompMult`、`max`、`min`
- `mix`、`mod`、`modf`、`normalize`、`not`、`notEqual`、`outerProduct`、`packHalf2x16`、`packSnorm2x16`、`packSnorm4x8`、`packUnorm2x16`、`packUnorm4x8`
- `pow`、`radians`、`reflect`、`refract`、`round`、`roundEven`、`sign`、`sin`、`sinh`、`smoothstep`、`sqrt`、`step`
- `tan`、`tanh`、`texelFetch`、`texture`、`textureGather`、`textureGrad`、`textureLod`、`textureProj`、`textureProjGrad`、`textureProjLod`、`textureQueryLevels`、`textureQueryLod`
- `textureSize`、`transpose`、`trunc`、`uaddCarry`、`uint`、`uintBitsToFloat`、`umulExtended`、`unpackHalf2x16`、`unpackSnorm2x16`、`unpackSnorm4x8`、`unpackUnorm2x16`、`unpackUnorm4x8`
- `usubBorrow`、`uvec2`、`uvec3`、`uvec4`、`vec2`、`vec3`、`vec4`
