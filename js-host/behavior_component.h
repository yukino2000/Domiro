#ifndef DOMIRO_BEHAVIOR_COMPONENT_H
#define DOMIRO_BEHAVIOR_COMPONENT_H

#include "js_host.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DOMIRO_BEHAVIOR_COMPONENT_ABI 1u
#define DOMIRO_BEHAVIOR_COMPONENT_SYMBOL "domiro_behavior_component_v1"

typedef struct DomiroBehaviorRuntime DomiroBehaviorRuntime;
typedef struct { const char *id; DomiroJsPosition position; } DomiroBehaviorModel;

/* Only use an artifact from a separately verified/authenticated release made
 * by the installed compiler. Matching hashes are not provenance. Do not pass
 * project-authored or merely self-hashed bytecode to this interface. */
typedef struct {
    const char *build_fingerprint;
    const char *source_sha256;
    const char *bytecode_sha256;
    const uint8_t *bytes;
    size_t size;
} DomiroBehaviorTrustedBytecode;

typedef struct {
    const char *model;
    const char *label;
    const char *source;
    const char *const *refs;
    size_t ref_count;
    const DomiroBehaviorTrustedBytecode *trusted_bytecode; /* NULL = compile source on mount */
} DomiroBehaviorBinding;

typedef struct {
    const char *release_id;
    const DomiroBehaviorModel *models;
    size_t model_count;
    const DomiroBehaviorBinding *bindings;
    size_t binding_count;
} DomiroBehaviorRelease;

typedef struct {
    char model[DOMIRO_JS_NAME_LIMIT + 1];
    char action[DOMIRO_JS_NAME_LIMIT + 1];
    DomiroJsData args;
} DomiroBehaviorEffect;

typedef struct {
    uint32_t abi_version;
    uint32_t struct_size;
    const char *build_fingerprint;
    /* All inputs are borrowed for the duration of the call. No exceptions
     * cross the ABI. All runtime operations are on the same native thread. */
    DomiroBehaviorRuntime *(*create_trusted)(const DomiroBehaviorRelease *, DomiroJsError *);
    void (*destroy)(DomiroBehaviorRuntime *);
    bool (*mount_model)(DomiroBehaviorRuntime *, const DomiroBehaviorModel *, DomiroJsError *);
    bool (*attach_trusted)(DomiroBehaviorRuntime *, const DomiroBehaviorBinding *, DomiroJsError *);
    bool (*unmount_model)(DomiroBehaviorRuntime *, const char *id);
    bool (*position)(const DomiroBehaviorRuntime *, const char *id, DomiroJsPosition *);
    /* Process native capture first. Updates the fixed-step read view and
     * suppresses JS writes to this model in the next dispatched step only. */
    bool (*capture_position)(DomiroBehaviorRuntime *, const char *id, DomiroJsPosition);
    bool (*step)(DomiroBehaviorRuntime *, double dt, DomiroJsError *);
    /* Optional ABI v1 tail: capability array is parallel to release.bindings. */
    DomiroBehaviorRuntime *(*create_with_capabilities)(const DomiroBehaviorRelease *,
        const DomiroJsCapabilities *, size_t count, DomiroJsError *);
    bool (*enqueue)(DomiroBehaviorRuntime *, const char *model, const char *type, const DomiroJsData *);
    bool (*take_effect)(DomiroBehaviorRuntime *, DomiroBehaviorEffect *);
    /* Owner thread, between ticks. Only IDs in the retained verified release. */
    bool (*deactivate_model)(DomiroBehaviorRuntime *, const char *model);
    /* False with an empty diagnostic: unknown/already active or dependency dormant. */
    bool (*reactivate_model)(DomiroBehaviorRuntime *, const char *model, DomiroJsError *);
    /* Binding-indexed policy vector: 0 = legacy, 1 = read-only positions. */
    DomiroBehaviorRuntime *(*create_with_position_policy)(const DomiroBehaviorRelease *,
        const DomiroJsCapabilities *, const uint8_t *, size_t count, DomiroJsError *);
    /* Trusted embedding only, between steps. Null masks a mirror without
       changing its generation. Native ownership persists for the occurrence. */
    bool (*seed_external_position)(DomiroBehaviorRuntime *, const char *id, const DomiroJsPosition *);
    /* Optional owner-side property/publish gateway for authenticated releases.
       The table is copied; its context must outlive the runtime. */
    DomiroBehaviorRuntime *(*create_with_scene_api)(const DomiroBehaviorRelease *,
        const DomiroJsCapabilities *, const uint8_t *, size_t count, const DomiroJsSceneApi *, DomiroJsError *);
    uint32_t scoped_projection; /* 1 = scene.project through the scoped read gateway. */
    /* Availability also identifies support for scene.event.on/off. */
    void (*configure_dispatch)(DomiroBehaviorRuntime *, DomiroJsBindingFault, const char *run_id);
} DomiroBehaviorComponentV1;

typedef const DomiroBehaviorComponentV1 *(*DomiroBehaviorQueryV1)(void);

#ifdef __cplusplus
}
#endif
#endif
