// SPDX-License-Identifier: MIT
#include "domiro_frame_behavior.h"
#include <string.h>

static DomiroFrameText literal(const char* s) {
    DomiroFrameText out = {s, (uint32_t)strlen(s)};
    return out;
}

static int event_is(const DomiroFrameEvent* e, const char* type) {
    return e->type.size == strlen(type) && memcmp(e->type.data, type, e->type.size) == 0;
}

static const DomiroFrameActionArg* field(const DomiroFrameEvent* event, const char* key) {
    const DomiroFrameText name = literal(key);
    for (uint32_t i = 0; i < event->field_count; ++i) {
        const DomiroFrameActionArg* value = &event->fields[i];
        if (value->key.size == name.size && !memcmp(value->key.data, name.data, name.size)) return value;
    }
    return NULL;
}
static int text_field(const DomiroFrameEvent* event, const char* key, const char* expected) {
    const DomiroFrameActionArg* value = field(event, key);
    const DomiroFrameText text = literal(expected);
    return value && value->kind == DOMIRO_FRAME_ACTION_STRING && value->value.string.size == text.size &&
           !memcmp(value->value.string.data, text.data, text.size);
}
static int number_field(const DomiroFrameEvent* event, const char* key, double expected) {
    const DomiroFrameActionArg* value = field(event, key);
    return value && value->kind == DOMIRO_FRAME_ACTION_NUMBER && value->value.number == expected;
}

static DomiroFrameResult capabilities(const DomiroFrameStep* step) {
    static DomiroFrameTextMatch match;
    static uint32_t last_generation;
    static void* old_context;
    if (!step->event_count) return DOMIRO_FRAME_OK;
    void* ctx = step->write_context;
    DomiroFrameProjectionRequest point = {0};
    DomiroFrameProjection projected = {0};
    point.viewport = literal("main");
    point.offset.x = 2;
    if (old_context && step->project(old_context, &point, &projected) != DOMIRO_FRAME_INVALID_HANDLE)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    old_context = ctx;
    if (step->project(ctx, &point, &projected) || projected.x != 14 || !projected.inside)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    point.instance = literal("target");
    point.mesh = literal("rig");
    point.joint = literal("head");
    if (step->project(ctx, &point, &projected) || projected.y != 20)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    point.joint = literal("ungranted");
    if (step->project(ctx, &point, &projected) != DOMIRO_FRAME_CAPABILITY_DENIED)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFrameTextRequest text = {0};
    text.panel = literal("chat");
    text.node = literal("history");
    text.query = literal("find");
    if (step->self.handle.generation != last_generation && match.token) {
        text.prior = match;
        if (step->ui_text(ctx, &text, &match) != DOMIRO_FRAME_INVALID_HANDLE)
            return DOMIRO_FRAME_CALLBACK_FAILED;
        memset(&text.prior, 0, sizeof(text.prior));
    }
    last_generation = step->self.handle.generation;
    if (step->ui_text(ctx, &text, &match) || !match.token) return DOMIRO_FRAME_CALLBACK_FAILED;
    text.query = literal("");
    text.op = DOMIRO_FRAME_TEXT_SCROLL;
    text.prior = match;
    if (step->ui_text(ctx, &text, NULL)) return DOMIRO_FRAME_CALLBACK_FAILED;

    const DomiroFrameEvent denied = {literal("wrong.publisher"), NULL, 0};
    if (step->event_count < DOMIRO_FRAME_MAX_EVENTS &&
        step->publish_event(ctx, &denied) != DOMIRO_FRAME_CAPABILITY_DENIED) return DOMIRO_FRAME_CALLBACK_FAILED;
    int fail = 0;
    for (uint32_t i = 0; i < step->event_count; ++i) {
        const DomiroFrameEvent* event = &step->events[i];
        if (event_is(event, "action.completed") && event->field_count != 1) return DOMIRO_FRAME_CALLBACK_FAILED;
        if (event_is(event, "entry.submit") && event->field_count != 3) return DOMIRO_FRAME_CALLBACK_FAILED;
        if (event_is(event, "input.key") &&
            (event->field_count != 8 || !text_field(event,"surface","main") || !text_field(event,"phase","down") ||
             !text_field(event,"key","ArrowLeft") || !number_field(event,"code",37))) return DOMIRO_FRAME_CALLBACK_FAILED;
        if (event_is(event, "input.pointer") &&
            (event->field_count != 15 || !text_field(event,"surface","main") || !text_field(event,"phase","move") ||
             !text_field(event,"component","body") || !number_field(event,"x",12) || !number_field(event,"width",320)))
            return DOMIRO_FRAME_CALLBACK_FAILED;
        if (event_is(event, "web.message") &&
            (event->field_count != 3 || !text_field(event,"page","panel.main") ||
             !text_field(event,"signal","open") || !number_field(event,"progress",0.5))) return DOMIRO_FRAME_CALLBACK_FAILED;
        if (event_is(event, "public.abort")) fail = 1;
        DomiroFrameActionArg field = {0};
        field.key = literal("received");
        field.kind = DOMIRO_FRAME_ACTION_STRING;
        field.value.string = event->type;
        const DomiroFrameEvent out = {literal("notice"), &field, 1};
        if (step->publish_event(ctx, &out)) return DOMIRO_FRAME_CALLBACK_FAILED;
    }
    return fail ? DOMIRO_FRAME_CALLBACK_FAILED : DOMIRO_FRAME_OK;
}

