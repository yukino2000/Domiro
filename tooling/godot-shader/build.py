# SPDX-License-Identifier: MIT
"""Build the private Godot shader tool using a pinned, local upstream checkout."""
import argparse
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

HERE = Path(__file__).resolve().parent
GODOT_REV = 'a98fd89c1d46bc47857fbf81b1c8a4a4ccd03e28'
RENDER = 'servers/rendering'
FORMAT = '#include "standalone.hpp"\n#define vformat ::domiro_standalone::format\n'


def replace(text, old, new, count=1):
    if text.count(old) != count:
        raise RuntimeError(f'Godot source no longer matches expected edit: {old!r}')
    return text.replace(old, new)


def splice(text, start, end, new):
    begin = text.index(start)
    finish = text.index(end, begin + len(start))
    return text[:begin] + new + text[finish:]


def shader_language(text):
    # Bind engine queries to the isolated offline context. Spatial ShaderTypes and
    # all parsing, type checking, constant evaluation and AST construction remain upstream.
    for include in ('core/config/engine.h', 'core/os/os.h', f'{RENDER}/renderer_compositor.h',
                    f'{RENDER}/rendering_server.h', f'{RENDER}/rendering_server_globals.h'):
        text = replace(text, f'#include "{include}"\n', '')
    text = replace(text, '#define HAS_WARNING', FORMAT + '\n#define HAS_WARNING')
    text = replace(text, 'RenderingServer::get_singleton()->is_low_end()', 'false', 4)
    text = replace(text, 'RendererCompositor::get_singleton()->is_xr_enabled()', 'false')
    # Offline author compilation always validates project-scoped global types.
    text = replace(text, ' && Engine::get_singleton()->is_editor_hint()', '')
    text = replace(text, 'OS::get_singleton()->get_current_rendering_method() != "forward_plus"', 'false')
    text = replace(text, '\tif (RSG::utilities) {\n\t\tmax_varyings = RSG::utilities->get_maximum_shader_varyings();\n\t}\n', '')
    # Editor inspector metadata is not used by the parser or AST reflection.
    return splice(text, 'Variant ShaderLanguage::constant_value_to_variant(',
                  'uint32_t ShaderLanguage::get_datatype_size(', '')


