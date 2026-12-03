#include <cassert>
#include <cstdio>
#include "tiny_obj_loader.h"
int main() {
    tinyobj::ObjReader reader;
    tinyobj::ObjReaderConfig config;
    config.triangulate=true;
    const char *obj="o plate\nv 0 0 0\nv 3 0 0\nv 3 2 0\nv 0 2 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\nvt 0.5 0.5\nf 1/1 2/2 3/3\nf 1/5 3/3 4/4\n";
    assert(reader.ParseFromString(obj,"",config));
    const auto &shapes=reader.GetShapes();
    assert(shapes.size()==1);
    const auto &mesh=shapes[0].mesh;
    assert(mesh.num_face_vertices.size()==2 && mesh.indices[0].vertex_index==mesh.indices[3].vertex_index);
    assert(mesh.indices[0].texcoord_index==0 && mesh.indices[3].texcoord_index==4);
    std::printf("BASELINE tinyobjloader faces=%zu shared_position_uv=%d,%d\n",mesh.num_face_vertices.size(),mesh.indices[0].texcoord_index,mesh.indices[3].texcoord_index);
}
