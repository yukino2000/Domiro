#include "js_host.h"
#include "js_host_bytecode.h"
#include "quickjs.h"

void domiro_discard_jobs(JSRuntime *rt);

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <time.h>
#endif

#define MODEL_LIMIT 64u
#define STEP_OP_LIMIT 256u
#define SOURCE_LIMIT (128u * 1024u)
#define VM_MEMORY_LIMIT (8u * 1024u * 1024u)
#define VM_STACK_LIMIT (256u * 1024u)
#define VM_TIME_LIMIT_MS 50u
#define VM_STEP_WALL_LIMIT_MS 250u

typedef struct {
    size_t event_count, action_count;
    char events[DOMIRO_JS_CAP_LIMIT][DOMIRO_JS_NAME_LIMIT + 1];
    char actions[DOMIRO_JS_CAP_LIMIT][DOMIRO_JS_NAME_LIMIT + 1];
} ModelCaps;

typedef struct {
    DomiroJsHandle target;
    char type[DOMIRO_JS_NAME_LIMIT + 1];
    DomiroJsData data;
} QueuedEvent;

typedef struct {
    size_t event_count, effect_count, effect_head;
    QueuedEvent events[DOMIRO_JS_MESSAGE_LIMIT];
    DomiroJsEffect effects[DOMIRO_JS_MESSAGE_LIMIT];
} MessageBuffer;

typedef struct { uint32_t serial; size_t type; JSValue fn; } Listener;

typedef struct {
    bool live;
    bool mounted;
    bool captured;
    bool external_owned;
    bool external_absent;
    bool positions_readonly;
    bool controller;
    bool faulted;
    uint32_t generation;
    DomiroJsPosition position;
    JSValue fixed_update;
    JSValue on_event;
    ModelCaps *caps;
    uint32_t listener_serial;
    Listener listeners[DOMIRO_JS_CAP_LIMIT];
    char binding_id[DOMIRO_JS_NAME_LIMIT + 1];
    char source[sizeof(((DomiroJsError *)0)->source)];
} Model;

typedef struct {
    uint32_t slot;
    uint32_t generation;
} ScriptHandle;

typedef struct {
    uint32_t slot, origin;
    DomiroJsPosition position;
} PositionWrite;

struct DomiroJsHost {
    JSRuntime *runtime;
    JSContext *context;
    JSClassID handle_class;
    JSClassID text_match_class;
    JSClassID listener_class;
    JSAtom message_atom;
    JSValue scene;
    MessageBuffer *messages;
    DomiroJsSceneApi scene_api;
    uint32_t active_slot;
    Model models[MODEL_LIMIT];
    PositionWrite writes[STEP_OP_LIMIT];
    size_t write_count;
    size_t ops_remaining;
    uint64_t started_ms;
    uint64_t guest_started, native_ticks, guest_ticks[MODEL_LIMIT], active_wall;
    size_t ops_spent[MODEL_LIMIT];
    DomiroJsBindingFault binding_fault;
    char run_id[DOMIRO_JS_NAME_LIMIT + 1];
    bool running_step;
    bool mounting_factory;
    bool async_disabled;
};

static bool now_ms(uint64_t *out)
{
#ifdef _WIN32
    *out = GetTickCount64();
#else
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) != 0)
        return false;
    *out = (uint64_t)now.tv_sec * 1000 + (uint64_t)now.tv_nsec / 1000000;
#endif
    return true;
}

/* 100 ns units on both platforms; thread CPU excludes scheduler stalls. */
static bool cpu_ticks(uint64_t *out)
{
#ifdef _WIN32
    FILETIME created, exited, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(),&created,&exited,&kernel,&user)) return false;
    *out = (((uint64_t)kernel.dwHighDateTime << 32) | kernel.dwLowDateTime) +
           (((uint64_t)user.dwHighDateTime << 32) | user.dwLowDateTime);
#else
    struct timespec t;
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID,&t) != 0) return false;
    *out = (uint64_t)t.tv_sec * 10000000u + (uint64_t)t.tv_nsec / 100u;
#endif
    return true;
}

static bool step_wall_expired(const DomiroJsHost *host)
{
    uint64_t now;
    return !now_ms(&now) || now - host->active_wall >= VM_STEP_WALL_LIMIT_MS;
}

static bool start_guest(DomiroJsHost *host)
{
    host->native_ticks = 0;
    return now_ms(&host->active_wall) && cpu_ticks(&host->guest_started);
}

