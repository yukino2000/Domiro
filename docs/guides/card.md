# 实战：抛出一张能继续输入的卡片

[快速入门](../quickstart.md) · [动画轨道](../animation.md) · [面板参考](../reference/panel.md)

这次做一个可以独立构建的 Windows 桌面项目。调用 `toss`，一张带输入框的卡片从左下向上飞，再落到右下。输入几个字，再调用同一动作，观察草稿。用到三个普通机制：面板保存输入状态，动作发出标记，属性片段控制位置。无需脚本或 Agent。

在新的工作目录打开 PowerShell。以下 JSON 分别是对应文件的**全部内容**，按 UTF-8 保存。保留 `init` 生成的模型、网格和场景。

```powershell
domiro init ./card
```

## 1. 创建面板

新建 `card/card.panel.json`：

```json
{
  "id": "card",
  "title": "一张卡片",
  "root": {
    "id": "body", "type": "column", "style": {"padding": 12, "gap": 8},
    "children": [
      {"id": "heading", "type": "text", "label": "你好，Domiro", "style": {"height": 28}},
      {"id": "draft", "type": "textInput", "label": "在这里输入草稿", "style": {"height": 32}}
    ]
  }
}
```

`body` 把标题和输入框纵向排列。`draft` 是节点 ID，不是草稿内容。运动过程中只改整个面板的位置，不替换输入框；也没有声明任何向外发送内容的事件。

## 2. 定义动作时序

新建 `card/throw.action.json`：

```json
{
  "format": "domiro.action/1",
  "id": "throwCard",
  "plan": {
    "lane": "foreground", "channels": [],
    "root": {"op": "sequence", "children": [
      {"op": "emit", "marker": "show"},
      {"op": "emit", "marker": "play"}
    ]}
  }
}
```

`show` 和 `play` 只是两个按顺序发出的名字。动作本身没有写死一条飞行路线，也没有定义“弹出窗口”的新命令。负责响应这两个名字的是下一步的 `presentation.bindings`。

## 3. 连接动作、面板和路线

替换 `card/domiro.project.json`：

```json
{
  "format": "domiro.project/1",
  "application": {"id": "demo.card", "entryScene": "scenes/desk.scene.json"},
  "ui": {"panels": [{"id": "card", "source": "card.panel.json", "size": [320, 120]}]},
  "actions": {"sources": ["throw.action.json"]},
  "mcp": {"tools": [{
    "name": "toss", "action": "throwCard",
    "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false}
  }]},
  "presentation": {"bindings": [
    {"action": "toss", "marker": "show", "op": "panel.show", "panel": "card"},
    {"action": "toss", "marker": "play", "op": "property.play", "clip": "arc"}
  ]},
  "propertyClips": [{
    "id": "arc", "duration": 1.2,
    "tracks": [{
      "target": {"panel": "card", "property": "transform.position", "space": "travel"},
      "keys": [
        {"time": 0, "value": [0.1, 0.7]},
        {"time": 0.45, "value": [0.46, 0.2]},
        {"time": 1.2, "value": [0.8, 0.7]}
      ]
    }]
  }]
}
```

注意三处不同的名字：工具 `toss` 指向文件里的动作 `throwCard`；绑定按**工具名** `toss` 匹配；第二条绑定再引用片段 `arc`。改工具名时也要改两条绑定，改轨迹则只动 `keys`。

`time` 和 `duration` 的单位是秒。`travel` 按窗口在工作区内可以移动的范围定位，`[0,0]` 靠左上，`[1,1]` 靠右下。三组关键帧给出上升和下落两段，并不自动模拟重力。需要更圆滑的弧线时，增加过渡关键帧或参考[插值用法](../animation.md)。

## 4. 构建并播放

```powershell
domiro config describe 'ui.panels[0].size' --project ./card
domiro build --project ./card --output ./card-app
./card-app/domiro-player.exe --check-manifest ./card-app/app.manifest.json | Out-Host
$cardRun = domiro run ./card-app --desktop | ConvertFrom-Json
domiro actions list --run $cardRun.runId
domiro actions call toss --run $cardRun.runId --wait
```

输入一段尚未提交的文字，然后单独执行：

```powershell
domiro actions call toss --run $cardRun.runId --wait
```

预期仍是那一张卡片，输入内容没有被初始化。`--wait` 等待这次执行及关联播放的状态，不等用户输入，也不把草稿发给调用者。若只想触发一次，去掉 `--wait`。看完再停止：

```powershell
domiro runs stop --run $cardRun.runId
```

## 5. 换一种出场方式

- **落地反弹**：保留起点与最高点，把落点提前到 0.95 秒，再在 1.08 秒稍微降低 Y，1.2 秒回到原落点。轨道时间要递增，末帧不能超过片段时长。构建到新目录后观察。
- **跟着手掌出场**：手的位置会随姿势和相机移动，静态关键帧不够。在动作到达松手标记时，用 `scene.project` 读取关节和局部偏移在目标视口的坐标。以这次取值为起点，不要每帧重新绑定到手。视口 DIP 不能直接当成 `travel` 比例。参见[手部投影卡片的完整工程生成器](../../scripts/hand-projection-card-project.ts)。
- **让按钮触发**：参考 [property-motion 的控件逻辑](../../examples/property-motion/controls.js) 与[权限声明](../../examples/property-motion/domiro.project.json)，只给该程序所需的按钮事件和工具调用权。先阅读[行为指南](behavior.md)。

只有修改面板内容或尺寸确实需要时才重新布局。连续移动整张卡片用 `transform.position`，不必逐帧重建控件树。
