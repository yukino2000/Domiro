// SPDX-License-Identifier: MIT
// Author grammar only: compiled targets and runtime capability reports are not inputs.
import type { ConfigField } from './config-metadata';
import { inputComponentIdPattern, inputComponentRectLimit, surfaceInputTypes, surfaceKeyFamilies, surfaceNamedKeys } from './surface-input';
import { defaultWebSurfaceNetwork, webSurfaceExtentLimit, webSurfaceIdPattern, webSurfaceNetworks } from './web-surfaces';
import { shaderGlobalNamePattern } from './shader-host-properties';

const field = (type: ConfigField['type'], description: string, details: Omit<ConfigField, 'type' | 'description'> = {}): ConfigField =>
  ({ type, description, ...details });
const str = (d: string, constraints?: ConfigField['constraints']) => field('string', d, constraints && {constraints});
const num = (d: string, constraints?: ConfigField['constraints'], unit?: string) => field('number', d, {constraints, unit});
const flag = (d: string) => field('boolean', d);
const obj = (d: string, constraints?: ConfigField['constraints'], conditions?: ConfigField['conditions']) => field('object', d, {constraints, conditions});
const arr = (d: string, constraints?: ConfigField['constraints']) => field('array', d, constraints && {constraints});
const one = (d: string, allowed: ConfigField['allowed']) => field('string', d, {allowed});
const ref = (d: string, namespace: string) => str(d, {projectRelative: true, resource: namespace});
const vec = (d: string, length: number, components?: object) => arr(d, {length, finite: true, components});
const id = (d: string) => str(d, {pattern: '^[A-Za-z0-9._:-]{1,96}$'});
const bounds = (minItems: number, maxItems: number) => ({minItems,maxItems});
export const localBehaviorEventTypes = ['entry.change', 'entry.submit', 'button.press', 'pointer'] as const;
const shaderUniformTypes = ['float','vec2','vec3','vec4','bool','bvec2','bvec3','bvec4','int','ivec2','ivec3','ivec4','uint','uvec2','uvec3','uvec4','mat2','mat3','mat4'] as const;
const uniform = field('json', '值须匹配反射的标量、向量或矩阵类型。', {
  constraints:{dynamic:'shader-reflection',oneOf:shaderUniformTypes, finiteFloat32:true, int32:[-2147483648,2147483647], uint32:[0,4294967295],
    matrix:{lengths:[4,9,16],order:'column-major'}},
  conditions:['布尔和整型轨道只支持 step；矩阵只支持普通或全局作用域。'],
});
const fields: Record<string, ConfigField> = Object.create(null);
function group(base: string, entries: Record<string, ConfigField>) {
  for (const [key,value] of Object.entries(entries)) fields[`${base}.${key}`] = value;
}
fields['cameraTextures[]'] = obj('把一个已声明镜头的画面提供给材质。', {
  additionalProperties:false, required:['id','camera','width','height'], totalPixelBudget:1048576,
});
group('cameraTextures[]', {
  id:id('本列表内唯一的纹理名。'), camera:id('必须引用工程 cameras 中已声明的镜头。'),
  width:num('纹理的固定宽度。',{integer:true,minimum:1,maximum:1024},'px'),
  height:num('纹理的固定高度。',{integer:true,minimum:1,maximum:1024},'px'),
});

