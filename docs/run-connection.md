# 连接一个正在运行的应用

Run 是一次应用启动，不是项目名、安装路径或连接。CLI 可启动/停止 Run，也可临时或持续连接它。**关闭客户端与关闭 Run 是两件事。** 先[查运行实例](reference/cli.md#使用一个指定-run)，再决定用一次性命令还是双向客户端。

## 选择接口

| 我要做什么 | 用什么 | 什么时候结束 |
|---|---|---|
| 确定目标应用和它公开的动作 | `domiro runs status --run <id>`、`domiro actions list --run <id>` | 查完退出 |
| 启动一次动作，不等待播放 | `domiro actions call <name> --run <id>` | 取得受理结果后退出，动作继续 |
| 执行一次动作并接收播放状态 | `domiro actions call <name> --run <id> --wait` | 这次执行进入终态后退出，应用仍运行 |
| 一边监听一边发送消息、调用动作 | `domiro runs connect --run <id>` | 客户端主动断开或 Run 退出 |
| 让支持 MCP 的 Agent 调用动作 | 连接指定 Run 的 MCP 工具服务 | 单次工具调用不关闭服务或应用 |

使用启动时返回的 `runId`。同一份应用可以有多个 Run，不能用“最后启动的应用”来猜接收者。动作名称和业务消息类型属于应用，不是框架的固定词表。

### 从已有成品找到目标

以下 **PowerShell 操作示例**要在已有目录中运行；`.\app` 是你的成品而非源码。如果不想新开 Run，跳过第一行，直接从 `runs list` 结果选一个确切 ID：

```powershell
$started = domiro run .\app | ConvertFrom-Json
$run = $started.runId
domiro runs list
domiro runs status --run $run
domiro actions list --run $run
domiro events list --run $run
```

核对 `projectId`、`runId`、`kind` 和（若有）`loadedRevision`；两个 Run 的 `projectId` 相同也不能互换。纯逻辑不需要 `--desktop`；需要桌面能力的模块使用桌面 Player。只启动可信成品，见[执行边界](reference/cli.md#直接执行完整性和权限)。

## 双向连接怎么读、怎么写？

客户端保持标准输入和输出开放。每行是一个完整 JSON 值；不要读完全部 stdout 再发下一个请求。收到 `connected` 后检查 `data.runId`、`data.mode` 和初始事件。默认从当前末尾开始；要从头读仍保留的事件，用 `--after 0`。重连时传入**同一个 Run** 上次保存的 `--after <seq>`；如果收到 `data.gap:{after,oldest}`，说明中间有记录已不再保留。

需要让应用知道“有控制端在线”时，用 `domiro runs connect --run <id> --attach`。这是显式加入控制端计数，不是服务身份认证。普通查询连接和只读观察者不计数；若有两个控制端，退出其中一个，不应显示全部离线。应用用本地授权的 `connection.changed` 事件决定自己的提示文字。

下面是写入同一连接 stdin 的两行 **协议示例**。不要把整个文件一次性管道给 `runs connect` 后期待持续推送：stdin 到 EOF 会断开客户端。打开长连接后逐行发送，并同时消费 stdout：

```jsonl
{"id":"wave-1","method":"actions.call","params":{"name":"wave","arguments":{},"follow":true}}
{"id":"note-1","method":"messages.send","params":{"type":"note.received","payload":{"text":"你好"}}}
```

stdout 上的请求响应与主动推送可能交错：

- 含 `id` 的响应，按请求 ID 配对，读取 `result` 或 `error`。消息被接受只代表进入授权的接收路径，不代表应用已处理、更不是对方已经回复。
- 含 `event` 的推送。`events.batch` 可在没有未完成请求时到达，读取 `data.events` 并保存 `data.cursor`。不要把下一行一律当作上条请求的响应。
- `actions.call` 的 `follow:true` 原子地受理并订阅一次执行；也可在同一可写连接发 `actions.follow`、参数为 `{executionId}`，观察已保留的执行。`actions.batch` 的 `data` 为 `{runId,events:[…]}`，每条按 `executionId` 关联，不使用公开事件游标。
- Run 正常停止时，服务端在已排队的输出之后发送 `connection.closed`，原因为 `run_stopping`。传输意外断开不能算作动作成功。只想断开当前客户端，关闭 stdin；不要调用 `runs stop`。

例如下面两行分别是对 `note-1` 的受理回执，以及另一条请求因未找到可接收的监听者或队列暂不可用而失败的回执。第二行是另一种结果示例，不是第一行的后续通知：

```jsonl
{"id":"note-1","result":{"accepted":true}}
{"id":"note-2","error":{"code":"message_not_accepted","message":"no listener accepted the inbound message"}}
```

Windows 使用当前用户的本地命名管道，Unix 使用本地套接字，不需要打开公网端口。订阅公开事件不授予读取输入框草稿的权限。`--read-only` 或只读票据不会因为连接保持开放而变成控制权限。不要将票据内容写入聊天或日志。

例如开启一个只读观察端，复核并在重连时指定最后保存的游标：

```powershell
domiro runs connect --run $run --read-only --after 0
# 另一次连接：先把 $cursor 设为刚处理完的一批 data.cursor 的数值
domiro runs connect --run $run --read-only --after $cursor
```

`--type <事件类型>` 只筛选公开事件。当前用户本身不可读的范围，不会因更换过滤条件而开放。若项目声明 `scope:{permission,session}`，具有管理权的一端可用 `domiro events grant --run <id> --permission <key> --session <id> --output <新私有文件>` 签发，只把文件交给授权接收者；读取目录和连接分别用 `events list --ticket-file`、`runs connect --ticket-file`（都指定同一 `--run`）。要撤销时用 `domiro events revoke --run <id> --grant-id <grant-id>`。票据只读，不能 `--attach` 或调用工具。

## 一次动作与一次播放

同名动作可以连续调用。请求 ID 用来匹配连接上的一问一答，执行 ID 用来匹配动作从开始到终态的记录，Run ID 则确定这些记录属于哪个进程。**动作受理、动画时间线自然结束、显示器呈现最后一帧是三件不同的事。**

`domiro actions call` 默认在受理后返回一次带 `executionId` 的结果。只有加 `--wait` 才在 stdout 持续输出 JSONL，每条含 `runId`、`executionId`、`name`、`state` 和 `elapsedMs`。`state` 是 `started`、通常每 100 ms 的 `ongoing`，以及唯一的 `completed`、`interrupted`、`cancelled` 或 `failed` 终态。短动作可无 `ongoing`；开始前取消时不伪造 `started`。等待模式下 `completed` 退出码为 0；其他终态退出码非零，原因写 stderr。循环动作可能一直没有自然终态。`actions status|cancel --run <id> --execution <eid>` 仍作用于指定执行；断开等待不等于取消，不应因断线而自动重发。

这组 **PowerShell 片段**以仓库 [`examples/desk`](../examples/desk/) 成品中的 `pause` 为例。两种模式各发起一次**不同**执行；要观察第一条执行，请查询它，不要用第二条当作观察：

```powershell
$admission = domiro actions call pause --run $run | ConvertFrom-Json
domiro actions status --run $run --execution $admission.executionId

domiro actions call pause --run $run --wait
if ($LASTEXITCODE -ne 0) { throw '本次 pause 未报告完成；先查执行状态，不要盲重试' }
```

第一条的 JSON 是受理快照（通常 `running`；短动作可已进入终态）；查询时原生成功状态是 `succeeded`，不等于流中的拼写 `completed`。`executionId` 由框架生成，应用只把它当不透明字符串。

新调用不排队。它会打断重叠的通道或播放目的地；不重叠的动作可并行。要做“回弹后挥手”，收到属于回弹执行的 `completed` 后再发挥手；中断不算自然完成。MCP `tools/call` 返回同一终态，需要进度时传入 MCP `_meta.progressToken`，接收 JSON-RPC `notifications/progress`，而不是 CLI 的裸 JSONL。

## 为什么窗口开了还没有回复？

1. `runs status` 能确认应用存在，不能证明有 Agent 在监听。
2. `connected` 证明该客户端已与目标 Run 建立连接。仅有只读订阅，不代表有能调用动作的控制端；连接本身也不证明远端是某个具名服务。
3. 应用发布了消息后，还需要真实的接收方读取、决定下一步并回写。不要用按钮点击、CLI 调用成功或预置回复伪造这一步。
4. 客户端断开后，应撤销对应连接的在线状态。读取 stdin 到 EOF 是断开客户端；显式的 `domiro runs stop --run <id>` 才是停止目标应用。

| 现象 | 恢复方式 |
|---|---|
| `--wait`／连接在终态前中断 | 保留已看到的 `executionId`，重连同一 Run 后 `actions status` 或 `actions.follow`。若从未拿到执行 ID，先检查业务结果；原请求可能已受理，不要直接重发有副作用的动作。 |
| 公开流出现 `gap` | 旧记录已超出保留窗口。读取应用提供的当前状态，再处理保留的事件；没有通用重放接口。 |
| `wrong_run`、Run 不再注册 | 重新 `runs list` 并核对新实例。不要把旧执行 ID、游标或票据搬到新 Run。 |
| `message_not_accepted` | 检查运行形态、入站类型声明、程序的精确订阅与队列容量。响应 `accepted:true` 也只表示排队；还需应用自己的业务确认。 |
| 要停止本次动作但保留 Run | `domiro actions cancel --run $run --execution <executionId>`；停止整个应用才用 `runs stop`。 |
