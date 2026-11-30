#include "clipper2/clipper.snapmask.h"
#include <cassert>
#include <cstdio>
#include <cmath>

int main() {
    using namespace Clipper2Lib;
    const Paths64 a={{{1,1},{9,1},{9,9},{1,9}},{{3,3},{3,5},{5,5},{5,3}}};
    PolyTree64 tree;
    BooleanOp(ClipType::Union, FillRule::NonZero,a,{},tree);
    assert(tree.Count()==1 && tree.Child(0)->Count()==1);
    Paths64 aligned={{{-999,-999},{-998,-999},{-999,-998}}};
    const auto initial=aligned;
    assert(SnapMask(tree,4,0,aligned)==SnapMaskResult::budget && aligned==initial);
    assert(SnapMask(tree,4,100000,aligned)==SnapMaskResult::ok);
    assert(aligned.size()==2 && aligned[0].size()==4 && aligned[1].size()==4);
    for(const auto &p:aligned) for (const auto &v:p) assert(v.x%4==0 && v.y%4==0);
    for(const auto &v:aligned[1])
        assert(PointInPolygon(v,aligned[0])==PointInPolygonResult::IsInside);
    const auto originals=PolyTreeToPaths64(tree);
    int64_t squaredMove=0;
    for (size_t i=0;i<originals.size();i++) {
        assert(originals[i].size()==aligned[i].size());
        for (size_t j=0;j<originals[i].size();j++) {
            const auto x=originals[i][j].x-aligned[i][j].x;
            const auto y=originals[i][j].y-aligned[i][j].y;
            squaredMove+=x*x+y*y;
        }
    }
    assert(squaredMove==64);
    assert(std::abs(Area(aligned[0])) > std::abs(Area(aligned[1])) && std::abs(Area(aligned[1]))>0);
    PolyTree64 result;
    BooleanOp(ClipType::Union,FillRule::NonZero,aligned,{},result);
    assert(result.Count()==1 && result.Child(0)->Count()==1);
    PolyTree64 impossible;
    const Paths64 tiny={{{0,0},{4,0},{4,4},{0,4}},{{1,1},{1,3},{3,3},{3,1}}};
    BooleanOp(ClipType::Union,FillRule::NonZero,tiny,{},impossible);
    auto saved=aligned;
    assert(SnapMask(impossible,4,100000,aligned)==SnapMaskResult::no_solution && aligned==saved);
    std::puts("FIXED_CONSUMER Clipper2 mask retains a hole; impossible and budget distinct");
}
