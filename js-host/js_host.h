#ifndef DOMIRO_JS_HOST_H
#define DOMIRO_JS_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct DomiroJsHost DomiroJsHost;

typedef struct {
    const DomiroJsHost *owner;
    uint32_t slot;
    uint32_t generation;
} DomiroJsHandle;

typedef struct { double x, y, z; } DomiroJsPosition;

typedef enum {
    DOMIRO_JS_OK,
    DOMIRO_JS_INVALID,
    DOMIRO_JS_LIMIT,
    DOMIRO_JS_EXCEPTION,
    DOMIRO_JS_ASYNC
} DomiroJsStatus;

typedef struct {
    /* Stable even when the VM cannot format the exception. */
    char phase[24];
    char source[128];
    char message[256];
} DomiroJsError;

#define DOMIRO_JS_CAP_LIMIT 16u
#define DOMIRO_JS_MESSAGE_LIMIT 16u
#define DOMIRO_JS_NAME_LIMIT 128u
#define DOMIRO_JS_TEXT_LIMIT 512u
typedef enum { DOMIRO_JS_NULL, DOMIRO_JS_BOOL, DOMIRO_JS_NUMBER, DOMIRO_JS_TEXT } DomiroJsKind;
typedef struct {
    char key[DOMIRO_JS_NAME_LIMIT + 1];
    DomiroJsKind kind;
    union { bool boolean; double number; char text[DOMIRO_JS_TEXT_LIMIT + 1]; } value;
} DomiroJsField;
typedef struct {
    size_t count;
    DomiroJsField fields[DOMIRO_JS_CAP_LIMIT];
} DomiroJsData;
typedef struct {
    const char *const *events;
    size_t event_count;
    const char *const *actions;
    size_t action_count;
} DomiroJsCapabilities;
typedef struct {
    DomiroJsHandle target;
    char action[DOMIRO_JS_NAME_LIMIT + 1];
    DomiroJsData args;
} DomiroJsEffect;

/* Owner-side capability gateway. Identities originate from the active mounted
 * binding; inputs/outputs are borrowed only for the duration of the call. */
enum {
    DOMIRO_JS_PROPERTY_BOOL = 5, DOMIRO_JS_PROPERTY_INT = 6,
    DOMIRO_JS_PROPERTY_BVEC2 = 7, DOMIRO_JS_PROPERTY_BVEC3, DOMIRO_JS_PROPERTY_BVEC4,
    DOMIRO_JS_PROPERTY_IVEC2, DOMIRO_JS_PROPERTY_IVEC3, DOMIRO_JS_PROPERTY_IVEC4,
    DOMIRO_JS_PROPERTY_UINT, DOMIRO_JS_PROPERTY_UVEC2, DOMIRO_JS_PROPERTY_UVEC3, DOMIRO_JS_PROPERTY_UVEC4,
    DOMIRO_JS_PROPERTY_MAT2, DOMIRO_JS_PROPERTY_MAT3, DOMIRO_JS_PROPERTY_MAT4
};
static inline uint32_t domiro_js_property_bool_width(uint32_t tag) {
    return tag == DOMIRO_JS_PROPERTY_BOOL ? 1 :
        (tag >= DOMIRO_JS_PROPERTY_BVEC2 && tag <= DOMIRO_JS_PROPERTY_BVEC4) ? tag - DOMIRO_JS_PROPERTY_BVEC2 + 2 : 0;
}
static inline uint32_t domiro_js_property_int_width(uint32_t tag) {
    return tag == DOMIRO_JS_PROPERTY_INT ? 1 :
        (tag >= DOMIRO_JS_PROPERTY_IVEC2 && tag <= DOMIRO_JS_PROPERTY_IVEC4) ? tag - DOMIRO_JS_PROPERTY_IVEC2 + 2 : 0;
}
static inline uint32_t domiro_js_property_uint_width(uint32_t tag) {
    return (tag >= DOMIRO_JS_PROPERTY_UINT && tag <= DOMIRO_JS_PROPERTY_UVEC4) ? tag - DOMIRO_JS_PROPERTY_UINT + 1 : 0;
}
static inline uint32_t domiro_js_property_matrix_dimension(uint32_t tag) {
    return (tag >= DOMIRO_JS_PROPERTY_MAT2 && tag <= DOMIRO_JS_PROPERTY_MAT4) ? tag - DOMIRO_JS_PROPERTY_MAT2 + 2 : 0;
}
typedef struct {
    uint32_t components; /* 0=text, 1..4=numbers, discrete tags specify type/width of exact lanes in numbers[]. */
    double numbers[4];
    union {
        char text[DOMIRO_JS_TEXT_LIMIT + 1];
        double matrix[16]; /* MAT tags: compact column-major (4, 9 or 16 entries). */
    };
} DomiroJsPropertyValue;
typedef struct {
    void *context;
    bool (*get)(void *, const char *binding, const DomiroJsData *target, DomiroJsPropertyValue *);
    bool (*set)(void *, const char *binding, const DomiroJsData *target, const DomiroJsPropertyValue *);
    bool (*publish)(void *, const char *binding, const char *type, const DomiroJsData *payload);
    void (*finish)(void *, bool successful_step);
    /* op 0=find, 1=select, 2=scroll, 3=clear; match=0 means no anchor. */
    bool (*ui_text)(void *, const char *binding, uint32_t generation, unsigned op, const DomiroJsData *scope,
                    const char *query, uint32_t match, bool reverse, uint32_t *result);
} DomiroJsSceneApi;
bool domiro_js_identify_model(DomiroJsHost *, DomiroJsHandle, const char *id, bool controller);
void domiro_js_set_scene_api(DomiroJsHost *, const DomiroJsSceneApi *);
typedef void (*DomiroJsBindingFault)(void *context, const char *binding, const DomiroJsError *);
/* Trusted embedding, between steps. A non-null callback isolates a faulty
 * mounted binding; context is borrowed from the scene API. The Run ID is copied. */
