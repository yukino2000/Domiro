# SPDX-License-Identifier: MIT
extends SceneTree

func _initialize() -> void:
    call_deferred("compare")

func read_shader(path: String, digests: Dictionary) -> Shader:
    var filename := "res://" + path + ".gdshader"
    var shader := Shader.new()
    shader.code = FileAccess.get_file_as_string(filename)
    digests[path] = FileAccess.get_sha256(filename)
    return shader

func compare() -> void:
    var driver := RenderingServer.get_current_rendering_driver_name()
    var renderer := RenderingServer.get_current_rendering_method()
    if driver != "vulkan" or renderer != "mobile":
        printerr("Mobile Vulkan rendering is required")
        quit(1)
        return
    var fixture: Dictionary = JSON.parse_string(FileAccess.get_file_as_string("res://fixture.json"))
    var stage := SubViewport.new()
    stage.size = Vector2i(int(fixture.width), int(fixture.height))
    stage.own_world_3d = true
    stage.render_target_update_mode = SubViewport.UPDATE_ALWAYS
    root.add_child(stage)
    var world := WorldEnvironment.new()
    var env := Environment.new()
    env.tonemap_mode = Environment.TONE_MAPPER_LINEAR
    env.tonemap_exposure = 1.0
    world.environment = env
    stage.add_child(world)
    var camera := Camera3D.new()
    stage.add_child(camera)
    camera.projection = Camera3D.PROJECTION_ORTHOGONAL
    camera.size = 3.0
    camera.position = Vector3(0, 0, float(fixture.eye))
    camera.make_current()
    var digests := {}
    var probes: Array[Vector2i] = []
    for i in range(fixture.materials.size()):
        var m: Dictionary = fixture.materials[i]
        var material := ShaderMaterial.new()
        material.shader = read_shader("material-" + str(i), digests)
        var n := Vector3(float(m.normal[0]), float(m.normal[1]), float(m.normal[2]))
        var surf := SurfaceTool.new()
        surf.begin(Mesh.PRIMITIVE_TRIANGLES)
        surf.set_material(material)
        for pos in [Vector3(-.31,-.25,0), Vector3(-.31,.25,0), Vector3(.31,.25,0),
                Vector3(-.31,-.25,0), Vector3(.31,.25,0), Vector3(.31,-.25,0)]:
            surf.set_normal(n)
            surf.add_vertex(pos)
        var card := MeshInstance3D.new()
        card.mesh = surf.commit()
        stage.add_child(card)
        card.position = Vector3(float(m.x), float(m.y), 0)
        probes.append(Vector2i(roundi(stage.size.x/2.0 + 32*float(m.x)), roundi(stage.size.y/2.0 - 32*float(m.y))))

    var samples := {}
    for sky_name in ["none", "constant", "directional"]:
        if sky_name == "none":
            env.background_mode = Environment.BG_COLOR
            env.background_color = Color.BLACK
            env.ambient_light_source = Environment.AMBIENT_SOURCE_DISABLED
            env.reflected_light_source = Environment.REFLECTION_SOURCE_DISABLED
        else:
            var sky := Sky.new()
            sky.radiance_size = Sky.RADIANCE_SIZE_256
            sky.process_mode = Sky.PROCESS_MODE_QUALITY
            var sky_material := ShaderMaterial.new()
            sky_material.shader = read_shader(sky_name, digests)
            sky.sky_material = sky_material
            env.sky = sky
            env.background_mode = Environment.BG_SKY
            env.background_energy_multiplier = 1.0
            env.ambient_light_source = Environment.AMBIENT_SOURCE_SKY
            env.ambient_light_sky_contribution = 1.0
            env.ambient_light_energy = 1.0
            env.reflected_light_source = Environment.REFLECTION_SOURCE_SKY
        for frame in range(4):
            await process_frame
            await RenderingServer.frame_post_draw
        var image := stage.get_texture().get_image()
        var rgba := []
        for at in probes:
            var p := image.get_pixelv(at)
            rgba.push_back([p.r8,p.g8,p.b8,p.a8])
        samples[sky_name] = rgba
    var output := FileAccess.open("res://reference.json", FileAccess.WRITE)
    output.store_string(JSON.stringify({"engine": Engine.get_version_info(),
        "adapter": RenderingServer.get_video_adapter_name(), "driver": driver, "renderer": renderer,
        "sha256": digests, "samples": samples}))
    output.close()
    quit()
