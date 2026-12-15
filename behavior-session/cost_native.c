// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"

static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* input, void** state) {
    if (input->ref_count != 1 || !input->refs[0].writable) return DOMIRO_FRAME_CALLBACK_FAILED;
    *state = 0;
    return DOMIRO_FRAME_OK;
}
static DomiroFrameResult DOMIRO_FRAME_CALL update(void* state, const DomiroFrameStep* frame) {
    (void)state;
    if (frame->ref_count != 1 || !frame->refs[0].alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFramePositionWrite rows[] = {{frame->self.handle, frame->self.position},
                                     {frame->refs[0].handle, frame->refs[0].position}};
    rows[0].position.x += 60 * frame->dt_seconds;
    rows[1].position.y += 120 * frame->dt_seconds;
    return frame->stage_positions(frame->write_context, rows, 2);
}
static void DOMIRO_FRAME_CALL unmount(void* state) { (void)state; }

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, update, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