def shader_compiler(text):
    for include in (f'{RENDER}/rendering_server.h', f'{RENDER}/rendering_server_globals.h'):
        text = replace(text, f'#include "{include}"\n', '')
    text = replace(text, '#define SL ShaderLanguage', '''#define SL ShaderLanguage

void domiro_shader_parse_error(const String &message, int line, const String &path);
bool domiro_shader_validate(const SL::ShaderNode &shader);
String domiro_uniform_expression(const StringName &name);
String domiro_texture_expression(const StringName &name);
bool domiro_combined_sampler(const StringName &name);
SL::DataType domiro_global_uniform_type(const StringName &name);
void domiro_shader_varying(const StringName &name, const String &symbol, const SL::ShaderNode::Varying &varying, int location);
bool domiro_combined_sampler_argument(const SL::FunctionNode::Argument &arg);''')
    text = replace(text, '!RS::get_singleton()->is_low_end()', 'true', 4)
    text = replace(text, 'RS::get_singleton()->is_low_end()', 'false', 2)
    text = splice(text, 'ShaderLanguage::DataType ShaderCompiler::_get_global_shader_uniform_type(',
                  'Error ShaderCompiler::compile(', '''ShaderLanguage::DataType ShaderCompiler::_get_global_shader_uniform_type(const StringName &name) {
	return domiro_global_uniform_type(name);
}

''')
    text = splice(text, '\tif (err != OK) {\n\t\tVector<ShaderLanguage::FilePosition>', '\tr_gen_code.defines.clear();', '''	if (err != OK) {
		const auto positions = parser.get_include_positions();
		if (positions.size() > 1) {
			const auto &position = positions[positions.size() - 1];
			domiro_shader_parse_error(parser.get_error_text(), position.line, position.file);
		} else {
			domiro_shader_parse_error(parser.get_error_text(), parser.get_error_line(), p_path);
		}
		return err;
	}
	if (!domiro_shader_validate(*parser.get_shader())) {
		return ERR_UNAVAILABLE;
	}

''')
    # Both uniform reference paths (plain references and indexed access) use the
    # adapter's per-draw slot mapping rather than an engine-global buffer.
    for node in ('vnode', 'anode'):
        start = '\t\t\t\t\t\t//a scalar or vector\n\t\t\t\t\t\tif (u.scope == '
        if node == 'anode':
            begin = text.index('case SL::Node::NODE_TYPE_ARRAY: {')
            prefix, text = text[:begin], text[begin:]
        else:
            prefix = ''
        text = prefix + splice(text, start, '\n\t\t\t\t\t}\n', f'\t\t\t\t\t\tcode = domiro_uniform_expression({node}->name);')
    # Reflect the symbols and locations the upstream generator actually emits.
    text = replace(text, '\t\t\t\tindex += inc;',
                   '\t\t\t\tdomiro_shader_varying(varying_name, _mkid(varying_name), varying, index);\n\t\t\t\tindex += inc;')
    text = replace(text, '\t\t\t\t\tgcode += "\\t" + _prestr(E.second.precision)',
                   '\t\t\t\t\tdomiro_shader_varying(E.first, _mkid(E.first), E.second, -1);\n\t\t\t\t\tgcode += "\\t" + _prestr(E.second.precision)')
    # Host textures have real declarations in the wrapping pass, not Godot's
    # material descriptor sets. Keep upstream sampler lowering for separate
    # engine-style bindings (e.g. sky RADIANCE's octahedral adapter).
    text = replace(text, 'max_texture_uniforms++;', 'continue;')
    text = replace(text, '\t\t\t\t\t// Texture layouts are different for OpenGL GLSL and Vulkan GLSL',
                   '\t\t\t\t\tcontinue; // Domiro host declares its backed samplers.\n\t\t\t\t\t// Texture layouts are different for OpenGL GLSL and Vulkan GLSL')
    text = splice(text, '\t\t\t\t\t\tStringName name;\n\t\t\t\t\t\tif (u.hint == ShaderLanguage::ShaderNode::Uniform::HINT_SCREEN_TEXTURE)',
                  '\n\t\t\t\t\t} else {', '\t\t\t\t\t\tcode = domiro_texture_expression(vnode->name);')
    text = replace(text, 'code = _mkid(anode->name); //texture, use as is', 'code = domiro_texture_expression(anode->name);')
    text = replace(text, '_typestr(fnode->arguments[i].type) + " "',
                   '(domiro_combined_sampler_argument(fnode->arguments[i]) ? SL::get_datatype_name(fnode->arguments[i].type) : _typestr(fnode->arguments[i].type)) + " "')
    text = replace(text, '\t\t\t\t\t\t\tif (correct_texture_uniform && true) {', '''\t\t\t\t\t\t\tbool combined = false;
\t\t\t\t\t\t\tif (correct_texture_uniform) {
\t\t\t\t\t\t\t\tcombined = domiro_combined_sampler(texture_uniform);
\t\t\t\t\t\t\t\tif (combined && shader->uniforms.has(texture_uniform)) {
\t\t\t\t\t\t\t\t\tis_normal_roughness_texture = shader->uniforms[texture_uniform].hint == SL::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE;
\t\t\t\t\t\t\t\t}
\t\t\t\t\t\t\t\tif (function) {
\t\t\t\t\t\t\t\t\tfor (const SL::FunctionNode::Argument &arg : function->arguments) {
\t\t\t\t\t\t\t\t\t\tif (arg.name == texture_uniform) {
\t\t\t\t\t\t\t\t\t\t\tcombined = domiro_combined_sampler_argument(arg);
\t\t\t\t\t\t\t\t\t\t\tif (combined && arg.tex_argument_check) {
\t\t\t\t\t\t\t\t\t\t\t\tis_normal_roughness_texture = arg.tex_hint == SL::ShaderNode::Uniform::HINT_NORMAL_ROUGHNESS_TEXTURE;
\t\t\t\t\t\t\t\t\t\t\t}
\t\t\t\t\t\t\t\t\t\t\tbreak;
\t\t\t\t\t\t\t\t\t\t}
\t\t\t\t\t\t\t\t\t}
\t\t\t\t\t\t\t\t}
\t\t\t\t\t\t\t}
\t\t\t\t\t\t\tif (combined) {
\t\t\t\t\t\t\t\tcode += node_code;
\t\t\t\t\t\t\t} else if (correct_texture_uniform) {''')
    text = replace(text, '"normal_roughness_compatibility(" + code', '"domiro_normal_roughness_compatibility(" + code')
    return text


