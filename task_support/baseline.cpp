#include "Scene.hpp"
#include "Triangle.hpp"
#include "RayTracer.hpp"
#include "Camera.hpp"
#include "Image.hpp"
#include "Random.hpp"
#include <sstream>
#include <cassert>
#include <cmath>
#include <iostream>
using namespace hxa7241_minilight;
int main(){
 std::istringstream input("(0.8 0.6 0.4) (1 1 1) (-2 -2 0) (2 -2 0) (0 2 0) (0.25 0.5 0.75) (0 0 0)");input.exceptions(std::ios::failbit|std::ios::badbit);
 Scene scene(input,Vector3f(0,0,2));const Triangle* tri=nullptr;Vector3f hit;
 scene.getIntersection(Vector3f(0,0,2),Vector3f(0,0,-1),nullptr,tri,hit);assert(tri&&std::fabs(hit[2])<1e-12&&std::fabs(tri->getArea()-8)<1e-12);
 Random random;RayTracer tracer(scene);Vector3f sum;
 for(int i=0;i<4096;++i)sum=sum+tracer.getRadiance(Vector3f(0,0,2),Vector3f(0,0,-1),random);
 sum=sum/4096.;assert(std::fabs(sum[0]-.2)<.03&&std::fabs(sum[1]-.3)<.03&&std::fabs(sum[2]-.3)<.03);
 std::istringstream camin("(0 0 2) (0 0 -1) 60"),imin("8 8");Camera camera(camin);Image image(imin);camera.getFrame(scene,random,image);std::ostringstream out;image.getFormatted(out,1);assert(out.str().substr(0,2)=="P6"&&out.str().size()>192);
 std::cout<<"BASELINE octree_hit_z=0 area=8 recursive_rgb="<<sum[0]<<","<<sum[1]<<","<<sum[2]<<" camera_pixels=64 P6=PASS\n";
}
