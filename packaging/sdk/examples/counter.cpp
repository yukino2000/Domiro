#include "domiro_behavior.h"
#include <limits>
#include <new>

static void *create(int32_t initial) { return new (std::nothrow) int32_t(initial); }
static void destroy(void *instance) { delete static_cast<int32_t *>(instance); }

static int32_t step(void *instance, int32_t delta, int32_t *next) {
    if (!instance || !next) return -1;
    auto &value = *static_cast<int32_t *>(instance);
    const auto sum = int64_t{value} + delta;
    if (sum < std::numeric_limits<int32_t>::min() || sum > std::numeric_limits<int32_t>::max()) return -1;
    *next = value = static_cast<int32_t>(sum);
    return 0;
}

static const DomiroBehaviorV1 behavior = { sizeof(behavior), DOMIRO_BEHAVIOR_ABI_VERSION, create, step, destroy };
const DomiroBehaviorV1 *domiro_behavior_query_v1(void) { return &behavior; }
