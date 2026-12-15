// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"
#include <stdlib.h>
#include <math.h>

#define TEXT(literal) {literal, sizeof(literal)-1}
static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate *binding, void **state) {
    (void)binding;
    *state = calloc(1, sizeof(int));
    return *state ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

static DomiroFrameResult DOMIRO_FRAME_CALL step(void *state, const DomiroFrameStep *f) {
    int *phase = state;
    if (*phase == 2) return DOMIRO_FRAME_OK;
    const DomiroFrameProjectionRequest hand = {TEXT("stage"), TEXT("courier"), TEXT("hand-card.mesh.json"), TEXT("hand"), {.15,0,0}};
    const DomiroFrameProjectionRequest world = {TEXT("stage"), {0}, {0}, {0}, {2.15,0,0}};
    DomiroFrameProjectionRequest other = hand;
    const DomiroFrameText elbow = TEXT("elbow");
    other.joint = elbow;
    DomiroFrameProjection p, w;
    void *ctx = f->write_context;
    if (f->project(ctx,&other,&p) != DOMIRO_FRAME_CAPABILITY_DENIED ||
        f->project(ctx,&hand,&p) != DOMIRO_FRAME_OK || f->project(ctx,&world,&w) != DOMIRO_FRAME_OK ||
        !p.inside || !(p.depth>0 && p.depth<1) || fabs(p.y-230)>.01 || fabs(p.x-w.x)>.01)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    if (*phase && fabs(p.x-337.25)<.01) return DOMIRO_FRAME_OK; // Wait for the actual camera commit.
    if (fabs(p.x-(*phase ? 222.25 : 337.25))>.01) return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFrameTextRequest text = {TEXT("dispatch"), TEXT("heading"), DOMIRO_FRAME_TEXT_FIND, TEXT("Conversation"), {0}, 0};
    DomiroFrameTextMatch match;
    if (f->ui_text(ctx,&text,&match) != DOMIRO_FRAME_CAPABILITY_DENIED) return DOMIRO_FRAME_CALLBACK_FAILED;
    const DomiroFrameActionRequest actions[] = {{TEXT("reframe"),NULL,0},{TEXT("observed"),NULL,0}};
    if (!*phase) return f->stage_action(ctx,&actions[(*phase)++]);
    const DomiroFrameText node = TEXT("body"), query = TEXT("dispatch"), none = {0};
    text.node = node;
    text.query = query;
    if (f->ui_text(ctx,&text,&match) != DOMIRO_FRAME_OK) return DOMIRO_FRAME_CALLBACK_FAILED;
    text.prior = match;
    text.query = none;
    for (text.op=DOMIRO_FRAME_TEXT_SELECT; text.op<=DOMIRO_FRAME_TEXT_CLEAR; ++text.op)
        if (f->ui_text(ctx,&text,NULL) != DOMIRO_FRAME_OK) return DOMIRO_FRAME_CALLBACK_FAILED;
    return f->stage_action(ctx,&actions[(*phase)++]);
}

static void DOMIRO_FRAME_CALL destroy(void *state) { free(state); }
DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), create, step, destroy};
    return abi == api.abi_version ? &api : NULL;
}
