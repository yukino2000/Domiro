// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"
#include <stdlib.h>

#define TEXT(s) {s, sizeof(s)-1}
typedef struct { int sampled; double previous; } Reader;

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate *module, void **state) {
    (void)module;
    *state = calloc(1, sizeof(Reader));
    return *state ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult DOMIRO_FRAME_CALL step(void *state, const DomiroFrameStep *frame) {
    Reader *reader = state;
    if (!frame->self.alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    const double x = frame->self.position.x;
    if (reader->sampled && x == reader->previous) return DOMIRO_FRAME_OK;
    DomiroFrameActionArg field = {TEXT("x"), DOMIRO_FRAME_ACTION_NUMBER, {0}};
    field.value.number = x;
    const DomiroFrameEvent event = {TEXT("position.native"), &field, 1};
    reader->sampled = 1;
    reader->previous = x;
    return frame->publish_event(frame->write_context, &event);
}

static void DOMIRO_FRAME_CALL destroy(void *state) { free(state); }
DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), create, step, destroy};
    return abi == api.abi_version ? &api : NULL;
}
