#include <OpenMesh/Core/Mesh/TriMesh_ArrayKernelT.hh>
#include <OpenMesh/Tools/Geodesic/ExactGeodesicT.hh>
#include <cstdio>
#include <cmath>
#include <vector>
#include <array>
#include <queue>
#include <map>
#include <string>
#include <limits>

struct DT : OpenMesh::DefaultTraits { typedef OpenMesh::Vec3d Point; typedef OpenMesh::Vec3d Normal; };
using Mesh = OpenMesh::TriMesh_ArrayKernelT<DT>;
using Geo = OpenMesh::Geodesic::ExactGeodesicT<Mesh>;
using VH = Mesh::VertexHandle; using FH = Mesh::FaceHandle;

static int failures = 0;
#define CHECK(cond) do { if(!(cond)){ printf("CHECK FAIL %s:%d %s\n",__FILE__,__LINE__,#cond); ++failures; } } while(0)

static OpenMesh::Vec3d spPos(const Mesh& m, const Geo::SurfacePoint& sp) {
    auto it = m.cfv_iter(sp.face);
    auto p0 = m.point(*it); ++it; auto p1 = m.point(*it); ++it; auto p2 = m.point(*it);
    return p0*sp.bary[0] + p1*sp.bary[1] + p2*sp.bary[2];
}

static void validatePath(const Mesh& m, const std::vector<Geo::SurfacePoint>& path, double len,
                         double expectLen, const char* tag, double tol=1e-7) {
    CHECK(path.size()>=1);
    double sum=0; double maxDup=0; int badAdj=0;
    for (size_t i=0;i+1<path.size();++i) {
        auto a=spPos(m,path[i]); auto b=spPos(m,path[i+1]);
        double d=(a-b).norm(); sum+=d;
        bool sameFace = path[i].face==path[i+1].face;
        if(!sameFace){ if(d>maxDup)maxDup=d; if(d>1e-8){++badAdj; printf("[%s] bad dup adj i=%zu d=%.3e f=%d/%d\n",tag,i,d,path[i].face.idx(),path[i+1].face.idx());} }
    }
    printf("[%s] n=%zu sum=%.12f ret=%.12f expect=%.12f maxDup=%.2e badAdj=%d win=%zu\n",
           tag,path.size(),sum,len,expectLen,maxDup,badAdj,0);
    CHECK(badAdj==0);
    CHECK(fabs(sum-len)<1e-9);
    CHECK(fabs(len-expectLen)<tol);
    CHECK(maxDup<=1e-8);
}

static std::vector<double> edgeDijkstra(const Mesh& m, VH src) {
    int n=m.n_vertices();
    std::vector<double> D(n, 1e100);
    struct E{int to;double w;};
    std::vector<std::vector<E>> adj(n);
    for (auto e=m.edges_begin(); e!=m.edges_end(); ++e) {
        auto h0=m.halfedge_handle(*e,0);
        int a=m.from_vertex_handle(h0).idx(), b=m.to_vertex_handle(h0).idx();
        double w=(m.point(VH(a))-m.point(VH(b))).norm();
        adj[a].push_back({b,w}); adj[b].push_back({a,w});
    }
    std::priority_queue<std::pair<double,int>, std::vector<std::pair<double,int>>, std::greater<std::pair<double,int>>> pq;
    D[src.idx()]=0; pq.push({0,src.idx()});
    while(!pq.empty()){ auto top=pq.top();pq.pop(); double d=top.first; int v=top.second; if(d>D[v]+1e-15)continue;
        for(auto&e:adj[v]) if(D[e.to]>d+e.w){D[e.to]=d+e.w;pq.push({D[e.to],e.to});} }
    return D;
}

