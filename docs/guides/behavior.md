# 在 Windows 编写应用行为

让一个动作自然结束后，由应用发布一条自己的业务事件。本指南用 JS/TS 和 C/C++ 各写一个应用级控制器，两者都不绑定模型，都能在无界面 Run 中工作。动作刚受理或被打断时不会发出成功事件。

**怎么选语言？** JS/TS 和 C/C++ 都是应用开发入口。可以只选一种，也可以先测量，再把耗时的计算模块换成 C++，保留原来的事件和界面逻辑。先看瓶颈在计算、跨语言传输还是绘制；如果慢在绘制，重写按钮回调通常无济于事。

挂载方式由逻辑的生命周期决定。聊天面板、消息路由等跟随应用的逻辑用 `program`；跟随角色挂载和卸载的逻辑用 `model`。角色可被拖拽时，把观察位置的行为设为只读。

- 查字段和上限：[行为与 C/C++ SDK](../reference/behavior.md)、[事件目录](../events.md)。
- 做预先确定的轨迹：[属性动画](../animation.md)。不要为固定的变换轨迹写逐帧脚本。
- 响应真实输入、读草稿或查找 UI 文本：[行为属性读写](../script-properties.md)。
- 从外部观察或发送消息：[连接正在运行的应用](../run-connection.md)。

## 1. 建立共同工程

在 Windows PowerShell 中用配套的 `domiro` 发行 CLI；用 `domiro --help` 检查命令是否存在。先执行下面两行，在你选择的工作目录创建两个独立项目。目录须新建或为空；不要在框架仓库内修改示例。

```powershell
domiro init .\behavior-js
domiro init .\behavior-native
```

模板已生成 `domiro.project.json`、入口场景、模型与网格。两份模板的场景实例 ID 都是 `desk-01`，可用 `domiro scene inspect --project .\behavior-native` 核对。接下来只创建动作和行为源文件、编辑两个项目根的 `domiro.project.json`；不编辑生成的成品清单。可对照仓库的[桌面小工程](../../examples/desk/domiro.project.json)、[入口场景](../../examples/desk/scenes/desk.scene.json)和[暂停动作](../../examples/desk/pause.action.json)。

**完整文件：**在两个工程根各保存一份 `pause.action.json`（建议 UTF‑8 无 BOM）。

```json
{
  "format": "domiro.action/1",
  "id": "pause",
  "op": "wait",
  "durationMs": 1200
}
```

**合并片段：**将以下三个键加入两个工程各自的 `domiro.project.json` 顶层，保留模板已有的 `format` 和 `application`。下一步会为原生工程替换 `publisher`，这不是两个事件声明。`mcp.tools[].name` 是调用者和框架事件使用的工具名；`action` 引用动作文件中的 ID。本例二者恰好同名。

```json
{
  "actions": { "sources": ["pause.action.json"] },
  "mcp": {
    "tools": [{
      "name": "pause",
      "action": "pause",
      "inputSchema": { "type": "object", "properties": {}, "additionalProperties": false }
    }]
  },
  "events": {
    "public": [{
      "type": "desk.pauseFinished",
      "visibility": "public",
      "scope": "current-user",
      "publisher": { "program": "pauseReporter" },
      "payloadSchema": {
        "type": "object",
        "properties": { "executionId": { "type": "string" } },
        "required": ["executionId"],
        "additionalProperties": false
      }
    }]
  }
}
```

`action.completed` 是框架生成的应用内信号，`desk.pauseFinished` 才是外部可订阅的业务事件。授权前者不授予后者的发布权，也不授予调用 `pause` 的权利。不要把输入原文、凭据或无关数据塞进当前用户可读的公开事件。

## 2. JS/TS：用独立程序订阅并发布

**合并片段：**只在 `behavior-js/domiro.project.json` 加入 `behaviors`。单独的 `program` 既不用建立模型，也不会收到模型写句柄；工厂中的 `self` 为 `null`，`refs` 为空。发布者的 `program` 必须与这里的身份完全一致。

```json
{
  "behaviors": {
    "modules": [{
      "program": "pauseReporter",
      "module": "pause-reporter.js",
      "capabilities": {
        "frameworkEvents": [{ "type": "action.completed", "action": "pause" }]
      }
    }]
  }
}
```

**完整文件 `behavior-js/pause-reporter.js`：**文件本身是工厂表达式，不是 Node 或 Bun 的模块入口。工厂注册监听，同步回调只在动作自然完成时走到发布分支。

