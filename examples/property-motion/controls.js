// SPDX-License-Identifier: MIT
(self, refs) => ({
  onEvent(scene, {type, data}) {
    if (type !== 'button.press' || data.panel !== 'card') return;
    switch (data.node) {
      case 'arc':
      case 'zigzag':
      case 'fade':
      case 'reset':
        scene.callAction(data.node, {});
        break;
    }
  },
})
