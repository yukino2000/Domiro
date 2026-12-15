#include "domiro_frame_behavior.h"

#include <cstring>
#include <new>

namespace {
struct Instance { bool write_ref; };

DomiroFrameResult DOMIRO_FRAME_CALL create(const DomiroFrameCreate* input, void** out) {
#ifdef TEST_CAPABILITY_ABI
    if (!input->self.scene && !input->self.slot && !input->self.generation && !input->refs && !input->ref_count) {
        *out = nullptr;
        return DOMIRO_FRAME_OK;
    }
#endif
    if (input->ref_count != 1 || std::strcmp(input->refs[0].name, "target") != 0) {
        return DOMIRO_FRAME_INVALID_ARGUMENT;
    }
    *out = new (std::nothrow) Instance{input->refs[0].writable != 0};
    return *out ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
}

DomiroFrameResult DOMIRO_FRAME_CALL update(void* opaque, const DomiroFrameStep* step) {
#ifdef TEST_CAPABILITY_ABI
    const DomiroFrameProjectionRequest point{{"main", 4}, {}, {}, {}, {2, 0, 0}};
    DomiroFrameProjection projection{};
    if (step->project(step->write_context, &point, &projection) || projection.inside != 1)
        return DOMIRO_FRAME_CALLBACK_FAILED;
    const DomiroFrameEvent received{{"cpp.projected", 13}, nullptr, 0};
    if (step->publish_event(step->write_context, &received)) return DOMIRO_FRAME_CALLBACK_FAILED;
    if (!opaque)
        return !step->self.handle.scene && !step->self.handle.slot && !step->self.handle.generation &&
            !step->self.alive && !step->refs && !step->ref_count ? DOMIRO_FRAME_OK : DOMIRO_FRAME_CALLBACK_FAILED;
#endif
    const auto& ref = step->refs[0];
    DomiroFramePositionWrite writes[] = {
        {step->self.handle, {ref.position.x, step->self.position.y, ref.alive ? 1.0 : -1.0}},
        {ref.handle, {ref.position.x + 10, 0, 0}},
    };
    const auto* state = static_cast<const Instance*>(opaque);
    return step->stage_positions(step->write_context, writes, state->write_ref ? 2U : 1U);
}

void DOMIRO_FRAME_CALL destroy(void* opaque) { delete static_cast<Instance*>(opaque); }
} // namespace

const DomiroFrameModuleApi* DOMIRO_FRAME_CALL domiro_frame_behavior_query(uint32_t requested) {
#ifdef TEST_CAPABILITY_ABI
    constexpr auto version = DOMIRO_FRAME_ABI_VERSION;
#else
    constexpr auto version = DOMIRO_FRAME_LEGACY_ABI_VERSION;
#endif
    static const DomiroFrameModuleApi api{
        version, sizeof(DomiroFrameModuleApi), create, update, destroy
    };
    return requested == version ? &api : nullptr;
}
