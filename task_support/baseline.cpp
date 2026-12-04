#include <yoga/Yoga.h>
#include <cassert>
#include <algorithm>
#include <cmath>
#include <cstdio>
static bool eq(float a,float b){return std::fabs(a-b)<0.01f;}
static int calls=0;
static YGSize measure(YGNodeConstRef,float w,YGMeasureMode wm,float,YGMeasureMode){++calls;return {wm==YGMeasureModeUndefined?90.0f:std::min(90.0f,w),12.0f};}
int main(){
 auto root=YGNodeNew();YGNodeStyleSetFlexDirection(root,YGFlexDirectionRow);YGNodeStyleSetWidth(root,200);YGNodeStyleSetHeight(root,40);YGNodeStyleSetGap(root,YGGutterColumn,10);
 auto a=YGNodeNew();YGNodeStyleSetWidthPercent(a,50);YGNodeStyleSetHeight(a,20);YGNodeInsertChild(root,a,0);
 auto b=YGNodeNew();YGNodeStyleSetWidth(b,30);YGNodeStyleSetHeight(b,20);YGNodeInsertChild(root,b,1);
 YGNodeCalculateLayout(root,YGUndefined,YGUndefined,YGDirectionLTR);assert(eq(YGNodeLayoutGetWidth(a),100));assert(eq(YGNodeLayoutGetLeft(b),110));
 YGNodeStyleSetWidth(root,300);YGNodeCalculateLayout(root,YGUndefined,YGUndefined,YGDirectionLTR);assert(eq(YGNodeLayoutGetWidth(a),150));assert(eq(YGNodeLayoutGetLeft(b),160));YGNodeFreeRecursive(root);
 root=YGNodeNew();YGNodeStyleSetWidthMaxContent(root);YGNodeSetMeasureFunc(root,measure);YGNodeCalculateLayout(root,YGUndefined,YGUndefined,YGDirectionLTR);assert(eq(YGNodeLayoutGetWidth(root),90));assert(calls>0);
 const auto prior=calls;YGNodeCalculateLayout(root,YGUndefined,YGUndefined,YGDirectionLTR);assert(calls==prior);YGNodeMarkDirty(root);YGNodeCalculateLayout(root,YGUndefined,YGUndefined,YGDirectionLTR);assert(calls>prior);YGNodeFree(root);
 std::puts("BASELINE_COMPLETE percent=100,150 sibling=110,160 max-content=90 cache-reused dirty-remeasured");
}
