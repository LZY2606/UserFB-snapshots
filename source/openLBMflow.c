// openLBMflow v1.0.1 Copyright (C) 2013 LBMflow
// Open Source Lattice Boltzmann Solver
// www.lbmflow.com
// open@lbmflow.com

// LICENSE
// The openLBMflow code is free software: you can redistribute it and/or
// modify it under the terms of the GNU General Public License as
// published by the Free Software Foundation, either version 3 of the
// License, or (at your option) any later version.
// You should have received a copy of the GNU General Public License
// along with this program.  If not, see <http://www.gnu.org/licenses/>.

// DISCLAIMER OF WARRANTY
// The code is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
// GNU General Public License for more details.
// This software may contain errors that could cause failures or loss of data,
// and may be incomplete or contain inaccuracies.  You expressly acknowledge and agree
// that use of the openLBMflow software is at your sole risk.
// The openLBMflow software is provided 'AS IS' and without warranty of any kind.

// To comile use: gcc -O2 -o openLBMflow openLBMflow.c -lm

#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <time.h>
#include <sys/stat.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>


//include file with initial parameters
#include "openLBMFlow_conf.c"

/// Shan-Chen effective mass (pseudo-potential)
#define PSI(r) (1.0-exp(-(r)))


//define lattice constants D3Q19 1/3 1/18 1/36, D2Q9 4/9 1/9 1/36
#ifdef Lattice3D
#define Q 19
double w1 = 18.0, w2 = 36;
double wi[19]= {1.0/3.0, 1.0/18.0, 1.0/36.0, 1.0/18.0, 1.0/36.0, 1.0/18.0, 1.0/36.0, 1.0/18.0, 1.0/36.0, 1.0/36.0, 1.0/18.0, 1.0/36.0, 1.0/36.0, 1.0/18.0, 1.0/36.0, 1.0/36.0, 1.0/36.0, 1.0/36.0, 1.0/36.0};
#else
#define Q 9
double w1 = 9.0, w2 = 36;
double wi[9]= {4.0/9.0, 1.0/9.0, 1.0/36.0, 1.0/9.0, 1.0/36.0, 1.0/9.0, 1.0/36.0, 1.0/9.0, 1.0/36.0};
#endif
double ex[19]= {0.0, 1.0, 1.0, 0.0,-1.0,-1.0,-1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0,-1.0,-1.0, 1.0};
double ey[19]= {0.0, 0.0, 1.0, 1.0, 1.0, 0.0,-1.0,-1.0,-1.0, 1.0, 0.0,-1.0,-1.0, 0.0, 1.0, 0.0, 0.0, 0.0, 0.0};
double ez[19]= {0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 1.0, 1.0, 1.0,-1.0,-1.0,-1.0, 1.0, 1.0,-1.0,-1.0};

/// index of node (x,y,z) in the flat field arrays
#define ID(x,y,z) ((((x)*ny)+(y))*nz+(z))
/// index of distribution function k of node (x,y,z) in the flat arrays
#define FQ(x,y,z,k) ((ID(x,y,z))*Q+(k))

//define global variables
int *solid;
double *rho, *ux, *uy, *uz, *psi;
double *fp, *fn, *tmp_f;
FILE *errorfile;
int x, y, z, k, t, bot, top, lef, rig, fro, bac, error;
double feq[19], tmp_fn[19];
double tmp, tmp_rho, tmp_phi, tmp_ux, tmp_uy, tmp_uz, vel1, vel2, vel3, uxyz2, ux2, uy2, uz2, uxy, uxz, uyz, uxy2, uxz2, uyz2;
double grad_phi_x, grad_phi_y, grad_phi_z, body_force_x, body_force_y, body_force_z;
double force_x, force_y, force_z;
double Speed, step_now, time_now, mass;

//define function prototypes
void initialize_memory();
void initialize_boundary(int boundary_bot, int boundary_top, int boundary_lef, int boundary_rig, int boundary_fro, int boundary_bac, double rho_boundary);
void initialize_density(double density);
void initialize_distrFunc();
void finalise();
void initialize_droplet(int dx, int dy, int dz, int dr, int drop);
void update();
void boundary(int x, int y, int z);
void streaming_boundary(int x, int y, int z);
void outputSave();
void massConservation();
void writeVTK(int t, int nx, int ny, int nz, double *rho, int write_rho, double *pre, int write_pre, double *ux, double *uy, double *uz, int write_vel, char *directory, char *filename);
void write_collection_pvd(int t, int nx, int ny, int nz, double *array, char *directory, char *filename);



