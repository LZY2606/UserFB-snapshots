/* Hand-written config for building with the plain Makefile on macOS / Linux.
 * Mirrors what ./configure detects on a typical macOS host. */
#ifndef AG_CONFIG_H
#define AG_CONFIG_H
#define PACKAGE_VERSION "2.2.0"
#define HAVE_PTHREAD_H 1
#define HAVE_ZLIB_H 1
#define HAVE_ERR_H 1
#define HAVE_DIRENT_DTYPE 1
#if defined(__APPLE__) || defined(__FreeBSD__)
#define HAVE_DIRENT_DNAMLEN 1
#define HAVE_FGETLN 1
#define HAVE_STRLCPY 1
#endif
#define HAVE_GETLINE 1
#define HAVE_REALPATH 1
#define HAVE_STRNDUP 1
#define HAVE_VASPRINTF 1
#define HAVE_MADVISE 1
#define USE_PCRE_JIT 1
#endif