static bool guest_elapsed(const DomiroJsHost *host,uint64_t *elapsed)
{
    uint64_t now;
    if (!cpu_ticks(&now) || now < host->guest_started || now - host->guest_started < host->native_ticks) return false;
    *elapsed = now - host->guest_started - host->native_ticks;
    return true;
}

static void end_guest(DomiroJsHost *host)
{
    uint64_t elapsed;
    if (guest_elapsed(host,&elapsed)) host->guest_ticks[host->active_slot] += elapsed;
}

static void exclude_native_cpu(DomiroJsHost *host,uint64_t prior)
{
    uint64_t now;
    if (cpu_ticks(&now) && now >= prior) host->native_ticks += now - prior;
}

void domiro_js_configure_dispatch(DomiroJsHost *host,DomiroJsBindingFault callback,const char *run_id)
{
    if(!host || host->running_step || host->mounting_factory) return;
    host->binding_fault=callback;
    host->run_id[0]=0;
    if(run_id && strlen(run_id)<=DOMIRO_JS_NAME_LIMIT) strcpy(host->run_id,run_id);
}

static bool charge_ops(DomiroJsHost *host,size_t count)
{
    if (count > host->ops_remaining) return false;
    host->ops_remaining -= count;
    if (host->running_step) host->ops_spent[host->active_slot] += count;
    return true;
}

static bool expired(const DomiroJsHost *host)
{
    if (host->running_step) {
        uint64_t elapsed;
        return step_wall_expired(host) || !guest_elapsed(host,&elapsed) ||
               host->guest_ticks[host->active_slot] + elapsed >= VM_TIME_LIMIT_MS * 10000u;
    }
    uint64_t now;
    return !now_ms(&now) || now - host->started_ms >= VM_TIME_LIMIT_MS;
}

static int vm_interrupt(JSContext *ctx, void *opaque)
{
    (void)ctx;
    return expired(opaque);
}

static DomiroJsStatus report(DomiroJsError *error, DomiroJsStatus status,
                             const char *phase, const char *source, const char *message)
{
    if (error) {
        snprintf(error->phase, sizeof(error->phase), "%s", phase);
        snprintf(error->source, sizeof(error->source), "%s", source);
        snprintf(error->message, sizeof(error->message), "%s", message);
    }
    return status;
}

/* No script-defined getters or toString() while handling an exception. */
static DomiroJsStatus report_exception(DomiroJsHost *host, DomiroJsError *error,
                                       const char *phase, const char *source)
{
    JSContext *ctx = host->context;
    JSValue thrown = JS_GetException(ctx);
    JSPropertyDescriptor desc;
    int found = 0;
    const char *text = NULL;
    if (error) {
        if (JS_IsError(thrown))
            found = JS_GetOwnProperty(ctx, &desc, thrown, host->message_atom);
        if (found > 0 && !(desc.flags & JS_PROP_GETSET) && JS_IsString(desc.value))
            text = JS_ToCString(ctx, desc.value);
        else if (JS_IsString(thrown))
            text = JS_ToCString(ctx, thrown);
        report(error, DOMIRO_JS_EXCEPTION, phase, source, text ? text : "JavaScript exception");
    }
    if (text)
        JS_FreeCString(ctx, text);
    if (found > 0)
        JS_FreeValues(ctx, desc.value, desc.getter, desc.setter);
    JS_FreeValue(ctx, thrown);
    if (JS_HasException(ctx))
        JS_FreeValue(ctx, JS_GetException(ctx));
    return DOMIRO_JS_EXCEPTION;
}

static DomiroJsStatus check_result(DomiroJsHost *host, JSValueConst value,
                                   const char *phase, const char *source, DomiroJsError *error)
{
    bool timed_out = expired(host);
    if (JS_IsJobPending(host->runtime)) {
        if (host->running_step && host->binding_fault) domiro_discard_jobs(host->runtime);
        else host->async_disabled = true;
        if (JS_IsException(value))
            JS_FreeValue(host->context, JS_GetException(host->context));
        return report(error, DOMIRO_JS_ASYNC, phase, source, "queued JS jobs are unsupported");
    }
    if (timed_out) {
        if (JS_IsException(value))
            JS_FreeValue(host->context, JS_GetException(host->context));
        return report(error, DOMIRO_JS_LIMIT, phase, source,
                      host->running_step&&step_wall_expired(host) ? "behavior step exceeded its host wall deadline"
                                                                 : "JavaScript exceeded its execution budget");
    }
    if (JS_IsException(value))
        return report_exception(host, error, phase, source);
    if (JS_IsPromise(value))
        return report(error, DOMIRO_JS_ASYNC, phase, source, "callbacks and factories must be synchronous");
    return DOMIRO_JS_OK;
}

