# Build one configuration of the model. Run parameters are compile-time constants:
#   make NX=200 NZ=100 SIM_TIME=1000 OUT_FREQ=10 DATA_SPEC=DATA_SPEC_THERMAL
CXX      ?= c++
CXXFLAGS ?= -O2
NX        ?= 200
NZ        ?= 100
SIM_TIME  ?= 1000
OUT_FREQ  ?= 10
DATA_SPEC ?= DATA_SPEC_THERMAL
EXE       ?= build/miniweather

SRCS = $(wildcard src/*.cpp)
DEFS = -D_NX=$(NX) -D_NZ=$(NZ) -D_SIM_TIME=$(SIM_TIME) -D_OUT_FREQ=$(OUT_FREQ) -D_DATA_SPEC=$(DATA_SPEC)

$(EXE): $(SRCS) src/model.h Makefile FORCE
	@mkdir -p $(dir $(EXE))
	$(CXX) $(CXXFLAGS) $(DEFS) -o $(EXE) $(SRCS) -lm

FORCE:

clean:
	rm -rf build

.PHONY: clean FORCE
