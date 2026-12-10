// Standalone FD experiment harness (no QuantLib dependency).
// Replicates the quantlib-fd 1-D BS path (asinh concentrating mesher,
// cell-averaged log inner values, CN/Douglas tridiagonal rollback, cubic
// spline interpolation at spot) and adds variants: Rannacher start-up,
// term-vol references via a high-resolution FD run.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using Real = double;
using Size = size_t;

static Real invNormal(Real p) { // Acklam
    static const Real a[] = {-3.969683028665376e+01, 2.209460984245205e+02,
        -2.759285104469687e+02, 1.383577518672690e+02, -3.066479806614716e+01,
        2.506628277459239e+00};
    static const Real b[] = {-55.47609879822406, 161.5858368580409,
        -155.6989798598866, 66.80131188771972, -13.28068155288572};
    static const Real c[] = {-7.784894002430293e-03, -3.223964580411365e-01,
        -2.400758277161838e+00, -2.549732539343734e+00, 4.374664141464968e+00,
        2.938163982698783e+00};
    static const Real d[] = {7.784695709041462e-03, 3.224671290700398e-01,
        2.445134137142996e+00, 3.754408661907416e+00};
    const Real plow = 0.02425, phigh = 1 - plow; Real q;
    if (p < plow) {
        q = std::sqrt(-2*std::log(p));
        return (((((c[0]*q+c[1])*q+c[2])*q+c[3])*q+c[4])*q+c[5]) /
               ((((d[0]*q+d[1])*q+d[2])*q+d[3])*q+1);
    }
    if (p <= phigh) {
        q = p - 0.5; const Real r = q*q;
        return (((((a[0]*r+a[1])*r+a[2])*r+a[3])*r+a[4])*r+a[5])*q /
               (((((b[0]*r+b[1])*r+b[2])*r+b[3])*r+b[4])*r+1);
    }
    q = std::sqrt(-2*std::log(1-p));
    return -(((((c[0]*q+c[1])*q+c[2])*q+c[3])*q+c[4])*q+c[5]) /
            ((((d[0]*q+d[1])*q+d[2])*q+d[3])*q+1);
}
static Real ncdf(Real x) { return 0.5*std::erfc(-x*0.70710678118654752440); }

struct Market {
    Real S, K, T;
    bool isPut;
    std::vector<Real> tKnot, variance; // total variance V(t), linear interp
    Real rConst = 0, qConst = 0;
    Real V(Real t) const {
        if (t <= tKnot.front()) return variance.front();
        if (t >= tKnot.back()) return variance.back();
        auto it = std::upper_bound(tKnot.begin(), tKnot.end(), t);
        Size j = Size(it - tKnot.begin());
        Real w = (t - tKnot[j-1]) / (tKnot[j] - tKnot[j-1]);
        return variance[j-1] + w*(variance[j]-variance[j-1]);
    }
    Real fwdVar(Real t1, Real t2) const { return (V(t2)-V(t1))/(t2-t1); }
};

struct Grid { Size n; std::vector<Real> x, dminus, dplus; };
static Grid makeGrid(const Market& m, Size n, Real eps = 0.0001, Real scale = 1.5,
                     Real cPointDensity = 0.1) {
    const Real sst = std::sqrt(m.variance.back());
    const Real nie = invNormal(1-eps);
    Real xMin = std::log(m.S) - sst*nie*scale;
    Real xMax = std::log(m.S) + sst*nie*scale;
    const Real cp = std::log(m.K);
    const Real density = cPointDensity*(xMax-xMin);
    const Real c1 = std::asinh((xMin-cp)/density), c2 = std::asinh((xMax-cp)/density);
    Grid g; g.n = n; g.x.resize(n); g.dminus.resize(n); g.dplus.resize(n);
    for (Size i=0; i<n; ++i) {
        Real li = Real(i)/(n-1);
        g.x[i] = cp + density*std::sinh(c1*(1-li)+c2*li);
    }
    g.x.front()=xMin; g.x.back()=xMax;
    for (Size i=0; i+1<n; ++i) g.dplus[i]=g.dminus[i+1]=g.x[i+1]-g.x[i];
    return g;
}

static Real payoffPoint(Real K, bool isPut, Real Sv) {
    return isPut ? std::max(K-Sv, 0.0) : std::max(Sv-K, 0.0);
}
// 128-panel composite Simpson average of the payoff over a log-price cell
static Real avgPayoff(const Market& m, Real a, Real b) {
    auto f = [&](Real xv) { return payoffPoint(m.K, m.isPut, std::exp(xv)); };
    const Size N = 128;
    const Real h = (b-a)/N;
    Real s = f(a)+f(b);
    for (Size k=1; k<N; ++k) s += (k&1 ? 4.0 : 2.0)*f(a+k*h);
    return s*h/3.0/(b-a);
}
static std::vector<Real> initialValues(const Market& m, const Grid& g) {
    std::vector<Real> v(g.n);
    for (Size i=0; i<g.n; ++i) {
        if (i==0 || i==g.n-1) v[i] = payoffPoint(m.K, m.isPut, std::exp(g.x[i]));
        else v[i] = avgPayoff(m, g.x[i]-g.dminus[i]/2, g.x[i]+g.dplus[i]/2);
    }
    return v;
}

