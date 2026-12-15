# JS/TS 与 C/C++ 行为接口

行为用来决定**什么时候**做事；位置、规模、颜色的固定轨迹通常放进[属性动画](actions.md)。JS/TS 和 C/C++ 不需要额外的代码执行批准。框架接口仍按当前模块的能力检查对象、属性、动作和本地事件，对外事件票据另有限定。**只运行可信项目；原生模块以当前系统用户权限运行，框架能力声明不是系统沙箱。**

两种语言面向同一套应用能力，实际声明方式和限制分别列在下方。参见[双语言使用示例](../guides/behavior.md)。

## JS/TS 挂载声明

`behaviors:{modules,fixedStep?}` 中 `modules` 为 1–64 项，场景实例与独立 program 合计最多 64。`fixedStep:{dt,steps}` 默认 `dt=1/60` 秒、`steps=1`；显式填写两字段，`dt` 为 `(0,1]` 秒，`steps` 为整数 `1..120`，预览使用该步数；不是图形帧数。与 nativeFrame 同时启用须 `dt=1/60`。

| 挂载 | 作者输入 |
|---|---|
| 独立应用程序 | `{program,module,capabilities?}`；`program` 为唯一 `[A-Za-z0-9_.-]{1,128}`，不能与场景实例重名。工厂收到 `self === null` 与空 `refs`，不能绑定模型引用。 |
| 模型行为 | `{model,module,refs?,capabilities?}`；`model` 为唯一实际场景实例 ID，`refs` 为确切、互不重复的其他场景实例 ID。 |

`module` 为工程内 `.js` / `.ts`（不含 `.d.ts`），源码值须为工厂函数表达式。工厂可返回 `fixedUpdate` 函数、含可选 `fixedUpdate` / `onEvent` 的对象，也可只注册监听器并返回 `undefined`。回调同步返回 `undefined`，不要启动 Promise 作业或保留 `scene` 的借用会话。Windows x64、Linux x64 的行为脚本由按需加载的 QuickJS-ng 组件运行，不提供系统 I/O 或 Node/Bun 等宿主模块。引擎的语言内建不是平台 API 承诺；脚本能力、确切回调签名、值与投递规则见[事件及 JS SDK](../events.md)。

### 按需给权限

