// Single-process stand-in for the handful of MPI calls used by miniWeather_serial.cpp.
#pragma once
#include <string.h>
typedef int MPI_Comm;
typedef int MPI_Datatype;
typedef int MPI_Op;
#define MPI_COMM_WORLD 0
#define MPI_DOUBLE     0
#define MPI_SUM        0
static inline int MPI_Init( int * , char *** ) { return 0; }
static inline int MPI_Finalize() { return 0; }
static inline int MPI_Barrier( MPI_Comm ) { return 0; }
static inline int MPI_Allreduce( const void *send , void *recv , int count , MPI_Datatype , MPI_Op , MPI_Comm ) {
  memcpy( recv , send , count*sizeof(double) );
  return 0;
}