const scalarSchema = ['object','array','string','boolean','number','integer','null'];
const schemaNode = obj('宿主支持的 JSON Schema 子集（也可用布尔 schema）；不是通用 JSON Schema。', {
  oneOf:['object','boolean'], additionalProperties:false, ref:'toolSchema', dynamic:'recursive-schema',
});
fields.toolSchema = schemaNode;
group('toolSchema', {
  type:one('单个 JSON 类型；properties/required/additionalProperties 要求 object，items/minItems/maxItems 要求 array。',scalarSchema),
  properties:obj('按作者声明的名称映射到子 schema。',{dynamic:'schema-properties'}), 'properties.*':schemaNode,
  required:arr('不重复的必填属性名。',{uniqueItems:true}), 'required[]':str('必填属性名'),
  additionalProperties:schemaNode, items:schemaNode,
  minItems:num('数组最少元素数。',{integer:true,minimum:0,maximum:Number.MAX_SAFE_INTEGER}),
  maxItems:num('数组最多元素数。',{integer:true,minimum:0,maximum:Number.MAX_SAFE_INTEGER}),
  enum:arr('精确 JSON 值匹配。',bounds(1,256)), 'enum[]':field('json','候选 JSON 值'),
  title:str('注释性标题'), description:str('注释性描述'), '$comment':str('注释'),
  examples:arr('注释性示例；不改变验证。'), 'examples[]':field('json','示例 JSON 值'),
  default:field('json','注释性默认；Host 不填充缺失值。'),
});
group('actions', {'sources[]':ref('动作源文件','action')});
fields.action = obj('独立动作 JSON，完整 plan 或仅 wait 的简写。',{format:'domiro.action/1',required:['format','id'],oneOf:[['plan'],['op','durationMs']], additionalProperties:false});
const actionNode = obj('动作树节点，可递归组合；没有旧业务专用面板操作。',{
  ref:'action.plan.root', discriminant:'op', additionalProperties:false,
  variants:{sequence:['children'],parallel:['children'],wait:['durationMs'],emit:['marker'],playUntilMarker:['instance','clip','marker','timeoutMs']},
});
group('action', {
  format:one('动作格式标识',['domiro.action/1']), id:str('工程内唯一动作 ID'),
  op:one('仅等待简写',['wait']), durationMs:num('等待毫秒',{integer:true,minimum:0,maximum:3600000},'ms'),
  plan:obj('完整计划；同一路径累计最长一小时。',{required:['lane','channels','root'],maxDepth:14,maxNodes:256,maxClipWaits:128}),
  'plan.lane':one('调度队列',['foreground','background']), 'plan.channels':arr('声明占用通道（合计包含隐式 clipPlayback）。',{maxItems:32}),
  'plan.channels[]':obj('通道唯一对。',{required:['target','name']}),
  'plan.channels[].target':str('通道目标',{maxUtf8Bytes:128}), 'plan.channels[].name':str('通道名',{maxUtf8Bytes:128}),
  'plan.root':actionNode,
  'plan.root.op':field('string','动作树操作。',{allowed:['sequence','parallel','wait','emit','playUntilMarker'],unsupportedValues:['flyPanel']}),
  'plan.root.children':arr('非空顺序或并行子树。',{minItems:1}), 'plan.root.children[]':actionNode,
  'plan.root.durationMs':num('wait 时长。',{integer:true,minimum:0,maximum:3600000},'ms'),
  'plan.root.marker':str('emit 的标记，或 playUntilMarker 等候的骨骼标记。',{maxUtf8Bytes:256}),
  'plan.root.instance':str('playUntilMarker 的变形实例',{maxUtf8Bytes:128}),
  'plan.root.clip':str('每个绑定网格都定义同片长和标记顺序的片段',{maxUtf8Bytes:128}),
  'plan.root.timeoutMs':num('真实片段标记等待超时。',{integer:true,minimum:1,maximum:3600000},'ms'),
});
fields['actions.plan.root.op'] = fields['action.plan.root.op']!;
group('mcp.tools[]', {
  name:str('唯一公开工具名',{maxUtf8Bytes:128}), action:str('actions.sources 中的动作 ID'),
  description:str('工具描述',{maxUtf8Bytes:4096}),
  inputSchema:obj('工具参数对象 schema。',{type:'object',ref:'toolSchema'}),
  'inputSchema.type':one('工具参数根 schema 必须是对象。',['object']),
});
fields['mcp.tools[]']=obj('公开工具；必须引用一个动作。',{required:['name','action','inputSchema']});
fields['events.public']=arr('唯一类型的公开业务事件。',{maxItems:64});
group('events.public[]', {
  type:field('string','唯一业务类型；不得使用 UI、框架或 message.* 保留名。',{constraints:{maxUtf8Bytes:128},unsupportedValues:['entry.change','entry.submit','button.press','pointer']}),
  description:field('string','事件描述',{default:'',constraints:{maxUtf8Bytes:4096}}), visibility:one('公开事件可见性',['public']),
  scope:field('object','当前用户或明确的许可/会话对。',{constraints:{oneOf:[{const:'current-user'},{required:['permission','session']}],pattern:'^[A-Za-z0-9][A-Za-z0-9._-]{0,127}$'}}),
  'scope.permission':str('读取许可名'), 'scope.session':str('会话名'),
  publisher:obj('四种发布者互斥；原生发布者必须显式写 runtime。',{oneOf:[['program'],['program','runtime'],['grab'],['action','marker']]}),
  'publisher.runtime':one('仅原生程序填写；省略时 program 只指 JS/TS。',['native']),
  'publisher.action':str('公开工具名'), 'publisher.marker':str('该工具计划中的真实 emit 标记'),
  'publisher.grab':obj('抓取实例与阶段。',{required:['instance','phase']}),
  'publisher.grab.instance':id('声明了抓取的场景实例'), 'publisher.grab.phase':one('抓取阶段',['pressed','released','cancelled']),
  payloadSchema:obj('公开载荷 schema；必须封闭额外属性。',{type:'object',additionalProperties:false,ref:'toolSchema'}),
  'payloadSchema.type':one('公开载荷根 schema 必须是对象。',['object']),
  'payloadSchema.additionalProperties':field('boolean','拒绝未声明字段。',{allowed:[false]}),
  payload:obj('动作／抓取发布者的静态对象；程序发布者不得声明。',{dynamic:'payloadSchema'}),
  'payload.*':field('json','项目 payloadSchema 约束的 JSON 值。',{constraints:{dynamic:'payloadSchema'}}),
});
fields['events.public[]']=obj('一个发布类型；载荷必须符合 schema。',{required:['type','visibility','scope','publisher','payloadSchema']});
fields['messages.inbound']=arr('允许从双向连接投递的命名消息。',bounds(1,64));
fields['messages.inbound[]']=obj('入站消息；不自动进入公开事件目录。',{required:['type','payloadSchema']});
group('messages.inbound[]',{
  type:str('唯一消息名',{pattern:'^[A-Za-z0-9._-]{1,120}$'}),
  description:field('string','消息说明',{default:'',constraints:{maxUtf8Bytes:4096}}),
  payloadSchema:obj('封闭的消息载荷对象。',{type:'object',additionalProperties:false,ref:'toolSchema'}),
  'payloadSchema.type':one('入站载荷根 schema 必须是对象。',['object']),
  'payloadSchema.additionalProperties':field('boolean','拒绝未声明字段。',{allowed:[false]}),
});

for (const base of ['camera','cameras[]']) {
  fields[`${base}.exposure`] = field('number','该摄像机在线性 HDR 与显示色调映射之间应用一次的倍率（Vulkan）。',
    {default:1, exclusiveMinimum:0, constraints:{maximum:65504, finiteFloat32:true}, unit:'ratio', apply:'rebuild'});
  group(base, {eye:vec('相机眼位置（世界坐标）',3),target:vec('观察目标（世界坐标）',3),up:vec('非零且与视线不平行的向上向量',3)});
}
fields.globalConfig = obj('当前用户配置文件 ~/.domiro/config.json；仅构建时读取。',
  {format:'domiro.config/1', required:['format'], additionalProperties:false});
fields['globalConfig.format'] = one('当前用户配置格式', ['domiro.config/1']);
for (const base of ['globalConfig.environment','environment','camera.environment','cameras[].environment']) {
  fields[base] = obj('仅包含环境光；构建时按全局 → 工程 → 选中镜头逐字段解析。',{additionalProperties:false});
  fields[`${base}.ambient`] = obj('普通有光照材质的环境光设置，不改变背景天空。',{additionalProperties:false});
  group(`${base}.ambient`, {
    enabled:field('boolean','启用环境光；显式 false 不继承。',{default:true}),
    source:field('string','颜色或已声明的场景天空。',{allowed:['color','sky'],conditions:['省略时：有场景天空为 sky，否则为 color。']}),
    color:field('array','color 来源的线性 RGB。',{default:[0,0,0],constraints:{length:3,components:{minimum:0,maximum:1}}}),
    intensity:field('number','非负有限 binary32 倍率；显式 0 不继承。',{default:1,constraints:{minimum:0,finiteFloat32:true}}),
  });
}
fields['cameras[]']=obj('唯一命名相机。',{required:['id','projection','eye','target','up']});
group('cameras[]', {
  id:id('相机 ID'), orthoHeight:num('正交可见高度（只适用于正交镜头）',{exclusiveMinimum:0},'world-unit'),
  fovYDegrees:num('透视垂直视场角',{exclusiveMinimum:0,exclusiveMaximum:180},'degree'),
  near:num('近裁剪距离，必须小于 far',{exclusiveMinimum:0},'world-unit'),
  far:num('远裁剪距离，必须大于 near',{exclusiveMinimum:0},'world-unit'),
  postProcess:field('string','使用主视口 CanvasItem 在全视口替换相机画面和透明度。',{
    constraints:{pattern:'^[A-Za-z0-9._:-]{1,96}$',ref:'canvasItems[].id'},
    conditions:['要求 hint_screen_texture、blend_disabled 和 unshaded；不能提供纹理或贴图。','该项不参与 HUD 绘制，不能绑定输入组件或网页。'],
  }),
});
fields['viewports[]']=obj('视口相机声明（每个呈现视口唯一）。',{required:['id','camera']});
fields['viewports[].id']=id('与呈现表面的 viewport 匹配');
fields['profiles.*']=obj('按名称选取的构建覆写；只允许 rendering。',{dynamic:'profile-names',additionalProperties:false});
fields['profiles.*.rendering']=obj('渲染覆写；空对象重置该组。',{ref:'rendering'});