struct TriOp { std::vector<Real> lo, di, up; };
static TriOp makeOp(Real r, Real q, Real v, const Grid& g) {
    const Size n = g.n;
    const Real mu = r - q - 0.5*v;
    TriOp L; L.lo.resize(n); L.di.resize(n); L.up.resize(n);
    for (Size i=0; i<n; ++i) {
        const Real hm = g.dminus[i], hp = g.dplus[i];
        if (i==0) {
            L.lo[i]=0; L.di[i] = -mu/hp - r; L.up[i] = mu/hp;
        } else if (i==n-1) {
            L.lo[i] = -mu/hm; L.di[i] = mu/hm - r; L.up[i]=0;
        } else {
            Real dxLo = -hp/(hm*(hm+hp)), dxDi = (hp-hm)/(hm*hp), dxUp = hm/(hp*(hm+hp));
            Real dxxLo = 2/(hm*(hm+hp)), dxxDi = -2/(hm*hp), dxxUp = 2/(hp*(hm+hp));
            L.lo[i] = mu*dxLo + 0.5*v*dxxLo;
            L.di[i] = mu*dxDi + 0.5*v*dxxDi - r;
            L.up[i] = mu*dxUp + 0.5*v*dxxUp;
        }
    }
    return L;
}

// Thomas solve of (I + a*L)x = rhs. a = -theta*dt.
// pay != nullptr -> Brennan-Schwartz projection x >= pay.
static std::vector<Real> solveBS(const TriOp& L, const std::vector<Real>& rhs, Real a,
                                 const std::vector<Real>* pay, bool isPut) {
    const Size n = L.di.size();
    std::vector<Real> cp(n), dp(n), x(n);
    if (pay == nullptr || isPut) {
        Real beta = 1.0 + a*L.di[0];
        cp[0] = a*L.up[0]/beta; dp[0] = rhs[0]/beta;
        for (Size i=1; i<n; ++i) {
            beta = (1.0 + a*L.di[i]) - a*L.lo[i]*cp[i-1];
            cp[i] = a*L.up[i]/beta;
            dp[i] = (rhs[i] - a*L.lo[i]*dp[i-1])/beta;
        }
        x[n-1] = pay ? std::max((*pay)[n-1], dp[n-1]) : dp[n-1];
        for (Size i=n-1; i-- > 0;) {
            Real val = dp[i] - cp[i]*x[i+1];
            x[i] = pay ? std::max((*pay)[i], val) : val;
        }
    } else {
        std::vector<Real> rcp(n), rdp(n), ry(n);
        Real beta = 1.0 + a*L.di[n-1];
        rcp[0] = a*L.lo[n-1]/beta; rdp[0] = rhs[n-1]/beta;
        for (Size j=1; j<n; ++j) {
            Size i = n-1-j;
            beta = (1.0 + a*L.di[i]) - a*L.up[i]*rcp[j-1];
            rcp[j] = a*L.lo[i]/beta;
            rdp[j] = (rhs[i] - a*L.up[i]*rdp[j-1])/beta;
        }
        ry[n-1] = std::max((*pay)[0], rdp[n-1]);
        for (Size j=n-1; j-- > 0;)
            ry[j] = std::max((*pay)[n-1-j], rdp[j]-rcp[j]*ry[j+1]);
        for (Size j=0; j<n; ++j) x[n-1-j] = ry[j];
    }
    return x;
}

enum ProjMode { PlainProjection, BrennanSchwartz };
static std::vector<Real> rollback(const Market& m, const Grid& g, Size steps,
                                  Real theta, Size ranSteps, ProjMode pm,
                                  bool american) {
    const Size n = g.n;
    std::vector<Real> u = initialValues(m, g);
    std::vector<Real> pay(n);
    for (Size i=0; i<n; ++i) pay[i] = payoffPoint(m.K, m.isPut, std::exp(g.x[i]));
    const Real dt = m.T/steps;
    for (Size k=0; k<steps; ++k) {
        Real t2 = m.T - k*dt, t1 = m.T - (k+1)*dt;
        Real th = k < ranSteps ? 1.0 : theta;
        TriOp L = makeOp(m.rConst, m.qConst, m.fwdVar(t1,t2), g);
        std::vector<Real> rhs(n);
        for (Size i=0; i<n; ++i)
            rhs[i] = u[i] + (1-th)*dt*(L.lo[i]*(i?u[i-1]:0.0) + L.di[i]*u[i]
                                       + L.up[i]*(i+1<n?u[i+1]:0.0));
        Real a = -th*dt;
        std::vector<Real> y;
        if (american && pm == BrennanSchwartz)
            y = solveBS(L, rhs, a, &pay, m.isPut);
        else {
            y = solveBS(L, rhs, a, nullptr, m.isPut);
            if (american) for (Size i=0; i<n; ++i) y[i] = std::max(y[i], pay[i]);
        }
        u.swap(y);
    }
    return u;
}

