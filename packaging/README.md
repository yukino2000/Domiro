# Domiro 本地安装包

在仓库根目录执行。制作 tarball 需要 Node.js 和 npm；运行 CLI 需要用户已安装的 Node.js 22.16 或更高版本，或 Bun。平台包不分发 JavaScript 运行时。Windows x64 和 Linux x64 各用原生宿主制作和验证自己的包，Linux 要保留可执行位。包装脚本不会发布、安装全局依赖、拉取发布载荷或修改系统 `PATH`。

包入口的 `domiro -v` 和 `domiro --version` 只输出包版本。`domiro --package-info` 另以 JSON 返回目标平台、发行状态及工具链锁摘要（如果随包提供）。
`domiro -h` 和 `domiro --help` 输出相同的命令帮助并正常退出，可在安装后从任意目录验证。

## GitHub Release 免安装包

此路径独立于下方的 npm 平台包。使用含 CLI、Player、Host、两件着色器工具、声明文件与许可证的干净核心目录。在尚无 `engines.json` 和 `components` 的 `bin` 上执行：

```sh
node packaging/stage-portable.cjs <win32-x64或linux-x64> <核心目录/bin> <web-host安装目录> <已解压的CEF最小SDK目录>
```

`web-host` 提供一套可同时处理纯 JS 和网页项目的 QuickJS 编译器与运行库、Domiro 桥接程序和许可。两类工程共用 `bin/components` 的文件；`bundle:` 记录必须与清单中的类别及路径逐字匹配。普通 npm 打包不接受此来源。Linux tar.gz 要保留启动器与工具的可执行位。

使用与 `cef-archive.cjs` 记录的 SHA-256 一致的官方 minimal 归档。首次使用网页时，CLI 只从 `cef-builds.spotifycdn.com` 获取该归档，先校验大小及摘要，再调用系统 tar 提取指定运行文件和第三方声明，逐个复核后发布缓存。Windows 的 `domiro_surface.exe` 是上游 `bootstrap.exe`，自编译的桥接代码在随包的 `domiro_surface.dll` 中。Linux 使用上游未剥离的 `libcef.so`，请为解压、缓存及导出预留数 GB 空间，系统需有 `/usr/bin/tar` 和 `bzip2`。

## 装配、打包、安装、验收

包含 AgX 渲染器的 Windows 载荷应在 `notices` 中登记 `licenses/runtime-THIRD_PARTY_NOTICES`，内容与 [`runtime/THIRD_PARTY_NOTICES`](../runtime/THIRD_PARTY_NOTICES) 一致。Windows `domiro build` 导出包在根目录写入同一份 `runtime-THIRD_PARTY_NOTICES`，即使项目未启用 AgX。数值 LUT 已嵌入渲染器，不随包分发 Blender 配置或外部 LUT。
包含 Vulkan 后端的 Windows 包还应登记 `vulkan-headers`（Khronos Vulkan-Headers v1.3.296），指向同一份 `licenses/runtime-THIRD_PARTY_NOTICES`。重新构建 CLI，使导出的同名通知与平台包逐字节一致。SPIR-V 编译进 Player；目标机使用系统 Vulkan loader 和显卡驱动，不安装 Vulkan SDK 或着色器编译器。

1. 执行 `bun install --frozen-lockfile --ignore-scripts`，再用 `bun run typecheck` 做开发期检查。用 `bun run build:native` 构建原生程序，用 `bun run build:cli` 生成 `dist/domiro_cli.mjs`。CLI 压缩代码并保留初始化工程需要的声明文本，入口包用 `types` 指向 `behavior.d.ts`。Bun 和 TypeScript 都不内嵌，也不作为用户安装依赖。行为转译与开发期检查统一使用 TypeScript 7.0.2；只有处理 `.ts` 行为源码时才查找或按需下载对应平台的编译器，见[行为指南](../docs/guides/behavior.md)。

   在 `<payload>/bin` 放入 `domiro_cli.mjs`、`domiro-host`、`domiro-player`（后两项在 Windows 带 `.exe`）。Player 已包含离线出图和 GPU 查询，不要再放入开发调试工具 `domiro-render`。Windows 还需在 x64 MSVC 开发人员命令提示符用 `cl /nologo /O2 /MT /EHsc /std:c++17 /Fo:<scratch>\domiro-launcher.obj /Fe:<scratch>\domiro.exe packaging\domiro-launcher.cc` 生成并放入同目录的 `domiro.exe`。Linux 不放原生 `domiro` 启动器。默认原生构建不构建或下载行为引擎；额外动态库必须显式声明，不得从本机开发目录补找。实际目标机仍需核对系统动态依赖和显示适配。
