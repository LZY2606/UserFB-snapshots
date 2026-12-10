/*
 Anisotropic slab check for the LOD diffusion-decay solver.

 1) cosine-mode problem with a closed-form solution on a Cartesian mesh
    whose spacing differs per axis; three substrates (one conserved, two
    decaying). The mesh and dt are refined together (h/2, dt/4); for a
    second-order scheme the error should drop by ~4x per level.
 2) the same on a single-layer slab (one voxel along z).
 3) a short run with Dirichlet nodes that are edited mid-run.
 4) CPU time per step on a larger slab.

 usage: ./examples/slab_check
*/
#include "../BioFVM.h"
#include <cstdio>
#include <cmath>
#include <vector>
#include <algorithm>
#include <sys/resource.h>
using namespace BioFVM;

static const double PI = 3.14159265358979323846;
static const double Dc[3]  = { 250.0 , 80.0 , 500.0 }; // micron^2/min
static const double Lam[3] = { 0.0 , 0.4 , 1.2 };       // 1/min

static double cpu_seconds( void )
{
	struct rusage r; getrusage( RUSAGE_SELF , &r );
	return r.ru_utime.tv_sec + 1e-6*r.ru_utime.tv_usec + r.ru_stime.tv_sec + 1e-6*r.ru_stime.tv_usec;
}

static void make_substrates( Microenvironment& M , int ns )
{
	M.set_density( 0 , "s0" , "dimensionless" );
	for( int s=1 ; s < ns ; s++ ) { M.add_density( "s" , "dimensionless" ); }
}

struct Box { double Lx, Ly, Lz; int nx, ny, nz; };

static double exact( int s , const std::vector<double>& p , const Box& b , double t )
{
	double kx = PI/b.Lx, ky = PI/b.Ly, kz = ( b.nz > 1 ) ? PI/b.Lz : 0.0;
	double f = cos(kx*p[0]) * cos(ky*p[1]) * ( ( b.nz > 1 ) ? cos(kz*p[2]) : 1.0 );
	return exp(-Lam[s]*t) * ( 1.5 + f*exp( -Dc[s]*(kx*kx+ky*ky+kz*kz)*t ) );
}

static void run_box( const char* label , const Box& b , double dt0 , double T )
{
	std::printf( "%s  (Lx,Ly,Lz)=(%g,%g,%g)\n" , label , b.Lx , b.Ly , b.Lz );
	double prev[3] = {0,0,0};
	for( int l=0 ; l < 3 ; l++ )
	{
		int r = 1 << l;
		int nx = b.nx*r, ny = b.ny*r, nz = ( b.nz > 1 ) ? b.nz*r : 1;
		Microenvironment M; make_substrates( M , 3 );
		M.resize_space( 0,b.Lx, 0,b.Ly, 0,b.Lz, b.Lx/nx, b.Ly/ny, b.Lz/nz );
		for( int s=0 ; s < 3 ; s++ ) { M.diffusion_coefficients[s] = Dc[s]; M.decay_rates[s] = Lam[s]; }
		M.diffusion_decay_solver = diffusion_decay_solver__constant_coefficients_LOD_3D;
		int N = M.number_of_voxels();
		for( int n=0 ; n < N ; n++ ) for( int s=0 ; s < 3 ; s++ )
		{ M.density_vector(n)[s] = exact( s , M.voxels(n).center , b , 0.0 ); }
		double m0 = 0; for( int n=0 ; n < N ; n++ ) { m0 += M.density_vector(n)[0]; }
		double dt = dt0/(r*r); int steps = (int) llround( T/dt );
		for( int t=0 ; t < steps ; t++ ) { M.simulate_diffusion_decay( dt ); }
		double m1 = 0; for( int n=0 ; n < N ; n++ ) { m1 += M.density_vector(n)[0]; }
		std::printf( "  %3dx%3dx%2d dt=%-8g" , nx , ny , nz , dt );
		for( int s=0 ; s < 3 ; s++ )
		{
			double e = 0, mx = 0;
			for( int n=0 ; n < N ; n++ )
			{
				double u = exact( s , M.voxels(n).center , b , steps*dt );
				e = std::max( e , fabs( M.density_vector(n)[s] - u ) ); mx = std::max( mx , fabs(u) );
			}
			e /= mx;
			if( l == 0 ) std::printf( "  s%d err=%.3e         " , s , e );
			else std::printf( "  s%d err=%.3e (x%.2f)" , s , e , prev[s]/e );
			prev[s] = e;
		}
		std::printf( "  s0 mass drift=%.2e\n" , fabs(m1-m0)/m0 );
	}
}

