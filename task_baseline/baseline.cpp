#include <cassert>
#include <cstdio>
#include "msdfgen.h"
int main() {
 using namespace msdfgen;
 Shape shape;
 auto &loop=shape.addContour();
 loop.addEdge(EdgeHolder(Point2(1,1),Point2(1,7)));
 loop.addEdge(EdgeHolder(Point2(1,7),Point2(7,7)));
 loop.addEdge(EdgeHolder(Point2(7,7),Point2(7,1)));
 loop.addEdge(EdgeHolder(Point2(7,1),Point2(1,1)));
 assert(shape.validate()); edgeColoringSimple(shape,3.0);
 Bitmap<float,4> image(10,10);
 generateMTSDF(image,shape,Projection(Vector2(1,1),Vector2(0,0)),Range(4));
 const float inside=image(4,4)[3], outside=image(8,8)[3];
 assert(inside>0.5f && outside<0.5f);
 std::puts("BASELINE_OK true_distance_alpha=interior_exterior");
}
