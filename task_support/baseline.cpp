#include "rtweekend.h"
#include "camera.h"
#include "sphere.h"
#include "quad.h"
#include "bvh.h"
#include <sstream>
#include <cassert>
int main(){
 auto mat=make_shared<lambertian>(color(.6,.4,.2));
 hittable_list items;
 items.add(make_shared<sphere>(point3(0,0,-3),point3(1,0,-3),.5,mat));
 items.add(make_shared<sphere>(point3(0,-100.5,-3),100,mat));
 bvh_node tree(items); hit_record rec;
 assert(tree.hit(ray(point3(0,0,0),vec3(0,0,-2),0),interval(.001,100),rec));
 assert(std::fabs(rec.t-1.25)<1e-12 && rec.mat==mat);
 assert(!tree.hit(ray(point3(0,0,0),vec3(0,0,-2),1),interval(.001,100),rec));
 dielectric glass(1.5); scatter_record scatter;
 rec.p=point3(0,0,0);rec.normal=vec3(0,0,1);rec.front_face=true;
 assert(glass.scatter(ray(point3(0,0,1),vec3(0,0,-1),.37),rec,scatter));
 assert(scatter.skip_pdf && scatter.skip_pdf_ray.time()==.37);
 hittable_list lights; lights.add(make_shared<quad>(point3(-2,2,-4),vec3(4,0,0),vec3(0,0,2),make_shared<diffuse_light>(color(3,3,3))));
 camera cam;cam.image_width=8;cam.aspect_ratio=1;cam.samples_per_pixel=4;cam.max_depth=3;cam.background=color(.1,.2,.3);
 std::ostringstream capture;auto old=std::cout.rdbuf(capture.rdbuf());cam.render(tree,lights);std::cout.rdbuf(old);
 std::istringstream input(capture.str());std::string magic;int w,h,maxv,v,count=0;input>>magic>>w>>h>>maxv;while(input>>v){assert(v>=0&&v<=255);++count;}
 assert(magic=="P3"&&w==8&&h==8&&maxv==255&&count==192);
 std::cout<<"BASELINE moving_bvh t=1.25 late_miss=1 dielectric_time=0.37 pixels=64\n";
}
