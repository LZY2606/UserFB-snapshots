#include "PML.h"
#include <string.h>
// usage: PML [key=value ...]
//   nx, ny     grid points of the physical domain (default 100, 100)
//   nt         time levels (default 1000)
//   tend       final time in seconds (default 1e-9)
//   pco        mesh ratio inside the metamaterial block (default 0.5)
//   lapse      write a snapshot every [lapse] steps (default 10)
//   out1,out2  parameter / snapshot files (default 1.txt, 2.txt)
//   problem    sim (default) or mms (plane-wave manufactured-solution check)
//   mmsout     file for the final E of the mms check (default none)
//   quiet      1 to suppress progress output
int main(int argc, char** argv){
	int nx = 100, ny = 100, lapse = 10, quiet = 0, problem = 0;
	long long nt = 1000;
	double tend = 1e-9, pco = 0.5;
	const char *out1 = "1.txt", *out2 = "2.txt", *mmsout = NULL;
	for (int a = 1; a < argc; a++)
	{
		const char* eq = strchr(argv[a], '=');
		if (eq == NULL)
		{
			cerr << "bad argument " << argv[a] << endl;
			return 2;
		}
		string key(argv[a], eq - argv[a]);
		const char* val = eq + 1;
		if (key == "nx") nx = atoi(val);
		else if (key == "ny") ny = atoi(val);
		else if (key == "nt") nt = atoll(val);
		else if (key == "tend") tend = atof(val);
		else if (key == "pco") pco = atof(val);
		else if (key == "lapse") lapse = atoi(val);
		else if (key == "out1") out1 = val;
		else if (key == "out2") out2 = val;
		else if (key == "mmsout") mmsout = val;
		else if (key == "quiet") quiet = atoi(val);
		else if (key == "problem") problem = (strcmp(val, "mms") == 0) ? 1 : 0;
		else
		{
			cerr << "unknown key " << key << endl;
			return 2;
		}
	}
	PML pml(nx, ny, nt, 1, out1, out2);
	pml.bt = tend;
	pml.p_co = pco;
	pml.lapse = lapse > 0 ? lapse : 1;
	pml.problem = problem;
	pml.mmsfn = mmsout;
	pml.verbose = !quiet;
	pml.Solve();
	return 0;
}
