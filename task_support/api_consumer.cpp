#include "rtweekend.h"
#include "camera.h"
#include "refractive_connector.h"
#include <cassert>
int main(){
 std::vector<refractive_window> windows;
 auto c=connect_refractive(point3(0,0,0),point3(0,0,2),vec3(0,0,-1),windows);
 assert(c.valid && c.points.empty());
 assert(std::fabs(c.direction.z()-1)<1e-10 && std::fabs(c.domega_darea-.25)<1e-10 && std::fabs(c.transmission-1)<1e-10);
 camera cam;cam.set_refractive_light(point3(-1,-1,2),vec3(2,0,0),vec3(0,2,0),windows);cam.clear_refractive_light();
}