2. 审核各组件的准确版本、完整许可文本、版权声明和源码义务。将审核后的文件放进 `<payload>/licenses`，通过 `<payload>/domiro.payload.json` 显式引用；不得用链接列表替代需附带的文本。仓库 `LICENSE` 与 `runtime-host/vendor/nlohmann-json.LICENSE` 分别用于 Domiro 和 nlohmann-json。按需下载的转译器在独立缓存中保留原包许可和第三方通知。以下是结构示意，方括号内不是可使用的版本或许可文件：

   ```json
   {
     "format": "domiro.payload/1",
     "target": "win32-x64",
     "version": "0.0.0-local.1",
     "notices": {
       "domiro": { "version": "[source revision]", "files": ["licenses/Domiro.txt"] },
       "nlohmann-json": { "version": "[vendored version]", "files": ["licenses/nlohmann-json.txt"] }
     },
     "behaviorHosts": [],
     "shaderTools": false,
     "extraLibraries": []
   }
   ```

   Linux 用 `"target": "linux-x64"`。额外动态库在 `extraLibraries` 各声明 `{"file":"bin/name.dll","component":"对应 notices 的键"}`；包会检查格式、架构和声明文件是否齐全，但不代替法务与依赖闭包审核。构建脱离安装包的应用时，应用模板必须另行收齐所需运行库和对应许可；安装包不保证模板已支持任意附加库。

   `behaviorHosts` 只接受 `"native"`（`domiro-native-behavior`；Windows 带 `.exe`）。私有 C/C++ 工具链候选包须声明此宿主。脚本编译器、行为或 Web 扩展组件以及扩展许可不属于基础载荷。

   **带着色器的作者安装包**：将 `shaderTools` 设为 `true`。在 `bin/` 成对放入 `domiro-godot-shader`、`glslangValidator`（Windows 带 `.exe`），不能只靠本机 PATH。按[私有编译器说明](../tooling/godot-shader/README.md)从固定修订构建，使用配套的 glslang 工具与许可。在 `notices` 中增加以下两项，`version` 必须对应实际二进制：

   | 键 | `files` 必含的文件（各路径以 `licenses/` 开头） |
   | --- | --- |
   | `godot-shader` | `Godot-LICENSE.txt`、`Godot-Grisu2-LICENSE.txt`、`Godot-Unicode-LICENSE.txt`、`Godot-Apache-2.0-LICENSE.txt` |
   | `glslang` | `glslang-LICENSE.txt` |

   `domiro --package-info` 报告该开关。新版 `smoke.cjs` 会用安装后的 CLI 反射 [animated-uniform](../examples/animated-uniform)，用两种扩展名生成片段并交给随包的验证器生成 SPIR-V，另查纯数据成品未复制这两个开发工具。关闭此开关的包仍可处理普通数据项目，不具备上述编译能力。它与是否附带 C/C++ 工具链是两个独立选项。

   **为发布配置扩展**：向 `pack.cjs` 传入 `--engines <catalogue.json>`，把审核后的清单原样放到平台包的 `bin/engines.json`。清单文件不要放入 `<payload>/bin`；薄包也不包含它。清单的 `version` 为 `1`，`platforms` 至少含本平台（`win32-x64` 或 `linux-x64`）；该平台下分别用 `"js"`、`"web"` 声明可用扩展。每项的 `files` 提供该平台的 `domiro-behavior[.exe]`、一个同名约定的运行组件（`domiro-behavior-runtime.dll` 或 `libdomiro-behavior-runtime.so`），以及至少一份 `licenses/domiro-behavior/` 下的许可通知。文件声明包含 `path`、HTTPS `url`、字节数 `size` 和 `sha256`；发布清单不允许 `file:`。

   **仅用于本机离线验收**：版本为 `0.0.0-local.*` 的包可同时传入 `--engines <catalogue.json> --allow-local-engine-mirror`，显式允许指向本机镜像的绝对 `file:///…` URL。文件大小和 SHA-256 仍须在清单中预先固定；打包不读取镜像，作者 CLI 在取回文件时验证。其他版本不能启用此选项；不要分发此类验收归档。

   打包与安装时均不访问清单 URL；未传 `--engines` 时不包含清单。作者 CLI 按需获取一种扩展：纯 JS/TS 行为用 `js`（Windows/Linux x64 的 QuickJS-ng 0.18.0）；使用 Web Surface 的项目用 `web`（Windows/Linux x64 桌面，含同代行为组件与 stock CEF）。导出应用携带经校验的运行组件、许可，以及 `web` 所需的 CEF 宿主、运行文件与资源，不带作者 CLI 或行为编译器。运行不下载扩展，也不依赖作者机器上的扩展缓存；无 JS/TS 绑定不创建行为 VM，无 Web Surface 不启动 CEF。

   `bun scripts/build-native.ts js-host` 默认安装到 `dist/js-host`。`bun scripts/build-native.ts web-host --cef-root <CEF-SDK-根目录>` 默认安装到 `dist/web-host`，可改用 `CEF_ROOT` 或用 `--install-prefix` 指定单一组件的安装目录。Windows Web 构建用 MSVC 兼容工具链及预构建的 Windows x64 CEF 158 二进制 SDK。构建生成 `domiro_surface.dll`，安装阶段将 SDK 的 `bootstrap.exe` 安装为 `domiro_surface.exe`，并安装 CEF 的 `LICENSE.txt` 和 `CREDITS.html`；它不复制其余 CEF 运行文件。另从同一 SDK 向 Web 扩展目录装配以下文件，保留 `locales/` 子目录：

   | SDK 目录 | 复制到 Web 扩展的文件 |
   | --- | --- |
   | `Release/` | `libcef.dll`、`chrome_elf.dll`、`d3dcompiler_47.dll`、`dxcompiler.dll`、`v8_context_snapshot.bin`、`vk_swiftshader.dll`、`vk_swiftshader_icd.json`、`vulkan-1.dll` |
   | `Resources/` | `chrome_100_percent.pak`、`chrome_200_percent.pak`、`icudtl.dat`、`resources.pak`、`locales/en-US.pak`、`locales/zh-CN.pak` |

   Linux x64 使用同版本 linux64 minimal SDK、CMake、GNU strip 和 glibc 2.34+。安装步骤直接产出 `domiro_surface`、剥离调试符号后的 `libcef.so`、`libvk_swiftshader.so`、`libvulkan.so.1`、`vk_swiftshader_icd.json`、`v8_context_snapshot.bin` 以及上表的六份 Resources。以安装后文件生成清单。保留宿主可执行权限；不安装 setuid helper，不禁用沙箱。需允许非 root 用户命名空间，用户主目录所在文件系统需允许创建并执行私有临时快照（`.domiro-cef-*`），并预留整套运行文件大小的可用空间。

   完整运行时库存由 [`engine-catalogue.cjs`](engine-catalogue.cjs) 验证。审核实际 CEF SDK、[QuickJS-ng 来源](../js-host/vendor/ORIGIN.txt)、各扩展的完整第三方通知与适用再分发义务。用 `bun scripts/pack-engine.ts win32-x64 <新目录> <HTTPS基础URL> --js dist/js-host --web dist/web-host` 生成扩展文件和 `engines.json`；Linux x64 用 `linux-x64` 和对应 Linux 构建目录。只发布一种扩展时只传对应的 `--js` 或 `--web`。基础包只通过 `--engines` 接收清单，不携带扩展文件。
