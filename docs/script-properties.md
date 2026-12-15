# 用行为脚本读写属性

先用[属性动画](animation.md)描述已知的轨迹。当面板输入、点击或拖动需要决定下一步，再用脚本；脚本和轨道使用同一套变换目标和单位。

| 需求 | 使用哪个入口 |
|---|---|
| 事先知道轨迹与时长 | 在 `propertyClips` 写值和时间，用动作标记触发；不运行逐帧脚本。 |
| 按钮、草稿或拖动决定新值 | 给程序授权精确的本地事件，再独立授权读写目标属性。 |
| 外部客户端接收已确认的提交 | 声明公开事件和可读取的范围，经业务校验才发布；客户端读不到本地按键或草稿。 |

## 点击切换面板位置

下面是 [完整动画示例](../examples/property-motion/domiro.project.json) 的**增量改法**。先复制该工程，保留 `card` 的布局和现有工具。在 `card.panel.json` 的 `controls.children` 中加一个按钮（**单个节点条目**）：

```json
{"type":"button","id":"move","label":"移位","style":{"height":30,"grow":1}}
```

在 `domiro.project.json` 的 `behaviors.modules[]` 追加以下**单个绑定条目**。`localEvents` 不授予读写，`properties` 也不授予接收输入：

```json
{
  "program": "moveCard",
  "module": "move-card.js",
  "capabilities": {
    "localEvents": [{"panel":"card","node":"move","type":"button.press"}],
    "properties": [{"target":{"panel":"card","property":"transform.position"},"access":"readWrite"}]
  }
}
```

**完整的 `move-card.js`**，与项目文件同目录。源码是返回回调对象的工厂表达式，不是使用 `import` 的 ES 模块：

```js
() => ({
  onEvent(scene, {type, data}) {
    if (type !== "button.press" || data.panel !== "card" || data.node !== "move") return;
    const target = {panel:"card", property:"transform.position"};
    const point = scene.property.get(target);
    if (point === null) return;
    scene.property.set(target, [point[0] === 40 ? 0 : 40, 0]);
  }
})
```

在 Windows PowerShell 的副本目录先只读核对绑定；设置 UTF-8 只影响当前会话的命令输出解码：

```powershell
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
domiro config describe behaviors.modules --project . |
    ConvertFrom-Json | Select-Object -ExpandProperty value
```

应看到 `motionControls` 和新加的 `moveCard`。这一步不执行行为。要验证效果，先审阅示例源码，再直接预览：

```powershell
$run = (domiro scene preview --project . | ConvertFrom-Json).runId
if (-not $run) { throw "预览未返回 runId" }
domiro actions call reset --run $run --wait
domiro actions call zigzag --run $run --wait
```

`zigzag` 显示卡片，等待结束后点击新增的“移位”两次：面板先到静止位置右侧 40 DIP，再回到静止位置；草稿不变。动画占用同一位置属性时，脚本写入被拒绝，不会终止动画。测试完执行 `domiro runs stop --run $run`。

- `program` 是应用内的显式身份，与模型 ID 不同；工厂收到 `self === null`、空 `refs`。现有 `{model, module, refs}` 绑定保持模型语义；两种绑定都只从各自的回调参数获得 `scene`。
- 每个绑定最多 16 个 `properties` 授权。`access` 是 `read`、`write` 或 `readWrite`；没有通配，也没有项目外目标。声明里用规范项目相对材质路径。权限不来自当前鼠标、系统焦点或一个已有的控件句柄。
- `get` 读取步开始前的已提交值，不会读到本步刚暂存的 `set`。未授权、文本控件尚未挂载或当前坐标空间不可读时返回 `null`；需要从已呈现的 `travel` 结束位置开始拖动，可读取它相对布局的 DIP 偏移。`set` 返回是否接收写入；无权限、值不合法或活动片段占用同一属性时返回 `false`。JS 参数结构不合法会抛 `TypeError`。异常终止的步骤不提交已暂存的写入。
- 同一实际属性只能由一个脚本或原生程序获写权限；但可同时有脚本写权限和时间线，播放时由片段占用。写入不会隐式播放、显示、隐藏面板，也不因行为卸载而自动回滚。不要缓存某次挂载的 `scene` 或把失效句柄当作下一次挂载的身份。
- 数值目标包括已允许的整板/节点位置、缩放、角度，静态模型 TRS，`blend` 材质的不透明度，以及着色器声明中可绑定且作用域匹配的 `uniforms.<name>`。坐标、值形状及平台限制见[属性动画](animation.md)。额外的 `{panel,node,property:"text"}` 只允许明确授权的 `text` 或 `textInput`，最多 512 个 UTF‑8 字节；它不是可插值动画轨道。

