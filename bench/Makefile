# Stand-alone soil column driver around the VIC soil thermal solver.
VICPATH = ../vic/vic_run
SHAREDPATH = ../vic/drivers/shared_all
CC ?= cc
OPT ?= -O2
CFLAGS += $(OPT) -g -std=c99 -I$(VICPATH)/include -I$(SHAREDPATH)/include -I../vic/drivers/classic/include -DLOG_LVL=25 -Wno-format
SRCS = frost_column.c \
	$(wildcard $(VICPATH)/src/*.c) \
	$(SHAREDPATH)/src/initialize_parameters.c \
	$(SHAREDPATH)/src/initialize_options.c \
	$(SHAREDPATH)/src/vic_log.c \
	$(SHAREDPATH)/src/open_file.c

frost_column: $(SRCS)
	$(CC) $(CFLAGS) -o $@ $(SRCS) $(LDFLAGS) -lm

clean:
	rm -f frost_column
	rm -rf frost_column.dSYM
