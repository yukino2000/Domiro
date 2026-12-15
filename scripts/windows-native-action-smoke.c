// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"
#include <stdlib.h>

/* This fixture advertises legacy ABI 2 and exercises only the common prefix. */

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate *binding, void **state) {
    (void)binding;
    *state = calloc(1, sizeof(int));
    return *state ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult DOMIRO_FRAME_CALL step(void *state, const DomiroFrameStep *frame) {
    int *blocked = state;
    // The fixed step is 60 Hz. Leave four seconds for each visible comparison.
    if (frame->tick == 240) {
        const DomiroFrameActionRequest zoom = {{"zoom", 4}, NULL, 0};
        return frame->stage_action(frame->write_context, &zoom);
    }
    if (frame->tick == 480) {
        const DomiroFrameActionRequest wide = {{"blocked-wide", 12}, NULL, 0};
        const DomiroFramePositionWrite move = {frame->self.handle, {0.9, 0.0, 0.0}};
        if (frame->stage_positions(frame->write_context, &move, 1) != DOMIRO_FRAME_OK)
            return DOMIRO_FRAME_CALLBACK_FAILED;
        *blocked = frame->stage_action(frame->write_context, &wide) == DOMIRO_FRAME_ACTION_DENIED;
        // Even if native code ignores the error, this callback's position write must not commit.
        return DOMIRO_FRAME_OK;
    }
    if (frame->tick == 481 && *blocked) {
        // A separate successful callback proves the negative request was attempted and denied.
        const DomiroFrameActionRequest checked = {{"denial-checked", 14}, NULL, 0};
        return frame->stage_action(frame->write_context, &checked);
    }
    return DOMIRO_FRAME_OK;
}

static void DOMIRO_FRAME_CALL destroy(void *state) { free(state); }

DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {2, sizeof(DomiroFrameModuleApi), create, step, destroy};
    return abi == 2 ? &api : NULL;
}