3. 打包成同版本 `domiro-<version>.tgz` 和 `domiro-<os>-x64-<version>.tgz`（npm 中的平台包名是 `@domiro/<os>-x64`）：

   ```text
   node packaging/pack.cjs <payload> <tarball-dir>
   node packaging/install.cjs <tarball-dir> 0.0.0-local.1 <empty-npm-prefix> npm
   node packaging/install.cjs <tarball-dir> 0.0.0-local.1 <empty-bun-prefix> bun
   node packaging/smoke.cjs <tarball-dir> 0.0.0-local.1 core --node-dir <Node绝对目录>
   ```

   `install.cjs` 写入同一事务的两个本地 tarball 依赖，npm 开启离线模式，Bun 使用新的本地缓存与回环地址注册表；两个入口均禁用生命周期脚本。可在真正断网环境重复。薄包使用 npm/Bun 的本地 bin shim，CLI 与宿主、渲染器在平台包 `bin/` 同目录；薄包单装会报告缺失的目标包。`domiro --package-info` 显示实际安装版本、平台及状态。手动运行入口：`<prefix>/node_modules/.bin/domiro`（PowerShell 可用 `.../.bin/domiro.cmd`，Bun 项目可用 `bun run domiro`）。`smoke.cjs` 用空前缀分别安装并从真实 shim 运行初始化、检查和原生 TGA 渲染，覆盖无私有工具链拒绝路径。

   可直接用已安装的运行时执行平台包的 `bin/domiro_cli.mjs`，例如 `node <平台包>/bin/domiro_cli.mjs --help` 或 `bun --no-env-file <平台包>/bin/domiro_cli.mjs --help`。Linux 的薄包启动器使用运行它的 Node.js 或 Bun。Windows 薄包调用平台包 `bin/domiro.exe`；它只在绝对 `PATH` 目录中搜索运行时，优先使用受支持的 Node.js，无可用 Node.js 再选 Bun，不搜索调用方当前目录，然后执行旁边的 `.mjs`。CLI 在自身的 `bin` 目录定位原生程序，不从调用方的 `PATH` 查找它们。

   Windows 上，引擎管理、预览信任、运行注册和事件授权等依赖用户配置的命令应通过 `domiro.exe` 运行。启动器从 Win32 获取系统目录并设置 `DOMIRO_SYSTEM_DIRECTORY`；只在开发时直接调用 `.mjs` 才需要显式指定该目录。信任与授权操作使用系统 Windows PowerShell 5.1 的 `Add-Type`，主机策略禁止它时会拒绝操作，不会绕过检查。

   Windows 信任助手按登录令牌对应的 SID 查找系统登记的用户目录，在其 `AppData\Local` 下创建隔离的临时编译目录，不依赖调用者传入的 `USERPROFILE` 或 `LOCALAPPDATA`。该位置不存在或未通过路径及权限检查时，操作会失败。

   新制作的入口包以 `optionalDependencies` 声明同一精确版本的 Windows/Linux x64 平台包；包管理器按平台包的 `os`、`cpu` 选择。测试注册表需同时提供入口包和匹配的平台包，用户项目仅需 `npm install domiro` 或 `bun add domiro`，不要省略可选依赖。上述双 tarball 方法用于没有注册表的离线目录。冻结的 `.5` 不具备自动解析声明；这些本地候选仍保留 `private: true`，未获准公开发布。