```js
(_self, _refs, scene) => {
  const token = scene.event.on("action.completed", (current, { data }) => {
    if (data.action !== "pause" || typeof data.executionId !== "string") return;
    if (!current.event.publish("desk.pauseFinished", { executionId: data.executionId })) {
      throw new Error("desk.pauseFinished was not staged");
    }
  });
  if (token === null) throw new Error("action.completed was not granted");
};
```

**编辑器提示：**`domiro init` 在工程根写入 `domiro.behavior.d.ts`，声明 `Domiro.ProgramBehavior`（独立程序）和 `Domiro.ModelBehavior`（模型行为）。它只描述宿主接口，不提供运行时对象或额外权限。若编辑器没有自动加载，像下面这样从子目录引用；旧工程本地安装了 `domiro` 时也可改用 `/// <reference types="domiro" />`，两种声明来源选一个。JS 在工厂表达式前加 `/** @type {Domiro.ProgramBehavior} */` 即可使用同一份提示。不需要也不能 `import`。

**TypeScript 替代方案：**将 `module` 改为 `pause-reporter.ts`，用以下完整文件替换 JS。CLI 只转译单文件，不加载 `tsconfig`、不做语义类型检查；可另用编辑器或 `tsc --noEmit` 检查。

```ts
/// <reference path="../domiro.behavior.d.ts" />
((_self, _refs, scene) => {
  const token = scene.event.on("action.completed", (current, { data }) => {
    if (data.action !== "pause" || typeof data.executionId !== "string") return;
    if (!current.event.publish("desk.pauseFinished", { executionId: data.executionId })) {
      throw new Error("desk.pauseFinished was not staged");
    }
  });
  if (token === null) throw new Error("action.completed was not granted");
}) satisfies Domiro.ProgramBehavior;
```

只有转译 `.ts` 行为时，CLI 才需要官方 TypeScript **7.0.2**。优先使用 `DOMIRO_TYPESCRIPT_ROOT` 指定的绝对包目录（`typescript` 或其 `@typescript/typescript-<平台>` 包，不是 `tsc` 路径；指定错误直接报错）。未指定时查找工程和 CLI 上级目录的 `node_modules`。离线部署请提前安装对应平台的可选依赖。

若本机缺少匹配版本，CLI 从 npm 官方源按需下载原生编译器包（Windows x64 约 9.78 MB，Linux x64 约 9.67 MB），核验大小和 SHA-256，缓存到用户目录下的 `.domiro/typescript-v1/7.0.2-<平台>`，之后可离线复用。CLI 校验编译器与必要声明文件后在临时目录运行 `tsc`，不执行项目安装脚本，临时目录需允许执行。纯 JS 行为、已构建的网页资源和成品运行都不触发此下载。

工厂可以保留计数、令牌等应用状态；不要保留借用的 `scene` 来异步调用。这里把预期不应发生的拒绝当成示例故障；实际高频处理应明确区分预期拒绝与业务失败，不要立即循环重试。`publish` 返回 `true` 只表示本步暂存；后续回调令该步失败时不会送出。回调不应使用 `async` 或返回 Promise。

## 3. C/C++：用独立程序订阅并发布

在 `behavior-native/domiro.project.json` 中，将 `desk.pauseFinished` 的 `publisher` **替换**为 `{ "program": "pauseReporter", "runtime": "native" }`。再加入下面的顶层片段。这里用的是程序名，桌子换了模型或被卸载都不影响订阅。不要保留 `behaviors`，这个应用无需 JS 组件。

```json
{
  "nativeFrame": {
    "modules": [{
      "program": "pauseReporter",
      "sources": ["pause-reporter.c"],
      "capabilities": {
        "frameworkEvents": [{ "type": "action.completed", "action": "pause" }]
      }
    }]
  }
}
```

**完整文件 `behavior-native/pause-reporter.c`：**依照[公共 C ABI 头文件](../../native-behavior/include/domiro_frame_behavior.h)。实现同一个符号和回调也可用 C++：把文件与 `sources` 同时改成 `.cpp`，公共头文件已声明 C 链接。实际构建用发行包的匹配私有工具链和头文件，不手写 DLL 路径、不自行定义 `DOMIRO_FRAME_BUILD_MODULE`。仓库的[原生桥接集成示例](../../behavior-session/native_motion_fixture.c)还覆盖动作、属性和查询；其中故意保留失效上下文的代码只用于测试拒绝，不应复制进应用。

