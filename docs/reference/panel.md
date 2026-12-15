# 面板、布局和输入

面板定义负责**节点、内容和样式**；项目决定**挂在哪里、什么时候显示**；原生控件保有焦点、选区、草稿和输入法状态。没有脚本也能画面板、更新列表和播放关键帧。只有校验输入、写业务记录或发布已提交事件时，才需要应用行为。

先跑一条完整的数据工作流，见[卡片教程](../guides/card.md)。已有项目可以直接查[挂载](#放在哪里)、[样式来源](#检查样式来源)、[历史与输入](#历史位置与原生输入)和[动作更新](#动作驱动的节点更新)。

## 放在哪里

在工程写 `ui:{panels:[{id,source,size?,borderless?,inSurface?,transform?,transformMode?,canvasShaders?},…]}`，最多 256 个。`id` 为唯一视觉 ID；`source` 引用工程内 UTF-8 JSON（≤256 KiB），文件必须有相同 `id`、非空 `title` 和 `root`，可选 `theme`。框架生成的 `resource` 等不属于作者字段。窗口的显示由 `panel.show` / `panel.hide` 绑定控制；透明 overlay 内嵌面板随表面首次挂载。

| 位置 | 写法与范围 |
|---|---|
| 顶层弹窗 | 可选 `size:[width,height]` 为客户区整数 DIP `1..4096`，`borderless` 默认 `false`。显式初始尺寸、无边框等要求匹配平台能力；Windows 支持，不继承场景表面的装饰或透明设置。 |
| 主表面内嵌 | `inSurface:{surface,rect:[x,y,w,h]}`；最多一个且必须选主表面，不能写弹窗 `size`/`borderless`。原点整数 DIP `[0,16384]`、宽高 `[1,4096]`；`monitor` 只扩展场景表面，不拉伸面板。 |
| 普通不透明主表面 | Windows/GTK Player 支持内嵌 (`regularSurfacePanel`)，用 `panel.show` 显示；整板变换只支持 `live` 的相对 DIP 位移。 |
| 透明主 overlay | Windows 的内嵌能力 (`embeddedOverlayPanel`)；与 popup 一样可用完整整板位移、缩放和旋转。不能由语法通过推断别的平台也支持。 |

Windows 下，普通不透明主窗口声明了 `inSurface` 时，Player 会为原生输入框、按钮等子窗口保留可绘制的窗口位图。场景仍可用 Vulkan 渲染。这个选择只影响承载面板的主窗口，不改变透明 overlay 的合成方式。

静态整板 `transform:{position?,scale?,rotation?,space?}` 与[关键帧](../animation.md#panel-transform)使用同一坐标和单位；只有声明了 `position`，才可选 `space:"travel"`（须支持该坐标空间）。非根节点只能写 `transform:{position?,scale?,rotation?}`（Windows，相对布局框）。默认位置 `[0,0]`、缩放 `[1,1]`、角度 `0`。`transformMode` 默认 `live`；`snapshot` 是明确选择在活动动画中暂停该对象及其子树输入，不是在两种模式间自动降级。见[同一轨迹上的交互模式对比](../animation.md#在同一条轨迹上比较交互模式)。

## 画什么

根须为容器。节点共用 `{id,type,style?,styleName?}`；ID 在静态树或各模板树内唯一，受 UTF-8 字节及字符校验（≤128 字节，禁 C0），不要使用保留前缀 `#node-`。解析限制根起深度 64，定义节点限 1024。以下以[面板 JSON Schema](../../ui-panel/panel.schema.json)和原生解析器为准，schema 不能代替能力/跨引用检查：

| `type` | 节点用途与字段 |
|---|---|
| `panel`、`row`、`column` | 容器，可写 `children`；`row` 横向，普通 `panel`/`column` 纵向。 |
| `text` | `label` 为显示文本；`selectable:true` 可选中、复制、折行，允许空初值与按内容取高度，无标记语言；默认 `false`。 |
| `textInput` | `label`；可选 `multiline`（默认 `false`）。启用后 Shift+Enter 换行；提交是本地意图，不自动发布或清空。 |
| `button` | `label`；在控件上产生本地按下意图，框架不把该按钮名解释为工具。 |
| `scrollList` | 普通 `children` 可嵌套；`scroll:{enabled?,axis?,bar?,followEnd?}` 默认 `true,vertical,auto,false`。`axis` 为 `vertical/horizontal/both`，`bar` 为 `auto/always/hidden`（隐藏条不等于禁滚）；`followEnd` 仅在已到末端时跟随。`templates:{name:node}` 至多 32 个，模板不能再声明子模板。 |

原生控件无 `children`；除可选中文本，控件必须解析出 `style.height`，可以由其类型或命名样式提供。`theme` 为 `{version?,gap?,defaults?,styles?}`；`version` 若写必须为 `1`，两张表各最多 128 项。**每个键**按以下顺序覆盖：

| 优先级（低 → 高） | 来源 |
|---|---|
| 1 | 布局适配器和节点类型的默认值，例如纵排、`grow:0`、`shrink:1`。未声明的 `width`、`height` 和 `basis` 等为自动值，不是 0。 |
| 2 | 容器的 `theme.gap`。 |
| 3 | `theme.defaults[节点类型]`，如 `theme.defaults.textInput.height`。 |
| 4 | 节点 `styleName` 引用的 `theme.styles[名称]`。 |
| 5 | 节点自己的 `style`。 |

补丁浅合并；例如覆盖 `shadow` 是替换整个对象，不会从被覆盖的 `shadow` 继承偏移。仅当本节点各层都未声明时才沿父链继承 `fontFamily`、`fontSize` 和 `color`。尺寸、间距、背景不继承；列表模板根按自己的定义解析，不从挂载位置继承样式。未设字体或前景色时由原生控件取系统默认；普通 Win32 原生按钮的实际前景由系统控制。

- 布局键：`width,height,minWidth,minHeight,maxWidth,maxHeight,gap,grow,shrink,basis` 非负、最多 100000；长度用 DIP，`grow/shrink` 是因子。`visibility` 为 `visible/hidden/collapsed`（hidden 保留布局，collapsed 不占位置）。
- 外观键：`fontFamily` 为 1–31 个 ASCII 字母、数字、空格、`_`、`-`；`fontSize` 为整数 `8..48`；`color` 为 `#RRGGBB`。Windows StyleBox 用 `backgroundColor,borderColor,focusBorderColor` 同 RGB 格式，`borderWidth` 为 `0..16`、`cornerRadius/padding` 为 `0..128` DIP，`shadow:{color,offsetX?,offsetY?,blur?}` 用 `#RRGGBBAA`，偏移 ±64、模糊 `0..64` DIP。不把阴影视为额外可点区域。
- Windows `button` 可分别指定 `hoverBackgroundColor`、`pressedBackgroundColor`、`disabledBackgroundColor`（`#RRGGBB`）。背景优先级为禁用、按下、悬停、普通。未指定状态色时保留默认混色。`focusBorderColor` 是键盘焦点提示，不代表当前选中的页签；按住与持续选中是两种状态。
- Windows 可选中文本按 RichEdit 的实际行高和换行结果测高。想显示全文时让高度自动计算，避免固定高度或父布局压缩。普通单层 `scrollList` 在滚动时复用文本排版，仅刷新视口和滚动条；嵌套滚动或节点变换仍走通用布局路径。这不是列表虚拟化，离屏控件仍然存在。
- `pointer:true` 是 Windows 节点主动选入，不是全局鼠标 API。须另授权程序接收精确 `{panel,node,type:"pointer"}`；捕获以主键在节点按下为起点。事件和载荷见[事件目录](../events.md)。滚动、可选中文本、样式、子节点变换都由相应 Player 能力准入，不能假定 Windows/GTK 完全同型。

### 检查样式来源

假设编辑栏是 360 DIP 宽，两侧各有 16 DIP 内边距，两个固定宽度的按钮分别为 40 和 64 DIP，三列之间各有 8 DIP 间距。草稿框用 `basis:0, grow:1, minWidth:0`，在无其他约束时分到 `360 − 2×16 − 40 − 64 − 2×8 = 208` DIP。多写一个空子项也会参加布局；不要用字形的左边缘推断 EDIT 控件边界，原生文字还有自己的内边距。

**完整的 Windows 面板资源**，保存为 UTF-8 `card-style.panel.json`。它不含应用、场景或行为；只想检查样式，不必创建 Run。

```json
{
  "id": "style-card",
  "title": "样式来源",
  "theme": {
    "gap": 20,
    "defaults": {"row": {"gap": 12}, "textInput": {"height": 32, "fontSize": 14}},
    "styles": {"compact": {"gap": 8, "fontSize": 16}}
  },
  "root": {
    "id": "body",
    "type": "panel",
    "style": {"padding": 16, "fontFamily": "Segoe UI"},
    "children": [{
      "id": "actions",
      "type": "row",
      "styleName": "compact",
      "children": [
        {"id": "attach", "type": "button", "label": "附件", "style": {"height": 32, "width": 40, "shrink": 0}},
        {"id": "draft", "type": "textInput", "label": "消息", "style": {"basis": 0, "grow": 1, "minWidth": 0, "fontSize": 18}},
        {"id": "send", "type": "button", "label": "发送", "style": {"height": 32, "width": 64, "shrink": 0}}
      ]
    }]
  }
}
```

源码仓库提供 `domiro-native-panel` **作者工具**，不是已安装的 `domiro` 的子命令。若已有同版本工具，直接用它的路径；否则在仓库根的 Visual Studio 开发者 PowerShell 中，使用 CMake/MSVC 和 Cargo 构建该目标。以下只读检查必须带 `--styles`；省略它会启动面板窗口。

```powershell
cmake -S ui-panel -B .\out\panel-author -G "Visual Studio 17 2022" -A x64
cmake --build .\out\panel-author --config Release --target domiro-native-panel
$panelTool = ".\out\panel-author\Release\domiro-native-panel.exe"
[Console]::OutputEncoding = [System.Text.Encoding]::UTF8
$report = & $panelTool --styles .\card-style.panel.json | ConvertFrom-Json
$row = $report.root.children[0]
$draft = $row.children[1]
$row.style.gap
$draft.style.height
$draft.style.fontFamily
$draft.style.fontSize
```

预期：`gap` 是 `8`（`source.layer:"theme.styles"`，`source.name:"compact"`）；草稿 `height` 是 `32`（`theme.defaults` / `textInput`），`fontFamily` 是 `Segoe UI`（`node.style` / `panel.root`，`inherited:true`），`fontSize` 是 `18`（草稿自身 `node.style`）。删掉命名样式中的 `gap` 再检查，行的间距会回退到 `12`，来源显示为 `theme.defaults` / `row`。

每个条目给出 `{value,source:{layer,name?},inherited?}`，沿 `root.children` 和 `templates` 查对应 ID。`"auto"` 表示布局自动值，不是实测宽高；`native-default` 表示交由系统决定。工具使用正式原生解析器，无效定义会报错而不输出检查报告。它不运行 Taffy 求布局盒、不挂载面板、不执行应用代码，也不能检验 DPI、原生字体回退、焦点色或实际命中。查看项目选择了哪个面板文件，用已安装 CLI：`domiro config describe ui.panels --project ./examples/property-motion`；这是项目字段来源，不是节点样式来源。

### 历史位置与原生输入

用 `scrollList` 放历史、独立的 `textInput` 放草稿。历史按业务键更新，键不变就保留同一实例；读者向上滚动后，新回复不强拉到底。需要追随新回复时设 `followEnd:true`：在末端待着才继续跟随。被删除或不再可见的行无法作为原锚点；滚动也受新视口及内容范围限制。

Windows 原生面板跨 DPI 重排时，用**旧 DPI**定位首个可见子项及其裁切偏移，再按新 DPI 恢复并裁到有效滚动范围。普通 `live` 等尺寸平移保持同一控件，按移动后的视口命中，不为位置变化重新量字或做 flex 布局；窗口尺寸、DPI 或影响布局的内容变化可以触发重排。不要用 `snapshot` 验收编辑中移动：快照期间会让出焦点，正在进行的组字并不保证保留。

排查时按顺序在同一个 Run 内验证：向上读到一条半露出的记录；编辑草稿（含中文候选）；插入或追加另一条记录；移动整板后在当前可见位置继续选择，比较首个锚点、草稿、选区及候选窗。已有 Windows 原生回归覆盖模拟 DPI 与不换控件；模拟跨 DPI 不是实体多显示器或真实中文输入法验收。

## 动作驱动的节点更新

`presentation.bindings[]` 在共同的 `action,marker,op:"panel.update"` 外写 `panel,target,mutation` 和下表字段。每个 `*Arg` 都引用工具 schema 的顶层 **必填 string** 参数；目标指节点而非任意 JSON 路径。

| `mutation` | 专有字段和目标 |
|---|---|
| `setText` / `appendText` | `textArg`，直接目标为 `text`；追加要求 `selectable:true`。在动态实例内则目标为 `scrollList`，另写 `node,keyArg`，前者为模板内文字节点 ID，后者选现有实例。 |
| `putChild` | `keyArg,template`；在 `scrollList` 末尾按声明模板实例化；重复相同键与模板不重建。 |
| `removeChild` | `keyArg`；从 `scrollList` 移除相应动态实例。 |
| `setPresence` | `stateArg`，目标为 `button`，运行参数只接受 `visible,hidden,collapsed,unmounted`。 |

更新不会获取焦点、写 `textInput` 草稿或替应用发布事件。`setPresence` 的 `hidden` 保留位置但不命中；`collapsed` 不占位置；`unmounted` 销毁原生按钮，再出现时不是之前的按钮实例。初始 `style.visibility` 与运行期按钮状态不是同一个入口。

实际场景：一个“收到一段回复”的动作可在同一标记上先 `putChild` 再 `appendText`，首次出现时按业务键建行，后续只追加新片段。列表内容不是草稿，也不是回放游标。要接入外部消费者时，可把模型确认后的记录 ID 放入已声明的[公开事件](../events.md)，由[连接器](../run-connection.md)用相应会话权限读事件、携同一 Run 的游标续接。读写草稿与本地搜索另见[行为脚本](../script-properties.md#草稿与查找)。

## 用 CanvasItem 着色

`canvasItems` 为 1–64 条 `{id,rect,shader,texture?,uniforms?,color?,clip?,transform?,lightMask?}`，用于无 3D 抓取的主表面，可选普通窗口、壁纸或透明悬浮层。场景四边形在引擎内部使用 Vulkan 或 OpenGL 绘制。`rect:[x,y,w,h]` 为视口中四边形，宽高 `(0,8192]`；`transform` 为 6 分量 `[a,b,c,d,tx,ty]` 非奇异仿射，默认单位。`clip` 是整数矩形，原点 ±32768，尺寸 `1..8192`。`color` 为 `[0,1]` RGBA；可选纹理为未压缩 TGA。在 Windows 需要跟随按钮位置、裁剪并接收悬停时，让 [inputComponents](../events.md#windows-场景输入) 里的组件用 `canvasItem` 指向该项；检测框本身不需要纹理或着色器。

3D、相机后处理、主视口画布在 Domiro 内部按顺序合成。窗口只接收一张最终画面；读屏材质和混合模式不决定窗口类型。GPU 读屏快照不经过主机内存。Windows 透明壁纸最终提交仍需要可供系统使用的像素，不能据此推断显示过程零拷贝。

主视口的 `canvasLights` 可声明平行光和点光源。灯的 `mask` 和四边形的 `lightMask` 有公共位时才照亮它；两者默认 `1`，四边形设 `0` 就不受光。应用可以写 [Godot `light()`](../../examples/canvas-item-canvas/light.gdshader) 替换默认逐灯计算。`unshaded` 跳过灯光；原生面板是独立画布，不接收这些灯。

面板内改用 `ui.panels[].canvasShaders:{nodeId:{shader,texture?,uniforms?,color?}}`，绑定已声明、带表面样式的容器节点，工程至多 64 个这类绑定。均要求 `shader_type canvas_item`，不能覆盖 `global uniform`。面板宿主仅 Windows Vulkan：颜色画在样式之上、原生子控件之下；不着色 EDIT、组字或选区，不采样桌面，离线场景导出也没有原生面板。支持矩阵见 [CanvasItem 着色器参考](shader-canvas.md)。

**实现入口**：[面板资源解析](../../ui-panel/panel.cpp)、[面板更新](../../player/panel_updates.hpp)、[Canvas 绑定](../../cli/canvas-mounts.ts)；[布局实例](../../ui-panel/live.panel.json)。
