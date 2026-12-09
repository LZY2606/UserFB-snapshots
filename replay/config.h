/* Minimal configuration for building the servo sources outside autotools. */
#ifndef PTP_REPLAY_CONFIG_H
#define PTP_REPLAY_CONFIG_H
#define PACKAGE_VERSION "2.3.2-replay"
#define PACKAGE_NAME "ptpd"
#define PACKAGE_STRING "ptpd 2.3.2-replay"
#define USER_DESCRIPTION "ptpd replay"
#define BUILD_DATE "replay"
#define HAVE_SYS_TIMEX_H 1
#define HAVE_STDINT_H 1
#define HAVE_STRINGS_H 1
#define HAVE_UNISTD_H 1
#define HAVE_GETOPT_H 1
#define HAVE_NETINET_IN_H 1
#define HAVE_NET_IF_H 1
#define HAVE_UTMPX_H 1
#define HAVE_GLOB_H 1
#define HAVE_NET_ETHERNET_H 1
#define HAVE_NETINET_IN_SYSTM_H 1
#ifdef __linux__
#define HAVE_NETINET_ETHER_H 1
#endif
#endif