## 作者字节码缓存

只有安装在作者 CLI 同目录的固定名称 helper 可预热缓存。它以已编译的绝对 `app.manifest.json` 为输入，校验打包源码与运行组件的摘要；不从作者工程、清单、环境或 `PATH` 查找编译器。缓存绑定源码摘要、组件摘要及运行时指纹；缺失、不兼容或无效缓存会回退到经校验的打包源码，冷运行不要求 helper。不要在应用或工程中分发本机缓存。

## 历史 Bun/WebKit 再分发材料（仅适用于内置 Bun 的旧归档）

历史候选使用 Bun Windows `1.4.4+38afee6c8`、Linux `1.3.13+bf2e2cecf`。当前平台包不包含 Bun；以下保留的源码包和许可文本是历史归档可核验的输入，不是完整对应源码、可重链接包或发布许可结论。

1. [`bun-relink-inputs.json`](bun-relink-inputs.json) 锁定 Bun 原始可执行文件、发行 ZIP、完整 Bun 提交和对应 patched WebKit 提交。Windows 使用 `d6375c72affe0f70222cdcb45012b10f0bf3a9d5` 的 `windows-amd64-lto`（ThinLTO，Nehalem）；Linux 两种 glibc 构建均使用 `4d5e75ebd84a14edbc7ae264245dcd77fe597c10`，但直接下载的标准 ZIP 对应 `linux-amd64-lto`（full LTO，Haswell），验收镜像内的 baseline 则对应 `linux-amd64-baseline-lto`（full LTO，Nehalem）。两种 Linux 二进制的 `--revision` 相同，不能据此互换。两个 Bun 提交的树没有 Git 子模块；Linux 许可说明里的旧子模块命令不是当前构建配方，应按锁定的 CI 配置和 `scripts/build/deps/` 取料。上游预构建静态库不等于对应源码。
2. 离线检查：将原始 Bun ZIP 放入 `<inputs>/upstream/`，解压到 `<inputs>/`（保留 ZIP 内的路径），将该 Bun 提交的 `LICENSE.md` 和 LGPL 2.0 正文放入 `<inputs>/licenses/Bun.txt`、`<inputs>/licenses/LGPL.txt`。运行 `node packaging/verify-bun-relink.cjs <win32-x64|linux-x64> <inputs>`；验收镜像对应 `node packaging/verify-bun-relink.cjs linux-x64 <inputs> baseline`。实际校验原始字节，不运行二进制；如提供 fork 的 JSC/TinyCC 许可或 WebKit/ICU 归档，也检查这些输入（准确路径见清单）。`localInputsVerified` 表示本地输入与锁一致，不表示源码已收齐或可重链接；仍须记录 Domiro 提交、编译命令和每个分发 CLI 的摘要。
3. 两个平台的 `bun:ffi` 均使用内置 TinyCC：官方二进制含与各自配方一致的 `tcc <短提交>` 字符串，并在禁用 `PATH` 后通过了检查 `__TINYC__` 的 C 编译和调用。两个 fork 归档、Bun 的 `tcc.h.patch`、编译配方和 LGPL 2.1 正文已锁定。仍需单独列出 TinyCC 对应生成配置与链接输入；按实际链接结果清点其余静态组件和嵌入 polyfill，补齐许可、版权与 NOTICE，Windows 包括 libuv。
4. 为相应 LGPL 版本选择并审核交付安排：显著使用通知、许可正文、对应库源码及实际可重链接的对象或源码、必要数据/工具和说明（或由审核人确认的等效交付方式）。以干净环境实测修改 WebKit 后重链接 Bun，并以重链接后的运行时重建 Domiro 独立 CLI、运行 `--help` 和交付烟测；留存产物摘要和日志。由发布审核确认获取路径及条款，不能只引用上游 README。