int main(int argc, char **argv)
{
    printf("openLBMflow v1.0.0 (c) 2010 www.lbmflow.com\n");
    initialize_memory();
    initialize_boundary(boundary_bot, boundary_top, boundary_lef, boundary_rig, boundary_fro, boundary_bac, rho_boundary);
    initialize_density( rhol );
    if (d1r>0) initialize_droplet(d1x, d1y, d1z, d1r, drop1);  //droplet 1
    if (d2r>0) initialize_droplet(d2x, d2y, d2z, d2r, drop2);  //droplet 2
    //droplet 3 initialize_droplet(dx, dy, dz, dr, drop);
    initialize_distrFunc();

    ///main iteration loop
    for (t=0; t<=time_total; t++)
    {
        if (t%time_save==0)
        {
            outputSave(); //save output to VTK image file
        }
        update(); //calculate distribution function for next time step
        if (error != 0)
        {
            // exit with error
            return 1;
        }
    }
    finalise(); //free allocated memory
    return 0; //exit program
}




void initialize_memory()
{
    int n;
    mass = 0;
    error = 0;
#ifndef Lattice3D
    nz=1;
#endif
    /// Allocate RAM memory (single contiguous block per field)
    n     = nx*ny*nz;
    solid = calloc(n, sizeof(*solid));
    rho   = calloc(n, sizeof(*rho));
    ux    = calloc(n, sizeof(*ux));
    uy    = calloc(n, sizeof(*uy));
    uz    = calloc(n, sizeof(*uz));
    psi   = calloc(n, sizeof(*psi));
    fp    = calloc((size_t)n*Q, sizeof(*fp));
    fn    = calloc((size_t)n*Q, sizeof(*fn));
    if (solid==NULL || rho==NULL || ux==NULL || uy==NULL || uz==NULL || psi==NULL || fp==NULL || fn==NULL)
    {
        printf("Memory allocation failed. Exiting....");
        exit(1);
    }

#ifdef MultiPhase
#else
    rhol = 1.0;
    rhoh = 1.0;
    G = 0.0;
#endif

    write_collection_pvd(t, nx, ny, nz, rho, "output", "openLBMflow");
}

void initialize_boundary(int boundary_bot, int boundary_top, int boundary_lef, int boundary_rig, int boundary_fro, int boundary_bac, double rho_boundary)
{
    ///Initialize type of nodes
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
                solid[ID(x,y,z)] = 0;
            }
        }
    }

    ///Define Bounce Back Boundary
    for (x=0; x<nx; x++)
    {
        for (z=0; z<nz; z++)
        {
            if (boundary_bot>0)
            {
                y=0;      // node on bottom boundary
                solid[ID(x,y,z)] = 1;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
                if (bot_wall_speed!=0)
                {
                    ux[ID(x,y,z)]=bot_wall_speed;
                    uy[ID(x,y,z)]=0;
                    uz[ID(x,y,z)]=0;
                }
            }
            if (boundary_top>0)
            {
                y=ny-1;    // node on top boundary
                solid[ID(x,y,z)] = 2;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
                if (top_wall_speed!=0)
                {
                    ux[ID(x,y,z)]=top_wall_speed;
                    uy[ID(x,y,z)]=0;
                    uz[ID(x,y,z)]=0;
                }
            }
        }
    }

    for (y=0; y<ny; y++)
    {
        for (z=0; z<nz; z++)
        {
            if (boundary_lef>0)
            {
                x=0;      // node on left boundary
                solid[ID(x,y,z)] = 3;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
            }
            if (boundary_rig>0)
            {
                x=nx-1;    // node on right boundary
                solid[ID(x,y,z)] = 4;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
            }
        }
    }

    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            if (boundary_fro>0)
            {
                z=0;       // node on front boundary
                solid[ID(x,y,z)] = 5;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
            }
            if (boundary_bac>0)
            {
                z=nz-1;    // node on back boundary
                solid[ID(x,y,z)] = 6;
                rho[ID(x,y,z)] = rho_boundary*(rhoh-rhol)+rhol;
            }
        }
    }
}

void initialize_density(double density)
{
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
                if (solid[ID(x,y,z)] == 0)
                {
                    rho[ID(x,y,z)] = density;
                }
            }
        }
    }
}


