CXX ?= c++
CXXFLAGS = -std=c++11 -O1 -MMD -MP
CORE := $(filter-out units/fftw_interface.cpp,$(wildcard units/*.cpp))
OBJ := $(patsubst units/%.cpp,.task-build/units/%.o,$(CORE)) .task-build/units/fftw_disabled.o
all: .task-build/lossywav .task-build/baseline
.task-build/units/%.o: units/%.cpp
	@mkdir -p .task-build/units
	$(CXX) $(CXXFLAGS) -c $< -o $@
.task-build/units/fftw_disabled.o: task_support/fftw_disabled.cpp
	@mkdir -p .task-build/units
	$(CXX) $(CXXFLAGS) -c $< -o $@
.task-build/main.o: lossyWAV.cpp
	@mkdir -p .task-build
	$(CXX) $(CXXFLAGS) -c $< -o $@
.task-build/lossywav: .task-build/main.o $(OBJ)
	$(CXX) $^ -o $@
.task-build/baseline: task_support/baseline.cpp
	@mkdir -p .task-build
	$(CXX) -std=c++11 -O1 $< -o $@
-include $(OBJ:.o=.d) .task-build/main.d
.PHONY: all