fields['display.surfaces']=arr('首项主表面及可选副表面。',bounds(1,16));
fields['display.surfaces[]']=obj('单个桌面呈现表面。',{required:['id','viewport','layer','extent']});
group('display.surfaces[]', {
  id:id('工程内唯一表面 ID'), viewport:id('唯一视口 ID'), layer:one('窗口层',['regular','overlay','wallpaper']),
  extent:obj('fixed 为固定 DIP，monitor 使用显示器区域。',{discriminant:'mode',variants:{fixed:['unit','width','height'],monitor:[]}},['wallpaper 必须为无边、不可移动、不可缩放的 monitor。']),
  'extent.unit':one('仅 fixed 时必填的单位',['dip']), borderless:flag('无窗口边框'), transparent:flag('透明合成窗口'),
  windowMovable:flag('是否允许用户移动窗口'), resizable:flag('是否允许用户调整窗口大小'),
});
fields['audio[]']=obj('音轨，Windows 桌面播放。',{required:['id','action','source'],optional:['volumeDb','loop','spatial'],additionalProperties:false});
group('audio[]',{
  id:id('唯一的音轨 ID'),action:str('启动播放的工具名；动作结束或被打断时停止'),
  source:str('工程根目录下的 PCM16 WAV，8–96 kHz，单/双声道。去重后合计不超过 32 MiB。'),
  volumeDb:num('增益，默认 0。',{minimum:-80,maximum:0},'dB'),loop:flag('动作存活期间循环，默认 false'),
  spatial:obj('可选。指定后要求单声道，由主视口相机监听。',{required:['position'],optional:['unitSize','maxDistance','panningStrength']}),
});
group('audio[].spatial',{
  position:arr('世界坐标 [x,y,z]，每轴绝对值不超过 1e8。',{length:3}),
  unitSize:num('满增益半径，默认 1，超出后按距离反比衰减。',{minimum:0.001,maximum:1e8}),
  maxDistance:num('最大距离，默认 0 不截断；正值时额外线性衰减至零。',{minimum:0,maximum:1e8}),
  panningStrength:num('立体声声像强度，默认 1。',{minimum:0,maximum:1}),
});
fields['inputComponents[]']=field('object','命中测试组件，可绑定主表面 CanvasItem 或空间网页，两者互斥。',{
  platforms:['win32','linux'],constraints:{required:['id','surface','rect'],oneOf:[[],['canvasItem'],['webSurface']],additionalProperties:false},
});
group('inputComponents[]',{
  id:id('工程内全局唯一的输入组件 ID'),
  surface:id('精确表面 ID；未声明 display 时为 main'),
  rect:field('array','命中矩形 [x,y,w,h]；任一边为零时不命中。',{
    platforms:['win32','linux'],unit:'viewport physical px',
    constraints:{length:4,integer:true,x:[-inputComponentRectLimit,inputComponentRectLimit],
      y:[-inputComponentRectLimit,inputComponentRectLimit],width:[0,inputComponentRectLimit],height:[0,inputComponentRectLimit]},
    conditions:['Canvas 绑定的初始 w/h 必须等于项目 CanvasItem 尺寸；运行中只可移动，或将两边同时置零来禁用。'],
  }),
  canvasItem:field('string','绑定主表面上已声明、未被其他组件绑定的 CanvasItem。',{
    platforms:['win32','linux'],constraints:{pattern:inputComponentIdPattern,ref:'canvasItems[].id'},
    conditions:['其线性仿射部分必须为单位矩阵，不得另设 clip；运行中组件矩形控制该项的位置及裁剪。'],
  }),
  webSurface:field('string','绑定主表面的空间网页；每个网页最多绑定一个输入组件。',{
    platforms:['win32','linux'],constraints:{pattern:webSurfaceIdPattern.source,ref:'webSurfaces[].id'},
    conditions:['仅用于 spatial:true。初始宽高必须为正，矩形只限定输入区域，不决定材质几何；运行中可将宽高置零暂停网页。'],
  }),
});
const shaderGlobalRef = { pattern:shaderGlobalNamePattern.source, ref:'shaderGlobals.*' };
fields['webSurfaces[]']=field('object','把本地网页绑定到主视口 CanvasItem 或空间材质。',{
  platforms:['win32','linux'],constraints:{required:['id','entry','width','height'],oneOf:[['canvasItem'],['spatial']],additionalProperties:false},
});
group('webSurfaces[]',{
  id:str('唯一网页表面 ID；空间网页不可与 cameraTextures 中的纹理同名。',{pattern:webSurfaceIdPattern.source}),
  entry:str('专用子目录内的本地 HTML 入口；包含该目录内的普通资源文件，不跟随链接。',{projectRelative:true}),
  width:num('网页视口宽度',{integer:true,minimum:1,maximum:webSurfaceExtentLimit},'px'),
  height:num('网页视口高度',{integer:true,minimum:1,maximum:webSurfaceExtentLimit},'px'),
  network:field('string','网页运行时的网络策略：browser 允许浏览器按其安全策略联网，offline 禁止联网。入口仍须为本地 HTML。',{
    platforms:['win32','linux'],allowed:webSurfaceNetworks,default:defaultWebSurfaceNetwork,
  }),
  canvasItem:str('已声明且不设置 texture 的 CanvasItem；每个目标只能绑定一次。',{ref:'canvasItems[].id'}),
  spatial:field('boolean','允许空间材质采样该网页；须有 material.uniforms.*.webSurface 引用。',{
    platforms:['win32','linux'],allowed:[true],conditions:['与 canvasItem 互斥；不绑定输入组件时仍显示网页。'],
  }),
  localDamage:obj('全局值匹配时允许局部重绘。',{
    required:['shaderGlobal','equals'],additionalProperties:false,
  },['仅用于 spatial:true。作者保证匹配时所有网页采样都在未变形三角形的片元阶段直接使用 UV0，且只使用边缘钳制的最近邻或线性过滤。场景中若有深度纹理读取，只允许读取本像素周围 2 像素以内的深度（含过滤范围）；不得有其他跨像素影响，不满足时请省略此字段。']),
  'localDamage.shaderGlobal':str('控制局部重绘的工程 vec4 全局变量名。',{...shaderGlobalRef,shaderType:'vec4'}),
  'localDamage.equals':arr('四个分量按 float32 精确相等时，局部采样承诺生效。',{length:4,finiteFloat32:true}),
});
fields['ui.panels']=arr('原生面板实例。',{maxItems:256});
fields['ui.panels[]']=obj('面板声明并引用同 ID 面板资源。',{required:['id','source']});
group('ui.panels[]', {
  id:id('唯一面板 ID'), source:ref('面板 JSON 路径（UTF-8，最多 256 KiB）','panel'),
  size:field('array','独立窗口初始客户区尺寸。',{unit:'DIP',constraints:{length:2,integer:true,minimum:1,maximum:4096},conditions:['与 inSurface 互斥；显式尺寸须由 Player 支持。']}),
  borderless:field('boolean','独立弹窗无窗口边框。',{platforms:['win32'],conditions:['与 inSurface 互斥。']}),
  'inSurface.surface':id('主表面 ID'), 'inSurface.rect':field('array','表面局部 [x,y,width,height]。',{unit:'DIP',constraints:{length:4,integer:true,origin:[0,16384],size:[1,4096]}}),
  transform:obj('整板起始变换。',{additionalProperties:false}), 'transform.space':one('只允许受支持的整板 position 使用工作区归一化模式。',['travel']),
  canvasShaders:obj('按已声明面板表面节点 ID 绑定 CanvasItem 着色器。',{dynamic:'panel-surface-nodes',maxMounts:64},['Vulkan；须有实际节点表面。']),
});