static bool finite_position(DomiroJsPosition p)
{
    return isfinite(p.x) && isfinite(p.y) && isfinite(p.z);
}

static bool live_slot(const DomiroJsHost *host, uint32_t slot, uint32_t generation)
{
    return slot < MODEL_LIMIT && host->models[slot].live && host->models[slot].generation == generation;
}

static bool live_native(const DomiroJsHost *host, DomiroJsHandle handle)
{
    return host && handle.owner == host && live_slot(host, handle.slot, handle.generation);
}

static void free_handle(JSRuntime *runtime, JSValueConst value)
{
    void *handle = JS_GetOpaque(value, JS_GetClassID(value));
    js_free_rt(runtime, handle);
}

static JSValue make_handle(DomiroJsHost *host, DomiroJsHandle handle)
{
    JSContext *ctx = host->context;
    JSValue object = JS_NewObjectProtoClass(ctx, JS_NULL, host->handle_class);
    if (JS_IsException(object))
        return object;
    ScriptHandle *stored = js_malloc(ctx, sizeof(*stored));
    if (!stored) {
        JS_FreeValue(ctx, object);
        return JS_EXCEPTION;
    }
    *stored = (ScriptHandle){handle.slot, handle.generation};
    JS_SetOpaque(object, stored);
    return object;
}

static int get_handle(DomiroJsHost *host, JSValueConst value, uint32_t *slot)
{
    const ScriptHandle *handle = JS_GetOpaque(value, host->handle_class);
    if (!handle) {
        JS_ThrowTypeError(host->context, "expected a model handle");
        return -1;
    }
    if (!live_slot(host, handle->slot, handle->generation)) {
        JS_ThrowReferenceError(host->context, "stale model handle");
        return -1;
    }
    if (host->models[handle->slot].external_absent) {
        JS_ThrowReferenceError(host->context, "external model is inactive");
        return -1;
    }
    *slot = handle->slot;
    return 0;
}

static int array_length(JSContext *ctx, JSValueConst array, uint32_t *length)
{
    if (!JS_IsArray(array)) {
        JS_ThrowTypeError(ctx, "expected an array");
        return -1;
    }
    /* Real Array length is a non-configurable data property. */
    JSValue value = JS_GetPropertyStr(ctx, array, "length");
    int status = JS_IsException(value) ? -1 : JS_ToUint32(ctx, length, value);
    JS_FreeValue(ctx, value);
    return status;
}

static JSValue array_item(JSContext *ctx, JSValueConst array, uint32_t index)
{
    JSAtom atom = JS_NewAtomUInt32(ctx, index);
    if (atom == JS_ATOM_NULL)
        return JS_EXCEPTION;
    JSPropertyDescriptor desc;
    int found = JS_GetOwnProperty(ctx, &desc, array, atom);
    JS_FreeAtom(ctx, atom);
    if (found < 0)
        return JS_EXCEPTION;
    if (found > 0) {
        JS_FreeValues(ctx, desc.getter, desc.setter);
        if (!(desc.flags & JS_PROP_GETSET))
            return desc.value;
        JS_FreeValue(ctx, desc.value);
    }
    return JS_ThrowTypeError(ctx, "batch arrays must contain own data elements");
}

static int define_item(JSContext *ctx, JSValueConst array, uint32_t i, JSValue value)
{
    if (JS_IsException(value))
        return -1;
    return JS_DefinePropertyValueUint32(ctx, array, i, value, JS_PROP_C_W_E | JS_PROP_THROW);
}

static int begin_batch(DomiroJsHost *host, int argc, JSValueConst *argv, uint32_t *count)
{
    JSContext *ctx = host->context;
    if (!host->running_step) {
        JS_ThrowTypeError(ctx, "scene batches require a fixedUpdate callback");
        return -1;
    }
    if (argc != 1) {
        JS_ThrowTypeError(ctx, "expected one batch array");
        return -1;
    }
    if (array_length(ctx, argv[0], count) < 0)
        return -1;
    if (*count > MODEL_LIMIT || !charge_ops(host,*count)) {
        JS_ThrowRangeError(ctx, "scene batch limit exceeded");
        return -1;
    }
    return 0;
}

