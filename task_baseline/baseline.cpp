#include <cassert>
#include <cstdio>
#include "tiny_obj_loader.h"
int main() {
 const std::string mesh="v 0 0 0\nv 2 0 0\nv 2 2 0\nv 0 2 0\nvt 0 0\nvt 1 0\nvt 1 1\nvt 0 1\no plate\ns 7\nf 1/4 2/1 3/2 4/3\n";
 tinyobj::ObjReaderConfig config; config.triangulate=false;
 tinyobj::ObjReader reader; assert(reader.ParseFromString(mesh,"",config));
 const auto &m=reader.GetShapes().at(0).mesh;
 assert(m.num_face_vertices.at(0)==4 && m.indices.at(0).texcoord_index==3 && m.smoothing_group_ids.at(0)==7);
 config.triangulate=true; tinyobj::ObjReader triangles;
 assert(triangles.ParseFromString(mesh,"",config) && triangles.GetShapes().at(0).mesh.indices.size()==6);
 std::puts("BASELINE_OK raw_corners=4 triangulated_corners=6");
}
