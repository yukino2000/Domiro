# `particles` 着色器：当前宿主边界

用[着色器入门](../guides/shaders.md)检查源码和封包，再从[完整粒子工程](../../examples/shader-particles/)选择发射器参数。`particles` 写每粒子状态；需要改变可见拖尾的形状时，另用空间材质，不在 `process()` 写片元颜色。

本页对照固定版本 Godot 4.8 的 `servers/rendering/shader_types.cpp` 粒子注册表、RD `storage_rd/particles_storage.cpp` 的字段绑定和 RD `shaders/particles.glsl` 的实际执行。覆盖注册的 40 个不同变量和常量、两个阶段、一个阶段函数、四个渲染模式。不把前端能识别的名字等同于 Domiro 已提供相同数据或相同生命周期。工程字段和限制见[场景资产](assets.md#着色器不是编辑器或通用-godot-场景)。

## 运行阶段与槽状态

| 名字 | 阶段与类型 | Domiro 当前状态和来源 |
|---|---|---|
| `start()` | 阶段，可省略 | 支持。定时出生或目标队列分配槽后调用；此时已写入该次出生继承的字段，随后才采样碰撞和力场。 |
| `process()` | 阶段，可省略 | 支持。出生步也执行（除非 `start()` 关闭 `ACTIVE`）。存活普通步先按前一步速度移动，再采样力场和碰撞，然后调用 `process()`。二者至少声明一个。 |
| `TRANSFORM` | 两阶段，读写 `mat4` | 支持。槽内世界变换，前三列为基，第四列平移；首次出生默认为单位矩阵而非 `EMISSION_TRANSFORM`。普通再出生保留旧槽数据，由作者 `start()` 决定重置项；子发射使用选中的列。四边形、图片和模型实例均使用此矩阵。 |
| `VELOCITY`、`COLOR`、`CUSTOM` | 两阶段，读写 `vec3`、`vec4`、`vec4` | 支持。首次出生默认零速度、白色、零自定义值。`COLOR` 调制四边形、图片和拖尾；模型保留原场景材质颜色，粒子 alpha 为零时隐藏整实例。`CUSTOM` 不附带绘制回调。 |
| `USERDATA1`、`USERDATA2`、`USERDATA3`、`USERDATA4`、`USERDATA5`、`USERDATA6` | 两阶段，各为读写 `vec4` | 支持。全六组驻留在同一 224 字节 GPU 槽内，首次出生清零，存活和普通再出生保留。子发射不复制这些组，接收槽从零开始。 |
| `ACTIVE` | 两阶段，读写 `bool` | 支持。出生/继续步进入时为真；`start()` 写假会跳过该步的 `process()`，`process()` 写假会结束该槽本次使用。活动标志不等于发射器的 `emitting`。 |
| `MASS` | 两阶段，读写 `float` | 支持。每次计算调用从 `1.0` 开始，**不**跨步持久化。`start()` 写值会影响出生步在 `process()` 前计算的吸引力；`process()` 写值不会追溯改变该步已计算的力。 |

`224` 字节为 `TRANSFORM` 64、速度与活动位 16、`COLOR` 16、`CUSTOM` 16、六组用户数据 96、四个生命周期字 16。RenderSession 持有状态。普通再出生设置 `RESTART_*` 后执行作者 `start()`，不自动清空已初始化的槽；若原槽仍活动，会先积分旧速度。`keep_data` 不改变此行为。源码若每次都需要新的位置、速度或颜色，应在 `start()` 中用对应标志重置。

## 时钟、编号与发射器数据

| 名字 | 阶段与类型 | Domiro 当前状态和来源 |
|---|---|---|
| `PI`、`TAU`、`E` | 全局只读常量 `float` | 支持，由语言前端/公共适配提供，与帧或发射器无关。 |
| `TIME` | 全局输入 `float` | 支持。取与其他宿主一致的场景着色器时钟，Live 按 3600 秒回绕；离屏默认零。补步从最后的采样按步长反推并回绕，而不是重建真实的每帧时间。 |
| `DELTA`、`LIFETIME` | 两阶段，只读 `float` | 受限支持。Domiro 首步 `DELTA=0`，此后固定 `1/60` 秒；`LIFETIME` 是作者寿命按 60 Hz 量化后的秒值。Godot RD 取当前步长，且定时出生可再细分出生步的局部步长；Domiro 没有该选项，也没有帧率/爆发率/随机相位的等价作者状态。 |
| `INDEX`、`NUMBER` | 两阶段，只读 `uint` | 支持槽编号。`INDEX` 是发射器内固定槽号 `[0, amount)`；`NUMBER` 用出生周期的低 16 位乘 `amount` 再加 `INDEX`，存活步保留。它不是跨发射器或跨 Run 的 ID，也不能区分同周期内同一槽的两次子出生。 |
| `RANDOM_SEED` | 两阶段，只读 `uint` | 受限支持。当前发射器作者 `seed`（默认 `1`），每步一致，子发射也取目标发射器的种子；不替着色器生成每粒子的随机值。Godot 节点可在重启时为同一个发射器重新选种，Domiro 不提供这一控制。 |
| `EMISSION_TRANSFORM` | 两阶段，只读 `mat4` | 支持。无 `source` 时为作者世界 TRS；有关节源时为该关节已提交的世界仿射乘发射器的关节局部 TRS。不会把已经发射的粒子切换到局部空间。 |
| `EMITTER_VELOCITY` | 两阶段，只读 `vec3` | 支持。取相邻已提交发射原点之差除以单调采样秒数，单位为世界单位/秒。首次、静止、源卸载及重新挂载的首帧为零。既不读取粒子速度，也不把此值自动加到 `VELOCITY`。 |
| `AMOUNT_RATIO` | 两阶段，只读 `float` | 支持作者 `amountRatio:[0,1]`，默认 `1`。与 Godot 一样是着色器输入，不缩小物理槽数；源码可以用它决定 `ACTIVE`。 |
| `INTERPOLATE_TO_END` | 两阶段，只读 `float` | 支持作者 `interpolateToEnd:[0,1]`，默认 `0`。源码可以用它混合寿命进度，不是宿主自动插帧。 |

Live 根据单调场景时钟计算粒子步；窗口的重复绘制不额外推进仿真。跳过的步在 GPU 上补算，补步使用当前可见的作者 uniform 快照，而非重构过去每步的 uniform。现有属性轨道只给 `particleEmitter` 暴露 `uniforms.<name>`，不带发射器位姿、密度或时间控制。

## 绑定移动发射口

在发射器上设置 `source:{"instance":"pet","mesh":"head.mesh.json","joint":"mouth"}`。该实例与网格须在工程的 `deformation` 中配对，关节必须存在于绑定骨架。此时 `position`、`rotation`（XYZW）、`scale` 相对关节；原点随 CPU 已提交姿态及实例世界位移变化，偏离关节原点的发射口也会随关节转动。GPU 顶点变形不提供关节数据。

在 `start()` 中显式写 `TRANSFORM = EMISSION_TRANSFORM; VELOCITY = initial_velocity + EMITTER_VELOCITY * inheritance;`，`inheritance` 可由作者设为任意比例。宿主不自动添加速度，也不拖动已发射的粒子。卸载源会停止普通新发射；既有粒子仍在世界中运行。相同场景时间的重画、其他视口或失败提交不会额外消费一个姿态样本。补算错过的步时复用最新已提交快照，不重建逐步关节运动。

此绑定需要 Vulkan Player 的 `particleSources` 能力。带绑定的成品封装保留源选择器，不需要作者着色器或 Godot 运行时；静态离屏导出使用初始姿态和零速度。

## 出生选择、碰撞与吸引力

| 名字 | 阶段与类型 | Domiro 当前状态和来源 |
|---|---|---|
| `RESTART` | `process()`，只读 `bool` | 支持。定时出生或目标槽消费队列后的当前步为真；与 Run 重启不是同一操作。 |
| `RESTART_POSITION`、`RESTART_ROT_SCALE`、`RESTART_VELOCITY`、`RESTART_COLOR`、`RESTART_CUSTOM` | `start()`，各为只读 `bool` | 支持。普通出生全部为真；子出生只在对应数据没被生产者选中时为真。位置与旋转/缩放分别选择矩阵第四列与前三列。 |
| `FLAG_EMIT_POSITION`、`FLAG_EMIT_ROT_SCALE`、`FLAG_EMIT_VELOCITY`、`FLAG_EMIT_COLOR`、`FLAG_EMIT_CUSTOM` | 两阶段，各为只读 `uint` | 支持。位值依次 `1`、`2`、`4`、`8`、`16`，挑选传给目标的字段，与 `RESTART_*` 一一对应。 |
| `emit_subparticle(transform, velocity, color, custom, flags)` | 两阶段，返回 `bool` | 支持。`subEmitter` 指同场景另一个不主动发射的发射器；依赖必须无环。按步重置并按拓扑派发，目标容量为其 `amount`。无链接或满队列返回假；真只表示入队，活动槽不被覆盖；未消费记录不跨步。并行生产者在同一派发内的先后不可依赖。Domiro 对链明确保持同一步先生产再消费，不假定 Godot 对所有节点组合有相同顺序。 |
| `COLLIDED`、`COLLISION_NORMAL`、`COLLISION_DEPTH` | `process()`，只读 `bool`、`vec3`、`float` | 支持静态球、定向盒，以及该发射器显式选择的场景模型三角面。世界空间法线；深度可因表面接触容差略为负；未命中清零。宿主不施加反弹或位移。 |
| `ATTRACTOR_FORCE` | `process()`，只读 `vec3` | 支持静态球和定向盒，按作者顺序叠加到世界向量，受 `MASS`、场强、衰减、方向性影响。宿主不施加该力；只有作者使用输入更新速度才改变轨迹。 |

模型碰撞用 `colliders: [{"shape":"model","instance":"umbrella","deformed":true}]`；`instance` 是本场景的实例 ID，不是模型文件路径。未被该发射器选择的实例不参与碰撞。省略 `deformed`（默认 `false`）保留绑定网格并复用局部 BVH，只更新实例仿射；设为 `true` 才从与渲染同一提交帧取 CPU 变形后的三角面，顶点变了才重拟合 BVH，不重新求骨骼或读取 GPU。挂接取已提交的附件姿态，退场的实例不碰撞；GPU 顶点变形材质不能作为碰撞体。上限为每发射器 32 个球／盒／实例选择，整个场景 16 个所选网格出现项、合计 16,384 个三角面；同一实例的 `deformed` 不得在不同发射器间冲突。命中是双面球与三角面最近点的离散接触，不做连续扫掠或实体内外判定，也不按纹理透明度裁剪。补跑的粒子步用当前已提交姿态，不重放逐步姿态历史。复验见[例程说明](../../examples/shader-particles/README.md#reproduce-the-offscreen-hardware-check)。

## 渲染模式与组合限制

| 模式 | Domiro 当前状态 | 固定版本 Godot RD 的依赖与行为 |
|---|---|---|
| `disable_velocity` | 支持 | 阻止宿主按速度自动推进；不禁止源码写速度、位置或处理力场。 |
| `collision_use_scale` | 支持 | 基础碰撞半径乘当前 `TRANSFORM` 三个基列长度的平均值，不等于四边形 `size`。 |
| `disable_force` | 接受，不改变 `ATTRACTOR_FORCE` | 上游编译器发出 `DISABLE_FORCE`，但固定 RD 粒子着色器没有读取此宏，仍计算力场。Domiro 保留实际行为，而非把名字解释成“清零力”。 |
| `keep_data` | 接受，不额外改变数据寿命 | 固定 Godot RD 发出但不读取 `ENABLE_KEEP_DATA`；普通槽重生仍由作者 `start()` 初始化。 |

- 发射器可绑定 CPU 骨骼关节，但不支持让所有已发粒子持续跟随源的局部坐标模式，也不把 GPU 顶点变形当成运动源。丝带拖尾不是 Godot 骨骼拖尾；球、盒和选定的模型碰撞不提供距离场、高度场或纹理向量力场。
- **边界：** 此表不承诺 Godot 通用节点或材质系统。粒子计算需要 Vulkan；没有 OpenGL 粒子回退。粒子作者程序不接受 stencil、自定义 varying、`discard` 或纹理 uniform；共享的着色器语言与常量不新增粒子专属阶段或采样资源。

## 实例绘制和连贯拖尾

`draw` 省略时是彩色四边形。`{image:"…"}` 是使用 `size` 的世界四边形，读取封装 TGA 的 RGBA 并乘粒子颜色。`{model:"…"}` 或 `{mesh:"…"}` 使用共享的模型局部几何、法线、UV/UV2 与面材质；局部单位由 `TRANSFORM` 变换，不再乘四边形 `size`。最多 8 个不同绘制网格、每个 8192 三角形、总计 32768 三角形。可用场景基本材质（含贴图、lightmap、mask 和透明混合）以及仅片元的空间着色器（含每粒子 `MODEL_MATRIX`）。不支持粒子模型的空间顶点着色器、轮廓/内部墨线、屏幕/相机纹理、可绘制纹理和 `texture_blit` 目标，也不把粒子模型作为独立可拾取或投影对象。不透明和通过遮罩的面片写深度；透明部分、图片和拖尾只测试深度。雾使用实际片元深度。与普通透明几何混排时用粒子头中心；否则按发射器和槽顺序绘制。互穿面片或长拖尾不保证逐片元透明排序。

独立设置 `trail:{length,width}` 开启连续丝带。`length` 以秒为单位，范围 `2/60..64/60`，量化到 60 Hz；`width` 为 `0.001..100` 世界单位。每个槽、每个样本占 48 字节，保存位置、颜色和出生标记，场景历史最多 12 MiB。跨出生、失活、无效样本或零长度段不连接；只为开启拖尾的发射器分配历史。模拟与历史在同一提交中推进，提交前中止可重试。未指定材质时仍使用默认朝向相机的渐细丝带。

`trail.material` 可引用工程内 `.material.json`，其 `spatial` 着色器须用 `render_mode particle_trails, unshaded`。该模式只用于粒子拖尾，不可分配给普通网格。在 `vertex()` 中，`UV.x` 为横向 0 到 1，`UV.y` 为历史年龄（0 最新、1 最旧）；局部 `VERTEX.x` 初始为 `±width/2`，`y` 沿历史切线，`z` 为另一横轴。相邻两段共享同一采样基，基不随相机旋转。利用 `UV.y` 缩小横轴或旋转 `VERTEX.xz` 可在世界空间收尖或扭转；`COLOR` 如读取则来自该点的粒子历史。片元支持作者 varying、封装纹理、`ALPHA` 与面剔除，使用现有透明深度与雾路径。

Godot RD 以历史实例变换混合骨骼加权的绘制网格；Domiro 在历史上生成两顶点宽的带面，执行真实 `vertex()` / `fragment()`，不导入 Godot 的拖尾网格权重、绑定矩阵或骨骼。当前材质限无灯光、标准深度；不支持视口采样、矩阵或 `POSITION` 覆盖、模板、线框及其他需要独立场景通道的模式。见[拖尾材质例程](../../examples/shader-particle-trails/)。

无源码示例：[移动关节发射口](../../examples/shader-particle-source/)、[槽生命周期与碰撞](../../examples/shader-particles/)、[子发射](../../examples/shader-particle-subemitters/)、[吸引力](../../examples/shader-particle-attractors/)、[模型、图片和拖尾](../../examples/shader-particle-draw/)。
