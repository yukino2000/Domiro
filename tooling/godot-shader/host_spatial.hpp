// SPDX-License-Identifier: MIT
#pragma once

#include "host_mode.hpp"

namespace domiro_shader {
namespace spatial_detail {
struct BuiltinWrites {
    using SL = ShaderLanguage;
    using Node = SL::Node;
    const SL::ShaderNode &shader;
    Flags &flags;
    bool uses_depth = false;
    bool writes_depth = false;

    // Godot write actions cover simple stores but miss ++/-- and
    // an indexed matrix column followed by a swizzle in out/inout calls.
    void mark_target(const Node *node) {
        while (node->type == Node::NODE_TYPE_MEMBER || node->is_indexed()) {
            if (node->type == Node::NODE_TYPE_MEMBER) {
                node = static_cast<const SL::MemberNode *>(node)->owner;
            } else if (node->type == Node::NODE_TYPE_OPERATOR) {
                node = static_cast<const SL::OperatorNode *>(node)->arguments[0];
            } else {
                return;
            }
        }
        if (node->type != Node::NODE_TYPE_VARIABLE) return;
        const auto &var = *static_cast<const SL::VariableNode *>(node);
        if (var.is_local) return;
        if (var.name == "PROJECTION_MATRIX") flags.at("writesProjectionMatrix") = true;
        if (var.name == "MODELVIEW_MATRIX") flags.at("writesModelviewMatrix") = true;
        if (var.name == "MODELVIEW_NORMAL_MATRIX") flags.at("writesModelviewNormalMatrix") = true;
        if (var.name == "DEPTH") writes_depth = true;
    }

