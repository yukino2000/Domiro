# SPDX-License-Identifier: MIT
"""Exercise the actual private Godot compiler without a renderer or editor."""
import argparse
import json
from pathlib import Path
import struct
import subprocess
import tempfile


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('tool', type=Path)
    parser.add_argument('--alpha-front-facing', action='store_true')
    args = parser.parse_args()
    tool = args.tool.resolve(strict=True)
    with tempfile.TemporaryDirectory(prefix='domiro-godot-shader-smoke-') as temp:
        root = Path(temp)

        def compile_ext(body, extension='gdshader', schema=None, snapshot=None, virtual='res://test/main.gdshader'):
            path = root / ('编译测试.' + extension)
            path.write_bytes(body if isinstance(body, bytes) else body.encode('utf-8'))
            argv = [tool, path]
            if schema is not None:
                schemas = root / 'globals.txt'
                schemas.write_bytes(schema.encode('ascii'))
                argv += ['--globals', schemas]
            if snapshot is not None:
                bundle = root / 'includes.bin'
                if not isinstance(snapshot, bytes):
                    records = bytearray()
                    for key, text in snapshot:
                        key = key.encode('utf-8') if isinstance(key, str) else key
                        text = text.encode('utf-8') if isinstance(text, str) else text
                        records += struct.pack('<II', len(key), len(text)) + key + text
                    snapshot = records
                bundle.write_bytes(snapshot)
                argv += ['--source-path', virtual, '--include-snapshot', bundle]
            return subprocess.run(argv, capture_output=True, timeout=10)

        def success(result):
            assert result.returncode == 0 and not result.stderr, result
            return json.loads(result.stdout)

        def failure(source, text, **options):
            result = compile_ext(source, **options)
            assert result.returncode == 1 and not result.stdout, result
            assert text.encode('utf-8') in result.stderr, result.stderr.decode('utf-8')

        spatial = 'shader_type spatial;\nrender_mode unshaded;\n'
        sample = spatial + '''uniform vec3 tint = vec3(0, 0, 1);
instance uniform float level = 1.0;
void fragment() { ALBEDO = tint * level; }
'''
        gdshader = compile_ext(sample)
        shader = compile_ext(sample, 'shader')
        output = success(gdshader)
        assert output['mode'] == 'spatial' and output['flags']['unshaded']
        assert output['varyings'] == []
        assert gdshader.stdout == shader.stdout == compile_ext(sample).stdout
        assert output['uniformSize'] == 256
        assert output['uniforms'] == [
            dict(name='tint', type='vec3', scope='material', offset=0, value=[0, 0, 1]),
            dict(name='level', type='float', scope='instance', offset=16, value=[1]),
        ], output
        assert 'domiro_albedo' in output['stages']['fragment']
        assert '(domiro_float_uniform(0).xyz)' in output['stages']['fragment']
        assert '(domiro_float_uniform(1).x)' in output['stages']['fragment']
        assert not output['stages']['vertex'] and not output['stages']['light']
        print(gdshader.stdout.decode('utf-8').strip())

        enum_shader = spatial + '''uniform int mode : hint_enum("Idle", "Active") = 1;
void fragment() { ALBEDO = mode == 1 ? vec3(0, 1, 0) : vec3(1, 0, 0); }'''
        plain_shader = enum_shader.replace(' : hint_enum("Idle", "Active")', '')
        for ext in ('shader', 'gdshader'):
            assert success(compile_ext(enum_shader, ext)) == success(compile_ext(plain_shader, ext))
        failure(enum_shader.replace('int mode', 'float mode'), 'Enum hint')

        helpers = success(compile_ext('''shader_type spatial;
render_mode unshaded, cull_front;
instance uniform vec2 motion = vec2(1.5, -2.0);
uniform vec4 glow;
const vec3 BASE = vec3(0.4, 0.5, 0.6);
vec3 adjust(vec2 uv) { if (motion.x < 0.0) { return BASE; } return BASE + vec3(uv, motion[1]); }
void fragment() { ALBEDO = adjust(UV2); EMISSION = glow.rgb; }
'''))
        assert helpers['flags']['cullMode'] == 'front'
        assert helpers['uniforms'] == [
            dict(name='motion', type='vec2', scope='instance', offset=0, value=[1.5, -2]),
            dict(name='glow', type='vec4', scope='material', offset=16, value=[0, 0, 0, 0]),
        ], helpers
        assert 'm_adjust' in helpers['globals']['fragment'] and 'm_BASE' in helpers['globals']['fragment']
        assert '(domiro_float_uniform(0).xy)[1]' in helpers['globals']['fragment'], helpers
        assert 'domiro_uv2' in helpers['stages']['fragment']
        assert 'return' in helpers['globals']['fragment']
        assert 'domiro_emission' in helpers['stages']['fragment']
        empty = success(compile_ext(spatial + 'void vertex() {} void fragment() {}'))
        assert empty['uniformSize'] == 0 and empty['uniforms'] == []
        failure('shader_type not_a_mode; void fragment() {}', 'unsupported shader_type')
        failure(spatial + 'void fragment() { ALBEDO = vec2(1.0); }', ':3:')
        global_shader = spatial + 'global uniform float time_of_day; void fragment() { ALBEDO = vec3(time_of_day); }'
        failure(global_shader, "Global uniform 'time_of_day' does not exist")
        failure(global_shader, "must be of type 'vec2'", schema='time_of_day vec2\n')
        failure(global_shader, 'invalid or duplicate --globals schema', schema='time_of_day float\ntime_of_day float\n')
        failure(global_shader.replace('time_of_day;', 'time_of_day = 2.0;'),
                'cannot declare a shader default', schema='time_of_day float\n')
        globals_output = success(compile_ext(global_shader, schema='time_of_day float\n'))
        assert globals_output['uniforms'] == [dict(name='time_of_day', scope='global', type='float', offset=0, value=[])]
        assert 'domiro_float_uniform(0).x' in globals_output['stages']['fragment']

        discrete_source = spatial + '''uniform bool painted = true;
uniform int exact_count = 16777217;
instance uniform bool enabled;
instance uniform int low = -2147483648;
uniform int zero;
global uniform bool project_enabled;
global uniform int project_count;
void vertex() { if (enabled) { VERTEX.x += float(low); } }
void fragment() {
    ALBEDO = vec3(painted && project_enabled && exact_count != project_count && zero == 0 ? 1.0 : 0.0);
}
'''
        discrete_schema = 'project_enabled bool\nproject_count int\n'
        discrete_raw = compile_ext(discrete_source, schema=discrete_schema)
        discrete = success(discrete_raw)
        assert discrete_raw.stdout == compile_ext(discrete_source, 'shader', schema=discrete_schema).stdout
        assert discrete['uniformSize'] == 256 and discrete['uniformDeclarations'] == 'uvec4 values[16];\n'
        assert discrete['uniforms'] == [
            dict(name='painted', type='bool', scope='material', offset=0, value=[True]),
            dict(name='exact_count', type='int', scope='material', offset=16, value=[16777217]),
            dict(name='enabled', type='bool', scope='instance', offset=32, value=[False]),
            dict(name='low', type='int', scope='instance', offset=48, value=[-2147483648]),
            dict(name='zero', type='int', scope='material', offset=64, value=[0]),
            dict(name='project_enabled', type='bool', scope='global', offset=80, value=[]),
            dict(name='project_count', type='int', scope='global', offset=96, value=[]),
        ], discrete
        assert discrete['uniforms'][0]['value'][0] is True and discrete['uniforms'][2]['value'][0] is False
        assert type(discrete['uniforms'][4]['value'][0]) is int
        for expr in ('domiro_bool_uniform(2)', 'domiro_int_uniform(3)'):
            assert expr in discrete['stages']['vertex'], discrete
        for expr in ('domiro_bool_uniform(0)', 'domiro_int_uniform(1)', 'domiro_int_uniform(4)',
                     'domiro_bool_uniform(5)', 'domiro_int_uniform(6)'):
            assert expr in discrete['stages']['fragment'], discrete
        failure(discrete_source, "Global uniform 'project_enabled' does not exist")
        failure(discrete_source, "must be of type 'int'", schema='project_enabled int\nproject_count int\n')
        failure(discrete_source.replace('int project_count;', 'int project_count = 1;'),
                'cannot declare a shader default', schema=discrete_schema)
        vector_source = spatial + '''uniform bvec2 mask = bvec2(true, false);
instance uniform ivec3 codes = ivec3(16777217, -2147483648, 2147483647);
uniform bvec4 missing;
global uniform ivec4 shared_codes;
void fragment() {
    ALBEDO = vec3(mask.x && !mask.y && !missing.z && codes.z == shared_codes.w ? 1.0 : 0.0);
}
'''
        vector_schema = 'shared_codes ivec4\n'
        vectors = success(compile_ext(vector_source, schema=vector_schema))
        assert vectors == success(compile_ext(vector_source, 'shader', schema=vector_schema))
        assert vectors['uniforms'] == [
            dict(name='mask', type='bvec2', scope='material', offset=0, value=[True, False]),
            dict(name='codes', type='ivec3', scope='instance', offset=16, value=[16777217, -2147483648, 2147483647]),
            dict(name='missing', type='bvec4', scope='material', offset=32, value=[False] * 4),
            dict(name='shared_codes', type='ivec4', scope='global', offset=48, value=[]),
        ], vectors
        failure(vector_source, "Global uniform 'shared_codes' must be of type", schema='shared_codes ivec3\n')
        unsigned_source = spatial + '''uniform uint edge = 0xffffffffu;
uniform uvec2 zero;
instance uniform uvec3 codes = uvec3(0x80000000u, 16777217u, 0xffffffffu);
global uniform uvec4 shared_codes;
void fragment() {
    ALBEDO = vec3(edge == shared_codes.w && codes.x > zero.y ? 1.0 : 0.0);
}
'''
        unsigned_schema = 'shared_codes uvec4\n'
        reflected = success(compile_ext(unsigned_source, schema=unsigned_schema))
        assert reflected == success(compile_ext(unsigned_source, 'shader', schema=unsigned_schema))
        assert reflected['uniforms'] == [
            dict(name='edge', type='uint', scope='material', offset=0, value=[0xffffffff]),
            dict(name='zero', type='uvec2', scope='material', offset=16, value=[0,0]),
            dict(name='codes', type='uvec3', scope='instance', offset=32, value=[0x80000000,16777217,0xffffffff]),
            dict(name='shared_codes', type='uvec4', scope='global', offset=48, value=[]),
        ], reflected
        failure(unsigned_source, "Global uniform 'shared_codes' must be of type", schema='shared_codes ivec4\n')
        matrix_source = spatial + '''uniform mat2 skew = mat2(vec2(1.0, -0.25), vec2(0.75, 2.0));
uniform mat3 basis;
global uniform mat4 warp;
uniform float tail = 0.5;
void fragment(){ ALBEDO = vec3(skew[0][1], basis[1][0], warp[2][0]+tail); }
'''
        matrix_schema = 'warp mat4\n'
        reflected = success(compile_ext(matrix_source, schema=matrix_schema))
        assert reflected == success(compile_ext(matrix_source, 'shader', schema=matrix_schema))
        assert reflected['uniforms'] == [
            dict(name='skew', type='mat2', scope='material', offset=0, value=[1,-0.25,0.75,2]),
            dict(name='basis', type='mat3', scope='material', offset=32, value=[1,0,0,0,1,0,0,0,1]),
            dict(name='warp', type='mat4', scope='global', offset=80, value=[]),
            dict(name='tail', type='float', scope='material', offset=144, value=[.5]),
        ], reflected
        failure(spatial + 'instance uniform mat3 m; void fragment() {}', 'not supported for matrix types')
        failure(spatial + ''.join(f'uniform mat4 m{i};\n' for i in range(5))+'void fragment() {}','16 non-texture uniform slots')
        for unsupported in ('mat3 basis[2];', 'bool switches[2];', 'ivec3 indices[2];', 'uvec4 words[2];'):
            failure(spatial + 'uniform ' + unsupported + ' void fragment() {}', 'non-array')
        samplers_source = spatial + '''uniform sampler2D albedo_map : source_color, filter_nearest, repeat_disable;
uniform sampler2D packed_data;
vec4 read_map(sampler2D tex, vec2 uv) { return texture(tex, uv); }
void fragment() { ALBEDO = read_map(albedo_map, UV).rgb + texture(packed_data, UV2).rgb; }
'''
        samplers = success(compile_ext(samplers_source))
        assert samplers == success(compile_ext(samplers_source, 'shader'))
        assert samplers['textures'] == [
            dict(name='albedo_map', type='sampler2D', hint='source_color', alias='godotSampler0',
                 filter='filter_nearest', repeat='repeat_disable'),
            dict(name='packed_data', type='sampler2D', hint='', alias='godotSampler1',
                 filter='filter_linear_mipmap', repeat='repeat_enable'),
        ]
        assert 'm_read_map(godotSampler0' in samplers['stages']['fragment']
        assert 'godotSampler1' in samplers['stages']['fragment']
        failure(samplers_source + 'void vertex() { VERTEX.x += read_map(albedo_map, UV).r; }',
                'not vertex()')
        normal = success(compile_ext(spatial + '''uniform sampler2D tex : hint_normal;
void fragment() { NORMAL_MAP = texture(tex, UV).rgb; NORMAL_MAP_DEPTH = 0.7;
                  ANISOTROPY = 0.5; ANISOTROPY_FLOW = vec2(0.0,1.0);
                  CLEARCOAT = 0.6; CLEARCOAT_ROUGHNESS = 0.3; }'''))
        assert normal['textures'][0]['hint'] == 'hint_normal'
        depth = success(compile_ext(spatial + '''uniform sampler2D opaque_depth : hint_depth_texture;
void fragment() { vec4 p = INV_PROJECTION_MATRIX * vec4(0.0, 0.0, texture(opaque_depth, SCREEN_UV).r, 1.0);
                  ALBEDO = vec3(-p.z / p.w); }'''))
        assert depth['textures'][0]['hint'] == 'hint_depth_texture'
        failure(spatial + 'uniform sampler2D tex : hint_depth_texture, filter_linear; void fragment() {}',
                'requires filter_nearest')
        badge = 'shader_type spatial; render_mode unshaded, depth_test_disabled; void fragment() { ALBEDO = vec3(0.0, 1.0, 0.0); }'
        badge_result = success(compile_ext(badge))
        assert badge_result == success(compile_ext(badge, 'shader'))
        assert badge_result['flags']['depthTest'] == 'depth_test_disabled' and not badge_result['flags']['writesAlpha']
        inverted = badge.replace('depth_test_disabled', 'depth_test_inverted')
        assert success(compile_ext(inverted))['flags']['depthTest'] == 'depth_test_inverted'
        prepass = badge.replace('depth_test_disabled', 'depth_prepass_alpha')
        assert success(compile_ext(prepass))['flags']['depthPrepassAlpha'] is True
        for source in (inverted,prepass):
            assert success(compile_ext(source)) == success(compile_ext(source,'shader'))
        failure(badge.replace('depth_test_disabled', 'depth_draw_never'), "unsupported spatial render mode")
        normals = spatial + '''uniform sampler2D surface_data : hint_normal_roughness_texture;
vec4 lookup(sampler2D image, vec2 uv) { return texture(image, uv); }
void fragment() { ALBEDO = lookup(surface_data, SCREEN_UV).rgb + texelFetch(surface_data, ivec2(0), 0).aaa; }'''
        a = success(compile_ext(normals))
        assert a == success(compile_ext(normals, 'shader'))
        assert a['textures'][0]['hint'] == 'hint_normal_roughness_texture'
        assert 'domiro_normal_roughness_compatibility(texture(' in a['globals']['fragment']
        assert 'domiro_normal_roughness_compatibility(texelFetch(' in a['stages']['fragment']
        failure(spatial + 'uniform sampler2D tex : hint_normal_roughness_texture, filter_linear; void fragment() {}',
                'requires filter_nearest')
        failure(spatial + 'uniform sampler2D tex : filter_linear_mipmap_anisotropic; void fragment() {}',
                'unsupported spatial sampler filter')
        failure(spatial + 'uniform sampler2D tex[2]; void fragment() {}', 'non-array material sampler')
        failure(spatial + ''.join(f'uniform sampler2D tex{i};\n' for i in range(5)) + 'void fragment() {}',
                'at most four spatial material samplers')
        lit = success(compile_ext('''shader_type spatial;
render_mode ambient_light_disabled, diffuse_burley, specular_disabled;
uniform float wobble = 0.125;
float lambert(vec3 n, vec3 l) { return max(dot(n, l), 0.0); }
void vertex() { VERTEX.y += wobble; POSITION = PROJECTION_MATRIX * MODELVIEW_MATRIX * vec4(VERTEX, 1.0); }
void fragment() { ALBEDO = vec3(0.5); METALLIC = 0.1; ROUGHNESS = 0.9; }
void light() {
    DIFFUSE_LIGHT += ALBEDO * LIGHT_COLOR * ATTENUATION * lambert(NORMAL, LIGHT) / PI;
    SPECULAR_LIGHT += vec3(SPECULAR_AMOUNT * max(dot(NORMAL, VIEW), 0.0) * ROUGHNESS * METALLIC);
}
'''))
        lflags = lit['flags']
        assert not lflags['unshaded'] and lflags['usesVertex'] and lflags['usesLight']
        assert lflags['writesVertex'] and lflags['writesPosition'] and lflags['ambientLightDisabled']
        assert (lflags['diffuseMode'], lflags['specularMode']) == (1, 1)
        assert 'domiro_vertex.y' in lit['stages']['vertex'] and 'domiro_position' in lit['stages']['vertex']
        assert 'domiro_albedo' in lit['stages']['fragment']
        assert 'domiro_diffuse_light' in lit['stages']['light'] and 'm_lambert' in lit['globals']['fragment']

        bindings_source = '''shader_type spatial;
void vertex() {
    vec3 positions = CAMERA_POSITION_WORLD + CAMERA_DIRECTION_WORLD + NODE_POSITION_WORLD + NODE_POSITION_VIEW;
    VERTEX += positions + MAIN_CAM_INV_VIEW_MATRIX[3].xyz + vec3(VIEWPORT_SIZE, TIME);
    VERTEX += EYE_OFFSET + vec3(float(VIEW_INDEX), float(VIEW_MONO_LEFT), float(VIEW_RIGHT));
}
void fragment() {
    bool mono_linear = !IS_MULTIVIEW && !OUTPUT_IS_SRGB;
    ALBEDO = vec3(SCREEN_UV, CLIP_SPACE_FAR) + FRAGCOORD.xyz + vec3(VIEWPORT_SIZE, TIME);
    if (mono_linear) { ALBEDO += CAMERA_POSITION_WORLD + NODE_POSITION_VIEW; }
    ALBEDO += MODEL_MATRIX[3].xyz + MODEL_NORMAL_MATRIX[0];
}
void light() {
    bool area = LIGHT_IS_AREA;
    if (!area) { DIFFUSE_LIGHT += vec3(SCREEN_UV, TIME) + FRAGCOORD.xyz + MODEL_MATRIX[3].xyz; }
}
'''
        bindings = compile_ext(bindings_source)
        reflected_bindings = success(bindings)
        assert bindings.stdout == compile_ext(bindings_source, 'shader').stdout
        stages = reflected_bindings['stages']
        for stage, names in (
            ('vertex', ('time', 'viewport_size', 'camera_position_world', 'camera_direction_world',
                        'node_position_world', 'node_position_view', 'main_cam_inv_view_matrix')),
            ('fragment', ('time', 'viewport_size', 'screen_uv', 'fragcoord', 'camera_position_world',
                          'node_position_view', 'model_matrix', 'model_normal_matrix')),
            ('light', ('time', 'screen_uv', 'fragcoord', 'model_matrix')),
        ):
            assert all(f'domiro_{name}' in stages[stage] for name in names), stages[stage]
        compact = {stage: ''.join(body.split()) for stage, body in stages.items()}
        assert 'vec3(0.0)+vec3(float(0),float(0),float(1))' in compact['vertex'], stages['vertex']
        assert '!false&&!false' in compact['fragment'] and 'vec3(domiro_screen_uv,0.0)' in compact['fragment']
        assert 'm_area=false;' in compact['light'], stages['light']
        assert all(reflected_bindings['flags'][name] is True
                   for name in ('usesTime', 'usesVertexTime', 'usesFragmentTime'))

        matrix_write_flags = ('writesProjectionMatrix', 'writesModelviewMatrix', 'writesModelviewNormalMatrix')
        for vertex, expected in (
            ('void vertex(){ VERTEX[int(MODELVIEW_MATRIX[0][0])] += PROJECTION_MATRIX[0][0]'
             ' + MODELVIEW_NORMAL_MATRIX[0][0]; }', (False, False, False)),
            ('void vertex(){ PROJECTION_MATRIX[0][0] *= 2.0; }', (True, False, False)),
            ('void vertex(){ ++MODELVIEW_MATRIX[0][0]; }', (False, True, False)),
            ('void vertex(){ MODELVIEW_NORMAL_MATRIX[0][0]--; }', (False, False, True)),
            ('void edit(float x) {} void edit(inout mat4 x) { x *= 2.0; }'
             ' void vertex(){ edit(MODELVIEW_MATRIX); }', (False, True, False)),
            ('void change(out float x) { x = 2.0; }'
             ' void vertex(){ if (VERTEX.x > 0.0) { change(PROJECTION_MATRIX[0].x); } }', (True, False, False)),
            ('void change(inout float x) { x += 2.0; }'
             ' void vertex(){ change(MODELVIEW_NORMAL_MATRIX[0].x); }', (False, False, True)),
        ):
            flags = success(compile_ext(spatial + vertex + ' void fragment() {}'))['flags']
            assert tuple(flags[k] for k in matrix_write_flags) == expected, (vertex, flags)
        assert 'domiro_camera_visible_layers' in success(compile_ext(spatial +
            'void fragment() { ALBEDO = vec3(float(CAMERA_VISIBLE_LAYERS & 1u)); }'))['stages']['fragment']
        shadow_source = '''shader_type spatial;
bool in_shadow() { return IN_SHADOW_PASS; }
void vertex() { if (in_shadow()) { VERTEX.x += 1.0; } }
void fragment() { ALBEDO = vec3(float(IN_SHADOW_PASS)); }
void light() { DIFFUSE_LIGHT += vec3(float(IN_SHADOW_PASS)); }
'''
        shadow = compile_ext(shadow_source)
        shadow_rows = success(shadow)
        assert shadow.stdout == compile_ext(shadow_source, 'shader').stdout
        assert 'domiro_in_shadow_pass' in shadow_rows['globals']['vertex']
        assert 'domiro_in_shadow_pass' in shadow_rows['stages']['fragment']
        assert 'domiro_in_shadow_pass' in shadow_rows['stages']['light']
        failure(spatial + 'void fragment() { IN_SHADOW_PASS = false; }', 'Constants cannot be modified')
        failure('shader_type canvas_item; void fragment() { COLOR = vec4(float(IN_SHADOW_PASS)); }', 'IN_SHADOW_PASS')
        failure(spatial + 'void fragment() { ALBEDO = vec3(EXPOSURE); }', "unsupported spatial built-in 'EXPOSURE'")
        failure(spatial + 'void vertex() { VERTEX = FRAGCOORD.xyz; } void fragment() {}', 'FRAGCOORD')
        failure(spatial + 'void fragment() { ALBEDO = MAIN_CAM_INV_VIEW_MATRIX[3].xyz; }', 'MAIN_CAM_INV_VIEW_MATRIX')
        failure(spatial + 'void fragment() { ALBEDO = vec3(float(LIGHT_IS_AREA)); }', 'LIGHT_IS_AREA')
        viewport_write = compile_ext(spatial + 'void fragment() { VIEWPORT_SIZE = vec2(1.0); }')
        assert viewport_write.returncode == 1 and not viewport_write.stdout, viewport_write
        wireframe = success(compile_ext(
            'shader_type spatial; render_mode wireframe, cull_front; void fragment() { ALBEDO = vec3(1.0); }'))
        assert wireframe['flags']['wireframe'] is True and wireframe['flags']['cullMode'] == 'front', wireframe

        varying_source = '''shader_type spatial;
varying smooth vec2 z__coord;
varying flat uvec2 words;
varying flat int band;
varying ivec2 lighting_ids;
varying flat float light_scale;
void vertex() {
    z__coord = UV;
    words = uvec2(1u, 2u);
    band = 3;
}
void fragment() {
    lighting_ids = ivec2(int(words.x), band);
    light_scale = z__coord.x;
    ALBEDO = vec3(z__coord, 1.0);
}
void light() { DIFFUSE_LIGHT += vec3(float(lighting_ids.x) + light_scale); }
'''
        reflected_varying = compile_ext(varying_source)
        varying = success(reflected_varying)
        assert reflected_varying.stdout == compile_ext(varying_source, 'shader').stdout
        assert varying['varyings'] == [
            dict(name='band', symbol='m_band', type='int', interpolation='flat', storage='vertex', location=9),
            dict(name='words', symbol='m_words', type='uvec2', interpolation='flat', storage='vertex', location=10),
            dict(name='z__coord', symbol='m_z_dus_coord', type='vec2', interpolation='smooth', storage='vertex', location=11),
            dict(name='light_scale', symbol='m_light_scale', type='float', interpolation='flat', storage='light', location=-1),
            dict(name='lighting_ids', symbol='m_lighting_ids', type='ivec2', interpolation='smooth', storage='light', location=-1),
        ], varying
        assert 'layout(location=9) flat out int m_band;' in varying['globals']['vertex']
        assert 'layout(location=10) flat in uvec2 m_words;' in varying['globals']['fragment']
        assert '} frag_to_light;' in varying['globals']['fragment']
        assert 'frag_to_light.m_lighting_ids' in varying['stages']['fragment']
        assert 'frag_to_light.m_light_scale' in varying['stages']['light']

        def varying_limits(smooth, flat, light):
            declarations, vertex, fragment = [], [], []
            for prefix, count, qualifier, writes in (
                ('sv', smooth, '', vertex), ('fv', flat, 'flat ', vertex), ('lv', light, '', fragment),
            ):
                declarations.extend(f'varying {qualifier}float {prefix}{i};' for i in range(count))
                writes.extend(f'{prefix}{i} = 1.0;' for i in range(count))
            return ('shader_type spatial;\n' + '\n'.join(declarations) +
                    '\nvoid vertex() {' + ''.join(vertex) + '}\nvoid fragment() {' + ''.join(fragment) +
                    '}\nvoid light() { DIFFUSE_LIGHT += vec3(lv0); }\n')

        capped = success(compile_ext(varying_limits(4, 3, 8)))['varyings']
        assert [row['location'] for row in capped] == list(range(9, 16)) + [-1] * 8
        failure(varying_limits(5, 0, 1), 'at most 4 smooth')
        failure(varying_limits(0, 5, 1), 'at most 4 flat')
        failure(varying_limits(4, 4, 1), 'at most 7 spatial vertex')
        failure(varying_limits(0, 0, 9), 'at most 8 spatial fragment-to-light')
        failure(spatial + 'varying float unwritten; void fragment() {}', 'expected an assignment')
        failure(spatial + 'varying float no_light; void fragment() { no_light = 1.0; }', 'requires light()')
        failure(spatial + 'varying uint smooth_word; void vertex() { smooth_word = 1u; } void fragment() {}',
                'interpolation qualifier')
        for declaration in ('bool rejected', 'mat2 rejected', 'float rejected[2]'):
            failure(spatial + f'varying {declaration}; void fragment() {{}}', 'non-array float, int or uint')
        failure('shader_type canvas_item; varying float blocked; void vertex() { blocked = 1.0; } '
                'void fragment() { COLOR = vec4(blocked); }', 'varying')

        alpha_write = spatial + 'void fragment() { ALPHA = 0.5; }'
        facing = spatial + 'void fragment() { ALBEDO = vec3(FRONT_FACING ? 1.0 : 0.0); }'
        if args.alpha_front_facing:
            output = success(compile_ext(alpha_write))
            assert output['flags']['writesAlpha'] and not output['flags']['usesFrontFacing']
            assert 'domiro_alpha=' in output['stages']['fragment']
            alpha_read = success(compile_ext(spatial + 'void fragment() { ALBEDO = vec3(ALPHA); }'))
            assert alpha_read['flags']['writesAlpha'] and 'vec3(domiro_alpha)' in alpha_read['stages']['fragment']
            face = success(compile_ext(facing))
            assert face['flags']['usesFrontFacing'] and not face['flags']['writesAlpha']
            assert 'domiro_front_facing' in face['stages']['fragment']
            stencil_fragment = 'void fragment(){ ALPHA = 0.0; }'
            for syntax, expected in (
                ('write, 1', {'stencilOp': 'write', 'stencilRef': 1}),
                ('write, compare_always, 255', {'stencilOp': 'write', 'stencilRef': 255}),
                ('write_depth_fail, 1', {'stencilOp': 'write_depth_fail', 'stencilRef': 1}),
                ('read, compare_equal, 1', {'stencilOp': 'read', 'stencilRef': 1, 'stencilCompare': 'equal'}),
                ('read, compare_not_equal, 255', {'stencilOp': 'read', 'stencilRef': 255, 'stencilCompare': 'not_equal'}),
            ):
                source = spatial + f'stencil_mode {syntax};\n' + stencil_fragment
                stencil = compile_ext(source)
                flags = success(stencil)['flags']
                assert {k: v for k, v in flags.items() if k.startswith('stencil')} == expected
                assert flags['writesAlpha'] and stencil.stdout == compile_ext(source, 'shader').stdout
            for syntax, diagnostic in (
                ('write', 'explicit reference'), ('write, 0', 'explicit reference'), ('write, 256', '255'),
                ('write, read, 1', 'exactly one'), ('write_depth_fail, write, 1', 'exactly one'),
                ('write, compare_equal, 1', 'only compare_always'), ('read, 1', 'requires compare_equal'),
                ('read, compare_always, 1', 'requires compare_equal'), ('7', 'exactly one'),
            ):
                failure(spatial + f'stencil_mode {syntax};\n' + stencil_fragment, diagnostic)
            failure(spatial + 'stencil_mode write, 1;\nvoid fragment() {}', 'requires authored ALPHA')
            assert not any(k.startswith('stencil') for k in success(compile_ext(alpha_write))['flags'])
        else:
            failure(alpha_write, 'ALPHA')
            failure(facing, 'FRONT_FACING')
        depth_source = spatial + '''void set_depth(out float value) { value = 0.5; }
void fragment() { if (UV.x > 0.25) { set_depth(DEPTH); } ALBEDO = vec3(UV,1.0); }
'''
        depth = compile_ext(depth_source)
        depth_rows = success(depth)
        assert depth.stdout == compile_ext(depth_source, 'shader').stdout
        assert depth_rows['flags']['usesDepth'] and depth_rows['flags']['writesDepth']
        assert success(compile_ext(spatial + 'void fragment() { ++DEPTH; }'))['flags']['writesDepth']
        failure(spatial + 'void fragment() { ALBEDO = vec3(DEPTH); }', 'DEPTH requires an authored write')
        failure(spatial + 'void vertex() { DEPTH = 0.5; } void fragment() {}', 'DEPTH')
        failure('shader_type spatial; void fragment() {} void light() { DEPTH = 0.5; }', 'DEPTH')
        cutout = success(compile_ext(spatial + 'void fragment() { discard; }'))
        assert cutout['flags']['usesDiscard'] and 'discard;' in cutout['stages']['fragment']
        macro = '''#define SELECT(x) vec3(x)
#define TINT_DEFAULT 7.0
#define JOIN(a, b) a ## b
#if CURRENT_RENDERER == RENDERER_MOBILE && (2 + 3 * 4 == 14) && !(0b10 == 0x3)
shader_type spatial;
#else
#include "missing.gdshaderinc"
#error wrong renderer branch
#endif
render_mode unshaded;
uniform float JOIN(ti, nt) = TINT_DEFAULT;
void fragment() { ALBEDO = SELECT(tint); }
'''
        preprocessed = success(compile_ext(macro))
        assert preprocessed['uniforms'][0]['name'] == 'tint' and preprocessed['uniforms'][0]['value'] == [7]
        assert preprocessed == success(compile_ext(macro.replace('\n', '\r\n'), 'shader'))
        failure('#if 3 / 0\n#endif\n' + spatial, 'Condition evaluation error')
        failure('#if 1 2\n#endif\n' + spatial, 'Unexpected token after')
        failure('#define LOOP LOOP\n' + spatial + 'void fragment() { ALBEDO = vec3(LOOP); }', 'Macro expansion limit')
        failure('#if ' + '(' * 65 + '1' + ')' * 65 + '\n#endif\n' + spatial, 'nesting limit')

        include = spatial + '#include "first.gdshaderinc"\nvoid fragment() { ALBEDO = vec3(included); }'
        (root / 'first.gdshaderinc').write_bytes(b'#error this file must never be opened')
        bare = compile_ext(include)
        assert (bare.returncode, bare.stdout, bare.stderr) == (3, b'res://first.gdshaderinc\n', b''), bare
        missing = compile_ext(include, snapshot=[])
        assert (missing.returncode, missing.stdout, missing.stderr) == (3, b'res://test/first.gdshaderinc\n', b''), missing
        first = ('res://test/first.gdshaderinc', '#include "../shared/values.gdshaderinc"\n')
        nested = compile_ext(include, snapshot=[first])
        assert (nested.returncode, nested.stdout, nested.stderr) == (3, b'res://shared/values.gdshaderinc\n', b''), nested
        values = ('res://shared/values.gdshaderinc', 'uniform float included = 2.0;\n')
        expanded = success(compile_ext(include, snapshot=[first, values]))
        assert expanded['uniforms'][0]['name'] == 'included' and expanded['uniforms'][0]['value'] == [2]
        before_mode = '#include "res://shared/empty.gdshaderinc"\n' + spatial + 'void fragment() {}'
        success(compile_ext(before_mode, snapshot=[('res://shared/empty.gdshaderinc', '')]))
        broken = (values[0], '\nvoid helper() { bad_builtin = vec3(0.0); }\n')
        failure(include, 'res://shared/values.gdshaderinc:2:', snapshot=[first, broken])
        loop = (values[0], '#include "../test/first.gdshaderinc"\n')
        failure(include, 'Cyclic shader include', snapshot=[first, loop])
        for path in ('../../outside.gdshaderinc', '/absolute.gdshaderinc', 'C:/path.gdshaderinc',
                     'uid://resource.gdshaderinc', 'https://example.test/x.gdshaderinc', 'wrong.gdshader',
                     'res://test/COM1.gdshaderinc', 'res://test/dot./name.gdshaderinc'):
            failure(include.replace('first.gdshaderinc', path), 'Invalid shader include path', snapshot=[])
        failure(include, 'invalid canonical --source-path', snapshot=[], virtual='res://test/../main.gdshader')
        failure(include, 'duplicate include snapshot path', snapshot=[first, first])
        failure(include, 'truncated include snapshot', snapshot=b'\x01')
        failure(include, 'invalid canonical include', snapshot=[('res://test/../x.gdshaderinc', '')])
        failure(include, 'invalid UTF-8 include snapshot source', snapshot=[(first[0], b'\xff')])
        failure(include, 'size limit', snapshot=[(first[0], b'a' * (256 * 1024 + 1))])
        failure(include, 'exceeds 32 files', snapshot=[(f'res://f{i}.gdshaderinc', '') for i in range(33)])
        failure(include, 'snapshot file limit', snapshot=[(f'res://f{i}.gdshaderinc', '') for i in range(32)])
        chain = [(f'res://test/{i}.gdshaderinc', f'#include "{i + 1}.gdshaderinc"\n') for i in range(25)]
        failure(include.replace('first.gdshaderinc', '0.gdshaderinc'), 'max include depth', snapshot=chain)
        aggregate = [(f'res://f{i}.gdshaderinc', b'#' * (256 * 1024)) for i in range(4)]
        failure(include, 'size limit', snapshot=aggregate + [('res://extra.gdshaderinc', b'a')])
        expanded_lines = '#define EXPANDED ' + 'z ' * 80000 + '\n' + 'EXPANDED\n' * 7
        failure(spatial + expanded_lines, 'limit exceeded')
        failure(spatial + '\n'.join(f'uniform float u{i};' for i in range(17)) + '\nvoid fragment() {}', 'at most 16')
        failure(b'\xff', 'invalid UTF-8')

        canvas = success(compile_ext('''shader_type canvas_item;
void vertex() { VERTEX.x += 1.0; }
vec4 lookup(sampler2D tex, vec2 uv) { return texture(tex, uv); }
void fragment() { if (TIME < 0.0) { discard; } COLOR = lookup(TEXTURE, UV); }
'''))
        assert canvas['mode'] == 'canvas_item' and canvas['flags']['usesTime'] and canvas['flags']['usesDiscard']
        assert 'domiro_texture' in canvas['stages']['fragment'] and 'sampler2D' in canvas['globals']['fragment']
        assert 'texture(m_tex, m_uv)' in canvas['globals']['fragment'], canvas
        canvas_lit = success(compile_ext('''shader_type canvas_item;
render_mode light_only;
uniform float gain = 0.5;
void light() { LIGHT = vec4(LIGHT_COLOR.rgb * (NORMAL.z * LIGHT_DIRECTION.z) * gain, LIGHT_ENERGY); }
'''))
        assert canvas_lit['flags']['canvasLighting'] == 'light_only' and canvas_lit['flags']['canvasNormal']
        assert canvas_lit['flags']['canvasCustomLight'] and 'domiro_light_direction' in canvas_lit['stages']['light']
        canvas_contour = success(compile_ext('''shader_type canvas_item;
void fragment() { SHADOW_VERTEX.y += texture_sdf(FRAGCOORD.xy); }
void light() { SHADOW_MODULATE = vec4(texture_sdf_normal(FRAGCOORD.xy),0.0,1.0); }
'''))
        assert 'domiro_texture_sdf' in canvas_contour['stages']['fragment']
        assert 'domiro_shadow_modulate' in canvas_contour['stages']['light']
        particles = success(compile_ext('''shader_type particles;
render_mode disable_velocity, collision_use_scale;
void start() { VELOCITY = vec3(1.0); }
void process() { COLOR = COLLIDED ? vec4(COLLISION_NORMAL, COLLISION_DEPTH) : vec4(DELTA); }
'''))
        assert particles['mode'] == 'particles' and particles['flags']['disableVelocity']
        assert particles['flags']['collisionUseScale']
        assert 'domiro_velocity' in particles['stages']['start'] and 'domiro_delta' in particles['stages']['process']
        assert all('domiro_' + field in particles['stages']['process']
                   for field in ('collided', 'collision_normal', 'collision_depth'))
        failure('shader_type particles; void start() { if (COLLIDED) { ACTIVE = false; } }', 'COLLIDED')
        sky = success(compile_ext('''shader_type sky;
render_mode use_half_res_pass, use_quarter_res_pass;
void sky() { COLOR = texture(RADIANCE, EYEDIR).rgb + POSITION * TIME; }
'''))
        assert sky['mode'] == 'sky' and sky['flags']['usesTime'] and sky['flags']['half'] and sky['flags']['quarter']
        assert 'sampler2D(domiro_radiance, domiro_sky_sampler)' in sky['stages']['sky']
        assert 'vec3_to_oct_with_border' in sky['stages']['sky']
        fog = success(compile_ext('shader_type fog; void fog() { DENSITY = abs(SDF) + TIME; }'))
        assert fog['mode'] == 'fog' and fog['flags']['usesTime'] and 'domiro_sdf' in fog['stages']['fog']
        blit_source = '''shader_type texture_blit;
render_mode blend_mix;
uniform sampler2D project_source : hint_blit_source0, filter_linear, repeat_disable;
vec4 lookup(sampler2D tex, vec2 uv) { return texture(tex, uv); }
void blit() { COLOR0 = lookup(project_source, UV); }
'''
        blit_raw = compile_ext(blit_source)
        blit = success(blit_raw)
        assert compile_ext(blit_source, 'shader').stdout == blit_raw.stdout
        assert blit['mode'] == 'texture_blit' and blit['flags']['blend'] == 'mix'
        assert blit['textures'] == [dict(name='project_source', type='sampler2D', hint='hint_blit_source0',
                                        alias='source0', filter='filter_linear', repeat='repeat_disable')]
        assert 'm_lookup(source0, domiro_blit_uv)' in blit['stages']['blit']
        assert 'texture(m_tex, m_uv)' in blit['globals']['fragment']
        assert 'layout(' not in blit['globals']['fragment']
        split = success(compile_ext(blit_source.replace('vec4 lookup(', 'uniform sampler2D second_source : hint_blit_source0, filter_nearest;\nvec4 lookup(')
                                    .replace('lookup(project_source, UV);', 'lookup(project_source, UV) + texture(second_source, UV);')))
        assert len({t['alias'] for t in split['textures']}) == 2
        assert all(t['alias'] in split['stages']['blit'] for t in split['textures'])
    print('Godot compiler reflection, codegen, extension parity and rejection checks passed.')


if __name__ == '__main__':
    main()
