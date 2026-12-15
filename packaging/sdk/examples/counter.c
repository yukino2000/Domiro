#include "domiro_behavior.h"
#include <stdlib.h>

static void *create(int32_t initial) {
    int32_t *value = malloc(sizeof(*value));
    if (value) *value = initial;
    return value;
}

static int32_t step(void *instance, int32_t delta, int32_t *next) {
    if (!instance || !next) return -1;
    int32_t *value = instance;
    const int64_t sum = (int64_t)*value + delta;
    if (sum < INT32_MIN || sum > INT32_MAX) return -1;
    *next = *value = (int32_t)sum;
    return 0;
}

static const DomiroBehaviorV1 behavior = { sizeof(behavior), DOMIRO_BEHAVIOR_ABI_VERSION, create, step, free };
const DomiroBehaviorV1 *domiro_behavior_query_v1(void) { return &behavior; }
