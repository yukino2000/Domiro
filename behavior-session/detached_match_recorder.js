// SPDX-License-Identifier: MIT
// Shares the C fixture's prior-committed-step observation and pixel encoding.
(self, refs) => {
    if (refs.length !== 14) throw Error('invalid match recorder bindings');
    let tick = 0, owners = 0, goals = 0, changeTicks = 0, idleTicks = 0, previous;
    return scene => {
        if (tick >= 65) return;
        const committed = tick++;
        const current = scene.readPositions(refs);
        const [[ax], [bx], [x, owner, delay], [red, blue]] = current;
        const writes = [];
        if (committed) {
            const [[oldAx], [oldBx], [oldX, oldOwner, oldDelay], [oldRed, oldBlue]] = previous;
            const goal = red !== oldRed ? 1 : blue !== oldBlue ? 2 : 0;
            const possession = owner && owner !== oldOwner ? owner : 0;
            if (ax !== oldAx || bx !== oldBx || x !== oldX || owner !== oldOwner || delay !== oldDelay || goal) ++changeTicks;
            else if (oldRed + oldBlue === 4) ++idleTicks;
            if (possession || goal) {
                if ((possession && (owners >= 4 || goal)) || (goal && goals >= 4)) throw Error('invalid match transition');
                const index = possession ? 4 + owners++ : 8 + goals++;
                writes.push([refs[index], -10 + .4 * committed + .2 * ((possession || goal) - 1), current[index][1], 0]);
            }
        }
        previous = current;
        if (committed === 64) {
            if (writes.length || owners !== 4 || goals !== 4 || red !== 2 || blue !== 2 || owner || x)
                throw Error('invalid terminal match');
            writes.push([refs[12], -10 + .3 * changeTicks, 8, 0], [refs[13], -10 + .3 * idleTicks, 9, 0]);
        }
        if (writes.length) scene.writePositions(writes);
    };
}
