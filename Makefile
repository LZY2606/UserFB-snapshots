CC      ?= cc
CFLAGS  ?= -O2 -g
CFLAGS  += -Ilib -Wall
OBJDIR  := build
LIBSRC  := lib/xmlparse.c lib/xmltok.c lib/xmlrole.c lib/xcs.c lib/random_dev_urandom.c
LIBOBJ  := $(patsubst lib/%.c,$(OBJDIR)/%.o,$(LIBSRC))

all: $(OBJDIR)/libexpat.a $(OBJDIR)/saxpos

$(OBJDIR):
	mkdir -p $(OBJDIR)

$(OBJDIR)/%.o: lib/%.c lib/*.h | $(OBJDIR)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJDIR)/libexpat.a: $(LIBOBJ)
	rm -f $@
	ar rcs $@ $^

$(OBJDIR)/saxpos: tools/saxpos.c $(OBJDIR)/libexpat.a
	$(CC) $(CFLAGS) $< $(OBJDIR)/libexpat.a -o $@

demo: all
	./tools/demo.sh

clean:
	rm -rf $(OBJDIR)

.PHONY: all demo clean