static JSValue read_positions(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    uint32_t count;
    if (begin_batch(host, argc, argv, &count) < 0)
        return JS_EXCEPTION;
    JSValue out = JS_NewArray(ctx);
    if (JS_IsException(out))
        return out;
    for (uint32_t i = 0; i < count; ++i) {
        JSValue item = array_item(ctx, argv[0], i);
        if (JS_IsException(item))
            goto fail;
        uint32_t slot;
        int status = get_handle(host, item, &slot);
        JS_FreeValue(ctx, item);
        if (status < 0)
            goto fail;
        DomiroJsPosition p = host->models[slot].position;
        JSValue position = JS_NewArray(ctx);
        if (JS_IsException(position))
            goto fail;
        if (define_item(ctx, position, 0, JS_NewFloat64(ctx, p.x)) < 0 ||
            define_item(ctx, position, 1, JS_NewFloat64(ctx, p.y)) < 0 ||
            define_item(ctx, position, 2, JS_NewFloat64(ctx, p.z)) < 0) {
            JS_FreeValue(ctx, position);
            goto fail;
        }
        if (define_item(ctx, out, i, position) < 0)
            goto fail;
    }
    return out;
fail:
    JS_FreeValue(ctx, out);
    return JS_EXCEPTION;
}

static int read_number(JSContext *ctx, JSValueConst array, uint32_t index, double *out)
{
    JSValue value = array_item(ctx, array, index);
    if (JS_IsException(value))
        return -1;
    bool numeric = JS_IsNumber(value);
    int status = numeric ? JS_ToFloat64(ctx, out, value) : -1;
    JS_FreeValue(ctx, value);
    if (!numeric || (status == 0 && !isfinite(*out))) {
        JS_ThrowTypeError(ctx, "position coordinates must be finite Numbers");
        return -1;
    }
    return status;
}

static int parse_write(DomiroJsHost *host, JSValueConst row, PositionWrite *write)
{
    JSContext *ctx = host->context;
    uint32_t length;
    if (array_length(ctx, row, &length) < 0)
        return -1;
    if (length != 4) {
        JS_ThrowTypeError(ctx, "expected [handle, x, y, z]");
        return -1;
    }
    JSValue handle = array_item(ctx, row, 0);
    if (JS_IsException(handle))
        return -1;
    int status = get_handle(host, handle, &write->slot);
    JS_FreeValue(ctx, handle);
    if (status < 0)
        return -1;
    write->origin = host->active_slot;
    if (host->models[write->slot].captured) {
        JS_ThrowTypeError(ctx, "position controlled by native capture");
        return -1;
    }
    if (host->models[write->slot].external_owned) {
        JS_ThrowTypeError(ctx, "position controlled by native behavior");
        return -1;
    }
    if (read_number(ctx, row, 1, &write->position.x) < 0 ||
        read_number(ctx, row, 2, &write->position.y) < 0 ||
        read_number(ctx, row, 3, &write->position.z) < 0)
        return -1;
    return 0;
}

static JSValue write_positions(JSContext *ctx, JSValueConst this_val, int argc, JSValueConst *argv)
{
    (void)this_val;
    DomiroJsHost *host = JS_GetContextOpaque(ctx);
    if (host->running_step && host->models[host->active_slot].positions_readonly)
        return JS_ThrowTypeError(ctx, "behavior position access is read-only");
    uint32_t count;
    if (begin_batch(host, argc, argv, &count) < 0)
        return JS_EXCEPTION;
    /* Do not publish even a partial batch if JS catches its validation error. */
    for (uint32_t i = 0; i < count; ++i) {
        JSValue row = array_item(ctx, argv[0], i);
        if (JS_IsException(row))
            return row;
        int status = parse_write(host, row, &host->writes[host->write_count + i]);
        JS_FreeValue(ctx, row);
        if (status < 0)
            return JS_EXCEPTION;
    }
    host->write_count += count;
    return JS_UNDEFINED;
}

#include "js_host_events.inc"
#include "js_host_properties.inc"
#include "js_host_ui_text.inc"
#include "js_host_projection.inc"
#include "js_host_listeners.inc"

static int define_method(JSContext *ctx, JSValueConst object, const char *name, JSCFunction *fn)
{
    JSValue method = JS_NewCFunction(ctx, fn, name, 1);
    if (JS_IsException(method))
        return -1;
    return JS_DefinePropertyValueStr(ctx, object, name, method, JS_PROP_THROW);
}

