/*
#############################################################################
# If you use BioFVM in your project, please cite BioFVM and the version     #
# number, such as below:                                                    #
#                                                                           #
# We solved the diffusion equations using BioFVM (Version 1.0.4) [1]        #
#                                                                           #
# [1] A. Ghaffarizaeh, S.H. Friedman, and P. Macklin, BioFVM: an efficient  #
#    parallelized diffusive transport solver for 3-D biological simulations,#
#    Bioinformatics, 2015. DOI: 10.1093/bioinformatics/btv730               #
#############################################################################
#                                                                           #
# Copyright 2015 Paul Macklin and the BioFVM Project                        #
#                                                                           #
# Licensed under the Apache License, Version 2.0 (the "License");           #
# you may not use this file except in compliance with the License.          #
# You may obtain a copy of the License at                                   #
#                                                                           #
#    http://www.apache.org/licenses/LICENSE-2.0                             #
#                                                                           #
# Unless required by applicable law or agreed to in writing, software       #
# distributed under the License is distributed on an "AS IS" BASIS,         #
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.  #
# See the License for the specific language governing permissions and       #
# limitations under the License.                                            #
#############################################################################
*/

#include "BioFVM_solvers.h" 
#include "BioFVM_vector.h" 

#include <iostream>
#include <omp.h>