## 草稿与查找

本地 `entry.change`、`entry.submit`、`button.press` 和显式指针事件按 `{panel,node,type}` 授权，事件元数据本身没有草稿。以[对话卡的实际夹具生成器](../scripts/card-project.ts)为例：输入框的 `entry.submit` 和发送按钮的 `button.press` 走同一个处理程序。键入期间的输入法确认不是普通提交；业务程序仍需检查空白、重复请求等情况。

1. 给程序精确的本地监听权限，再给草稿节点 `{panel,node,property:"text"}` 的 `readWrite`（只需要读就用 `read`）。
2. `scene.property.get(target)` 可能返回 `null`；内容为空白时直接返回，不对外发送也不清空。
3. 应用先决定什么才是成功提交。若公开事件代表已写入的模型记录，应用须先有该记录，再用它的 `messageId` 等经审查字段发布；不要把本地按键当成业务事实。公开类型、发布者、范围和载荷都须在项目声明并通过[事件校验](events.md#事件目录与精确授权)。
4. `scene.event.publish(type, payload)` 返回 `true` 表示框架接受该发布，不是收到外部 Agent 或数据库回执。只有成功后才按需 `set(target, "")`；外部读者另走[连接与会话授权](run-connection.md)。

对 `capabilities.uiText:[{"panel":"card","node":"history"}]` 所列的确切子树，`scene.ui.findText(scope, query[, anchor[, reverse]])` 返回不透明匹配或 `null`。用同一个 `scope` 调 `scene.ui.selectText(scope, match)` 和 `scene.ui.scrollTo(scope[, match])`（布尔值）；不传匹配则滚到子树本身。匹配只对当前 Run、该程序的本次挂载和该子树有效；保留最近 32 个匹配。把上次匹配留在闭包里可继续查找，不能读出文本或系统选区。查找、选择、滚动不会发布事件。

查询清空时，可用 `scene.ui.clearTextSelection(scope, previousMatch)` 清除仍对应这个匹配的选区，再丢弃闭包里的 `previousMatch`；这不是清空编辑器或取消其他用户选区的命令。

查找的实际用法是：查询框改变时，读取**查询框**的授权文字，在历史视口作用域中定位；下一次“查找下一个”沿用闭包保存的命中；清空查询时只清理自身持有的选区。这不需要读取整个历史，也不会因为找不到或失去旧命中而扩大访问范围。

## C/C++ 帧行为

在 `nativeFrame.modules[].properties` 写同样的 `{target,access}`。ABI 3 或 4 的 `DomiroFrameStep` 按清单顺序提供 `properties` / `property_count`；用其中的句柄调用 `read_property` / `stage_property` 并检查 `DomiroFrameResult`。原生值标签是标量、2–4 分量向量、计数 UTF-8 文本（至多 512 字节），不要把 JS 的任意值形状当作 C ABI。

读仍取步前值，每次回调合计最多 32 次属性读写，同一目标只暂存一次；被拒绝的属性操作使该回调批次无效。回调上下文和借用数组不能跨回调保存；挂载代际不复用句柄。原生模块在进程内以当前系统用户的权限执行，框架能力不是沙箱。ABI 2 无属性接口；若还要用本地事件或 UI 搜索，使用 ABI 4。见 [C/C++ SDK 参考](reference/behavior.md)及[公共头文件](../native-behavior/include/domiro_frame_behavior.h)。
