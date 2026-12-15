# Domiro 开发者文档

[项目首页](../README.md) · [快速入门](quickstart.md) · [API 参考](reference/README.md) · [维护者专区](maintainers/README.md)

第一次使用，从一个可以直接启动的小项目开始。想让它动起来，只要增加一条轨道；想在用户点击时决定播放哪条轨道，再写行为程序。只有需要外部应用参与时，才需要建立 Run 连接。

## 学习路径

| 步骤 | 你会得到什么 | 从这里开始 |
| --- | --- | --- |
| 1. 准备工具 | 分清本机作者工具、仓库源码和成品；检查配套版本 | [安装与源码构建](guides/build.md) |
| 2. 运行 | 创建工程、导出第一帧、声明动作，找到并停止自己的 Run | [快速入门](quickstart.md) |
| 3. 做桌面交互 | 做出一张能重复抛出的输入卡片，理解面板、轨道、动作的分工 | [实战：抛出卡片](guides/card.md) → [关键帧与坐标](animation.md) |
| 4. 替换内容 | 导入自己的模型，设置镜头、光照、材质 | [资产与场景](guides/assets.md) → [着色器入门](guides/shaders.md) → [体积雾](fog.md) |
| 5. 添加逻辑 | 响应按钮和输入，授权脚本或原生模块访问指定对象 | [行为开发](guides/behavior.md) → [读写属性](script-properties.md) → [事件](events.md) |
| 6. 对外连接 | 区分本地输入和公开消息，建立连接并恢复订阅 | [Run 连接](run-connection.md) → [CLI 与 MCP 操作](../skills/domiro/SKILL.md) |
| 7. 交付 | 核对成品、直接运行、按项目开启或关闭登录启动 | [CLI 与交付](reference/cli.md) |

## 按问题查找

- **字段放在哪里？** [工程组织](project.md)解释项目各部分如何配合；[工程字段](reference/project.md)列出可用键和组合限制。`domiro config schema` 查语法，`config describe` 查某个工程的实际项。
- **谁在控制画面？** [运行原理](guides/architecture.md)解释输入、固定步、动画、绘制与外部控制的关系。
- **为什么动作受理了，画面没动？** [动作计划和呈现绑定](reference/actions.md)说明工具名、标记与播放的关联；无头 Run 不会开启桌面窗口。
- **如何查每种 shader 支持哪些输入？** [渲染与着色器索引](reference/README.md#渲染与着色器)按宿主分类。Godot 上游存在的名称，不表示同一能力在每个后端都能使用。
- **如何排查布局和输入？** [面板参考](reference/panel.md)说明样式来源、滚动和命中；[面板 Schema](../ui-panel/panel.schema.json)适合接入编辑器。

## 示例项目

这些链接指向仓库里的工程入口。可先只读检查：

```powershell
domiro scene inspect --project ./examples/desk
domiro scene inspect --project ./examples/animated-uniform
```

| 项目 | 建议先观察什么 |
| --- | --- |
| [desk](../examples/desk/domiro.project.json) | 纯数据工程。对照 `pause` 动作受理和 `--wait` 的差别 |
| [property-motion](../examples/property-motion/domiro.project.json) | 同一张卡片如何接收两条轨迹；按钮怎样调用动作 |
| [ribbon-chain](../examples/ribbon-chain/domiro.project.json) | 局部骨链与模型实例之间的关系 |
| [animated-uniform](../examples/animated-uniform/domiro.project.json) · [discrete-uniform](../examples/discrete-uniform/domiro.project.json) | 共用材质与实例参数、连续插值和离散切换 |
| [canvas-item-canvas](../examples/canvas-item-canvas/domiro.project.json) · [authored-sky](../examples/authored-sky/domiro.project.json) | 分别从二维画布、天空环境理解着色器运行位置 |
| [粒子](../examples/shader-particles/domiro.project.json) · [跟随关节](../examples/shader-particle-source/domiro.project.json) · [外形](../examples/shader-particle-draw/domiro.project.json) · [拖尾](../examples/shader-particle-trails/domiro.project.json) | 发射、模拟和绘制如何分开控制；无普通三角形不代表没有粒子画面 |

检查静态场景不等于执行程序。`build`、`scene preview` 和 `run` 不要求代码批准记录；只处理来源可信的工程和应用。先了解[执行边界](reference/cli.md#直接执行完整性和权限)。教程使用 PowerShell，每个新输出目录必须尚不存在。Linux 桌面能力见各参考页。

## 参与框架开发

[本地编译](guides/build.md) · [架构与调试](guides/architecture.md) · [安装包与依赖](../packaging/README.md) · [路线图](maintainers/roadmap.md) · [验证手册](maintainers/testing.md)