namespace BioFVM{

// do I even need this? 
void diffusion_decay_solver__constant_coefficients_explicit( Microenvironment& M, double dt )
{
	static bool precomputations_and_constants_done = false; 
	if( !precomputations_and_constants_done )
	{
		std::cout	<< std::endl << "Using solver: " << __FUNCTION__ << std::endl 
					<< "     (constant diffusion coefficient with explicit stepping, implicit decay) ... " << std::endl << std::endl;  

		if( M.mesh.uniform_mesh == true )
		{
			std::cout << "Uniform mesh detected! Consider switching to a more efficient method, such as " << std::endl  
			<< "     diffusion_decay_solver__constant_coefficients_explicit_uniform_mesh" << std::endl  
			<< std::endl; 
		}

		precomputations_and_constants_done = true; 
	}

	return; 
}

void diffusion_decay_solver__constant_coefficients_explicit_uniform_mesh( Microenvironment& M, double dt )
{
	static bool precomputations_and_constants_done = false; 
	if( !precomputations_and_constants_done )
	{
		std::cout	<< std::endl << "Using solver: " << __FUNCTION__ << std::endl 
					<< "     (constant diffusion coefficient with explicit stepping, implicit decay, uniform mesh) ... " << std::endl << std::endl;  

		if( M.mesh.uniform_mesh == false )
		{ std::cout << "Error. This code is only supported for uniform meshes." << std::endl; }

		precomputations_and_constants_done = true; 
	}

	return; 
}


// ---------------------------------------------------------------------------
//  Anisotropic implicit LOD solver with Thomas sweeps.
//
//  Each of the three directional sub-steps solves
//      ( 1 - (dt/3) D d^2/dh^2 - (dt/3) lambda ) u = rhs
//  along its own axis, with a zero-flux (Neumann) condition on the outer
//  boundary and exact pinning of Dirichlet voxels.  dx, dy and dz may all
//  differ, and any direction may have a single voxel (which reduces to decay).
// ---------------------------------------------------------------------------

void diffusion_decay_solver__constant_coefficients_LOD_3D( Microenvironment& M, double dt )
{
	if( M.mesh.Cartesian_mesh == false )
	{
		std::cout << "Error: This algorithm is written for Cartesian meshes. Try: other solvers!" << std::endl << std::endl;
		return;
	}

	static bool banner_printed = false;
	if( !banner_printed )
	{
		std::cout << std::endl << "Using method " << __FUNCTION__ << " (implicit 3-D LOD with Thomas Algorithm) ... "
		<< std::endl << std::endl;
		banner_printed = true;
	}

	M.lod3d_precompute( dt );

	const int nx = (int) M.mesh.x_coordinates.size();
	const int ny = (int) M.mesh.y_coordinates.size();
	const int nz = (int) M.mesh.z_coordinates.size();
	const int ns = M.number_of_densities();
	const int N  = (int) M.mesh.voxels.size();
	const int plane = nx * ny;

	std::vector<double>& W = M.lod3d_work;
	double* const w = &W[0];

	// gather the current state into the flat, voxel-major work buffer
	{
		std::vector< std::vector<double> >& src = *M.p_density_vectors;
		for( int n=0 ; n < N ; n++ )
		{
			double* dst = w + (size_t) n * ns;
			const std::vector<double>& in = src[n];
			int c = (int) in.size();
			if( c > ns ) { c = ns; }
			for( int s=0 ; s < c ; s++ ) { dst[s] = in[s]; }
			for( int s=c ; s < ns ; s++ ) { dst[s] = 0.0; }
		}
		// make sure the prescribed values are in place for the very first sweep
		M.lod3d_apply_dirichlet();
	}

	const double* ax = &M.lod3d_ax[0];
	const double* ay = &M.lod3d_ay[0];
	const double* az = &M.lod3d_az[0];
	const double* dx_ = &M.lod3d_denomx[0];
	const double* cx_ = &M.lod3d_cx[0];
	const double* dy_ = &M.lod3d_denomy[0];
	const double* cy_ = &M.lod3d_cy[0];
	const double* dz_ = &M.lod3d_denomz[0];
	const double* cz_ = &M.lod3d_cz[0];

	// ---- x sweep: per (k,j) line, contiguous, small enough for cache ----
	#pragma omp parallel for schedule(static)
	for( int kj=0 ; kj < nz*ny ; kj++ )
	{
		double* base = w + (size_t) kj * nx * ns; // (k*ny+j)*nx*ns
		{
			double* u = base;
			for( int s=0 ; s < ns ; s++ ) { u[s] /= dx_[s]; }
		}
		for( int i=1 ; i < nx ; i++ )
		{
			double* u = base + (size_t) i * ns;
			const double* p = u - ns;
			const double* den = dx_ + (size_t) i * ns;
			for( int s=0 ; s < ns ; s++ ) { u[s] = ( u[s] + ax[s]*p[s] ) / den[s]; }
		}
		for( int i=nx-2 ; i >= 0 ; i-- )
		{
			double* u = base + (size_t) i * ns;
			const double* q = u + ns;
			const double* cc = cx_ + (size_t) i * ns;
			for( int s=0 ; s < ns ; s++ ) { u[s] -= cc[s]*q[s]; }
		}
	}

	M.lod3d_apply_dirichlet();

	// ---- y sweep: outer j (Thomas order), inner i.  The full (k,i) plane is
	//      much larger than cache, and every j pass rewrites it, so walk a
	//      cache-sized block of x at a time: each block stays resident while
	//      all ny rows are visited.
	{
		// aim for roughly 256 KB of working set per block
		const long target = 256*1024;
		int bx = (int) ( target / ( (long) ny * ns * (long) sizeof(double) ) );
		if( bx < 1 ) { bx = 1; }
		if( bx > nx ) { bx = nx; }
		const int nbx = ( nx + bx - 1 ) / bx;

		#pragma omp parallel for schedule(static)
		for( int kb=0 ; kb < nz*nbx ; kb++ )
		{
			int k = kb / nbx;
			int ib = kb - k*nbx;
			int i0 = ib * bx;
			int i1 = i0 + bx; if( i1 > nx ) { i1 = nx; }
			double* kplane = w + (size_t) k * plane * ns;

			for( int i=i0 ; i < i1 ; i++ )
				for( int s=0 ; s < ns ; s++ ) { kplane[i*ns+s] /= dy_[s]; }

			for( int j=1 ; j < ny ; j++ )
			{
				double* u = kplane + (size_t) j * nx * ns;
				const double* p = u - (size_t) nx * ns;
				const double* den = dy_ + (size_t) j * ns;
				for( int i=i0 ; i < i1 ; i++ )
					for( int s=0 ; s < ns ; s++ )
					{ u[i*ns+s] = ( u[i*ns+s] + ay[s]*p[i*ns+s] ) / den[s]; }
			}
			for( int j=ny-2 ; j >= 0 ; j-- )
			{
				double* u = kplane + (size_t) j * nx * ns;
				const double* q = u + (size_t) nx * ns;
				const double* cc = cy_ + (size_t) j * ns;
				for( int i=i0 ; i < i1 ; i++ )
					for( int s=0 ; s < ns ; s++ )
					{ u[i*ns+s] -= cc[s]*q[i*ns+s]; }
			}
		}
	}

	M.lod3d_apply_dirichlet();

	// ---- z sweep: outer k, inner full plane contiguous and parallel ----
	for( int k=0 ; k < nz ; k++ )
	{
		double* u = w + (size_t) k * plane * ns;
		const double* den = dz_ + (size_t) k * ns;
		if( k == 0 )
		{
			#pragma omp parallel for schedule(static)
			for( int m=0 ; m < plane ; m++ )
				for( int s=0 ; s < ns ; s++ ) { u[m*ns+s] /= dz_[s]; }
		}
		else
		{
			const double* p = u - (size_t) plane * ns;
			#pragma omp parallel for schedule(static)
			for( int m=0 ; m < plane ; m++ )
				for( int s=0 ; s < ns ; s++ )
				{ u[m*ns+s] = ( u[m*ns+s] + az[s]*p[m*ns+s] ) / den[s]; }
		}
	}
	for( int k=nz-2 ; k >= 0 ; k-- )
	{
		double* u = w + (size_t) k * plane * ns;
		const double* q = u + (size_t) plane * ns;
		const double* cc = cz_ + (size_t) k * ns;
		#pragma omp parallel for schedule(static)
		for( int m=0 ; m < plane ; m++ )
			for( int s=0 ; s < ns ; s++ )
			{ u[m*ns+s] -= cc[s]*q[m*ns+s]; }
	}

	M.lod3d_apply_dirichlet();

	// scatter back into the public density vectors
	{
		std::vector< std::vector<double> >& dst = *M.p_density_vectors;
		for( int n=0 ; n < N ; n++ )
		{
			const double* srcp = w + (size_t) n * ns;
			std::vector<double>& out = dst[n];
			int c = (int) out.size();
			if( c > ns ) { c = ns; }
			for( int s=0 ; s < c ; s++ ) { out[s] = srcp[s]; }
		}
	}

	return;
}

void diffusion_decay_solver__constant_coefficients_LOD_2D( Microenvironment& M, double dt )
{
	if( M.mesh.uniform_mesh == false )
	{
		std::cout << "Error: This algorithm is written for uniform Cartesian meshes. Try: something else." << std::endl << std::endl; 
		return; 
	}

	
	// constants for the linear solver (Thomas algorithm) 

	
	if( !M.diffusion_solver_setup_done )
	{
		std::cout << std::endl << "Using method " << __FUNCTION__ << " (2D LOD with Thomas Algorithm) ... " << std::endl << std::endl;  
		
		M.thomas_denomx.resize( M.mesh.x_coordinates.size() , M.zero );
		M.thomas_cx.resize( M.mesh.x_coordinates.size() , M.zero );

		M.thomas_denomy.resize( M.mesh.y_coordinates.size() , M.zero );
		M.thomas_cy.resize( M.mesh.y_coordinates.size() , M.zero );

		
		// define constants and pre-computed quantities 

		M.thomas_i_jump = 1; 
		M.thomas_j_jump = M.mesh.x_coordinates.size(); 

		M.thomas_constant1 =  M.diffusion_coefficients; //   dt*D/dx^2 
		M.thomas_constant1a = M.zero; // -dt*D/dx^2; 
		M.thomas_constant2 =  M.decay_rates; // (1/2)*dt*lambda 
		M.thomas_constant3 = M.one; // 1 + 2*constant1 + constant2; 
		M.thomas_constant3a = M.one; // 1 + constant1 + constant2; 
		
		
		M.thomas_constant1 *= dt; 
		M.thomas_constant1 /= M.mesh.dx; 
		M.thomas_constant1 /= M.mesh.dx; 

		M.thomas_constant1a = M.thomas_constant1; 
		M.thomas_constant1a *= -1.0; 

		M.thomas_constant2 *= dt; 
		M.thomas_constant2 *= 0.5; // for splitting via LOD

		M.thomas_constant3 += M.thomas_constant1; 
		M.thomas_constant3 += M.thomas_constant1; 
		M.thomas_constant3 += M.thomas_constant2; 

		M.thomas_constant3a += M.thomas_constant1; 
		M.thomas_constant3a += M.thomas_constant2; 
		
		// Thomas solver coefficients 

		M.thomas_cx.assign( M.mesh.x_coordinates.size() , M.thomas_constant1a ); 
		M.thomas_denomx.assign( M.mesh.x_coordinates.size()  , M.thomas_constant3 ); 
		M.thomas_denomx[0] = M.thomas_constant3a; 
		M.thomas_denomx[ M.mesh.x_coordinates.size()-1 ] = M.thomas_constant3a; 
		if( M.mesh.x_coordinates.size() == 1 )
		{ M.thomas_denomx[0] = M.one; M.thomas_denomx[0] += M.thomas_constant2; } 

		M.thomas_cx[0] /= M.thomas_denomx[0]; 
		for( int i=1 ; i <= M.mesh.x_coordinates.size()-1 ; i++ )
		{ 
			axpy( &M.thomas_denomx[i] , M.thomas_constant1 , M.thomas_cx[i-1] ); 
			M.thomas_cx[i] /= M.thomas_denomx[i]; // the value at  size-1 is not actually used  
		}

		M.thomas_cy.assign( M.mesh.y_coordinates.size() , M.thomas_constant1a ); 
		M.thomas_denomy.assign( M.mesh.y_coordinates.size()  , M.thomas_constant3 ); 
		M.thomas_denomy[0] = M.thomas_constant3a; 
		M.thomas_denomy[ M.mesh.y_coordinates.size()-1 ] = M.thomas_constant3a; 
		if( M.mesh.y_coordinates.size() == 1 )
		{ M.thomas_denomy[0] = M.one; M.thomas_denomy[0] += M.thomas_constant2; } 


		M.thomas_cy[0] /= M.thomas_denomy[0]; 
		for( int i=1 ; i <= M.mesh.y_coordinates.size()-1 ; i++ )
		{ 
			axpy( &M.thomas_denomy[i] , M.thomas_constant1 , M.thomas_cy[i-1] ); 
			M.thomas_cy[i] /= M.thomas_denomy[i]; // the value at  size-1 is not actually used  
		}

		M.diffusion_solver_setup_done = true; 
	}

	// set the pointers

	M.apply_dirichlet_conditions();
	// x-diffusion 
	#pragma omp parallel for 
	for( int j=0; j < M.mesh.y_coordinates.size() ; j++ )
	{
		// Thomas solver, x-direction

		// remaining part of forward elimination, using pre-computed quantities 
		int n = M.voxel_index(0,j,0);
		(*M.p_density_vectors)[n] /= M.thomas_denomx[0]; 

		n += M.thomas_i_jump; 
		for( int i=1; i < M.mesh.x_coordinates.size() ; i++ )
		{
			axpy( &(*M.p_density_vectors)[n] , M.thomas_constant1 , (*M.p_density_vectors)[n-M.thomas_i_jump] ); 
			(*M.p_density_vectors)[n] /= M.thomas_denomx[i]; 
			n += M.thomas_i_jump; 
		}

		// back substitution 
		n = M.voxel_index( M.mesh.x_coordinates.size()-2 ,j,0); 

		for( int i = M.mesh.x_coordinates.size()-2 ; i >= 0 ; i-- )
		{
			naxpy( &(*M.p_density_vectors)[n] , M.thomas_cx[i] , (*M.p_density_vectors)[n+M.thomas_i_jump] ); 
			n -= M.thomas_i_jump; 
		}
	}

	// y-diffusion 

	M.apply_dirichlet_conditions();
	#pragma omp parallel for 
	for( int i=0; i < M.mesh.x_coordinates.size() ; i++ )
	{
		// Thomas solver, y-direction

		// remaining part of forward elimination, using pre-computed quantities 

		int n = M.voxel_index(i,0,0);
		(*M.p_density_vectors)[n] /= M.thomas_denomy[0]; 

		n += M.thomas_j_jump; 
		for( int j=1; j < M.mesh.y_coordinates.size() ; j++ )
		{
			axpy( &(*M.p_density_vectors)[n] , M.thomas_constant1 , (*M.p_density_vectors)[n-M.thomas_j_jump] ); 
			(*M.p_density_vectors)[n] /= M.thomas_denomy[j]; 
			n += M.thomas_j_jump; 
		}

		// back substitution 
		n = M.voxel_index( i,M.mesh.y_coordinates.size()-2, 0); 

		for( int j = M.mesh.y_coordinates.size()-2 ; j >= 0 ; j-- )
		{
			naxpy( &(*M.p_density_vectors)[n] , M.thomas_cy[j] , (*M.p_density_vectors)[n+M.thomas_j_jump] ); 
			n -= M.thomas_j_jump; 
		}
	}

	return; 
}

void diffusion_decay_explicit_uniform_rates( Microenvironment& M, double dt )
{
	using std::vector; 
	using std::cout; 
	using std::endl; 

	static int n_jump_i = 1; 
	static int n_jump_j = M.mesh.x_coordinates.size(); 
	static int n_jump_k = M.mesh.x_coordinates.size() * M.mesh.y_coordinates.size(); 

	
	if( !M.diffusion_solver_setup_done )
	{	
		M.thomas_i_jump = 1; 
		M.thomas_j_jump = M.mesh.x_coordinates.size(); 
		M.thomas_k_jump = M.thomas_j_jump * M.mesh.y_coordinates.size(); 
	
		M.diffusion_solver_setup_done = true; 
	}
	
	if( M.mesh.uniform_mesh == false )
	{
		cout << "Error: This algorithm is written for uniform Cartesian meshes. Try: something else" << endl << endl; 
		return; 
	}



	// double buffering to reduce memory copy / allocation overhead 

	static vector< vector<double> >* pNew = &(M.temporary_density_vectors1);
	static vector< vector<double> >* pOld = &(M.temporary_density_vectors2);

	// swap the buffers 

	vector< vector<double> >* pTemp = pNew; 
	pNew = pOld; 
	pOld = pTemp; 
	M.p_density_vectors = pNew; 

	static bool reaction_diffusion_shortcuts_are_set = false; 

	static vector<double> constant1 = (1.0 / ( M.mesh.dx * M.mesh.dx )) * M.diffusion_coefficients; 
	static vector<double> constant2 = dt * constant1; 
	static vector<double> constant3 = M.one + dt * M.decay_rates;

	static vector<double> constant4 = M.one - dt * M.decay_rates;

	#pragma omp parallel for
	for( int i=0; i < (*(M.p_density_vectors)).size() ; i++ )
	{
		int number_of_neighbors = M.mesh.connected_voxel_indices[i].size(); 

		double d1 = -1.0 * number_of_neighbors; 

		(*pNew)[i] = (*pOld)[i];  
		(*pNew)[i] *= constant4; 

		for( int j=0; j < number_of_neighbors ; j++ )
		{
			axpy( &(*pNew)[i], constant2, (*pOld)[  M.mesh.connected_voxel_indices[i][j] ] ); 
		}
		vector<double> temp = constant2; 
		temp *= d1; 
		axpy( &(*pNew)[i] , temp , (*pOld)[i] ); 
	}

	return; 
}

};