static DomiroFrameResult ownership(unsigned mode, const DomiroFrameStep* frame) {
    if (mode == 5 && (frame->self.handle.scene || frame->self.handle.slot ||
        frame->self.handle.generation || frame->self.alive || frame->refs || frame->ref_count))
        return DOMIRO_FRAME_CALLBACK_FAILED;
    if (mode == 6 && (!frame->self.handle.scene || !frame->self.alive || frame->ref_count != 1))
        return DOMIRO_FRAME_CALLBACK_FAILED;
    for (uint32_t i = 0; i < frame->event_count; ++i) {
        const DomiroFrameEvent* e = &frame->events[i];
        void* ctx = frame->write_context;
        DomiroFrameActionArg arg = {0};
        arg.key = literal("x");
        arg.kind = DOMIRO_FRAME_ACTION_NUMBER;
        arg.value.number = frame->self.position.x;
        const DomiroFrameActionRequest action = {literal("ping"), &arg, 1};
        const DomiroFrameEvent publish = {literal("notice"), &arg, 1};
        if (frame->stage_action(ctx, &action) || frame->publish_event(ctx, &publish))
            return DOMIRO_FRAME_CALLBACK_FAILED;
        if (frame->property_count != 1) return DOMIRO_FRAME_CALLBACK_FAILED;
        DomiroFramePropertyValue value = {0};
        value.kind = DOMIRO_FRAME_PROPERTY_SCALAR;
        value.value.scalar = frame->self.position.x + 1;
        if (frame->stage_property(ctx, frame->properties[0].handle, &value)) return DOMIRO_FRAME_CALLBACK_FAILED;
        if (mode == 5) {
            DomiroFrameProjectionRequest project = {0};
            DomiroFrameProjection out = {0};
            project.viewport = literal("main");
            if (frame->project(ctx, &project, &out) || out.x != 20) return DOMIRO_FRAME_CALLBACK_FAILED;
        } else {
            DomiroFramePositionWrite ref = {frame->refs[0].handle, frame->refs[0].position};
            ref.position.x = frame->self.position.x + 10;
            if (frame->stage_positions(ctx, &ref, 1)) return DOMIRO_FRAME_CALLBACK_FAILED;
        }
        if (event_is(e, "public.abort")) {
            const DomiroFramePositionWrite self = {frame->self.handle, {99, 0, 0}};
            const DomiroFrameResult denied = frame->stage_positions(ctx, &self, 1);
            if (denied != (mode == 5 ? DOMIRO_FRAME_INVALID_HANDLE : DOMIRO_FRAME_READ_ONLY))
                return DOMIRO_FRAME_CALLBACK_FAILED;
        }
    }
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL mount(const DomiroFrameCreate* input, void** state) {
    const char* alias = input->ref_count == 1 ? input->refs[0].name : 0;
    static unsigned controller = 5, read_self = 6;
    if (!input->self.scene && !input->self.slot && !input->self.generation && !input->ref_count && !input->refs) {
        *state = &controller;
        return DOMIRO_FRAME_OK;
    }
    if (alias && strcmp(alias, "read-self") == 0 && input->refs[0].writable) {
        *state = &read_self;
        return DOMIRO_FRAME_OK;
    }
    if (alias && strcmp(alias, "caps") == 0 && !input->refs[0].writable) {
        static unsigned capability_mode = 4;
        *state = &capability_mode;
        return DOMIRO_FRAME_OK;
    }
    if (alias && alias[0] == 'p' && alias[1] == '\0' && !input->refs[0].writable) {
        static unsigned properties = 3;
        *state = &properties;
        return DOMIRO_FRAME_OK;
    }
    if (!alias || alias[1] != '\0' ||
        !((alias[0] == 'w' && input->refs[0].writable == 1) ||
          ((alias[0] == 'r' || alias[0] == 'm') && input->refs[0].writable == 0)))
        return DOMIRO_FRAME_CALLBACK_FAILED;
    static unsigned writable = 1;
    static unsigned mixed = 2;
    *state = alias[0] == 'w' ? &writable : alias[0] == 'm' ? &mixed : 0;
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL update(void* state, const DomiroFrameStep* frame) {
    if (state && *(const unsigned*)state >= 5) return ownership(*(const unsigned*)state, frame);
    if (state && *(const unsigned*)state == 4) return capabilities(frame);
    if (state && *(const unsigned*)state == 3) {
        if (frame->property_count != 2 || frame->properties[0].access != DOMIRO_FRAME_PROPERTY_READ ||
            frame->properties[1].access != DOMIRO_FRAME_PROPERTY_WRITE)
            return DOMIRO_FRAME_CALLBACK_FAILED;
        const DomiroFramePropertyHandle input = frame->properties[0].handle;
        const DomiroFramePropertyHandle output = frame->properties[1].handle;
        DomiroFramePropertyValue value = {0};
        DomiroFrameResult rc = frame->read_property(frame->write_context, input, &value);
        if (rc || value.kind != DOMIRO_FRAME_PROPERTY_SCALAR) return DOMIRO_FRAME_CALLBACK_FAILED;
        const double sample = value.value.scalar;
        value.kind = DOMIRO_FRAME_PROPERTY_TEXT;
        value.value.text.size = 2;
        value.value.text.data[0] = 'p';
        value.value.text.data[1] = '0' + (char)sample;
        rc = frame->stage_property(frame->write_context, output, &value);
        if (rc) return rc;
        return sample == 7 ? DOMIRO_FRAME_CALLBACK_FAILED : DOMIRO_FRAME_OK;
    }
    if (state && *(const unsigned*)state == 2) {
        DomiroFramePositionWrite sample = {frame->self.handle, frame->self.position};
        sample.position.x = frame->refs[0].alive ? frame->refs[0].position.x : -99;
        return frame->stage_positions(frame->write_context, &sample, 1);
    }
    if (frame->ref_count != 1 || !frame->refs[0].alive) return DOMIRO_FRAME_CALLBACK_FAILED;
    DomiroFramePositionWrite rows[] = {{frame->self.handle, frame->self.position},
                                      {frame->refs[0].handle, frame->refs[0].position}};
    rows[0].position.x += 60 * frame->dt_seconds;
    rows[0].position.y = frame->self.handle.generation;
    rows[0].position.z = frame->refs[0].handle.generation;
    rows[1].position.y += 120 * frame->dt_seconds;
    return frame->stage_positions(frame->write_context, rows, state ? 2 : 1);
}

static void DOMIRO_FRAME_CALL unmount(void* state) { (void)state; }

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t abi) {
    static const DomiroFrameModuleApi api = {DOMIRO_FRAME_ABI_VERSION, sizeof(DomiroFrameModuleApi), mount, update, unmount};
    return abi == DOMIRO_FRAME_ABI_VERSION ? &api : 0;
}
