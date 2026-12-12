import glob
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

run = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "run_new")
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)
R = 0.1

l = 2045
x = g.node_position(l)
d0_node = g.nodes[0][l]
print("node", l, "pos", x, "stored d0 coeff =", d0_node, " interp d0 =", g.interpolate(0, x))

# probe SDF around the node
for t in (-0.1, -0.05, 0.0, 0.05, 0.1):
    p = tuple(x[a] + t * (1.0 if a == 0 else 0.0) for a in range(3))
    print("  x+%.2f ex: %s -> sd=%.5f" % (t, p, g.interpolate(0, p)))
# nearest wall is in x (box half 0.5); node x=-0.26 -> distance to x=-0.5 face = 0.24,
# but d0 coeff says 0.04 -> nearest wall must be in z (half 0.25): 0.25-0.21=0.04
for t in (-0.1, -0.05, -0.04, 0.0, 0.05, 0.1):
    p = tuple(x[a] + t * (1.0 if a == 2 else 0.0) for a in range(3))
    print("  z+%.2f: %s -> sd=%.5f" % (t, p, g.interpolate(0, p)))