static Mesh buildGrid(int W,int H,double cell,bool flip) {
    Mesh m;
    std::vector<std::vector<VH>> g(W+1, std::vector<VH>(H+1));
    for(int i=0;i<=W;++i) for(int j=0;j<=H;++j) g[i][j]=m.add_vertex(Mesh::Point(i*cell,j*cell,0));
    for(int i=0;i<W;++i) for(int j=0;j<H;++j){
        VH a=g[i][j],b=g[i+1][j],c=g[i+1][j+1],d=g[i][j+1];
        if(!flip){ m.add_face(a,b,c); m.add_face(a,c,d); }
        else { m.add_face(a,b,d); m.add_face(b,c,d); }
    }
    return m;
}

static Mesh buildFolded(double phiDeg, VH* SOut, VH* TOut, FH* targetFace) {
    Mesh m;
    double ph=phiDeg*M_PI/180.0, c=cos(ph), s=sin(ph);
    VH A0=m.add_vertex(Mesh::Point(0,0,0));
    VH A1=m.add_vertex(Mesh::Point(2,0,0));
    VH A2=m.add_vertex(Mesh::Point(2,1,0));
    VH A3=m.add_vertex(Mesh::Point(0,1,0));
    m.add_face(A0,A1,A2); m.add_face(A0,A2,A3);
    VH B0=m.add_vertex(Mesh::Point(2+2*c,0,-2*s));
    VH B1=m.add_vertex(Mesh::Point(2+2*c,1,-2*s));
    FH fB1=m.add_face(A1,B0,B1);
    FH fB2=m.add_face(A1,B1,A2);
    *SOut=A0; *TOut=B1; if(targetFace)*targetFace=fB2;
    return m;
}

static Mesh buildHole(VH* SOut, VH* TOut, std::map<std::string,VH>* corners) {
    Mesh m; double O=2.0, h=0.6;
    VH OBL=m.add_vertex(Mesh::Point(-O,-O,0)); VH OBR=m.add_vertex(Mesh::Point(O,-O,0));
    VH OTR=m.add_vertex(Mesh::Point(O,O,0));   VH OTL=m.add_vertex(Mesh::Point(-O,O,0));
    VH IBL=m.add_vertex(Mesh::Point(-h,-h,0)); VH IBR=m.add_vertex(Mesh::Point(h,-h,0));
    VH ITR=m.add_vertex(Mesh::Point(h,h,0));   VH ITL=m.add_vertex(Mesh::Point(-h,h,0));
    m.add_face(OBL,OBR,IBL); m.add_face(OBR,IBR,IBL);
    m.add_face(OBR,OTR,IBR); m.add_face(OTR,ITR,IBR);
    m.add_face(OTR,OTL,ITR); m.add_face(OTL,ITL,ITR);
    m.add_face(OTL,OBL,ITL); m.add_face(OBL,IBL,ITL);
    *SOut=OBL; *TOut=OTR;
    if(corners){ (*corners)["IBL"]=IBL;(*corners)["IBR"]=IBR;(*corners)["ITR"]=ITR;(*corners)["ITL"]=ITL;
                 (*corners)["OBL"]=OBL;(*corners)["OBR"]=OBR;(*corners)["OTR"]=OTR;(*corners)["OTL"]=OTL; }
    return m;
}

static Mesh buildSaddle(VH* SOut, VH* TOut, VH* OOut) {
    Mesh m; int K=6; double alpha=80.0*M_PI/180.0;
    VH O=m.add_vertex(Mesh::Point(0,0,0));
    std::vector<VH> R(K);
    for(int i=0;i<K;++i){ double th=i*alpha; R[i]=m.add_vertex(Mesh::Point(cos(th),sin(th),0)); }
    for(int i=0;i<K;++i) m.add_face(O,R[i],R[(i+1)%K]);
    *OOut=O; *SOut=R[0]; *TOut=R[3];
    return m;
}

