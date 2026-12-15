// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"

// Fixture-only encoding: pet.x = arena coordinate, pet.z = player 1 or 2;
// ball = {x, possession, kickoff countdown}; score = {red, blue, tie seed}.
static int abs_int(int x) { return x < 0 ? -x : x; }
static int toward(int x, int target) { return x + ((x < target) - (x > target)); }

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate* in, void** state) {
    *state = 0;
    if (in->ref_count == 2 && !in->refs[0].writable && !in->refs[1].writable) return DOMIRO_FRAME_OK;
    if (in->ref_count == 3 && !in->refs[0].writable && !in->refs[1].writable && in->refs[2].writable)
        return DOMIRO_FRAME_OK;
    return DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult pet(const DomiroFrameStep* frame) {
    DomiroFrameVec3 p = frame->self.position;
    const DomiroFrameVec3 ball = frame->refs[0].position, score = frame->refs[1].position;
    if (score.x + score.y >= 4) return DOMIRO_FRAME_OK;
    const int role = (int)p.z, x = (int)p.x;
    if (role != 1 && role != 2) return DOMIRO_FRAME_CALLBACK_FAILED;
    if (ball.z) p.x = role == 1 ? -2 : 2;
    else p.x = toward(x, ball.y == role ? (role == 1 ? 6 : -6) : (int)ball.x);
    const DomiroFramePositionWrite row = {frame->self.handle, p};
    return p.x == x ? DOMIRO_FRAME_OK : frame->stage_positions(frame->write_context, &row, 1);
}

static DomiroFrameResult referee(const DomiroFrameStep* frame) {
    const DomiroFrameVec3 a = frame->refs[0].position, b = frame->refs[1].position;
    const DomiroFrameVec3 before = frame->self.position;
    DomiroFrameVec3 ball = before, score = frame->refs[2].position;
    if (score.x + score.y >= 4) return DOMIRO_FRAME_OK;
    DomiroFramePositionWrite writes[2];
    uint32_t count = 0;
    if (ball.z) {
        --ball.z;
    } else if (!ball.y) {
        const int red_dist = abs_int((int)(a.x - ball.x)), blue_dist = abs_int((int)(b.x - ball.x));
        if (red_dist <= 1 || blue_dist <= 1) {
            if (red_dist == blue_dist) ball.y = ((int)(score.z + score.x + score.y) % 2) ? 2 : 1;
            else ball.y = red_dist < blue_dist ? 1 : 2;
        }
    } else {
        ball.x = ball.y == 1 ? a.x : b.x;
        if ((ball.y == 1 && ball.x >= 6) || (ball.y == 2 && ball.x <= -6)) {
            if (ball.y == 1) ++score.x;
            else ++score.y;
            ball.x = ball.y = 0;
            ball.z = 2;
            const DomiroFramePositionWrite award = {frame->refs[2].handle, score};
            writes[count++] = award;
        }
    }
    if (ball.x != before.x || ball.y != before.y || ball.z != before.z) {
        const DomiroFramePositionWrite place = {frame->self.handle, ball};
        writes[count++] = place;
    }
    return count ? frame->stage_positions(frame->write_context, writes, count) : DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL update(void* state, const DomiroFrameStep* frame) {
    uint32_t i;
    (void)state;
    if (frame->ref_count != 2 && frame->ref_count != 3) return DOMIRO_FRAME_CALLBACK_FAILED;
    for (i = 0; i < frame->ref_count; ++i)
        if (!frame->refs[i].alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    return frame->ref_count == 2 ? pet(frame) : referee(frame);
}

static void DOMIRO_FRAME_CALL destroy(void* state) { (void)state; }

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), create, update, destroy};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
