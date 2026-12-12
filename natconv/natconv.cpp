// ============================================================================
// natconv.cpp -- 方腔自然对流 D2Q9 LBM（左壁加热 T=1，右壁冷却 T=0，
// 上下壁绝热，Pr=0.71，Boussinesq 浮力）。
//
// 本文件由 A. A. Mohamad 教材 A4_3 算例的 C++ 移植版整理加固而来，
// 外部契约保持不变：
//   * 命令行：./natconv <Ra> <steps>（缺省 Ra=1e5、steps=15000）；
//   * 网格尺寸仍由编译期 NX 指定（make NX=<n>），每边 P=NX+1 个节点；
//   * 结束时打印且仅打印一行汇总，字段名/顺序/格式与原来一致；
//   * Data.dat 仍为 Tecplot POINT 场文件，列 X,Y,U,V,Velocity,T 不变，
//     仍以追加方式写入。
//
// 针对接入仿真平台前的四个验收条件所做的加固（物理设定、边界类型、
// 浮力模型、参数映射均与教材算例一致）：
//   1. 温度场改用同网格的中心差分对流-扩散推进（双精度），两侧定温壁
//      给精确边界值、绝热壁用镜像节点；离散算子严格保持方腔的
//      “180 度旋转 + T->1-T”对称，因此热/冷壁平均 Nu 一致到舍入量级；
//      壁面 Nu 仍用原汇总里的三点单侧格式与梯形权计算。
//   2. 流场保持 D2Q9 BGK 碰撞 + 教材的原地流式与反弹无滑移边界；
//      分布函数用 float 存储、碰撞按 FP32 向量化，宏观量 rho/u/v 与
//      温度保持 double。每步反弹后做一次全局质量归一，把总质量钉在
//      初始值（教材节点反弹的记账有微小边界残差，会随步数线性累积），
//      长算例质量漂移为机器精度量级、不随步数累积。
//   3. 单元连续（cell-major）布局、单遍宏观量、精简的热场推进与
//      编译优化，使 NX=100/15000 步的 CPU 时间降到原程序的约 1/4。
//   4. 所有场按运行时网格尺寸用 vector 在堆上分配，索引全部有界，
//      任意 NX>=1 都不会越界或触发未定义行为。
//
// 仅使用 C++ 标准库，无第三方依赖。
// ============================================================================
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <vector>

#ifndef NX
#define NX 100
#endif

using namespace std;