// segment (x1,y1)-(x2,y2) intersects open rectangle (-h,h)^2 with positive length
static bool segHitsOpenHole(double x1,double y1,double x2,double y2,double h) {
    double dx=x2-x1, dy=y2-y1;
    double t0=0.0,t1=1.0;
    double p[4]={-dx,dx,-dy,dy};
    double q[4]={x1+h, h-x1, y1+h, h-y1}; // inequalities: x1+t dx > -h -> -dx t < x1+h ... use Liang barsky
    // Liang-Barsky for closed rect [-h,h]:
    double P[4]={-dx, dx, -dy, dy};
    double Q[4]={x1+h, h-x1, y1+h, h-y1}; // P_i*t <= Q_i
    double lo=0.0, hi=1.0;
    for(int i=0;i<4;++i){
        if(fabs(P[i])<1e-15){ if(Q[i]<0) return false; }
        else { double r=Q[i]/P[i]; if(P[i]<0){ if(r>hi) return false; lo=std::max(lo,r);} else { if(r<lo) return false; hi=std::min(hi,r);} }
    }
    if(lo>=hi) return false;
    // check interior overlap: midpoint of clipped interval strictly inside
    double tm=0.5*(lo+hi);
    double xm=x1+tm*dx, ym=y1+tm*dy;
    return fabs(xm)<h-1e-12 && fabs(ym)<h-1e-12;
}

static double holeVisibilityDist(const std::map<std::string,VH>& c, const Mesh& m, VH s, VH t) {
    std::vector<std::string> names={"OBL","OBR","OTR","OTL","IBL","IBR","ITR","ITL"};
    std::map<int,int> idx; std::vector<VH> vs;
    for(auto& nm:names){ VH v=c.at(nm); idx[v.idx()]=vs.size(); vs.push_back(v); }
    int N=vs.size();
    std::vector<double> D(N,1e100);
    int si=idx[s.idx()], ti=idx[t.idx()];
    D[si]=0;
    std::priority_queue<std::pair<double,int>,std::vector<std::pair<double,int>>,std::greater<std::pair<double,int>>> pq;
    pq.push({0,si});
    auto xy=[&](VH v){ auto p=m.point(v); return std::pair<double,double>(p[0],p[1]); };
    while(!pq.empty()){ auto top=pq.top();pq.pop(); double d=top.first;int u=top.second; if(d>D[u]+1e-15)continue;
        for(int w=0;w<N;++w){ if(w==u)continue; auto pu=xy(vs[u]); auto pw=xy(vs[w]);
            if(segHitsOpenHole(pu.first,pu.second,pw.first,pw.second,0.6)) continue;
            double wd=hypot(pw.first-pu.first,pw.second-pu.second);
            if(D[w]>d+wd){D[w]=d+wd;pq.push({D[w],w});} } }
    return D[ti];
}

