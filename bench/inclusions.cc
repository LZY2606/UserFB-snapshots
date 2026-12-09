// Radical Voronoi tessellation of a random polydisperse packing (radii
// 0.3-0.5 in an L^3 box at unit number density), optionally with a few large
// inclusions mixed in. Prints the total volume, the number of neighbor
// relations and the CPU time spent computing all cells.
//
// usage: ./inclusions L n_inclusions inclusion_radius [seed]
#include "voro++.hh"
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <vector>
using namespace voro;

int main(int argc,char **argv) {
	if(argc<4) {
		fputs("usage: ./inclusions L n_inclusions inclusion_radius [seed]\n",stderr);
		return 1;
	}
	int L=atoi(argv[1]),ninc=atoi(argv[2]);
	double rinc=atof(argv[3]);
	long sd=argc>4?atol(argv[4]):1;
	srand48(sd);
	int n=L*L*L,nx,ny,nz;
	pre_container_poly pc(0,L,0,L,0,L,false,false,false);
	for(int i=0;i<n;i++) {
		double x=L*drand48(),y=L*drand48(),z=L*drand48(),r=0.3+0.2*drand48();
		if(i<ninc) r=rinc;
		pc.put(i,x,y,z,r);
	}
	pc.guess_optimal(nx,ny,nz);
	container_poly con(0,L,0,L,0,L,nx,ny,nz,false,false,false,8);
	pc.setup(con);

	clock_t t0=clock();
	c_loop_all cl(con);
	voronoicell_neighbor c;
	std::vector<int> ne;
	double vol=0;
	long nn=0;
	int cells=0;
	if(cl.start()) do if(con.compute_cell(c,cl)) {
		vol+=c.volume();
		c.neighbors(ne);
		nn+=ne.size();
		cells++;
	} while(cl.inc());
	double t=double(clock()-t0)/CLOCKS_PER_SEC;
	printf("L=%d particles=%d inclusions=%d r=%g  cells=%d volume=%.6f neighbors=%ld  cpu=%.3f s\n",
	       L,n,ninc,rinc,cells,vol,nn,t);
	return 0;
}