const bindingVariants = {
  'surface.show':['surface'], 'surface.hide':['surface'], 'panel.show':['panel'], 'panel.hide':['panel'],
  'model.mount':['instance'], 'model.unmount':['instance'], 'camera.activate':['viewport','camera'],
  'animation.play':['instance','clip','loop?'], 'animation.pause':['instance','clip'], 'animation.resume':['instance','clip'],
  'animation.seek':['instance','clip','seconds'], 'animation.rate':['instance','clip','rate'],
  'animation.parameter':['instance','parameter','valueFrom'], 'animation.ik':['instance','ik','targetFrom?','poleFrom?','clear?'],
  'animation.morph':['instance','morph','weightFrom?','clear?'], 'property.play':['clip','loop?'],
  'material.tint':['instance','material','rgb?','clear?'],
  'panel.update':['panel','target','mutation','textArg?','keyArg?','stateArg?','template?','node?'],
};
fields['presentation.bindings']=arr('工具和 emit 标记对唯一。',{maxItems:256});
fields['presentation.bindings[]']=obj('标记发出时执行一个呈现操作。',{required:['action','marker','op'],discriminant:'op',variants:bindingVariants,additionalProperties:false});
group('presentation.bindings[]', {
  action:str('公开工具名'), marker:str('该工具实际 emit 的标记'),
  op:field('string','按操作变体选择字段。',{allowed:Object.keys(bindingVariants),unsupportedValues:['panel.flight','panel.toss']}),
  surface:id('目标表面'), panel:id('目标面板实例'), instance:id('目标场景实例'), clip:str('变形片段名或 propertyClips ID'),
  loop:flag('循环播放（仅 play）'), viewport:id('视口 ID'), camera:id('相机 ID'),
  seconds:num('定位到同片长的时间（0 到 duration）。',{minimum:0},'s'), rate:num('播放速率',{minimum:0.125,maximum:8}),
  material:ref('目标实例使用的材质路径','material'), rgb:vec('线性 RGB；与 clear:true 互斥',3,{minimum:0,maximum:1}),
  clear:field('boolean','清除颜色／IK／morph 覆写；只接受 true。',{allowed:[true]}),
  parameter:str('变形图参数'), valueFrom:str('声明的数值或布尔工具参数'), ik:str('IK 链 ID'), morph:str('形态目标 ID'),
  targetFrom:str('工具目标向量参数'), poleFrom:str('工具极向量参数'), weightFrom:str('工具形态权重参数'),
  target:str('固定文本、按钮或 scrollList 节点 ID，按 mutation 匹配'),
  mutation:field('string','面板树更新操作',{allowed:['setText','appendText','setPresence','putChild','removeChild'],
    constraints:{variants:{setText:['textArg','node?','keyArg?'],appendText:['textArg','node?','keyArg?'],setPresence:['stateArg'],putChild:['template','keyArg'],removeChild:['keyArg']}},
    conditions:['追加要求 selectable text；node 与 keyArg 一起选择模板实例内的文本。']}),
  textArg:str('工具输入中的必填字符串参数'), keyArg:str('工具输入中的实例键参数'),
  stateArg:str('工具的可见性状态参数',{allowedValues:['visible','hidden','collapsed','unmounted']}),
  template:str('目标 scrollList 的命名子树模板'), node:str('模板实例中的局部文本节点 ID'),
});

fields.propertyClips=arr('共享属性片段表；总计最多 16384 个键。',bounds(1,64));
fields['propertyClips[]']=obj('命名通用属性片段。',{required:['id','duration','tracks']});
fields['propertyClips[].id']=id('工程内唯一片段 ID');
fields['propertyClips[].tracks']=arr('片段内同一属性目的地不重复。',bounds(1,64));
fields['propertyClips[].tracks[]']=obj('一个属性轨道。',{required:['target','keys']});
const hostTargets = {model:['property'],material:['property','instance?'],panel:['property','node?','space?'],
  camera:['property'],
  light:['property'],fogVolume:['property'],sky:['property'],canvasItem:['property'],particleEmitter:['property'],
  canvasLight:['property'],canvasOccluder:['property'],
  textureBlit:['property'],shaderGlobal:['property']};
const trackTarget=obj('恰选一个宿主与 property；着色器名称是运行于构建验证的项目约束。',
  {variants:hostTargets,additionalProperties:false},['工程反射字段不会通过 config 查询读取／编译着色器。']);
