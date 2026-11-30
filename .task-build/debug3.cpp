#include "Iir.h"
#include "iir/StageMigration.h"
#include <cstdio>
#include <vector>

int main ()
{
    std::vector<std::vector<double> > a (3, std::vector<double> (2, 0.0));
    a[0][0] = 1.0; a[0][1] = 0.5;
    a[1][0] = 0.0; a[1][1] = 1.0;
    a[2][0] = 1.0; a[2][1] = 2.0;
    std::vector<double> g{1.0, 2.0, 3.0};
    auto qr = Iir::Custom::Migration::detail::columnPivotedQR (a, 1e-11);
    std::printf ("QR rank=%d pivots:", qr.rank);
    for (int p : qr.pivot) std::printf (" %d", p);
    std::printf ("\n");
    auto sol = Iir::Custom::Migration::detail::minimumNormSolve (a, g, 1e-11);
    std::printf ("solve ok=%d rank=%d residual=%g x=", (int) sol.ok,
                 sol.rank, sol.residualNorm);
    for (double v : sol.x) std::printf (" %.6g", v);
    std::printf ("\n");
    return 0;
}
