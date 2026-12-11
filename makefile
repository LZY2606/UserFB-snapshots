CC = c++
CFLAGS = -O2 -std=c++11 -Wall -Wno-unused-variable -Wno-unused-but-set-variable
CLIBS = -lm

files = PML.o fcns.o Algrthm.o drive.o

PML: ${files}
	$(CC) $(CFLAGS) ${files} $(CLIBS) -o PML

%.o: %.cpp PML.h
	$(CC) $(CFLAGS) -c $<

asan:
	$(CC) -O1 -g -std=c++11 -fsanitize=address,undefined PML.cpp fcns.cpp Algrthm.cpp drive.cpp $(CLIBS) -o PML_asan

clean:
	rm -f *.o PML PML_asan
