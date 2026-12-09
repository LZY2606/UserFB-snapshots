//////////////////////////////////////////////////////////////////////////////////////////
// miniWeather (serial, modular build)
// Original author: Matt Norman <normanmr@ornl.gov>, Oak Ridge National Laboratory
// Dry, stratified, compressible, non-hydrostatic flow on a 2-D x-z slice.
//////////////////////////////////////////////////////////////////////////////////////////
#pragma once
#include <math.h>

constexpr double pi        = 3.14159265358979323846264338327;
constexpr double grav      = 9.8;
constexpr double cp        = 1004.;
constexpr double cv        = 717.;
constexpr double rd        = 287.;
constexpr double p0        = 1.e5;
constexpr double C0        = 27.5629410929725921310572974482;
constexpr double gamm      = 1.40027894002789400278940027894;
constexpr double xlen      = 2.e4;
constexpr double zlen      = 1.e4;
constexpr double hv_beta   = 0.05;
constexpr double cfl       = 1.50;
constexpr double max_speed = 450;
constexpr int hs        = 2;
constexpr int sten_size = 4;

constexpr int NUM_VARS = 4;
constexpr int ID_DENS  = 0;
constexpr int ID_UMOM  = 1;
constexpr int ID_WMOM  = 2;
constexpr int ID_RHOT  = 3;
constexpr int DIR_X = 1;
constexpr int DIR_Z = 2;
constexpr int DATA_SPEC_COLLISION       = 1;
constexpr int DATA_SPEC_THERMAL         = 2;
constexpr int DATA_SPEC_GRAVITY_WAVES   = 3;
constexpr int DATA_SPEC_DENSITY_CURRENT = 5;
constexpr int DATA_SPEC_INJECTION       = 6;

constexpr int nqpoints = 3;
constexpr double qpoints [] = { 0.112701665379258311482073460022E0 , 0.500000000000000000000000000000E0 , 0.887298334620741688517926539980E0 };
constexpr double qweights[] = { 0.277777777777777777777777777779E0 , 0.444444444444444444444444444444E0 , 0.277777777777777777777777777779E0 };

// Compile-time run configuration (see Makefile)
int    constexpr nx_glob       = _NX;
int    constexpr nz_glob       = _NZ;
double constexpr sim_time      = _SIM_TIME;
double constexpr output_freq   = _OUT_FREQ;
int    constexpr data_spec_int = _DATA_SPEC;
double constexpr dx            = xlen / nx_glob;
double constexpr dz            = zlen / nz_glob;

// Static after init
extern double dt;
extern int    nx, nz;
extern int    i_beg, k_beg;
extern double *hy_dens_cell;
extern double *hy_dens_theta_cell;
extern double *hy_dens_int;
extern double *hy_dens_theta_int;
extern double *hy_pressure_int;

// Dynamic
extern double etime;
extern double output_counter;
extern double *state;
extern double *state_tmp;
extern double *flux;
extern double *hvflux;   //hyperviscosity interface fluxes, same layout as flux
extern double *tend;
extern double *gw_src;   //gravity-wave momentum forcing (cell-centered), null otherwise

// Index helpers
inline int IDX_S( int ll , int k , int i ) { return ll*(nz+2*hs)*(nx+2*hs) + k*(nx+2*hs) + i; }
inline int IDX_F( int ll , int k , int i ) { return ll*(nz+1)*(nx+1) + k*(nx+1) + i; }
inline int IDX_T( int ll , int k , int i ) { return ll*nz*nx + k*nx + i; }

// init.cpp
void init();
void finalize();
// halo.cpp
void set_halo_values_x( double *state );
void set_halo_values_z( double *state );
// flux.cpp
// Inviscid interface fluxes (fused reconstruction/EOS) plus conservative z hyperviscosity,
// then the flux divergence (the periodic x hyperviscosity is fused into the x divergence).
void compute_tendencies_x( double *state , double *flux , double *hvflux , double *tend , double dt );
void compute_tendencies_z( double *state , double *flux , double *hvflux , double *tend , double dt );
// timestep.cpp
void perform_timestep( double *state , double *state_tmp , double *flux , double *hvflux , double *tend , double dt );
// diagnostics.cpp
struct Totals { double mass , rhot , te; };
Totals reductions( double *state );
void   monitor_init  ( double *state );
void   monitor_step  ( double *state );
void   monitor_report( );
// output.cpp
void output( double *state , double etime );
