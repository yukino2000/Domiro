// SPDX-License-Identifier: MIT
/** Types only. A behavior source evaluates to a synchronous factory, not a module. */
declare namespace Domiro {
  /** Opaque model occurrence. A replacement never revives an old handle. */
  interface Handle { readonly __opaque: unique symbol }
  interface ListenerToken { readonly __opaque: unique symbol }
  interface TextMatch { readonly __opaque: unique symbol }

  type ModelBehavior = (self: Handle, refs: readonly Handle[], scene: Scene) => BehaviorResult;
  type ProgramBehavior = (self: null, refs: readonly [], scene: Scene) => BehaviorResult;
  /** A factory may just register listeners and return nothing. */
  type BehaviorResult = void | FixedUpdate | BehaviorCallbacks;
  interface BehaviorCallbacks {
    readonly fixedUpdate?: FixedUpdate;
    /** Called before registered listeners; this callback does not receive runId. */
    readonly onEvent?: (scene: Scene, event: BehaviorEvent) => undefined;
  }
  /** dt is the fixed step in seconds. All callbacks must return undefined synchronously. */
  type FixedUpdate = (scene: Scene, dt: number) => undefined;

  type Scalar = string | number | boolean | null;
  /** At most 16 own data fields; numbers must be finite. */
  type Payload = Readonly<Record<string, Scalar>>;
  type EventFields = Readonly<Record<string, Scalar | undefined>>;
  type PlaybackPhase = 'started' | 'completed' | 'interrupted';
  interface InputModifiers {
    readonly shift: boolean;
    readonly ctrl: boolean;
    readonly alt: boolean;
    readonly meta: boolean;
  }
  interface PointerInput extends InputModifiers {
    readonly surface: string;
    readonly component?: string;
    readonly phase: 'resize' | 'enter' | 'move' | 'leave' | 'down' | 'drag' | 'up' | 'cancel' | 'click' | 'doubleClick' | 'wheel';
    readonly button: 'left' | 'right' | 'middle' | 'back' | 'forward' | 'none';
    readonly buttons: number;
    readonly x: number;
    readonly y: number;
    readonly width: number;
    readonly height: number;
    readonly wheelX: number;
    readonly wheelY: number;
  }
  interface KeyInput extends InputModifiers {
    readonly surface: string;
    readonly phase: 'down' | 'repeat' | 'up' | 'cancel';
    readonly key: string;
    readonly code: number;
  }

  /** Public events and message.<type> have project-defined fields. */
  type EventData<T extends string = string> =
    T extends `action.${PlaybackPhase | 'cancelled' | 'failed'}` ? Readonly<{ action: string; executionId: string }> :
    T extends `animation.${PlaybackPhase}` ? Readonly<{ instance: string; clip: string }> :
    T extends `property.${PlaybackPhase}` ? Readonly<{ clip: string }> :
    T extends 'panel.shown' | 'panel.hidden' ? Readonly<{ panel: string }> :
    T extends 'connection.changed' ? Readonly<{ attached: boolean; connections: number }> :
    T extends 'input.pointer' ? PointerInput :
    T extends 'input.key' ? KeyInput :
    T extends 'button.press' | 'entry.change' ? TextScope :
    T extends 'entry.submit' ? TextScope & { readonly reverse: boolean } :
    T extends 'pointer' ? TextScope & Readonly<{
      phase: 'press' | 'move' | 'release' | 'cancel'; x: number; y: number; dx: number; dy: number;
    }> :
    T extends 'web.message' ? { readonly page: string } & EventFields :
    EventFields;

  interface BehaviorEvent<T extends string = string> {
    readonly type: T;
    readonly data: EventData<T>;
  }
  interface Event<T extends string = string> extends BehaviorEvent<T> {
    /** Present in an application Run, absent in standalone diagnostics. */
    readonly runId?: string;
  }
  type EventListener<T extends string = string> = (scene: Scene, event: Event<T>) => undefined;
  interface Events {
    /** Registration is allowed at mount and in callbacks. Null means not registered. */
    on<T extends string>(type: T, listener: EventListener<T>): ListenerToken | null;
    off(token: ListenerToken): boolean;
    /** True means staged for this step, not delivered. */
    publish(type: string, payload: Payload): boolean;
  }

