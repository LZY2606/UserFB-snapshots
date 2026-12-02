#include "manifold/manifold.h"
#include "finite.h"
#include "manifold/refinement_atlas.h"
#include <iostream>
using namespace manifold;
static void inspect(const Manifold&m){
 if(m.Status()!=Manifold::Error::NoError||m.NumTri()==0)throw std::runtime_error("BAD_MESH");
 auto mesh=m.GetMeshGL64();if(mesh.numProp<3||mesh.vertProperties.empty()||mesh.triVerts.empty())throw std::runtime_error("EMPTY_MESH");
 for(double x:mesh.vertProperties)task_finite(x,"mesh_property");
 task_finite(m.Volume(),"volume");if(!(m.Volume()>0))throw std::runtime_error("BAD_VOLUME");
}
int main(){try{
 auto root=Manifold::Tetrahedron().CalculateNormals(0,180).SmoothByNormals();
 auto a=root.RefinePreservingSurface(2),b=a.RefinePreservingSurface(2);
 if(a.RefinementSourceFaceCount()!=4||b.RefinementSourceFaceCount()!=4)throw std::runtime_error("SOURCE_COUNT");
 if(a.NumTri()!=16||b.NumTri()!=64)throw std::runtime_error("FACE_COUNT");
 inspect(a);inspect(b);
 auto map=b.GetRefinementCorners();if(map.size()!=size_t(3*b.NumTri()))throw std::runtime_error("MAP_SIZE");
 for(const auto&c:map){if(c.sourceFace<0||c.sourceFace>=4||c.quad)throw std::runtime_error("ROOT_ID");double sum=0;for(int k=0;k<4;k++){task_finite(c.coordinates[k],"root_coordinate");if(c.coordinates[k]<0||c.coordinates[k]>1)throw std::runtime_error("ROOT_RANGE");sum+=c.coordinates[k];}task_close(sum,1,1e-12,"bary_sum");task_close(c.coordinates.w,0,1e-12,"tri_fourth");}
auto transformed=b.Scale({2,1,1}).Mirror({1,0,0}).RefinePreservingSurface(1);inspect(transformed);
 if(transformed.RefinementSourceFaceCount()!=4)throw std::runtime_error("TRANSFORM_LINEAGE");
 auto before=a.GetMeshGL64();auto again=a.RefinePreservingSurface(1).GetMeshGL64();
 if(before.vertProperties!=again.vertProperties||before.triVerts!=again.triVerts)throw std::runtime_error("IDENTITY");
 std::cout<<"API_COMPLETE refinement_lineage\n";return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