void initialize_distrFunc()
{
    /// body_force vector
    body_force_x =  body_force*sin(body_force_dir/(180.0/M_PI));
    body_force_y = -body_force*cos(body_force_dir/(180.0/M_PI));
    body_force_z = 0;

    tmp_ux = 0.0;
    tmp_uy = 0.0;
    tmp_uz = 0.0;

    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
#ifdef MultiPhase
                //effective mass of solid nodes (wall density is constant)
                psi[ID(x,y,z)] = PSI(rho[ID(x,y,z)]);
#endif
                if (solid[ID(x,y,z)] == 0)
                {
                    ux[ID(x,y,z)] = tmp_ux;
                    uy[ID(x,y,z)] = tmp_uy;
#ifdef Lattice3D
                    uz[ID(x,y,z)] = tmp_uz;
#endif
                    for (k=0; k<Q; k++)
                    {
#ifdef Lattice3D
                        vel1 = ex[k]*ux[ID(x,y,z)] + ey[k]*uy[ID(x,y,z)] + ez[k]*uz[ID(x,y,z)];
                        vel3 = ux[ID(x,y,z)]*ux[ID(x,y,z)] + uy[ID(x,y,z)]*uy[ID(x,y,z)] +  uz[ID(x,y,z)]*uz[ID(x,y,z)];
#else
                        vel1 = ex[k]*ux[ID(x,y,z)] + ey[k]*uy[ID(x,y,z)];
                        vel3 = ux[ID(x,y,z)]*ux[ID(x,y,z)] + uy[ID(x,y,z)]*uy[ID(x,y,z)];
#endif
                        vel2 = vel1 * vel1;
                        feq[k] = wi[k]*rho[ID(x,y,z)]*(1.0 + 3.0*vel1 + 4.5*vel2 - 1.5*vel3);
                        fp[FQ(x,y,z,k)] = feq[k];
                        fn[FQ(x,y,z,k)] = feq[k];
                    } //end of k loop
                } //end of solid
            }//end of z loop
        } //end of y loop
    } //end of x loop
}


void initialize_droplet(int dx, int dy, int dz, int dr, int drop)
{
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
                if (solid[ID(x,y,z)] == 0)
                {
                    double dx2, dy2, dz2, radius;
                    dx2 = ((double)(x - dx))*((double)(x - dx));
                    dy2 = ((double)(y - dy))*((double)(y - dy));
#ifdef Lattice3D
                    dz2 = ((double)(z - dz))*((double)(z - dz));
#else
                    dz2 = 0.0;
#endif
                    radius  = sqrt(dx2 + dy2 + dz2);
                    tmp = 0.5 * ( (rhoh + rhol) - drop * (rhoh - rhol) * tanh ((radius - dr) / ifaceW * 2.0) );
                    if (tmp>rho[ID(x,y,z)]) rho[ID(x,y,z)] = tmp;
                }
            }
        }
    }
}

