# -*- makefile-gmake -*-
#
# Standalone CPU build of the gkylzero pieces needed by the 2D DG
# passive-advection regression (core arrays/ranges/bases, hyper_dg and the
# advection equation kernels). No MPI, CUDA, Lua or SuperLU.
#
#   make            build build/rt_dg_swirl_2x
#   make demo       run the swirl regression at a few resolutions
#   make clean

BUILD_DIR ?= build
CC ?= cc
CFLAGS ?= -O3 -g -ffast-math -fPIC
UNAME := $(shell uname)

ifeq ($(UNAME), Darwin)
	LAPACK_LIBS ?= -framework Accelerate
	CFLAGS += -DGKYL_USING_FRAMEWORK_ACCELERATE
else
	LAPACK_LIBS ?= -llapack -lblas
endif

CORE_SRCS := $(wildcard core/zero/*.c)
BASIS_SRCS := $(wildcard core/ker/basis/*.c)
MINUS_SRCS := core/minus/mpack.c core/minus/thpool.c core/minus/pcg_basic.c
VLASOV_SRCS := $(wildcard vlasov/zero/*.c) $(wildcard vlasov/ker/advection/*.c)
SRCS := $(CORE_SRCS) $(BASIS_SRCS) $(MINUS_SRCS) $(VLASOV_SRCS)
OBJS := $(SRCS:%.c=$(BUILD_DIR)/%.o)
DEPS := $(OBJS:.o=.d)

INCS := -Icore/zero -Icore/minus -Icore/minus/STC/include -Icore/ker/basis \
	-Ivlasov/zero -Ivlasov/ker/advection

LIB := $(BUILD_DIR)/libg0slice.a
EXE := $(BUILD_DIR)/rt_dg_swirl_2x

all: $(EXE)

$(LIB): $(OBJS)
	ar rcs $@ $^

$(BUILD_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP $(INCS) -c $< -o $@

$(EXE): vlasov/creg/rt_dg_swirl_2x.c $(LIB)
	$(CC) $(CFLAGS) $(INCS) $< $(LIB) $(LAPACK_LIBS) -lm -lpthread -o $@

demo: $(EXE)
	@for n in 16 32 48; do ./$(EXE) -f swirl -n $$n; echo; done

clean:
	rm -rf $(BUILD_DIR)

.PHONY: all demo clean

-include $(DEPS)
