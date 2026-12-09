CXX ?= c++
CXXFLAGS ?= -O2 -std=c++17 -w
SRC = code/ScreamTx.cpp code/ScreamV2Tx.cpp code/ScreamV2TxStream.cpp code/ScreamRx.cpp code/RtpQueue.cpp sim/owd_sim.cpp

all: build/owd_sim

build/owd_sim: $(SRC) code/*.h
	mkdir -p build
	$(CXX) $(CXXFLAGS) -o $@ $(SRC)

# Same link, same traffic; only the receiver clock is shifted.
repro: build/owd_sim
	@echo "== receiver clock +5000 s"; ./build/owd_sim rx_off=5000 start=3000
	@echo "== receiver clock -0.05 s"; ./build/owd_sim rx_off=-0.05 start=3000

clean:
	rm -rf build

.PHONY: all repro clean
