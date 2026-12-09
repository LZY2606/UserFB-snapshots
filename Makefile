CXX ?= c++
CXXFLAGS ?= -std=c++11 -O2

all: objstat

objstat: tools/objstat.cc tiny_obj_loader.h
	$(CXX) $(CXXFLAGS) -I. tools/objstat.cc -o objstat

data/scene.obj: tools/gen_scene.py
	mkdir -p data
	python3 tools/gen_scene.py data/scene.obj

data/scan/scan.obj: tools/gen_scene.py
	mkdir -p data/scan
	python3 tools/gen_scene.py data/scan/scan.obj --single-group --seed 2

# CAD-style export: many groups and material switches.
bench: objstat data/scene.obj
	ls -l data/scene.obj
	./objstat data/scene.obj data/

# Scanner-style export: one group, one material.
bench-scan: objstat data/scan/scan.obj
	ls -l data/scan/scan.obj
	./objstat data/scan/scan.obj data/scan/

clean:
	rm -rf objstat data

.PHONY: all bench bench-scan clean
