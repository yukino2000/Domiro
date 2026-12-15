// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate* input, void** state) {
    *state = 0;
    return input->ref_count == 1 && !input->refs[0].writable ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult DOMIRO_FRAME_CALL step(void* state, const DomiroFrameStep* frame) {
    (void)state;
    if (frame->dt_seconds != 1.0 / 60.0 || !frame->refs[0].alive ||
        (frame->self.position.z < 0 && frame->tick == 2)) return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFramePositionWrite write = {frame->self.handle, frame->self.position};
    write.position.x = 100 + 2 * frame->refs[0].position.x;
    return frame->stage_positions(frame->write_context, &write, 1);
}

static void DOMIRO_FRAME_CALL destroy(void* state) { (void)state; }

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), create, step, destroy};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
