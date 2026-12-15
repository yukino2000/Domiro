#ifndef DOMIRO_FRAME_BEHAVIOR_H
#define DOMIRO_FRAME_BEHAVIOR_H

#include <stdint.h>

#if defined(_WIN32)
# define DOMIRO_FRAME_CALL __cdecl
# if defined(DOMIRO_FRAME_BUILD_MODULE)
#  define DOMIRO_FRAME_EXPORT __declspec(dllexport)
# else
#  define DOMIRO_FRAME_EXPORT
# endif
#else
# define DOMIRO_FRAME_CALL
# if defined(DOMIRO_FRAME_BUILD_MODULE)
#  define DOMIRO_FRAME_EXPORT __attribute__((visibility("default")))
# else
#  define DOMIRO_FRAME_EXPORT
# endif
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define DOMIRO_FRAME_ABI_VERSION UINT32_C(4)
#define DOMIRO_FRAME_PROPERTY_ABI_VERSION UINT32_C(3)
#define DOMIRO_FRAME_LEGACY_ABI_VERSION UINT32_C(2)
#define DOMIRO_FRAME_ENTRY "domiro_frame_behavior_query"
#define DOMIRO_FRAME_MAX_REFS UINT32_C(32)
#define DOMIRO_FRAME_MAX_WRITES (DOMIRO_FRAME_MAX_REFS + UINT32_C(1))
#define DOMIRO_FRAME_MAX_ACTION_REQUESTS UINT32_C(4) /* Per callback. */
#define DOMIRO_FRAME_MAX_ACTION_ARGS UINT32_C(16)
#define DOMIRO_FRAME_MAX_ACTION_NAME_BYTES UINT32_C(128) /* Also limits argument keys. */
#define DOMIRO_FRAME_MAX_ACTION_STRING_BYTES UINT32_C(1024)
#define DOMIRO_FRAME_MAX_PROPERTIES UINT32_C(16) /* Per mount. */
#define DOMIRO_FRAME_MAX_PROPERTY_OPS UINT32_C(32) /* Reads and writes combined, per callback. */
#define DOMIRO_FRAME_MAX_PROPERTY_TEXT_BYTES UINT32_C(512)
#define DOMIRO_FRAME_MAX_EVENTS UINT32_C(16) /* Per mount, per tick. */
#define DOMIRO_FRAME_MAX_EVENT_FIELDS UINT32_C(16)
#define DOMIRO_FRAME_MAX_EVENT_TEXT_BYTES UINT32_C(512)
#define DOMIRO_FRAME_MAX_QUERY_OPS UINT32_C(32) /* Projection and UI text, combined. */

/* Opaque value; may be copied, never synthesized. An old generation never retargets. */
typedef struct DomiroFrameHandle {
    uint64_t scene;
    uint32_t slot;
    uint32_t generation;
} DomiroFrameHandle;

typedef struct DomiroFrameVec3 { double x, y, z; } DomiroFrameVec3;
typedef uint32_t DomiroFrameResult;
enum {
    DOMIRO_FRAME_OK = 0,
    DOMIRO_FRAME_INVALID_ARGUMENT = 1,
    DOMIRO_FRAME_INVALID_HANDLE = 2,
    DOMIRO_FRAME_READ_ONLY = 3,
    DOMIRO_FRAME_CAPACITY = 4,
    DOMIRO_FRAME_DUPLICATE_WRITE = 5,
    DOMIRO_FRAME_CALLBACK_FAILED = 6,
    DOMIRO_FRAME_WRITE_CONFLICT = 7,
    DOMIRO_FRAME_ACTION_DENIED = 8,
    DOMIRO_FRAME_PROPERTY_DENIED = 9,
    DOMIRO_FRAME_CAPABILITY_DENIED = 10,
    DOMIRO_FRAME_NOT_AVAILABLE = 11
};

typedef struct DomiroFrameBinding {
    const char *name; /* UTF-8, NUL terminated; borrowed for create only. */
    DomiroFrameHandle handle;
    uint32_t writable; /* Exact reference grant: 0 or 1, independent of self access. */
} DomiroFrameBinding;

typedef struct DomiroFrameCreate {
    DomiroFrameHandle self; /* All zero for an ABI 4 application controller (no refs). */
    const DomiroFrameBinding *refs;
    uint32_t ref_count;
} DomiroFrameCreate;

typedef struct DomiroFrameObservation {
    DomiroFrameHandle handle;
    DomiroFrameVec3 position; /* Zeroed if alive == 0. */
    uint32_t alive;
} DomiroFrameObservation;

typedef struct DomiroFramePositionWrite {
    DomiroFrameHandle handle;
    DomiroFrameVec3 position;
} DomiroFramePositionWrite;

typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameStagePositions)(
    void *context, const DomiroFramePositionWrite *writes, uint32_t count);

/* Counted UTF-8, without NUL bytes. Pointer lifetime is specific to each use. */
typedef struct DomiroFrameText { const char *data; uint32_t size; } DomiroFrameText;
enum {
    DOMIRO_FRAME_ACTION_NULL = 0,
    DOMIRO_FRAME_ACTION_BOOL = 1,
    DOMIRO_FRAME_ACTION_NUMBER = 2,
    DOMIRO_FRAME_ACTION_STRING = 3
};
typedef struct DomiroFrameActionArg {
    DomiroFrameText key;
    uint32_t kind;
    union {
        uint32_t boolean; /* Exactly 0 or 1. */
        double number;    /* Finite. */
        DomiroFrameText string;
    } value;
} DomiroFrameActionArg;
typedef struct DomiroFrameActionRequest {
    DomiroFrameText action;
    const DomiroFrameActionArg *args; /* NULL is valid only when arg_count is zero. */
    uint32_t arg_count;
} DomiroFrameActionRequest;
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameStageAction)(
    void *context, const DomiroFrameActionRequest *request);

/* Opaque mount-scoped value; copy a listed handle, never synthesize one. */
typedef struct DomiroFramePropertyHandle {
    uint64_t scene;
    uint64_t attachment;
    uint32_t ordinal;
} DomiroFramePropertyHandle;
enum {
    DOMIRO_FRAME_PROPERTY_READ = 1,
    DOMIRO_FRAME_PROPERTY_WRITE = 2,
    DOMIRO_FRAME_PROPERTY_READ_WRITE = 3
};
typedef struct DomiroFramePropertyBinding {
    DomiroFramePropertyHandle handle;
    uint32_t access;
} DomiroFramePropertyBinding;
enum {
    DOMIRO_FRAME_PROPERTY_SCALAR = 1,
    DOMIRO_FRAME_PROPERTY_VEC2 = 2,
    DOMIRO_FRAME_PROPERTY_VEC3 = 3,
    DOMIRO_FRAME_PROPERTY_VEC4 = 4,
    DOMIRO_FRAME_PROPERTY_TEXT = 5,
    DOMIRO_FRAME_PROPERTY_BOOL = 6,
    DOMIRO_FRAME_PROPERTY_INT = 7,
    DOMIRO_FRAME_PROPERTY_BVEC2 = 8, DOMIRO_FRAME_PROPERTY_BVEC3, DOMIRO_FRAME_PROPERTY_BVEC4,
    DOMIRO_FRAME_PROPERTY_IVEC2, DOMIRO_FRAME_PROPERTY_IVEC3, DOMIRO_FRAME_PROPERTY_IVEC4,
    DOMIRO_FRAME_PROPERTY_UINT, DOMIRO_FRAME_PROPERTY_UVEC2, DOMIRO_FRAME_PROPERTY_UVEC3, DOMIRO_FRAME_PROPERTY_UVEC4,
    DOMIRO_FRAME_PROPERTY_MAT2, DOMIRO_FRAME_PROPERTY_MAT3, DOMIRO_FRAME_PROPERTY_MAT4
};
typedef struct DomiroFramePropertyValue {
    uint32_t kind;
    union {
        double scalar;
        uint32_t boolean; /* Exactly 0 or 1. */
        int32_t integer;
        double vector[4]; /* First 2, 3, or 4 components, as indicated by kind. */
        uint32_t boolean_vector[4]; /* Exactly 0 or 1 per active lane. */
        int32_t integer_vector[4];
        uint32_t unsigned_integer;
        uint32_t unsigned_vector[4];
        double matrix[16]; /* Compact column-major (4, 9 or 16 entries). */
        struct {
            uint32_t size;
            char data[DOMIRO_FRAME_MAX_PROPERTY_TEXT_BYTES]; /* Counted UTF-8, no NUL. */
        } text;
    } value;
} DomiroFramePropertyValue;
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameReadProperty)(
    void *context, DomiroFramePropertyHandle property, DomiroFramePropertyValue *out);
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameStageProperty)(
    void *context, DomiroFramePropertyHandle property, const DomiroFramePropertyValue *value);

typedef struct DomiroFrameProjection {
    double x, y, depth;
    uint32_t inside; /* 0 or 1. */
} DomiroFrameProjection;
typedef struct DomiroFrameProjectionRequest {
    DomiroFrameText viewport;
    DomiroFrameText instance, mesh, joint; /* All empty for world; all present for joint. */
    DomiroFrameVec3 offset; /* World point or joint-local offset respectively. */
} DomiroFrameProjectionRequest;
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameProject)(
    void *context, const DomiroFrameProjectionRequest *request, DomiroFrameProjection *out);

