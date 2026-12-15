<h1 align="center">Domiro</h1>
<p align="center"><strong>Desktop pets for AI agents, built on a desktop rendering framework.</strong></p>
<p align="center">
  <a href="docs/README.md">Docs</a> ·
  <a href="docs/quickstart.md">Quickstart</a> ·
  <a href="docs/reference/README.md">Public API</a> ·
  <a href="examples/">Examples</a> ·
  <a href="skills/domiro/SKILL.md">Agent skill</a> ·
  <a href="#中文">中文</a>
</p>

## What is Domiro?

Domiro lets AI agents build and control desktop pets. When a task finishes, your agent can ask a character to wave, bring a card into view, or wait for a reply. **The agent calls a named action. Domiro handles the animation, input, and rendering.** No screenshots, simulated clicks, or per-frame instructions.

In the [motion card](examples/property-motion/domiro.project.json) example, clicking **Arc** and calling `arc` from an agent start the same animation:

```sh
domiro actions call arc --run <run-id>
```

The card follows a 1.8-second curve across the desktop. Type a draft and play it again. The same input field moves with the card, so your text stays put.

### Why Domiro?

- **Give agents tools, not screen coordinates.** Define actions and their inputs in JSON. An agent can discover them through the CLI or Model Context Protocol (MCP). Choose which events the app publishes back. A local keystroke stays local unless your app shares it.
- **Build more than a pet.** Create desktop overlays, interactive wallpapers, and floating controls. Put a live web page on a 2D canvas or use it as a texture on a 3D surface. In 3D, a character can walk behind the page and step back in front using scene depth.
- **Keep the app running without the agent.** Describe scenes and animation tracks in files. Add JS/TS or C/C++ for custom behavior. Build a standalone app that keeps responding to the user after the agent disconnects.

### Try the motion card

From the repository root in Windows PowerShell, with the [Domiro CLI and JS extension](docs/guides/build.md) ready:

```powershell
$run = domiro scene preview --project ./examples/property-motion | ConvertFrom-Json
domiro actions list --run $run.runId
domiro actions call arc --run $run.runId
```

Try `zigzag` instead of `arc`. To connect an MCP client, use `domiro mcp --run <run-id>` with the ID returned by the preview. When finished, run `domiro runs stop --run $run.runId`.

[How it works](docs/guides/architecture.md) · [First frame without scripts](docs/README.md#示例项目) · [Agent integration](skills/domiro/SKILL.md) · [MIT](LICENSE)

---

## 中文

**Domiro 是专为 AI Agent 设计的桌宠框架，也是一套通用的桌面渲染框架。**

任务完成时，Agent 可以让角色挥手，把一张卡片送到你面前，再等你回复。它只需调用一个有名字的动作。动画怎么演、鼠标点中了什么、画面怎么画，都由 Domiro 处理。Agent 不需要看截图、模拟点击，更不用逐帧控制角色。

以[动态卡片](examples/property-motion/domiro.project.json)为例，用户点 **Arc** 按钮，和 Agent 发出下面这条命令，触发的是同一段动画：

```sh
domiro actions call arc --run <run-id>
```

卡片用 1.8 秒沿弧线飞过桌面。在输入框里写几个字，再播放一次。移动的是原来那张卡片，输入框里的草稿还在。

### 为什么用 Domiro？

- **让 Agent 调用动作，而不是猜屏幕坐标。** 在 JSON 里定义动作和参数，Agent 通过 CLI 或 MCP 就能查到并调用。哪些事件发回给 Agent 也由应用决定，用户在输入框里打字不会自动变成对外消息。
- **从桌宠到整个桌面场景。** 悬浮工具、交互壁纸、桌面叠加层都能用同一套框架制作。网页既可以显示在二维画布上，也能成为三维模型的实时纹理。角色绕到网页背后再走到前方，谁挡住谁由场景深度决定。
- **Agent 离线，桌宠照常运行。** 用工程文件描述场景和动画轨道，需要自定义交互时再写 JS/TS 或 C/C++。打包后的应用可以独立启动，Agent 断开后仍能响应用户操作。

### 试试动态卡片

准备好 [Domiro CLI 和 JS 扩展](docs/guides/build.md)，在仓库根目录打开 Windows PowerShell：

```powershell
$run = domiro scene preview --project ./examples/property-motion | ConvertFrom-Json
domiro actions list --run $run.runId
domiro actions call arc --run $run.runId
```

把 `arc` 换成 `zigzag`，看看同一张卡片怎样走折线。要接入 MCP 客户端，用预览返回的实际 ID 启动 `domiro mcp --run <run-id>`。体验结束后执行 `domiro runs stop --run $run.runId`。

[开发者文档](docs/README.md) · [框架原理](docs/guides/architecture.md) · [公开 API](docs/reference/README.md) · [示例用法](docs/README.md#示例项目) · [MIT 许可](LICENSE)