void domiro_js_configure_dispatch(DomiroJsHost *, DomiroJsBindingFault, const char *run_id);

/* Called by the trusted owner between steps. Events are copied. Successful
 * step effects are drained FIFO; failed steps publish no effects. */
bool domiro_js_configure_capabilities(DomiroJsHost *, DomiroJsHandle, const DomiroJsCapabilities *);
bool domiro_js_enqueue(DomiroJsHost *, DomiroJsHandle, const char *type, const DomiroJsData *);
bool domiro_js_take_effect(DomiroJsHost *, DomiroJsEffect *);

/* One isolated QuickJS runtime per behavior host.
 * Create, use and destroy on the same thread. Native handles are valid only
 * within the original Run's lifetime. Not a security sandbox. */
DomiroJsHost *domiro_js_create(void);
void domiro_js_destroy(DomiroJsHost *host);
bool domiro_js_add_model(DomiroJsHost *host, DomiroJsPosition initial, DomiroJsHandle *out);
bool domiro_js_get_position(const DomiroJsHost *host, DomiroJsHandle model, DomiroJsPosition *out);
/* Native capture publishes world-space translation before fixedUpdate and
 * reserves this model's position until the next dispatched fixed step. */
bool domiro_js_capture_position(DomiroJsHost *host, DomiroJsHandle model, DomiroJsPosition position);
bool domiro_js_unmount(DomiroJsHost *host, DomiroJsHandle model);

/* Call only after the caller has verified project trust and source provenance.
 * NUL-terminated source is evaluated once; its result must be a function
 * (self, refs, scene) => fixedUpdate, {fixedUpdate?, onEvent?}, or undefined.
 * One behavior per live model. refs are explicitly granted model capabilities.
 * label is a diagnostic identifier, not a path that this host opens.
 * Error outputs may be NULL. No filesystem, module loader or bytecode API. */
DomiroJsStatus domiro_js_mount_trusted(DomiroJsHost *host, DomiroJsHandle model,
                                      const char *label, const char *source,
                                      const DomiroJsHandle *refs, size_t ref_count,
                                      DomiroJsError *error);

/* Called by the Run's fixed-step scheduler, not by presentation. Synchronous
 * callbacks run in ascending model-slot order and see pre-step positions.
 * scene.readPositions([handle, ...]) -> [[x, y, z], ...].
 * scene.writePositions([[handle, x, y, z], ...]) stages absolute positions.
 * Duplicate writes are last-in-order. Without configured isolation a failed
 * step commits no positions and an async job disables dispatch for the Run.
 * With isolation only the failed occurrence's staged writes are discarded.
 * JS closure mutations are not rolled back; queued jobs are never executed. */
DomiroJsStatus domiro_js_fixed_step(DomiroJsHost *host, double dt, DomiroJsError *error);

#ifdef __cplusplus
}
#endif
#endif
