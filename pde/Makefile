# Build the diffusion driver against the header-only amgcl in ../amgcl.
CXX      ?= c++
BOOST    ?= $(shell brew --prefix boost 2>/dev/null || echo /usr)
CXXFLAGS ?= -O2 -DNDEBUG
CXXFLAGS += -std=c++17 -I.. -I$(BOOST)/include

pde_solve: pde_solve.cpp fv2d.hpp $(wildcard ../amgcl/*.hpp ../amgcl/*/*.hpp ../amgcl/*/*/*.hpp)
	$(CXX) $(CXXFLAGS) pde_solve.cpp -o $@

clean:
	rm -f pde_solve

.PHONY: clean
