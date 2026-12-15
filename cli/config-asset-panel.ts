import panelSchemaJson from '../ui-panel/panel.schema.json';
import type { ConfigField } from './config-metadata';

export const panelConfigSources = {
  panel: ['ui-panel/panel.schema.json', 'ui-panel/panel.cpp', 'ui-panel/panel_data.hpp', 'cli/app-pack.ts', 'player/live.hpp'],
} as const;

export const panelConfigFields: Record<string, ConfigField> = {};

type Scalar = string | number | boolean;
type Schema = {
  $ref?: string;
  type?: ConfigField['type'] | 'integer';
  const?: Scalar;
  enum?: readonly Scalar[];
  default?: Scalar;
  description?: string;
  required?: readonly string[];
  properties?: Record<string, Schema>;
  propertyNames?: Schema;
  additionalProperties?: false | Schema;
  items?: Schema;
  minimum?: number;
  maximum?: number;
  exclusiveMinimum?: number;
  minLength?: number;
  maxLength?: number;
  pattern?: string;
  minItems?: number;
  maxItems?: number;
  maxProperties?: number;
};

type Metadata = Omit<Partial<ConfigField>, 'type'>;
type Decorate = (relative: string) => Metadata | undefined;

const schema = panelSchemaJson as Schema & { properties: Record<string, Schema>; $defs: Record<string, Schema> };
const node = schema.$defs.node;
const windows = ['win32'] as const;

function resolve(raw: Schema): Schema {
  if (!raw.$ref) return raw;
  const { $ref, ...rest } = raw;
  const target = schema.$defs[$ref.slice('#/$defs/'.length)];
  return { ...target, ...rest, ...(rest.properties && { properties: { ...target.properties, ...rest.properties } }) };
}

function rules(schema: Schema): Record<string, unknown> {
  const result: Record<string, unknown> = {};
  for (const key of ['minimum', 'maximum', 'minLength', 'maxLength', 'pattern',
    'minItems', 'maxItems', 'maxProperties'] as const) {
    if (schema[key] !== undefined) result[key] = schema[key];
  }
  if (schema.type === 'integer') result.integer = true;
  if (schema.additionalProperties === false) result.additionalProperties = false;
  if (schema.propertyNames) {
    const names = resolve(schema.propertyNames);
    result.propertyNames = { ...rules(names), ...(names.enum ? { allowed: names.enum } : {}) };
  }
  return result;
}

function field(path: string, raw: Schema, metadata?: Metadata, required = false) {
  const schema = resolve(raw);
  const allowed = schema.const === undefined ? schema.enum : [schema.const];
  const type = schema.type === 'integer' ? 'number' : schema.type ?? typeof allowed?.[0];
  if (type !== 'object' && type !== 'array' && type !== 'number' && type !== 'string' && type !== 'boolean') {
    throw new Error(`Unsupported native panel schema type at ${path}`);
  }
  const { constraints: added, ...overrides } = metadata ?? {};
  const constraints = { ...rules(schema), ...(required ? { required: true } : {}), ...added };
  panelConfigFields[path] = {
    type, description: schema.description ?? `面板源文件：${path.slice(path.lastIndexOf('.') + 1)}`,
    ...(allowed === undefined ? {} : { allowed }),
    ...(schema.default === undefined ? {} : { default: schema.default }),
    ...(schema.exclusiveMinimum === undefined ? {} : { exclusiveMinimum: schema.exclusiveMinimum }),
    ...overrides,
    ...(Object.keys(constraints).length ? { constraints } : {}),
  };
}

// Project nonrecursive schemas, including named style maps and tuple components.
function project(path: string, raw: Schema, decorate: Decorate, required = false, relative = '') {
  const schema = resolve(raw);
  field(path, raw, decorate(relative), required);
  for (const [name, child] of Object.entries(schema.properties ?? {})) {
    project(`${path}.${name}`, child, decorate, schema.required?.includes(name), relative ? `${relative}.${name}` : name);
  }
  if (schema.additionalProperties) project(`${path}.*`, schema.additionalProperties, decorate, false, `${relative}.*`);
  if (schema.items) project(`${path}[]`, schema.items, decorate, false, `${relative}[]`);
}

