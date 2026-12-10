# Minimal offline build of vcftools (no autotools needed). Requires a C++11 compiler and zlib.
CXX ?= c++
CC ?= cc
CXXFLAGS ?= -O2 -std=c++11 -w
CFLAGS ?= -O2 -w
CPPFLAGS += -DPACKAGE_VERSION=\"0.1.17\"
SRCDIR := src/cpp
OBJDIR := build
CPP := $(wildcard $(SRCDIR)/*.cpp)
CS := $(wildcard $(SRCDIR)/*.c)
OBJ := $(patsubst $(SRCDIR)/%.cpp,$(OBJDIR)/%.o,$(CPP)) $(patsubst $(SRCDIR)/%.c,$(OBJDIR)/%.o,$(CS))
HDR := $(wildcard $(SRCDIR)/*.h)

all: bin/vcftools

bin/vcftools: $(OBJ)
	@mkdir -p bin
	$(CXX) -o $@ $(OBJ) -lz

$(OBJDIR)/%.o: $(SRCDIR)/%.cpp $(HDR)
	@mkdir -p $(OBJDIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -c $< -o $@

$(OBJDIR)/%.o: $(SRCDIR)/%.c
	@mkdir -p $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@

demo: bin/vcftools
	bash examples/scaffold_pi/run.sh

clean:
	rm -rf $(OBJDIR) bin

.PHONY: all demo clean
