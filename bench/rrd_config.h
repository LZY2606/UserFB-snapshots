/* Minimal hand-maintained configuration for the standalone librrd build in
 * bench/ (no autotools, no graphing, no rrdcached server, no restore). */
#ifndef RRD_CONFIG_H
#define RRD_CONFIG_H

#define PACKAGE "rrdtool"
#define PACKAGE_NAME "rrdtool"
#define PACKAGE_VERSION "1.11.0"
#define PACKAGE_STRING "rrdtool 1.11.0"
#define PACKAGE_BUGREPORT ""
#define PACKAGE_TARNAME "rrdtool"
#define PACKAGE_URL ""
#define VERSION "1.11.0"
#define NUMVERS 1.1100
#define RRD_DEFAULT_FONT "DejaVu Sans Mono"
#define RRDGRAPH_YLEGEND_ANGLE 90.0

#define HAVE_ASPRINTF 1
#define HAVE_CTYPE_H 1
#define HAVE_DIRENT_H 1
#define HAVE_ERRNO_H 1
#define HAVE_FCNTL_H 1
#define HAVE_FLOAT_H 1
#define HAVE_FPCLASSIFY 1
#define HAVE_FSYNC 1
#define HAVE_GETADDRINFO 1
#define HAVE_GETPAGESIZE 1
#define HAVE_GETRUSAGE 1
#define HAVE_GETTIMEOFDAY 1
#define HAVE_INTTYPES_H 1
#define HAVE_ISFINITE 1
#define HAVE_ISINF 1
#define HAVE_ISNAN 1
#define HAVE_LIBGEN_H 1
#define HAVE_LONG_LONG_INT 1
#define HAVE_MADVISE 1
#define HAVE_MATH_H 1
#define HAVE_MEMMOVE 1
#define HAVE_MKTIME 1
#define HAVE_MMAP 1
#define HAVE_MUNMAP 1
#define HAVE_OPENDIR 1
#define HAVE_READDIR 1
#define HAVE_SIGNAL_H 1
#define HAVE_SNPRINTF 1
#define HAVE_SOCKET 1
#define HAVE_STDARG_H 1
#define HAVE_STDINT_H 1
#define HAVE_STDIO_H 1
#define HAVE_STDLIB_H 1
#define HAVE_STRCHR 1
#define HAVE_STRERROR 1
#define HAVE_STRFTIME 1
#define HAVE_STRINGS_H 1
#define HAVE_STRING_H 1
#define HAVE_STRNDUP 1
#define HAVE_SYS_MMAN_H 1
#define HAVE_SYS_PARAM_H 1
#define HAVE_SYS_RESOURCE_H 1
#define HAVE_SYS_STAT_H 1
#define HAVE_SYS_TIMES_H 1
#define HAVE_SYS_TIME_H 1
#define HAVE_SYS_TYPES_H 1
#define HAVE_TZSET 1
#define HAVE_UNISTD_H 1
#define HAVE_VASPRINTF 1
#define HAVE_VA_COPY 1
#define HAVE_VPRINTF 1
#define HAVE_VSNPRINTF 1
#define STDC_HEADERS 1
#define SIZEOF_LONG_INT 8
#define SIZEOF_TIME_T 8

#include "rrd_config_bottom.h"

#endif