本机 `dist/provenance/release-archives/upstream/` 已缓存上述三个 WebKit 预编译链接归档及两个 ICU 源码归档，共 1,773,643,837 字节。三份 WebKit 与 ICU 78.3 按清单 SHA-256 校验；ICU 75.1 按上游 `SHASUM512.txt` 的 SHA-512 校验。本步未解包、编译或重链接；这三份 WebKit 不是对应的完整源码。

归档与源码证据分别放在本机两个目录时，可在上述校验命令后追加 `--archive-cache dist/provenance/release-archives`。它在指定目录的 `upstream/` 中按所选平台和 lane **要求** WebKit 与 ICU 两项存在且摘要一致；原始 Bun ZIP、解压出的 Bun 可执行文件及许可仍从 `<inputs>` 检查。不加该参数保留单目录行为（归档可缺，但如存在则必须匹配）。输出 `cachedArchivesVerified` 单独标明这两项的状态；它为 `true` 仍不代表原始 Bun 发行输入完整，更不代表完成重链接。

在上述材料和证据齐备并审核前，包维持 `releaseQualified: false`，只供本地验证。

### 本地源码归档缓存

```text
node packaging/bun-source-kit.cjs fetch
node packaging/bun-source-kit.cjs verify
```

默认输出 `dist/provenance/bun-source-pins/{win32-x64,linux-x64}/`；可指定另一个 `dist/` 下的缓存目录，第四个参数可限制为单个平台。`fetch` 只访问清单内的固定 HTTPS URL，下载流按文件限时和限长、校验 SHA-256 后才写入最终路径；不会覆盖已有文件。现存文件不符时停止，先隔离坏文件再重试。`verify` 完全离线，任一必需文件缺失或被改动会失败。仓库归档保存上游原始字节，不解包、不重新压缩。GitHub API 的 commit signature 状态与本地归档 SHA-256 是不同证据：没有独立验证签名或把归档散列当作上游签名。

若 Node 直连 GNU 返回 403，可用本机 HTTPS 下载工具获取 `https://www.gnu.org/licenses/old-licenses/lgpl-2.0.txt`，以原始字节分别放入两个平台的 `licenses/LGPL.txt`，再运行 `fetch`；脚本会按同一个锁定摘要校验，不能用内容相近的镜像文本替代。

这个缓存不取 WebKit 源码、WebKit 静态库或 ICU 归档。下一步需要校验精确 patched WebKit 树及生成输入，分别取得 Windows `windows-amd64-lto` 的 COFF/ThinLTO、ICU 78.3 与受许可约束的 SDK/CRT 输入，以及 Linux `linux-amd64-lto` / `linux-amd64-baseline-lto` 的 full-LTO 静态库和 ICU 75.1。还缺 Windows Bun Rust/C++ 对象、依赖归档和最终 LLD 链接响应文件；Linux 缺 `libbun-profile.a`、`bun-zig.o`、依赖归档、Ninja 链接命令及实际构建镜像/sysroot，或两平台等效的可验证源码重建方案。保留修改库后的重链接、Domiro 重编译和实际交付冒烟结果。

## 私有 C/C++ 工具链和行为 SDK

核心包附带 SDK 源码，但明确没有编译能力；不会回退到系统编译器。可选 `node packaging/pack.cjs <payload> <tarball-dir> --toolchain-lock-sha256 <reviewed-sha256>` 接受私有 C/C++ 工具链候选包：这仍是 `releaseQualified: false`。候选包还须为 `clang`、`lld`、`sysroot`、`cxx-runtime` 提供完整通知。没有审核过的工具链、完整通知及实际目标机证据时，不生成所谓合格发布包。

### 从锁定的上游资产装配 Zig 候选包

在本机目标上将下列原始文件放入同一 `<cache>`。装配器自身不联网，先核对内置的上游 SHA-256，再解压工具、归档通知并生成工具链文件摘要；需要宿主 `tar`，Windows 使用支持 ZIP 的 `tar.exe`。