const packedPanel = '工程打包时由 ui.panels[].source 引用；原生解析器负责完整的控件和布局验证。';
const styleOrder = '覆盖顺序：适配器默认值 → 容器 theme.gap → theme.defaults[type] → theme.styles[styleName] → 节点 style。';
const styleBox = 'StyleBox 仅可用于 panel、row、column 或 button；不可用于 text、textInput 或 scrollList。';
const styleDescriptions: Record<string, Metadata> = {
  width: { description: '布局宽度', unit: 'DIP' }, height: { description: '布局高度', unit: 'DIP' },
  minWidth: { description: '最小布局宽度', unit: 'DIP' }, minHeight: { description: '最小布局高度', unit: 'DIP' },
  maxWidth: { description: '最大布局宽度', unit: 'DIP' }, maxHeight: { description: '最大布局高度', unit: 'DIP' },
  gap: { description: '子节点的布局间距', unit: 'DIP' },
  grow: { description: '弹性布局剩余空间分配权重' }, shrink: { description: '弹性布局空间不足时的收缩权重' },
  basis: { description: '弹性布局主轴基准尺寸', unit: 'DIP' },
  visibility: { description: '布局可见性；hidden 留位，collapsed 不占位' },
  color: { description: '前景色 #RRGGBB；未指定时继承，Windows 原生按钮文字由系统绘制' },
  fontFamily: { description: '字体族；未指定时继承' }, fontSize: { description: '字体大小；未指定时继承' },
  backgroundColor: { description: '背景色 #RRGGBB' }, borderColor: { description: '描边颜色 #RRGGBB' },
  focusBorderColor: { description: '焦点描边颜色 #RRGGBB' },
  hoverBackgroundColor: { description: '仅 button：悬停背景色 #RRGGBB' },
  pressedBackgroundColor: { description: '仅 button：按住期间背景色 #RRGGBB，不代表持久选中' },
  disabledBackgroundColor: { description: '仅 button：禁用背景色 #RRGGBB' },
  borderWidth: { description: '描边宽度', unit: 'DIP' }, cornerRadius: { description: '圆角半径', unit: 'DIP' },
  padding: { description: '统一内边距', unit: 'DIP' }, shadow: { description: 'StyleBox 阴影' },
  'shadow.color': { description: '阴影颜色 #RRGGBBAA' },
  'shadow.offsetX': { description: '阴影水平偏移', unit: 'DIP', default: 0 },
  'shadow.offsetY': { description: '阴影垂直偏移', unit: 'DIP', default: 0 },
  'shadow.blur': { description: '阴影模糊半径', unit: 'DIP', default: 0 },
};
const styleBoxFields: Record<string, true> = {
  backgroundColor: true, borderColor: true, focusBorderColor: true, borderWidth: true,
  hoverBackgroundColor: true, pressedBackgroundColor: true, disabledBackgroundColor: true,
  cornerRadius: true, padding: true, shadow: true,
};

function styleMetadata(relative: string, namedStyle = false): Metadata | undefined {
  if (!Object.hasOwn(styleBoxFields, relative.split('.')[0])) return styleDescriptions[relative];
  return {
    ...styleDescriptions[relative], platforms: windows,
    conditions: [namedStyle ? `命名样式可以定义 StyleBox，但只能将该样式应用于符合类型限制的节点。${styleBox}` : styleBox],
  };
}

const documentMetadata: Record<string, Metadata> = {
  id: { description: '面板 ID，打包时必须与 ui.panels[].id 完全一致', constraints: { pattern: '^[A-Za-z0-9._:-]{1,96}$' } },
  title: { description: '面板标题', constraints: { noNul: true } },
  theme: { description: '面板主题和共享样式', conditions: [styleOrder] },
  'theme.version': { description: '可选的主题版本标识', constraints: { integer: true } },
  'theme.gap': { description: '容器的主题布局间距', unit: 'DIP', conditions: [styleOrder] },
  'theme.defaults': { description: '按节点类型索引的默认样式', constraints: { maxProperties: 128 } },
  'theme.defaults.*': { description: '该节点类型的默认样式补丁', conditions: [styleOrder] },
  'theme.styles': { description: '面板内可通过 styleName 引用的命名样式表' },
  'theme.styles.*': { description: '命名样式补丁', conditions: [styleOrder, '可引用的名称必须非空且不含 NUL。'] },
};

