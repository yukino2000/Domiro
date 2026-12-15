# 动作、呈现和属性轨道

动作定义、公开工具和动画片段各有自己的名字。`actions:{sources:[path,…]}` 读取动作源；`mcp:{tools:[{name,action,inputSchema,description?},…]}` 选择哪些动作可调用。`action` 在此引用**动作文件 ID**；调用、呈现绑定和公开事件发布者则用**工具名**。至多 64 个工具，名唯一、非空白、≤128 UTF-8 字节；描述可空，省略为 `""`，最多 4096 字节。登记但未公开的动作仍会验证，不会成为外部工具。

最快的验证路径：从[数据工程 `examples/desk`](../../examples/desk/) 构建，运行其 `pause` 工具。先用默认调用拿到执行 ID，再用 `--wait` 观察另一轮执行。[PowerShell 完整流程](cli.md#使用一个指定-run)给出启动和清理命令。这里说明如何改写动作，以及什么时候该用播放而不是固定延时。

## 写动作计划

动作文件接受 `{format:"domiro.action/1",id,plan}`，或仅等待的 `{format:"domiro.action/1",id,op:"wait",durationMs}`；不能混写。`id` 非空白，跨源文件唯一。`plan` 只含 `lane,channels,root`，全必填；`lane` 为 `foreground` 或 `background`，`channels` 可为 `[]`。每项 `{target,name}` 是唯一配对，字段非空白、各 ≤128 UTF-8 字节，不必对应对象 ID。Run 调度按通道配对：新请求占用同一通道时，旧执行被打断（`cancellation:"interrupted"`），不论 lane；不重叠的通道可并行。简单等待没有声明通道。

以下是**完整动作源文件** `pulse.action.json`，不是工程清单：

```json
{"format":"domiro.action/1","id":"desk.pulse","plan":{
  "lane":"foreground","channels":[],"root":{"op":"emit","marker":"start"}
}}
```

把文件路径列入 `actions.sources`。以下是**工程根字段片段**，合入既有 `domiro.project.json`；若已有 `actions` / `mcp`，追加数组项，不要覆盖其他动作：

```json
{
  "actions": {"sources":["pulse.action.json"]},
  "mcp": {"tools":[{
    "name":"pulse",
    "action":"desk.pulse",
    "inputSchema":{"type":"object","properties":{},"additionalProperties":false}
  }]}
}
```

重建到新目录后，已启动的旧 Run 不会自动切换版本；用新成品启动，再查 `domiro actions list --run $run`，预期工具名是 `pulse`，不是 `desk.pulse`。此时 `emit` 没有呈现或公开绑定，只会通过标记并使动作结束。

| 计划 `op` | 附加字段与语义 |
|---|---|
| `sequence` / `parallel` | `children` 非空节点数组；路径预算分别取和、最大值。 |
| `wait` | `durationMs` 为 `0..3600000` 整数。 |
| `emit` | `marker` 非空白、≤256 UTF-8 字节；触发已声明的绑定/发布者，不自动生成公开事件。 |
| `playUntilMarker` | `instance,clip,marker,timeoutMs`；启动变形实例的骨骼片段，等待这次播放实际到达其片段标记。`timeoutMs` 为 `1..3600000` 整数；实例和片段名 ≤128 字节、无 NUL，标记 ≤256 字节、无 C0/DEL。所有绑定 mesh 都要有该片段、一致的时长和标记表。需要桌面 Player；超时、取消或播放失败不是完成。 |

根深度从 1 起，最多 14 层、256 节点，其中最多 128 个骨骼片段等待。预算最多 3,600,000 ms，专用等待按 `timeoutMs` 计。每个 `playUntilMarker` 持有 `{target:instance,name:"clipPlayback"}`，与显式通道合计最多 32 个唯一配对；不能放在相互竞争的并行分支。骨骼片段标记不是计划 `emit`；要在等到后发布业务事件，用后续 `emit` 或程序选择显式发布。框架没有任意脚本、循环或通用调用计划节点。

### 输入与公开事件 schema 方言

`inputSchema` 根必须 `type:"object"`；公开事件和入站消息的 `payloadSchema` 额外要求根 `additionalProperties:false`。嵌套 schema 可为布尔或对象，允许：

| 关键字 | 约束 |
|---|---|
| `type`、`enum` | 类型为单个 `object,array,string,boolean,null,number,integer`；`enum` 1–256 个 JSON 值。 |
| `properties`、`required`、`additionalProperties` | 仅对象型；属性值和额外字段可以使用子 schema；`required` 是不重复的字符串数组。省略 `additionalProperties` 不禁止额外键。 |
| `items`、`minItems`、`maxItems` | 仅数组型；一个 `items` 子 schema，非元组列表；长度为非负安全整数。 |
| `default`、`title`、`description`、`$comment`、`examples` | 注解；`default` 不补入参数。 |

`$ref`、`oneOf`、`pattern`、`minimum`、`minLength` 等不受支持，Host 会拒绝而不是忽略。AppPack 先检查 JSON 形状/传输，原生 Host 校验实际方言及调用参数。

## 给标记绑定操作

`presentation:{bindings:[...]}` 最多 256 项。每项有 `{action,marker,op}` 加下表字段；`action` 为公开工具名，`marker` 必须确实由该工具计划 `emit`；一个 `(action,marker)` 只能有一条呈现绑定。可用几个相异标记串联效果。播放型绑定与普通呈现不同：匹配的桌面 Run 能将播放结果关联到动作执行；自然完成、打断与取消应按[连接文档](../run-connection.md)分别处理。动作终态不是显示器实际呈现最后一帧，也不是业务提交确认。

绑定到 `property.play` 或 `animation.play` 的 `emit` 会等到本轮播放自然结束，再继续 `sequence`；`parallel` 等所有分支。属性动画的最后一个键可以早于 `duration`，此时保持该值，但仍等到 `duration`。循环不会自然结束；取消、重播、目标替换或骨骼主动 seek 不报告自然完成。`playUntilMarker` 则仍只等指定骨骼标记，无需等整段播放。

例如先显示已有面板 `hud`、再播放已声明属性片段 `return-to-rest`：在动作 `sequence` 中依次发 `show`、`play` 两个标记；对应呈现绑定如下。这里的 `reset_hud` 是**工具名**；下面是 **`presentation` 片段**，不是独立动作文件：

```json
{
  "bindings":[
    {"action":"reset_hud","marker":"show","op":"panel.show","panel":"hud"},
    {"action":"reset_hud","marker":"play","op":"property.play","clip":"return-to-rest"}
  ]
}
```

把下一步放在 `play` 后面，而不是插入假定播放时长的 `wait`。另一个客户端若要在动作完成后才执行下一步，应使用 `--wait` 并检查终态；需要发布业务通知时，另声明[公开事件](../events.md)，不用动作终态代替。要改可直接运行的片段，请从[属性动画示例](../animation.md)开始。

| `op` | 附加作者字段 |
|---|---|
| `surface.show` / `surface.hide`；`panel.show` / `panel.hide` | 分别为 `surface`、`panel`，引用已声明对象（默认表面为 `main`）。 |
| `panel.update` | `panel,target,mutation` 和对应参数；见[面板更新](panel.md#动作驱动的节点更新)。 |
| `camera.activate` | `viewport,camera`，须存在于已解析的视口和相机表。 |
| `animation.play` | `instance,clip,loop?`；`clip` 是 `deformation.clips` 中所有绑定 mesh 可用的别名，`loop` 默认 `false`。 |
| `animation.pause` / `animation.resume` | `instance,clip`；作用于播放中的片段，不启动。 |
| `animation.seek` / `animation.rate` | `instance,clip,seconds` 或 `instance,clip,rate`；前者 `[0,duration]` 秒且不补发跳过的标记，后者 `[0.125,8]` 正向倍率。传输控制要求各 mesh 时长一致。 |
| `animation.parameter` | `instance,parameter,valueFrom`；引用所有绑定 mesh 同名同型参数；来源为工具 schema 的必填 `number` 或 `boolean`。 |
| `animation.ik` / `animation.morph` | `{instance,ik,targetFrom,poleFrom}`（两个必填、三数字数组参数）或 `{instance,morph,weightFrom}`（必填 `number`）；也各自可用 `{instance,ik/morph,clear:true}`，不能和来源同写。 |
| `model.mount` / `model.unmount` | `instance`；有几何的叶实例，最多 64 个生命周期目标，受其他写入者限制。 |
| `material.tint` | `instance,material,rgb` 或 `instance,material,clear:true`；指定实例确实使用该路径的材质，`rgb` 三个线性 `[0,1]` 分量。与目标材质的其他写入及生命周期选择受冲突检查。 |
| `property.play` | `clip,loop?`；启动下述属性片段，非骨骼片段；`loop` 默认 `false`，不自动显隐。 |

## 用通用属性写运动

`propertyClips` 有 1–64 个 `{id,duration,tracks}`，ID 唯一，`duration` 为 `(0,3600]` 秒；每片段 1–64 条 `{target,interpolation?,keys}`，插值 `linear`（默认）或 `step`。每轨 1–256 个 `{time,value}`，首键 `time:0`，之后严格递增且不超过片段时长；工程合计 ≤16384 个键。非循环片段保持末键。同一片段内同一实际属性不可重复，跨片段可复用。值形状取决于目标：

| `target` 选择器 | `property` 与值 |
|---|---|
| `{panel,property,node?,space?}` | `transform.position` Vec2（相对 DIP，轴分量 ±16384；支持的整板可写 `space:"travel"`、分量 `[0,1]`）；`transform.scale` Vec2 `(0,8]`；`transform.rotation` 顺时针度数 ±360000。缩放与旋转绕中心。`node` 仅匹配已声明的非根节点，不接受 `travel`。 |
| `{model,property}` | 静态叶实例的 `transform.position` 父局部 Vec3、`transform.scale` 正 Vec3（休止倍率）、`transform.rotation` 单位 XYZW（模长误差 ≤`1e-5`；线性走最短弧）。不与骨骼、抓取、挂接、生命周期或其他所有者争用。 |
| `{light,property}` | 已声明的 3D 灯 `position`（仅 `omni`/`spot`，世界坐标 Vec3）或 `direction`（仅 `directional`/`spot`，非零世界向量）。方向会归一化：定向灯指向光源，聚光灯沿发射轴；线性插值后再归一化。相邻方向接近反向时需添加中间键或用 `step`。 |
| `{material,property,instance?}` | `opacity` 是绘制中的共享 `blend` 材质 alpha `[0,1]`，不带 `instance`；`uniforms.<name>` 必须按反射类型，只有 `instance uniform` 需要指定实例。 |
| `{fogVolume,property}`、`{sky:"environment",property}`、`{canvasItem,property}`、`{panel,node,property}`、`{particleEmitter,property}`、`{textureBlit,property}` | 指定着色器宿主的 `uniforms.<name>`；只影响精确宿主。面板上的此变体选有画布的节点。 |
| `{shaderGlobal,property:"value"}` | 已声明的 Run 全局参数；影响同一 Run 中读取该参数的全部着色器。 |

Uniform 值必须匹配反射类型和宽度。`float`/`vecN`/`matN` 使用有限 binary32；`bool`/`bvecN`、有符号 `int`/`ivecN`、无符号 `uint`/`uvecN` 只支持 `step`（`N` 为 2、3、4）。矩阵按列平铺成 4、9 或 16 项，`linear` 分别插值，不做变换分解。剪贴、输入草稿、原生句柄不属于轨道类型。其他约束见[属性动画](../animation.md)；不要手写生成目标的 `kind`、槽位或三角范围。

**实现入口**：[AppPack 动作与目标解析](../../cli/app-pack.ts)、[Host 计划与 schema](../../runtime-host/protocol.cpp)、[属性轨道读取](../../animation/property_clip.cpp)。
