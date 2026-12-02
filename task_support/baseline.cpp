#include "manifold/manifold.h"
#include "finite.h"
#include <algorithm>
#include <iostream>
#include <limits>
using namespace manifold;
int main(){try{
 auto root=Manifold::Sphere(1,8).CalculateNormals(0,180).SmoothByNormals();
 auto a=root.Refine(2).Refine(2),b=root.Refine(4);
 if(a.Status()!=Manifold::Error::NoError||b.Status()!=Manifold::Error::NoError||a.NumTri()==0||b.NumTri()==0)return 2;
 auto ma=a.GetMeshGL64(),mb=b.GetMeshGL64();
 for(double x:ma.vertProperties)task_finite(x,"sequential_mesh");
 for(double x:mb.vertProperties)task_finite(x,"direct_mesh");
 double gap=0;
 for(size_t i=0;i<ma.vertProperties.size();i+=ma.numProp){double best=std::numeric_limits<double>::infinity();
 for(size_t j=0;j<mb.vertProperties.size();j+=mb.numProp){double d=0;for(int k=0;k<3;k++){double e=ma.vertProperties[i+k]-mb.vertProperties[j+k];d+=e*e;}best=std::min(best,d);}
 gap=std::max(gap,std::sqrt(best));}
 task_finite(gap,"nearest_gap");task_finite(a.Volume(),"volume");if(!(a.Volume()>0))return 3;
 std::cout<<"MANIFOLD_BASELINE source_tri="<<root.NumTri()<<" sequential_tri="<<a.NumTri()<<" direct_tri="<<b.NumTri()<<" observed_gap="<<gap<<"\n";return 0;
 }catch(const std::exception&e){std::cerr<<e.what()<<'\n';return 1;}}