```c
#include "domiro_frame_behavior.h"
#include <string.h>

static DomiroFrameText text(const char *s) {
    DomiroFrameText value = {s, (uint32_t)strlen(s)};
    return value;
}

static int equals(DomiroFrameText value, const char *literal) {
    return value.size == strlen(literal) && memcmp(value.data, literal, value.size) == 0;
}

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate *in, void **state) {
    (void)in;
    *state = NULL;
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL update(void *state, const DomiroFrameStep *step) {
    (void)state;
    for (uint32_t i = 0; i < step->event_count; ++i) {
        const DomiroFrameEvent *in = &step->events[i];
        if (!equals(in->type, "action.completed")) continue;
        const DomiroFrameActionArg *id = NULL;
        int pause = 0;
        for (uint32_t j = 0; j < in->field_count; ++j) {
            const DomiroFrameActionArg *field = &in->fields[j];
            if (field->kind != DOMIRO_FRAME_ACTION_STRING) continue;
            if (equals(field->key, "action")) pause = equals(field->value.string, "pause");
            if (equals(field->key, "executionId")) id = field;
        }
        if (!pause || !id) continue;
        // Borrowed bytes are valid only here; successful staging copies the field.
        const DomiroFrameEvent out = {text("desk.pauseFinished"), id, 1};
        const DomiroFrameResult result = step->publish_event(step->write_context, &out);
        if (result != DOMIRO_FRAME_OK) return result;
    }
    return DOMIRO_FRAME_OK;
}

static void DOMIRO_FRAME_CALL destroy(void *state) { (void)state; }

DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL
    domiro_frame_behavior_query(uint32_t requested_abi) {
    static const DomiroFrameModuleApi api = {
        DOMIRO_FRAME_ABI_VERSION, (uint32_t)sizeof(DomiroFrameModuleApi), create, update, destroy
    };
    return requested_abi == DOMIRO_FRAME_ABI_VERSION ? &api : NULL;
}
```

`create` 初始化一次挂载的状态；`fixed_update` 接收一批只在本次回调有效的事件；`destroy` 在同一模块释放状态。`DOMIRO_FRAME_OK` 是暂存成功，回调失败、写入冲突等导致固定步被拒绝时不发布。C++ 异常不得跨过 C ABI。原生运行在应用进程内，宿主框架接口限制数据和调用次数，**不会**用 JS 运行时的脚本超时中断原生循环；不要在固定步阻塞或等待外部调用。框架能力声明不是 OS 沙箱。

### 如果要跟随一个角色

例如桌子拖到某个位置时需要提示用户，改用模型挂载。以下是替换 `nativeFrame.modules` 中一个元素的片段，`watch.c` 是你的观察模块，不是上面的动作报告器。

```json
{
  "model": "desk-01",
  "sources": ["watch.c"],
  "capabilities": { "positions": "read" }
}
```

在 `fixed_update` 中先判断 `step->self.alive`，再读 `step->self.position.x`。桌子移动时，读到的是初始位置加上拖拽产生的位移，不是鼠标像素坐标。不要调用 `stage_positions` 写回自身。若模块还要发布事件，发布方的 `program` 也要改成 `desk-01`。对照[完整的 C 观察模块](../../scripts/windows-grab-observer.c)及其[事件声明和 JS 对照](../../scripts/windows-grab-observer.py)。

## 4. 先检查，再构建和观察

以下检查不执行应用行为：

```powershell
domiro config schema 'behaviors.modules[].capabilities.frameworkEvents[].type'
domiro config schema 'nativeFrame.modules[].capabilities.frameworkEvents[].type'
domiro config schema 'nativeFrame.modules[].program'
domiro config schema 'nativeFrame.modules[].capabilities.positions'
domiro config schema 'events.public[].publisher.runtime'
domiro config list --project .\behavior-native
domiro scene inspect --project .\behavior-native
```

`config schema` 说明可写字段；`config list` 读取作者配置；`scene inspect` 显示实际实例和几何。这些命令不能证明行为已挂载或能发事件。原生返回旧 ABI、匹配的 Player 缺服务等问题也不靠这几步判断。