DomiroJsHost *domiro_js_create(void)
{
    const JSClassDef handle_def = {.class_name = "DomiroModelHandle", .finalizer = free_handle};
    const JSClassDef match_def = {.class_name = "DomiroTextMatch", .finalizer = free_handle};
    const JSClassDef listener_def = {.class_name = "DomiroEventListener", .finalizer = free_handle};
    DomiroJsHost *host = calloc(1, sizeof(*host));
    if (!host)
        return NULL;
    host->scene = JS_UNDEFINED;
    for (uint32_t i = 0; i < MODEL_LIMIT; ++i)
        host->models[i].fixed_update = JS_UNDEFINED;
    host->runtime = JS_NewRuntime();
    if (!host->runtime)
        goto fail;
    JS_SetMemoryLimit(host->runtime, VM_MEMORY_LIMIT);
    JS_SetMaxStackSize(host->runtime, VM_STACK_LIMIT);
    JS_SetCanBlock(host->runtime, false);
    if (!now_ms(&host->started_ms))
        goto fail;
    JS_SetInterruptHandler(host->runtime, vm_interrupt, host);
    host->context = JS_NewContext(host->runtime);
    if (!host->context)
        goto fail;
    JS_SetContextOpaque(host->context, host);
    JS_NewClassID(host->runtime, &host->handle_class);
    if (JS_NewClass(host->runtime, host->handle_class, &handle_def) < 0)
        goto fail;
    JS_NewClassID(host->runtime, &host->text_match_class);
    if (JS_NewClass(host->runtime, host->text_match_class, &match_def) < 0)
        goto fail;
    JS_NewClassID(host->runtime, &host->listener_class);
    if (JS_NewClass(host->runtime, host->listener_class, &listener_def) < 0)
        goto fail;
    host->message_atom = JS_NewAtom(host->context, "message");
    if (host->message_atom == JS_ATOM_NULL)
        goto fail;
    host->scene = JS_NewObjectProto(host->context, JS_NULL);
    if (JS_IsException(host->scene) ||
        define_method(host->context, host->scene, "readPositions", read_positions) < 0 ||
        define_method(host->context, host->scene, "writePositions", write_positions) < 0 ||
        define_method(host->context, host->scene, "callAction", call_action) < 0 ||
        define_method(host->context, host->scene, "project", project_point) < 0 ||
        define_capability(host->context, host->scene, "property", "get", get_property, "set", set_property) < 0 ||
        define_event_methods(host->context, host->scene) < 0 ||
        define_ui_text(host->context, host->scene) < 0 ||
        JS_PreventExtensions(host->context, host->scene) < 0)
        goto fail;
    return host;
fail:
    domiro_js_destroy(host);
    return NULL;
}

void domiro_js_destroy(DomiroJsHost *host)
{
    if (!host)
        return;
    if (host->context) {
        for (uint32_t i = 0; i < MODEL_LIMIT; ++i) {
            if (!host->models[i].live) continue;
            JS_FreeValues(host->context, host->models[i].fixed_update, host->models[i].on_event);
            clear_listeners(host,&host->models[i]);
            free(host->models[i].caps);
        }
        JS_FreeValue(host->context, host->scene);
        JS_FreeAtom(host->context, host->message_atom);
        JS_FreeContext(host->context);
    }
    if (host->runtime)
        JS_FreeRuntime(host->runtime);
    free(host->messages);
    free(host);
}

bool domiro_js_add_model(DomiroJsHost *host, DomiroJsPosition initial, DomiroJsHandle *out)
{
    if (!host || !out || !finite_position(initial))
        return false;
    for (uint32_t i = 0; i < MODEL_LIMIT; ++i) {
        Model *model = &host->models[i];
        if (!model->live && model->generation != UINT32_MAX) {
            model->generation++;
            model->binding_id[0] = '\0';
            model->controller = false;
            model->faulted = false;
            model->external_owned = model->external_absent = false;
            model->position = initial;
            model->on_event = JS_UNDEFINED;
            model->live = true;
            *out = (DomiroJsHandle){host, i, model->generation};
            return true;
        }
    }
    return false;
}

bool domiro_js_get_position(const DomiroJsHost *host, DomiroJsHandle model, DomiroJsPosition *out)
{
    if (!out || !live_native(host, model))
        return false;
    *out = host->models[model.slot].position;
    return true;
}

bool domiro_js_capture_position(DomiroJsHost *host, DomiroJsHandle handle, DomiroJsPosition position)
{
    if (!live_native(host, handle) || host->running_step || !finite_position(position))
        return false;
    host->models[handle.slot].position = position;
    host->models[handle.slot].captured = true;
    return true;
}

bool domiro_js_seed_external_position(DomiroJsHost *host, DomiroJsHandle handle, const DomiroJsPosition *position)
{
    if (!live_native(host, handle) || host->running_step || (position && !finite_position(*position)))
        return false;
    Model *model = &host->models[handle.slot];
    model->external_owned = true;
    if (position)
        model->position = *position;
    else if (!model->external_absent)
        discard_occurrence_work(host, handle);
    model->external_absent = !position;
    return true;
}