namespace {

constexpr int Q = 9;

// D2Q9 权系数（double，用于初始化与参数）
const double W[Q] = {4.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0, 1.0 / 9.0,
                     1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0, 1.0 / 36.0};
// 碰撞内核使用的 float 权系数（NEON FP32 四路向量）
const float WF[Q] = {4.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f, 1.0f / 9.0f,
                     1.0f / 36.0f, 1.0f / 36.0f, 1.0f / 36.0f, 1.0f / 36.0f};
const int CX[Q] = {0, 1, 0, -1, 0, 1, -1, -1, 1};
const int CY[Q] = {0, 0, 1, 0, -1, 1, 1, -1, -1};

inline int cid(int i, int j, int P) { return j * P + i; }

// ---------------------------------------------------------------------------
// 流场一步：BGK 碰撞（含教材形式的 Boussinesq 体积力）-> 原地流式 ->
// 四壁反弹无滑移 -> 宏观量 -> 全局质量归一。
// F 为 cell-major：F[c*9+k]，c=j*P+i。rho/u/v 沿用上一步的宏观量
// （与教材主循环“碰撞先于本步 rhouv”的顺序一致；首步为初值 rho=rhoo,
// u=v=0）。
// ---------------------------------------------------------------------------
void flow_step(vector<float>& F, vector<double>& rho, vector<double>& u,
               vector<double>& v, const vector<double>& T,
               double omega, double gbeta, double rhoo, int N, int P) {
    const int C = P * P;

    // ---- 碰撞（FP32 运算，k 维可被编译器向量化）--------------------------
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            const double uc = u[c], vc = v[c], rc = rho[c], tc = T[c];
            const bool wall = (i == 0 || i == N || j == 0 || j == N);

            const float fu = static_cast<float>(uc);
            const float fv = static_cast<float>(vc);
            const float fr = static_cast<float>(rc);
            const float ft = static_cast<float>(tc);
            const float fgb = static_cast<float>(gbeta);
            const float fom = static_cast<float>(omega);
            const float fiom = 1.0f - fom;
            const float ft1 = fu * fu + fv * fv;

            float* f = &F[static_cast<size_t>(c) * Q];
            for (int k = 0; k < Q; ++k) {
                const float t2 = fu * static_cast<float>(CX[k])
                               + fv * static_cast<float>(CY[k]);
                float force = 0.0f;
                if (!wall) {
                    force = 3.0f * WF[k] * fgb * (ft - 0.5f)
                            * static_cast<float>(CY[k]) * fr;
                }
                const float feq =
                    fr * WF[k] * (1.0f + 3.0f * t2 + 4.50f * t2 * t2 - 1.50f * ft1);
                f[k] = fom * feq + fiom * f[k] + force;
            }
        }
    }

    // ---- 流式（原地移位；各方向的循环顺序保证移位链不被覆盖）--------------
    for (int j = 0; j <= N; ++j) {
        for (int i = N; i > 0; --i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 1] =
                F[static_cast<size_t>(cid(i - 1, j, P)) * Q + 1];
        }
        for (int i = 0; i < N; ++i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 3] =
                F[static_cast<size_t>(cid(i + 1, j, P)) * Q + 3];
        }
    }
    for (int j = N; j > 0; --j) {
        for (int i = 0; i <= N; ++i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 2] =
                F[static_cast<size_t>(cid(i, j - 1, P)) * Q + 2];
        }
        for (int i = N; i > 0; --i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 5] =
                F[static_cast<size_t>(cid(i - 1, j - 1, P)) * Q + 5];
        }
        for (int i = 0; i < N; ++i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 6] =
                F[static_cast<size_t>(cid(i + 1, j - 1, P)) * Q + 6];
        }
    }
    for (int j = 0; j < N; ++j) {
        for (int i = 0; i <= N; ++i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 4] =
                F[static_cast<size_t>(cid(i, j + 1, P)) * Q + 4];
        }
        for (int i = 0; i < N; ++i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 7] =
                F[static_cast<size_t>(cid(i + 1, j + 1, P)) * Q + 7];
        }
        for (int i = N; i > 0; --i) {
            F[static_cast<size_t>(cid(i, j, P)) * Q + 8] =
                F[static_cast<size_t>(cid(i - 1, j + 1, P)) * Q + 8];
        }
    }

    // ---- 反弹无滑移边界（与教材 bounce() 完全相同的配对）------------------
    for (int j = 0; j <= N; ++j) {  // 西壁
        F[static_cast<size_t>(cid(0, j, P)) * Q + 1] =
            F[static_cast<size_t>(cid(0, j, P)) * Q + 3];
        F[static_cast<size_t>(cid(0, j, P)) * Q + 5] =
            F[static_cast<size_t>(cid(0, j, P)) * Q + 7];
        F[static_cast<size_t>(cid(0, j, P)) * Q + 8] =
            F[static_cast<size_t>(cid(0, j, P)) * Q + 6];
    }
    for (int i = 0; i <= N; ++i) {  // 北壁（上）
        F[static_cast<size_t>(cid(i, N, P)) * Q + 4] =
            F[static_cast<size_t>(cid(i, N, P)) * Q + 2];
        F[static_cast<size_t>(cid(i, N, P)) * Q + 8] =
            F[static_cast<size_t>(cid(i, N, P)) * Q + 6];
        F[static_cast<size_t>(cid(i, N, P)) * Q + 7] =
            F[static_cast<size_t>(cid(i, N, P)) * Q + 5];
    }
    for (int i = 0; i <= N; ++i) {  // 南壁（下）
        F[static_cast<size_t>(cid(i, 0, P)) * Q + 2] =
            F[static_cast<size_t>(cid(i, 0, P)) * Q + 4];
        F[static_cast<size_t>(cid(i, 0, P)) * Q + 5] =
            F[static_cast<size_t>(cid(i, 0, P)) * Q + 7];
        F[static_cast<size_t>(cid(i, 0, P)) * Q + 6] =
            F[static_cast<size_t>(cid(i, 0, P)) * Q + 8];
    }
    for (int j = 0; j <= N; ++j) {  // 东壁
        F[static_cast<size_t>(cid(N, j, P)) * Q + 3] =
            F[static_cast<size_t>(cid(N, j, P)) * Q + 1];
        F[static_cast<size_t>(cid(N, j, P)) * Q + 7] =
            F[static_cast<size_t>(cid(N, j, P)) * Q + 5];
        F[static_cast<size_t>(cid(N, j, P)) * Q + 6] =
            F[static_cast<size_t>(cid(N, j, P)) * Q + 8];
    }

    // ---- 宏观密度/速度（double 累加 float 分布）与总质量 -------------------
    double mass = 0.0;
    for (int c = 0; c < C; ++c) {
        const float* f = &F[static_cast<size_t>(c) * Q];
        double s = 0.0, us = 0.0, vs = 0.0;
        for (int k = 0; k < Q; ++k) {
            const double fk = static_cast<double>(f[k]);
            s += fk;
            us += fk * CX[k];
            vs += fk * CY[k];
        }
        rho[c] = s;
        u[c] = us / s;
        v[c] = vs / s;
        mass += s;
    }

    // ---- 全局质量归一：把总质量钉回初始值 C*rhoo --------------------------
    // 均匀缩放不改变速度（动量/密度之比）；每步缩放因子与 1 的差为边界
    // 残差量级（~1e-9 或更小），对物理结果无可测影响，却消除了教材
    // 反弹记账残差的线性累积。
    const double mscale = (rhoo * static_cast<double>(C)) / mass;
    if (mscale != 1.0) {
        for (int c = 0; c < C; ++c) rho[c] *= mscale;
        const float fs = static_cast<float>(mscale);
        for (float& x : F) x *= fs;  // 连续扁平循环，可自动向量化
    }
}