/* Opaque owner-retained match. A zero-initialized value means no prior match. */
typedef struct DomiroFrameTextMatch {
    uint64_t scene, attachment;
    uint32_t token;
} DomiroFrameTextMatch;
enum {
    DOMIRO_FRAME_TEXT_FIND = 0,
    DOMIRO_FRAME_TEXT_SELECT = 1,
    DOMIRO_FRAME_TEXT_SCROLL = 2,
    DOMIRO_FRAME_TEXT_CLEAR = 3
};
typedef struct DomiroFrameTextRequest {
    DomiroFrameText panel, node;
    uint32_t op;
    DomiroFrameText query; /* Non-empty for FIND only. */
    DomiroFrameTextMatch prior; /* Optional for FIND/SCROLL, required for SELECT/CLEAR. */
    uint32_t reverse; /* 0 or 1 for FIND, 0 otherwise. */
} DomiroFrameTextRequest;
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameUiText)(
    void *context, const DomiroFrameTextRequest *request, DomiroFrameTextMatch *out);

/* Event fields are flat values with the same tags as an action argument.
 * Received events and their buffers are borrowed for the callback. For
 * publication, input is borrowed for the call only and copied on success. */
typedef struct DomiroFrameEvent {
    DomiroFrameText type;
    const DomiroFrameActionArg *fields;
    uint32_t field_count;
} DomiroFrameEvent;
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFramePublishEvent)(
    void *context, const DomiroFrameEvent *event);

typedef struct DomiroFrameStep {
    uint64_t tick;       /* First fixed step is 1. */
    double dt_seconds;   /* Positive and constant for this Scene. */
    DomiroFrameObservation self; /* All zero for a controller; alive marks a present sample. */
    const DomiroFrameObservation *refs; /* Same order as create; callback lifetime only. */
    uint32_t ref_count;
    void *write_context;              /* Callback lifetime only; not a scene pointer. */
    DomiroFrameStagePositions stage_positions; /* Self may be read-only; controllers have no position authority. */
    DomiroFrameStageAction stage_action; /* Use write_context; origin is the mounted program. */
    /* ABI 3 tail. Grants are in manifest order for this program. The list and
     * context are borrowed for this callback only; handles expire at detach.
     * Use write_context for both calls. Reads observe pre-tick values. A
     * property may be staged once per callback; writes are copied on staging.
     * Any rejected property operation rejects this callback's entire batch.
     * Staged properties commit only if the whole native tick succeeds. */
    const DomiroFramePropertyBinding *properties;
    uint32_t property_count;
    DomiroFrameReadProperty read_property;
    DomiroFrameStageProperty stage_property;
    /* ABI 4 tail. All functions use write_context. Query misses/denials can be
     * handled, and do not poison a batch. UI text operations are synchronous,
     * as on the JS surface. A successful publish stages an event; delivery is
     * only after a successful whole tick. Events are FIFO, consumed once. */
    const DomiroFrameEvent *events;
    uint32_t event_count;
    DomiroFrameProject project;
    DomiroFrameUiText ui_text; /* out required for FIND only. */
    DomiroFramePublishEvent publish_event;
} DomiroFrameStep;

/* No exception may cross the C ABI. Allocate/free instance state in the same module.
 * Successful create initializes out_state (NULL is valid for stateless modules).
 * On create failure the module must clean up and leave out_state NULL.
 * Returning nonzero or making any rejected staging call discards this callback's writes.
 * Action requests become eligible for host dispatch only after a successful whole tick.
 * Callbacks must return synchronously; do not retain borrowed buffers or contexts.
 */
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameCreateFn)(const DomiroFrameCreate *, void **out_state);
typedef DomiroFrameResult (DOMIRO_FRAME_CALL *DomiroFrameUpdateFn)(void *state, const DomiroFrameStep *);
typedef void (DOMIRO_FRAME_CALL *DomiroFrameDestroyFn)(void *state);

typedef struct DomiroFrameModuleApi {
    uint32_t abi_version;
    uint32_t struct_size;
    DomiroFrameCreateFn create;
    DomiroFrameUpdateFn fixed_update;
    DomiroFrameDestroyFn destroy;
} DomiroFrameModuleApi;

typedef const DomiroFrameModuleApi *(DOMIRO_FRAME_CALL *DomiroFrameQueryFn)(uint32_t requested_abi);

/* Return a static descriptor for the requested ABI, or NULL if unsupported. */
DOMIRO_FRAME_EXPORT const DomiroFrameModuleApi *DOMIRO_FRAME_CALL
    domiro_frame_behavior_query(uint32_t requested_abi);

#ifdef __cplusplus
}
#endif
#endif