bool domiro_js_unmount(DomiroJsHost *host, DomiroJsHandle handle)
{
    if (!live_native(host, handle) || host->running_step)
        return false;
    Model *model = &host->models[handle.slot];
    discard_occurrence_work(host, handle);
    model->live = false;
    model->mounted = false;
    model->captured = false;
    JS_FreeValues(host->context, model->fixed_update, model->on_event);
    model->fixed_update = model->on_event = JS_UNDEFINED;
    clear_listeners(host,model);
    free(model->caps);
    model->caps = NULL;
    return true;
}

static DomiroJsStatus mount_program(DomiroJsHost *host, DomiroJsHandle handle,
                                    const char *label, const char *source,
                                    const DomiroJsHandle *refs, size_t ref_count,
                                    const uint8_t *bytes, size_t size,
                                    const DomiroJsCapabilities *caps, bool positions_readonly, DomiroJsError *error)
{
    if (error)
        *error = (DomiroJsError){0};
    if (!label)
        label = "<behavior>";
    if (!live_native(host, handle) || host->models[handle.slot].mounted || !source ||
        ref_count > MODEL_LIMIT || (ref_count && !refs))
        return report(error, DOMIRO_JS_INVALID, "mount", label, "invalid model, source, or references");
    if (host->async_disabled)
        return report(error, DOMIRO_JS_ASYNC, "mount", label, "script dispatch disabled");
    for (size_t i = 0; i < ref_count; ++i)
        if (!live_native(host, refs[i]))
            return report(error, DOMIRO_JS_INVALID, "mount", label, "invalid model reference");
    size_t length = 0;
    while (length <= SOURCE_LIMIT && source[length])
        ++length;
    if (length > SOURCE_LIMIT)
        return report(error, DOMIRO_JS_LIMIT, "mount", label, "behavior source too large");
    if (!now_ms(&host->started_ms))
        return report(error, DOMIRO_JS_LIMIT, "mount", label, "monotonic clock unavailable");

    JS_UpdateStackTop(host->runtime);
    JSContext *ctx = host->context;
    Model *model = &host->models[handle.slot];
    char source_name[sizeof(model->source)];
    snprintf(source_name, sizeof(source_name), "%s", label);
    const char *phase = bytes ? "bytecode" : "evaluate";
    JSValue factory;
    if (bytes) {
        JSValue program = JS_ReadObject(ctx, bytes, size, JS_READ_OBJ_BYTECODE);
        if (JS_IsException(program)) {
            factory = program;
        } else if (JS_VALUE_GET_TAG(program) != JS_TAG_FUNCTION_BYTECODE) {
            JS_FreeValue(ctx, program);
            return report(error, DOMIRO_JS_INVALID, phase, source_name, "expected global script bytecode");
        } else {
            factory = JS_EvalFunction(ctx, program); /* consumes program */
        }
    } else {
        factory = JS_Eval(ctx, source, length, source_name, JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_STRICT);
    }
    JSValue self = JS_UNDEFINED, bound = JS_UNDEFINED, update = JS_UNDEFINED;
    JSValue fixed = JS_UNDEFINED, event = JS_UNDEFINED;
    DomiroJsStatus status = check_result(host, factory, phase, source_name, error);
    if (status != DOMIRO_JS_OK)
        goto done;
    if (!JS_IsFunction(ctx, factory)) {
        status = report(error, DOMIRO_JS_INVALID, phase, source_name, "behavior source must yield a factory function");
        goto done;
    }
    phase = "mount";
    self = model->controller ? JS_NULL : make_handle(host, handle);
    if (JS_IsException(self))
        goto binding_failed;
    bound = JS_NewArray(ctx);
    if (JS_IsException(bound))
        goto binding_failed;
    for (uint32_t i = 0; i < ref_count; ++i)
        if (define_item(ctx, bound, i, make_handle(host, refs[i])) < 0)
            goto binding_failed;

    if (caps && !install_capabilities(host, model, caps)) {
        status = report(error, DOMIRO_JS_INVALID, phase, source_name, "invalid capabilities");
        goto done;
    }
    host->active_slot = handle.slot;
    host->ops_remaining = STEP_OP_LIMIT;
    host->mounting_factory = true;
    JSValueConst args[] = {self, bound, host->scene};
    update = JS_Call(ctx, factory, JS_UNDEFINED, 3, args);
    host->mounting_factory = false;
    status = check_result(host, update, phase, source_name, error);
    if (status != DOMIRO_JS_OK)
        goto done;
    if (plain_object(host, update)) {
        fixed = named_property(ctx, update, "fixedUpdate");
        if (JS_IsException(fixed)) goto binding_failed;
        event = named_property(ctx, update, "onEvent");
        if (JS_IsException(event)) goto binding_failed;
    } else {
        fixed = JS_DupValue(ctx, update);
    }
    if ((!JS_IsUndefined(fixed) && !JS_IsFunction(ctx, fixed)) ||
        (!JS_IsUndefined(event) && !JS_IsFunction(ctx, event))) {
        status = report(error, DOMIRO_JS_INVALID, phase, source_name, "invalid fixedUpdate or onEvent callback");
        goto done;
    }
    model->fixed_update = fixed;
    model->on_event = event;
    fixed = event = JS_UNDEFINED;
    model->mounted = true;
    model->positions_readonly = positions_readonly;
    snprintf(model->source, sizeof(model->source), "%s", source_name);
    goto done;

binding_failed:
    status = check_result(host, JS_EXCEPTION, phase, source_name, error);
done:
    if (status != DOMIRO_JS_OK) {
        clear_listeners(host,model);
        free(model->caps);
        model->caps = NULL;
    }
    JS_FreeValues(ctx, factory, self, bound, update, fixed, event);
    return status;
}