    void scan(const Node *node) {
        if (!node) return;
        if (node->type == Node::NODE_TYPE_VARIABLE) {
            const auto &var = *static_cast<const SL::VariableNode *>(node);
            uses_depth |= !var.is_local && var.name == "DEPTH";
            return;
        }
        switch (node->type) {
            case Node::NODE_TYPE_BLOCK:
                for (const auto *stmt : static_cast<const SL::BlockNode *>(node)->statements) scan(stmt);
                break;
            case Node::NODE_TYPE_CONTROL_FLOW: {
                const auto &flow = *static_cast<const SL::ControlFlowNode *>(node);
                for (const auto *expr : flow.expressions) scan(expr);
                for (const auto *block : flow.blocks) scan(block);
                break;
            }
            case Node::NODE_TYPE_VARIABLE_DECLARATION:
                for (const auto &decl : static_cast<const SL::VariableDeclarationNode *>(node)->declarations) {
                    scan(decl.size_expression);
                    for (const auto *expr : decl.initializer) scan(expr);
                }
                break;
            case Node::NODE_TYPE_ARRAY_CONSTRUCT:
                for (const auto *expr : static_cast<const SL::ArrayConstructNode *>(node)->initializer) scan(expr);
                break;
            case Node::NODE_TYPE_ARRAY: {
                const auto &array = *static_cast<const SL::ArrayNode *>(node);
                scan(array.index_expression);
                scan(array.call_expression);
                scan(array.assign_expression);
                break;
            }
            case Node::NODE_TYPE_MEMBER: {
                const auto &member = *static_cast<const SL::MemberNode *>(node);
                scan(member.owner);
                scan(member.index_expression);
                scan(member.call_expression);
                scan(member.assign_expression);
                break;
            }
            case Node::NODE_TYPE_OPERATOR: {
                const auto &op = *static_cast<const SL::OperatorNode *>(node);
                if ((op.op >= SL::OP_ASSIGN && op.op <= SL::OP_ASSIGN_BIT_XOR) ||
                        op.op == SL::OP_INCREMENT || op.op == SL::OP_DECREMENT ||
                        op.op == SL::OP_POST_INCREMENT || op.op == SL::OP_POST_DECREMENT) {
                    mark_target(op.arguments[0]);
                } else if (op.op == SL::OP_CALL) {
                    // The callee name already identifies the overload resolved by Godot.
                    const auto &name = static_cast<const SL::VariableNode *>(op.arguments[0])->name;
                    const auto *callee = shader.functions.getptr(name);
                    for (int i = 1; i < op.arguments.size(); ++i) {
                        if (callee) {
                            const auto qualifier = callee->function->arguments[i - 1].qualifier;
                            if (qualifier == SL::ARGUMENT_QUALIFIER_OUT || qualifier == SL::ARGUMENT_QUALIFIER_INOUT) {
                                mark_target(op.arguments[i]);
                            }
                        } else if (SL::is_builtin_func_out_parameter(name, i - 1)) {
                            mark_target(op.arguments[i]);
                        }
                    }
                }
                // Argument zero identifies the callee/type, not a value read.
                const int start = op.op == SL::OP_CALL || op.op == SL::OP_CONSTRUCT || op.op == SL::OP_STRUCT ? 1 : 0;
                for (int i = start; i < op.arguments.size(); ++i) scan(op.arguments[i]);
                break;
            }
            default:
                break;
        }
    }
};
}

inline constexpr HostMode spatial_mode{
    "spatial", RSE::SHADER_SPATIAL,
    [](HostContext &ctx) {
        auto &renames = ctx.defaults.renames;
        // Location 8 is reserved for the native authored view-position input.
        ctx.defaults.base_varying_index = 9;
        ctx.allow_varyings = true;
        ctx.actions.entry_point_stages["vertex"] = ShaderCompiler::STAGE_VERTEX;
        ctx.actions.entry_point_stages["fragment"] = ShaderCompiler::STAGE_FRAGMENT;
        ctx.actions.entry_point_stages["light"] = ShaderCompiler::STAGE_FRAGMENT;
        ctx.allow_material_samplers = true;
        ctx.allow_discard = true;
        ctx.defaults.default_filter = ShaderLanguage::FILTER_LINEAR_MIPMAP;
        ctx.defaults.default_repeat = ShaderLanguage::REPEAT_ENABLE;
        for (const char *builtin : {
            "ALBEDO", "EMISSION", "UV", "UV2", "VERTEX", "NORMAL", "POSITION",
            "DEPTH",
            "STREAMING_LOD",
            "POINT_SIZE", "POINT_COORD",
            "COLOR", "CUSTOM0", "CUSTOM1", "CUSTOM2", "CUSTOM3",
            "BONE_INDICES", "BONE_WEIGHTS",
            "INSTANCE_CUSTOM",
            "VIEW", "LIGHT", "LIGHT_COLOR", "ATTENUATION", "LIGHT_IS_DIRECTIONAL",
            "SPECULAR_AMOUNT", "ROUGHNESS", "METALLIC", "SPECULAR", "DIFFUSE_LIGHT", "SPECULAR_LIGHT",
            "LIGHT_VERTEX", "RIM", "RIM_TINT", "BACKLIGHT",
            "AO", "AO_LIGHT_AFFECT", "RADIANCE", "IRRADIANCE", "BENT_NORMAL_MAP", "FOG",
            "NORMAL_MAP", "NORMAL_MAP_DEPTH", "ANISOTROPY", "ANISOTROPY_FLOW", "CLEARCOAT", "CLEARCOAT_ROUGHNESS",
            "SSS_STRENGTH", "SSS_TRANSMITTANCE_COLOR", "SSS_TRANSMITTANCE_DEPTH", "SSS_TRANSMITTANCE_BOOST",
            "MODEL_MATRIX", "VIEW_MATRIX", "PROJECTION_MATRIX", "MODELVIEW_MATRIX", "MODEL_NORMAL_MATRIX",
            "MODELVIEW_NORMAL_MATRIX", "INV_VIEW_MATRIX", "INV_PROJECTION_MATRIX",
            "TIME", "VIEWPORT_SIZE", "FRAGCOORD", "SCREEN_UV",
            "IN_SHADOW_PASS",
            "CAMERA_POSITION_WORLD", "CAMERA_DIRECTION_WORLD", "NODE_POSITION_WORLD", "NODE_POSITION_VIEW",
            "MAIN_CAM_INV_VIEW_MATRIX", "CAMERA_VISIBLE_LAYERS",
        }) {
            renames[builtin] = "domiro_" + String(builtin).to_lower();
        }
        // Domiro's spatial profile uses Mobile's linear, reversed-Z mono contract.
        renames["OUTPUT_IS_SRGB"] = "false";
        renames["CLIP_SPACE_FAR"] = "0.0";
        renames["IS_MULTIVIEW"] = "false";
        renames["VIEW_INDEX"] = "0";
        renames["VIEW_MONO_LEFT"] = "0";
        renames["VIEW_RIGHT"] = "1";
        renames["EYE_OFFSET"] = "vec3(0.0)";
        renames["LIGHT_IS_AREA"] = "false";
#ifdef DOMIRO_SHADER_ALPHA_FRONT_FACING
        renames["ALPHA"] = "domiro_alpha";
        renames["FRONT_FACING"] = "domiro_front_facing";
#endif
        // Godot selects transparency for ALPHA reads as well as writes.
        ctx.track_usage("ALPHA", "writesAlpha");
        for (const char *name : {"PREMUL_ALPHA_FACTOR", "ALPHA_SCISSOR_THRESHOLD", "ALPHA_HASH_SCALE",
                                 "ALPHA_ANTIALIASING_EDGE", "ALPHA_TEXTURE_COORDINATE"}) {
            renames[name] = "domiro_" + String(name).to_lower();
        }
        ctx.track_usage("PREMUL_ALPHA_FACTOR", "premulAlphaFactor");
        ctx.track_usage("ALPHA_SCISSOR_THRESHOLD", "alphaScissor");
        ctx.track_usage("ALPHA_HASH_SCALE", "alphaHash");
        ctx.track_usage("ALPHA_ANTIALIASING_EDGE", "alphaEdge");
        ctx.track_usage("ALPHA_TEXTURE_COORDINATE", "alphaTextureCoordinate");
        ctx.track_usage("FRONT_FACING", "usesFrontFacing");
        ctx.track_usage("STREAMING_LOD", "streamingLod");
        ctx.track_write("VERTEX", "writesVertex");
        ctx.track_write("POSITION", "writesPosition");
        ctx.track_write("LIGHT_VERTEX", "writesLightVertex");
    },
    [](const ShaderLanguage::ShaderNode &shader, HostContext &ctx, std::string &error) {
        ctx.flags["unshaded"] = false;
        ctx.flags["ambientLightDisabled"] = false;
        ctx.flags["diffuseMode"] = 0;
        ctx.flags["specularMode"] = 0;
        ctx.flags["cullMode"] = std::string("back");
        ctx.flags["blendMode"] = std::string("blend_mix");
        ctx.flags["alphaAntialiasing"] = std::string("off");
        ctx.flags["depthDraw"] = std::string("depth_draw_opaque");
        ctx.flags["depthTest"] = std::string("depth_test_default");
        ctx.flags["usesVertex"] = shader.functions.has("vertex") &&
            !shader.functions["vertex"].function->body->statements.is_empty();
        ctx.flags["usesLight"] = shader.functions.has("light");
        ctx.flags["writesProjectionMatrix"] = false;
        ctx.flags["writesModelviewMatrix"] = false;
        ctx.flags["writesModelviewNormalMatrix"] = false;
        // Godot exposes these mutable built-ins only inside vertex(), not helpers.
        if (const auto *vertex = shader.functions.getptr("vertex")) {
            spatial_detail::BuiltinWrites{shader, ctx.flags}.scan(vertex->function->body);
        }
        if (const auto *fragment = shader.functions.getptr("fragment")) {
            spatial_detail::BuiltinWrites usage{shader, ctx.flags};
            usage.scan(fragment->function->body);
            if (usage.uses_depth) {
                if (!usage.writes_depth) {
                    error = "spatial DEPTH requires an authored write in fragment()";
                    return false;
                }
                ctx.flags["usesDepth"] = true;
                ctx.flags["writesDepth"] = true;
            }
        }
        for (const StringName &mode : shader.render_modes) {
            if (mode == "unshaded") ctx.flags["unshaded"] = true;
            else if (mode == "wireframe") ctx.flags["wireframe"] = true;
            else if (mode == "particle_trails") ctx.flags["particleTrails"] = true;
            else if (mode == "sss_mode_skin") ctx.flags["skinDiffusion"] = true;
            else if (mode == "ambient_light_disabled") ctx.flags["ambientLightDisabled"] = true;
            else if (mode == "vertex_lighting") ctx.flags["vertexLighting"] = true;
            else if (mode == "specular_occlusion_disabled") ctx.flags["specularOcclusionDisabled"] = true;
            else if (mode == "shadow_to_opacity") ctx.flags["shadowToOpacity"] = true;
            else if (mode == "fog_disabled") ctx.flags["fogDisabled"] = true;
            else if (mode == "diffuse_lambert") ctx.flags["diffuseMode"] = 0;
            else if (mode == "diffuse_burley") ctx.flags["diffuseMode"] = 1;
            else if (mode == "diffuse_lambert_wrap") ctx.flags["diffuseMode"] = 2;
            else if (mode == "diffuse_toon") ctx.flags["diffuseMode"] = 3;
            else if (mode == "specular_schlick_ggx") ctx.flags["specularMode"] = 0;
            else if (mode == "specular_disabled") ctx.flags["specularMode"] = 1;
            else if (mode == "specular_toon") ctx.flags["specularMode"] = 2;
            else if (mode == "blend_add" || mode == "blend_sub" || mode == "blend_mul" ||
                     mode == "blend_premul_alpha") ctx.flags["blendMode"] = utf8(String(mode));
            else if (mode == "alpha_to_coverage" || mode == "alpha_to_coverage_and_one")
                ctx.flags["alphaAntialiasing"] = utf8(String(mode));
            else if (mode == "depth_test_disabled") ctx.flags["depthTest"] = std::string("depth_test_disabled");
            else if (mode == "depth_test_inverted") ctx.flags["depthTest"] = std::string("depth_test_inverted");
            else if (mode == "depth_prepass_alpha") ctx.flags["depthPrepassAlpha"] = true;
            else if (mode == "cull_back" || mode == "cull_front" || mode == "cull_disabled") {
                ctx.flags["cullMode"] = utf8(String(mode).substr(5));
            } else if (mode != "blend_mix" && mode != "depth_draw_opaque" && mode != "depth_test_default") {
                error = "unsupported spatial render mode '" + utf8(String(mode)) + "'";
                return false;
            }
        }
        if (!shader.stencil_modes.is_empty() || shader.stencil_reference != -1) {
            const bool read = shader.stencil_modes.has("read");
            const bool write = shader.stencil_modes.has("write");
            const bool depth_fail = shader.stencil_modes.has("write_depth_fail");
            if (int(read) + int(write) + int(depth_fail) != 1) {
                error = "spatial stencil requires exactly one of read, write or write_depth_fail";
                return false;
            }
            if (shader.stencil_reference < 1 || shader.stencil_reference > 255) {
                error = "spatial stencil requires an explicit reference from 1 to 255";
                return false;
            }
            const int comparisons = shader.stencil_modes.size() - 1;
            if (read) {
                if (comparisons != 1 || (!shader.stencil_modes.has("compare_equal") &&
                                         !shader.stencil_modes.has("compare_not_equal"))) {
                    error = "spatial stencil read requires compare_equal or compare_not_equal";
                    return false;
                }
                ctx.flags["stencilCompare"] = std::string(shader.stencil_modes.has("compare_equal") ? "equal" : "not_equal");
            } else if (comparisons != 0 && (comparisons != 1 || !shader.stencil_modes.has("compare_always"))) {
                error = "spatial stencil write supports only compare_always or no comparison";
                return false;
            }
            ctx.flags["stencilOp"] = std::string(read ? "read" : depth_fail ? "write_depth_fail" : "write");
            ctx.flags["stencilRef"] = shader.stencil_reference;
        }
        return true;
    },
};
}
