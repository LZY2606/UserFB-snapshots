CXX ?= c++
CXXFLAGS ?= -O2 -std=c++11
SRC := $(wildcard ../Recast/Source/*.cpp) $(wildcard ../Detour/Source/*.cpp)
INC := -I../Recast/Include -I../Detour/Include

navbake: navbake.cpp $(SRC)
	$(CXX) $(CXXFLAGS) $(INC) navbake.cpp $(SRC) -o $@

hills.obj: gen_terrain.py
	python3 gen_terrain.py $@ 120 240 6 7

run: navbake hills.obj
	@echo "--- sample-dist 6"
	./navbake hills.obj --sample-dist 6
	@echo "--- sample-dist 2"
	./navbake hills.obj --sample-dist 2

clean:
	rm -f navbake hills.obj

.PHONY: run clean
