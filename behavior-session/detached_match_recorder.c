// SPDX-License-Identifier: MIT
// Test-only: convert committed game observations to persistent on-screen markers.
#include "domiro_frame_behavior.h"
#include <stdlib.h>

struct Recorder {
    unsigned tick, owners, goals, change_ticks, idle_ticks;
    DomiroFrameVec3 red, blue, ball, score;
};

static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* in, void** state) {
    if (in->ref_count != 14) return DOMIRO_FRAME_CALLBACK_FAILED;
    for (unsigned i = 0; i < in->ref_count; ++i)
        if ((in->refs[i].writable != 0) != (i >= 4)) return DOMIRO_FRAME_CALLBACK_FAILED;
    *state = calloc(1, sizeof(struct Recorder));
    return *state ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult DOMIRO_FRAME_CALL observe(void* state, const DomiroFrameStep* step) {
    struct Recorder* r = (struct Recorder*)state;
    if (r->tick >= 65) return DOMIRO_FRAME_OK;
    for (unsigned i = 0; i < step->ref_count; ++i)
        if (!step->refs[i].alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    // The first callback sees committed step 0. Other callbacks see the prior step,
    // independent of callback order. Gameplay modules never own these markers.
    const unsigned committed = r->tick++;
    const DomiroFrameVec3 red = step->refs[0].position, blue = step->refs[1].position;
    const DomiroFrameVec3 ball = step->refs[2].position, score = step->refs[3].position;
    DomiroFramePositionWrite out[2];
    unsigned count = 0;
    if (committed) {
        const int goal = (score.x != r->score.x) ? 1 : (score.y != r->score.y) ? 2 : 0;
        const int owner = (ball.y && ball.y != r->ball.y) ? (int)ball.y : 0;
        const int changed = red.x != r->red.x || blue.x != r->blue.x || ball.x != r->ball.x ||
                            ball.y != r->ball.y || ball.z != r->ball.z || goal;
        if (changed) ++r->change_ticks;
        else if (r->score.x + r->score.y == 4) ++r->idle_ticks;
        if (owner || goal) {
            if ((owner && (r->owners >= 4 || goal)) || (goal && r->goals >= 4)) return DOMIRO_FRAME_CALLBACK_FAILED;
            const unsigned index = owner ? 4 + r->owners++ : 8 + r->goals++;
            const double x = -10 + 0.4 * committed + 0.2 * ((owner ? owner : goal) - 1);
            out[count++] = (DomiroFramePositionWrite){step->refs[index].handle, {x, step->refs[index].position.y, 0}};
        }
    }
    r->red = red; r->blue = blue; r->ball = ball; r->score = score;
    if (committed == 64) {
        if (count || r->owners != 4 || r->goals != 4 || score.x != 2 || score.y != 2 || ball.y || ball.x)
            return DOMIRO_FRAME_CALLBACK_FAILED;
        out[count++] = (DomiroFramePositionWrite){step->refs[12].handle, {-10 + 0.3 * r->change_ticks, 8, 0}};
        out[count++] = (DomiroFramePositionWrite){step->refs[13].handle, {-10 + 0.3 * r->idle_ticks, 9, 0}};
    }
    return count ? step->stage_positions(step->write_context, out, count) : DOMIRO_FRAME_OK;
}

static void DOMIRO_FRAME_CALL unmount(void* state) { free(state); }

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, observe, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