void update()
{
    int id, dR, dL, dT, dB;
    int sx = ny*nz;  //stride between x-planes in the flat arrays
    int sy = nz;     //stride between y-rows in the flat arrays
#ifdef Lattice3D
    int dBac, dFro;
#endif

    //First sweep: density and Shan-Chen effective mass from the current
    //distribution functions. The interaction force below is computed from
    //this consistent density field (computing it node by node while
    //overwriting rho would mix old and new densities and break the
    //symmetry of the force).
    id = 0;
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++, id++)
            {
                if (solid[id]==0)
                {
                    double *f = &fp[id*Q];
                    tmp_rho = 0.0;
                    for (k=0; k<Q; k++) tmp_rho += f[k];
                    if ( (tmp_rho!=tmp_rho)&&(error == 0) )
                    {
                        error = 1;
                        printf("Exit with error in node x=%d y=%d z=%d at Timestep=%d\n", x, y, z, t);
                        errorfile = fopen("error.log","w");
                        fprintf(errorfile, "Exit with error in node x=%d y=%d z=%d at Timestep=%d\n", x, y, z, t);
                        fclose(errorfile);
                    }
                    rho[id] = tmp_rho;
#ifdef MultiPhase
                    psi[id] = PSI(tmp_rho);
#endif
                }
            }
        }
    }

    //Second sweep: velocity, interaction force, collision and streaming
    {
    double itau = 1.0/tau;      //inverse relaxation time
    double omtau = 1.0 - itau;  //1 - 1/tau
    double irho, grho, wrho;
    id = 0;
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++, id++)
            {
                if (solid[id]==0)
                {
                    double *f = &fp[id*Q];
                    //calculate ux, uy
                    tmp_rho = rho[id];
                    irho = 1.0/tmp_rho;
#ifdef Lattice3D
                    tmp_ux  = (f[1]+f[2]+f[8]-f[4]-f[5]-f[6]+f[15]+f[18]-f[16]-f[17])*irho;
                    tmp_uy  = (f[2]+f[3]+f[4]-f[6]-f[7]-f[8]+f[9]+f[14]-f[11]-f[12])*irho;
                    tmp_uz  = (f[9]+f[10]+f[11]-f[12]-f[13]-f[14]+f[15]+f[16]-f[17]-f[18])*irho;
#else
                    tmp_ux  = (f[1]+f[2]+f[8]-f[4]-f[5]-f[6])*irho;
                    tmp_uy  = (f[2]+f[3]+f[4]-f[6]-f[7]-f[8])*irho;
#endif
                    //body force
                    force_x = body_force_x;
                    force_y = body_force_y;
#ifdef Lattice3D
                    force_z = body_force_z;
#endif
                    //offsets of the periodic neighbour nodes
                    dR = (x+1<nx) ?  sx : -(nx-1)*sx;
                    dL = (x>0)    ? -sx :  (nx-1)*sx;
                    dT = (y+1<ny) ?  sy : -(ny-1)*sy;
                    dB = (y>0)    ? -sy :  (ny-1)*sy;
#ifdef Lattice3D
                    dBac = (z+1<nz) ?  1 : -(nz-1);
                    dFro = (z>0)    ? -1 :  (nz-1);
#endif
#ifdef MultiPhase
                    tmp_phi = psi[id];
                    // calculate gradient psi-gradient
                    grad_phi_x = (psi[id+dR]-psi[id+dL])/w1;
                    grad_phi_y = (psi[id+dT]-psi[id+dB])/w1;
                    grad_phi_x+= (psi[id+dR+dT]-psi[id+dL+dT]+psi[id+dR+dB]-psi[id+dL+dB])/w2;
                    grad_phi_y+= (psi[id+dR+dT]+psi[id+dL+dT]-psi[id+dL+dB]-psi[id+dR+dB])/w2;
#ifdef Lattice3D
                    // 3d part
                    grad_phi_z = (psi[id+dBac]-psi[id+dFro])/w1;
                    grad_phi_z+= (psi[id+dR+dBac]+psi[id+dL+dBac]-psi[id+dL+dFro]-psi[id+dR+dFro])/w2;
                    grad_phi_x+= (psi[id+dR+dBac]-psi[id+dL+dBac]+psi[id+dR+dFro]-psi[id+dL+dFro])/w2;
                    grad_phi_y+= (psi[id+dT+dBac]+psi[id+dT+dFro]-psi[id+dB+dBac]-psi[id+dB+dFro])/w2;
                    grad_phi_z+= (psi[id+dT+dBac]+psi[id+dB+dBac]-psi[id+dB+dFro]-psi[id+dT+dFro])/w2;
#endif
                    // interparticule potential
                    grho = -G*tmp_phi*irho;
                    force_x += grho*grad_phi_x;
                    force_y += grho*grad_phi_y;
#ifdef Lattice3D
                    force_z += grho*grad_phi_z;
#endif
#endif //end MultiPhase

                    //interparticule potential in equilibrium velocity
                    tmp_ux += tau*force_x;
                    tmp_uy += tau*force_y;
#ifdef Lattice3D
                    tmp_uz += tau*force_z;
#endif

                    //store the macroscopic fluid velocity for output
                    //(equilibrium velocity corrected by half the force)
                    ux[id] = tmp_ux - (tau-0.5)*force_x;
                    uy[id] = tmp_uy - (tau-0.5)*force_y;
#ifdef Lattice3D
                    uz[id] = tmp_uz - (tau-0.5)*force_z;
                    uxyz2 = (tmp_ux)*(tmp_ux) + (tmp_uy)*(tmp_uy) + (tmp_uz)*(tmp_uz);
#else
                    uxyz2 = (tmp_ux)*(tmp_ux) + (tmp_uy)*(tmp_uy);
#endif
                    ux2 = tmp_ux*tmp_ux;
                    uy2 = tmp_uy*tmp_uy;
                    uz2 = tmp_uz*tmp_uz;
                    uxy2 = ux2+uy2;
                    uxz2 = ux2+uz2;
                    uyz2 = uy2+uz2;
                    uxy = 2.0*tmp_ux*tmp_uy;
                    uxz = 2.0*tmp_ux*tmp_uz;
                    uyz = 2.0*tmp_uy*tmp_uz;

                    wrho = tmp_rho*itau; //rho/tau used by the equilibrium below
                    tmp_fn[0] = f[0]*omtau + (wi[0]*wrho*(1.0 - 1.5*uxyz2));
                    tmp_fn[1] = f[1]*omtau + (wi[1]*wrho*(1.0 + 3.0*tmp_ux             + 4.5*ux2        - 1.5*uxyz2));
                    tmp_fn[2] = f[2]*omtau + (wi[2]*wrho*(1.0 + 3.0*(+tmp_ux+tmp_uy)   + 4.5*(uxy2+uxy) - 1.5*uxyz2));
                    tmp_fn[3] = f[3]*omtau + (wi[3]*wrho*(1.0 + 3.0*tmp_uy             + 4.5*uy2        - 1.5*uxyz2));
                    tmp_fn[4] = f[4]*omtau + (wi[4]*wrho*(1.0 + 3.0*(-tmp_ux+tmp_uy)   + 4.5*(uxy2-uxy) - 1.5*uxyz2));
                    tmp_fn[5] = f[5]*omtau + (wi[5]*wrho*(1.0 - 3.0*tmp_ux             + 4.5*ux2        - 1.5*uxyz2));
                    tmp_fn[6] = f[6]*omtau + (wi[6]*wrho*(1.0 + 3.0*(-tmp_ux-tmp_uy)   + 4.5*(uxy2+uxy) - 1.5*uxyz2));
                    tmp_fn[7] = f[7]*omtau + (wi[7]*wrho*(1.0 - 3.0*tmp_uy             + 4.5*uy2        - 1.5*uxyz2));
                    tmp_fn[8] = f[8]*omtau + (wi[8]*wrho*(1.0 + 3.0*(+tmp_ux-tmp_uy)   + 4.5*(uxy2-uxy) - 1.5*uxyz2));
#ifdef Lattice3D
                    tmp_fn[9]  = f[9]*omtau  + (wi[9] *wrho*(1.0 + 3.0*(+tmp_uy+tmp_uz)   + 4.5*(uyz2+uyz) - 1.5*uxyz2));
                    tmp_fn[10] = f[10]*omtau + (wi[10]*wrho*(1.0 + 3.0*(+tmp_uz       )   + 4.5*(uz2     ) - 1.5*uxyz2));
                    tmp_fn[11] = f[11]*omtau + (wi[11]*wrho*(1.0 + 3.0*(-tmp_uy+tmp_uz)   + 4.5*(uyz2-uyz) - 1.5*uxyz2));
                    tmp_fn[12] = f[12]*omtau + (wi[12]*wrho*(1.0 + 3.0*(-tmp_uy-tmp_uz)   + 4.5*(uyz2+uyz) - 1.5*uxyz2));
                    tmp_fn[13] = f[13]*omtau + (wi[13]*wrho*(1.0 + 3.0*(-tmp_uz       )   + 4.5*(uz2     ) - 1.5*uxyz2));
                    tmp_fn[14] = f[14]*omtau + (wi[14]*wrho*(1.0 + 3.0*(+tmp_uy-tmp_uz)   + 4.5*(uyz2-uyz) - 1.5*uxyz2));
                    tmp_fn[15] = f[15]*omtau + (wi[15]*wrho*(1.0 + 3.0*(+tmp_ux+tmp_uz)   + 4.5*(uxz2+uxz) - 1.5*uxyz2));
                    tmp_fn[16] = f[16]*omtau + (wi[16]*wrho*(1.0 + 3.0*(-tmp_ux+tmp_uz)   + 4.5*(uxz2-uxz) - 1.5*uxyz2));
                    tmp_fn[17] = f[17]*omtau + (wi[17]*wrho*(1.0 + 3.0*(-tmp_ux-tmp_uz)   + 4.5*(uxz2+uxz) - 1.5*uxyz2));
                    tmp_fn[18] = f[18]*omtau + (wi[18]*wrho*(1.0 + 3.0*(+tmp_ux-tmp_uz)   + 4.5*(uxz2-uxz) - 1.5*uxyz2));
#endif

                    //streaming to the neighbour nodes
                    fn[(id)*Q+0]          = tmp_fn[0];
                    fn[(id+dR)*Q+1]       = tmp_fn[1];
                    fn[(id+dR+dT)*Q+2]    = tmp_fn[2];
                    fn[(id+dT)*Q+3]       = tmp_fn[3];
                    fn[(id+dL+dT)*Q+4]    = tmp_fn[4];
                    fn[(id+dL)*Q+5]       = tmp_fn[5];
                    fn[(id+dL+dB)*Q+6]    = tmp_fn[6];
                    fn[(id+dB)*Q+7]       = tmp_fn[7];
                    fn[(id+dR+dB)*Q+8]    = tmp_fn[8];
#ifdef Lattice3D
                    fn[(id+dT+dBac)*Q+9]  = tmp_fn[9];
                    fn[(id+dBac)*Q+10]    = tmp_fn[10];
                    fn[(id+dB+dBac)*Q+11] = tmp_fn[11];
                    fn[(id+dB+dFro)*Q+12] = tmp_fn[12];
                    fn[(id+dFro)*Q+13]    = tmp_fn[13];
                    fn[(id+dT+dFro)*Q+14] = tmp_fn[14];
                    fn[(id+dR+dBac)*Q+15] = tmp_fn[15];
                    fn[(id+dL+dBac)*Q+16] = tmp_fn[16];
                    fn[(id+dL+dFro)*Q+17] = tmp_fn[17];
                    fn[(id+dR+dFro)*Q+18] = tmp_fn[18];
#endif
                }
            }
        }
    }
    } //end of second sweep

    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
                if (solid[ID(x,y,z)]!=0)
                {
                    boundary(x, y, z);
                    streaming_boundary(x, y, z);
                }
            }
        }
    }
    //swiching the pointers of distribution functions
    tmp_f = fp;
    fp  = fn;
    fn  = tmp_f;
}