const targets:Record<string, ConfigField> = {
  model:id('存在且可写的模型实例；不能是父实例或被其他变换作者控制'), material:ref('渲染中的材质文件','material'),
  instance:id('仅用于每实例 material uniform'), panel:id('面板实例 ID'), node:str('非根节点；使用 panel uniform 时为 CanvasItem 节点'),
  space:one('仅支持的整板 position 可选择工作区归一化模式',['travel']),
  fogVolume:id('雾体积 ID'), sky:id('天空着色宿主 ID'), canvasItem:id('主视口画布四边形 ID'),
  canvasLight:id('主视口二维灯光 ID'),canvasOccluder:id('主视口二维遮挡轮廓 ID'),
  light:str('场景 lights 中的精确 3D 光源 ID（区分大小写）。',{maxBytes:256}),
  particleEmitter:id('粒子发射器 ID'), textureBlit:id('纹理传递通道 ID'), shaderGlobal:id('工程中声明的全局 uniform 名'),
  property:field('string','选择宿主的实际属性。',{constraints:{variants:{
    camera:['view'],
    model:['transform.position','transform.scale','transform.rotation'],panel:['transform.position','transform.scale','transform.rotation','uniforms.<name>'],
    material:['opacity','uniforms.<name>'], light:['position','direction'],shaderGlobal:['value'],otherShaderHosts:['uniforms.<name>'],
    canvasLight:['position','enabled'],canvasOccluder:['position','enabled'],
  },dynamic:'shader-reflection'},conditions:['材质 opacity 只接受共享 blend；普通主表面内嵌整板仅支持相对 position。',
    '3D 灯 position 是 omni/spot 世界坐标；direction 是 directional/spot 非零向量并归一化。近反向方向需中间键或 step。',
    '二维灯/轮廓 position 是相对于项目初始位置的二维偏移；仅点光接受 position。enabled 是布尔阶跃。']}),
};
fields['propertyClips[].tracks[].target']=trackTarget;
group('propertyClips[].tracks[].target',targets);
fields['propertyClips[].tracks[].target.camera']=id('命名相机 ID，或已打包的单相机 default。仅限动画，不可作脚本授权。');
group('propertyClips[].tracks[]', {
  interpolation:field('string','关键帧插值；布尔和整型标量或向量轨道默认为 step，其余默认为 linear。',{allowed:['linear','step'],constraints:{defaultByType:{bool:'step',bvec:'step',int:'step',ivec:'step',uint:'step',uvec:'step',other:'linear'}}}),
  keys:arr('从时间 0 开始，严格递增且不超过 duration。',bounds(1,256)),
  'keys[]':obj('一个时间和值。',{required:['time','value']}), 'keys[].time':num('以秒计的关键时间。',{minimum:0},'s'),
  'keys[].value':field('json','依目标选择数值、向量、布尔值或相机姿态。',{constraints:{oneOf:['number','array','boolean','object'],variants:{
    'camera.view':{target:'vec3',rotation:'unit XYZW, local +Z toward eye, shortest arc',distance:[0.001,1e8],perspective:'fovYDegrees [0.001,180)',orthographic:'orthoHeight [0.001,1e8]'},
    'model.position':{length:3},'model.scale':{length:3,exclusiveMinimum:0},'model.rotation':{length:4,unitQuaternion:'XYZW',tolerance:1e-5},
    'panel.position':{length:2,relative:[-16384,16384],travel:[0,1]},'panel.scale':{length:2,exclusiveMinimum:0,maximum:8},
    'panel.rotation':{minimum:-360000,maximum:360000,unit:'degree-clockwise'},'material.opacity':{minimum:0,maximum:1},
    uniform:{dynamic:'shader-reflection',oneOf:shaderUniformTypes,discreteInterpolation:'step'},
  }}}),
});

fields['behaviors.modules']=arr('JS/TS 模型行为或独立 app program；运行时能力须按模块声明。',bounds(1,64));
fields['behaviors.modules[]']=obj('model 与 program 二选一；独立程序不能持有模型引用。',{oneOf:[['model','module'],['program','module']]});
group('behaviors', {fixedStep:obj('固定步参数。',{required:['dt','steps']}), 'fixedStep.dt':field('number','固定步秒数。',{unit:'s',default:1/60,constraints:{exclusiveMinimum:0,maximum:1}}), 'fixedStep.steps':field('number','每次离屏行为试算步数。',{default:1,constraints:{integer:true,minimum:1,maximum:120}})});
group('behaviors.modules[]', {
  model:id('绑定模型的场景实例'), module:ref('JS/TS 工程文件，路径至多 127 UTF-8 字节','behaviorModule'),
  refs:arr('不重复的已声明模型引用。',{maxItems:64}), 'refs[]':id('被引用的模型实例'),
  capabilities:obj('显式权限清单（不给未声明的外部权限）。'),
  'capabilities.actions':arr('允许调用的公开动作名'), 'capabilities.actions[]':str('已声明的工具名'),
  'capabilities.positions':one('只读模型位置能力',['read']),
});
fields.behaviorModule=obj('工程内 .js 或 .ts 脚本工厂；不是 JSON 属性树。',{extensions:['.js','.ts'],maxBytes:131072,sourceKind:'script-factory'},['查询不读取、运行或评估脚本。']);
fields['nativeFrame.modules']=arr('原生帧模块声明，需 Domiro 私有 C/C++ 工具链。');
fields['nativeFrame.modules[]']=obj('绑定场景模型，或声明 ABI 4 的无模型控制器。',{oneOf:[['model','sources'],['program','sources']]});
group('nativeFrame.modules[]', {
  model:id('唯一场景实例'), sources:arr('工程内不同的 .c/.cpp 源文件',bounds(1,32)), 'sources[]':ref('C/C++ 源路径','nativeFrameSource'),
  program:field('string','无模型控制器的唯一身份。',{constraints:{pattern:'^[A-Za-z0-9_.-]{1,128}$'},
    conditions:['仅 ABI 4；与 model 互斥，不得与场景实例重名，不可声明 refs 或 positions。']}),
  refs:arr('模型绑定的显式引用及访问权；控制器禁止声明',{maxItems:32}), 'refs[]':obj('模型引用。',{required:['alias','model','writable']}),
  'refs[].alias':str('模块内唯一引用别名'), 'refs[].model':id('被引用的模型实例'), 'refs[].writable':flag('允许写该模型'),
  actions:arr('允许发起的工具白名单',{maxItems:64,uniqueItems:true}), 'actions[]':str('已声明工具名',{maxUtf8Bytes:128}),
  capabilities:obj('C/C++ ABI 4 的显式运行时授权。',{minProperties:1,additionalProperties:false},
    ['events、localEvents、frameworkEvents、projection、uiText；仅模型绑定可加 positions。actions、properties 仍直属模块。','未声明的能力不授予。']),
});
fields['nativeFrame.modules[].capabilities.positions']=field('string','只观察自身位置，不占其写入权。',{allowed:['read'],
  conditions:['仅 ABI 4 模型绑定；省略保留自身写权。不会减去单独声明的 writable 引用。']});
