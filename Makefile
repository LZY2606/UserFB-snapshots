CC ?= cc
CFLAGS ?= -O2
BUILD := build
INC := src/h3lib/include
LIBSRC := $(wildcard src/h3lib/lib/*.c)
LIBOBJ := $(patsubst src/h3lib/lib/%.c,$(BUILD)/obj/%.o,$(LIBSRC))

.PHONY: all lib bench clean

all: lib $(BUILD)/coverage_export

lib: $(BUILD)/libh3.a

$(BUILD)/include/h3api.h: $(INC)/h3api.h.in VERSION
	@mkdir -p $(dir $@)
	set -- $$(tr . ' ' < VERSION); \
	sed -e "s/@H3_VERSION_MAJOR@/$$1/" -e "s/@H3_VERSION_MINOR@/$$2/" -e "s/@H3_VERSION_PATCH@/$$3/" $< > $@

$(BUILD)/obj/%.o: src/h3lib/lib/%.c $(BUILD)/include/h3api.h $(wildcard $(INC)/*.h)
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -std=c11 -DBUILDING_H3=1 -DH3_HAVE_VLA -I$(BUILD)/include -I$(INC) -c $< -o $@

$(BUILD)/libh3.a: $(LIBOBJ)
	rm -f $@
	ar rcs $@ $^

$(BUILD)/coverage_export: tools/coverage_export.c $(BUILD)/libh3.a
	$(CC) $(CFLAGS) -std=c11 -I$(BUILD)/include -I$(INC) $< $(BUILD)/libh3.a -lm -o $@

bench: all
	./$(BUILD)/coverage_export

clean:
	rm -rf $(BUILD)