def condition_header(text):
    text = splice(text, '#include "core/object/ref_counted.h"', 'protected:', '''#include "core/string/ustring.h"
#include "shader_condition_value.hpp"

class Expression {
''')
    text = replace(text, '\tbool expression_dirty = false;\n\n\tbool _compile_expression();\n', '')
    text = replace(text, '\tstatic const char *token_name[TK_MAX];\n', '')
    text = replace(text, '\tvirtual Error _get_token(Token &r_token);', '\tvirtual Error _get_token(Token &r_token) = 0;')
    text = splice(text, '\tstruct InputNode : public ENode {', '\tstruct ConstantNode : public ENode {', '')
    text = splice(text, '\tstruct SelfNode : public ENode {', '\ttemplate <typename T>\n\tT *alloc_node()', '')
    text = replace(text, 'Variant value = Variant::NIL;', 'Variant value;')
    text = text[:text.index('\tVector<String> input_names;')] + '''\tShaderConditionValue _execute(const ENode *p_node) const;
\tint depth = 0;

public:
\tError parse(const String &p_expression);
\tShaderConditionValue execute() const { return _execute(root); }
\tString get_error_text() const;
\tvirtual ~Expression();
};
'''
    return text.replace('Variant', 'ShaderConditionValue')


def condition_parser(text):
    # Keep the upstream precedence tree. ShaderExpression's lexer cannot emit
    # Object, array, call or construction tokens; do not link those paths.
    head = text[:text.index('#include "expression.h"')]
    parser = text[text.index('Expression::ENode *Expression::_parse_expression()'):text.index('bool Expression::_compile_expression()')]
    parser = splice(parser, '\t\t\tcase TK_CURLY_BRACKET_OPEN:', '\t\t\tcase TK_PARENTHESIS_OPEN:', '')
    parser = splice(parser, '\t\t\tcase TK_IDENTIFIER:', '\t\t\tcase TK_CONSTANT:', '''\t\t\tcase TK_IDENTIFIER:
\t\t\t\t_set_error(\"Unknown identifier in shader preprocessor condition.\");
\t\t\t\treturn nullptr;
''')
    parser = splice(parser, '\t\t\tcase TK_BASIC_TYPE:', '\t\t\tcase TK_OP_SUB:', '')
    parser = splice(parser, '\t\t//before going to operators', '\t\t//push expression', '')
    parser = replace(parser, '\tVector<ExpressionNode> expression_nodes;', '''\tif (depth >= 64) {
\t\t_set_error(\"Shader preprocessor expression nesting limit exceeded.\");
\t\treturn nullptr;
\t}
\t++depth;
\tstruct DepthGuard {
\t\tint &depth;
\t\t~DepthGuard() { --depth; }
\t} guard{depth};
\tVector<ExpressionNode> expression_nodes;''')
    parse_api = text[text.index('Error Expression::parse('):text.index('Variant Expression::execute(')]
    parse_api = replace(parse_api, ', const Vector<String> &p_input_names', '')
    parse_api = replace(parse_api, '\tinput_names = p_input_names;\n', '')
    parse_api = replace(parse_api, '\texpression = p_expression;\n\troot = _parse_expression();', '''\tif (p_expression.length() > 1024) {
\t\t_set_error(\"Shader preprocessor condition size limit exceeded.\");
\t\treturn ERR_INVALID_PARAMETER;
\t}
\texpression = p_expression;
\troot = _parse_expression();
\tToken end{};
\tif (!error_set && (_get_token(end) != OK || end.type != TK_EOF)) {
\t\t_set_error(\"Unexpected token after shader preprocessor condition.\");
\t}''')
    evaluate = '''ShaderConditionValue Expression::_execute(const ENode *p_node) const {
\tif (!p_node) return {};
\tif (p_node->type == ENode::TYPE_CONSTANT) return static_cast<const ConstantNode *>(p_node)->value;
\tif (p_node->type != ENode::TYPE_OPERATOR) return {};
\tconst auto *op = static_cast<const OperatorNode *>(p_node);
\tconst auto a = _execute(op->nodes[0]);
\tif (a.get_type() == ShaderConditionValue::NIL) return {};
\tconst auto b = _execute(op->nodes[1]);
\tif (op->nodes[1] && b.get_type() == ShaderConditionValue::NIL) return {};
\treturn ShaderConditionValue::evaluate(op->op, a, b);
}

'''
    return (head + '#include "core/math/expression.h"\n\n' + parser.replace('Variant::', 'ShaderConditionValue::')
            + parse_api + evaluate + text[text.index('String Expression::get_error_text()'):text.index('void Expression::_bind_methods()')]
            + text[text.index('Expression::~Expression()'):])