  type Vec2 = readonly [number, number];
  type Vec3 = readonly [number, number, number];
  type Vec4 = readonly [number, number, number, number];
  type PositionWrite = readonly [handle: Handle, x: number, y: number, z: number];
  type ProjectionTarget =
    | { world: Vec3; instance?: never; mesh?: never; joint?: never; point?: never }
    | { instance: string; mesh: string; joint: string; point?: Vec3; world?: never };
  interface Projection {
    readonly x: number;
    readonly y: number;
    readonly depth: number;
    readonly inside: boolean;
  }

  interface TextScope {
    readonly panel: string;
    readonly node: string;
  }
  /** Matches belong to this mount and the exact authorized subtree. */
  interface UI {
    findText(scope: TextScope, query: string, anchor?: TextMatch | null, reverse?: boolean): TextMatch | null;
    selectText(scope: TextScope, match: TextMatch): boolean;
    scrollTo(scope: TextScope, match?: TextMatch | null): boolean;
    clearTextSelection(scope: TextScope, previousMatch: TextMatch): boolean;
  }

  type UniformTarget =
    | { shaderGlobal: string; property: 'value' }
    | ({ property: `uniforms.${string}` } & (
        | { material: string; instance?: string }
        | { fogVolume: string }
        | { sky: string }
        | { canvasItem: string }
        | { particleEmitter: string }
        | { textureBlit: string }
        | TextScope
      ));
  type PropertyTarget =
    | UniformTarget
    | (TextScope & { property: 'text' })
    | { component: string; property: 'rect' }
    | { panel: string; node?: never; property: 'transform.position'; space?: 'travel' }
    | { panel: string; node?: string; property: 'transform.position' | 'transform.scale'; space?: never }
    | { panel: string; node?: string; property: 'transform.rotation'; space?: never }
    | { model: string; property: 'transform.position' | 'transform.scale' }
    | { model: string; property: 'transform.rotation' }
    | { material: string; property: 'opacity'; instance?: never }
    | { light: string; property: 'position' | 'direction' }
    | ({ canvasLight: string } | { canvasOccluder: string }) & ({ property: 'position' } | { property: 'enabled' });

  /** Shader matrices are flat, column-major arrays of 4, 9 or 16 numbers. */
  type UniformValue = number | boolean | Vec2 | Vec3 | Vec4
    | readonly [boolean, boolean] | readonly [boolean, boolean, boolean] | readonly [boolean, boolean, boolean, boolean]
    | readonly [...Vec3, ...Vec3, ...Vec3] | readonly [...Vec4, ...Vec4, ...Vec4, ...Vec4];
  type PropertyValue<T extends PropertyTarget = PropertyTarget> =
    T extends UniformTarget ? UniformValue :
    T extends { property: 'text' } ? string :
    T extends { property: 'rect' } ? Vec4 :
    T extends { property: 'opacity' } ? number :
    T extends { light: string } ? Vec3 :
    T extends { model: string } ? (T['property'] extends 'transform.rotation' ? Vec4 : Vec3) :
    T extends { panel: string } ? (T['property'] extends 'transform.rotation' ? number : Vec2) :
    T extends { property: 'enabled' } ? boolean : Vec2;
  interface Properties {
    /** Reads the committed snapshot. Null when unavailable or not granted. */
    get<T extends PropertyTarget>(target: T): PropertyValue<T> | null;
    /** True means staged; this step's reads still see the old value. */
    set<T extends PropertyTarget>(target: T, value: PropertyValue<T>): boolean;
  }

  /** Borrowed for synchronous use. At mount only event.on/off are available. */
  interface Scene {
    readonly event: Events;
    readonly property: Properties;
    readonly ui: UI;
    /** World-space translations in input order. Stale handles throw. */
    readPositions(handles: readonly Handle[]): [number, number, number][];
    writePositions(rows: readonly PositionWrite[]): undefined;
    /** Stages an authorized tool call; does not return its execution result. */
    callAction(name: string, args: Payload): undefined;
    /** Returns viewport-local coordinates, or null if unavailable. */
    project(target: ProjectionTarget, viewport: string): Projection | null;
  }
}
