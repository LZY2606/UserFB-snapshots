#include <cassert>
#include <cstdio>
#include "msdfgen.h"
int main() {
    using namespace msdfgen;
    Shape shape;
    Contour &contour=shape.addContour();
    contour.addEdge(EdgeHolder(Point2(1,1),Point2(1,5)));
    contour.addEdge(EdgeHolder(Point2(1,5),Point2(5,5)));
    contour.addEdge(EdgeHolder(Point2(5,5),Point2(5,1)));
    contour.addEdge(EdgeHolder(Point2(5,1),Point2(1,1)));
    assert(shape.validate());
    edgeColoringSimple(shape,3);
    Bitmap<float,3> sdf(7,7);
    Bitmap<float,1> preview(7,7);
    generateMSDF(sdf,shape,Projection(Vector2(1,1),Vector2(0,0)),Range(2));
    renderSDF(preview,sdf,Range(2));
    const float inside=*preview(3,3), outside=*preview(6,6);
    assert(inside > 0.9f && outside < 0.1f);
    std::printf("BASELINE msdfgen preview center=%.2f corner=%.2f\n",inside,outside);
}