def shader_condition(text):
    text = replace(text, 'r_token.value = id;', '')
    text = splice(text, '\t\t\t\t\tif (is_float) {\n\t\t\t\t\t\tr_token.value', '\n\t\t\t\t\treturn OK;', '''\t\t\t\t\tif (bin_beg) {
\t\t\t\t\t\tr_token.value = num.bin_to_int();
\t\t\t\t\t} else if (hex_beg) {
\t\t\t\t\t\tr_token.value = num.hex_to_int();
\t\t\t\t\t} else {
\t\t\t\t\t\tr_token.value = num.to_int();
\t\t\t\t\t}''')
    return text


def preprocessor_header(text):
    text = replace(text, '#include \"scene/resources/shader_include.h\"', '#include \"standalone.hpp\"')
    text = replace(text, '\tclass Tokenizer {', '\tclass Tokenizer {\n\t\tfriend class ShaderPreprocessor;')
    text = replace(text, 'set_error(vformat(', 'set_error(::domiro_standalone::format(', 2)
    text = replace(text, 'List<uint64_t> cyclic_include_hashes; // Holds code hash of includes.',
                   'RBSet<String> active_includes;\n\t\tIncludeResolver resolve = nullptr;\n\t\tvoid *resolver_context = nullptr;\n\t\tint64_t scan_budget = 64 * 1024 * 1024;')
    text = replace(text, '\t\tHashSet<Ref<ShaderInclude>> shader_includes;\n', '')
    text = replace(text, '\tstruct FilePosition {', '''\tusing IncludeResolver = Error (*)(void *, const String &, const String &, String &, String &);

\tstruct FilePosition {''')
    return replace(text, 'HashSet<Ref<ShaderInclude>> *r_includes = nullptr',
                   'IncludeResolver p_resolve, void *p_context, String &r_error, FilePosition &r_position')


