#ifndef DOMIRO_BEHAVIOR_H
#define DOMIRO_BEHAVIOR_H

#include <stdint.h>

#if defined(DOMIRO_BUILDING_BEHAVIOR) && defined(_WIN32)
#define DOMIRO_EXPORT __declspec(dllexport)
#elif defined(DOMIRO_BUILDING_BEHAVIOR)
#define DOMIRO_EXPORT __attribute__((visibility("default")))
#else
#define DOMIRO_EXPORT
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define DOMIRO_BEHAVIOR_ABI_VERSION UINT32_C(1)
#define DOMIRO_BEHAVIOR_ENTRY "domiro_behavior_query_v1"

typedef struct DomiroBehaviorV1 {
    uint32_t size;
    uint32_t version;
    /* Instance ownership stays inside the module. Callbacks must not throw. */
    void *(*create)(int32_t initial_value);
    int32_t (*step)(void *instance, int32_t delta, int32_t *next_value);
    void (*destroy)(void *instance);
} DomiroBehaviorV1;

typedef const DomiroBehaviorV1 *(*DomiroBehaviorQueryV1)(void);
/* The table is immutable and valid only until the library is unloaded. */
DOMIRO_EXPORT const DomiroBehaviorV1 *domiro_behavior_query_v1(void);

#ifdef __cplusplus
}
#endif
#endif
