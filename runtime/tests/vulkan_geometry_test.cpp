// SPDX-License-Identifier: MIT
#include "vulkan_geometry.hpp"

#include <iostream>
#include <limits>

using namespace domiro;

static void require(bool pass, const char* reason) {
    if (!pass) throw std::runtime_error(reason);
}

template<class F>
static void rejects(F&& f,const char* expected) {
    try { f(); }
    catch (const std::invalid_argument& e) {
        require(std::string_view(e.what())==expected,"unexpected geometry validation error");
        return;
    }
    throw std::runtime_error("accepted invalid retained scene mutation");
}

int main() try {
    RenderScene scene;
    scene.models.resize(1);
    scene.materials.resize(1);
    auto code=std::make_shared<ShaderBytecode>();
    code->uses_vertex=true;
    scene.materials[0].shader.emplace().code=code;
    scene.triangles.resize(4);
    scene.model_vertices.resize(4);
    const Vec3 positions[]{{-1,-1,0},{1,-1,0},{0,1,0}};
    const std::uint32_t layers[]{1,2,0,3};
    const auto denorm=std::numeric_limits<float>::denorm_min();
    const auto large=std::numeric_limits<float>::max();
    const Vec3 normals[]{{denorm,0,0},{0,-large,0},{0,0,2}};
    for (std::size_t i=0;i<4;++i) {
        auto& row=scene.triangles[i];
        row.model=0;
        row.model_vertices=static_cast<std::uint32_t>(i);
        row.render_layers=layers[i];
        for (std::size_t j=0;j<3;++j) {
            row.vertices[j].position=positions[j];
            row.vertices[j].normal=normals[j];
            scene.model_vertices[i][j]={positions[j],normals[j]};
        }
    }
    scene.model_vertices[1][0].normal={}; // The local winding fallback is distinct from world normals.
    Camera camera;
    camera.cull_mask=1;
    const CameraView view(camera,{200,120});
    vk::Geometry geometry;
    const auto prepare=[&]{ geometry.prepare(scene,view,false,false); };
    prepare();
    geometry.filter_view(scene,view,false);
    require(geometry.view_runs.size()==2 && geometry.view_runs[0].first==0 && geometry.view_runs[0].count==1 &&
        geometry.view_runs[1].first==3 && geometry.view_runs[1].count==1,"mixed camera mask compacted or exposed an owner ID");
    require(geometry.local.at(0).normal.x==1 && geometry.local.at(1).normal.y==-1 &&
        geometry.local.at(3).normal.z==1 && geometry.pose.at(3).normal[0]==1,"wrong normalization or model-local winding fallback");
    require(geometry.world,"ordinary pose unexpectedly left world projection");
    {
        auto retained=scene;
        vk::Geometry fast,reference;
        retained.retained_pose_serial=1;
        fast.prepare(retained,view,false,false);
        const auto key=[&] { return scene_effects::authored_vertex_capture_key(retained,view,false); };
        const auto before=key();
        retained.model_vertices[0][1].normal={2,3,4};
        retained.model_vertices[1][2].position.z=1;
        retained.triangles[1].vertices[2].position.z=1;
        ++retained.retained_pose_serial;
        require(key()!=before,"pose change left stale transparency positions");
        const auto moving=key();
        retained.light.intensity+=1;
        require(key()!=moving,"pose cache hid an appearance change");
        fast.prepare(retained,view,false,false);
        reference.prepare(retained,view,false,false);
        require(!std::memcmp(fast.local.data(),reference.local.data(),fast.local.size()*sizeof(ShaderLocalVertex)),
            "retained authored normal or face fallback diverged");
        fast.prepare(retained,view,false,false);
        require(!fast.local_dirty.end && !fast.pose_dirty.end && !fast.uv_dirty.end,"unchanged pose reuploaded");
        retained.triangles[3].vertices[0].position.x=70000;
        ++retained.retained_pose_serial;
        fast.prepare(retained,view,false,false);
        require(!fast.world && fast.pose[5].position==vk::clip(view.clip({0,1,1})),"lost pose after leaving GPU projection");
    }
    {
        // Distinct triangles share vertices. Only the second uses a face
        // normal; streamed and expanded draws must agree byte for byte.
        auto streamed=scene, expanded=scene;
        vk::Geometry fast,reference;
        streamed.retained_pose_serial=1;
        fast.prepare(streamed,view,false,false);
        RenderScene::PoseVertex vertices[4]{};
        for (unsigned i=0;i<3;++i) vertices[i].local=scene.model_vertices[0][i];
        vertices[1].local.position.y=-.75f;
        vertices[3].local.position={.5f,.3f,.9f};
        std::array<std::size_t,3> indices[]{{0,1,2},{1,2,3}};
        streamed.shader_pose.push_back({1,2,indices,vertices,4});
        ++streamed.retained_pose_serial;
        for (unsigned t=0;t<2;++t) for(unsigned j=0;j<3;++j)
            expanded.model_vertices[t+1][j]=vertices[indices[t][j]].local;
        fast.prepare(streamed,view,false,false);
        reference.prepare(expanded,view,false,false);
        require(!std::memcmp(fast.local.data(),reference.local.data(),fast.local.size()*sizeof(ShaderLocalVertex)),
            "indexed stream changed static, deformed or fallback vertices");
        indices[1][2]=4;
        ++streamed.retained_pose_serial;
        rejects([&]{fast.prepare(streamed,view,false,false);},"invalid retained pose index");
    }
    scene.triangles[0].vertices[0].position.x=70000;
    prepare();
    require(!geometry.world && geometry.pose.at(0).position==vk::clip(view.clip({70000,-1,0})),"outlier failed to reproject pose to CPU clip");
    prepare();
    require(!geometry.pose_dirty.end && !geometry.local_dirty.end && !geometry.uv_dirty.end,"stable fallback pose dirtied retained uploads");
    scene.triangles[0].vertices[0].position=positions[0];
    prepare();
    require(geometry.world && geometry.pose.at(0).position==vk::Float4{-1,-1,0,1},"ordinary pose did not recover world projection");
    scene.triangles[3].vertices[2].uv2.u=.25f;
    prepare();
    require(geometry.uv.at(11).bake.u==.25f && geometry.uv_dirty.first==9 && geometry.uv_dirty.end==12,
        "in-place UV edit did not update its retained row");
    const auto nan=std::numeric_limits<float>::quiet_NaN();
    scene.triangles[3].vertices[2].uv2.u=nan;
    rejects(prepare,"non-finite scene UV");
    scene.triangles[3].vertices[2].uv2.u=.25f;
    scene.model_vertices[0][1].normal.y=nan;
    rejects(prepare,"non-finite authored model-local position or normal");
    scene.model_vertices[0][1].normal.y=-large;
    scene.triangles[0].vertices[1].normal.y=nan;
    rejects(prepare,"non-finite scene position or normal");
    std::cout<<"Vulkan retained geometry: camera layers, normal extremes, clip transitions, UV/local/pose validation\n";
} catch (const std::exception& e) { std::cerr<<e.what()<<'\n';return 1; }