def shader_preprocessor(text):
    text = replace(text, '#include "core/io/resource_loader.h"\n#include "core/os/os.h"\n', FORMAT)
    text = replace(text, 'Vector<String> names;\n\terror = expression.parse(body, names);', 'error = expression.parse(body);', 2)
    text = replace(text, 'Variant v = expression.execute(Array(), nullptr, false);', 'const auto v = expression.execute();', 2)
    text = replace(text, 'Variant::NIL', 'ShaderConditionValue::NIL', 2)
    text = splice(text, "\tp_tokenizer->advance('\"');", '\tif (state->includes.has(real_path)) {', '''\tp_tokenizer->skip_whitespace();
\tif (p_tokenizer->peek() != '\"') {
\t\tset_error(RTR(\"Expected quoted shader include path.\"), line);
\t\treturn;
\t}
\tp_tokenizer->next();
\tString reference;
\twhile (p_tokenizer->peek() && p_tokenizer->peek() != '\\n' && p_tokenizer->peek() != '"') {
\t\tif (reference.length() >= 1024) {
\t\t\tset_error(RTR(\"Invalid shader include path.\"), line);
\t\t\treturn;
\t\t}
\t\treference += p_tokenizer->next();
\t}
\tif (p_tokenizer->next() != '\"' || !p_tokenizer->consume_empty_line()) {
\t\tset_error(RTR(\"Invalid shader include path.\"), line);
\t\treturn;
\t}
\tif (state->include_depth >= 25) {
\t\tset_error(RTR("Shader max include depth exceeded."), line);
\t\treturn;
\t}
\tString real_path, included;
\tconst Error resolved = state->resolve(state->resolver_context, state->current_filename, reference, real_path, included);
\tif (resolved != OK) {
\t\tif (resolved == ERR_FILE_NOT_FOUND) set_error(RTR("Unresolved shader include."), line);
\t\telse if (resolved == ERR_OUT_OF_MEMORY) set_error(RTR("Shader include snapshot file limit exceeded."), line);
\t\telse set_error(RTR("Invalid shader include path."), line);
\t\treturn;
\t}
\tif (state->active_includes.has(real_path)) {
\t\tset_error(RTR(\"Cyclic shader include:\") + \" \" + real_path, line);
\t\treturn;
\t}
''')
    text = replace(text, '\tif (state->include_depth > 25) {\n\t\tset_error(RTR("Shader max include depth exceeded."), line);\n\t\treturn;\n\t}\n', '')
    text = replace(text, '\tprocessor.preprocess(state, included, result);', '''\tstate->active_includes.insert(real_path);
\tconst Error result_error = processor.preprocess(state, included, result);
\tstate->active_includes.erase(real_path);
\tif (result_error != OK) return;''')
    text = replace(text, '\t// Track code hashes to prevent cyclic include.\n\tuint64_t code_hash = p_code.hash64();\n\tstate->cyclic_include_hashes.push_back(code_hash);', '''\t// The output markers are a private ShaderLanguage lexer protocol.
\tif (stripped.contains_char('@')) {
\t\tset_error(RTR(\"Reserved shader include marker character.\"), 0);
\t\treturn FAILED;
\t}''')
    for tabs in (4, 3, 1):
        text = replace(text, '\n' + '\t' * tabs + 'state->cyclic_include_hashes.erase(code_hash); // Remove this hash.', '')
    text = splice(text, '\t\tconst String rendering_method = OS::', '\t\tinsert_builtin_define("RENDERER_COMPATIBILITY"',
                  '\t\tinsert_builtin_define("CURRENT_RENDERER", _MKSTR(1), rp_state); // RENDERER_MOBILE\n\n')
    text = splice(text, 'Error ShaderPreprocessor::preprocess(const String &p_code,', '#ifdef TOOLS_ENABLED\nError ShaderPreprocessor::preprocess_for_editor', '''Error ShaderPreprocessor::preprocess(const String &p_code, const String &p_filename, String &r_result,
\t\tIncludeResolver p_resolve, void *p_context, String &r_error, FilePosition &r_position) {
\tState pp_state;
\t_prepare_state(pp_state, p_filename, false);
\tpp_state.resolve = p_resolve;
\tpp_state.resolver_context = p_context;
\tpp_state.active_includes.insert(p_filename);
\tconst Error err = preprocess(&pp_state, p_code, r_result);
\tr_error = pp_state.error;
\tif (!pp_state.include_positions.is_empty()) r_position = pp_state.include_positions.back()->get();
\tclear_state();
\treturn err;
}

''')
    # Cap each preprocessed buffer, an expansion operand, and total macro scan
    # work across all nesting. The upstream 50-pass / 25-include caps still apply.
    text = replace(text, 'const char32_t CURSOR = 0xFFFF;', '''const char32_t CURSOR = 0xFFFF;
constexpr int OUTPUT_LIMIT = 1024 * 1024;
constexpr int MACRO_LIMIT = 256 * 1024;''')
    text = replace(text, '\t\t// Add autogenerated tokens if there are any.', '''\t\tif (output.size() >= OUTPUT_LIMIT) {
\t\t\tset_error(RTR(\"Shader preprocessing output limit exceeded.\"), p_tokenizer.get_line());
\t\t\treturn FAILED;
\t\t}
\t\t// Add autogenerated tokens if there are any.''')
    text = replace(text, '\t\t\tprocess_directive(&p_tokenizer);', '''\t\t\tconst auto before = output.size();
\t\t\tprocess_directive(&p_tokenizer);
\t\t\t// Included text was already expanded; never expand its marker lines.
\t\t\tif (output.size() != before) last_size = output.size();''')
    text = replace(text, '\tr_result = vector_to_string(output);', '''\tif (!state->error.is_empty()) return FAILED;
\tr_result = vector_to_string(output);''')
    text = replace(text, 'void ShaderPreprocessor::add_to_output(const String &p_str) {', '''void ShaderPreprocessor::add_to_output(const String &p_str) {
\tif (uint64_t(output.size()) + p_str.length() > OUTPUT_LIMIT) {
\t\tset_error(RTR(\"Shader preprocessing output limit exceeded.\"), 0);
\t\treturn;
\t}''')
    text = replace(text, '\t\t\tif (expand_macros_once(iterative, p_line, E, iterative)) {', '''\t\t\tif (iterative.length() > MACRO_LIMIT || !state->error.is_empty()) {
\t\t\t\tset_error(RTR(\"Shader macro expansion size limit exceeded.\"), p_line);
\t\t\t\treturn FAILED;
\t\t\t}
\t\t\tif (expand_macros_once(iterative, p_line, E, iterative)) {''')
    text = replace(text, '\t\twhile (index_end <= r_body.length()', '\t\twhile (index_end < r_body.length()')
    text = replace(text, '\t\t// Skip whitespace after ##.', '''\t\tstate->scan_budget -= r_body.length();
\t\tif (state->scan_budget < 0) {
\t\t\tset_error(RTR("Shader macro expansion work limit exceeded."), 0);
\t\t\treturn;
\t\t}
\t\t// Skip whitespace after ##.''')
    text = replace(text, '\t\t\t\t\tbody = body.substr(0, arg_index)', '''\t\t\t\t\tif (uint64_t(body.length()) + args[i].length() > MACRO_LIMIT) {
\t\t\t\t\t\tset_error(RTR(\"Shader macro argument expansion limit exceeded.\"), p_line_number);
\t\t\t\t\t\treturn false;
\t\t\t\t\t}
\t\t\t\t\tbody = body.substr(0, arg_index)''')
    text = replace(text, '\t// Looks for value in string', '''\tstate->scan_budget -= 1 + int64_t(p_string.length()) * (1 + p_value.length());
\tif (state->scan_budget < 0) {
\t\tset_error(RTR(\"Shader macro expansion work limit exceeded.\"), 0);
\t\treturn false;
\t}
\t// Looks for value in string''')
    return text


