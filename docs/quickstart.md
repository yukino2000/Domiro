# 快速入门：从第一帧到第一个动作

[文档首页](README.md) · [安装与构建](guides/build.md) · [下一步：抛出一张卡片](guides/card.md)

本教程创建一个桌面模型，导出静帧，再让外部命令触发一个持续 1.2 秒的动作。只需编辑 JSON 配置，二进制网格由 CLI 生成；不需要 Agent、Godot 编辑器或着色器编译器。

在 Windows x64 或 Linux x64 上安装 CLI，任选 `npm install -g domiro` 或 `bun add -g domiro`。用 `domiro --version` 验证。CLI 使用本机的 Node.js 22.16+ 或 Bun，无需 Python。

如果不想全局安装，从 [GitHub Releases](https://github.com/yukino2000/Domiro/releases/latest) 选择 Windows x64 的 ZIP 或 Linux x64 的 tar.gz，不要选 `Source code`。完整解压，把 `bin` 加入 `PATH`，或用 `bin/domiro.exe`（Linux 为 `bin/domiro`）的完整路径执行命令。不要单独移动启动器。

两种发行方式都包含 QuickJS 和网页桥接程序，普通场景和纯 JS 行为可离线构建。首次构建或预览网页工程时需要联网获取对应平台的 CEF，解包依赖系统 `tar`（Linux 还需 `bzip2`）。后续复用校验通过的缓存。`.ts` 行为另需 TypeScript，原生行为另需对应的 C/C++ 工具链。

下文使用 Windows PowerShell，假定已安装 Node.js 22.16+ 或 Bun，且发行入口 `domiro --help` 能显示命令。所有相对路径都以同一个空工作目录为起点，不要在步骤之间切换目录。只有源码时先按[构建说明](guides/build.md)准备 JavaScript CLI 和原生工具。

## 1. 创建工程

```powershell
domiro init ./my-desk
domiro config list --project ./my-desk
domiro scene inspect --project ./my-desk
```

`init` 写入一套可以直接构建的文件。打开 `my-desk/domiro.project.json`，顺着 `entryScene` 一层一层找：

```text
my-desk/
  domiro.project.json        应用 ID、入口场景
  scenes/desk.scene.json     场景里的实例 desk-01
  models/desk.model.json     模型引用的网格
  meshes/desk.mesh           二进制网格，保存顶点和面
```

路径相对于**工程根**。场景文件里写 `models/desk.model.json`，不是 `../models/desk.model.json`。同一模型可以被多个实例引用；移动一个实例不需要复制网格。

`.mesh` 不是 JSON。使用 `domiro mesh inspect ./my-desk/meshes/desk.mesh` 查看源顶点和面角。若已安装的 CLI 没有此命令，请在新版仓库根目录用 `bun cli/domiro.ts` 代替 `domiro`。已有 JSON 网格工程需[一次性迁移](reference/assets.md#从场景引用可编辑网格)。

检查 `scene inspect` 输出的 `counts`。初始示例有 1 个实例、8 个源顶点、6 个面和 12 个三角形。这里展示的是构建所读的初始几何，不是播放动画后的截图。

## 2. 导出静帧或打开预览

```powershell
domiro scene render --project ./my-desk --backend cpu --output ./desk.tga
```

命令返回 `backend: native-cpu` 和输出路径。用支持 TGA 的工具打开文件。对于有 GPU 着色器的项目，CPU 静帧不能验证其最终效果。

需要直接看窗口时，用下面这组可选命令。观察结束后再执行停止命令，避免把旧预览当成新成品。

```powershell
$preview = domiro scene preview --project ./my-desk | ConvertFrom-Json
$preview.runId
# 看完再停止这次预览
domiro runs stop --run $preview.runId
```

## 3. 公开一个动作

先练习控制和等待。这里的 `pause` 只让这个动作等待，不暂停整个应用，也不改变模型外观。要做可见的动画，下一篇会为动作加上呈现绑定。

在 `my-desk/pause.action.json` 新建以下文件：

```json
{
  "format": "domiro.action/1",
  "id": "pause",
  "op": "wait",
  "durationMs": 1200
}
```

把 `my-desk/domiro.project.json` 替换为下面的完整内容。示例指定了固定的 `application.id`，可以换成自己项目的稳定 ID；不相关的项目不要共用一个 ID。

```json
{
  "format": "domiro.project/1",
  "application": {"id": "example.desk", "entryScene": "scenes/desk.scene.json"},
  "actions": {"sources": ["pause.action.json"]},
  "mcp": {"tools": [
    {"name": "pause", "action": "pause", "inputSchema": {"type": "object", "properties": {}, "additionalProperties": false}}
  ]}
}
```

`actions.sources` 加载定义，`mcp.tools` 决定外部能调用什么。工具的 `action` 指向动作 ID；调用方用 `name`。这两个名字故意写成相同，便于第一次对照。这里的输入是空对象，不接受额外字段。**登记工具不要求连接 Agent**，CLI 也使用这张表。

不想手动录入？[仓库里的同一份工程](../examples/desk/domiro.project.json)已经带有[动作文件](../examples/desk/pause.action.json)。

## 4. 构建并启动

```powershell
domiro build --project ./my-desk --output ./my-app
./my-app/domiro-player.exe --check-manifest ./my-app/app.manifest.json | Out-Host
$run = domiro run ./my-app | ConvertFrom-Json
$run | Select-Object projectId,runId,kind,state
domiro actions list --run $run.runId
```

`build` 要求目标目录不存在。检查结果的格式为 `domiro.player-check/1`。启动结果应为 `kind: headless`、`state: ready`，动作列表包含 `pause`。无头运行适合验证调度和控制；没有窗口是正常现象。桌面效果用 `domiro run ./my-app --desktop`，或让用户直接双击成品里的 `domiro-player.exe`。

## 5. 看一次受理和一次完整执行

```powershell
$call = domiro actions call pause --run $run.runId | ConvertFrom-Json
$call.executionId
domiro actions status --run $run.runId --execution $call.executionId
domiro actions call pause --run $run.runId --wait
```

- 第一次调用默认只输出一份受理结果，命令返回后动作继续执行。查询很快时会看到 `running`；隔一会儿再查可能已经结束。
- 最后一行**又发起一次**动作，按行输出 JSON，从 `started` 到若干条 `ongoing`，再到 `completed`。中间记录的数量不固定。想查询第一次的动作就用 `status`，不要再调用一次。持续播放的动作通常不加 `--wait`。
- `runId` 标识运行实例，`executionId` 标识其中的一次执行。程序重启后重新取 ID。找不到变量时执行 `domiro runs list`，再对选中的 ID 调用 `runs status`。

```powershell
domiro runs status --run $run.runId
domiro runs stop --run $run.runId
```

## 6. 交给别人运行

交付整个 `my-app` 目录，而不是单独的 EXE 或清单。Windows 用户可双击 `domiro-player.exe` 独立启动，不会打开终端；用 `startup-settings.cmd` 查看并选择登录启动，默认关闭。登录启动以项目 ID 区分，设置两个不同的项目才会分别启动两个。移动成品前先关闭原路径登记。详见[交付与启动](reference/cli.md#独立桌宠登录时启动)。

| 现象 | 下一步 |
| --- | --- |
| `domiro` 找不到或帮助里没有所需命令 | 执行 `Get-Command domiro -All`，检查是否命中了旧安装；见[构建说明](guides/build.md) |
| 改了 JSON，但正在运行的应用没变 | 对照 `config list` 与 `runs status`，重新构建到新目录，启动新的 Run |
| 动作列表是空的 | 检查 `mcp.tools` 及其 `action`，并确认启动的是改过的那份工程 |
| 桌宠有窗口但不知道 ID | 用 `domiro runs list` 找到目标，再指定 `--run`；`runs status` 不负责枚举 |

下一步：[把等待动作换成能看见的抛卡动画](guides/card.md)。