// natural cubic spline
static Real spline(const std::vector<Real>& xs, const std::vector<Real>& ys, Real z) {
    const Size n = xs.size();
    std::vector<Real> h(n-1), al(n,0.0), l(n), mu(n), zz(n);
    for (Size i=0; i+1<n; ++i) h[i]=xs[i+1]-xs[i];
    l[0]=1; mu[0]=0; zz[0]=0;
    for (Size i=1; i+1<n; ++i) {
        al[i] = 3*((ys[i+1]-ys[i])/h[i] - (ys[i]-ys[i-1])/h[i-1]);
        l[i] = 2*(xs[i+1]-xs[i-1]) - h[i-1]*mu[i-1];
        mu[i] = h[i]/l[i];
        zz[i] = (al[i]-h[i-1]*zz[i-1])/l[i];
    }
    l[n-1]=1; zz[n-1]=0;
    std::vector<Real> b(n), c(n), d(n); c[n-1]=0;
    for (Size j=n-2; j+1>0; --j) {
        c[j] = zz[j]-mu[j]*c[j+1];
        b[j] = (ys[j+1]-ys[j])/h[j] - h[j]*(c[j+1]+2*c[j])/3;
        d[j] = (c[j+1]-c[j])/(3*h[j]);
    }
    Size i = Size(std::upper_bound(xs.begin(), xs.end(), z)-xs.begin());
    if (i==0) i=1; if (i>=n) i=n-1;
    --i;
    Real dz = z-xs[i];
    return ys[i]+b[i]*dz+c[i]*dz*dz+d[i]*dz*dz*dz;
}

static Real crrConstVol(const Market& m, Size N, bool american) {
    const Real dt = m.T/N;
    const Real sig = std::sqrt(m.variance.back()/m.T);
    const Real uk = std::exp(sig*std::sqrt(dt)), dk = 1/uk;
    const Real growth = std::exp((m.rConst-m.qConst)*dt);
    const Real p = (growth-dk)/(uk-dk), disc = std::exp(-m.rConst*dt);
    std::vector<Real> vals(N+1);
    for (Size j=0; j<=N; ++j) {
        Real lnS = std::log(m.S) + (2*Real(j)-Real(N))*sig*std::sqrt(dt);
        vals[j] = payoffPoint(m.K, m.isPut, std::exp(lnS));
    }
    for (Size k=N-1; k+1>0; --k)
        for (Size j=0; j<=k; ++j) {
            Real cont = disc*(p*vals[j+1]+(1-p)*vals[j]);
            if (!american) { vals[j]=cont; continue; }
            Real lnS = std::log(m.S) + (2*Real(j)-Real(k))*sig*std::sqrt(dt);
            vals[j] = std::max(cont, payoffPoint(m.K, m.isPut, std::exp(lnS)));
        }
    return vals[0];
}

static Real bsAnalytic(const Market& m) {
    Real sig = std::sqrt(m.variance.back()/m.T);
    Real r=m.rConst, q=m.qConst, T=m.T, S=m.S, K=m.K;
    Real d1=(std::log(S/K)+(r-q+0.5*sig*sig)*T)/(sig*std::sqrt(T));
    Real d2=d1-sig*std::sqrt(T);
    if (m.isPut) return K*std::exp(-r*T)*ncdf(-d2) - S*std::exp(-q*T)*ncdf(-d1);
    return S*std::exp(-q*T)*ncdf(d1) - K*std::exp(-r*T)*ncdf(d2);
}

