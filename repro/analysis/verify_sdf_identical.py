"""Confirm field 0 (distance field) node values are byte-identical old vs new."""
import glob
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from cdm import CdmGrid

old = CdmGrid(glob.glob(os.path.join(HERE, "run_baseline", "Cache", "*.cdm"))[0])
new = CdmGrid(glob.glob(os.path.join(HERE, sys.argv[1], "Cache", "*.cdm"))[0])

assert len(old.nodes[0]) == len(new.nodes[0])
diff = sum(1 for a, b in zip(old.nodes[0], new.nodes[0]) if a != b)
print("field 0 (SDF) nodes: %d, differing values: %d" % (len(old.nodes[0]), diff))
diff1 = sum(1 for a, b in zip(old.nodes[1], new.nodes[1]) if a != b)
print("field 1 (volume) nodes: %d, differing values: %d (expected: only field 1 changes)"
      % (len(old.nodes[1]), diff1))
# cell topology must be identical (no reduction)
same_cells = old.cells == new.cells and old.cell_map == new.cell_map
print("cell topology identical:", same_cells)