fields.nativeFrameSource=obj('编译器读取的 C/C++ 源文件，不是 JSON。',{extensions:['.c','.cpp']},['查询不运行编译器。']);
for (const base of ['behaviors.modules[].capabilities.properties','nativeFrame.modules[].properties']) {
  fields[`${base}[]`]=obj('显式属性授权，写权限必须独占属性写者。',{required:['target','access']});
  fields[`${base}[].target`]=obj('属性轨道目标（不含相机）、原生文本目标，或输入组件的 rect。',{ref:'propertyClips[].tracks[].target',exclude:['camera']},['原生属性需匹配 SDK ABI。']);
  group(`${base}[].target`, {...targets,component:id('已声明的 inputComponents[].id；与 property:rect 配对'),
    property:field('string','轨道属性、文本节点的 text，或输入组件的 rect。',{constraints:{ref:'propertyClips[].tracks[].target.property',extra:['text','rect']}})});
  fields[`${base}[].access`]=one('授权读、写或读写',['read','write','readWrite']);
}

group('deformation[]', {
  rig:ref('所属骨架','rig'), skins:arr('每个变形网格的蒙皮绑定。',{minItems:1}),
  'skins[]':obj('网格和蒙皮路径对。',{required:['mesh','skin']}), 'skins[].mesh':ref('模型所属网格','mesh'), 'skins[].skin':ref('绑定的蒙皮','skin'),
  clips:obj('本实例片段名到源文件的映射。',{dynamic:'clip-names'}), 'clips.*':ref('同 rig 的片段文件','clip'),
  restClip:str('clips 中的初始片段名'), graph:obj('原生 pose loader 校验的动画图。'), ik:arr('双骨 IK 链'),
});
fields['deformation[]']=obj('每个变形实例只能声明一次。',{required:['instance','rig','skins','clips']});
fields['attachments[]']=obj('刚体挂接。',{required:['instance','mesh','source','jointFromModel']});
group('attachments[]', {instance:id('目标刚体实例'),mesh:ref('目标模型网格','mesh'), source:obj('源变形模型、网格与关节。',{required:['instance','mesh','joint']}),
  'source.instance':id('源变形实例'), 'source.mesh':ref('源变形网格','mesh'), 'source.joint':str('源骨架关节 ID')});
fields['jointChains[]']=obj('一个被动关节链作用域。',{required:['instance','mesh','joints'],additionalProperties:false});
group('jointChains[]',{
  instance:id('变形实例'), mesh:ref('绑定到实例的变形网格','mesh'),
  'joints[]':id('按父子顺序的关节 ID'),
  tip:field('array','末关节局部空间中的虚拟端点偏移；允许单关节链。',{
    unit:'rig-unit', constraints:{length:3,finite:true,vectorLength:{minimum:1e-6,maximum:10000}},
  }),
  stiffness:field('number','弹簧恢复刚度；零保留旧链行为。',{default:0,unit:'s⁻²',constraints:{minimum:0,maximum:10000,finite:true}}),
  motion:obj('骨架空间的参考运动。先绕 pivot 旋转，再加平移。',{
    additionalProperties:false, anyOf:[['translation'],['rotation']],
  },['同一实例和网格的所有链必须使用相同的 motion，或全部省略。']),
  'motion.translation':str('工程 shaderGlobals 中的 vec3 平移名称，使用骨架单位。',{...shaderGlobalRef,shaderType:'vec3'}),
  'motion.rotation':str('工程 shaderGlobals 中的 vec4 旋转名称，四元数按 xyzw 排列；初值不能为零，Player 会归一化。',{...shaderGlobalRef,shaderType:'vec4'}),
  'motion.pivot':field('array','骨架空间旋转枢轴。',{
    default:[0,0,0], unit:'rig-unit', constraints:{length:3,finite:true,components:{minimum:-10000,maximum:10000}},
  }),
});
fields['interaction.grabs']=arr('静态或交互刚体抓取声明。',bounds(1,256));
fields['interaction.grabs[]']=obj('网格面抓取；rig 还需要 body 与 point。',{required:['instance','mesh','face','mode'],discriminant:'mode',variants:{static:[],rig:['body','point']}});
group('interaction.grabs[]',{instance:id('目标实例'),mesh:ref('目标网格','mesh'),face:str('目标面 ID'),mode:one('抓取类型',['static','rig']),body:id('当前交互骨架的刚体 ID'),point:vec('刚体局部抓取点',3)});
fields['interaction.rigs']=arr('交互刚体及约束。',{maxItems:64});
fields['interaction.rigs[]']=obj('每个交互骨架须由抓取声明引用。',{required:['instance','mesh','bodies','joints']});
group('interaction.rigs[]',{instance:id('变形实例'),mesh:ref('变形网格','mesh'),bodies:arr('关联变形关节的刚体'),joints:arr('父子刚体约束'),
  'bodies[]':obj('单个刚体'), 'bodies[].id':id('刚体 ID'),'bodies[].joint':str('所属骨骼关节'),
  'bodies[].mass':num('质量（0 固定）',{minimum:0}),'bodies[].inertia':vec('主惯量分量',3),
  'bodies[].boneFromBody':obj('从刚体到骨骼的刚性位姿'),returnSeconds:num('释放后的回归时长',{minimum:0},'s'),
  gravity:vec('重力向量',3),dampingPerSecond:num('每秒阻尼',{minimum:0}), 'joints[]':obj('父子刚体关节约束')});

const canvasCommon={shader:ref('工程内 canvas_item .gdshader/.shader','shader'),texture:ref('有界 top-left 未压缩 TGA','texture'),
  normalTexture:ref('可选的密封法线数据 TGA','texture'),specularTexture:ref('可选的密封镜面数据 TGA','texture'),
  specularShininess:vec('镜面 RGB/光泽 A 的线性乘数（默认全 1）',4,{minimum:0,maximum:1}),
  color:vec('渲染 RGBA',4,{minimum:0,maximum:1}),uniforms:obj('只覆盖已反射的非 global uniform。',{dynamic:'shader-reflection'}),'uniforms.*':uniform};
fields['canvasItems[]']=obj('主视口中的 Vulkan 或 WGL/OpenGL 着色四边形。',{required:['id','rect','shader']});
group('canvasItems[]',{...canvasCommon,id:id('唯一四边形 ID'),rect:vec('画布空间 [x,y,width,height]，宽高在 (0,8192]',4),
  clip:arr('整数视口裁剪矩形',{length:4,origin:[-32768,32768],size:[1,8192]}),transform:vec('2D 非奇异仿射 [a,b,c,d,tx,ty]',6),
  lightMask:field('number','与光源 mask 按位相交；0 禁用全部光源',{constraints:{integer:true,minimum:0,maximum:65535},default:1})});
