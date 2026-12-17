// SPDX-License-Identifier: MIT
'use strict';
const fs = require('node:fs');
const path = require('node:path');

// The npm launcher and the native/portable installation can live in different roots.
module.exports = function stageGuides(destination, version) {
  const base = 'https://github.com/yukino2000/Domiro/blob/v' + version + '/';
  const files = ['skills/domiro/SKILL.md', 'docs/quickstart.md'];
  for (const file of files) {
    const target = path.join(destination, file);
    fs.mkdirSync(path.dirname(target), {recursive:true});
    const text = fs.readFileSync(path.join(__dirname, '..', file), 'utf8');
    // Preserve the offline quickstart; point unbundled references to the matching tag.
    const content = text.replace(/\]\((?!https?:|#)([^)]+)\)/g, (match, link) => {
      const ref = path.posix.join(path.posix.dirname(file), link);
      return files.includes(ref) ? match : '](' + base + ref + ')';
    });
    fs.writeFileSync(target, content, {flag:'wx'});
  }
  const intro = [
    '# Domiro ' + version, '',
    'Desktop pets for AI agents. Windows and Linux x64; Node.js 22.16+ or Bun.', '',
    'Use `domiro skill show` for the full agent guide or `domiro skill path` for its local path.', '',
    'Offline: [Quickstart](docs/quickstart.md) · [Agent skill](skills/domiro/SKILL.md)', '',
    'Install with `npm install -g domiro` or run the complete extracted release via its bin directory.', '',
    '```sh', 'domiro init my-desk', 'domiro scene inspect --project my-desk',
    'domiro scene render --project my-desk --backend cpu --output my-desk.tga', '```', '',
    '[Developer reference](' + base + 'docs/reference/README.md) · [Examples](https://github.com/yukino2000/Domiro/tree/v' + version + '/examples)', '',
  ];
  fs.writeFileSync(path.join(destination, 'README.md'), intro.join('\n'), {flag:'wx'});
  return [...files, 'README.md'];
};
