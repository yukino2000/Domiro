# Domiro

Domiro 用来制作能独立运行的桌宠和桌面应用。你可以用 JSON 描述模型、镜头、原生面板和动作，用 JS/TS 或 C/C++ 响应交互。成品可直接启动；需要接入 Agent 时，再把选定的动作和事件开放给它。

**[开发者文档](docs/README.md)** · [快速入门](docs/quickstart.md) · [示例项目](docs/README.md#示例项目) · [API 参考](docs/reference/README.md) · [构建框架](docs/guides/build.md)

## 运行第一个项目

以下是 Windows PowerShell 命令。已有配套的 Domiro 作者工具时，在空目录执行；只有仓库源码时，先看[安装与构建](docs/guides/build.md)。

```powershell
domiro init ./my-desk
domiro scene render --project ./my-desk --backend cpu --output ./desk.tga
domiro build --project ./my-desk --output ./my-app
./my-app/domiro-player.exe
```

`desk.tga` 是初始画面。`my-desk` 是可编辑的工程，`my-app` 是可以整体移动的成品目录。修改工程后重新构建到新目录。需要从命令行控制运行中的项目？[添加一个公开动作，再查询它的执行状态](docs/quickstart.md)。

构建、预览和启动不需要预先批准代码。只构建和运行来源可信的工程与成品；C/C++ 模块以当前系统用户权限执行，不是沙箱。[完整性校验、模块权限和登录启动风险](docs/reference/cli.md#直接执行完整性和权限)。

## 从你想做的效果开始

| 目标 | 实践入口 |
| --- | --- |
| 让聊天卡片沿弧线飞出，再次播放时保留草稿 | [可直接构建的卡片](docs/guides/card.md) · [动画轨道](docs/animation.md) |
| 导入 Blender 导出的 GLB，给角色配灯光、阴影和材质 | [导入与布光](docs/guides/assets.md) · [着色器](docs/guides/shaders.md) |
| 让按钮触发动作，接入自己写的逻辑 | [编写行为](docs/guides/behavior.md) · [事件与权限](docs/events.md) |
| 让其他程序观察桌宠、调用指定动作 | [Run 连接](docs/run-connection.md) · [Agent 操作指南](skills/domiro/SKILL.md) |
| 不依赖 Agent，用户自行选择登录后启动哪些项目 | [独立成品与登录启动](docs/reference/cli.md#独立桌宠登录时启动) |

## 平台与发布

`v0.1.0` 是源码发行版。请按[源码构建说明](docs/guides/build.md)准备工具；本标签不包含预编译安装包或本机验收使用的角色素材。

当前主要开发环境为 Windows x64。Linux 的窗口、输入与渲染能力有差异；本文不承诺两端完全相同。本地安装包以候选版本验证，尚未完成正式发布验收。不要把作者工具链一起发给成品用户。

框架贡献者从[运行原理](docs/guides/architecture.md)、[源码构建](docs/guides/build.md)和[维护与验收](docs/maintainers/README.md)进入。原创代码使用 [MIT 许可证](LICENSE)；第三方组件遵循各自的许可证，见[安装包制作说明](packaging/README.md)。
