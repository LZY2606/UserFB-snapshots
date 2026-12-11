CC=cc
CFLAGS=-g -Wall -O2 -I..
PROGS=khash_test khash_keith khash_keith2 session_expiry

all:$(PROGS)

clean:
		rm -fr $(PROGS) *.dSYM a.out *.o

khash_keith:khash_keith.c ../khash.h
		$(CC) $(CFLAGS) -o $@ khash_keith.c

khash_keith2:khash_keith2.c ../khash.h
		$(CC) $(CFLAGS) -o $@ khash_keith2.c

khash_test:khash_test.c ../khash.h
		$(CC) $(CFLAGS) -o $@ khash_test.c

session_expiry:session_expiry.c ../khash.h
		$(CC) $(CFLAGS) -o $@ session_expiry.c
