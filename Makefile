#
# Makefile for the IPP-only build of libcups.
#
# Copyright © 2021-2026 by OpenPrinting.
#
# Licensed under Apache License v2.0.  See the file "LICENSE" for more
# information.
#

CC		?=	cc
CFLAGS		?=	-O2
WARNINGS	=	-Wall -Wno-unused-function -Wno-deprecated-declarations
ALL_CFLAGS	=	$(CFLAGS) $(WARNINGS) -I. -Icups -D_CUPS_SOURCE -D_FORTIFY_SOURCE=2 -pthread
LIBS		=	-pthread

LIBOBJS		=	cups/array.o cups/debug.o cups/globals.o cups/ipp.o \
			cups/ipp-standalone.o cups/ipp-support.o cups/string.o \
			cups/thread.o
LIBIPP		=	cups/libcupsipp.a
TOOLS		=	tools/ippchunk tools/mkipp

all:		$(LIBIPP) $(TOOLS)

$(LIBIPP):	$(LIBOBJS)
	rm -f $@
	ar rc $@ $(LIBOBJS)
	ranlib $@

cups/%.o:	cups/%.c cups/*.h config.h
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

tools/%:	tools/%.c $(LIBIPP)
	$(CC) $(ALL_CFLAGS) -o $@ $< $(LIBIPP) $(LIBS)

samples:	tools/mkipp
	mkdir -p samples
	./tools/mkipp printer-attrs samples/printer-attrs.ipp 12 17
	./tools/mkipp get-jobs samples/get-jobs.ipp 4
	./tools/mkipp print-job samples/print-job.ipp 2

demo:		all
	./tools/demo.sh

clean:
	rm -f $(LIBOBJS) $(LIBIPP) $(TOOLS)
	rm -rf tools/*.dSYM

.PHONY:		all clean demo samples
