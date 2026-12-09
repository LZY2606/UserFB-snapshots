CXX ?= c++
CXXFLAGS ?= -std=c++17 -O2
INCLUDES = -Icommon/include -Itheta/include
HEADERS = $(wildcard common/include/*) $(wildcard theta/include/*)

.PHONY: repro clean

repro: rollup_report
	./rollup_report

rollup_report: tools/rollup_report.cpp $(HEADERS)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ tools/rollup_report.cpp

clean:
	rm -f rollup_report
