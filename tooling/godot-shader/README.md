# Private Godot shader compiler

Build from a local Git checkout of Godot 4.8 RC at [`a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28`](https://github.com/godotengine/godot/commit/a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28) (default: sibling `godot`). Python, Git and an existing native C++20 toolchain are required. On Windows use x64 MSVC and a Windows SDK; the script uses the active developer environment or `vswhere`. On Linux use `c++` or set `CXX`. The build neither installs dependencies nor writes to the Godot checkout; it compiles from temporary sources and upstream headers without the Godot editor or engine executable.

```sh
python tooling/godot-shader/build.py --godot ../godot --alpha-front-facing --out dist/godot-shader-modes
python tooling/godot-shader/smoke.py dist/godot-shader-modes/domiro-godot-shader.exe --alpha-front-facing
```

Omit `.exe` on Linux. Ship the four `Godot-*-LICENSE.txt` / `Godot-LICENSE.txt` notices produced beside the private compiler. The Godot sources are MIT-licensed. `thirdparty/grisu2/grisu2.h` (float serialization) combines Expat and Apache-2.0 code; its notice and the full Apache 2.0 terms are included. Godot's `core/string/char_range.cpp` contains generated Unicode tables; the Unicode data license is included. No shader source, editor, or upstream runtime is needed to load the packed result.

The executable reads UTF-8 `.gdshader` or `.shader` (maximum 256 KiB). Both extensions use the same upstream preprocessor, parser, and generator. Success writes one JSON object to stdout. Errors write a stderr diagnostic and return 1 (bad argv returns 2). Syntax errors in included sources identify the virtual file and line.

For a project shader, append `--source-path res://dir/main.gdshader --include-snapshot includes.bin` after any `--globals` pair. Without the pair the virtual path is `res://authored.gdshader` and the snapshot is empty. `includes.bin` is a concatenation of records: little-endian `uint32 pathBytes`, little-endian `uint32 textBytes`, then UTF-8 path and UTF-8 source bytes. It admits up to 32 unique canonical `res://.../*.gdshaderinc` paths, 256 KiB per file and 1 MiB total source. Each path is at most 1024 bytes; components use ASCII letters, digits, `_`, `.`, `-`, or spaces. Empty components, Windows device names, and final dots/spaces are rejected. A relative include may use `.` and `..` without escaping `res://`. The compiler never opens a file named by a shader directive. If preprocessing reaches a valid include not present in the snapshot, it returns 3 and writes its canonical path plus LF to stdout, with no other output. The caller can extend the snapshot and retry.

Macros and conditional directives use the pinned Godot `ShaderPreprocessor`, `ShaderExpression` tokenizer and upstream expression precedence parser. Offline conditions support integer and boolean scalars; floats, unknown names after macro expansion, and engine object/function evaluation are not supported. `CURRENT_RENDERER` is always `RENDERER_MOBILE` even for an OpenGL target. Includes are limited to 25 levels, cycles are rejected by canonical path, and output size, macro expansion work and expression nesting are bounded.

`mode` comes from upstream `ShaderLanguage::get_shader_type()`. Profiles provide bindings in `host_*.hpp`; the frontend does not simulate render stages.

| `mode` | `stages` entry keys | Module snippets |
| --- | --- | --- |
| `spatial` | `vertex`, `fragment`, `light` | `globals.vertex`, `globals.fragment` |
| `canvas_item` | `vertex`, `fragment`, `light` | `globals.vertex`, `globals.fragment` |
| `particles` | `start`, `process` | `globals.compute` |
| `sky` | `sky` | `globals.fragment` |
| `fog` | `fog` | `globals.compute` |
| `texture_blit` | `blit` | `globals.fragment` |

Nonempty entries are braced GLSL bodies. Stage helpers use upstream mangling and are in the associated module snippet; spatial `fragment` and `light` share the fragment module. `flags` describes reflected usage and selections, not rendered parity. `defines` contains compiler-produced trusted profile defines, not source directives. `textures` reflects explicitly host-backed sampler uniforms as `{name,type,hint,alias,filter,repeat}`; the host owns the actual sampler declaration and backing resource. Each alias must have a consistent effective filter/repeat.

The spatial compiler emits authored lit and unshaded stages. Supported vertex, surface and light built-ins map to lowercase `domiro_*` symbols; native code owns space, defaults, call ordering and pass semantics. Opt in with `--alpha-front-facing` when the renderer initializes `domiro_alpha` to `1.0` and supplies canonical `domiro_front_facing`. `flags.writesAlpha` tracks both reads and writes for transparency scheduling; `flags.usesFrontFacing` is independent. Use the same option on `smoke.py` to test an opt-in executable.

Spatial `varyings` reflects upstream declarations as `{name,symbol,type,interpolation,storage,location}`. Vertex rows use the compiler's emission order and locations 9–15; WGL maps the same symbols through four `smooth` and four `flat` banks. Integer vertex outputs require `flat`. Fragment-to-light rows use `storage: "light"` and `location: -1`: Godot emits fragment-local `frag_to_light` storage, shared with the authored `light()` call. Arrays, matrices, booleans, unwritten varyings and non-spatial modes do not use this ABI.

Spatial shaders can declare up to four non-array, local `sampler2D` uniforms, usable in `fragment()` and `light()` only. The compiler assigns `godotSampler0` through `godotSampler3` in declaration order. Bind material-texture samplers in the material's `uniforms` object; for a project-relative TGA, `source_color` decodes RGB as sRGB and an unhinted sampler uses linear data. Texture bindings cannot be animated or target a texture written by `texture_blit`. Normal material samplers default to linear mip filtering and repeat.

`hint_screen_texture` and `hint_depth_texture` bind the active viewport implicitly; assigning a path or camera to either slot is an error. `hint_depth_texture` selects the nearest opaque reverse-Z depth in `.r` (zero when clear, largest depth sample under MSAA), with a top-left `SCREEN_UV`, nearest filtering and clamp, and no mipmap. The author can use the current `INV_PROJECTION_MATRIX` with that depth in a spatial fragment, including the supported unshaded alpha-coverage path. See [the depth reconstruction example](../../docs/project.md#读取当前相机的不透明深度).

`hint_normal_roughness_texture` is another implicit spatial viewport input, not a material normal map. The pinned Godot compiler wraps reads (including through sampler arguments) with Forward+'s normal normalization and roughness decode; the raw attachment is not exposed. Domiro retains view-space surface normals and roughness from actual opaque fragments in an on-demand FP16 attachment instead of Godot's internal best-fit RGBA8 plus dynamic bit. Both physical backends use the same author-facing convention. See [the author example and limits](../../docs/project.md#读取当前相机的不透明法线与粗糙度).

`uniforms[]` is in declaration order. Value types are `float`, `bool`, `int`, `uint`, the corresponding vector widths 2–4, and `mat2`, `mat3`, `mat4`. Integers are exact 32-bit lanes. Defaults come from the Godot AST; without an initializer a matrix defaults to identity. Matrices have 4, 9 or 16 compact column-major lanes; `instance uniform` matrices and uniform arrays are rejected. Each scalar/vector uses one 16-byte slot and each matrix uses one per column, with at most 16 total slots. `offset` is the byte offset of the first slot and `uniformSize` is 256 for a nonempty block.

Generated code calls `domiro_float_uniform(slot)`, `domiro_bvec_uniform(slot)`, `domiro_ivec_uniform(slot)`, or `domiro_uvec_uniform(slot)` and swizzles to the declared width. Scalar `bool`/`int` use `domiro_bool_uniform(slot)`/`domiro_int_uniform(slot)`. Vulkan wrappers carry four raw 32-bit words per slot; WGL's spatial wrapper supplies separate floating, signed, and unsigned banks. Unsigned lanes never pass through a GPU float or signed conversion. Codegen uses upstream identifier mangling for authored functions, constants, structures, and locals.

Matrices are reconstructed from consecutive `domiro_float_uniform` columns, using only the declared rows of each slot. This works with the existing 256-byte Vulkan block and the WGL float bank; previously sealed stages retain their original slot layout.

To admit project-scoped global uniforms, pass `<shader-path> --globals <schema-path>`. The schema is an ASCII file containing `<name> <type>` per line, with one space and no values. The compiler uses Godot's upstream global type callback; unknown names and mismatched types fail. A global uniform has `scope: "global"`, `value: []` (no shader-local default), and an ordinary slot offset. The runtime must load that slot from the authoritative project/Run value. Hosts may further restrict uniform scopes.

### Canvas items

[The canvas example](../../examples/canvas-item-canvas/domiro.project.json) uses the same unmodified shader and texture for a quad and a real Win32 panel node. Project `canvasItems[]` supplies `id`, `shader`, and `rect: [x,y,w,h]` in primary viewport pixels, with optional `texture` (top-left uncompressed TGA), `color` (straight RGBA in `[0,1]`), `uniforms`, viewport `clip`, and `transform: [xx,xy,yx,yy,tx,ty]`. `ui.panels[].canvasShaders` maps statically declared, styled container node IDs to `{shader, texture?, color?, uniforms?}`. A node draws its own textured surface over its style fill and under native child controls; this does not shade the text or contents of an EDIT, or change native hit testing, clipping, selection, focus, or IME. Both hosts take reflected numeric values through `uniforms.<name>` property tracks and share project `shaderGlobals`.

The canvas profile runs authored `vertex()` and `fragment()` with texture/color, indexed Godot quad coordinates, `TIME`, fragment `discard` and the declared transform mode. Windows Player quads require an opaque regular primary surface without 3D grabs and run on Vulkan or WGL/OpenGL. Material blend modes use the real primary destination attachment. A native styled node still requires Windows Vulkan, supports only `blend_mix`, and does not receive primary-scene lights or occluders. Offline export draws scene quads only. For the supported built-ins, blend modes and limits, see the [Canvas support reference](../../docs/reference/shader-canvas.md).

Primary `canvasItems` can declare up to four local `sampler2D` uniforms with `hint_screen_texture` in fragment or light code. They sample one top-left snapshot of the actual primary attachment, taken after 3D and earlier Canvas draws, before the first screen-reading draw not excluded by its scissor. A mip chain is generated only when a reader requests mip filtering. Native child nodes cannot mount these shaders; the sampler never reads the desktop or other surfaces.

`canvasLights` declares up to eight lights for the primary scene canvas. For example:

```json
{
  "canvasLights": [
    { "id": "key", "kind": "directional", "direction": [1, 0], "height": 0.4, "energy": 0.8 },
    { "id": "pool", "kind": "point", "position": [180, 56], "size": [56, 48], "texture": "tiles.tga", "height": 28, "mask": 2, "blend": "mix" }
  ]
}
```

Both light kinds optionally take `color` (RGBA, default white), `energy` (default 1), `height` (default 0), `mask` (default 1), and `blend` (`add`, `sub`, `mix`; default `add`). Point placement and size are in Canvas coordinates, optionally projected by `canvasProjection`. A point's `texture` is a sealed TGA; omitting it gives a white cookie. Lights respect a quad's `lightMask` and evaluate directionals first, maintaining declaration order within each kind.

The upstream-compiled [light example](../../examples/canvas-item-canvas/light.gdshader) uses a reflected per-item uniform and a project global. `light()` sees the post-fragment values and actual light inputs. Without custom `light()` the host applies default modulation. `unshaded` ignores lights; `light_only` uses accumulated light alpha. `canvasOccluders` are explicit closed contours, independently eligible for GPU hard shadows and signed distance; images never become occluders implicitly. The `normalTexture` and `specularTexture` slots use sealed linear TGA data. General canvas paths, point/sprite topology, custom varyings, and arbitrary material samplers remain unsupported.

Packed stages, mount/light records, and sealed textures are authenticated; no Godot project, scene tree, shader source, editor, or compiler is loaded at runtime. Rebuild the author tool and repack older unlit or Vulkan-only archives to use new capabilities.

On Windows with both hardware backends, run `bun scripts/canvas-item-smoke.ts PLAYER GODOT_TOOL_DIR GLSLANG_TOOL_DIR [RENDERER]`. It verifies source-free authored lighting, contour motion, masks, SDF, texture channels, blend and clip controls, package tamper rejection, and live Vulkan/WGL pixels on inactive private desktops.

`build.py` records the source adaptation: offline renderer capability bindings, stderr diagnostics and small core String support, profile validation after the real parser, and per-draw uniform expressions in upstream `ShaderCompiler`. `ShaderLanguage` parsing, spatial `ShaderTypes`, type checking, shader floating-point constant evaluation and codegen use the pinned upstream implementation.