fields['canvasLights[]']=obj('主视口中最多 8 个 CanvasItem 光源，不作用于原生面板。',{required:['id','kind']});
group('canvasLights[]',{id:id('唯一光源 ID'),kind:one('定向或点光源',['directional','point']),
  direction:vec('仅 directional 必填，指向光源的非零向量',2,{minimum:-32768,maximum:32768}),
  position:vec('仅 point 必填，二维画布坐标',2,{minimum:-32768,maximum:32768}),
  size:vec('仅 point 必填，围绕 position 的纹理覆盖宽高',2,{minimum:1,maximum:32768}),
  texture:ref('仅 point 可选的密封 TGA；未指定时为白色','texture'),
  height:num('directional 为 0..1，point 为 0..32768 像素',{minimum:0,maximum:32768}),
  color:vec('光源 RGBA',4,{minimum:0,maximum:1}),energy:num('光源能量',{minimum:0,maximum:64}),
  mask:field('number','接收光源的四边形位掩码',{constraints:{integer:true,minimum:1,maximum:65535},default:1}),
  blend:one('对画布颜色应用 LIGHT 的混合操作',['add','sub','mix'])});
group('canvasLights[]',{enabled:flag('是否启用（默认开启）'),shadowMask:num('与遮挡轮廓 mask 按位相交；0 不投影',{integer:true,minimum:0,maximum:65535}),
  shadowColor:vec('遮挡处的 RGBA，默认透明黑',4,{minimum:0,maximum:1})});
group('canvasProjection',{origin:vec('主视口左上角的画布坐标',2,{minimum:-32768,maximum:32768}),zoom:num('均匀画布缩放',{minimum:.125,maximum:8})});
fields['canvasOccluders[]']=obj('显式的闭合遮挡轮廓，不从图像生成。',{required:['id','points']});
group('canvasOccluders[]',{id:id('唯一轮廓 ID'),position:vec('作者轮廓的初始位置',2,{minimum:-32768,maximum:32768}),
  points:arr('局部闭合轮廓顶点（不重复终点）',{minItems:3,maxItems:24,maxTotalPoints:64}),
  'points[]':vec('局部坐标',2,{minimum:-32768,maximum:32768}),enabled:flag('是否启用，默认开启'),
  sdf:flag('是否贡献 SDF，默认开启'),mask:num('光源遮挡测试位掩码',{integer:true,minimum:0,maximum:65535})});
fields['ui.panels[].canvasShaders.*']=obj('一个已声明面板表面节点上的 Vulkan canvas_item。',{required:['shader']});
group('ui.panels[].canvasShaders.*',canvasCommon);
fields['textureBlits[]']=obj('Vulkan texture_blit 执行通道。',{required:['id','shader','sources','targets','rect']},['目标纹理尺寸相同，区域须在目标内，单通道不能读写同一贴图。']);
group('textureBlits[]',{id:str('唯一通道标识',{pattern:'^[A-Za-z_][A-Za-z0-9_-]{0,63}$'}),
  'sources[]':ref('输入 TGA 路径','texture'),'targets[]':ref('输出目标 TGA 路径','texture'),
  modulate:field('array','RGB 与 Alpha 调制。',{default:[1,1,1,1],constraints:{length:4,finiteFloat32:true}}),
  uniforms:obj('按反射名称赋值。',{dynamic:'shader-reflection'}),'uniforms.*':uniform});
fields['materialUniformOverrides[]']=obj('每个实例/材质对最多一条。',{required:['instance','material','uniforms']});
group('materialUniformOverrides[]',{instance:id('使用该材质的模型实例'),material:ref('材质路径','material'),'uniforms.*':uniform});
fields['shaderGlobals.*']=obj('由作者命名的全局 uniform 初值，须被至少一个已使用 shader 以相同类型声明。',{dynamic:'shader-globals',namePattern:shaderGlobalNamePattern.source,required:['type','value'],additionalProperties:false});
fields['shaderGlobals.*.type']=one('全局值类型',shaderUniformTypes);
fields['shaderGlobals.*.value']=uniform;

const sharedCapabilityFields = {
  events:arr('允许监听的公开事件类型',{maxItems:16,uniqueItems:true}),
  'events[]':str('已声明的精确公开事件类型',{maxUtf8Bytes:128}),
  localEvents:arr('本地 UI 事件的精确监听授权。',{maxItems:16,uniqueItems:true}),
  'localEvents[]':obj('精确的面板和节点选择器。',{required:['panel','node','type']}),
  'localEvents[].panel':id('声明的面板实例'), 'localEvents[].node':id('允许接收此类事件的节点'),
  'localEvents[].type':field('string','本地 UI 事件类型',{allowed:localBehaviorEventTypes,
    conditions:['目标类型必须匹配；pointer 仅 Windows 且节点须显式开启 pointer:true。']}),
  frameworkEvents:arr('框架／入站消息／网页消息／桌面表面输入的精确监听授权。',bounds(1,16)),
  'frameworkEvents[]':obj('type 决定必填的选择器。',{required:['type'],variants:{
    'action.*':['action'],'animation.*':['instance','clip'],'property.*':['clip'],'panel.*':['panel'],
    'connection.changed':[],'message.<declared-inbound-type>':[],
    'input.pointer':['surface'],'input.key':['surface','key'],
    'web.message':['page'],
  },optionalByVariant:{'input.pointer':['component']}}),
  'frameworkEvents[].type':field('string','固定框架事件或精确入站消息名 message.<type>。',{
    constraints:{dynamic:'declared-inbound-messages',fixedValues:[
      'action.started','action.completed','action.interrupted','action.cancelled','action.failed',
      'animation.started','animation.completed','animation.interrupted','property.started','property.completed',
      'property.interrupted','panel.shown','panel.hidden','connection.changed','web.message',
      ...surfaceInputTypes,
    ]},
  }),
  'frameworkEvents[].action':str('精确公开工具名'), 'frameworkEvents[].instance':str('精确变形实例'),
  'frameworkEvents[].clip':str('骨骼片段或属性片段'), 'frameworkEvents[].panel':str('精确面板实例'),
  'frameworkEvents[].page':field('string','接收入站消息的精确网页表面 ID。',{
    platforms:['win32','linux'],constraints:{pattern:webSurfaceIdPattern.source,ref:'webSurfaces[].id'},
    conditions:['仅 web.message 必填；只接收该网页表面的消息。事件 data.page 由 Player 设置，网页不能覆盖。'],
  }),
  'frameworkEvents[].surface':field('string','表面输入的精确表面 ID；省略 display 时为 main。',{
    platforms:['win32'],constraints:{pattern:'^[A-Za-z0-9._:-]{1,96}$'},
    conditions:['仅 input.pointer 或 input.key，且只在桌面 Player；overlay 与 wallpaper 的键盘订阅要求表面声明至少一个组件。'],
  }),
  'frameworkEvents[].key':field('string','精确键代码；Any 监听该表面的全部焦点键。',{
    platforms:['win32'],constraints:{namedValues:surfaceNamedKeys,patterns:surfaceKeyFamilies.map(pattern=>`^(?:${pattern})$`)},
    conditions:['仅 input.key 必填。VK1–VK254 不得有前导零；对应同一 W3C 代码的数字别名视为重复。'],
  }),
  'frameworkEvents[].component':field('string','指针订阅的精确输入组件 ID。',{
    platforms:['win32'],constraints:{pattern:inputComponentIdPattern,ref:'inputComponents[].id'},
    conditions:['仅 input.pointer。overlay 和 wallpaper 必填；regular 省略即原始表面指针。组件必须属于同一表面。'],
  }),
  uiText:arr('显式授权文本搜索。',bounds(1,16)), 'uiText[]':obj('精确的面板和节点引用。',{required:['panel','node']}),
  'uiText[].panel':id('面板实例 ID'), 'uiText[].node':str('可搜索的节点 ID'),
  projection:arr('允许对特定视口读出世界点或关节位置。',bounds(1,16)),
  'projection[]':obj('世界点或者关节投影。',{required:['viewport'],oneOf:[['world'],['instance','mesh','joint']]}),
  'projection[].viewport':id('必须有声明相机的视口'),
  'projection[].world':field('boolean','允许世界点投影。',{allowed:[true]}),
  'projection[].instance':id('变形实例 ID'), 'projection[].mesh':ref('实例上的变形网格路径','mesh'),
  'projection[].joint':str('该网格骨架的关节 ID'),
};
for (const base of ['behaviors.modules[].capabilities', 'nativeFrame.modules[].capabilities'])
  group(base,sharedCapabilityFields);

