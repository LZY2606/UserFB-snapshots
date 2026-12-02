#include <scimesh/renderer.h>
#include <scimesh/primitives.h>
#include <cstdio>
#include <cstdlib>
using namespace scimesh;
static void check(bool x,const char* why) {if(!x){std::fprintf(stderr,"FAIL %s\n",why);std::exit(1);}}
int main() {
    Mesh near;
    near.vertices={{-0.8f,-0.8f,0.f},{0.8f,-0.8f,0.f},{0.f,0.8f,0.f}};
    near.triangles={{0,1,2}};
    near.face_colors={Color(1,0,0)};
    Mesh far=near;
    for(auto& v:far.vertices)v.z=-1.f;
    far.face_colors={Color(0,0,1)};
    Scene scene;scene.add(far);scene.add(near);
    Camera cam;cam.eye={0,0,3};cam.center={0,0,0};cam.up={0,1,0};cam.fov_degrees=60;
    RenderOptions o;o.width=40;o.height=40;o.ambient=1;o.backface_culling=false;
    o.background_color=Color(1,1,1);o.lights={Light{Vec3(0,0,1),Color(1,1,1),0,true}};
    Renderer renderer;auto image=renderer.render_scene(scene,cam,o);
    uint8_t r,g,b,a;image.get_pixel(20,20,r,g,b,a);
    std::printf("CENTER rgba=%u,%u,%u,%u\n",r,g,b,a);
    check(r==255&&g==0&&b==0&&a==255,"nearest opaque triangle");
    image.get_pixel(0,0,r,g,b,a);check(r==255&&g==255&&b==255,"background");
    int red=0;
    for(size_t i=0;i<image.pixels.size();i+=4)
        if(image.pixels[i]==255&&image.pixels[i+1]==0&&image.pixels[i+2]==0)++red;
    check(red>100&&red<300,"finite nonempty projected footprint");
    auto raw=renderer.render_triangles_raw(near.vertices,{Color(1,0,0),Color(1,0,0),Color(1,0,0)},cam,o);
    check(raw.pixels==image.pixels,"raw and scene share geometry pipeline");
    std::printf("BASELINE_RENDER red=%d nearest=red background=white raw_scene=equal\n",red);
}