def ustring(text):
    # Only the core String operations used by the compiler are linked. Exclude
    # unrelated methods with engine-only dependencies even on MSVC's linker.
    for signature in (
        'String String::md5_text(', 'String String::sha1_text(', 'String String::sha256_text(',
        'Vector<uint8_t> String::md5_buffer(', 'Vector<uint8_t> String::sha1_buffer(',
        'Vector<uint8_t> String::sha256_buffer(', 'bool String::is_valid_ip_address(',
        'bool String::is_valid_html_color(', 'String String::format(const Variant &',
        'String String::sprintf(', 'Vector<uint8_t> String::to_multibyte_char_buffer(',
        'String RTRN(',
    ):
        begin = text.index(signature)
        end = text.index('\n}\n', begin) + len('\n}\n')
        text = text[:begin] + text[end:]
    text = replace(text, '#include <cstdio>', FORMAT + '\n#include <cstdio>')
    return splice(text, 'String RTR(const String &p_text, const String &p_context) {', '\n/**',
                  'String RTR(const String &p_text, const String &) {\n\treturn p_text;\n}\n')


def string_name(text):
    return splice(text, '\tint lost_strings = 0;', '\tTable::configured = false;', '''	for (uint32_t i = 0; i < Table::TABLE_LEN; i++) {
		while (Table::table[i]) {
			_Data *d = Table::table[i];
			Table::table[i] = d->next;
			Table::allocator.free(d);
		}
	}
''')


