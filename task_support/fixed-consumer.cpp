#include "tiny_obj_strips.h"
#include <cassert>
#include <cstdio>
#include <limits>
#include <set>

int main() {
    tinyobj::ObjReader reader;
    tinyobj::ObjReaderConfig cfg;
    cfg.triangulate=true;
    const char *obj=
        "o plate\nv 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nv 1 -1 0\n"
        "vt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.2 0.2\nvt 0.5 -1\n"
        "f 1/1 2/2 3/3 4/4\nf 2/5 1/1 5/6\n";
    assert(reader.ParseFromString(obj,"",cfg));
    const auto &shapes=reader.GetShapes();
    assert(shapes.size()==1 && shapes[0].mesh.num_face_vertices.size()==3);
    tinyobj::StripMesh mesh;
    assert(tinyobj::build_strips(reader.GetAttrib(),shapes,mesh));
    assert(mesh.source_faces.size()==3);
    std::multiset<uint32_t> source_faces;
    for(auto v:mesh.source_faces) {
        assert(v.first==0);
        source_faces.insert(v.second);
    }
    assert(source_faces==std::multiset<uint32_t>({0,0,1}));
    std::set<int> cornerUV;
    uint32_t prior2=0,prior1=0;
    std::size_t strips=1, triangles=0, corner=0;
    constexpr auto restart=std::numeric_limits<uint32_t>::max();
    for(const auto index:mesh.indices) {
        if(index==restart) {strips++; corner=0; continue;}
        const auto &v=mesh.vertices.at(index);
        if(v.vertex_index==1) cornerUV.insert(v.texcoord_index);
        if(++corner>2) {
            const auto &positions=reader.GetAttrib().vertices;
            const auto px=[&](uint32_t i,int c){return positions.at(3*mesh.vertices.at(i).vertex_index+c);};
            const auto a=(corner%2)?prior2:prior1;
            const auto b=(corner%2)?prior1:prior2;
            assert((px(b,0)-px(a,0))*(px(index,1)-px(a,1))-(px(b,1)-px(a,1))*(px(index,0)-px(a,0))>0);
            triangles++;
        }
        prior2=prior1; prior1=index;
    }
    assert(triangles==3 && strips==2 && cornerUV==std::set<int>({1,4}));
    auto broken=shapes;
    broken[0].mesh.indices[0]=broken[0].mesh.indices[1];
    auto previous=mesh.indices;
    assert(!tinyobj::build_strips(reader.GetAttrib(),broken,mesh) && mesh.indices==previous);
    std::puts("FIXED_CONSUMER tinyobj original quad provenance and split UV seam");
}