| 平台 | [Zig 0.14.1](https://ziglang.org/download/) |
|---|---|
| Windows x64 | `zig-x86_64-windows-0.14.1.zip` |
| Linux x64 | `zig-x86_64-linux-0.14.1.tar.xz` |

两个平台还需 LLVM 19.1.7 的原始许可文本：将 [Clang](https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-19.1.7/clang/LICENSE.TXT)、[LLD](https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-19.1.7/lld/LICENSE.TXT)、[LLVM](https://raw.githubusercontent.com/llvm/llvm-project/llvmorg-19.1.7/llvm/LICENSE.TXT) 分别保存在 `<cache>/Clang-19.1.7-LICENSE.txt`、`<cache>/LLD-19.1.7-LICENSE.txt`、`<cache>/LLVM-19.1.7-LICENSE.txt`。

```text
node --test packaging/assemble-zig.test.cjs
node packaging/assemble-zig.cjs <payload> <cache>
node packaging/pack.cjs <payload> <tarball-dir> --toolchain-lock-sha256 <assembler-output-sha256>
node packaging/smoke.cjs <tarball-dir> 0.0.0-local.1 toolchain-candidate --node-dir <Node绝对目录>
```

使用步骤 1–2 的载荷，`behaviorHosts` 必须声明 `"native"`。装配写入 `toolchain/`、`toolchain.lock.json`、`licenses/private-toolchain/` 及更新后的载荷清单；重复装配用新载荷目录。`driver: "zig"` 的锁使用集成的 Clang/LLD、随 Zig 发布的 `lib/` 和逐文件摘要。编译时仅调用包内 Zig，用隔离缓存及显式 `ZIG_LIB_DIR`；Linux 模块目标为 glibc 2.28 ABI，Windows 为 x86_64 Windows GNU ABI。系统库的实际运行环境仍须满足目标基线。

帧行为构建器 `buildNativeFrame(packageRoot, absoluteOutput, absoluteSources)` 使用锁定的 Zig 和 `sdk/include/domiro_frame_behavior.h`。编译器使用校验后的头文件快照和 `DOMIRO_FRAME_BUILD_MODULE`，产物供帧宿主查询 `domiro_frame_behavior_query`。构建器从已经过摘要校验的头文件报告 `sdkAbi`；原生作用域 `capabilities` 或原生公开事件发布需要 ABI 4，原生属性授权支持 ABI 3/4，不使用这些功能的帧模块仍可使用 ABI 2。构建只链接 DLL/SO，不加载，不回退到系统编译器，也不接受调用方传入编译或链接参数。

候选烟测从 npm 与 Bun 的隔离安装中，以只含显式 Node.js 目录的 `PATH` 检查私有编译与原生加载，并用本机 Player 输出一帧脱离 CLI 的视觉成品。装配附带上游资产来源、Zig、目标 libc 和 C++ 运行库通知；不替代实际交付组件的完整许可审核。输出保持 `releaseQualified: false`。

### 手工组装 Clang/LLD 候选包

在 `<payload>/toolchain.lock.json` 指定：

| 键 | 要求 |
|---|---|
| `format`, `target`, `triple`, `sdkAbi` | `domiro.toolchain/1`；与平台包一致；Windows `x86_64-w64-windows-gnu` 或 Linux `x86_64-unknown-linux-gnu`；`1` |
| `versions` | `clang`, `lld`, `sysroot`, `cxxRuntime` 的准确版本/构建标识 |
| `compiler`, `linker` | 同一目录下相互独立的本机 Clang 驱动和 LLD 的相对路径；Windows 含 `.exe` |
| `sysroot`, `resourceDir` | 私有 sysroot 及 Clang resource 目录。resource 必含 `include/stdint.h` |
| `headers` | `c` 和 `cpp` 为按顺序列出的明确目标 include 路径数组；C++ 含其标准库目标头 |
| `link` | `c`, `cpp`, `loader` 各含 `before`/`after` 两个按链接顺序排列的文件数组。`cpp` 包含 C++ 运行库；`loader` 为独立可执行程序，Windows 需选对应 `wmain` 的 CRT 启动对象，Linux 显式链接所需的 libc/dl ABI。优先静态 C++/编译器运行库。 |
| `files` | `toolchain/` 中每个普通文件（编译器依赖、启动对象、目标头、静态/导入库等也在内）的 `相对路径: sha256` 清单。包会拒绝软链接；在装配阶段处理别名。 |

相对路径用 `/`。从独立渠道取得经审核的工具链锁摘要；不要用未经审核文件的自报摘要替代它。编译使用私有绝对路径、清除外部编译器环境、关闭默认配置/头文件/链接库搜索。锁检查验证库存和摘要，不替代二进制安全性或工具链许可审查。

```text
node packaging/smoke.cjs <tarball-dir> 0.0.0-local.1 toolchain-candidate --node-dir <Node绝对目录>
domiro native smoke
domiro native build <new-module.dll-or-so> <file.c-or-cpp> ...
```

`native build` 只编译、链接指定源文件，不运行产物。SDK 使用版本化 C 查询函数表，所有权不跨模块。`domiro native smoke` 用私有工具链编译并装载包内 C/C++ 计数器，验证独立状态，但不是完整发布证明。

一般 ABI 驱动可由 `cmake -S packaging/sdk -B <build-dir>` 和 `cmake --build <build-dir> --config Release` 构建，再由 `cmake --install <build-dir> --config Release --prefix <payload>` 安装到 `bin/`。`domiro-native-behavior --stdin-v1` 读 UTF-8 JSON `{"library":"<absolute-path>","initial":11,"deltas":[7,-8]}`，成功输出 `{"values":[18,10]}`；请求最多 65,536 字节与 4,096 次步进，初值和增量是有符号 32 位整数，加载或回调失败非零退出。该驱动不是生产 RunHost 的帧调度器；原生模块以当前 OS 用户权限运行，不提供沙箱。`-DDOMIRO_SDK_DEV_SMOKE=ON` 可用开发编译器生成两个例程模块，仅测试 ABI，不代表私有工具链合格。

### 复现已冻结的 `.5` 本地候选

`0.0.0-toolchain.5` 是开发验收件，不是公开发布版。薄包两平台逐字节相同；下面是本次核对的原始 `.tgz`，不是解包后再替换运行库所得：

| 文件 | 字节 | SHA-256 |
|---|---:|---|
| `domiro-0.0.0-toolchain.5.tgz` | 1,678 | `ada0d7fb447b13c58113f5cd1dc54df5c458fe2d9b84a2565cba620c5b4ee9aa` |
| `domiro-win32-x64-0.0.0-toolchain.5.tgz` | 136,661,410 | `e59063995348d0f7dabeb2f00d59a18da1a6a078ffa2a2b4c6ae26298a81dfb3` |
| `domiro-linux-x64-0.0.0-toolchain.5.tgz` | 123,167,846 | `3aab896a8eaeb0da05c24c1d9da2fbf898d51306ae9339e9ac4bf41647c4be6a` |

归档在 `dist/toolchain-cache/win-mixed-5/tarballs` 和 `dist/toolchain-cache/linux-mixed-tarballs`。它们保留当时的版本和行为；如需复现历史记录，使用同一时期的验收脚本和上述原始归档，不替换安装后的组件。不要将旧包用于下方的直接启动验收。散列不是签名，`releaseQualified` 仍为 `false`。

`.5` 冻结后才加入的 `runs status --resources` 和骨骼片段的暂停/定位/变速不在这些归档中。验证新功能请使用同批构建的 CLI、宿主和播放器，不要替换冻结安装中的文件。

**Linux 历史候选复核。** 以下配方针对使用内置 JS 运行时的切换前归档，必须使用同一时期的脚本与归档，不适用于当前基础包。使用 `scripts/clean-behavior-consumer.Dockerfile` 的 `original-consumer` 目标，提供归档的 `toolchain` 构建上下文，以及 `DOMIRO_CLEAN_BEHAVIOR_VERSION`、`DOMIRO_THIN_SHA256`、`DOMIRO_LINUX_SHA256`。原验收在断网环境分别使用 npm 和 Bun 安装并构建静态、JS/TS、C++、混合四种夹具；消费者仅接收成品并在私有 Xvfb 中核对像素、混合步事件与注销。首次源码预览使用 `original-author` 和 `python scripts/linux-original-preview-smoke.py <original-author 镜像标签>`。容器证据不代替实体 Linux 桌面验收。

### Windows Vulkan 候选 `.16` 本机复核

可用归档及两份已有安装位于 `dist/toolchain-cache/win-vulkan-16-c/{tarballs,npm,bun}`。同目录 `evidence.json` 锁定归档、组件和工具链；两份 `install-log.json` 记录由本地 tarball 执行的 `--offline --ignore-scripts` 安装，不是按包名从公网安装。归档 SHA-256 分别为入口 `0c587592276342f835f96884514173419393fb4f72456fbb60bef48d1d44fcc3`、Windows 平台 `d596b6b4536fe8b2b4e0bbf04e06916cb17989d9c5b07cd9bb0f74af47bf4dfd`。

用两份已有安装在空工具 `PATH` 下复核：私有工具链各自从零编译 SDK 计数器 C 与 C++，打包的 `domiro-behavior --compile-v1` 从同一 JS 源生成相同字节码；静态工程首次构建、删源、通过 manifest 检查并由 Player 离屏渲染，两个 320×240 TGA 的 SHA-256 均为 `1277fddf29111c30606eeeeb35728e195224db16a82e41f423ffb8f952a97657`。静态包没有 CLI、工具链或 JS VM；AgX/Vulkan 通知与安装包一致。该记录没有重新安装，也不验证当前帧 ABI、行为预览或干净目标机，不改变 B05/T13 状态。Linux `.5` 的归档摘要亦已复核；Linux 执行证据仍为历史记录。

### Windows 原生帧动作候选 `.7`（仅本地）

归档位于 `dist/toolchain-cache/win-frame-action-7/tarballs/`；入口与 Windows x64 平台归档 SHA-256 分别为 `0b17850ee1bf73e7d77acb5e18009c4d3dcd23ce5ff7a3ebec8f232ff362b3bd`、`5e3559ec68cb791b1bc511cd6527e10489c4f88afe30a629b209661f5c276ce3`。可用 `node packaging/install.cjs <tarballs目录> 0.0.0-toolchain.7 <新目录> npm` 或将 `npm` 换为 `bun` 安装本地归档。没有向公共注册表发布。

帧 SDK 为 ABI 2，旧的帧 DLL 从源码重编；计数器 SDK 仍为 ABI 1。该候选的工具链锁 SHA-256 为 `15309532fb6e88bf5cad1176576172a20c045f53cbdfaf592d3fe4b0cc657998`。

### 直接构建与运行

用配套的当前工具执行 `domiro build`、`domiro scene preview` 或 `domiro run <成品目录> --desktop`。独立 Player 不需要 Node.js、Bun 或作者 CLI；Windows 可双击启动，也可传 `--standalone <绝对 app.manifest.json 路径>`。`--check-manifest` 只核对清单与打包程序，不运行代码；打包内容的摘要和 ABI 校验仍然生效。Web Surface 适用于 Windows/Linux x64 桌面；同一 Run 使用一个 CEF 宿主管理多个离屏页面，CPU 帧由 Player 上传，页面桥只异步向 Run 发消息。应用不是原生代码沙箱：只运行自己审阅或来源可靠的项目与成品，原生代码具有当前 OS 用户权限。

## Windows x64 历史验收与可选的干净消费者复核（T13/B05）

本节的作者侧脚本针对切换前归档；复查历史结果时使用同一时期的脚本与归档。当前基础包的静态和 C/C++ SDK 验证请使用上面的 `packaging/smoke.cjs`。可选的干净消费者复核还需已有的可丢弃 Windows x64 来宾、可见桌面、无管理员权限的账号、断网和只读传入介质。只运行本仓库审阅过的验收夹具。

当前 player/host 还依赖 x64 VC++ Redistributable（`MSVCP140.dll`、`MSVCP140_2.dll`、`VCRUNTIME140.dll`、`VCRUNTIME140_1.dll`）。由操作方提供已有官方运行库的来宾；无需 Visual Studio 或 SDK。探针检查系统 DLL，未将开发机的 DLL 加入应用。

**作者侧（断网）**，从仓库根目录运行：

```powershell
node scripts/windows-clean-author.cjs prepare <新工作目录> <归档目录> <版本> bun <入口包SHA256> <平台包SHA256>
node scripts/windows-clean-author.cjs export <工作目录> static
node scripts/windows-clean-author.cjs export <工作目录> script
node scripts/windows-clean-author.cjs export <工作目录> native
```

`prepare` 校验两份归档后离线安装到独立目录，检查私有工具链和 SDK，不从 `dist/` 补拷工具。用另一个工作目录及 `npm` 参数复查另一入口；构建时不会执行编译出的模块。

**消费者侧（断网）**，仅传入 `transfer/`；不要传入 `source-*`、作者工具、配置或令牌。通过独立可信渠道比较脚本和三个 `*.sha256.json` 的 SHA-256（作者导出打印摘要）；散列绑定字节，不代替发布者签名。策略要求签名时，核对已认可的 Authenticode 发布者并停止处理 `NotSigned`/签名不匹配的产物；不得关闭系统保护。此本地候选不宣称签名。用同一未提权用户在经审阅的 `transfer/` 内运行：

```powershell
# 先用 Get-FileHash 比较脚本及 ledger 与独立渠道收到的预期 SHA-256。
.\windows-clean-consumer.ps1 Inspect static <预期静态-ledger-SHA256>
.\windows-clean-consumer.ps1 Observe static <预期静态-ledger-SHA256>
.\windows-clean-consumer.ps1 Observe script <预期脚本-ledger-SHA256>
.\windows-clean-consumer.ps1 Observe native <预期原生-ledger-SHA256>
```

`Inspect` 只做文件库存、摘要闭合与清单检查；静态包和原生包的库存不允许 JS VM。`Observe` 完成同样的预检后直接启动相应成品。不要用离线静态 TGA 代替行为执行证据。

探针以本地命名管道检查 `ready`，等待四秒后停止并核对注销。观察实际窗口：静态模型始终在左；JS 的上方模型左→右，TS 的下方模型右→左；原生模块驱动的模型左→右。`-DeveloperPreflight` **仅**允许宿主机执行 `Inspect`，不能作为干净来宾验收。
