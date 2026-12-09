# Build the C library as a static archive plus the supercell benchmark driver.
CC ?= cc
CFLAGS ?= -O2
SRC_DIR := ../src
LIB_SRCS := arithmetic cell debug delaunay determination hall_symbol kgrid \
	kpoint magnetic_spacegroup mathfunc msg_database niggli overlap pointgroup \
	primitive refinement site_symmetry sitesym_database spacegroup spg_database \
	spglib spin symmetry
BUILD := build
OBJS := $(addprefix $(BUILD)/,$(addsuffix .o,$(LIB_SRCS)))

all: $(BUILD)/libsymspg.a $(BUILD)/spgbench

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: $(SRC_DIR)/%.c | $(BUILD)
	$(CC) $(CFLAGS) -DSPG_BUILD -I../include -I$(SRC_DIR) -w -c $< -o $@

$(BUILD)/libsymspg.a: $(OBJS)
	rm -f $@
	ar rcs $@ $(OBJS)

$(BUILD)/spgbench: spgbench.c $(BUILD)/libsymspg.a
	$(CC) $(CFLAGS) -I../include spgbench.c $(BUILD)/libsymspg.a -lm -o $@

clean:
	rm -rf $(BUILD)

.PHONY: all clean