function documentField(relative: string): Metadata | undefined {
  const style = /^(theme\.(defaults|styles)\.\*)\.(.+)$/.exec(relative);
  return style ? styleMetadata(style[3], style[2] === 'styles') : documentMetadata[relative];
}

const normalShape = 'panel.nodes[]';
const templateShape = `${normalShape}.templates.*`;
const templateChildShape = `${templateShape}.children[]`;
type Scope = 'root' | 'node' | 'template-root' | 'template-child';
const templateScope = (scope: Scope) => scope === 'template-root' || scope === 'template-child';

const nodeShapes: Record<string, Scope> = {
  'panel.root': 'root',
  'panel.root.children[]': 'node',
  'panel.root.templates.*': 'template-root',
  [normalShape]: 'node',
  [`${normalShape}.children[]`]: 'node',
  [templateShape]: 'template-root',
  [templateChildShape]: 'template-child',
};

const nodeMetadata: Record<string, Metadata> = {
  id: {
    description: '节点 ID；在主树或所在单个模板中唯一',
    constraints: { maxUtf8Bytes: 128, reservedPrefix: '#node-' },
  },
  type: { description: '原生节点类型' },
  style: { description: '当前节点的显式样式补丁', conditions: [styleOrder] },
  styleName: {
    description: '引用 theme.styles 中的样式名', constraints: { noNul: true }, conditions: [styleOrder],
  },
  label: {
    description: '控件标签或文本；scrollList 可用作无障碍名称',
    constraints: { noNul: true, maxUtf8BytesWhenSelectable: 64 * 1024 },
    conditions: ['textInput、button 和非 selectable 文本必须提供非空标签；scrollList 可省略但不可提供空字符串。',
      'selectable 文本可省略标签或使用空字符串；允许 TAB、LF、CR，不允许其他 C0、C1 控制字符或 DEL。其他容器不接受 label。'],
  },
  multiline: {
    description: '多行输入模式', default: false, platforms: windows,
    conditions: ['仅适用于 textInput；工程打包中显式声明（含 false）需要 Windows 的 styled panel content。'],
  },
  selectable: {
    description: '文本是否可换行、选择与复制', default: false,
    conditions: ['仅适用于 text；为 true 时标签和解析后的高度均可省略，打包需要支持 panelScrollTree 的 Player。'],
  },
  scroll: {
    description: '滚动行为选项', conditions: ['仅适用于 scrollList；不声明选项时仍启用默认滚动行为。'],
  },
  'scroll.axis': { description: '滚动轴；horizontal 横向排布，both 纵向排布但支持双轴溢出' },
  'scroll.bar': { description: '滚动条显示方式；hidden 不禁用滚动' },
  'scroll.enabled': { description: '是否启用滚动' },
  'scroll.followEnd': { description: '只有原先已滚至末端时才跟随主要滚动轴的末端' },
  transform: { description: '布局后施加的局部变换，会传给后代且不改变兄弟节点布局' },
  'transform.position': { description: '局部相对位移 [x, y]；不支持 travel', default: [0, 0], unit: 'DIP' },
  'transform.position[]': { description: '单轴相对位移', unit: 'DIP' },
  'transform.scale': { description: '绕节点框中心的两轴缩放', default: [1, 1], unit: 'ratio' },
  'transform.scale[]': { description: '单轴缩放倍率', unit: 'ratio' },
  'transform.rotation': { description: '绕节点框中心旋转，正数顺时针', default: 0, unit: 'degree' },
  transformMode: { description: '动画期间使用实时交互或冻结子树快照', default: 'live' },
  pointer: {
    description: '启用应用内局部指针事件；省略时禁用', platforms: windows,
    conditions: ['须有匹配的脚本能力；不读取全局指针。'],
  },
  children: { description: '按声明顺序布局的静态子节点', conditions: ['text、textInput、button 不接受 children，即使数组为空。'] },
  templates: {
    description: '按名称声明供运行时实例化的子树模板',
    constraints: { propertyNames: { ...rules(schema.$defs.key), maxUtf8Bytes: 128, nonBlankAtPack: true } },
    conditions: ['只允许在模板之外的 scrollList 中声明；每个模板有独立的节点 ID 作用域。'],
  },
};

