#define MICROGL_USE_STD_MATH
#include "task_support/check.h"

#include <microgl/nib_stroke.h>
#include <microgl/canvas.h>
#include <microgl/bitmaps/bitmap.h>
#include <microgl/pixel_coders/RGB888_PACKED_32.h>
#include <microgl/samplers/flat_color.h>
#include <microgl/blend_modes/Multiply.h>
#include <microgl/porter_duff/FastSourceOverOnOpaque.h>

#include <vector>
#include <cmath>
#include <cstdint>

namespace {

using microgl::NibKnot;
using microgl::NibMesh;
using microgl::matrix_3x3;
using microgl::vertex2;
using P2 = vertex2<double>;

constexpr double PICONST = 3.14159265358979323846;

// ---- independent analytic reference: exact point-in-ellipse membership,
//      evaluated on a much denser time grid than the tessellator uses. ----
struct RefState { double x,y,a,b,angle; };

RefState ref_at(const NibKnot *k, unsigned n, double tt) {
    if (n == 1) return {k[0].x,k[0].y,k[0].a,k[0].b,k[0].angle};
    unsigned seg = (tt >= double(n-1)) ? n-2 : static_cast<unsigned>(tt);
    double t = tt - double(seg);
    const NibKnot &p=k[seg], &q=k[seg+1];
    return { p.x+(q.x-p.x)*t, p.y+(q.y-p.y)*t,
             p.a+(q.a-p.a)*t, p.b+(q.b-p.b)*t,
             p.angle+(q.angle-p.angle)*t };
}

// reference in user space ellipse frame
bool ref_ellipse_user(const RefState &s, double x, double y) {
    double dx=x-s.x, dy=y-s.y, ca=std::cos(s.angle), sa=std::sin(s.angle);
    double ex=ca*dx+sa*dy, ey=-sa*dx+ca*dy;
    return (ex*ex)/(s.a*s.a) + (ey*ey)/(s.b*s.b) <= 1.0;
}

// reference in transformed device space
bool ref_contains_device(const NibKnot *k, unsigned n,
                         const matrix_3x3<double> &m,
                         double dx, double dy, int per=600) {
    double a00=m(0,0),a01=m(0,1),tx=m(0,2);
    double a10=m(1,0),a11=m(1,1),ty=m(1,2);
    double det=a00*a11-a01*a10;
    double ia00=a11/det, ia01=-a01/det, ia10=-a10/det, ia11=a00/det;
    double ux=ia00*(dx-tx)+ia01*(dy-ty);
    double uy=ia10*(dx-tx)+ia11*(dy-ty);
    auto total = n==1 ? 1 : (n-1)*per+1;
    for (int i=0;i<(int)total;++i) {
        double tt = n==1 ? 0.0 : double(i)/per;
        if (ref_ellipse_user(ref_at(k,n,tt), ux, uy)) return true;
    }
    return false;
}

// confident classification: returns +1 inside, -1 outside, 0 if the point is
// within (margin) of the true swept boundary (the epsilon band is allowed to
// disagree by the task specification).
int ref_confident(const NibKnot *k, unsigned n, const matrix_3x3<double> &m,
                  double x, double y, double margin) {
    bool c = ref_contains_device(k,n,m,x,y);
    const double dirs[8][2]={{1,0},{-1,0},{0,1},{0,-1},
                             {1,1},{1,-1},{-1,1},{-1,-1}};
    for (auto &d : dirs) {
        bool nb=ref_contains_device(k,n,m,x+d[0]*margin,y+d[1]*margin);
        if (nb!=c) return 0;
    }
    return c ? 1 : -1;
}

bool tri_contains(P2 p, const P2 &a, const P2 &b, const P2 &c) {
    auto s=[](P2 p,const P2&a,const P2&b){
        return (p.x-b.x)*(a.y-b.y)-(a.x-b.x)*(p.y-b.y);};
    double d1=s(p,a,b),d2=s(p,b,c),d3=s(p,c,a);
    bool neg=(d1<0)||(d2<0)||(d3<0), pos=(d1>0)||(d2>0)||(d3>0);
    return !(neg&&pos);
}

double ring_signed_area2(const std::vector<P2> &r) {
    double a=0; std::size_t n=r.size();
    for (std::size_t i=0;i<n;++i) {
        const auto &p=r[i], &q=r[(i+1)%n];
        a += p.x*q.y-q.x*p.y;
    }
    return a;
}

matrix_3x3<double> identity_d() { return matrix_3x3<double>::identity(); }

// count disagreements on confident samples only (points in the epsilon band
// are skipped because the specification allows them to differ).
int confident_mismatches(const NibMesh &m, const NibKnot *k, unsigned n,
                         const matrix_3x3<double> &mat,
                         double x0,double x1,double y0,double y1,
                         double step, double margin) {
    int bad=0, checked=0;
    for (double x=x0;x<=x1;x+=step) for (double y=y0;y<=y1;y+=step) {
        int c=ref_confident(k,n,mat,x,y,margin);
        if (c==0) continue;
        ++checked;
        if (m.contains(x,y) != (c>0)) ++bad;
    }
    TASK_CHECK(checked>0);
    return bad;
}

// ============================ sweep group ============================

int sweep_single_ellipse() {
    NibKnot k[]={{6,5,3.0,2.0,0.6}};
    NibMesh m=microgl::tessellate_nib_stroke(k,1,identity_d(),0.01);
    TASK_CHECK(!m.empty());
    TASK_CHECK(m.ring_count()==1);
    TASK_CHECK(m.boundary_deviation <= 0.01);
    int bad=confident_mismatches(m,k,1,identity_d(),0,12,0,10,0.1,0.03);
    TASK_CHECK(bad==0);
    return 0;
}

int sweep_capsule() {
    NibKnot k[]={{0,0,4,1,0},{24,0,4,1,0}};
    double eps=0.02;
    NibMesh m=microgl::tessellate_nib_stroke(k,2,identity_d(),eps);
    TASK_CHECK(m.ring_count()==1);
    TASK_CHECK(m.boundary_deviation <= eps);
    int bad=confident_mismatches(m,k,2,identity_d(),-6,30,-3,3,0.2,3*eps);
    TASK_CHECK(bad==0);
    // end caps: centers of both end ellipses are ink even at the extremes
    TASK_CHECK(m.contains(0,0) && m.contains(24,0));
    return 0;
}

int sweep_multi_turn_angle() {
    // 0 -> 6pi is three genuine full turns, not a shortest-angle wobble
    NibKnot k[]={{0,0,9,0.6,0.0},{0,0,9,0.6,6.0*PICONST}};
    double eps=0.02;
    NibMesh m=microgl::tessellate_nib_stroke(k,2,identity_d(),eps);
    TASK_CHECK(m.boundary_deviation <= eps);
    TASK_CHECK(m.ring_count()>=1);
    // after 1.5 turns the nib must have swept both sides: points at radius 8
    // along several directions are covered (a shortest-angle interpretation
    // would leave most of the disk empty).
    int covered=0;
    for (int q=0;q<12;++q) {
        double a=2*PICONST*q/12, x=8*std::cos(a), y=8*std::sin(a);
        if (m.contains(x,y)) ++covered;
    }
    TASK_CHECK(covered>=10);
    // outside the largest radius nothing is ink
    TASK_CHECK(!m.contains(10,0) && !m.contains(0,10));
    return 0;
}

int sweep_changing_axes() {
    NibKnot k[]={{0,0,2,8,0.0},{12,0,7,1.5,1.2}};
    double eps=0.02;
    NibMesh m=microgl::tessellate_nib_stroke(k,2,identity_d(),eps);
    TASK_CHECK(m.boundary_deviation <= eps);
    int bad=confident_mismatches(m,k,2,identity_d(),-4,16,-10,10,0.25,3*eps);
    TASK_CHECK(bad==0);
    return 0;
}

int sweep_affine_transforms() {
    // rotation + non-uniform scale + shear + mirror in one matrix
    matrix_3x3<double> m;
    m(0,0)= 0.8; m(0,1)= 0.5; m(0,2)= 30;
    m(1,0)=-0.35; m(1,1)=-1.1; m(1,2)= 20;
    NibKnot k[]={{-8,-4,5,1.2,0.2},{10,6,4,2.0,2.4}};
    double eps=0.02;
    NibMesh mesh=microgl::tessellate_nib_stroke(k,2,m,eps);
    TASK_CHECK(mesh.boundary_deviation <= eps);
    int bad=confident_mismatches(mesh,k,2,m,10,50,0,36,0.3,3*eps);
    TASK_CHECK(bad==0);
    return 0;
}

int sweep_tolerance_scales_subdivision() {
    NibKnot k[]={{0,0,6,1.0,0.0},{16,0,6,1.0,2.0*PICONST}};
    NibMesh coarse=microgl::tessellate_nib_stroke(k,2,identity_d(),1.0/8);
    NibMesh fine  =microgl::tessellate_nib_stroke(k,2,identity_d(),1.0/1024);
    TASK_CHECK(fine.vertices.size() > coarse.vertices.size());
    TASK_CHECK(coarse.boundary_deviation <= 1.0/8);
    TASK_CHECK(fine.boundary_deviation  <= 1.0/1024);
    return 0;
}

// ============================ union group ============================

int union_triangles_non_overlapping() {
    NibKnot k[]={{0,0,5,2,0.3},{20,4,5,2,1.4}};
    NibMesh m=microgl::tessellate_nib_stroke(k,2,identity_d(),0.02);
    int overlaps=0;
    std::size_t T=m.indices.size()/3;
    for (double x=-8;x<=30;x+=0.3) for (double y=-8;y<=12;y+=0.3) {
        int c=0;
        for (std::size_t t=0;t<T;++t)
            if (tri_contains({x,y},
                    m.vertices[m.indices[3*t]],
                    m.vertices[m.indices[3*t+1]],
                    m.vertices[m.indices[3*t+2]])) ++c;
        if (c>1) ++overlaps;
    }
    TASK_CHECK(overlaps==0);
    TASK_CHECK(T>=2);
    return 0;
}

int union_split_invariance() {
    // splitting an interpolated segment at its midpoint knot must not change
    // the coverage outside the epsilon error band.
    NibKnot a[]={{0,0,4,2,0.0},{20,0,3,3,3.0}};
    NibKnot b[]={{0,0,4,2,0.0},{10,0,3.5,2.5,1.5},{20,0,3,3,3.0}};
    double eps=0.02;
    NibMesh ma=microgl::tessellate_nib_stroke(a,2,identity_d(),eps);
    NibMesh mb=microgl::tessellate_nib_stroke(b,3,identity_d(),eps);
    int bad=0;
    for (double x=-6;x<=26;x+=0.25) for (double y=-6;y<=6;y+=0.25) {
        int c=ref_confident(a,2,identity_d(),x,y,3*eps);
        if (c==0) continue;
        bool want=(c>0);
        if (ma.contains(x,y)!=want || mb.contains(x,y)!=want) ++bad;
    }
    TASK_CHECK(bad==0);
    return 0;
}

int union_self_intersection_and_reversal() {
    // continuous figure-eight: the stroke crosses itself and yields two lobes
    NibKnot eight[]={{-10,0,1.4,1.4,0},{0,7,1.4,1.4,0.5},{10,0,1.4,1.4,1.0},
                     {0,-7,1.4,1.4,1.5},{-10,0,1.4,1.4,2.0}};
    NibMesh m=microgl::tessellate_nib_stroke(eight,5,identity_d(),0.02);
    TASK_CHECK(m.boundary_deviation <= 0.02);
    TASK_CHECK(m.ring_count()>=2);                 // two lobe boundaries
    TASK_CHECK(m.contains(-10,0) && m.contains(10,0));   // knot centers ink
    TASK_CHECK(!m.contains(0,9) && !m.contains(0,-9));   // exterior
    TASK_CHECK(confident_mismatches(m,eight,5,identity_d(),
                                    -13,13,-10,10,0.4,0.3)==0);

    // direction reversal along a line: go right, then come back. the union is
    // one capsule and the reverse leg must not erase or double the ink.
    NibKnot rev[]={{0,0,1.6,1.0,0.0},{14,0,1.6,1.0,0.5},{0,0,1.6,1.0,1.0}};
    NibMesh mr=microgl::tessellate_nib_stroke(rev,3,identity_d(),0.02);
    TASK_CHECK(mr.boundary_deviation <= 0.02);
    TASK_CHECK(mr.contains(2,0) && mr.contains(12,0));   // both halves inked
    TASK_CHECK(mr.ring_count()==1);                       // merged, no hole/gap
    TASK_CHECK(confident_mismatches(mr,rev,3,identity_d(),
                                    -4,18,-4,4,0.4,0.3)==0);
    return 0;
}

int union_hole_is_preserved() {
    // closed square loop of a thin nib encloses a hole
    NibKnot k[]={{0,0,0.6,0.6,0},{12,0,0.6,0.6,0},{12,12,0.6,0.6,0},
                 {0,12,0.6,0.6,0},{0,0,0.6,0.6,0}};
    NibMesh m=microgl::tessellate_nib_stroke(k,5,identity_d(),0.02);
    // at least one outer (CCW) ring and one hole (CW) ring
    int outer=0, hole=0;
    for (const auto &r : m.rings) {
        double a=ring_signed_area2(r);
        if (a>0) ++outer; else if (a<0) ++hole;
    }
    TASK_CHECK(outer>=1 && hole>=1);
    TASK_CHECK(!m.contains(6,6));          // hole interior
    TASK_CHECK(m.contains(0,6));           // wall
    TASK_CHECK(m.contains(6,0));           // wall
    TASK_CHECK(!m.contains(30,30));        // exterior
    return 0;
}

int union_invalid_inputs_throw() {
    auto id=identity_d();
    NibKnot good[]={{0,0,1,1,0},{2,2,1,1,0}};
    bool threw=false;
    threw=false; try { (void)microgl::tessellate_nib_stroke(good,2,id,0.0); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // epsilon too small
    threw=false; try { (void)microgl::tessellate_nib_stroke(good,2,id,1.0); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // epsilon too big
    NibKnot badaxis[]={{0,0,0.1,1,0},{2,2,1,1,0}};
    threw=false; try { (void)microgl::tessellate_nib_stroke(badaxis,2,id,0.02); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // axis below 0.25
    matrix_3x3<double> singular; singular(0,0)=0;singular(1,1)=0;singular(2,2)=1;
    threw=false; try { (void)microgl::tessellate_nib_stroke(good,2,singular,0.02); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // non-invertible matrix
    NibKnot bigangle[]={{0,0,1,1,0},{2,2,1,1,9.0*PICONST}};
    threw=false; try { (void)microgl::tessellate_nib_stroke(bigangle,2,id,0.02); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // angle span > 8pi
    threw=false; try { (void)microgl::tessellate_nib_stroke(nullptr,3,id,0.02); }
                 catch (const std::invalid_argument&){threw=true;}
    TASK_CHECK(threw);                                      // null knots
    NibMesh empty=microgl::tessellate_nib_stroke(nullptr,0,id,0.02);
    TASK_CHECK(empty.empty() && empty.ring_count()==0);    // empty draws nothing
    return 0;
}

// ============================ canvas group ============================

using Canvas = canvas<bitmap<coder::RGB888_PACKED_32>, CANVAS_OPT_64_BIT_FREE>;

// sampler that paints a deterministic coordinate pattern from normalized uv
struct PatternSampler {
    using rgba = microgl::rgba_t<8,8,8,8>;
    void sample(const int u, const int v, unsigned bits, microgl::color_t &out) const {
        // fixed-point normalized coords in [0,1]
        double fu = double(u)/(1<<bits), fv=double(v)/(1<<bits);
        out.r=microgl::channel_t(std::fmod(std::fabs(fu*255.0),256.0));
        out.g=microgl::channel_t(std::fmod(std::fabs(fv*200.0),256.0));
        out.b=microgl::channel_t(std::fmod(std::fabs((fu+fv)*128.0),256.0));
        out.a=255;
    }
};

microgl::color_t px(Canvas &c,int x,int y){ microgl::color_t v; c.getPixelColor(x,y,v); return v; }

int canvas_basic_coverage_and_union() {
    Canvas c(72,56); c.clear({255,255,255,255});
    microgl::sampling::flat_color<> black({0,0,0,255});
    NibKnot k[]={{10,28,5,1.5,0.3},{62,28,5,1.5,1.3}};
    auto mf=matrix_3x3<float>::identity();
    c.drawNibStroke(black,k,2,mf,0.02,255, 0.f,0.f,72.f,56.f);
    // deep interior is solid black despite many overlapping triangles
    TASK_CHECK(px(c,36,28).r==0 && px(c,36,28).g==0 && px(c,36,28).b==0);
    // exterior untouched
    TASK_CHECK(px(c,2,2).r==255);
    // painting twice leaves solid interior black (no extra darkening possible)
    c.drawNibStroke(black,k,2,mf,0.02,255, 0.f,0.f,72.f,56.f);
    TASK_CHECK(px(c,36,28).r==0);
    return 0;
}

int canvas_clip_rect() {
    Canvas c(72,56); c.clear({255,255,255,255});
    microgl::sampling::flat_color<> black({0,0,0,255});
    NibKnot k[]={{10,28,5,1.5,0.3},{62,28,5,1.5,1.3}};
    auto mf=matrix_3x3<float>::identity();
    c.updateClipRect(0,0,24,56);
    c.drawNibStroke(black,k,2,mf,0.02,255, 0.f,0.f,72.f,56.f);
    TASK_CHECK(px(c,12,28).r==0);     // inside clip, inside stroke
    TASK_CHECK(px(c,40,28).r==255);   // outside clip must stay white
    return 0;
}

int canvas_sampler_coordinates() {
    Canvas c(64,64); c.clear({255,255,255,255});
    PatternSampler samp;
    NibKnot k[]={{8,32,6,3,0.0},{56,32,6,3,0.0}};
    auto mf=matrix_3x3<float>::identity();
    // user-space sampling rect maps device p directly to normalized coords
    c.drawNibStroke(samp,k,2,mf,0.02,255, 0.f,0.f,64.f,64.f);
    microgl::color_t v=px(c,32,32);
    double fu=32.0/64, fv=32.0/64;
    int er=int(std::fmod(fu*255.0,256.0));
    int eg=int(std::fmod(fv*200.0,256.0));
    int eb=int(std::fmod((fu+fv)*128.0,256.0));
    TASK_CHECK(std::fabs(int(v.r)-er)<=2);
    TASK_CHECK(std::fabs(int(v.g)-eg)<=2);
    TASK_CHECK(std::fabs(int(v.b)-eb)<=2);
    return 0;
}

int canvas_semitransparent_self_intersection() {
    Canvas c(64,64); c.clear({255,255,255,255});
    microgl::sampling::flat_color<> red({255,0,0,128});
    // crossing strokes share a region; the union is tested once per subsample
    NibKnot k[]={{8,8,3,3,0},{56,56,3,3,0},{8,56,3,3,0.5},{56,8,3,3,1.0}};
    auto mf=matrix_3x3<float>::identity();
    c.drawNibStroke(red,k,4,mf,0.02,255, 0.f,0.f,64.f,64.f);
    microgl::color_t v=px(c,32,32);
    // source-over of premultiplied average: a=128/255 ~= 0.502 over white
    // r = a*255 + (1-a)*255, g=b=(1-a)*255
    int expected_bg=int(255.0*(1.0-128.0/255.0)+0.5);
    TASK_CHECK(v.r>=250);
    TASK_CHECK(std::fabs(int(v.g)-expected_bg)<=2);
    TASK_CHECK(std::fabs(int(v.b)-expected_bg)<=2);
    TASK_CHECK(v.a==255);
    return 0;
}

int canvas_opacity_and_multiply() {
    const int W=64,H=64;
    // Multiply on a gray backdrop with a green source
    Canvas c(W,H); c.clear({128,128,128,255});
    microgl::sampling::flat_color<> green({0,255,0,255});
    NibKnot k[]={{10,32,5,2,0},{54,32,5,2,0}};
    auto mf=matrix_3x3<float>::identity();
    c.drawNibStroke<blendmode::Multiply<>,
                    microgl::porterduff::FastSourceOverOnOpaque>
            (green,k,2,mf,0.02,255, 0.f,0.f,(float)W,(float)H);
    microgl::color_t v=px(c,32,32);
    // fully covered: r=128*0/255=0, g=128*255/255=128, b=128*0/255=0
    TASK_CHECK(std::fabs(int(v.r)-0)<=2);
    TASK_CHECK(std::fabs(int(v.g)-128)<=2);
    TASK_CHECK(std::fabs(int(v.b)-0)<=2);

    // opacity scales a single time: half opacity normal source-over
    Canvas c2(W,H); c2.clear({255,255,255,255});
    microgl::sampling::flat_color<> black({0,0,0,255});
    c2.drawNibStroke(black,k,2,mf,0.02,128, 0.f,0.f,(float)W,(float)H);
    microgl::color_t w=px(c2,32,32);
    int expect=int(255.0*(1.0-128.0/255.0)+0.5);
    TASK_CHECK(std::fabs(int(w.r)-expect)<=2);
    TASK_CHECK(std::fabs(int(w.g)-expect)<=2);
    TASK_CHECK(std::fabs(int(w.b)-expect)<=2);
    return 0;
}

int canvas_offcanvas_sampler_unchanged() {
    // geometry placed mostly off-canvas must still sample only where covered,
    // and exterior pixels keep the cleared color (no stray sampler writes).
    Canvas c(40,40); c.clear({20,20,20,255});
    PatternSampler samp;
    NibKnot k[]={{100,100,8,4,0},{160,100,8,4,0}};
    auto mf=matrix_3x3<float>::identity();
    c.drawNibStroke(samp,k,2,mf,0.02,255, 0.f,0.f,200.f,200.f);
    bool all_backdrop=true;
    for (int y=0;y<40;++y) for (int x=0;x<40;++x) {
        microgl::color_t v=px(c,x,y);
        if (!(v.r==20&&v.g==20&&v.b==20)) all_backdrop=false;
    }
    TASK_CHECK(all_backdrop);
    return 0;
}

// ============================ registration ============================

} // namespace

const task_case task_cases[] = {
    {"sweep","single_ellipse",sweep_single_ellipse},
    {"sweep","capsule",sweep_capsule},
    {"sweep","multi_turn_angle",sweep_multi_turn_angle},
    {"sweep","changing_axes",sweep_changing_axes},
    {"sweep","affine_transforms",sweep_affine_transforms},
    {"sweep","tolerance_scales_subdivision",sweep_tolerance_scales_subdivision},
    {"union","triangles_non_overlapping",union_triangles_non_overlapping},
    {"union","split_invariance",union_split_invariance},
    {"union","self_intersection_reversal",union_self_intersection_and_reversal},
    {"union","hole_preserved",union_hole_is_preserved},
    {"union","invalid_inputs_throw",union_invalid_inputs_throw},
    {"canvas","basic_coverage_union",canvas_basic_coverage_and_union},
    {"canvas","clip_rect",canvas_clip_rect},
    {"canvas","sampler_coordinates",canvas_sampler_coordinates},
    {"canvas","semitransparent_self_intersection",canvas_semitransparent_self_intersection},
    {"canvas","opacity_multiply",canvas_opacity_and_multiply},
    {"canvas","offcanvas_sampler",canvas_offcanvas_sampler_unchanged},
};
const size_t task_case_count = sizeof(task_cases)/sizeof(task_cases[0]);