void boundary(int x, int y, int z)
{
    // Half-Way bounce back
    tmp = fn[FQ(x,y,z,1)];
    fn[FQ(x,y,z,1)] = fn[FQ(x,y,z,5)];
    fn[FQ(x,y,z,5)] = tmp;

    tmp = fn[FQ(x,y,z,2)];
    fn[FQ(x,y,z,2)] = fn[FQ(x,y,z,6)];
    fn[FQ(x,y,z,6)] = tmp;

    tmp = fn[FQ(x,y,z,3)];
    fn[FQ(x,y,z,3)] = fn[FQ(x,y,z,7)];
    fn[FQ(x,y,z,7)] = tmp;

    tmp = fn[FQ(x,y,z,4)];
    fn[FQ(x,y,z,4)] = fn[FQ(x,y,z,8)];
    fn[FQ(x,y,z,8)] = tmp;

    if (top_wall_speed != 0) //mouving top wall
    {
        fn[FQ(x,y,z,6)] -= top_wall_speed*rho[ID(x,y,z)]/6;
        fn[FQ(x,y,z,8)] += top_wall_speed*rho[ID(x,y,z)]/6;
    }
    if (bot_wall_speed != 0) //mouving bottom wall
    {
        fn[FQ(x,y,z,2)] += bot_wall_speed*rho[ID(x,y,z)]/6;
        fn[FQ(x,y,z,4)] -= bot_wall_speed*rho[ID(x,y,z)]/6;
    }

#ifdef Lattice3D
    tmp = fn[FQ(x,y,z,9)];
    fn[FQ(x,y,z,9)] = fn[FQ(x,y,z,12)];
    fn[FQ(x,y,z,12)] = tmp;

    tmp = fn[FQ(x,y,z,10)];
    fn[FQ(x,y,z,10)] = fn[FQ(x,y,z,13)];
    fn[FQ(x,y,z,13)] = tmp;

    tmp = fn[FQ(x,y,z,14)];
    fn[FQ(x,y,z,14)] = fn[FQ(x,y,z,11)];
    fn[FQ(x,y,z,11)] = tmp;

    tmp = fn[FQ(x,y,z,15)];
    fn[FQ(x,y,z,15)] = fn[FQ(x,y,z,17)];
    fn[FQ(x,y,z,17)] = tmp;

    tmp = fn[FQ(x,y,z,18)];
    fn[FQ(x,y,z,18)] = fn[FQ(x,y,z,16)];
    fn[FQ(x,y,z,16)] = tmp;
#endif
}