| `capabilities` 键 | 选择器与限额 |
|---|---|
| `events` / `actions` | 各最多 16 个已声明的公开类型/工具名，不支持通配；分别控制应用内接收和工具调用，不允许据此发布事件。 |
| `positions` | 唯一显式值 `"read"`（只读）；否则模型行为受宿主句柄与写入所有权约束，不自动得到全场景访问。 |
| `localEvents` | 最多 16 个唯一 `{panel,node,type}`；节点必须确切匹配 `entry.change`、`entry.submit`、`button.press` 或 Windows 主动选入的 `pointer`。公开、本地、框架事件合计最多 16 种不同类型。 |
| `properties` | 显式时 1–16 条 `{target,access}`；`access` 为 `read/write/readWrite`。除轨道选择器外，脚本还可选 `{panel,node,property:"text"}`（最多 512 UTF-8 字节）和 Windows [场景输入组件](../events.md#windows-场景输入)的 `{component,property:"rect"}`（四项整数）。二者均不是动画轨道。 |
| `uiText` | 显式时 1–16 个唯一 `{panel,node}` 搜索作用域。绑定只供所授权的子树检索和定位，匹配是不透明、挂载限定的值，不是读取全部文本或系统选区。 |
| `frameworkEvents` | 显式时 1–16 个选择器；可选动作、播放、面板、连接变化、项目声明的 `message.<type>`，以及按显示面声明的 [Windows 场景输入](../events.md#windows-场景输入)。 |
| `projection` | 1–16 条精确 `{viewport,world:true}` 或 `{viewport,instance,mesh,joint}` 给 `scene.project`；视口须有相机，关节必须来自实际绑定的变形网格。不是桌面指针或屏幕抓取权限。 |

`scene.property.get/set` 只在回调使用，`get` 读取步前已提交值；授权缺失、目标未挂载或值不可读时返回 `null`。`set` 返回是否暂存；无权、值不匹配或活动片段占用同一属性时可返回 `false`，不会替你停止动画。多个程序不能声明同一目标的写权限。`scene.callAction` 暂存工具调用，不返回执行结果；未授权抛异常，已暂存的调用仍由 Host 校验工具 schema。见[属性读写与文本检索](../script-properties.md)。

### 固定步与公开发布

- 桌面窗口可能先画出初始画面。JS/TS 与原生模块都等到 Run 能接收动作和公开事件后才执行第一个固定步。只想报告一次初始位置时，可以在第一步发布，不必每帧重复发送。
- 发布者在 `events.public[]` 声明 `{ "program": "程序 ID" }`，同时指定公开范围和封闭的 `payloadSchema`；订阅授权不授予发布权。`scene.event.publish(type, payload)` 接受至多 16 个浅层标量字段（`null`、布尔值、有限数或字符串）；字段名最多 128、字符串值最多 512 UTF‑8 字节。参数形状错误可抛异常；返回 `false` 表示未暂存。JS 发布入口每个固定步合计最多 16 次尝试，多个 JS 挂载共享。
- `true` **只表示通过检查并暂存**。步骤失败或报告脚本故障时，该步暂存的公开事件会丢弃；通过的步骤由宿主随后提交仍属当前挂载的发布，观察者才可能收到记录。这不是对方收到、持久保存或回复的承诺。属性写入也有其提交边界，但已作出的同步 UI 选择不由发布回滚。
- JS 注册与交付分别有预算：每个挂载最多 16 个监听器，VM 的事件队列一轮固定步最多交付 16 条。每步每个挂载的脚本 CPU 限额 50 ms，每次回调另有 250 ms 墙钟上限；不是可用耗时目标。原生帧 API 则按调用次数、队列和数据尺寸设限，不受 JS 运行时的 CPU/墙钟中断器保护。函数签名与事件数据见[事件目录](../events.md)。

### 选择桌面或无界面 Run

Windows 的 `domiro run <app>` 默认无界面；`--desktop` 选择桌面 Player。两种行为语言都可在无界面 Host 使用公开事件、动作生命周期、连接和已声明入站消息。非空的 `localEvents`，以及 `projection`、`uiText` 或面板、骨骼动画、属性片段的生命周期选择器，要求桌面 Player；无界面启动拒绝这些能力，不会静默跳过。未拒绝启动不表示有桌面属性服务：需要已挂载面板属性时同样应使用桌面 Player。

## C/C++ 帧模块（ABI 4）

工程 `nativeFrame.modules` 包含 1–16 个模块，每个模块的标识在这组模块内唯一。选择一种挂载方式：

| 模块声明 | 生命周期与位置权限 |
|---|---|
| `program: "pauseReporter"` | 随应用运行，不要求场景模型。程序名用 1–128 个 ASCII 字母、数字、点、下划线或短横线，不能与实例同名。不声明 `model`、`refs` 或 `capabilities.positions`。`create` 收到全零的 `self` 句柄，步回调的 `self.alive` 为 0。|
| `model: "desk-01"` | 随已有实例挂载。默认占用自身位置的写入权，即使代码没有写位置也不能与拖拽等写入者并用。|
| `model: "desk-01", capabilities: {positions: "read"}` | 观察自身，不占用移动权。写自身返回 `DOMIRO_FRAME_READ_ONLY`。其他模型的 `refs[].writable`、动作和属性授权独立判断。|

应用级和只读挂载要求 ABI 4 及支持 `nativeFrameBindings: 1` 的配套 Host/Player。桌面静态抓取会把平移后的坐标提供给两种语言的只读观察者；骨骼抓取改变姿态，不等于移动模型原点。需要手掌位置时使用关节投影。

`sources` 是 1–32 个唯一、规范相对路径的 `.c`/`.cpp` 普通文件，不接受自有 DLL 或编译器/链接器参数。模型模块可声明最多 32 个 `refs`，每项为 `{alias,model,writable}`，目标不得为 self，别名、目标分别唯一，布尔值必填。`actions` 最多 64 个精确、唯一且已声明的公开工具名；`properties` 与 JS 授权同形，最多 16 条，要求 SDK ABI 3 或 4。只使用原有位置和动作接口的模块仍可用 ABI 2。原生代码以当前 OS 用户权限运行，这些授权边界**不是**任意原生代码的沙箱。

`capabilities` 显式声明时必须至少含一个字段。除上述 `positions` 外，下表五项使用上文的 JS/TS 选择器语法和同一个场景引用校验，不声明即不授予。`actions`、`properties` 仍直属模块。配置原生能力不会挂载 JS 工厂或 VM。

| 字段 | 作用域与运行位置 |
|---|---|
| `projection` | 1–16 个精确视口/世界点或视口/实例/网格/关节范围；仅桌面 Player。 |
| `uiText` | 1–16 个唯一 `{panel,node}` 搜索子树；仅桌面 Player。 |
| `events` | 最多 16 个已声明的精确公开类型，只订阅，不授予发布。桌面、无界面 Host 均可。 |
| `localEvents` | 最多 16 个确切 `{panel,node,type}`；非空时仅桌面 Player，其中 `pointer` 的节点 opt-in 仍仅 Windows。 |
| `frameworkEvents` | 1–16 个选择器。无界面 Host 可接收动作、连接和显式声明入站消息；面板、动画、属性片段事件要求桌面 Player。与 JS 相同，`input.pointer`、`input.key` 只在 Windows 桌面可用。 |

三种事件授权合计最多 16 个不同事件名。公开发布在 `events.public[]` 声明 `publisher:{program:"模块标识",runtime:"native"}`，其中 `program` 为应用级程序名或绑定的模型实例 ID。没有 `runtime` 的 `{program}` 只指 JS/TS；两侧不能互相代发。载荷须符合封闭的 `payloadSchema`，不可声明静态 `payload`。显式 `capabilities` 或原生发布均要求 ABI 4 和匹配的 Host/Player；模块仍按清单校验二进制摘要。无头入口会拒绝需要桌面能力的包，不会静默运行一个删减版本。

[公共头文件 `domiro_frame_behavior.h`](../../native-behavior/include/domiro_frame_behavior.h) 给出精确结构、数值标签、错误码和调用约定（Windows `__cdecl`，用 `DOMIRO_FRAME_BUILD_MODULE` 导出）。`domiro_frame_behavior_query(uint32_t requested_abi)` 返回静态 `DomiroFrameModuleApi` 或不支持时返回 `NULL`；`abi_version`/`struct_size` 必须相符。旧 ABI 2 不会收到属性接口。不要链接 Player 的 C++ 类型或保存原生面板指针。

| 用途 | ABI 行为 |
|---|---|
| 生命周期 | `create(const DomiroFrameCreate*,void**)` 获 self 和有序 refs，初始化实例状态，可空；失败自行清理并留空。`fixed_update(void*,const DomiroFrameStep*)` 同步，`destroy(void*)` 回收；异常不跨 ABI。 |
| 观察与写位置 | `DomiroFrameStep` 的 `tick` 从 1，`dt_seconds` 固定，观察项含 `handle,position,alive`；`stage_positions` 每回调至多 33 个 `{handle,position}`，坐标为有限 double。必须用活且有权的句柄；同回调重复写或不同回调相撞不按最终顺序覆盖。 |
| 发起工具 | `stage_action` 每回调至多 4 请求、每请求 16 个参数，值为 null/bool/有限数/带长度 UTF-8 字符串。动作/参数名 ≤128 字节，ABI 层字符串 ≤1024 字节；Host 再施加更严的负载限制及 schema 校验。暂存成功不表示工具完成。 |
| 读写属性 | `properties`/`property_count` 给出清单顺序的句柄和权位。仅借用 `write_context` 调 `read_property` / `stage_property`，每回调读写合计 ≤32 次；值按属性类型打标签（含标量、向量、矩阵及最多 512 UTF‑8 字节的文本，见公共头文件）。读自步前值；同一属性只准暂存一次，拒绝的属性操作可使批次无效；属性仅在成功的整次原生步后提交。 |
| 事件收发 | ABI 4 的 `events` / `event_count` 带来已授权事件，每次固定步每个挂载最多 16 条，数组和文字只在回调内有效。`publish_event` 每回调最多尝试 16 次，只发布该模块具名声明的公开类型；最多 16 个浅层标量字段，字符串值最多 512 UTF‑8 字节。`DOMIRO_FRAME_OK` 只表示暂存，不代表对外可见；失败步不会提交该批发布。 |
| 空间投影 | `project(write_context,...)`：世界点用空的 `instance/mesh/joint`，关节偏移须三个 ID 全齐；返回视口本地坐标、深度和 `inside`。无权、没挂载或不可解析时不会扩大范围。 |
| UI 文本查找 | `ui_text(write_context,...)` 在授权面板子树内执行 `FIND/SELECT/SCROLL/CLEAR`。匹配令牌属于当前模块挂载和查询范围；不是原生控件句柄，不应自行构造。投影与 UI 文本查询合计每回调最多 32 次。 |

不要缓存借用数组、上下文或构造不透明句柄；卸载、换代不会让旧柄自动指向新实例。混合 JS/原生时，同一位置只有一个写入所有者；两侧读取已提交数据，不互读同一步的中间写入。这里描述 SDK 不等于保证行为没有其自身副作用或异常。

**实现入口**：[行为声明](../../cli/behavior.ts)、[原生模块编译校验](../../cli/native-frame-release.ts)、[宿主加载](../../native-behavior/module_loader.cpp)；[执行与成品校验](cli.md#直接执行完整性和权限)。
