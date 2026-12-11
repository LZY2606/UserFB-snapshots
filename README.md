# LBM-Cplusplus-A.A.Mohamad (natural convection case)

C++ port of the natural-convection example from A. A. Mohamad, *Lattice Boltzmann
Method: Fundamentals and Engineering Applications with Computer Codes*
(upstream: https://github.com/zmhhaha/LBM-Cplusplus-A.A.Mohamad, case `A4_3`).

Differentially heated square cavity: left wall hot (T=1), right wall cold (T=0),
top and bottom adiabatic, Pr = 0.71, Boussinesq buoyancy, D2Q9 for both the flow
(f) and the temperature (g) distributions.

```
cd natconv
make NX=64            # NX = lattice cells per side (compile time)
./natconv <Ra> <steps>
make run              # Ra = 1e4 and 1e5 on the default grid
```

At the end of a run the program prints one summary line
(`steps=... n=... Nu_hot=... Nu_cold=... Nu_mid=... umax=... mass_drift=...`)
and appends the final field to `Data.dat` (Tecplot POINT format,
columns X, Y, U, V, Velocity, T).