void streaming_boundary(int x, int y, int z)
{
    top = (y+1)%ny;
    bot = (y+ny-1)%ny;
    rig = (x+1)%nx;
    lef = (x+nx-1)%nx;

    fn[FQ(x,y,z,0)]     = fn[FQ(x,y,z,0)];
    fn[FQ(rig,y,z,1)]   = fn[FQ(x,y,z,1)];
    fn[FQ(rig,top,z,2)] = fn[FQ(x,y,z,2)];
    fn[FQ(x,top,z,3)]   = fn[FQ(x,y,z,3)];
    fn[FQ(lef,top,z,4)] = fn[FQ(x,y,z,4)];
    fn[FQ(lef,y,z,5)]   = fn[FQ(x,y,z,5)];
    fn[FQ(lef,bot,z,6)] = fn[FQ(x,y,z,6)];
    fn[FQ(x,bot,z,7)]   = fn[FQ(x,y,z,7)];
    fn[FQ(rig,bot,z,8)] = fn[FQ(x,y,z,8)];

#ifdef Lattice3D
    bac = (z+1)%nz;
    fro = (z+nz-1)%nz;

    fn[FQ(x,top,bac,9)]  = fn[FQ(x,y,z,9)];
    fn[FQ(x,y,bac,10)]   = fn[FQ(x,y,z,10)];
    fn[FQ(x,bot,bac,11)] = fn[FQ(x,y,z,11)];
    fn[FQ(x,bot,fro,12)] = fn[FQ(x,y,z,12)];
    fn[FQ(x,y,fro,13)]   = fn[FQ(x,y,z,13)];
    fn[FQ(x,top,fro,14)] = fn[FQ(x,y,z,14)];
    fn[FQ(rig,y,bac,15)] = fn[FQ(x,y,z,15)];
    fn[FQ(lef,y,bac,16)] = fn[FQ(x,y,z,16)];
    fn[FQ(lef,y,fro,17)] = fn[FQ(x,y,z,17)];
    fn[FQ(rig,y,fro,18)] = fn[FQ(x,y,z,18)];
#endif
}


