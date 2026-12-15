#include "domiro_frame_behavior.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

struct Instance { uint32_t updates; char mode; };
static unsigned active;

static DomiroFramePropertyHandle saved_property;
static DomiroFrameReadProperty saved_read;
static void *saved_context;
static DomiroFrameResult late_result;

static DomiroFrameResult properties(char mode, const DomiroFrameStep *step) {
    if (step->property_count != 3 || step->properties[0].access != DOMIRO_FRAME_PROPERTY_READ_WRITE ||
        step->properties[1].access != DOMIRO_FRAME_PROPERTY_WRITE ||
        step->properties[2].access != DOMIRO_FRAME_PROPERTY_READ)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    const DomiroFramePropertyHandle scalar = step->properties[0].handle;
    const DomiroFramePropertyHandle text = step->properties[1].handle;
    const DomiroFramePropertyHandle vector = step->properties[2].handle;
    void *ctx = step->write_context;
    DomiroFramePropertyValue value = {0};
    if (step->read_property(ctx, vector, &value) || value.kind != DOMIRO_FRAME_PROPERTY_VEC4 ||
        value.value.vector[3] != 4 || step->read_property(ctx, scalar, &value) ||
        value.kind != DOMIRO_FRAME_PROPERTY_SCALAR)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    const double observed = value.value.scalar++;
    if (step->stage_property(ctx, scalar, &value) || step->read_property(ctx, scalar, &value) ||
        value.value.scalar != observed)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    const DomiroFrameActionRequest action = {{"publish", 7}, NULL, 0};
    if (step->stage_action(ctx, &action)) return DOMIRO_FRAME_CALLBACK_FAILED;
    switch (mode) {
    case 'D': (void)step->stage_property(ctx, scalar, &value); break;
    case 'R': (void)step->stage_property(ctx, vector, &value); break;
    case 'W': (void)step->read_property(ctx, text, &value); break;
    case 'B': {
        DomiroFramePropertyHandle bad = scalar;
        bad.ordinal += step->property_count;
        (void)step->read_property(ctx, bad, &value);
        break;
    }
    case 'O':
        for (uint32_t i = 4; i <= DOMIRO_FRAME_MAX_PROPERTY_OPS; ++i)
            (void)step->read_property(ctx, scalar, &value);
        break;
    case 'N':
        value.kind = DOMIRO_FRAME_PROPERTY_VEC3;
        value.value.vector[0] = NAN;
        (void)step->stage_property(ctx, text, &value);
        break;
    case 'F': return DOMIRO_FRAME_CALLBACK_FAILED;
    case 'X':
        if (late_result != DOMIRO_FRAME_INVALID_HANDLE) return DOMIRO_FRAME_CALLBACK_FAILED;
        (void)step->read_property(ctx, saved_property, &value);
        break;
    default:
        value.kind = DOMIRO_FRAME_PROPERTY_TEXT;
        value.value.text.size = DOMIRO_FRAME_MAX_PROPERTY_TEXT_BYTES;
        memset(value.value.text.data, 'a', sizeof(value.value.text.data));
        if (mode == 'M') value.value.text.data[0] = (char)0xff;
        if (mode == 'L') ++value.value.text.size;
        (void)step->stage_property(ctx, text, &value);
        value.value.text.data[0] = 'x'; /* Host must own a copy by now. */
        if (mode == 'S') {
            saved_property = scalar;
            saved_read = step->read_property;
            saved_context = ctx;
        }
    }
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate *input, void **out) {
    if (input->ref_count != 0 && strcmp(input->refs[0].name, "require-clean") == 0 && active != 0) {
        return DOMIRO_FRAME_CALLBACK_FAILED;
    }
    struct Instance *instance = calloc(1, sizeof(*instance));
    if (!instance) return DOMIRO_FRAME_CALLBACK_FAILED;
    if (input->ref_count && strncmp(input->refs[0].name, "action-", 7) == 0)
        instance->mode = input->refs[0].name[7];
    if (input->ref_count && strncmp(input->refs[0].name, "property-", 9) == 0)
        instance->mode = input->refs[0].name[9];
    *out = instance;
    ++active;
    return DOMIRO_FRAME_OK;
}

static DomiroFrameResult DOMIRO_FRAME_CALL update(void *opaque, const DomiroFrameStep *step) {
    struct Instance *instance = opaque;
    DomiroFramePositionWrite write = {step->self.handle, step->self.position};
    write.position.x += ++instance->updates * step->dt_seconds;
    write.position.y = (double)step->tick;
    DomiroFrameResult result = step->stage_positions(step->write_context, &write, 1);
    if (result || !instance->mode) return result;
    if (instance->mode >= 'A' && instance->mode <= 'Z') return properties(instance->mode, step);
    char message[] = "sample";
    DomiroFrameActionArg args[4] = {
        {{"nil", 3}, DOMIRO_FRAME_ACTION_NULL, {0}},
        {{"on", 2}, DOMIRO_FRAME_ACTION_BOOL, {1}},
        {{"value", 5}, DOMIRO_FRAME_ACTION_NUMBER, {0}},
        {{"text", 4}, DOMIRO_FRAME_ACTION_STRING, {0}}
    };
    args[2].value.number = 2.5;
    args[3].value.string.data = message;
    args[3].value.string.size = sizeof(message) - 1;
    const DomiroFrameActionRequest typed = {{"publish", 7}, args, 4};
    result = step->stage_action(step->write_context, &typed);
    message[0] = 'x';
    if (result) return result;
    if (instance->mode == 'f') return DOMIRO_FRAME_CALLBACK_FAILED;
    if (instance->mode == 'd') {
        const DomiroFrameActionRequest denied = {{"other", 5}, NULL, 0};
        /* Even an ignored staging error must poison the transaction. */
        (void)step->stage_action(step->write_context, &denied);
        return DOMIRO_FRAME_OK;
    }
    if (instance->mode == 'm') {
        const DomiroFrameActionRequest malformed = {{"publish", 7}, args, 4};
        args[1].key = args[0].key;
        return step->stage_action(step->write_context, &malformed);
    }
    const DomiroFrameActionRequest empty = {{"publish", 7}, NULL, 0};
    for (unsigned i = 0; i < (instance->mode == 'c' ? 4U : 3U); ++i) {
        result = step->stage_action(step->write_context, &empty);
        if (result) return result;
    }
    return DOMIRO_FRAME_OK;
}

static void DOMIRO_FRAME_CALL destroy(void *opaque) {
    const struct Instance *instance = opaque;
    if (instance->mode == 'S' && saved_read) {
        DomiroFramePropertyValue ignored;
        late_result = saved_read(saved_context, saved_property, &ignored);
        saved_read = NULL;
    }
    --active;
    free(opaque);
}

const DomiroFrameModuleApi *DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t requested) {
#if defined(TEST_PROPERTY_ABI)
    #define FIXTURE_ABI DOMIRO_FRAME_PROPERTY_ABI_VERSION
#else
    #define FIXTURE_ABI DOMIRO_FRAME_ABI_VERSION
#endif
    static const DomiroFrameModuleApi api = {
#if defined(TEST_INCOMPATIBLE_ABI)
        UINT32_C(1),
#else
        FIXTURE_ABI,
#endif
        (uint32_t)sizeof(DomiroFrameModuleApi), create, update, destroy
    };
    return requested == FIXTURE_ABI ? &api : 0;
}
