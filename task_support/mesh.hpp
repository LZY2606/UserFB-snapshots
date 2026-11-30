#pragma once
#include <vcg/complex/complex.h>
#include <vcg/complex/algorithms/update/normal.h>
#include <vcg/complex/algorithms/update/bounding.h>
class VVertex; class VFace;
struct VTypes:vcg::UsedTypes<vcg::Use<VVertex>::AsVertexType,vcg::Use<VFace>::AsFaceType>{};
class VVertex:public vcg::Vertex<VTypes,vcg::vertex::Coord3d,vcg::vertex::Normal3d,vcg::vertex::BitFlags>{};
class VFace:public vcg::Face<VTypes,vcg::face::VertexRef,vcg::face::Normal3d,vcg::face::WedgeTexCoord2d,vcg::face::BitFlags,vcg::face::Mark>{};
class VMesh:public vcg::tri::TriMesh<std::vector<VVertex>,std::vector<VFace>>{};
inline void make_triangle(VMesh& m){
 vcg::tri::Allocator<VMesh>::AddVertices(m,3);vcg::tri::Allocator<VMesh>::AddFaces(m,1);
 m.vert[0].P()=vcg::Point3d(0,0,0);m.vert[1].P()=vcg::Point3d(1,0,0);m.vert[2].P()=vcg::Point3d(0,1,0);
 for(int i=0;i<3;++i){m.face[0].V(i)=&m.vert[i];m.face[0].WT(i).P()=vcg::Point2d(m.vert[i].P()[0],m.vert[i].P()[1]);m.face[0].WT(i).N()=0;}
 vcg::tri::UpdateNormal<VMesh>::PerFaceNormalized(m);vcg::tri::UpdateNormal<VMesh>::PerVertexNormalized(m);vcg::tri::UpdateBounding<VMesh>::Box(m);
}