void outputSave()
{
    writeVTK(t, nx, ny, nz, rho, save_rho, rho, save_pre, ux, uy, uz, save_vel, "output", "openLBMflow");

    //check mass conservation for debug only
    //massConservation();

    //Calculate Mega Lattice Site Update per second MLSU/s
    Speed = (nx*ny*nz)*(t-step_now)/((clock() - time_now)/CLOCKS_PER_SEC)/1000000.0;
    step_now = t;
    time_now = clock();
    if (mass == 0) printf("t=%d\tSpeed=%f MLUP/s\n", t, Speed);
    else printf("t=%d\tSpeed=%f MLUP/s mass=%f\n", t, Speed, mass);
}

void massConservation()
{
    mass = 0.0;
    for (x=0; x<nx; x++)
    {
        for (y=0; y<ny; y++)
        {
            for (z=0; z<nz; z++)
            {
                mass += rho[ID(x,y,z)];
            }
        }
    }
}

void writeVTK(int t, int nx, int ny, int nz, double *rho, int write_rho, double *pre, int write_pre, double *ux, double *uy, double *uz, int write_vel, char *directory, char *filename)

{
    int x,y,z,dir;
    char dataFileName[255];
    FILE *dataFile;
#ifdef WIN32
    dir = mkdir(directory);
#else
    dir = mkdir(directory,0777);
#endif
    if (dir!=0 && errno!=EEXIST) printf("Error: Can't create output directory!\n");
    sprintf(dataFileName,"%s/%s_%07d.vti",directory,filename,t);
    dataFile = fopen(dataFileName,"w");
    fprintf(dataFile, "<?xml version=\"1.0\"?>\n");
    fprintf(dataFile, "<!-- openLBMflow v1.0.1, www.lbmflow.com -->\n");
    fprintf(dataFile, "<VTKFile type=\"ImageData\" version=\"0.1\" byte_order=\"LittleEndian\">\n");
    fprintf(dataFile, "  <ImageData WholeExtent=\"0 %d 0 %d 0 %d\" Origin=\"0 0 0\" Spacing=\"1 1 1\">\n",nx-1,ny-1,nz-1);
    fprintf(dataFile, "  <Piece Extent=\"0 %d 0 %d 0 %d\">\n",nx-1,ny-1,nz-1);
    fprintf(dataFile, "    <PointData Scalars=\"scalars\">\n");

    //write density
    if (write_rho != 0)
    {
        fprintf(dataFile, "      <DataArray type=\"Float32\" Name=\"Density\" NumberOfComponents=\"1\" format=\"ascii\">\n");
        for (z=0; z<nz; z++)
        {
            for (y=0; y<ny; y++)
            {
                for (x=0; x<nx; x++)
                {
                    fprintf(dataFile,"%.4e ", rho[ID(x,y,z)]);
                }
                fprintf(dataFile, "\n");
            }
        }
        fprintf(dataFile, "      </DataArray>\n");
    }

    //write pressure
    if (write_pre != 0)
    {
        fprintf(dataFile, "      <DataArray type=\"Float32\" Name=\"Pressure\" NumberOfComponents=\"1\" format=\"ascii\">\n");
        for (z=0; z<nz; z++)
        {
            for (y=0; y<ny; y++)
            {
                for (x=0; x<nx; x++)
                {
#ifdef MultiPhase
                    fprintf(dataFile,"%.4e ", rho[ID(x,y,z)]/3.0 + G*PSI(rho[ID(x,y,z)])*PSI(rho[ID(x,y,z)])/6.0);
#else
                    fprintf(dataFile,"%.4e ", rho[ID(x,y,z)]/3.0);
#endif
                }
                fprintf(dataFile, "\n");
            }
        }
        fprintf(dataFile, "      </DataArray>\n");
    }

    //fprintf(dataFile, "    <PointData Vectors=\"Velocity\">\n");
    //write velocity
    if (write_vel != 0)
    {
        fprintf(dataFile, "      <DataArray type=\"Float32\" Name=\"Velocity\" NumberOfComponents=\"3\" format=\"ascii\">\n");
        for (z=0; z<nz; z++)
        {
            for (y=0; y<ny; y++)
            {
                for (x=0; x<nx; x++)
                {
                    fprintf(dataFile,"%.4e ", ux[ID(x,y,z)]);
                    fprintf(dataFile,"%.4e ", uy[ID(x,y,z)]);
#ifdef Lattice3D
                    fprintf(dataFile,"%.4e ", uz[ID(x,y,z)]);
#else
                    fprintf(dataFile,"%d ", 0);
#endif

                }
                fprintf(dataFile, "\n");
            }
        }
        fprintf(dataFile, "      </DataArray>\n");
    }
    //fprintf(dataFile, "    </PointData>\n");


    fprintf(dataFile, "    </PointData>\n");

    fprintf(dataFile, "    <CellData>\n");
    fprintf(dataFile, "    </CellData>\n");
    fprintf(dataFile, "  </Piece>\n");
    fprintf(dataFile, "  </ImageData>\n");

    fprintf(dataFile, "</VTKFile>\n");
    fclose(dataFile);
}

