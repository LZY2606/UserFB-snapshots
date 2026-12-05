#define TINYBVH_IMPLEMENTATION
#include "tiny_bvh.h"
#include <cassert>
#include <cstdio>
using namespace tinybvh;

int main()
{
    const bvhvec4 triangle[] = {bvhvec4(0,0,3,0), bvhvec4(1,0,3,0), bvhvec4(0,1,3,0)};
    BVH scene;
    scene.Build(triangle, 1);
    bool start = scene.IntersectSphere(bvhvec3(1.2f,0.0f,0.0f), 0.3f);
    bool middle = scene.IntersectSphere(bvhvec3(1.2f,0.0f,3.0f), 0.3f);
    bool end = scene.IntersectSphere(bvhvec3(1.2f,0.0f,6.0f), 0.3f);
    Ray centerLine(bvhvec3(1.2f,0.0f,0.0f), bvhvec3(0,0,1));
    centerLine.hit.t = 6.0f;
    scene.Intersect(centerLine);
    assert(!start && middle && !end);
    assert(centerLine.hit.t==6.0f);
    std::printf("brush baseline start=%d middle=%d end=%d center_t=%.1f\n",
                start,middle,end,centerLine.hit.t);
}