static std::vector<Market> cases() {
    std::vector<Market> v;
    v.push_back({100,100,1.0,true,{0,1},{0,0.09},0.04,0.0});          // 0
    v.push_back({85,100,0.5,true,{0,0.5},{0,0.04*0.5},0.06,0.0});      // 1
    v.push_back({100,90,1.0,false,{0,1},{0,0.0625},0.02,0.05});        // 2
    v.push_back({100,100,1.0,true,{0,1},{0,0.09},0.04,0.0});           // 3 european put
    {
        Market m{100,100,1.0,true,{0,1.0/3,2.0/3,1},{},0.04,0.0};      // 4
        Real cumVols[]={0.25,0.30,0.27};
        m.variance.resize(4); m.variance[0]=0;
        for (int j=0;j<3;++j) m.variance[j+1]=cumVols[j]*cumVols[j]*m.tKnot[j+1];
        v.push_back(m);
    }
    {
        Market m{100,90,1.0,false,{0,1.0/3,2.0/3,1},{},0.02,0.05};     // 5
        Real cumVols[]={0.25,0.30,0.27};
        m.variance.resize(4); m.variance[0]=0;
        for (int j=0;j<3;++j) m.variance[j+1]=cumVols[j]*cumVols[j]*m.tKnot[j+1];
        v.push_back(m);
    }
    v.push_back({100,90,0.25,true,{0,0.25},{0,0.5*0.5*0.25},0.03,0.0});// 6
    v.push_back({100,110,0.75,false,{0,0.75},{0,0.4*0.4*0.75},0.01,0.07}); // 7
    v.push_back({100,100,3.0,true,{0,3},{0,0.25*0.25*3},0.05,0.02});   // 8
    return v;
}

struct Variant { const char* name; Real theta; Size ran; ProjMode pm; };

#ifndef HARNESS_NO_MAIN
int main() {
    auto mks = cases();
    const Size xgs[] = {120, 200};
    const Size tgs[] = {20, 50};

    std::printf("=== references ===\n");
    std::vector<Real> ref(mks.size());
    for (Size c=0; c<mks.size(); ++c) {
        if (c <= 3 || c >= 6) {
            Real r1 = crrConstVol(mks[c], 4000, c!=3);
            Real r2 = crrConstVol(mks[c], 8000, c!=3);
            ref[c] = r2;
            std::printf("case %zu: CRR4k=%.6f CRR8k=%.6f d=%.2e%s\n", c, r1, r2,
                        std::fabs(r1-r2), c==3?" (european)":"");
            if (c==3) std::printf("         analytic=%.6f\n", bsAnalytic(mks[c]));
        } else {
            // term-vol cases: fine FD (BS-LCP + Rannacher) as reference
            Grid g = makeGrid(mks[c], 800);
            auto u = rollback(mks[c], g, 2000, 0.5, 4, BrennanSchwartz, true);
            ref[c] = spline(g.x, u, std::log(mks[c].S));
            std::printf("case %zu: fineFD(800x2000)=%.6f\n", c, ref[c]);
        }
    }

    Variant variants[] = {
        {"CN + projection (current)", 0.5, 0, PlainProjection},
        {"Rannacher2 + projection",   0.5, 2, PlainProjection},
        {"Rannacher2 + BS-LCP",       0.5, 2, BrennanSchwartz},
        {"Rannacher4 + BS-LCP",       0.5, 4, BrennanSchwartz},
        {"fully implicit + projection",1.0, 0, PlainProjection},
    };

    for (Size gi=0; gi<2; ++gi)
      for (Size ti=0; ti<2; ++ti) {
        Size xg=xgs[gi], tg=tgs[ti];
        std::printf("\n=== %zu x %zu: signed errors vs reference ===\n", xg, tg);
        std::printf("%-30s", "variant");
        for (Size c=0; c<mks.size(); ++c) std::printf("   c%zu   ", c);
        std::printf("  max|err|\n");
        for (const auto& va : variants) {
            std::printf("%-30s", va.name);
            Real mx=0;
            for (Size c=0; c<mks.size(); ++c) {
                if (c==3) { std::printf("   --   "); continue; }
                Grid g = makeGrid(mks[c], xg);
                auto u = rollback(mks[c], g, tg, va.theta, va.ran, va.pm, true);
                Real p = spline(g.x, u, std::log(mks[c].S));
                Real e = p-ref[c]; mx=std::max(mx,std::fabs(e));
                std::printf(" %+.4f", e);
            }
            std::printf("  %.4f\n", mx);
        }
        Grid g = makeGrid(mks[3], xg);
        auto eu = rollback(mks[3], g, tg, 0.5, 0, PlainProjection, false);
        Real ep = spline(g.x, eu, std::log(mks[3].S));
        std::printf("european put vs analytic: %+.2e (%.6f vs %.6f)\n",
                    ep-bsAnalytic(mks[3]), ep, bsAnalytic(mks[3]));
      }

    std::printf("\n=== case 0 time convergence (200 space), errors vs CRR8k ===\n");
    Size tgs2[] = {20, 50, 100, 200, 400, 800};
    for (const auto& va : variants) {
        std::printf("%-30s", va.name);
        for (Size tg : tgs2) {
            Grid g = makeGrid(mks[0], 200);
            auto u = rollback(mks[0], g, tg, va.theta, va.ran, va.pm, true);
            Real p = spline(g.x, u, std::log(mks[0].S));
            std::printf(" %+.4f", p-ref[0]);
        }
        std::printf("\n");
    }
    return 0;
}
#endif