void write_collection_pvd(int t, int nx, int ny, int nz, double *array, char *directory, char *filename)
{
    int x,dir;
    char dataFileName[255];
    FILE *dataFile;
#ifdef WIN32
    dir = mkdir(directory);
#else
    dir = mkdir(directory,0777);
#endif
    if (dir!=0 && errno!=EEXIST) printf("Error: Can't create output directory!\n");
    sprintf(dataFileName,"%s/%s.pvd",directory,filename);
    dataFile = fopen(dataFileName,"w");
    fprintf(dataFile, "<?xml version=\"1.0\"?>\n");
    fprintf(dataFile, "<!-- openLBMflow v1.0.1, www.lbmflow.com -->\n");
    fprintf(dataFile, "<VTKFile type=\"Collection\" version=\"0.1\" byte_order=\"LittleEndian\">\n");
    fprintf(dataFile, "  <Collection>\n");
    for (x=0; x<=time_total; x += time_save)
    {
        fprintf(dataFile, "    <DataSet  timestep=\"%d\" group=\"\" part=\"%d\" file=\"%s_%07d.vti\"/>\n",x,0,filename,x);
    }
    fprintf(dataFile, "  </Collection>\n");
    fprintf(dataFile, "</VTKFile>\n");
    fclose(dataFile);
}

void finalise()
{
    //free allocated memory
    free(solid);
    free(fp);
    free(fn);
    free(rho);
    free(ux);
    free(uy);
    free(uz);
    free(psi);
}
