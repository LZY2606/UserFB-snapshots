// Fixed public API linkage and minimal ordinary-result consumer, not a solver.
#include <cinolib/multires_detail.h>
#include <cinolib/meshes/trimesh.h>
#include <cmath>
#include <iostream>
int main(){
 using namespace cinolib;
 std::vector<vec3d> p={vec3d(0,0,0),vec3d(1,0,0),vec3d(0,1,0)};
 Trimesh<> m(p,std::vector<std::vector<uint>>{{0,1,2}});MultiresDetail s(m,1);
 if(s.factorization_count()!=1||!s.result()||s.result()->num_polys()!=4)return 23;
 auto fine=s.result()->vector_verts();s.analyze(fine);
 for(auto&v:p)v.z()=1;s.set_coarse(p);
 if(s.factorization_count()!=1||std::abs(s.result()->vert(0).z()-1)>1e-9)return 24;
 std::cout<<"API_CONSUMER_OK\n";
}
