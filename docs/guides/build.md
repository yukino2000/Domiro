# 安装作者工具与构建框架

[开发者文档](../README.md) · [快速入门](../quickstart.md) · [制作安装包](../../packaging/README.md)

用哪一条路径，取决于拿到的文件：

| 你手上的文件 | 如何使用 |
| --- | --- |
| 包含 `app.manifest.json` 和 Player 的成品目录 | Windows 双击 `domiro-player.exe`，Linux 运行 `./launch.sh`。在受支持的系统上运行不需要作者工具、Node.js 或 Bun；它不是可以继续编辑的源工程 |
| 能执行 `domiro --help` 的作者工具 | 从[快速入门](../quickstart.md)开始。作者工程的入口是 `domiro.project.json` |
| 同一版本的两个本地 `.tgz` | 按下节隔离安装，不改全局版本 |
| 框架仓库源码 | 用 Bun 生成 JavaScript CLI，再用平台工具链构建所需的原生程序（下文以 Windows x64 为例） |

初次使用时，在 Windows x64 或 Linux x64 上运行 `npm install -g domiro` 或 `bun add -g domiro`，再用 `domiro --version` 检查。包管理器通过可选依赖安装对应平台的原生程序，请勿禁用可选依赖。也可以[下载免安装版](https://github.com/yukino2000/Domiro/releases/latest)。

仓库根 [package.json](../../package.json) 是开发工作区，标为 `private`；[npm 上的 domiro](https://www.npmjs.com/package/domiro) 是单独生成的发行入口。使用发行版不需要克隆仓库。

## 使用已有的本地包

安装脚本以 Node.js 执行；选择 npm 或 Bun 作包管理器。运行 CLI 需要用户已安装的 Node.js 22.16+ 或 Bun，平台包不提供运行时。在仓库根运行。将示例目录和两个 `.tgz`（`domiro`、`domiro-win32-x64`）的版本号换成实际收到的值；安装目标必须为空。

```powershell
node ./packaging/install.cjs ./archives 0.0.0-local.19 ./author-tools npm
$domiro = (Resolve-Path ./author-tools/node_modules/.bin/domiro.cmd).Path
& $domiro --version
& $domiro --package-info
& $domiro --help
```

选择 Bun 时，改用 `node ./packaging/install.cjs ./archives 0.0.0-local.19 ./bun-tools bun`。也可用 Node 直接调用 `./bun-tools/node_modules/domiro/launcher.cjs --package-info`。两个管理器都用本地文件，脚本禁止安装期生命周期命令；Bun 对回环注册表的可选元数据请求可能报告连接被拒绝。以安装退出状态、包版本和实际命令结果为准。

教程中写 `domiro init ./my-desk` 的地方，使用局部安装时写 `& $domiro init ./my-desk`。检查 `--package-info` 返回的目标平台和版本：

- `distribution: core` 不提供私有 C/C++ 编译器；工具链候选包另有工具链锁摘要。
- `shaderTools: true` 表示包中带私有着色器编译器和验证器。可先用 `scene inspect --project ./examples/animated-uniform` 检查反射，再直接构建该示例。
- `releaseQualified: false` 表示该包尚未通过正式发布验收。

作者 CLI 从同目录 `engines.json` 按需获取并校验扩展：纯 JS/TS 行为用 `js`，含 Web Surface 的工程用 `web`。安装不下载扩展。导出应用携带所需的行为运行组件、许可通知以及适用的 CEF 运行文件，不带 CLI 或编译器，不依赖作者机器的扩展缓存，也不会在运行时下载引擎。

## 从源码构建 Windows 版本

适合修改框架的人。准备 Bun、CMake、Visual Studio 2022 的 x64 C++ 工具和 Windows SDK、Rust/Cargo 的 MSVC 工具链。面板使用锁定的 Taffy 依赖；首次构建前要能解析相应的 Cargo 依赖。构建脚本会在 PATH 或经 `vswhere` 查找 CMake。以下命令从仓库根执行，输出写入 `dist`；先退出正在使用这份输出的程序。

```powershell
bun install --frozen-lockfile --ignore-scripts
bun run typecheck
bun run build:cli
bun scripts/build-native.ts runtime-host player
node ./dist/domiro_cli.mjs --help
node ./dist/domiro_cli.mjs scene inspect --project ./examples/desk
node ./dist/domiro_cli.mjs build --project ./examples/desk --output ./local-desk
./local-desk/domiro-player.exe --check-manifest ./local-desk/app.manifest.json | Out-Host
```

`bun run typecheck` 使用仓库锁定的 TypeScript 7.0.2，严格检查 CLI、测试和开发脚本，不生成 JavaScript。它需要与开发机匹配的平台包，安装依赖时不要省略可选依赖。

`build:cli` 用 Bun 压缩 CLI 并生成 `domiro_cli.mjs`，不打包 Bun 或 TypeScript。开发期检查和[行为转译](behavior.md)统一使用 TypeScript 7.0.2。仅处理 `.ts` 行为时才查找或下载对应平台的原生转译器。导出后行为脚本已转为 JavaScript，不依赖 TypeScript。

上述数据工程可直接用 `node` 或 `bun --no-env-file` 执行模块；Windows 涉及授权或用户配置的命令用同目录的 `domiro.exe`，按[装配说明](../../packaging/README.md#装配打包安装验收)构建启动器。[原生构建脚本](../../scripts/build-native.ts)配置 CMake、构建 Release、调用 CTest 并复制可执行文件。`runtime-host` 提供无头控制，`player` 同时提供桌面播放、GPU 查询和离线出图。只有直接调试原始三角形、GLSL 或执行独立渲染器测试时，才另跑 `bun scripts/build-native.ts runtime`；不要把该调试程序放进发行包。生成 CLI 文件不会生成原生程序。不要在需要桌面隔离的机器上直接运行未知的 GUI 测试。

### 只构建指定原生目标

从 Visual Studio 开发者 PowerShell 使用下面的命令，可在独立目录生成 Player、Host 和面板检查器，不覆盖已有安装。这里特意关闭测试目标，便于只检查构建和清单；它不替代测试。

```powershell
cmake -S player -B ./out/player -A x64 -DBUILD_TESTING=OFF
cmake --build ./out/player --config Release --target domiro-player domiro-host domiro-native-panel --parallel 5
./out/player/Release/domiro-player.exe --check-manifest ./local-desk/app.manifest.json | Out-Host
./out/player/panels/Release/domiro-native-panel.exe --styles ./examples/property-motion/card.panel.json
```

`--styles` 输出来自实际面板解析器的属性值与获胜来源；它不会打开窗口。详见[面板样式](../reference/panel.md)。

### 按功能准备其余组件

| 功能 | 构建入口或前提 |
| --- | --- |
| JS/TS 行为 | Windows x64、Linux x64 的 `js` 扩展：`bun scripts/build-native.ts js-host` 构建随仓库提供的 QuickJS-ng 0.18.0 编译器和行为运行组件。 |
| Web Surface | Windows/Linux x64 桌面专用 `web` 扩展：含行为组件与独立 CEF 离屏宿主。无网页不启动 CEF；无头运行与 `scene render` 不渲染网页。 |
| C/C++ 行为 | `bun scripts/build-native.ts native-behavior` 构建原生行为工具；作者包还需[锁定的私有工具链和 SDK](../../packaging/README.md)。有系统 MSVC 不等于安装包具备跨项目编译能力 |
| Godot 着色器语言子集 | [从固定上游修订构建私有编译器](../../tooling/godot-shader/README.md)，准备同平台 `glslangValidator`；两者放到编译版 CLI 同目录。制作安装包时登记对应许可和 `shaderTools`。不需要给桌宠用户安装 Godot |
| GPU 输出 | 需要兼容的系统驱动和所选后端。Vulkan 专属能力不能靠 CPU 静帧验证；先检查每种[着色器宿主](../reference/README.md#渲染与着色器) |

Web Surface 使用目标平台（Windows 或 Linux x64）的预构建 stock CEF 158 二进制 SDK（当前 SDK 头文件版本 `158.0.7+g8900448+chromium-158.0.8127.108`）。Windows 用 MSVC 兼容工具链；Linux 用支持 C++20 的 GCC、GNU strip、pkg-config 和 GTK 3.24+ 开发包（本机服务授权框）。只构建 Domiro 的宿主、适配器和 SDK 自带的 C++ wrapper，不从 Chromium 源码构建浏览器。将路径指向解包后的 SDK 根目录：

```powershell
bun scripts/build-native.ts web-host --cef-root <CEF-SDK-根目录>
```

也可通过环境变量 `CEF_ROOT` 指定 SDK。默认组件安装目录为 `dist/js-host` 和 `dist/web-host`；可用 `--install-prefix` 指定单一扩展的输出。Windows Web 组件的安装输出还需要另外装配 SDK 的 Release 运行文件与 Resources，完整清单和打包步骤见[安装包说明](../../packaging/README.md#装配打包安装验收)。

支持[网页联网](../events.md#网页联网与本机服务)的源码使用 `domiro_web_v3`。请成套重建 CLI、Player、Host、行为组件与网页宿主并重新生成组件清单，不要用旧版的 `domiro_surface` 或行为组件替换其中单个文件。

以上以 Windows 为主。Linux 桌面还依赖 GTK、X11、Wayland 等平台组件；其窗口、输入与图形支持范围见[平台差异](../maintainers/roadmap.md#linux-后置)，不可直接外推 Windows 的结果。

## 修改后的检查顺序

1. 修改 CLI 解析和打包时，先运行 `bun run test:cli`，看清哪些测试需要配套二进制或显式启用。跳过不是通过。
2. 构建相关原生目标，使用同一套二进制重复最小工程。源码模式下可用 `bun cli/domiro.ts config schema application.id` 查纯配置，但它不能验证安装后的工具定位。
3. 对比初始场景、清单和实际 Run，尤其检查拒绝路径。只执行已审阅的示例；涉及 GUI、硬件或账户设置的测试应在隔离环境执行。
4. 准备分发时按[制作与离线验收](../../packaging/README.md)分别核对两个安装入口，区分平台包和独立应用。仓库的 [MIT](../../LICENSE) 不替代第三方许可。
