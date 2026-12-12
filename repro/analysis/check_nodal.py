import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

run = sys.argv[1] if len(sys.argv) > 1 else os.path.join(HERE, "run_new")
cdm = glob.glob(os.path.join(run, "Cache", "*.cdm"))[0]
g = CdmGrid(cdm)
bad = 0
for l in range(len(g.nodes[0])):
    if g.nodes[0][l] == 1.7976931348623157e308:
        continue
    p = g.node_position(l)
    v = g.interpolate(0, p)
    if v != v or abs(v - g.nodes[0][l]) > 1e-9 * max(1.0, abs(g.nodes[0][l])):
        bad += 1
        if bad <= 5:
            print("mismatch at", l, p, "coeff", g.nodes[0][l], "interp", v)
print("total nodes with nodal interpolation mismatch:", bad, "of", len(g.nodes[0]))