**下面直接构建并运行。** 先审阅项目和依赖，只运行可信代码。`scene preview` 同样会执行行为；C/C++ 模块以当前系统用户的权限在宿主进程内运行，不是沙箱。声明本例的原生接口需要匹配的 ABI 4、Host 和 Player。见[执行边界](../reference/cli.md#直接执行完整性和权限)。

```powershell
domiro build --project .\behavior-js --output .\behavior-js-app
domiro build --project .\behavior-native --output .\behavior-native-app
.\behavior-js-app\domiro-player.exe --check-manifest .\behavior-js-app\app.manifest.json | Out-Host
.\behavior-native-app\domiro-player.exe --check-manifest .\behavior-native-app\app.manifest.json | Out-Host
```

每次输出到不存在的目录。可用 `Get-Content -Raw -LiteralPath .\behavior-native-app\app.manifest.json | ConvertFrom-Json` 核对成品：原生版应有 `nativeFrame` 和本机模块摘要，但没有 `behavior`；JS 版应有 `behavior`，没有 `nativeFrame`。不要手改清单；内容校验不会替你审查代码。

下面直接运行 JS 版。要验证原生版则换成 `behavior-native-app`；这两份示例只用无头能力，无需开窗：

```powershell
$run = domiro run .\behavior-js-app | ConvertFrom-Json
$runId = $run.runId
domiro actions call pause --run $runId
```

在另一个 PowerShell 终端，将 `$runId` 设为刚才的真实 ID，再运行下面的只读观察命令，使用 `--after 0` 从仍保留的记录读取。应看到类型为 `desk.pauseFinished` 的公开记录，其数据含对应 `executionId`。调用受理时还没有这条记录；停止等待或断开观察连接不会停止 Run。验证后在控制终端用 `domiro runs stop --run $runId` 停止自己启动的 Run。

```powershell
domiro runs connect --run $runId --after 0 --type desk.pauseFinished --read-only
```

排查时先按证据分层：

| 现象 | 先查哪里 |
|---|---|
| `undeclared` 或未知目标 | 核对 `mcp.tools[].name`、`frameworkEvents[].action`、`publisher.program`，别把动作文件名、场景 ID 和 JS 程序 ID 混用。 |
| JS 监听器返回 `null` | 查精确授权和监听名额；`scene.event.on` 不能自行扩权。 |
| `publish` 返回 `false` 或原生返回非 `DOMIRO_FRAME_OK` | 核对发布身份、负载 schema、数据类型和单步预算；没有成功暂存。 |
| 暂存成功但观察不到记录 | 查固定步是否失败、发布挂载是否仍在、是否监听同一个 Run，以及事件范围、过滤器与保留游标。不要把一次动作响应当作外部订阅已经收到。 |
| 包内容校验失败，或 SDK/ABI 不匹配 | 检查是否混用了不同构建的文件和配套工具；从原始工程重新构建，不跳过校验。 |
| 无界面 Run 拒绝桌面能力 | 改用桌面 Player，或拆出只使用 Host 能力的真正无界面项目。不要给 headless 示例预先加不使用的桌面授权。 |

## 5. 将同样的模式用于桌面交互

例如面板上按 Enter 时，应用只收到 `entry.submit` 元数据；草稿不会自动送给脚本或外部客户端。按实际节点配置 `localEvents`，对该节点的 `text` 单独给只读或读写属性授权。收到事件后同步读草稿并校验，再发布业务事件；如果需要清空，应用另外暂存属性写入。查询、订阅、属性写入与公开发布是不同能力。[完整字段和局部片段](../script-properties.md)说明如何给文本与变换分别授权。

需要把标记贴到场景点时，给定义了相机的视口授权 `{ "viewport": "desktop", "world": true }`。**回调片段**（假设 `desktop` 是项目实际有效的视口 ID）：JS 调用 `scene.project({ world: [0, 0, 0] }, "desktop")` 并检查 `null` 和 `inside`；C/C++ 在 `fixed_update` 中填 `DomiroFrameProjectionRequest.viewport` 与 `offset`，将 `instance/mesh/joint` 留空，再调用 `step->project(step->write_context, &request, &out)` 并检查返回码和 `out.inside`。返回的是该视口坐标，不是桌面坐标。关节版本必须另授精确的实例、网格与关节。查找文本使用同一授权子树的 JS `scene.ui.findText` 或原生 `step->ui_text`，不要在查询未命中时猜测令牌。加了这些授权的包应使用桌面 Player；本指南不据此推断 Linux 的面板或窗口行为。
