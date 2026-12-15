# Authored sky shader

Bind one sky to a scene with `environment.sky: {"shader":"bands.gdshader","uniforms":{"level":0.04}}`. `.gdshader` and `.shader` are the same Godot 4.8 shader language; both must declare `shader_type sky;` and define `void sky()`. Paths are relative to the project root. Override reflected `float`, `vec2`, `vec3`, and `vec4` local uniforms by name. This example's `change` action animates the property `{"sky":"environment","property":"uniforms.level"}` without modifying the foreground material.

The Vulkan renderer evaluates `EYEDIR` from the active camera's world orientation and projection (`POSITION` supplies translation separately), and provides `SCREEN_UV`, `SKY_COORDS`, `FRAGCOORD`, and `TIME`. `LIGHT0` through `LIGHT3` represent the first four directional lights in scene order: `*_DIRECTION` points toward the light in world space; `*_COLOR` is linear RGB; `*_ENERGY` is the authored intensity; and `*_SIZE` is the full angular diameter in radians. Set the light's `angularDiameterDegrees` to a value in `[0,90]` (default `0`). Use `cos(LIGHT0_SIZE * 0.5)` when comparing a direction's dot product against a disc's radius. Zero-intensity and unpopulated slots report `*_ENABLED == false`; a missing `lights` array retains the legacy default light. Angular diameter does not change Domiro's existing shadow filter.

The visible background is opaque and remains behind foreground depth. `TIME` is the Run shader clock; a standalone frame export uses time zero. An explicitly requested OpenGL or CPU renderer cannot render this host.

`AT_CUBEMAP_PASS` identifies the world-direction radiance pass. Godot's cubemap sampler is lowered to an HDR octahedral texture in the Vulkan host. `RADIANCE` is readable in visible passes, including visible subpasses, and has a linearly downsampled mip chain. `use_half_res_pass` and `use_quarter_res_pass` schedule their corresponding passes for both radiance and visible rendering; `HALF_RES_COLOR` and `QUARTER_RES_COLOR` carry the RGB and alpha produced by those passes. An attachment is never sampled while its own shader invocation writes it. `FOG` supplies an explicit shader fog color/alpha; `disable_fog` suppresses that blend and excludes the infinite background from volumetric fog without disabling fog on foreground geometry. `use_debanding` enables Godot-style screen-space RGB noise.

The sky shader samples a linearly downsampled `RADIANCE` mip chain. For ambient-enabled opaque `spatial` shaders, Vulkan separately filters the sky into eight GGX roughness levels and derives diffuse irradiance. This example's legacy foreground material is unaffected; `unshaded` and `ambient_light_disabled` also opt out. See [sky and spatial lighting](../../docs/project.md#godot-着色器). Godot Sky resource update policies, reflection probes, custom varyings, user texture uniforms and instance uniforms are not supported by this sky host.

Build with a toolchain containing the pinned Godot shader compiler and Vulkan-capable Player. The packed app contains verified shader resources rather than source or the Godot editor. Only build and run projects you trust: the Player verifies the package and runs its shaders without a separate approval step.

Hardware verification (from the repository root, with `BUILD_TESTING=ON`):

```text
bun scripts/sky-shader-smoke.ts <domiro-shader-uniform-smoke> <domiro-player> <Godot-tool-dir> <glslang-tool-dir>
```

The witness creates a throwaway project, compiles both source suffixes, renders the packed app without opening a desktop window, and checks projected rays, quarter/half pass alpha propagation, base and mip radiance sampling, foreground occlusion, and animation frames. The `temporal` profile additionally checks the temporal pass with 4× MSAA.