group('deformation[].graph',{
  initial:str('states 中的初始状态名称'),
  parameters:obj('命名的数值或布尔变量初值。',{dynamic:'graph-parameters'}),
  'parameters.*':field('json','参数默认值；条件的值类型必须一致。',{constraints:{oneOf:['number','boolean'],dynamic:'graph-parameters'}}),
  states:obj('按作者命名的非空状态表。',{dynamic:'graph-states',minProperties:1}),
  'states.*':obj('播放指定 clips 条目的状态。',{required:['clip']}),
  'states.*.clip':str('clips 中声明的片段名'), 'states.*.loop':field('boolean','循环状态。',{default:false}),
  transitions:arr('按声明顺序测试的状态转换。'), 'transitions[]':obj('源和目的必须不同。',{required:['from','to','fade','conditions']}),
  'transitions[].from':str('已声明的源状态'), 'transitions[].to':str('不同的目的状态'),
  'transitions[].fade':num('非负混合时间',{minimum:0},'s'),
  'transitions[].conditions':arr('转换条件'),
  'transitions[].conditions[]':obj('图参数比较。',{required:['parameter','op','value']}),
  'transitions[].conditions[].parameter':str('已声明参数'),
  'transitions[].conditions[].op':one('布尔只支持 eq/ne。',['eq','ne','lt','le','gt','ge']),
  'transitions[].conditions[].value':field('json','与参数保持相同类型。',{constraints:{oneOf:['number','boolean']}}),
});
group('deformation[].ik[]',{
  id:str('唯一 IK 标识'),root:str('根关节'),mid:str('直接子关节'),tip:str('中关节的直接子关节'),
  target:vec('骨架坐标目标',3),pole:vec('骨架坐标弯曲方向参考点',3),
});
fields['deformation[].ik[]']=obj('两段直接父子关节链；目标和 pole 同时设置或同时省略。',{required:['id','root','mid','tip']});
const rigidJoint='interaction.rigs[].joints[]';
group(rigidJoint,{
  parent:id('父刚体 ID'),child:id('子刚体 ID'),parentAnchor:obj('父刚体局部锚点'),childAnchor:obj('子刚体局部锚点'),
  limits:obj('约束轴和摆扭范围。'),
  'limits.linear':arr('XYZ 三轴位移区间，null 表示不约束。',{length:3}),
  'limits.angular':arr('XYZ 三轴角度区间，null 表示不约束。',{length:3}),
  'limits.linear[]':field('json','轴向 [min,max] 或 null。',{constraints:{oneOf:['array','null'],length:2}}),
  'limits.angular[]':field('json','轴角 [min,max] 或 null。',{unit:'radian',constraints:{oneOf:['array','null'],length:2}}),
  'limits.swing':num('摆动锥半角',undefined,'radian'),'limits.twist':field('array','扭转区间 [min,max]。',{unit:'radian',constraints:{length:2}}),
});
for (const path of [`${rigidJoint}.parentAnchor`,`${rigidJoint}.childAnchor`,'interaction.rigs[].bodies[].boneFromBody']) {
  group(path,{translation:vec('局部平移',3),rotation:vec('XYZW 四元数',4)});
}

export const projectConfigFields = fields;
export const projectConfigSources: Record<string, readonly string[]> = {
  action:['cli/app-pack.ts','runtime-host/protocol.cpp'], toolSchema:['runtime-host/protocol.cpp'],
  actions:['cli/app-pack.ts'],mcp:['cli/app-pack.ts','runtime-host/protocol.cpp'],events:['cli/app-pack.ts','runtime-host/protocol.cpp'],
  messages:['cli/app-pack.ts','runtime-host/protocol.cpp'],
  audio:['cli/app-pack.ts','player/action_audio.hpp'],
  inputComponents:['cli/surface-input.ts','cli/app-pack.ts'],
  webSurfaces:['cli/web-surfaces.ts','cli/app-pack.ts'],
  globalConfig:['cli/environment.ts'],environment:['cli/environment.ts','cli/app-pack.ts','runtime/scene.cpp'],
  behaviorModule:['cli/behavior.ts'],nativeFrameSource:['cli/native-frame-release.ts'],
  behaviors:['cli/behavior.ts','cli/app-pack.ts'],nativeFrame:['cli/native-frame-release.ts','cli/app-pack.ts'],
  deformation:['cli/pose-assets.ts','animation/pose_assets.cpp'],interaction:['cli/app-pack.ts','player/grabs.hpp'],jointChains:['cli/app-pack.ts','player/grabs.hpp'],
  canvasItems:['cli/canvas-mounts.ts'],canvasLights:['cli/canvas-mounts.ts','runtime/canvas_scene.hpp'],
  canvasOccluders:['cli/canvas-mounts.ts','runtime/canvas_scene.hpp'], canvasProjection:['cli/canvas-mounts.ts','runtime/canvas_scene.hpp'],
  ui:['cli/app-pack.ts','cli/canvas-mounts.ts'],shaderGlobals:['cli/shader-host-properties.ts'],
  textureBlits:['cli/render-blit.ts'],materialUniformOverrides:['cli/app-pack.ts','cli/render-shader.ts'],
  propertyClips:['cli/app-pack.ts','animation/property_clip.cpp','cli/shader-host-properties.ts'],
};
