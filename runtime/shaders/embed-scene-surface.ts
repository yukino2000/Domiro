// SPDX-License-Identifier: MIT
// WGL compiles GLSL at runtime; share scene shading with Vulkan.
import {join} from 'node:path';
for (const name of ['scene_surface', 'local_shadow', 'scene_opaque_surface']) {
  const source = await Bun.file(join(import.meta.dir,`${name}.glsl`)).text();
  if (source.includes(')GLSL"')) throw Error('invalid raw GLSL string terminator');
  const output = join(import.meta.dir,`${name}_glsl.inc`);
  const content = `// SPDX-License-Identifier: MIT\n// Generated from ${name}.glsl by embed-scene-surface.ts.\n#pragma once\n#include <string_view>\nnamespace domiro::detail {\ninline constexpr std::string_view ${name}_glsl = R"GLSL(\n${source})GLSL";\n}\n`;
  if (Bun.argv.includes('--check')) {
    if (await Bun.file(output).text() !== content) throw Error(`${name}_glsl.inc differs from GLSL source`);
  } else await Bun.write(output,content);
}
