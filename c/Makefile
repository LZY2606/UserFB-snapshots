# Serial build of miniWeather without MPI or PnetCDF.
#   make NX=200 NZ=100 SIM_TIME=1000 OUT_FREQ=100 DATA_SPEC=DATA_SPEC_THERMAL
NX        ?= 100
NZ        ?= 50
SIM_TIME  ?= 1000
OUT_FREQ  ?= 10
DATA_SPEC ?= DATA_SPEC_THERMAL
CXX       ?= c++
CXXFLAGS  ?= -O2
EXTRA     ?=

DEFS = -D_NX=$(NX) -D_NZ=$(NZ) -D_SIM_TIME=$(SIM_TIME) -D_OUT_FREQ=$(OUT_FREQ) -D_DATA_SPEC=$(DATA_SPEC)

serial: miniWeather_serial.cpp mpi_stub/mpi.h FORCE
	$(CXX) $(CXXFLAGS) $(EXTRA) -Impi_stub $(DEFS) miniWeather_serial.cpp -o serial

serial_test: miniWeather_serial.cpp mpi_stub/mpi.h
	$(CXX) $(CXXFLAGS) -Impi_stub -D_NX=100 -D_NZ=50 -D_SIM_TIME=400 -D_OUT_FREQ=400 -D_DATA_SPEC=DATA_SPEC_THERMAL miniWeather_serial.cpp -o serial_test

test: serial_test
	./check_output.sh ./serial_test 1e-13 4.5e-5

clean:
	rm -f serial serial_test serial_test.output output.bin

FORCE:
.PHONY: test clean FORCE
