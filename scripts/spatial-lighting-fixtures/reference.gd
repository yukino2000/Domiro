# SPDX-License-Identifier: MIT
extends SceneTree

func _initialize() -> void:
    call_deferred("compare")

func compare() -> void:
    var stage := SubViewport.new()
    stage.size = Vector2i(96, 96)
    stage.own_world_3d = true
    stage.transparent_bg = true
    stage.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(stage)
    var env := WorldEnvironment.new()
    env.environment = Environment.new()
    env.environment.background_mode = Environment.BG_COLOR
    env.environment.background_color = Color.BLACK
    env.environment.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
    env.environment.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
    env.environment.tonemap_mode = Environment.TONE_MAPPER_LINEAR
    stage.add_child(env)
    var camera := Camera3D.new()
    stage.add_child(camera)
    camera.projection = Camera3D.PROJECTION_ORTHOGONAL
    camera.size = 2.0
    camera.position = Vector3(0, 0, 2)
    camera.look_at(Vector3.ZERO, Vector3(-1, 0, 0))
    camera.make_current()
    var quad := MeshInstance3D.new()
    var mesh := QuadMesh.new()
    mesh.size = Vector2(1.4, 1.4)
    quad.mesh = mesh
    stage.add_child(quad)
    var lamps := {
        "key": [Vector3(0, .6, .8), .65, Color(1, .25, .0625)],
        "fill": [Vector3(.8, 0, .6), .5, Color(.0625, .5, 1)],
        "rear": [Vector3(0, .6, -.8), .7, Color(.75, .5, .25)],
    }
    var cases := {"none": [], "key": ["key"], "dual": ["key", "fill"], "reverse": ["fill", "key"], "rear": ["rear"]}
    var probes := [Vector2i(26, 30), Vector2i(48, 48), Vector2i(65, 63)]
    var samples := {}
    var shader_digests := {}
    if RenderingServer.get_current_rendering_method() != "mobile" or RenderingServer.get_current_rendering_driver_name() != "vulkan":
        printerr("Mobile Vulkan rendering is required")
        quit(1)
        return
    for shader_name in ["default", "burley", "custom"]:
        var shader := Shader.new()
        shader.code = FileAccess.get_file_as_string("res://" + shader_name + ".gdshader")
        shader_digests[shader_name] = FileAccess.get_sha256("res://" + shader_name + ".gdshader")
        var material := ShaderMaterial.new()
        material.shader = shader
        quad.material_override = material
        for case_name in cases:
            var active: Array[DirectionalLight3D] = []
            for lamp_name in cases[case_name]:
                var values: Array = lamps[lamp_name]
                var sun := DirectionalLight3D.new()
                sun.light_energy = values[1]
                var linear_color: Color = values[2]
                sun.light_color = linear_color.linear_to_srgb()
                stage.add_child(sun)
                sun.look_at(-values[0])
                active.push_back(sun)
            await process_frame
            await RenderingServer.frame_post_draw
            var image := stage.get_texture().get_image()
            var rgba := []
            for at in probes:
                var p := image.get_pixelv(at)
                rgba.push_back([p.r8, p.g8, p.b8, p.a8])
            samples[shader_name + "/" + case_name] = rgba
            for sun in active:
                sun.free()
    var output := FileAccess.open("res://reference.json", FileAccess.WRITE)
    output.store_string(JSON.stringify({"engine": Engine.get_version_info(),
        "adapter": RenderingServer.get_video_adapter_name(),
        "driver": RenderingServer.get_current_rendering_driver_name(),
        "renderer": RenderingServer.get_current_rendering_method(), "sha256": shader_digests, "samples": samples}))
    output.close()
    quit()