def stage(source, build):
    # Import upstream code generators without writing Python caches in the checkout.
    sys.dont_write_bytecode = True
    sys.path.insert(0, str(source))
    from core import core_builders
    from core.extension import make_interface_header
    from core.object import make_virtuals
    import methods

    class Value:
        def read(self):
            return methods.get_version_info(silent=True)

    generated = {
        'core/version_generated.gen.h': (core_builders.version_info_builder, [Value()]),
        'core/object/gdvirtual.gen.h': (make_virtuals.run, []),
        'core/extension/gdextension_interface.gen.h': (
            make_interface_header.run, [source / 'core/extension/gdextension_interface.json']),
    }
    for name, (builder, args) in generated.items():
        dest = build / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        builder([dest], args, {})
    (build / 'core/disabled_classes.gen.h').write_text('#pragma once\n', encoding='utf-8')
    # Select the upstream no-profiler branch.
    (build / 'core/profiling').mkdir()
    (build / 'core/profiling/profiling.gen.h').write_text('#pragma once\n', encoding='utf-8')

    # Inline ShaderLanguage errors must use the same no-Variant formatter.
    header = build / RENDER / 'shader_language.h'
    header.parent.mkdir(parents=True, exist_ok=True)
    code = (source / RENDER / 'shader_language.h').read_text(encoding='utf-8')
    code = replace(code, '#include "core/variant/variant.h"', '#include "core/variant/variant.h"\n#include "standalone.hpp"')
    code = replace(code, 'vformat(', '::domiro_standalone::format(', 4)
    header.write_text(code, encoding='utf-8')

    for name, adapt in (
        (f'{RENDER}/shader_preprocessor.h', preprocessor_header),
        (f'{RENDER}/shader_expression.h', lambda code: replace(code, '\tGDCLASS(ShaderExpression, Expression);\n', '')),
        ('core/math/expression.h', condition_header),
    ):
        dest = build / name
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(adapt((source / name).read_text(encoding='utf-8')), encoding='utf-8')

    changes = {
        f'{RENDER}/shader_compiler.cpp': (shader_compiler, 'shader_compiler.h'),
        f'{RENDER}/shader_language.cpp': (shader_language, 'shader_language.h'),
        f'{RENDER}/shader_preprocessor.cpp': (shader_preprocessor, 'shader_preprocessor.h'),
        f'{RENDER}/shader_expression.cpp': (shader_condition, 'shader_expression.h'),
        'core/math/expression.cpp': (condition_parser, None),
        'core/string/ustring.cpp': (ustring, 'ustring.h'),
        'core/string/string_name.cpp': (string_name, 'string_name.h'),
    }
    sources = []
    for name, (modify, own_header) in changes.items():
        original = (source / name).read_text(encoding='utf-8')
        # Staged sources live directly in the temporary directory.
        directory, _, filename = name.rpartition('/')
        code = modify(original)
        if own_header:
            code = replace(code, f'#include "{own_header}"', f'#include "{directory}/{own_header}"')
        dest = build / filename
        dest.write_text(code, encoding='utf-8')
        sources.append(str(dest))
    sources += [str(source / name) for name in (
        f'{RENDER}/shader_types.cpp', 'core/os/memory.cpp', 'core/string/char_range.cpp')]
    sources += [str(HERE / name) for name in ('adapter.cpp', 'standalone.cpp', 'preprocess_input.cpp')]
    return sources


def msvc_environment():
    if 'VCToolsInstallDir' in os.environ and shutil.which('cl.exe'):
        return os.environ.copy()
    vswhere = Path(os.environ.get('ProgramFiles(x86)', 'C:/Program Files (x86)')) / 'Microsoft Visual Studio/Installer/vswhere.exe'
    if not vswhere.is_file():
        raise RuntimeError('MSVC x64 is required (run from an x64 Native Tools prompt)')
    result = subprocess.check_output([vswhere, '-latest', '-products', '*', '-requires',
                                      'Microsoft.VisualStudio.Component.VC.Tools.x86.x64',
                                      '-property', 'installationPath'], text=True, encoding='utf-8-sig').strip()
    if not result:
        raise RuntimeError('vswhere found no installation containing the MSVC x64 tools')
    vcvars = Path(result) / 'VC/Auxiliary/Build/vcvars64.bat'
    comspec = os.environ.get('COMSPEC', 'cmd.exe')
    contents = subprocess.check_output(f'{comspec} /d /u /c call "{vcvars}" >nul && set')
    return dict(line.split('=', 1) for line in contents.decode('utf-16-le').splitlines()
                if '=' in line and not line.startswith('='))


