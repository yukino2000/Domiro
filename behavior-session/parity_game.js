// SPDX-License-Identifier: MIT
(self, refs) => {
    if (refs.length === 2) {
        return (scene, dt) => {
            const [[x, y, role], [ballX, possession, countdown], [red, blue]] = scene.readPositions([self, ...refs]);
            if (red + blue >= 4) return;
            const goal = possession === role ? (role === 1 ? 6 : -6) : ballX;
            const next = countdown ? (role === 1 ? -2 : 2) : x + (x < goal ? 1 : x > goal ? -1 : 0);
            if (x !== next) scene.writePositions([[self, next, y, role]]);
        };
    }
    if (refs.length !== 3) throw Error('invalid referee bindings');
    let tick = 0;
    return (scene, dt) => {
        const [[oldX, oldOwner, oldDelay], [ax], [bx], [oldRed, oldBlue, seed]] = scene.readPositions([self, ...refs]);
        if (oldRed + oldBlue >= 4) return;
        let x = oldX, owner = oldOwner, delay = oldDelay;
        let red = oldRed, blue = oldBlue;
        const changes = [];
        if (delay) {
            --delay;
        } else if (!owner) {
            const a = Math.abs(ax - x), b = Math.abs(bx - x);
            if (a <= 1 || b <= 1) owner = a === b ? ((seed + red + blue) % 2 ? 2 : 1) : a < b ? 1 : 2;
        } else {
            x = owner === 1 ? ax : bx;
            if (owner === 1 ? x >= 6 : x <= -6) {
                if (owner === 1) ++red; else ++blue;
                changes.push([refs[2], red, blue, seed]);
                x = owner = 0;
                delay = 2;
            }
        }
        if (x !== oldX || owner !== oldOwner || delay !== oldDelay) changes.push([self, x, owner, delay]);
        if (changes.length) scene.writePositions(changes);
        scene.callAction('match.audit', {tick: ++tick, red, blue, x, owner, delay, ax, bx});
    };
}
