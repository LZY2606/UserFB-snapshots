#include <cassert>
#include <cstdio>
#include "clipper2/clipper.h"
int main() {
    using namespace Clipper2Lib;
    const Paths64 mask={{{0,0},{10,0},{10,10},{0,10}},{{3,3},{3,7},{7,7},{7,3}}};
    PolyTree64 tree;
    BooleanOp(ClipType::Union,FillRule::NonZero,mask,{},tree);
    assert(tree.Count()==1&&tree.Child(0)->Count()==1&&tree.Child(0)->Child(0)->IsHole());
    std::printf("BASELINE Clipper2 root shell=%zu nested holes=%zu\n",tree.Count(),tree.Child(0)->Count());
}
