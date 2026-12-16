# 在应用脚本中监听事件

应用用 `scene.event.on(type, listener)` 订阅当前 Run 中**已授权**的事件。注册不取得新权限；发布、订阅、外部入站消息是三条不同的路径。外部连接与 JSONL 用法见[连接一个正在运行的应用](run-connection.md)。

先选数据路线：**动作进度**用 [`actions call --wait`](run-connection.md#一次动作与一次播放)；**业务通知**用 `events.public`；**按钮、编辑、指针**留在应用内，除非程序明确发布经过验证的结果。要查工具与片段之间的关系，先看[动作、呈现和属性轨道](reference/actions.md)。

## 先监听一次动作完成

下面以项目已有 `wave` 工具和 `hud` 面板为例，把这段 JSON 片段合入 `domiro.project.json`。`program` 是独立脚本控制器，不需要为了收事件再加一个场景模型。

```json
{
  "behaviors": {
    "fixedStep": { "dt": 0.016666666666666666, "steps": 1 },
    "modules": [{
      "program": "watchWave",
      "module": "./watch-wave.js",
      "capabilities": {
        "frameworkEvents": [
          { "type": "action.completed", "action": "wave" },
          { "type": "panel.hidden", "panel": "hud" }
        ]
      }
    }]
  }
}
```

`watch-wave.js` 是在 Domiro 的 QuickJS-ng 行为运行时求值的工厂表达式：

```js
(_self, _refs, scene) => {
  const token = scene.event.on("action.completed", (scene, event) => {
    // 此处可用 event.runId 和 event.data.executionId 对应外部工具调用。
    // 首次自然完成后停止监听；中断不触发这个回调。
    scene.event.off(token);
  });
};
```

- `on` 返回不透明令牌；未授权、名额已满或当前没有活动脚本时返回 `null`。类型或参数形状错误抛异常。`off(token)` 只移除当前脚本挂载的令牌，首次成功返回 `true`；重复、伪造或过期令牌返回 `false`。卸载脚本、替换挂载或关闭 Run 会清理其注册。不接受 `*`。
- 工厂参数三是 `scene`；可在工厂或同步回调里注册、取消注册。用户回调签名是 `(scene, {runId, type, data}) => undefined`，不能是 `async`。`runId` 是当前真实应用 Run 的 ID；独立脚本诊断器不是应用 Run，不提供它。事件和 `data` 都是只读普通数据，不是宿主对象。
- 老工厂返回 `{onEvent(scene, {type, data}) { … }}` 仍有效，保持原有参数。每条事件先交给该旧回调，再按注册顺序交给新监听器；已移除的回调不会再执行，在当前事件处理中新增的从下一条事件起生效。监听、取消监听和排队都不会让动作串行执行。
- 事件在固定步内分发，不在系统消息或传输回调里重入 JS。队列有界、不保证重放；卸载、关停、脚本故障或队列饱和可阻止交付。VM 每个固定步最多处理 16 条排队的交付，每个脚本最多注册 16 个监听器。每个脚本最多授权 16 种不同事件名（合计 `events`、`localEvents`、`frameworkEvents`）；本地和框架选择器各最多 16 行。

## 事件目录与精确授权

`capabilities.frameworkEvents` 一行表示一个确切来源。`data` 没有动作实参、结果、凭据、输入原文或 OS 句柄。

| 事件 `type` | 选择器（除 `type` 外） | `data` | 触发时机 |
| --- | --- | --- | --- |
| `action.started` | `{action}` | `{action, executionId}` | 已经进入执行，不是收到调用或排队。 |
| `action.completed` | `{action}` | `{action, executionId}` | 此次执行自然成功；每个 `executionId` 最多一个终态。 |
| `action.interrupted` | `{action}` | `{action, executionId}` | 被后来获准、占用同一通道的动作等打断，不是成功。 |
| `action.cancelled` | `{action}` | `{action, executionId}` | 显式取消或 Run 收尾，不是成功；关机时 UI 可能已停止分发。 |
| `action.failed` | `{action}` | `{action, executionId}` | 已接受的执行失败。被拒绝的调用不是这条生命周期。 |
| `animation.started` / `animation.completed` / `animation.interrupted` | `{instance, clip}` | `{instance, clip}` | 桌面骨骼播放生命周期；替换、提前终止或播放故障不伪造完成。 |
| `property.started` / `property.completed` / `property.interrupted` | `{clip}` | `{clip}` | 桌面属性片段播放生命周期；其他片段可同时驱动互不冲突的属性。 |
| `panel.shown` / `panel.hidden` | `{panel}` | `{panel}` | 桌面面板实际变为可见或隐藏；包括嵌入面板初次显示、用户用系统关闭按钮隐藏弹窗。幂等调用不产生重复事件；不是每帧的 `paint` 事件，也不承诺 Run 销毁时发送。 |
| `connection.changed` | 无 | `{attached, connections}` | 已授权的读写连接显式 attach 后计数，断开后减计数。没有流量、会话 ID 或连接凭据。繁忙时保留最新快照，可能合并中间变化；无初始广播。 |
| `message.<type>` | 无；全名精确匹配 | 项目声明的 `payloadSchema` 数据 | 当前 Run 在双向连接上收到、验证并排队的应用消息；不自动公开发布或回应。 |
| `input.pointer` | `{surface,component?}` | `surface,component?,phase,x,y,width,height,button,buttons,wheelX,wheelY` 和修饰键 | Windows 组件命中或普通窗口客户区，含初始尺寸和变化。 |
| `input.key` | `{surface,key}` | `surface,phase,key,code` 和修饰键 | 仅该场景或交互区获得焦点时；失焦取消按住状态。 |
| `web.message` | `{page}` | `{page, ...fields}` | 项目打包的网页表面向当前 Windows/Linux x64 桌面 Player 发送消息时。 |

循环播放不会在每一圈产生 `completed`；结束控制、替换或取消依据实际退出原因。属性片段最后一帧可留在屏幕上，不代表动画仍在播放。`actions` 权限才允许 `scene.callAction(name, args)`，订阅动作不赋予调用权。`executionId` 只在其 `runId` 中使用，不是权限凭据；应用可用这对 ID 做关联，不要拆解内部编码。无头 Run 支持其动作与外部连接/消息，不产生桌面面板、骨骼或属性渲染事件。

### 网页表面消息

Windows/Linux x64 桌面项目用 `webSurfaces` 声明本地 HTML 入口。网页可以显示在二维画布或三维材质上，消息接口相同。下面是二维画布的工程片段：

```json
{
  "canvasItems": [
    {"id":"cardQuad","rect":[40,40,240,140],"shader":"web.gdshader"}
  ],
  "webSurfaces": [
    {"id":"settings","entry":"ui/index.html","width":240,"height":140,"canvasItem":"cardQuad"}
  ]
}
```

`web.gdshader` 可使用 `shader_type canvas_item; render_mode unshaded; void fragment(){ COLOR=texture(TEXTURE,UV); }`。不要再为四边形指定静态纹理。页面资源放在独立子目录，使用相对地址。页面只从封存的资源快照加载，不提供外网、任意本地文件访问或 Node API。无头运行与单帧 `scene render` 不支持网页。

Windows/Linux x64 桌面上，一个含网页的 Run 只启动一个 CEF 宿主，该宿主管理多个离屏页面；CEF 自己可以有渲染等子进程。每个页面有自己的离屏视图和逻辑纹理，不是每个 HTML 元素一个视图。页面脚本使用 DOM，QuickJS-ng 行为使用 `scene`，作者 CLI 使用用户安装的 Node.js 或 Bun；三者不共享 JavaScript 环境。

普通窗口用四边形的逆变换定位输入。壁纸、叠加层需要绑定同一 `canvasItem` 的 `inputComponents`。写入零宽高的 `component.rect` 会卸载视图，恢复时重新加载，不能依赖 DOM 保持业务状态。任意片元着色器形变不会自动改变命中区域。页面内部的点击、表单、滚动等直接用 DOM 事件；跨页面与控制器的通信需要显式声明。

在 JS 或原生模块的 `capabilities.frameworkEvents` 中添加 `{"type":"web.message","page":"settings"}`，其中 `settings` 必须精确匹配 `webSurfaces[].id`。JS 使用 `scene.event.on("web.message", ...)`；原生在固定步读取 `step->events`。`data.page` 由 Player 根据发送页面设置，网页提供的顶层 `page` 字段会导致整条消息被丢弃。

在打包入口的主文档脚本中调用 `window.domiro.postMessage({action:"open"})`。CEF 在主文档的脚本上下文创建桥；没有 `domiro-ready` 事件或消息应答协议。上述授权对应的 `data` 为 `{page:"settings", action:"open"}`。

网页负载须为扁平对象，最多 15 个自定义字段。值只允许 `null`、布尔值、有限数字及字符串，适用固定步事件的字段和文本长度限制。消息只在声明授权的模块中分发，不是公开事件，也不会从应用回传给网页。

### Windows 场景输入

**检测框由应用声明，命中与进入、离开由框架判断。** 项目根部的 `inputComponents` 是独立于着色器、模型和碰撞体的组件。下面是两个项目字段的合并示例。`surface` 填显示面 ID，不是 `viewport`：

```json
{
  "inputComponents": [
    {"id":"avatar","surface":"main","rect":[100,80,200,300]},
    {"id":"rotate","surface":"main","rect":[100,90,80,32]}
  ],
  "behaviors": {"modules":[{"program":"tools","module":"tools.js","capabilities":{
    "frameworkEvents":[
      {"type":"input.pointer","surface":"main","component":"avatar"},
      {"type":"input.pointer","surface":"main","component":"rotate"},
      {"type":"input.key","surface":"main","key":"ArrowLeft"}
    ],
    "properties":[{"target":{"component":"rotate","property":"rect"},"access":"write"}]
  }}]}
}
```

`tools.js` 的示例：指针悬停时移动按钮，框架会重新计算命中；真实应用可以同时给按钮绑定 `canvasItem` 显示图案。单写 `inputComponents` 不会绘制矩形。

```js
() => ({
  onEvent(scene, {type, data}) {
    if (type !== "input.pointer" || data.component !== "avatar" || data.phase !== "enter") return;
    scene.property.set({component:"rotate",property:"rect"}, [110,100,80,32]);
  }
})
```

最多 64 个组件，ID 在项目的组件列表内唯一。`rect` 是客户区物理像素 `[左,上,宽,高]`，四项必须为整数；位置在 ±65536 内，尺寸为 0–65536。超出窗口的部分不命中。重叠处后声明的组件优先；命中变化先发旧组件 `leave`，再发新组件 `enter`。拖动和释放仍属于按下的组件，松开时必须仍命中原组件才产生组件点击。隐藏可写入 `[0,0,0,0]`。事件授权和写入权限相互独立；原生 ABI 4 使用相同的选择器和四分量数值。

可选 `canvasItem` 指向主显示面上的一个独立四边形；一对一绑定，初始宽高必须一致，无额外裁剪或线性变换。框架让绘制位置和裁剪跟随组件，写入时只可移动或把宽高同时置零。恢复时写回原宽高。普通窗口可以省略指针选择器的 `component` 订阅整面事件，此时没有 `data.component`。壁纸和悬浮层只能用组件；桌面交互范围取这些矩形的并集，间隙不挡点击。JS/TS、原生共享同一命中结果。

- `input.pointer`：`resize` 提供初始和变化后的 `width,height`。`enter/move/leave` 用于悬停，`down/drag/up/cancel` 用于拖动；`click` 要求在区域内释放且未越过系统拖动阈值，双击的第二次按下还产生 `doubleClick`。`wheel` 的 `wheelX/wheelY` 以一格为单位，可有小数，向右、向上为正。坐标以整个客户区左上为原点，向右、向下为正；抓取时可超界。`button` 是 `left/right/middle/back/forward` 或 `none`；`buttons` 按此顺序用位值 1、2、4、8、16 表示当前按下的按钮。
- `input.key`：按键名区分大小写，如 `KeyA`、`Digit1`、`F2`、`ShiftLeft`、`NumpadEnter`；可按 Windows 虚拟键值写 `VK37`（即 `ArrowLeft`）。`Any` 匹配该窗口收到的所有按键，与精确选择器重合时每个程序只投递一次。`code` 是数字虚拟键值。`down` 设按住，`repeat` 是系统重复，`up` 或 `cancel` 清除；连续移动请以固定步时间积分，不以重复次数计速。
- Windows 壁纸和透明悬浮层按鼠标所在点判断遮挡。其他应用正在接收键盘输入时，指针移到露出的组件也会触发 `enter`；Windows 判为鼠标穿透的透明像素不会挡住它。普通窗口能接收鼠标的区域、桌面图标仍优先。视觉上透明但实际接收鼠标的窗口仍会挡住组件。
- 两者都带布尔值 `shift/ctrl/alt/meta`。桌面交互区不会因为鼠标经过就抢焦点，单击后才可用键盘；桌面图标和其他应用优先。不会订阅其他程序的键盘、系统保留组合键或面板编辑框的输入法文本。`input.*` 保留给框架，不能从公开事件伪造；无头 Run 和非 Windows Player 不接受这两类选择器。
- 相邻的同一来源 `move`、同一按钮 `drag` 或同键 `repeat` 可能只保留最新样本。按当前位置或与上次样本的差值运算，别依赖原始事件个数。按住跨出检测框时仍可通过鼠标抓取完成拖动；切走焦点时清掉按住状态，是否保持工具选中由应用决定。无法可靠辨识 Explorer 图标区域时不接管桌面点击。
- 绘制繁忙时，Windows Player 在帧消息之间按队列顺序处理限量的原生输入，并检查桌面命中区，不单靠低优先级定时器。对相反方向键，框架分别通知按下和释放；若希望最后一次按下优先，应用要在 `down` 时清除同一轴的反向状态，不能把 `repeat` 当成新按下。

### 面板本地事件

`capabilities.localEvents` 必须写完整 `{panel, node, type}`，而且节点类型必须支持该事件：

| 本地 `type` | 原始范围 | `data` |
| --- | --- | --- |
| `entry.change` | 当前挂载的 `textInput` 提交了本地编辑 | `{panel,node}` |
| `entry.submit` | 当前挂载的 `textInput` 提交（如 Enter；IME 优先） | `{panel,node,reverse}`；`reverse` 是方向提示，不是按键记录。 |
| `button.press` | 当前挂载的 `button` 原生激活 | `{panel,node}` |
| `pointer` | Win32、显式开启 `pointer: true` 的节点；主键按压和当前抓取 | `{panel,node,phase,x,y,dx,dy}`；`phase` 是 `press`、`move`、`release` 或 `cancel`。`x/y` 为节点局部 DIP（抓取期间可在边界外），`dx/dy` 为按压以来稳定视口坐标的 DIP 位移。 |

编辑事件不含草稿，不会进入外部事件流。需要读或改文字时，单独给 `scene.property.get/set` 配该节点的 `text` 权限。公开事件的本地监听用 `capabilities.events: ["准确类型"]`，`data` 是该类型的公开 payload。内部生命周期、UI 输入名和 `message.` 命名空间不能当作公开事件类型。

### 提交业务结果，不广播草稿

例如评论框 `editor.draft`。在 `behaviors.modules` 中登记 `{"program":"editorProgram","module":"editor.js","capabilities":…}`，给它下面的 **`capabilities` 片段**；这不是完整项目：

```json
{
  "localEvents": [{"panel":"editor","node":"draft","type":"entry.submit"}],
  "properties": [{"target":{"panel":"editor","node":"draft","property":"text"},"access":"read"}]
}
```

将下面这条 **事件声明** 放入项目的 `events.public` 数组：

```json
{
  "type":"comment.submitted",
  "visibility":"public",
  "scope":"current-user",
  "publisher":{"program":"editorProgram"},
  "payloadSchema":{
    "type":"object",
    "properties":{"text":{"type":"string"}},
    "required":["text"],
    "additionalProperties":false
  }
}
```

配合上述面板和权限，下面是一个**完整的 JS 模块文件**：

```js
(_self, _refs, scene) => {
  scene.event.on("entry.submit", (scene) => {
    const draft = scene.property.get({ panel: "editor", node: "draft", property: "text" });
    if (typeof draft !== "string") return;
    const text = draft.trim();
    if (!text) return;
    scene.event.publish("comment.submitted", { text });
  });
};
```

例子不订阅 `entry.change`，不发布逐字编辑、选择范围或键盘事件；也不清空草稿。`scope:"current-user"` 意味着当前用户的可读客户端能看到**已发布的内容**，不是“只发给一个 Agent”。更窄的读取范围用 `{permission,session}`，并按[连接文档](run-connection.md#双向连接怎么读怎么写)管理票据。

`scene.event.publish(type,payload)` 返回 `true` 表示**本步暂存**，不是宿主公开日志已提交，不是送达或持久化回执。未声明的类型、错误发布者或不匹配 schema 不会被接受。JS 和原生程序负载均为最多 16 个浅层标量字段；键 ≤128、字符串 ≤512 UTF-8 字节，JSON 编码 ≤2048 字节。程序只应复制获准发布的字段。如果业务上需要“对端处理成功才清草稿”，保留草稿，另设计显式的确认消息；不能把 `true` 当成这个确认。

## 外部消息进入脚本

下面是 `domiro.project.json` 的 **根字段片段**。外部发送使用裸类型；程序订阅加 `message.` 前缀：

```json
{
  "messages": {
    "inbound": [{
      "type":"note.received",
      "payloadSchema":{
        "type":"object",
        "properties":{"text":{"type":"string"}},
        "required":["text"],
        "additionalProperties":false
      }
    }]
  }
}
```

在接收脚本的 `capabilities.frameworkEvents` 增加 `{type:"message.note.received"}`，以该全名注册。外部发送仍使用裸名 `note.received`。只有当前 Run 的读写双向连接能送入消息，票据连接和只读连接不能。项目最多 64 种入站消息；类型是 1–120 字节 ASCII（字母、数字、`.`、`_`、`-`）；payload 是最多 16 个浅层标量字段的对象，键不超过 128 UTF-8 字节，字符串不超过 512 UTF-8 字节，编码后不超过 2048 字节。`accepted:true` 只表示排队成功，不是应用已消费、持久化或公开回执。

## 预算和错误

脚本须同步、有限执行。Run 中每个挂载脚本每个固定步累计最多 50 ms guest 线程 CPU，框架的同步宿主调用单独计时；每次回调仍有 250 ms 墙钟线（原生调用返回后检查，不能抢占原生栈）、固定步场景操作及 VM 内存上限。不可把长工作堆到一个回调里。

固定步回调抛出未捕获异常、超预算或排入 Promise 作业时，当前 JS 挂载会被隔离；其未提交的动作、位置、属性写入和**暂存发布**被丢弃，其他挂载仍可继续。成功完成的步才把当前有效挂载的暂存发布交给 Host；关停、过期挂载或宿主不可用仍可能阻止提交。已提交的旧记录、已执行的原生查询／选择和脚本闭包中的改动不是事务，不会追溯撤销。重新挂载会创建新的监听器；源验证、工厂求值或挂载失败属于启动错误。

## C/C++ 帧模块

ABI 4 的 `nativeFrame.modules[].capabilities` 可用同一个事件目录和精确选择器：`events`、`localEvents`、`frameworkEvents`。模块在 `fixed_update` 内顺序读取 `step->events[0..event_count)`，每步每个挂载最多 16 条，借用数据只在当前回调有效。新一轮挂载不会收到旧一轮挂载的排队事件。原生路径不加载 JS VM。

公开发布需单独声明 `events.public[].publisher: { "program": "<程序名或模型实例 ID>", "runtime": "native" }`，不附静态 payload。标识取自原生模块的 `program` 或 `model`。省略 `runtime` 的 `{program}` 只给 JS，即使两个绑定名字一样。用 `step->publish_event(step->write_context, &event)` 暂存合法负载；`DOMIRO_FRAME_OK` 不代表已发布。原生步任一回调拒绝该步时，不提交该步的发布或动作；`step->stage_action` 的工具权限来自模块的 `actions`，不是订阅权限。签名、权限位和其他回调见[行为与原生 SDK](reference/behavior.md)。

**JS 和原生**模块在无头 Run 均可按声明的能力订阅公开事件、动作、连接和入站消息，并在成功步后发布。无头不生成动画、面板、控件、桌面输入或网页表面事件；声明这些能力、投影或 UI 文本搜索时，须用桌面 Player。失败时先核对运行形态和模块的事件声明，再查事件目录；静态清单校验不会执行回调。

## 桌面 WebSurface：输入、消息和生命周期

页面使用独立资源目录，最多 8 个页面。同目录入口可以共享封存的资源，不共享页面对象。每个页面选择一种显示方式：

| 显示位置 | `webSurfaces[]` 声明 | 如何关联 |
| --- | --- | --- |
| 视口画布 | `{"id":"chat","entry":"ui/index.html","width":780,"height":480,"canvasItem":"chatQuad"}` | `chatQuad` 是已有的无静态纹理四边形。用 `inputComponents[].canvasItem` 绑定输入 |
| 三维模型 | `{"id":"chat","entry":"ui/index.html","width":780,"height":480,"spatial":true}` | 材质的采样器引用 `webSurface: "chat"`。用 `inputComponents[].webSurface` 绑定页面 ID，而不是模型名 |

普通主窗口按画布逆变换或三维网格命中定位页面；壁纸和覆盖层还需要明确的输入区域。三维输入区域决定哪里可以接收输入，不会把整页拉伸到这个矩形。点击取得焦点后才转交键盘和 IME。组件矩形归零可撤下页面，重新展示时不要依赖上一次的 DOM 状态。

Linux GTK 仅将网页输入传给已声明的视图，不因此开放 Windows 专用的原始 `input.key` / `input.pointer` 行为监听。X11 的键盘焦点由窗口管理器决定；Wayland 图层需合成器支持按需键盘焦点。输入法候选窗以点击处定位，网页接口不提供精确插入点。

交互元素请显式写 `button { cursor: pointer }`、`textarea { cursor: text }`。CEF 的 `OnCursorChange` 通知 Player 切换手形、文本光标或默认箭头。页面消息不控制系统光标，不需要点击或订阅 `web.message`。暂不支持自定义光标图像。

在主文档中调用 `window.domiro.postMessage({kind:"anchor",x:42,y:20})`。在 `capabilities.frameworkEvents` 中为行为声明 `{"type":"web.message","page":"chat"}`，由 `onEvent(scene,{type,data})` 读取 `data.page` 和字段。这是从页面到 Run 的异步单向消息，经 CEF 进程消息排队，不解析控制台日志，不返回应答，也不提供宿主向页面执行脚本的接口。发送者由宿主填写，页面不能自报 `page`；最多 15 个符合事件限制的平面标量字段，整个 JSON 的 UTF-8 编码不超过 4096 字节。桥不是本地 API 代理；接收方必须再核验数值、业务权限和时序。

桥只注入已声明入口的主文档。单页应用通过 `history.pushState`、`replaceState` 或哈希切换视图后，同一主文档仍能发送消息；发送和接收时核对该视图的独立 HTTPS 来源，而不是要求当前 URL 始终等于入口文件。此规则不允许子框架、其他视图或跨源文档代发。验收时请实际切换路由再点击，并核查动作及画面；从 CLI 直接调用动作不会经过这条桥。

Web 应用携带通过扩展清单校验的运行组件、CEF 宿主、运行文件和许可通知，不带作者 CLI 或编译器，也不在运行时下载引擎。包的 SHA-256 一致性不等于发布者信誉；只运行可信应用。

### 网页联网与本机服务

以下配置适用于支持 `webSurfaces[].network` 的源码构建，**不适用于已发布的 0.1.1**。用 `domiro config schema 'webSurfaces[].network'` 确认版本。重新构建旧工程时，原来没有写 `network` 的页面将按 `browser` 处理；需要维持离线行为时请在构建前显式指定：

```json
{ "id": "chat", "entry": "ui/index.html", "width": 780, "height": 480, "spatial": true, "network": "offline" }
```

- `browser`（新构建默认）：可用标准 `fetch`、WebSocket、远程图片、样式、字体和音视频。相对路径仍指向包内资源，缺失文件返回 404，不去公网补找。使用绝对 HTTPS 或 WSS 地址连接外部服务。Chromium 仍执行证书、混合内容和跨域规则。请求可能已到达服务器而页面无权读取响应。
- `offline`：只使用包内资源和页面生成的数据，不向外发送上述请求，也不弹本机访问提示。它约束的是此页面，不是操作系统防火墙，也不影响构建工具首次获取 CEF。两个页面即使打包同一个目录，也分别选择模式。
- 首次请求本机回环服务时，`browser` 页面会请求使用者授权。确认前请核对应用和页面标识。允许后范围是本次页面的所有本机回环端口，不包括局域网其他设备。取消、关闭提示或无法显示提示都不授予访问。页面销毁重建后须重新授权。授权不提供后台令牌，不替代 CORS，也不共享系统浏览器的登录状态。

入口 HTML 和脚本仍随应用打包，外部地址不能替换主文档或在子框架中获得 `window.domiro`。包内代码负责校验远端数据，不要把响应当成可执行脚本，也不要把长期密钥写入包内文件。`https://view-<编号>.domiro.invalid` 是临时页面来源，不能用作后台身份凭证。

运行边界：

- CEF 只为使用 Web Surface 的桌面 Run 启动；没有 JS/TS 行为绑定则不创建 QuickJS-ng 行为 VM。行为回调同步交付，不能通过 Promise 延后提交。预算检查不是整个进程的内存硬上限。
- CEF 离屏输出先到 CPU，经共享内存传给 Player。Player 持有不可变的 RGBA8 快照，再上传到场景纹理，不是 GPU 零拷贝；无新帧时复用原纹理。Shader 非线性扭曲不自动生成逆向输入映射。丢失捕获只清除路由并发离开，不伪造释放点击。
- 用 `runs.status` 核实所选 Run 和生命周期，用页面回传坐标及合成画面验证内容，不能用 `completed` 代替视觉检查。