int main() {
    // ---- A: planar grid diagonal invariance + edge graph gap + traces ----
    {
        Mesh mA=buildGrid(4,2,1.0,false);
        Mesh mB=buildGrid(4,2,1.0,true);
        Geo gA(mA), gB(mB);
        VH sA=mA.vertex_handle(0), sB=mB.vertex_handle(0);
        CHECK(gA.solve(sA)); CHECK(gB.solve(sB));
        auto eD=edgeDijkstra(mA,sA);
        int n=mA.n_vertices();
        double maxErrA=0, maxDiagDiff=0, maxEdgeGap=0; int gapV=-1;
        for(int idx=0;idx<n;++idx){
            VH v=mA.vertex_handle(idx);
            double px=mA.point(v)[0], py=mA.point(v)[1];
            double eu=sqrt(px*px+py*py);
            double dA=gA.distance(v), dB=gB.distance(mB.vertex_handle(idx));
            maxErrA=std::max(maxErrA,fabs(dA-eu));
            maxDiagDiff=std::max(maxDiagDiff,fabs(dA-dB));
            if(eD[idx]-dA>maxEdgeGap){ maxEdgeGap=eD[idx]-dA; gapV=idx; }
        }
        printf("[grid] maxEuclidErr=%.2e maxDiagDiff=%.2e maxEdgeGap=%.6f v%d eD=%.4f geo=%.4f winA=%zu\n",
               maxErrA,maxDiagDiff,maxEdgeGap,gapV,gapV>=0?eD[gapV]:0,gapV>=0?gA.distance(mA.vertex_handle(gapV)):0,gA.debugWindowCount());
        CHECK(maxErrA<1e-9); CHECK(maxDiagDiff<1e-9); CHECK(maxEdgeGap>1e-6);
        // trace centroid of first face in each mesh -> euclid from origin
        for(int variant=0;variant<2;++variant){
            Mesh& m = variant?mB:mA; Geo& g = variant?gB:gA;
            FH f0=*m.faces_begin();
            std::array<double,3> b{{1.0/3,1.0/3,1.0/3}};
            std::vector<Geo::SurfacePoint> path; double len=-1;
            bool ok=g.trace(f0,b,path,len);
            CHECK(ok);
            auto it=m.cfv_iter(f0); VH a=*it;++it;VH bb=*it;++it;VH cc=*it;
            auto pa=m.point(a),pb=m.point(bb),pc=m.point(cc);
            OpenMesh::Vec3d q=pa*(1.0/3)+pb*(1.0/3)+pc*(1.0/3);
            double expect=sqrt(q[0]*q[0]+q[1]*q[1]+q[2]*q[2]);
            char tag[32]; snprintf(tag,sizeof tag,"grid-centroid-v%d",variant);
            validatePath(m,path,len,expect,tag);
            CHECK(path[0].face==f0);
        }
    }

    // ---- B: folded strip analytic ----
    for(double phi : {30.0, 60.0, 90.0}) {
        VH S,T; FH tf;
        Mesh m=buildFolded(phi,&S,&T,&tf);
        Geo g(m); CHECK(g.solve(S));
        double expectT=sqrt(17.0);
        double dT=g.distance(T);
        printf("[fold phi=%.0f] d(T)=%.12f expect sqrt17=%.12f win=%zu\n",phi,dT,expectT,g.debugWindowCount());
        CHECK(fabs(dT-expectT)<1e-8);
        std::array<double,3> b{{1.0/3,1.0/3,1.0/3}};
        std::vector<Geo::SurfacePoint> path; double len=-1;
        CHECK(g.trace(tf,b,path,len));
        double expectQ=sqrt(68.0)/3.0;
        char tag[32]; snprintf(tag,sizeof tag,"fold-centroid-%.0f",phi);
        validatePath(m,path,len,expectQ,tag,1e-7);
        // trace T itself as bary (0,0,1) in fB2=(A1,B1,A2): T=B1 is v[1] of fB2
        FH fB2=tf;
        std::array<double,3> bT{{0.0,1.0,0.0}};
        std::vector<Geo::SurfacePoint> pT; double lT=-1;
        CHECK(g.trace(fB2,bT,pT,lT));
        validatePath(m,pT,lT,expectT,"fold-target-vertex",1e-7);
        for(auto& sp:pT){ auto p=spPos(m,sp); printf("   FT rec face=%d bary=(%.6f,%.6f,%.6f) pos=(%.9f,%.9f,%.9f)\n",sp.face.idx(),sp.bary[0],sp.bary[1],sp.bary[2],p[0],p[1],p[2]); }
    }

    // ---- C: hole detour vs planar visibility reference ----
    {
        VH S,T; std::map<std::string,VH> c;
        Mesh m=buildHole(&S,&T,&c);
        Geo g(m); CHECK(g.solve(S));
        double ref=holeVisibilityDist(c,m,S,T);
        double dT=g.distance(T);
        auto eD=edgeDijkstra(m,S);
        printf("[hole] geo d(O_BL->O_TR)=%.12f visibilityRef=%.12f edgeDijkstra=%.12f win=%zu\n",dT,ref,eD[T.idx()],g.debugWindowCount());
        CHECK(fabs(dT-ref)<1e-8);
        CHECK(dT <= eD[T.idx()] + 1e-9);
        // trace target O_TR as bary in one adjacent face: find a face containing OTR
        FH tf;
        for(auto f=m.faces_begin();f!=m.faces_end();++f){ auto it=m.cfv_iter(*f); int cnt=0; bool has=false; VH hv[3];
            for(;it.is_valid();++it){ hv[cnt++]=*it; if((*it).idx()==T.idx())has=true; }
            if(has){ tf=*f; std::array<double,3> b{{0,0,0}}; for(int k=0;k<3;++k) if(hv[k].idx()==T.idx()) b[k]=1;
                std::vector<Geo::SurfacePoint> path; double len=-1;
                CHECK(g.trace(tf,b,path,len));
                validatePath(m,path,len,ref,"hole-trace",1e-7);
                for(auto& sp:path){ auto p=spPos(m,sp); printf("   HOLE rec face=%d bary=(%.6f,%.6f,%.6f) pos=(%.6f,%.6f,%.6f)\n",sp.face.idx(),sp.bary[0],sp.bary[1],sp.bary[2],p[0],p[1],p[2]); }
                // path should pass near a hole corner
                bool nearCorner=false;
                for(auto& sp:path){ auto p=spPos(m,sp); for(auto& nm:{"IBL","IBR","ITR","ITL"}){ auto hp=m.point(c[nm]); if((p-hp).norm()<1e-6) nearCorner=true; } }
                printf("[hole] path passes hole corner: %d n=%zu\n",nearCorner,path.size());
                CHECK(nearCorner);
                break;
            }
        }
    }

    // ---- D: saddle fan ----
    {
        VH S,T,O; Mesh m=buildSaddle(&S,&T,&O);
        Geo g(m); CHECK(g.solve(S));
        double dT=g.distance(T);
        printf("[saddle] d(R0->R3)=%.12f expect 2.0 win=%zu\n",dT,g.debugWindowCount());
        CHECK(fabs(dT-2.0)<1e-8);
        // trace R3 as vertex of face t2=(O,R2,R3): face index? faces added t0..t5 in order; t2 handle idx 2
        FH ft2=FH(2);
        std::array<double,3> b{{0.0,0.0,1.0}}; // add_face(O,R2,R3): order O,R2,R3 -> R3 is v[2]
        std::vector<Geo::SurfacePoint> path; double len=-1;
        CHECK(g.trace(ft2,b,path,len));
        validatePath(m,path,len,2.0,"saddle-trace",1e-7);
        bool viaO=false;
        for(auto& sp:path){ auto p=spPos(m,sp); if((p-m.point(O)).norm()<1e-6) viaO=true; }
        printf("[saddle] trace via O: %d n=%zu\n",viaO,path.size());
        CHECK(viaO);
    }

    // ---- E: disconnected components + invalid source + re-solve ----
    {
        Mesh m;
        auto a=m.add_vertex(Mesh::Point(0,0,0)); auto b=m.add_vertex(Mesh::Point(1,0,0)); auto c=m.add_vertex(Mesh::Point(0,1,0));
        auto fA=m.add_face(a,b,c);
        auto d=m.add_vertex(Mesh::Point(10,10,0)); auto e=m.add_vertex(Mesh::Point(11,10,0)); auto f=m.add_vertex(Mesh::Point(10,11,0));
        auto fB=m.add_face(d,e,f);
        Geo g(m);
        CHECK(g.solve(a));
        CHECK(g.distance(a)==0.0);
        CHECK(fabs(g.distance(b)-1.0)<1e-12);
        CHECK(std::isinf(g.distance(d)));
        // trace in component B -> false, out untouched
        std::vector<Geo::SurfacePoint> sentinel(1); sentinel[0].face=FH(-7);
        double sentLen=12345.0;
        std::vector<Geo::SurfacePoint> out=sentinel; double len=sentLen;
        std::array<double,3> bb{{1,0,0}};
        bool tr=g.trace(fB,bb,out,len);
        printf("[disco] trace B returned %d outSize=%zu len=%.1f sentinelFace=%d\n",tr,out.size(),len, out.empty()? -999: out[0].face.idx());
        CHECK(!tr);
        CHECK(out.size()==1 && out[0].face.idx()==-7);
        CHECK(len==sentLen);
        // invalid source -> false, old solution intact
        CHECK(!g.solve(VH(9999)));
        CHECK(fabs(g.distance(b)-1.0)<1e-12);
        // re-solve from d (component B)
        CHECK(g.solve(d));
        CHECK(g.distance(d)==0.0);
        CHECK(fabs(g.distance(e)-1.0)<1e-12);
        CHECK(std::isinf(g.distance(a)));
        std::vector<Geo::SurfacePoint> p; double l=-1;
        std::array<double,3> bE{{0.0,1.0,0.0}}; // e is v[1] of fB=(d,e,f)
        CHECK(g.trace(fB,bE,p,l));
        validatePath(m,p,l,1.0,"disco-resolve-B");
        // solve a again -> no stale windows
        CHECK(g.solve(a));
        CHECK(fabs(g.distance(c)-1.0)<1e-12);
        CHECK(std::isinf(g.distance(d)));
    }

    // ---- F: exception contract ----
    {
        Mesh m=buildGrid(2,2,1,false);
        Geo g(m);
        bool threw=false;
        try{ g.distance(VH(0)); }catch(const std::logic_error&){ threw=true; }
        CHECK(threw);
        threw=false;
        try{ std::vector<Geo::SurfacePoint> p; double l; g.trace(FH(0),std::array<double,3>{{1,0,0}},p,l); }catch(const std::logic_error&){ threw=true; }
        CHECK(threw);
        CHECK(g.solve(m.vertex_handle(0)));
        threw=false;
        try{ g.distance(VH(12345)); }catch(const std::invalid_argument&){ threw=true; }
        CHECK(threw);
        threw=false;
        try{ std::vector<Geo::SurfacePoint> p; double l; g.trace(FH(12345),std::array<double,3>{{1,0,0}},p,l); }catch(const std::invalid_argument&){ threw=true; }
        CHECK(threw);
        threw=false;
        try{ std::vector<Geo::SurfacePoint> p; double l; g.trace(FH(0),std::array<double,3>{{0.5,0.5,0.5}},p,l); }catch(const std::invalid_argument&){ threw=true; }
        CHECK(threw);
        threw=false;
        try{ std::vector<Geo::SurfacePoint> p; double l; g.trace(FH(0),std::array<double,3>{{1,1,0}},p,l); }catch(const std::invalid_argument&){ threw=true; }
        CHECK(threw);
        // construction failures
        bool ctorThrew=false;
        try{ Mesh bad; auto x=bad.add_vertex(Mesh::Point(0,0,0)); auto y=bad.add_vertex(Mesh::Point(1,0,0)); auto z=bad.add_vertex(Mesh::Point(0,0,0)); bad.add_face(x,y,z); Geo gb(bad); }
        catch(const std::invalid_argument&){ ctorThrew=true; }
        CHECK(ctorThrew);
        ctorThrew=false;
        try{ Mesh bad; auto x=bad.add_vertex(Mesh::Point(0,0,0)); auto y=bad.add_vertex(Mesh::Point(1,0,0)); auto z=bad.add_vertex(Mesh::Point(0,1,0));
             auto w=bad.add_vertex(Mesh::Point(std::numeric_limits<double>::quiet_NaN(),0,0)); bad.add_face(x,y,z); (void)w; Geo gb(bad); }
        catch(const std::invalid_argument&){ ctorThrew=true; }
        CHECK(ctorThrew);
    }

    printf("ALL_SCRATCH failures=%d\n", failures);
    return failures?1:0;
}