DomiroJsStatus domiro_js_mount_trusted(DomiroJsHost *host, DomiroJsHandle handle,
                                      const char *label, const char *source,
                                      const DomiroJsHandle *refs, size_t ref_count, DomiroJsError *error)
{
    return mount_program(host, handle, label, source, refs, ref_count, NULL, 0, NULL, false, error);
}

DomiroJsStatus domiro_js_mount_capable_trusted(DomiroJsHost *host, DomiroJsHandle handle,
    const char *label, const char *source, const DomiroJsHandle *refs, size_t ref_count,
    const uint8_t *bytes, size_t size, const DomiroJsCapabilities *caps,
    bool positions_readonly, DomiroJsError *error)
{
    if ((bytes && !size) || (!bytes && size) || size > DOMIRO_JS_BYTECODE_LIMIT)
        return report(error, DOMIRO_JS_INVALID, "bytecode", label ? label : "", "invalid bytecode extent");
    return mount_program(host, handle, label, source, refs, ref_count, bytes, size, caps, positions_readonly, error);
}

DomiroJsStatus domiro_js_compile(DomiroJsHost *host, const char *label, const char *source,
                                uint8_t **bytes, size_t *size, DomiroJsError *error)
{
    if (!label)
        label = "<behavior>";
    if (!host || !source || !bytes || !size)
        return report(error, DOMIRO_JS_INVALID, "compile", label, "missing compiler input");
    *bytes = NULL;
    *size = 0;
    size_t len = 0;
    while (len <= SOURCE_LIMIT && source[len])
        ++len;
    if (len > SOURCE_LIMIT || !now_ms(&host->started_ms))
        return report(error, DOMIRO_JS_LIMIT, "compile", label, "source size or clock limit");
    JS_UpdateStackTop(host->runtime);
    JSContext *ctx = host->context;
    JSValue program = JS_Eval(ctx, source, len, label, JS_EVAL_TYPE_GLOBAL |
                             JS_EVAL_FLAG_STRICT | JS_EVAL_FLAG_COMPILE_ONLY);
    DomiroJsStatus status = check_result(host, program, "compile", label, error);
    if (status != DOMIRO_JS_OK) {
        JS_FreeValue(ctx, program);
        return status;
    }
    size_t n = 0;
    uint8_t *encoded = JS_WriteObject(ctx, &n, program, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, program);
    if (!encoded)
        return report_exception(host, error, "compile", label);
    if (!n || n > DOMIRO_JS_BYTECODE_LIMIT || expired(host)) {
        js_free(ctx, encoded);
        return report(error, DOMIRO_JS_LIMIT, "compile", label, "bytecode size or time budget exceeded");
    }
    uint8_t *copy = malloc(n);
    if (copy)
        memcpy(copy, encoded, n);
    js_free(ctx, encoded);
    if (!copy)
        return report(error, DOMIRO_JS_LIMIT, "compile", label, "could not allocate compiler output");
    *bytes = copy;
    *size = n;
    return DOMIRO_JS_OK;
}

void domiro_js_free_compiled(uint8_t *bytes)
{
    free(bytes);
}

