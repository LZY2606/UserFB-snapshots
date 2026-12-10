QLFD := ../quantlib-fd
BOOST_INC := $(shell [ -d /opt/homebrew/include/boost ] && echo /opt/homebrew/include || ([ -d /usr/local/include/boost ] && echo /usr/local/include))
CXXFLAGS ?= -std=c++17 -O2
CPPFLAGS += -I$(QLFD) $(if $(BOOST_INC),-I$(BOOST_INC))

all: qlbench stage qlrecipe qlscan qlspatial qlscan2 qlpremium qltrbdf2 qldetail qlbbs qljoint qlresdep qlrefconv qlaccref qlfinal qlminimax qlscope qlbook qltune qldecision qlfine qldecomp qlrancount qlasym

qlbench: qlbench.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlbench.cpp $(QLFD)/libqlfd.a -o qlbench

stage: stage.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) stage.cpp $(QLFD)/libqlfd.a -o stage

qlrecipe: qlrecipe.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlrecipe.cpp $(QLFD)/libqlfd.a -o qlrecipe

qlscan: qlscan.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlscan.cpp $(QLFD)/libqlfd.a -o qlscan

qlspatial: qlspatial.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlspatial.cpp $(QLFD)/libqlfd.a -o qlspatial

qlscan2: qlscan2.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlscan2.cpp $(QLFD)/libqlfd.a -o qlscan2

qlpremium: qlpremium.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlpremium.cpp $(QLFD)/libqlfd.a -o qlpremium

qltrbdf2: qltrbdf2.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qltrbdf2.cpp $(QLFD)/libqlfd.a -o qltrbdf2

qldetail: qldetail.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qldetail.cpp $(QLFD)/libqlfd.a -o qldetail

qlbbs: qlbbs.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlbbs.cpp $(QLFD)/libqlfd.a -o qlbbs

qljoint: qljoint.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qljoint.cpp $(QLFD)/libqlfd.a -o qljoint

qlresdep: qlresdep.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlresdep.cpp $(QLFD)/libqlfd.a -o qlresdep

qlrefconv: qlrefconv.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlrefconv.cpp $(QLFD)/libqlfd.a -o qlrefconv

qlaccref: qlaccref.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlaccref.cpp $(QLFD)/libqlfd.a -o qlaccref

qlfinal: qlfinal.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlfinal.cpp $(QLFD)/libqlfd.a -o qlfinal

qlminimax: qlminimax.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlminimax.cpp $(QLFD)/libqlfd.a -o qlminimax

qlscope: qlscope.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlscope.cpp $(QLFD)/libqlfd.a -o qlscope

qlalign: qlalign.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlalign.cpp $(QLFD)/libqlfd.a -o qlalign

qlbook: qlbook.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlbook.cpp $(QLFD)/libqlfd.a -o qlbook

qltune: qltune.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qltune.cpp $(QLFD)/libqlfd.a -o qltune

qldecision: qldecision.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qldecision.cpp $(QLFD)/libqlfd.a -o qldecision

qlfine: qlfine.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlfine.cpp $(QLFD)/libqlfd.a -o qlfine

qldecomp: qldecomp.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qldecomp.cpp $(QLFD)/libqlfd.a -o qldecomp

qlrancount: qlrancount.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlrancount.cpp $(QLFD)/libqlfd.a -o qlrancount

qlasym: qlasym.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) qlasym.cpp $(QLFD)/libqlfd.a -o qlasym

dbgcond: dbgcond.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) dbgcond.cpp $(QLFD)/libqlfd.a -o dbgcond

stage2: stage2.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) stage2.cpp $(QLFD)/libqlfd.a -o stage2

micro: micro.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) micro.cpp $(QLFD)/libqlfd.a -o micro

ab: ab.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) ab.cpp $(QLFD)/libqlfd.a -o ab

micro2: micro2.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) micro2.cpp $(QLFD)/libqlfd.a -o micro2

regress: regress.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) regress.cpp $(QLFD)/libqlfd.a -o regress

thetatest: thetatest.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) thetatest.cpp $(QLFD)/libqlfd.a -o thetatest

schemetest: schemetest.cpp $(QLFD)/libqlfd.a
	$(CXX) $(CXXFLAGS) $(CPPFLAGS) schemetest.cpp $(QLFD)/libqlfd.a -o schemetest

clean:
	rm -f qlbench stage qlrecipe qlscan qlspatial qlscan2 qlpremium qltrbdf2 qldetail qlbbs qljoint qlresdep qlrefconv qlaccref qlfinal qlminimax qlscope qlalign qlbook qltune qldecision qlfine qldecomp qlrancount qlasym

.PHONY: all clean