function nodeField(relative: string, scope: Scope): Metadata | undefined {
  if (relative.startsWith('style.')) return styleMetadata(relative.slice('style.'.length));
  if (relative.startsWith('scroll.')) {
    return { ...nodeMetadata[relative], conditions: ['仅适用于 scrollList。'] };
  }
  const metadata = nodeMetadata[relative];
  if (relative === 'transformMode' || relative === 'transform' || relative.startsWith('transform.')) {
    if (scope === 'root' || scope === 'template-root') {
      return { ...metadata, access: 'unsupported', conditions: [scope === 'root'
        ? '面板根节点不能声明此项；请使用 ui.panels[] 对应字段。'
        : '原生解析器不允许模板根节点声明此项；模板的非根后代可使用。'] };
    }
    return { ...metadata, platforms: windows, conditions: ['仅适用于非根节点，需要支持节点变换的 Player。'] };
  }
  if (relative === 'templates' && templateScope(scope)) {
    return { ...metadata, access: 'unsupported', conditions: ['模板子树内不能声明其他模板。'] };
  }
  if (scope === 'root' && (relative === 'selectable' || relative === 'multiline')) {
    return { ...metadata, access: 'unsupported', conditions: ['面板根节点必须是容器。'] };
  }
  if (scope === 'root' && relative === 'label') {
    return { ...metadata, constraints: { noNul: true, minLength: 1 }, conditions: ['根节点只有在类型为 scrollList 时才接受可选标签。'] };
  }
  if (scope === 'root' && relative === 'children') return { description: metadata.description };
  return metadata;
}

function projectNode(path: string, raw: Schema, scope: Scope) {
  const resolved = resolve(raw);
  const description = scope === 'root' ? '面板的根容器节点' : scope === 'template-root' ? '有独立 ID 作用域的子树模板根节点'
    : scope === 'template-child' ? '子树模板的非根节点' : '普通节点形状；panel.nodes[] 是目录别名，不是 JSON 字段';
  field(path, resolved, {
    description,
    conditions: [
      ...(scope === 'root' ? [] : ['非 selectable 的原生控件必须拥有解析后的 style.height；selectable 文本可以使用自然高度。']),
      ...(templateScope(scope) ? ['整个模板子树都不能再声明模板。'] : []),
    ],
  }, scope === 'root');
  for (const [name, child] of Object.entries(resolved.properties ?? {})) {
    const childPath = `${path}.${name}`;
    if (name === 'children' || name === 'templates') {
      const metadata = nodeField(name, scope);
      field(childPath, child, metadata);
      if (metadata?.access === 'unsupported') continue;
      const children = name === 'children';
      const target = children ? (templateScope(scope) ? templateChildShape : normalShape) : templateShape;
      const linkedPath = `${childPath}${children ? '[]' : '.*'}`;
      if (!Object.hasOwn(nodeShapes, linkedPath)) {
        field(linkedPath, node, { description: children ? '递归子节点' : '命名子树模板', constraints: { shape: target } });
      }
    } else {
      project(childPath, child, relative => nodeField(relative ? `${name}.${relative}` : name, scope), resolved.required?.includes(name));
    }
  }
}

field('panel', schema, {
  description: '原生面板 JSON 源文档（不是工程根字段）',
  constraints: { maxSourceBytes: 256 * 1024, maxJsonDepth: 132, maxNodeDepth: 64, maxNodesPerTree: 1024, maxMountedNodes: 1024,
    maxMountedSelectableTextBytes: 1024 * 1024 },
  conditions: [packedPanel],
});
for (const [name, property] of Object.entries(schema.properties)) {
  if (name !== 'root') project(`panel.${name}`, property, rel => documentField(rel ? `${name}.${rel}` : name), schema.required?.includes(name));
}

// Expand just the reusable shapes and the first canonical child/template levels.
// Any further tree edge links back to a finite, scope-correct catalog shape.
for (const [path, scope] of Object.entries(nodeShapes)) {
  projectNode(path, scope === 'root' ? schema.properties.root : node, scope);
}
