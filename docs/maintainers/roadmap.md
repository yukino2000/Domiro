# 开发路线图

[维护首页](README.md) · [验证手册](testing.md) · [当前行为 API](../reference/behavior.md)

这里记录尚未完成的开发和发布工作。跨屏、真实登录和安装验收见[验证手册](testing.md)。

## Windows 与通用运行时

JS/TS 和 C/C++ 的应用级程序、模型挂载与位置只读选项已纳入[行为接口](../reference/behavior.md)。后续新增能力仍按[语言对等原则](architecture.md#行为接口语言对等)设计，用[纯原生、纯脚本和混合项目](testing.md#行为与性能)分别验证。

## Linux 后置

保留原生 X11 和 Wayland 目标，暂不把 Windows 的验证结果外推到 Linux。已知差异见[工程校验](../../cli/app-pack.ts)：

- 普通主表面内嵌面板的根位置有受限路径，不能据此推断完整面板变换可用。
- 节点局部指针输入和 `canvas_item` 的 Player 宿主仍要求 Windows。
- Web Surface 的 stock CEF 宿主只提供 Windows x64 目标；这不限制纯 JS/TS 行为的 Linux x64 扩展。

恢复平台工作时，先按相同作者工程核对这些入口，再分别验证[窗口、显示恢复与输入](testing.md#桌面与输入)及[登录启动](testing.md#发布与登录)。GTK 已有的启动设置和断线诊断不按缺失功能重新立项。

## 发布前仍需完成

- 按[安装包说明](../../packaging/README.md)审核实际随包交付的组件、完整许可与通知，以及适用的对应源码和重链接义务。内置 Bun/WebKit 的旧版归档另有[历史输入清单](../../packaging/bun-relink-inputs.json)，不作为当前 JavaScript CLI 的发布输入。
- 在同一候选版本核对 npm 与 Bun 的离线安装、在自备 Node.js 22.16+ / Bun 下运行 CLI、从经审核的本机镜像首次获取扩展，以及无作者工具环境下的独立成品。已有本地安装或离屏用例不能单独证明可正式发布。