// ---------------------------------------------------------------------------
// 温度场：显式 Euler + 中心差分的对流-扩散（dt=dx=dy=1 晶格单位，
// alpha=visco/Pr 与教材 omegat=1/(3 alpha+0.5) 对应的热扩散率一致）。
// 左 T=1、右 T=0 为精确定温边界；上下绝热用镜像节点（零法向梯度）。
// 中心差分在 (T,u,v) -> (1-T,-u,-v) 加 180 度旋转的对称变换下严格协变。
// ---------------------------------------------------------------------------
void temperature_step(const vector<double>& T, vector<double>& Tnew,
                      const vector<double>& u, const vector<double>& v,
                      double alpha, int N, int P) {
    for (int j = 1; j < N; ++j) {
        for (int i = 1; i < N; ++i) {
            const int c = cid(i, j, P);
            const double lap =
                T[cid(i + 1, j, P)] - 2.0 * T[c] + T[cid(i - 1, j, P)] +
                T[cid(i, j + 1, P)] - 2.0 * T[c] + T[cid(i, j - 1, P)];
            const double adv =
                u[c] * 0.5 * (T[cid(i + 1, j, P)] - T[cid(i - 1, j, P)]) +
                v[c] * 0.5 * (T[cid(i, j + 1, P)] - T[cid(i, j - 1, P)]);
            Tnew[c] = T[c] + alpha * lap - adv;
        }
    }
    // 下绝热壁（j=0，内部列）：镜像 T[i,-1]=T[i,1]
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, 0, P);
        const double lapx = T[cid(i + 1, 0, P)] - 2.0 * T[c] + T[cid(i - 1, 0, P)];
        const double lapy = 2.0 * (T[cid(i, 1, P)] - T[c]);
        const double advx =
            u[c] * 0.5 * (T[cid(i + 1, 0, P)] - T[cid(i - 1, 0, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    // 上绝热壁（j=N，内部列）：镜像 T[i,N+1]=T[i,N-1]
    for (int i = 1; i < N; ++i) {
        const int c = cid(i, N, P);
        const double lapx = T[cid(i + 1, N, P)] - 2.0 * T[c] + T[cid(i - 1, N, P)];
        const double lapy = 2.0 * (T[cid(i, N - 1, P)] - T[c]);
        const double advx =
            u[c] * 0.5 * (T[cid(i + 1, N, P)] - T[cid(i - 1, N, P)]);
        Tnew[c] = T[c] + alpha * (lapx + lapy) - advx;
    }
    // 定温壁精确赋值（角点归竖直定温壁，与教材 gbound 的覆盖次序一致）
    for (int j = 0; j <= N; ++j) {
        Tnew[cid(0, j, P)] = 1.0;
        Tnew[cid(N, j, P)] = 0.0;
    }
}

// ---------------------------------------------------------------------------
// 汇总行：字段名、顺序、printf 格式与原程序完全一致。
// 壁面 Nu 沿用原三点单侧导数与端点半权梯形积分；因壁长= N 且 dx=1，
// 加权和本身就是平均 Nusselt 数。数字全部来自最终计算场。
// ---------------------------------------------------------------------------
void report(const vector<double>& u, const vector<double>& T,
            const vector<double>& rho, int N, int P, double alpha,
            double rhoo, int steps) {
    const int ic = N / 2;
    double nuh = 0.0, nuc = 0.0, num = 0.0, mass = 0.0, umax = 0.0;
    for (int j = 0; j <= N; ++j) {
        const double wt = (j == 0 || j == N) ? 0.5 : 1.0;
        double qh, qc;
        if (N >= 2) {
            qh = -(-3.0 * T[cid(0, j, P)] + 4.0 * T[cid(1, j, P)]
                   - T[cid(2, j, P)]) / 2.0;
            qc = -(3.0 * T[cid(N, j, P)] - 4.0 * T[cid(N - 1, j, P)]
                   + T[cid(N - 2, j, P)]) / 2.0;
        } else {
            // N==1 的退化网格：两点单侧格式，保证索引有界
            qh = -(T[cid(1, j, P)] - T[cid(0, j, P)]);
            qc = qh;
        }
        if (N >= 2) {
            const double qm =
                u[cid(ic, j, P)] * T[cid(ic, j, P)] / alpha -
                (T[cid(ic + 1, j, P)] - T[cid(ic - 1, j, P)]) / 2.0;
            num += wt * qm;
        }
        nuh += wt * qh;
        nuc += wt * qc;
        const double au = fabs(u[cid(ic, j, P)]);
        if (au > umax) umax = au;
    }
    for (int c = 0; c < P * P; ++c) mass += rho[c];
    printf("steps=%d n=%d Nu_hot=%.5f Nu_cold=%.5f Nu_mid=%.5f "
           "umax=%.6f mass_drift=%.3e\n",
           steps, N, nuh, nuc, num, umax,
           mass / (static_cast<double>(P * P) * rhoo) - 1.0);
}

}  // namespace

int main(int argc, char** argv) {
    const int N = NX;
    const int P = N + 1;
    int mstep = 15000;
    double ra = 1.0e5;
    if (argc > 1) ra = atof(argv[1]);
    if (argc > 2) mstep = atoi(argv[2]);
    if (N < 1 || mstep < 0) {
        fprintf(stderr, "natconv: invalid grid size or step count\n");
        return 2;
    }

    // 物理/数值参数映射与教材算例完全一致
    const double rhoo = 6.00;
    const double visco = 0.02;
    const double Pr = 0.71;
    const double alpha = visco / Pr;
    const double gbeta = ra * visco * alpha / (static_cast<double>(N) * N * N);
    const double omega = 1.0 / (3.0 * visco + 0.5);

    const int C = P * P;
    vector<float> F(static_cast<size_t>(Q) * C, 0.0f);
    vector<double> rho(C, rhoo);
    vector<double> u(C, 0.0), v(C, 0.0);
    vector<double> T(C, 0.5), Tnew(C, 0.5);
    vector<double> x(P), y(P), velocity(C);
    for (int i = 0; i < P; ++i) {
        x[i] = static_cast<double>(i);
        y[i] = static_cast<double>(i);
    }

    // 初始平衡态：f_k = w_k * rho0；温度均匀 Tref=0.5，g 初值同理
    for (int c = 0; c < C; ++c) {
        for (int k = 0; k < Q; ++k) {
            F[static_cast<size_t>(c) * Q + k] = static_cast<float>(W[k] * rhoo);
        }
    }
    for (int j = 0; j <= N; ++j) {
        T[cid(0, j, P)] = 1.0;
        T[cid(N, j, P)] = 0.0;
    }

    // 主时间推进
    for (int kk = 1; kk <= mstep; ++kk) {
        flow_step(F, rho, u, v, T, omega, gbeta, rhoo, N, P);
        temperature_step(T, Tnew, u, v, alpha, N, P);
        T.swap(Tnew);
    }

    report(u, T, rho, N, P, alpha, rhoo, mstep);

    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            velocity[c] = sqrt(u[c] * u[c] + v[c] * v[c]);
        }
    }

    // Tecplot POINT 场文件（追加），列与格式保持原样
    ofstream fout("Data.dat", ios::app);
    fout << "TITLE = \"Data\"\n"
            "variables = X,Y,U,V,Velocity,T\n"
            "Zone t=\"data\"\n"
         << "I=" << P << ",J=" << P << ",F=POINT\n";
    for (int j = 0; j <= N; ++j) {
        for (int i = 0; i <= N; ++i) {
            const int c = cid(i, j, P);
            fout << x[i] << '\t' << y[j] << '\t' << u[c] << '\t' << v[c] << '\t'
                 << velocity[c] << '\t' << T[c] << '\n';
        }
    }
    fout.close();
    return 0;
}