def compile_tool(source, build, sources, alpha_front_facing):
    profile = ['DOMIRO_SHADER_ALPHA_FRONT_FACING'] if alpha_front_facing else []
    if sys.platform == 'win32':
        target = build / 'domiro-godot-shader.exe'
        env = msvc_environment()
        search_path = next(value for key, value in env.items() if key.upper() == 'PATH')
        compiler = shutil.which('cl.exe', path=search_path)
        if not compiler:
            raise RuntimeError('MSVC developer environment does not contain cl.exe')
        includes = [build, source, source / 'platform/windows', HERE]
        opts = ['/nologo', '/std:c++20', '/Zc:__cplusplus', '/utf-8', '/EHsc', '/O1', '/MT', '/Gy', '/Gw',
                '/MP', '/DNDEBUG', '/DWINDOWS_ENABLED', '/DNOMINMAX', '/DWIN32_LEAN_AND_MEAN']
        subprocess.run([compiler, *opts, *(f'/D{p}' for p in profile), *(f'/I{p}' for p in includes), *sources,
                        f'/Fe{target}', '/link', '/OPT:REF', '/OPT:ICF', '/INCREMENTAL:NO'], check=True, cwd=build, env=env)
    elif sys.platform == 'linux':
        target = build / 'domiro-godot-shader'
        includes = [build, source, source / 'platform/linuxbsd', HERE]
        opts = ['-std=c++20', '-O1', '-DNDEBUG', '-DLINUXBSD_ENABLED', '-DUNIX_ENABLED',
                '-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections', '-pthread']
        subprocess.run([os.environ.get('CXX', 'c++'), *opts, *(f'-D{p}' for p in profile),
                        *(f'-I{p}' for p in includes), *sources, '-o', target], check=True, cwd=build)
    else:
        raise RuntimeError('the private shader tool builds on Windows x64 and Linux')
    return target


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--godot', type=Path, default=HERE.parents[2] / 'godot', help='path to the pinned upstream checkout')
    parser.add_argument('--out', type=Path, required=True, help='output directory for the tool and required licenses')
    parser.add_argument('--alpha-front-facing', action='store_true', help='require a renderer with ALPHA and FRONT_FACING backing')
    args = parser.parse_args()
    source = args.godot.resolve()
    out = args.out.resolve()
    if out == source or source in out.parents:
        raise RuntimeError('output must not write into the upstream checkout')
    rev = subprocess.check_output(['git', '-C', source, 'rev-parse', 'HEAD'], text=True).strip()
    if rev != GODOT_REV:
        raise RuntimeError(f'expected Godot 4.8 RC revision {GODOT_REV}, found {rev}')
    with tempfile.TemporaryDirectory(prefix='domiro-godot-shader-') as temp:
        build = Path(temp)
        target = compile_tool(source, build, stage(source, build), args.alpha_front_facing)
        out.mkdir(parents=True, exist_ok=True)
        shutil.copy2(target, out / target.name)
        for name, dest in (
            ('LICENSE.txt', 'Godot-LICENSE.txt'),
            ('thirdparty/grisu2/LICENSE', 'Godot-Grisu2-LICENSE.txt'),
            ('thirdparty/spirv-cross/LICENSES/Apache-2.0.txt', 'Godot-Apache-2.0-LICENSE.txt'),
            ('thirdparty/icu4c/LICENSE', 'Godot-Unicode-LICENSE.txt'),
        ):
            shutil.copy2(source / name, out / dest)
        print(out / target.name)


if __name__ == '__main__':
    main()
