//
// Configuration file for the IPP-only build of libcups.
//
// Copyright © 2021-2026 by OpenPrinting.
//
// Licensed under Apache License v2.0.  See the file "LICENSE" for more
// information.
//

#ifndef CUPS_CONFIG_H
#  define CUPS_CONFIG_H
#  define LIBCUPS_VERSION	"3.0b1"
#  define LIBCUPS_VERSION_MAJOR	"3"
#  define LIBCUPS_VERSION_MINOR	"0"
#  define CUPS_DATADIR		"/usr/share/cups"
#  define CUPS_SERVERROOT	"/etc/cups"
#  define HAVE_STDINT_H		1
#  define HAVE_LONG_LONG	1
#  ifdef HAVE_LONG_LONG
#    define CUPS_LLFMT		"%lld"
#    define CUPS_LLCAST		(long long)
#  else
#    define CUPS_LLFMT		"%ld"
#    define CUPS_LLCAST		(long)
#  endif // HAVE_LONG_LONG
#  define HAVE_STRTOLL		1
#  define HAVE_GETEUID		1
#  define HAVE_TM_GMTOFF	1
#  define HAVE_TIMEGM		1
#endif // !CUPS_CONFIG_H