static void run_dirichlet( void )
{
	int nx=24, ny=16, nz=3; double dx=12, dy=18, dz=7;
	Microenvironment M; make_substrates( M , 3 );
	M.resize_space( 0,nx*dx, 0,ny*dy, 0,nz*dz, dx,dy,dz );
	for( int s=0 ; s < 3 ; s++ ) { M.diffusion_coefficients[s] = 20*Dc[s]; M.decay_rates[s] = 0.1*Lam[s]; }
	M.diffusion_decay_solver = diffusion_decay_solver__constant_coefficients_LOD_3D;
	std::vector<double> wall(3); wall[0]=2.0; wall[1]=0.5; wall[2]=1.0;
	std::vector<int> pinned;
	for( int k=0 ; k < nz ; k++ ) for( int j=0 ; j < ny ; j++ )
	{ int n = M.voxel_index(0,j,k); M.add_dirichlet_node( n , wall ); pinned.push_back(n); }
	double worst = 0;
	for( int t=0 ; t < 10 ; t++ )
	{
		M.simulate_diffusion_decay( 0.01 );
		for( size_t q=0 ; q < pinned.size() ; q++ ) for( int s=0 ; s < 3 ; s++ )
		{ worst = std::max( worst , fabs( M.density_vector(pinned[q])[s] - wall[s] ) ); }
	}
	std::printf( "Dirichlet wall: max |value - prescribed| at pinned voxels after steps = %.3e\n" , worst );
	// open part of the wall and keep going
	for( int j=0 ; j < ny ; j+=4 )
	{
		int n = M.voxel_index(0,j,nz-1); M.remove_dirichlet_node( n );
		pinned.erase( std::find( pinned.begin() , pinned.end() , n ) );
	}
	worst = 0;
	for( int t=0 ; t < 10 ; t++ )
	{
		M.simulate_diffusion_decay( 0.01 );
		for( size_t q=0 ; q < pinned.size() ; q++ ) for( int s=0 ; s < 3 ; s++ )
		{ worst = std::max( worst , fabs( M.density_vector(pinned[q])[s] - wall[s] ) ); }
	}
	std::printf( "Dirichlet wall after opening a strip: max |value - prescribed| = %.3e\n" , worst );
}

static void run_timing( void )
{
	int nx=224, ny=180, nz=4; double dx=10, dy=12, dz=8; int ns=2, steps=12;
	Microenvironment M; make_substrates( M , ns );
	M.resize_space( 0,nx*dx, 0,ny*dy, 0,nz*dz, dx,dy,dz );
	for( int s=0 ; s < ns ; s++ ) { M.diffusion_coefficients[s] = 1000.0*(s+1); M.decay_rates[s] = 0.1*s; }
	M.diffusion_decay_solver = diffusion_decay_solver__constant_coefficients_LOD_3D;
	for( int n=0 ; n < M.number_of_voxels() ; n++ ) for( int s=0 ; s < ns ; s++ ) { M.density_vector(n)[s] = 1.0; }
	M.simulate_diffusion_decay( 0.01 );
	double c0 = cpu_seconds();
	for( int t=0 ; t < steps ; t++ ) { M.simulate_diffusion_decay( 0.01 ); }
	std::printf( "timing: %dx%dx%d voxels, %d substrates: %.2f ms CPU per step\n" , nx,ny,nz,ns , 1e3*(cpu_seconds()-c0)/steps );
}

int main( int argc , char* argv[] )
{
	Box slab3 = { 300.0 , 600.0 , 45.0 , 6 , 8 , 3 };
	Box slab1 = { 500.0 , 250.0 , 10.0 , 10 , 6 , 1 };
	run_box( "anisotropic slab, 3 layers" , slab3 , 0.05 , 1.0 );
	run_box( "single-layer slab" , slab1 , 0.05 , 1.0 );
	run_timing();
	run_dirichlet();
	return 0;
}
