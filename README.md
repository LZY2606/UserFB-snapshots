# Jet grid fluid subset: pressure projection

A trimmed copy of the 2-D grid pressure-projection path from
[Jet](https://github.com/doyubkim/fluid-engine-dev) (MIT, see `LICENSE.md`;
bundled third-party notices in `3RD_PARTY.md`): face-centered grids, the
fractional (cut-cell) single-phase pressure solver used by the grid liquid
solvers, and the FDM linear solvers (CG, ICCG, Jacobi, Gauss-Seidel,
multigrid, MGPCG).

Build and run the demo:

    sh run_demo.sh                      # default scenes, default pressure solver
    sh run_demo.sh 128 128 1.0          # one scene: nx ny domain-height
    sh run_demo.sh --solver mgpcg       # pick the linear solver explicitly

The demo builds a divergent velocity field in a tank with a submerged
obstacle and a wavy free surface, projects it once, and prints the solver
iteration count and the largest remaining cell divergence.
