#include "SurfaceDiffusion.hpp"
#include "DiffusionOperator.hpp"
#include "Scene.hpp"
#include "Triangle.hpp"
#include "RayTracer.hpp"
#include "Camera.hpp"
#include "Image.hpp"
#include "Random.hpp"
#include <cassert>
#include <cmath>
#include <sstream>
using namespace hxa7241_minilight;
int main(){std::istringstream in("(1 1 1) (1 1 1) (0 0 0) (2 0 0) (0 1 0) (0.2 0.2 0.2) (0 0 0)");in.exceptions(std::ios::failbit|std::ios::badbit);Scene scene(in,Vector3f(0,0,2));DiffusionConfig c;c.faces={0};c.length=1;c.albedo=Vector3f(.5,.5,.5);c.rowCapacity=1;SurfaceDiffusion d(scene,{c});auto r=d.row(0);assert(r.faces.size()==1&&r.faces[0]==0&&r.probability.size()==1&&std::fabs(r.probability[0]-1)<1e-12);assert(std::fabs(d.kernel(0,0)-1)<1e-12);auto s=d.sample(0,.2,.3,.4);assert(s.face==0&&std::fabs(s.areaPdf-1)<1e-12&&std::fabs(s.kernel-1)<1e-12);Random random;RayTracer trace(scene,d,0);auto value=trace.getRadiance(Vector3f(10,10,2),Vector3f(0,0,-1),random);assert(std::fabs(value[0]-1)<1e-12);std::istringstream cam("(0 0 2) (0 0 -1) 60"),im("1 1");Camera camera(cam);Image image(im);camera.getFrame(scene,random,image,d,0);auto pixel=image.getLinearPixel(0,0,1);assert(std::isfinite(pixel[0]));}
