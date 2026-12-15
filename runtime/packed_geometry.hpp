#pragma once
#include "packed_mesh.hpp"
#include "render.hpp"
#include "../js-host/behavior_digest.hpp"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace domiro::packed {
inline void check(bool ok, const char* why) {
    if (!ok) throw std::runtime_error(why);
}
struct Occurrence {
    std::uint32_t mesh{}, first{};
    bool animated{};
    std::array<double,12> transform{};
};
struct Geometry {
    std::vector<Mesh> meshes;
    std::vector<Occurrence> occurrences;
    std::string digest;
    std::size_t rows{};
};

inline float raster(double x) {
    const float value = static_cast<float>(x);
    check(std::isfinite(value) && (value != 0 || x == 0), "geometry outside native float range");
    return value;
}
inline Vec3 world(const Occurrence& occurrence, const Vertex& vertex) {
    const auto& t = occurrence.transform;
    const auto& p = vertex.position;
    const auto axis = [&](int i) { return raster(t[i]*p[0]+t[i+1]*p[1]+t[i+2]*p[2]+t[i+3]); };
    return {axis(0),axis(4),axis(8)};
}
inline std::vector<Triangle> expand(const Geometry& geometry) {
    std::vector<Triangle> result;
    result.reserve(geometry.rows);
    for (const auto& occurrence : geometry.occurrences) {
        const auto& mesh = geometry.meshes[occurrence.mesh];
        for (const auto& indices : mesh.triangles) {
            Triangle triangle;
            for (unsigned j=0; j<3; ++j) triangle[j] = world(occurrence, mesh.vertices[indices[j]]);
            result.push_back(triangle);
        }
    }
    return result;
}

// Little-endian, no struct dumps, alignment assumptions or unbounded counts.
class Reader {
    std::string_view data;
public:
    explicit Reader(std::string_view bytes) : data(bytes) {}
    std::size_t left() const { return data.size(); }
    template<class T> T take() {
        check(sizeof(T)<=left(),"truncated indexed geometry");
        T value;
        std::memcpy(&value,data.data(),sizeof(T));
        data.remove_prefix(sizeof(T));
        return value;
    }
    std::uint32_t u32() { return take<std::uint32_t>(); }
    double number(bool wide=true) {
        const double x = wide ? take<double>() : take<float>();
        check(std::isfinite(x),"nonfinite indexed geometry");
        return x;
    }
    void mesh(Mesh& out, std::size_t& vertices, std::size_t& rows) {
        const auto n=u32(), count=u32(), flags=u32(), lanes=u32();
        check(n && n<=vertices && count && count<=rows && flags<128 && lanes<128,"invalid indexed mesh header");
        vertices-=n;
        rows-=count;
        const bool normals=flags&1, uv=flags&2, uv2=flags&4, wide=flags&8, wideNormal=flags&16, wideUV=flags&32;
        out.points=flags&64;
        check((!wideNormal || normals) && (!wideUV || uv) && (!out.points || count==(n+2)/3),"invalid indexed mesh layout");
        std::size_t stride=(wide?24:12)+(normals?(wideNormal?24:12):0)+(uv?(wideUV?16:8):0)+(uv2?8:0);
        for(unsigned lane=0;lane<7;++lane) if(lanes&(1u<<lane)) stride+=lane<5?16:8;
        check(n*stride + count*(n<=65536?6:12)<=left(),"truncated indexed mesh buffers");
        out.vertices.resize(n);
        for(auto& v:out.vertices) {
            for(auto& x:v.position) x=number(wide);
            if(normals) for(auto& x:v.normal) x=number(wideNormal);
            if(uv) for(auto& x:v.uv) x=number(wideUV);
            if(uv2) for(auto& x:v.uv2) x=static_cast<float>(number(false));
        }
        for(unsigned lane=0;lane<5;++lane) if(lanes&(1u<<lane)) {
            auto& stream=out.attributes[lane];
            stream.resize(n);
            for(auto& tuple:stream) for(auto& x:tuple) {
                x=static_cast<float>(number(false));
                check(lane || (x>=0 && x<=1),"invalid indexed vertex color");
            }
        }
        for(unsigned lane=0;lane<2;++lane) if(lanes&(32u<<lane)) {
            auto& stream=out.skin[lane];
            stream.resize(n);
            for(auto& tuple:stream) {
                unsigned sum=0;
                for(auto& x:tuple) { x=take<std::uint16_t>(); sum+=x; }
                check(!lane || !sum || (sum>=65531 && sum<=65535 && std::is_sorted(tuple.begin(),tuple.end(),std::greater<>{})),
                      "invalid indexed bone weights");
            }
        }
        out.triangles.resize(count);
        for(auto& triangle:out.triangles) for(auto& index:triangle) {
            index=n<=65536 ? take<std::uint16_t>() : u32();
            check(index<n,"vertex index outside indexed mesh");
        }
    }
};
inline constexpr std::string_view magic="DOMIRO_TRIANGLES 2\n";
inline std::shared_ptr<const Geometry> load(const std::filesystem::path& path) {
    check(std::filesystem::is_regular_file(std::filesystem::symlink_status(path)),"expected regular triangle input");
    std::ifstream file(path,std::ios::binary);
    char header[magic.size()];
    if (!file.read(header,sizeof(header)) || std::string_view(header,sizeof(header))!=magic) return {};
    const auto size=std::filesystem::file_size(path);
    check(size>=magic.size()+8 && size<=384ull*1024*1024,"invalid indexed geometry size");
    std::string bytes(static_cast<std::size_t>(size),'\0');
    std::memcpy(bytes.data(),header,sizeof(header));
    check(file.read(bytes.data()+sizeof(header),static_cast<std::streamsize>(bytes.size()-sizeof(header))) &&
          file.peek()==std::char_traits<char>::eof() && !file.bad(),"indexed geometry changed while loading");
    auto result=std::make_shared<Geometry>();
    Reader reader(std::string_view(bytes).substr(magic.size()));
    const auto meshes=reader.u32(), occurrences=reader.u32();
    check(meshes && meshes<=occurrences && occurrences<=1'000'000 &&
          meshes*34ull+occurrences*104ull<=reader.left(),"invalid indexed geometry counts");
    std::size_t vertices=3'000'000,rows=1'000'000;
    result->meshes.resize(meshes);
    for(auto& mesh:result->meshes) reader.mesh(mesh,vertices,rows);
    check(reader.left()==occurrences*104ull,"invalid indexed occurrence length");
    result->occurrences.resize(occurrences);
    std::uint32_t used=0;
    std::size_t expandedVertices=0;
    for(auto& occurrence:result->occurrences) {
        occurrence.mesh=reader.u32();
        const auto animated=reader.u32();
        check(occurrence.mesh<=used && occurrence.mesh<meshes && animated<=1,"invalid indexed occurrence");
        if(occurrence.mesh==used) ++used;
        occurrence.animated=animated!=0;
        occurrence.first=static_cast<std::uint32_t>(result->rows);
        result->rows+=result->meshes[occurrence.mesh].triangles.size();
        check(result->rows<=1'000'000,"expanded triangle budget exceeded");
        expandedVertices+=result->meshes[occurrence.mesh].vertices.size();
        check(expandedVertices<=3'000'000,"expanded vertex budget exceeded");
        for(auto& x:occurrence.transform) x=reader.number();
    }
    check(used==meshes,"unused indexed geometry");
    result->digest=behavior::sha256(bytes.data(),bytes.size());
    return result;
}
} // namespace domiro::packed