static DomiroJsStatus isolate_fault(DomiroJsHost *host,DomiroJsStatus status,size_t prior_effects,DomiroJsError *error)
{
    if (status == DOMIRO_JS_OK || !host->binding_fault) return status;
    const uint32_t slot = host->active_slot;
    Model *model = &host->models[slot];
    model->faulted = true;
    size_t kept = 0;
    for (size_t i = 0; i < host->write_count; ++i) {
        if (host->writes[i].origin != slot) host->writes[kept++] = host->writes[i];
    }
    host->write_count = kept;
    MessageBuffer *m = host->messages;
    if (m) {
        kept = prior_effects;
        for (size_t i = kept; i < m->effect_count; ++i) {
            size_t src = (m->effect_head + i) % DOMIRO_JS_MESSAGE_LIMIT;
            if (m->effects[src].target.slot != slot) {
                if (kept != i) m->effects[(m->effect_head + kept) % DOMIRO_JS_MESSAGE_LIMIT] = m->effects[src];
                ++kept;
            }
        }
        m->effect_count = kept;
    }
    host->ops_remaining += host->ops_spent[slot];
    JS_FreeValues(host->context,model->fixed_update,model->on_event);
    model->fixed_update = model->on_event = JS_UNDEFINED;
    clear_listeners(host,model);
    host->binding_fault(host->scene_api.context,model->binding_id,error);
    *error = (DomiroJsError){0};
    return DOMIRO_JS_OK;
}

DomiroJsStatus domiro_js_fixed_step(DomiroJsHost *host, double dt, DomiroJsError *error)
{
    DomiroJsError local_error;
    if (!error) error=&local_error;
    *error = (DomiroJsError){0};
    const char *phase = "fixedUpdate";
    if (!host || !isfinite(dt) || dt <= 0)
        return report(error, DOMIRO_JS_INVALID, phase, "", "expected a positive finite fixed step");
    if (host->async_disabled)
        return report(error, DOMIRO_JS_ASYNC, phase, "", "script dispatch disabled");
    if (!now_ms(&host->started_ms))
        return report(error, DOMIRO_JS_LIMIT, phase, "", "monotonic clock unavailable");
    JS_UpdateStackTop(host->runtime);
    host->ops_remaining = STEP_OP_LIMIT;
    host->write_count = 0;
    memset(host->guest_ticks,0,sizeof(host->guest_ticks));
    memset(host->ops_spent,0,sizeof(host->ops_spent));
    DomiroJsStatus status = DOMIRO_JS_OK;
    MessageBuffer *m = host->messages;
    const size_t prior_effects = m ? m->effect_count : 0;
    host->running_step = true;
    if (m) {
        for (size_t i = 0; i < m->event_count && status == DOMIRO_JS_OK; ++i) {
            const QueuedEvent *row = &m->events[i];
            if (!live_native(host, row->target)) continue;
            host->active_slot = row->target.slot;
            Model *model = &host->models[host->active_slot];
            if (model->faulted) continue;
            status = dispatch_listener_event(host,model,row,error);
            status = isolate_fault(host,status,prior_effects,error);
        }
        m->event_count = 0;
    }
    for (uint32_t i = 0; i < MODEL_LIMIT && status == DOMIRO_JS_OK; ++i) {
        Model *model = &host->models[i];
        if (model->external_absent || JS_IsUndefined(model->fixed_update))
            continue;
        host->active_slot = i;
        if (!start_guest(host)) {
            status = report(error,DOMIRO_JS_LIMIT,phase,model->source,"callback clock unavailable");
            status = isolate_fault(host,status,prior_effects,error);
            continue;
        }
        JSValueConst args[] = {host->scene, JS_NewFloat64(host->context, dt)};
        JSValue value = JS_Call(host->context, model->fixed_update, JS_UNDEFINED, 2, args);
        status = check_result(host, value, phase, model->source, error);
        if (status == DOMIRO_JS_OK && !JS_IsUndefined(value))
            status = report(error, DOMIRO_JS_INVALID, phase, model->source, "fixedUpdate must return undefined");
        JS_FreeValues(host->context, value, args[1]);
        end_guest(host);
        status = isolate_fault(host,status,prior_effects,error);
    }
    host->running_step = false;
    if (host->scene_api.finish) host->scene_api.finish(host->scene_api.context, status == DOMIRO_JS_OK);
    if (m && status != DOMIRO_JS_OK) m->effect_count = prior_effects;
    if (status == DOMIRO_JS_OK) {
        for (size_t i = 0; i < host->write_count; ++i) {
            PositionWrite write = host->writes[i];
            host->models[write.slot].position = write.position;
        }
    }
    for (uint32_t i = 0; i < MODEL_LIMIT; ++i)
        host->models[i].captured = false;
    return status;
}
