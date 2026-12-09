# miniWeather (serial, modular build)

A serial C++ build of [miniWeather](https://github.com/mrnorman/miniWeather) (BSD-2-Clause, see `LICENSE`):
dry, stratified, compressible, non-hydrostatic flow on a 2-D x-z slice, periodic in x with rigid
walls at the bottom and top. Fourth-order finite-volume reconstruction, hyperviscosity,
dimensionally split three-stage Runge-Kutta.

The single-file serial code has been split into modules under `src/`. MPI and PnetCDF are not used;
snapshots go to `output.bin` in the working directory.

## Build and run

Run parameters are compile-time constants:

    make NX=200 NZ=100 SIM_TIME=1000 OUT_FREQ=10 DATA_SPEC=DATA_SPEC_THERMAL
    cd build && ./miniweather

`DATA_SPEC` is one of `DATA_SPEC_COLLISION`, `DATA_SPEC_THERMAL`, `DATA_SPEC_GRAVITY_WAVES`,
`DATA_SPEC_DENSITY_CURRENT`, `DATA_SPEC_INJECTION`. `OUT_FREQ=-1` disables output.

At the end the program prints the relative change of domain mass (`d_mass`), of total rho*theta
(`d_rhot`) and of total energy (`d_te`), plus the largest relative mass and rho*theta change seen
during the run (`max|d_mass|`, `max|d_rhot|`).

`scripts/drift_check.sh` runs a few closed-domain cases and one longer density-current run.

## output.bin

Little-endian. Header: `int32 nx, int32 nz, double dx, double dz`, then the hydrostatic background
`hy_dens_cell[nz]` and `hy_dens_theta_cell[nz]`. Each record: `double etime`, then four `nz*nx`
arrays (k-major): density perturbation, rho*u, rho*w, rho*theta perturbation.
