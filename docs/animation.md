# 用关键帧做动画

把**目标、属性、时间、值**写进项目。面板走直线、拐弯、缩放或旋转，不需要为每种效果加一条框架命令。宿主按时间采样；动作只负责何时启动片段。

只想移动一张卡片、不想运行脚本？从[纯数据卡片教程](guides/card.md)开始。下方的完整仓库示例额外提供原生按钮来触发动作；如果下一步必须取决于草稿、点击或拖动，则看[行为脚本](script-properties.md)。

## 1. 先播放示例

完整仓库示例：[项目](../examples/property-motion/domiro.project.json)、[面板](../examples/property-motion/card.panel.json)、[按钮行为](../examples/property-motion/controls.js)。在 Windows PowerShell 的仓库根，先用与 Player 配套的 `domiro` 做**只读检查**：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
domiro config describe ui.panels --project ./examples/property-motion
domiro scene inspect --project ./examples/property-motion |
    ConvertFrom-Json | Select-Object -ExpandProperty instances | Select-Object id, model
```

预期看到面板 `card`（资源 `card.panel.json`、`size:[320,140]`）和实例 `gold`（模型 `gold.model.json`）。检查不启动窗口，也不执行按钮脚本。下面的预览会直接开窗并执行示例行为；只做检查就跳过，运行前先审阅源码：

```powershell
$run = (domiro scene preview --project ./examples/property-motion | ConvertFrom-Json).runId
if (-not $run) { throw "预览未返回 runId" }
try {
    domiro actions list --run $run
    domiro actions call arc --run $run --wait
    domiro actions call zigzag --run $run --wait
    domiro actions call fade --run $run --wait
    domiro actions call reset --run $run --wait
} finally {
    domiro runs stop --run $run
}
```

`arc` 打开卡片，沿工作区走弧线并改变缩放和角度；`zigzag` 用同一面板走相对静止位置的折线；`fade` 让金色面变淡；`reset` 把卡片放回原位、恢复材质不透明度。绑定到 `property.play` 的 `emit` 等待片段自然结束，`--wait` 再等整个动作到达终态。要看打断效果，另开一次预览，先不带 `--wait` 调用 `arc`，在它播放期间调用 `zigzag`；命令返回受理不等于自然完成。使用更长的关键帧时间便于手动复现。

要用卡片上的 Arc、Zigzag、Fade、Reset 按钮做交互测试，可另开预览，只执行预览与调用 `arc` 的命令，保留该 Run，测试后手动 `domiro runs stop --run $run`。私有 `button.press` 只交给声明的 `motionControls` 程序；它只能调用四个已授权动作，不读取输入框，也不发布草稿。

不想启动窗口时，可用 `domiro build --project ./examples/property-motion --output ./property-motion-app`。输出目录须不存在，预期生成 `app.manifest.json`；构建不播放行为。`scene render` 和 `--render-manifest` 只导出相机画面，不能验收原生面板轨迹、命中或输入。

## 2. 改一条轨道

打开[示例项目文件](../examples/property-motion/domiro.project.json)。下列是 **`propertyClips[]` 的一个条目**，不是完整项目。它把 `card` 从静止位置向右移 80 DIP：

```json
{
  "id": "slide",
  "duration": 0.6,
  "tracks": [{
    "target": {"panel": "card", "property": "transform.position"},
    "keys": [{"time": 0, "value": [0, 0]}, {"time": 0.6, "value": [80, 0]}]
  }]
}
```

在 `propertyClips` 里添加片段，再把已经存在的绑定中的 `clip` 改成 `slide`。管线是：[动作文件](../examples/property-motion/arc.action.json)发出 `{"op":"emit","marker":"play"}` → `presentation.bindings` 中 `{"action":"arc","marker":"play","op":"property.play","clip":"slide"}` 启动片段。`action` 是 `mcp.tools[].name`；`marker` 必须确实由该动作发出。把 `panel.show` 绑定到另一个标记；播放不会隐式显示面板。

- 时间用秒。第一键为 0，其后严格递增，不超过 `duration`。`linear`（默认）补齐区间值，`step` 保持左键，精确到下一键时切换。最后一键可以早于片长。
- `loop:true` 写在 `property.play` 绑定；循环回到首键，不自动跨首尾做平滑。默认不循环，播完保留末键；想回原位就在末键写回原值，或另做回位片段。再次播放从第 0 秒开始。
- 同一片段中每个实际属性只写一次；不同片段可以重用目标。新片段与正在播放的片段争写同一属性时替换旧片段，旧片段中未被新片段接管的属性保持当时值。无冲突的轨道可以同时播放。
- 工程最多 64 个片段，每片段 1–64 轨、每轨 1–256 键，全工程 ≤16384 键；`duration` 在 `(0,3600]` 秒。

## 3. 选属性和坐标

<a id="panel-transform"></a>

### 面板：位置、缩放、角度

用 `{ "panel": "card", "property": "transform.position" }`，值为 `[x,y]`。默认把它当**相对静止左上角**的 DIP 偏移：向右、向下为正，范围每轴 ±16384。`[0,0]` 是回到布局位置，不是屏幕原点。

改成 `{"panel":"card","property":"transform.position","space":"travel"}`，值改为每轴 `0..1`：`[0,0]` 靠可用区域左上边，`[1,1]` 靠右下边。可用区域是弹窗所在显示器的工作区，或内嵌表面与工作区的交集。每轴实际行程是可用尺寸减去该帧**缩放和旋转后轴对齐外接框**的尺寸，负行程按零；比例乘的是行程，不是屏幕宽高。`travel` 是坐标系，不是碰撞、重力、追踪骨骼或自动回位。

同一片段可加 `transform.scale`（两个正数 `(0,8]`，`[1,1]` 为不缩放）和 `transform.rotation`（一个数字，度数范围 ±360000，顺时针为正）。缩放和旋转都绕面板中心；线性角度按数字插值，例如 `0 → 360` 是完整一圈，不寻最短弧。整板的初始变换可写在 `ui.panels[].transform`，字段为 `position`、`scale`、`rotation`；`space:"travel"` 只有写了 `position` 才有效。

目标加 `node` 指向面板内已声明、非根的节点 ID，可在布局后应用同类变换；节点位置是相对布局框的 DIP 偏移，不支持 `travel`。节点自带 `transform` 可给初始位置、缩放、角度，父节点的变换传给子节点。整板和节点是不同目标；这不是任意属性路径，也不是任意输入或控件句柄 API。

**选择表面。** Windows 弹窗和透明主 overlay 的内嵌面板支持整板位移、缩放和旋转。普通不透明主表面也可以放 `inSurface` 面板（Windows / 支持 `regularSurfacePanel:1` 的 GTK Player）；此时整板只支持 `live` 的相对 DIP 位置，不支持 `travel`、缩放或旋转。GTK 没有子节点变换。完整面板变换需要 `panelTransformTracks:1`。见[面板挂载与限制](reference/panel.md#放在哪里)。

Windows 需要对面板画面做栅格变换时，源画面和输出外接框每轴最多 4096 个物理像素。高 DPI 下同样的 DIP 会占更多像素；遇到尺寸错误就缩小面板或关键帧倍率，不把物理像素上限当作 DIP 上限。

### 在同一条轨迹上比较交互模式

在 `ui.panels[]` 的面板条目上，或面板资源的非根节点上，选写 `transformMode`。模式不改变任何位置、缩放、角度或时间键，作用范围是该对象正在播放的属性动画。

- **`"live"`（默认）**：继续呈现当前内容，按变换反算指针位置。普通 `live` 等尺寸平移是原生控件随窗移动，保留原控件与焦点，不重新量字或分配 flex；需要缩放/旋转时，不把画面冻结来冒充实时交互。
- **`"snapshot"`**：动画开始时捕获当前画面；活动期间其子树不接收输入，祖先冻结时后代的 `live` 也不能穿透。终止后恢复当前内容和输入，即使末键仍为非直立姿态。不是卸载或重建；但冻结期间会让出焦点，**正在进行的输入法组字不保证恢复**，不能把它当作可编辑的转场。

**同轨迹对照（手动）**：复制示例两份，只在 `ui.panels[0]` 分别加 `"transformMode":"live"` 或 `"transformMode":"snapshot"`。分别启动预览：从 CLI 播放 `zigzag` 使卡片显示，停稳后输入草稿，再从 CLI 发起 `arc`。用同一窗口条件对比移动中能否选择、键入和命中，以及结束时既有草稿是否仍在。若时间太短，在两份工程中以相同倍率调整 `arc` 的 `duration` 与全部 `time`；不要只改时长而不改关键帧。Windows 弹窗和透明内嵌的完整变换需要 `panelTransformModes:1`，即使使用默认模式。涉及真实输入法、跨显示器时，另按[历史位置与原生输入](reference/panel.md#历史位置与原生输入)验收。

**预期外的结果：**面板不见先查触发了没有 `panel.show`；末帧没有复位先查末键（不是动画故障）；轨迹贴边异常先区分 `relative` 和 `travel`；仅大缩放失败先查物理像素限制和目标 Player 能力。

### 模型与材质

- `{ "model": "leaf", "property": "transform.position" }`：相对休止变换的 Vec3 位移，在父节点局部空间（无父时为世界空间）。`transform.scale` 是乘到休止缩放上的正 Vec3；`transform.rotation` 是休止旋转之后应用的单位四元数 `[x,y,z,w]`，线性模式走最短弧。变换绕实例自身原点。只支持静态叶实例，不与骨骼、动力学、挂接或其他同一变换写入者争用。
- `{ "material": "gold.material.json", "property": "opacity" }`：值为 `0..1` 的基础色 alpha，仅用于已被绘制的 `alphaMode:"blend"` 材质。用资源路径而非材质槽索引；它影响使用此材质的几何，不是面板透明度。
- `{ "material": "swatch.material.json", "property": "uniforms.tint" }`：按着色器声明的名称和类型给共享 `uniform` 加关键帧，所有使用该材质的实例都受影响。对 `instance uniform` 则必须加 `"instance": "<场景实例 ID>"`，只改变该实例。`float` 用数字，`vec2` / `vec3` / `vec4` 用固定长度的数字数组。材质参数、实例初值与动画相互独立，均不能通过此入口写 `global uniform`。见[着色器参数动画示例](../examples/animated-uniform/)。

### 连续运镜

在 `propertyClips` 添加片段，用与上文相同的 `property.play` 绑定播放。下例绕名为 `film` 的透视相机的注视点旋转半圈，同时拉近镜头。选择镜头仍用 `camera.activate`；只播放轨道不会切换视口。

```json
{"id":"orbit","duration":3,"tracks":[
  {"target":{"camera":"film","property":"view"},"keys":[
    {"time":0,"value":{"target":[0,1,0],"rotation":[0,0,0,1],"distance":5,"fovYDegrees":60}},
    {"time":3,"value":{"target":[0,1,0],"rotation":[0,1,0,0],"distance":4,"fovYDegrees":48}}
  ]}
]}
```

每键是一套完整姿态。旋转使用单位 XYZW 四元数（误差 ≤ 1e-5），相机在注视点沿旋转后的 +Z 轴 `distance` 处，+Y 为上方。默认旋转按最短弧插值，其余分量线性插值；按整轨设置 `step` 可硬切。超过半圈或需要指定绕行方向时插入中间键。距离 0.001–1e8，注视点各轴绝对值不超过 1e8 和距离的十万倍。透视使用垂直视角 [0.001,180) 度；正交改用 `orthoHeight`（0.001–1e8 世界单位）。不在轨道中更换投影类型。

所有引用同一相机的呈现视口看到同一运动，`scene.project` 也取当前姿态。材质的相机纹理是独立的构建期配置，不跟随轨道。已导出相机表的单镜头可用 `default`。相机目标仅供动画，不授予脚本直接改写权限。末帧保留，动作取消本身不会回退相机；需要回桌面的演出应在终态切回独立的桌面镜头。

多窗口中，只有 `camera.view` 改变时，Player 按当前相机选择刷新视口，不会因为另一台相机在运镜而要求静止窗口重画。未被任何视口选中的相机仍按时间采样，稍后切换可直接看到当前姿态。材质、几何、粒子等共享内容同时改变时，仍更新场景；窗口恢复和时域累积也能独立请求帧。不要用某个窗口的重绘次数推算动作进度。

### 着色器宿主与工程全局参数

同一个 `propertyClips` / `property.play` 流程也支持下列目标。`gain` 只是示例名，实际名称必须来自该着色器的声明；本地关键帧不会改变使用同一着色器的其他宿主。

| 宿主 | 示例目标 |
| --- | --- |
| FogVolume | `{"fogVolume":"mist","property":"uniforms.gain"}` |
| 场景天空 | `{"sky":"environment","property":"uniforms.gain"}` |
| Canvas 2D 图元 | `{"canvasItem":"badge","property":"uniforms.gain"}` |
| 面板容器画布 | `{"panel":"card","node":"background","property":"uniforms.gain"}` |
| 粒子发射器 | `{"particleEmitter":"sparks","property":"uniforms.gain"}` |
| 纹理 Blit | `{"textureBlit":"tint-pass","property":"uniforms.gain"}` |

若着色器声明 `global uniform vec3 tint;`，在项目根写 `"shaderGlobals":{"tint":{"type":"vec3","value":[1,0,0]}}`，使用 `{"shaderGlobal":"tint","property":"value"}` 加关键帧。初值必须匹配实际使用的声明；全局写入供同一 Run 中所有声明该参数的绘制读取，不改变其他 Run 的值，也不能放入材质或宿主的 `uniforms` 覆写。

`float` 和 `vec2`/`vec3`/`vec4` 使用有限 binary32 值，默认 `linear`。`bool`/`bvecN` 的每个分量只接受 JSON `true`/`false`；`int`/`ivecN` 只接受 `[-2147483648,2147483647]`，`uint`/`uvecN` 只接受 `[0,4294967295]` 范围内的整数。向量使用声明宽度的数组（`N` 为 2、3、4）。布尔和整型轨道只支持 `step`。非循环片段保持末键，重播取首键；[离散 uniform 示例](../examples/discrete-uniform/)演示三个作用域。

`mat2`、`mat3`、`mat4` 使用 4、9、16 个有限 binary32 值，按列平铺；例如 `mat2(vec2(1,.25),vec2(.75,1))` 写作 `[1,0.25,0.75,1]`。矩阵 `linear` 对应分量分别插值，不分解旋转或保持正交；也可选 `step`。每个矩阵是一项完整属性，Godot 不允许 `instance uniform` 矩阵。uniform 数组和采样器不属于此属性契约。

## 被动关节链

关节链用骨架当前姿态、刚体姿态（若存在）和重力计算二次运动，不是关键帧，也不是动作。项目根 `jointChains` 与 `interaction.grabs` 分开；只想让饰物自然摆动，不必声明 `interaction`。以下是**合并到项目根的配置片段**：

```json
{"jointChains":[{"instance":"ribbon","mesh":"ribbon.mesh.json","joints":["pin","fold","end"],"maxSwingRadians":1.2}]}
```

在 `deformation` 里找到要生效的实例和蒙皮网格，按父到子选连续关节。首关节的位置随动画，求解器只写旋转，不改网格权重。每个工程最多 64 条链；一条链不能跨过中间骨头，不能与其他姿态写者争用同一段。链和祖先的绑定与采样缩放每轴允许偏离 1 至多 `0.0001`，用来容纳导出舍入误差，不会把原骨架重置成单位缩放。

**末端决定最后一根骨头是否摆动。** 不写 `tip` 时选 2–16 个关节，最后一个只提供端点。写了 `tip`，可以只选 1 根骨头，也可以选到 16 根；最后一根也会转动。比如下面把发梢设在该骨骼局部正 Y 方向 0.24 单位处。`tip` 是局部偏移量，不是全局坐标，长度范围 `[0.000001,10000]`。若导出的骨轴指向别处，跟着改这个向量。

```json
{
  "jointChains": [{
    "instance":"actor", "mesh":"locks.mesh.json", "joints":["bang"],
    "tip":[0,0.24,0], "stiffness":340, "dampingPerSecond":14,
    "gravity":[0,-1,0], "maxSwingRadians":0.25
  }]
}
```

| 参数 | 调节效果 | 默认与取值 |
|---|---|---|
| `stiffness` | 向当前动画姿势回弹的强度，单位 s⁻²。数值越大越贴近动画。 | `0`（不回弹），0–10000 |
| `dampingPerSecond` | 消耗速度。急停后摆动过久就加大。 | `5`，0–1000 |
| `gravity` | 模拟空间的加速度，单位/秒²。受重力的平衡姿势不一定等于原姿势。 | `[0,-9.81,0]`，每轴 ±1000 |
| `maxSwingRadians` | 相对当前姿势的摆角上限，不提供头部碰撞。 | π，0–π |

**角色在顶点着色器里移动？** 只移动 GPU 上的顶点不会改变骨架。可在上面这条链中增加 `"motion":{"translation":"offset","rotation":"turn","pivot":[0,2.5,0]}`，引用与材质共用的项目 `shaderGlobals`。`offset` 是 `vec3`，`turn` 是非零 `vec4` 四元数 `[x,y,z,w]`（单位旋转 `[0,0,0,1]`）；二者至少指定一个，名称须指向着色器实际使用的全局量。`pivot` 默认原点，每轴 ±10000。同一实例、同一网格的所有链用相同配置。

模拟参考系为 `pivot + rotate(turn, p - pivot) + offset`，`p` 是骨架空间坐标。四元数会归一化，运行中若采样到零向量则保持上次方向。参考系只驱动惯性，**不会再画一次位移**。材质要自行应用相同变换；若模型空间与骨架空间不同，请先换算。尾端保留前一步的位置和速度，因此原地转向、减速和急停的结果不同。模拟按 120 Hz 固定步长推进，每帧最多追赶 8 步；长时间中断时重置历史，避免过大的脉冲。所有链静止后跳过重复蒙皮，姿势、形态或参考系变化时再更新。

[垂带工程](../examples/ribbon-chain/domiro.project.json)不授予任何抓握。抓握与骨链也可以在同一工程内独立声明。旧工程将 `interaction.hairChains` 数组原样移到根 `jointChains`；若没有抓握，删除整个 `interaction`，再重新构建。

## 在行为脚本中投影视口坐标

声明了对应 `capabilities.projection` 的 JS/TS 模块可在 `fixedUpdate(scene, …)` 或 `onEvent(scene, …)` 内调用：

```js
const anchor = scene.project(
  {instance: "ribbon", mesh: "ribbon.mesh.json", joint: "end", point: [0, 0, 0]},
  "desktop",
);
const origin = scene.project({world: [0, 0, 0]}, "desktop");
```

`point` 是关节局部坐标，省略时取关节原点；`world` 是场景世界坐标。关节必须匹配 `deformation` 的**实例和网格**，不按关节名全局搜索。同一网格的其他实例不会自动获得授权。关节投影读当前已提交的场景姿势（包括可用的物理合成姿势）和已提交的模型平移，不读取脚本本步尚未提交的写入。

返回 `{x, y, depth, inside}`：`x/y` 以所选**视口客户区**左上为原点，单位 DIP，X 向右、Y 向下，不是屏幕坐标、设备像素或面板偏移。用该视口当前 `camera.activate` 选中的相机及最新可用客户区尺寸/DPI。`depth` 为渲染器反向深度 `[0,1]`（近端 1、远端 0），不是距离。横向越界仍返回坐标，但 `inside:false`；在相机后方、近远裁剪之外、视口不可用、实例已卸载或没有对应授权时返回 `null`。它不判断遮挡，不查询像素或窗口可见性，不授予抓握。

例如将如下片段合并到[垂带工程](../examples/ribbon-chain/domiro.project.json)，让 `traceTip.js` 在桌面 Player 中发布末端位置。保留片段内精确的投影能力声明，并在预览前审阅行为代码：

```json
{
  "behaviors": {"modules": [{"program":"traceTip","module":"traceTip.js","capabilities":{"projection":[
    {"viewport":"desktop","instance":"ribbon","mesh":"ribbon.mesh.json","joint":"end"},
    {"viewport":"desktop","world":true}
  ]}}]},
  "events": {"public": [{
    "type":"ribbon.tip.v1","visibility":"public","scope":"current-user","publisher":{"program":"traceTip"},
    "payloadSchema":{"type":"object","properties":{"x":{"type":"number"},"y":{"type":"number"}},
                     "required":["x","y"],"additionalProperties":false}
  }]}
}
```

```js
// traceTip.js
() => {
  let elapsed = 0;
  return {fixedUpdate(scene, dt) {
    if ((elapsed += dt) < 0.25) return;
    elapsed = 0;
    const tip = scene.project({instance:"ribbon", mesh:"ribbon.mesh.json", joint:"end"}, "desktop");
    if (tip?.inside) scene.event.publish("ribbon.tip.v1", {x:tip.x, y:tip.y});
  }};
}
```

离屏校验可用显式相机和虚拟视口尺寸运行同一行为接口；普通 `--render-manifest` 只导出成品的静态帧，不执行行为脚本，也不提供实时桌面坐标。

## 骨骼状态图的保持帧

状态图停在零长度片段，或非循环片段已到末端时，若仍是同一片段的同一采样时刻，Player 会复用已提交的姿势，不重复蒙皮，也不会仅因这个状态图请求一帧新画面。时钟和转移条件照常处理；过渡淡入淡出、显式播放返回、形态权重或 IK 覆写变更仍会更新姿势。其他动画、物理和画面变化不受影响。

只改全局着色器参数、界面或表情时，不必给实例写一个零位移。没有实际位移的行为直接沿用场景几何。在 Windows 单窗口中，使用顶点着色器、没有抓取、物理链、挂件或动态装卸的模型可以复用渲染线程里的网格。骨骼姿势发生变化时，只传递更新姿态所需的索引顶点，保留接缝法线和 UV；若开始写实例位置或静态变换，Player 会切回完整合成。CPU 蒙皮对单骨权重顶点复用本次骨骼姿态的法线变换；多骨权重仍按混合矩阵计算，不把它近似成各骨法线的加权和。

## 动作配乐与三维声源（Windows）

在 `domiro.project.json` 顶层添加 `audio`。下例把两条音轨绑定到同一个已声明的工具名 `run`（不是它引用的动作文件 ID），把自己的两个 WAV 放进 `sounds/` 后重新构建。

```json
{
  "audio": [
    {"id":"music","action":"run","source":"sounds/theme.wav","volumeDb":-6},
    {"id":"steps","action":"run","source":"sounds/step.wav","loop":true,"volumeDb":-9,
      "spatial":{"position":[0,0,0],"unitSize":3,"maxDistance":30,"panningStrength":0.85}}
  ]
}
```

用 `domiro run <成品目录> --desktop` 后执行 `domiro actions call run --run <runId> --wait`。音轨从动作**实际开始**播放，不从请求入队开始。短音频默认播一次，`loop:true` 循环到动作终态；长音频随动作结束、失败、取消或被打断而停止。同一条音轨只有一个声音实例，重新触发从头播放，旧执行迟到的终态不停止新执行。音频不是动作的等待条件，也不是视频解码器。无头 Host、静态清单检查和离屏出图不播放；Windows Player 打不开音频设备时报告并静音继续。

不写 `spatial` 时，音乐保持原声道布局，不受相机影响。写了它则输入必须是单声道；`position` 是固定世界坐标，不会自动跟随着色器里的位移。主视口相机是听者，向前看时右侧声源偏向右耳。相机动画、切换或移动会更新混音。无显式相机时使用场景相机或默认相机。距离 `d` 不超过 `unitSize`（默认 1）时不衰减，超过则振幅乘 `unitSize/d`。`maxDistance` 默认 0 不截断；设为正数时**额外**乘 `max(0,1-d/maxDistance)`。左右等功率声像，`panningStrength` 从 0（居中）到 1（默认）。例如满增益半径 3、距离 6、关闭截断，振幅减半，约 −6 dB。无多普勒、遮挡、混响或耳机 HRTF。

支持 1–16 条音轨，增益 `volumeDb` 在 −80 到 0 dB 之间，默认 0；多轨相加需留余量。使用 8–96 kHz、16 位 PCM、单声道或双声道 RIFF/WAV。构建按内容摘要去重，合计上限 32 MiB，整段常驻内存而非流式解码。用 `domiro config schema "audio[].spatial.unitSize"` 查范围。模型或动画本身不会自动生成声音。

## 更新旧工程

把 `panel.toss` / `panel.flight` / `flyPanel` 改为自己的 `propertyClips`、普通 `emit` 和 `property.play`。旧 `panel.offset` 的静止布局矩形不是关键帧值：把布局放回面板配置，帧只写相对偏移。旧 `{kind:"model.rotation",id:...}` 和 `{kind:"material.opacity",id:...}` 改为上面按对象选择的作者语法。不要手写成品里的目标 `kind` 或槽号。

骨骼片段仍用 `playUntilMarker` 等真实播放到达标记；如需在递出时显示卡片，就在它后面发出普通标记。等待成功证明到过骨骼标记，并非面板播放完成或表单已提交。进一步查[动作与标记](reference/actions.md)、[面板 Schema](../ui-panel/panel.schema.json)或[框架事件](events.md)。

轨道设计与 [Godot `Animation`](https://docs.godotengine.org/en/latest/classes/class_animation.html#class-animation-method-track-set-path) 类似，都是把目标和键分开。但 Domiro 使用受校验的对象和属性组合，不解释任意 Godot `NodePath`，也不从动画目标反推出脚本权限。
