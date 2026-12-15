// One raw std140 slot per reflected declaration.
#ifndef DOMIRO_UNIFORM_SLOTS
#define DOMIRO_UNIFORM_SLOTS domiroUniformBits
#endif
vec4 domiro_float_uniform(int slot) { return uintBitsToFloat(DOMIRO_UNIFORM_SLOTS[slot]); }
int domiro_int_uniform(int slot) { return int(DOMIRO_UNIFORM_SLOTS[slot].x); }
bool domiro_bool_uniform(int slot) { return DOMIRO_UNIFORM_SLOTS[slot].x != 0u; }
ivec4 domiro_ivec_uniform(int slot) { return ivec4(DOMIRO_UNIFORM_SLOTS[slot]); }
bvec4 domiro_bvec_uniform(int slot) { return notEqual(DOMIRO_UNIFORM_SLOTS[slot],uvec4(0)); }
uvec4 domiro_uvec_uniform(int slot) { return DOMIRO_UNIFORM_SLOTS[slot]; }
#undef DOMIRO_UNIFORM_SLOTS
