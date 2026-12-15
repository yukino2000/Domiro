# Domiro 中文介绍

[English](../README.md) · [开发者文档](README.md) · [快速入门](quickstart.md) · [Agent 使用指南](../skills/domiro/SKILL.md)

**Domiro 是专为 AI Agent 设计的桌宠框架，也是一套通用的桌面渲染框架。**

任务完成时，Agent 可以让角色挥手，把一张卡片送到你面前，再等你回复。它只需调用一个有名字的动作。动画怎么演、鼠标点中了什么、画面怎么画，都由 Domiro 处理。Agent 不需要看截图、模拟点击，更不用逐帧控制角色。

以[动态卡片](../examples/property-motion/domiro.project.json)为例，用户点 **Arc** 按钮，和 Agent 发出下面这条命令，触发的是同一段动画：

```sh
domiro actions call arc --run <run-id>
```

卡片用 1.8 秒沿弧线飞过桌面。在输入框里写几个字，再播放一次。移动的是原来那张卡片，输入框里的草稿还在。

## 为什么用 Domiro？

- **让 Agent 调用动作，而不是猜屏幕坐标。** 在 JSON 里定义动作和参数，Agent 通过 CLI 或 MCP 就能查到并调用。哪些事件发回给 Agent 也由应用决定，用户在输入框里打字不会自动变成对外消息。
- **从桌宠到整个桌面场景。** 悬浮工具、交互壁纸、桌面叠加层都能用同一套框架制作。网页既可以显示在二维画布上，也能成为三维模型的实时纹理。角色绕到网页背后再走到前方，谁挡住谁由场景深度决定。
- **Agent 离线，桌宠照常运行。** 用工程文件描述场景和动画轨道，需要自定义交互时再写 JS/TS 或 C/C++。打包后的应用可以独立启动，Agent 断开后仍能响应用户操作。

## 试试动态卡片

从 [GitHub Releases](https://github.com/yukino2000/Domiro/releases/latest) 下载对应系统的免安装工具包，完整解压，把 `bin` 加入 `PATH`。CLI 需要 Node.js 22.16+ 或 Bun，包内已有 QuickJS 和网页桥接程序。只有使用网页的项目才会在首次构建或预览时下载 CEF。

示例在源码仓库中。在仓库根目录打开 Windows PowerShell：

```powershell
$run = domiro scene preview --project ./examples/property-motion | ConvertFrom-Json
domiro actions list --run $run.runId
domiro actions call arc --run $run.runId
```

把 `arc` 换成 `zigzag`，看看同一张卡片怎样走折线。要接入 MCP 客户端，用预览返回的实际 ID 启动 `domiro mcp --run <run-id>`。体验结束后执行 `domiro runs stop --run $run.runId`。

[开发者文档](README.md) · [框架原理](guides/architecture.md) · [公开 API](reference/README.md) · [示例用法](README.md#示例项目) · [MIT 许可](../LICENSE)
