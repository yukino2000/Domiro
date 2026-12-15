# Godot `sky`：内建变量、通道和兼容边界

本页按[锁定的 Godot 4.8 RC 注册表](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/shader_types.cpp#L462-L511)分组，另对照上游 [SkyRD 资源与调度](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/environment/sky.cpp)和[像素实现](https://github.com/godotengine/godot/blob/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28/servers/rendering/renderer_rd/shaders/environment/sky.glsl)。**每个注册的 Sky 名称都有映射；映射并不等于完整复刻 Godot 的环境资源、数据来源或渲染路径。**

在 `domiro.scene/1` 的 `environment.sky` 绑定 `{shader,uniforms?}`；`.gdshader` 和 `.shader` 都声明 `shader_type sky;`、入口 `void sky()`。注册表没有 Sky 专属的阶段函数；一般数学、导数与纹理函数仍由 Godot 语言编译器和 Vulkan 包装阶段共同校验。仅 Vulkan；不能回退为 OpenGL、CPU 或静态背景色。程序与场景值随成品封存，运行时不需要源码或 Godot 编辑器。

从[完整天空工程](../../examples/authored-sky/)开始：把背景和环境取样写在 `sky()`，把网格自己的外观写在 `spatial`。查[着色器入门](../guides/shaders.md)的离屏步骤时，保持 Vulkan，不换成 OpenGL。

## 时钟、镜头和坐标

| 上游名称 | Domiro 依赖及实际行为 | 状态 |
|---|---|---|
| `PI`、`TAU`、`E` | 私有 Godot 编译器注入数学常量，与相机、纹理、帧状态无关。 | 已支持。 |
| `TIME` | Run 开始后的秒数，每 3600 秒回绕；使用时驱动刷新，同一帧各天空通道读同一个时间。普通离屏成品首帧固定为 0。 | 可用；没有 Godot 引擎级 `time_scale` 或可配置 `time_rollover_secs`。 |
| `POSITION` | 活动相机 `eye` 的世界空间坐标，相机平移与视线方向分开。方向辐射通道也读当前相机位置。 | 已支持。 |
| `EYEDIR` | 屏幕阶段由相机正交基和当前透视／正交投影系数生成世界单位视线；方向辐射阶段从八面体坐标解码世界单位方向，不随相机旋转。 | 已支持单视图。当前天空射线不应用前景 TAA 的逐样本投影抖动。 |
| `SKY_COORDS` | 用 `EYEDIR` 计算球面 UV：以世界 −Z 为水平起点，朝 +X 增长并环绕；`v = acos(EYEDIR.y)/PI`。±X 轴经度分别为 `0.25`、`0.75`，极点经度取 0。 | 可用；与上游三角近似不保证逐位一致。 |
| `SCREEN_UV`、`FRAGCOORD` | 当前目标的 `gl_FragCoord` 与宽高（含半／四分辨率）；XY 左上为起点、像素中心采样，`SCREEN_UV` 归一化。方向辐射阶段用方向纹理的目标尺寸，不是窗口尺寸。`FRAGCOORD` 是天空三角形的坐标，不读取前景深度。 | 已支持。 |

## 输出、通道、辐射

| 上游名称或 `render_mode` | Domiro 依赖及实际行为 | 状态 |
|---|---|---|
| `COLOR`、`ALPHA` | 默认黑色和 1。`COLOR` 写线性 HDR；可见背景始终不透明，在前景之前绘制，不占用前景深度或拾取。`ALPHA` 保留在中间颜色目标中，但不决定可见天空透明度。 | 已支持；Godot 可见天空的内部 Alpha 不等同于 Domiro 桌面背景的合成 Alpha。 |
| `AT_CUBEMAP_PASS`、`AT_HALF_RES_PASS`、`AT_QUARTER_RES_PASS` | `AT_CUBEMAP_PASS` 标记方向辐射系列（实际为八面体纹理）；其余分别标记半、四分辨率，与前者可同时为真。屏幕全分辨率通道三个都为假。 | 已支持。 |
| `use_half_res_pass`、`use_quarter_res_pass`；`HALF_RES_COLOR`、`QUARTER_RES_COLOR` | 启用后分别在辐射和可见系列执行，对应读取前序生成的 RGBA；各系列为四分之一→二分之一→全分辨率。屏幕按 UV、辐射按方向查样；不读正在写的目标，也不读上一帧的未生成通道。未启用、正在写或尚未生成的通道用确定值：屏幕白色，辐射 RGB 黑色，Alpha 都为 1。 | 支持前序结果；不要依赖逆序或自采样，尤其是四分辨率路径读半分辨率。 |
| `RADIANCE` | 可见系列（含子通道）从当前 256×256 HDR 八面体方向纹理采样；9 级线性降采样 mip，线性、边缘夹取。方向辐射系列绑定黑色替代纹理以避免反馈，不会返回正在写入的辐射。 | 部分兼容，重载细节见下。 |
| `FOG`、`disable_fog` | `FOG.rgb`、`FOG.a` 为本 shader 写入的雾色与混合权重（默认零）；开启 `disable_fog` 后跳过该混合，并让 Domiro 体积雾跳过无限背景，仍对前景几何／粒子按各自深度合成。 | 已支持此组合；没有完整 Godot `Environment` 固定雾及独立天空雾权重。 |
| `use_debanding` | 包装器按当前目标片元 XY 生成上游同式、约 ±1/255 的 RGB 扰动，应用在线性 HDR 输出，不改 Alpha。 | 有实现；本次未单独做硬件色差测量。 |

`RADIANCE`：`texture(RADIANCE,d)` 降为 LOD 0，`texture(RADIANCE,d,bias)` 将第三参数降为显式 LOD（不是通常的隐式导数偏移）；`textureLod` 可指定 mip。`textureSize`、`textureQueryLevels`、`textureQueryLod`、`textureGather` 查的是**八面体 2D 储存和导数**，不保证真正六面立方纹理的查询或 gather 结果。`textureGrad(RADIANCE, ...)` 在封包时明确拒绝：三维方向梯度不能直接用于八面体纹理（包括折缝）；可显式用 `textureLod`。Godot 前端本身明确拒绝把 `RADIANCE` 作为 sampler 参数传进自定义函数；可传入已经完成的采样结果。

天空 shader 的 `RADIANCE` 与前景环境光不是一张过滤纹理。同一辐射可生成独立的漫反射辐照度和八层 GGX 镜面 atlas：已打包的有光照 `spatial` 材质可响应两者；[环境光设置](project.md#环境光)也可为普通受光材质选择天空漫射。`unshaded`、`ambient_light_disabled` 不接收天空环境光，不会把线性下采样 mip 冒充镜面粗糙度层。

## 方向灯槽位

| 上游名称 | Domiro 依赖及实际行为 | 状态 |
|---|---|---|
| `LIGHT0_ENABLED`、`LIGHT1_ENABLED`、`LIGHT2_ENABLED`、`LIGHT3_ENABLED` | 前四个场景方向灯按作者顺序占槽，`intensity > 0` 才启用。空槽禁用；`lights:[]` 全部禁用；省略 `lights` 则保留 Domiro 默认方向灯。零能量占槽但不启用，后续灯不被提前。 | 可用；Godot 的独立启用位、参与天空的筛选和灯光模式不是同一契约。 |
| `LIGHT0_DIRECTION`、`LIGHT1_DIRECTION`、`LIGHT2_DIRECTION`、`LIGHT3_DIRECTION` | 场景光向量归一化，由表面指向光源，以世界坐标提供。 | 已支持；先检查 `*_ENABLED`。 |
| `LIGHT0_ENERGY`、`LIGHT1_ENERGY`、`LIGHT2_ENERGY`、`LIGHT3_ENERGY` | 已打包非负 `intensity`，不乘物理光度、曝光或负灯符号。 | 支持现有场景灯数据，非 Godot 完整光度模型。 |
| `LIGHT0_COLOR`、`LIGHT1_COLOR`、`LIGHT2_COLOR`、`LIGHT3_COLOR` | 场景 `color` 本身就是线性 RGB，不再转 sRGB。 | 已支持。 |
| `LIGHT0_SIZE`、`LIGHT1_SIZE`、`LIGHT2_SIZE`、`LIGHT3_SIZE` | `lights[].angularDiameterDegrees` 转为弧度，完整直径而非半径；`[0,90]` 度，缺省 0。角半径可用 `LIGHT0_SIZE * 0.5`。 | 已支持；不改变现有阴影滤波。 |

## 组合限制与离屏验证

- **现有宿主限制**：前景使用 TAA 时，天空没有对应的逐样本投影抖动；`RADIANCE` 显式方向梯度不受支持。
- 不支持独立天空方向/FOV、Godot Sky 更新策略、XR、物理灯能量和天空／物体选择位。Domiro [静态房间反射](assets.md#静态房间反射)是另一套 Vulkan 资源，不会使 `sky()` 获得实时 Godot 探针；手动镜头曝光是独立的显示倍率，也不是 Godot 相机属性的别名。
- **硬件证据**：[天空烟测](../../scripts/sky-shader-smoke.ts)用配套 Player 和 Godot 前端，在 RTX 4070 Ti Vulkan 1.4.351 复跑通过：两种后缀输出相同，半／四分辨率 Alpha、基础和 mip 辐射、关键帧、前景遮挡、TAA+4× MSAA 均有像素断言；删除作者源码后，12° 与 24° 两盏不同方向灯分别 311／1270 像素，缺省角直径后 0／1270，显式空灯 0／0，并检查禁用槽与认证拒绝。
- **跨宿主证据**：[雾烟测](../../scripts/fog-shader-smoke.ts)覆盖 `disable_fog` 背景与前景深度，包含半透明前景；[天空环境光烟测](../../scripts/sky-environment-smoke.ts)覆盖独立 atlas 对 `spatial` 的粗糙度/金属度响应。上表标注的编译探针不替代硬件像素验证。

Domiro 实现入口：[Godot 映射](../../tooling/godot-shader/host_sky.hpp)、[Vulkan 包装](../../runtime/shaders/host_sky.frag)、[目标及通道调度](../../runtime/vulkan_sky.cpp)、[作者资源示例](../../examples/authored-sky/README.md)。
