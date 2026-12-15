# Shader uniform animation

Three swatches draw the same material. The shader declares the names, scopes, types, and defaults. Its source is separate from the clips; `.gdshader` and `.shader` accept the same Godot shader text in the supported subset.

- `swatch.gdshader` declares the material `uniform vec3 tint` and `instance uniform float level`.
- `swatch.material.json` sets the shared starting `tint` to red. The center swatch sets its own `level` to `0.25` in the project's `materialUniformOverrides`.
- `domiro.project.json` binds the `change` action's `play` marker to `property.play`. The clip animates `uniforms.tint` on the material from red to green and animates `uniforms.level` from `1` to `0` **only** on the left occurrence (`instance: "animated"`). The right swatch keeps the shader's default `level`. Both still show the same shared tint as it changes.

Use `{ "material": "swatch.material.json", "property": "uniforms.tint" }` for a material uniform. Add `"instance": "animated"` for an `instance uniform` used by that occurrence. The name must match a declared uniform and keys must match its type: a number for `float`, and exactly two, three, or four numbers for `vec2`, `vec3`, or `vec4`. Track writes are not shader declarations. Neither selector accepts a `global uniform`. On completion the last key holds; replay begins with the first key.

Build a fresh package with `domiro build --project examples/animated-uniform --output <new-directory>` from a trusted source directory, using a CLI distribution with the Godot shader compiler and a compatible Player. An offline GPU render of the package requires separate shader execution consent (or an explicit one-shot authorization for the exact manifest SHA-256 via the native Player). The repository’s offline regression drives the same `property.play` clip at fixed times and compares actual GPU pixels, without starting a Run:

```text
cmake --build <player-build> --config Release --target domiro-shader-uniform-smoke domiro-player
bun scripts/animated-uniform-smoke.ts <probe-executable> <player-executable> vulkan
```

If the test tools are not in `dist`, append `<godot-tool-directory> <glslang-tool-directory>`; the two directories must be outside the fixture project. The regression builds a disposable project. Native drivers validate the shader assets against its manifest before use.
