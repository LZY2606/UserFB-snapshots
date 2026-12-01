/*############################################################################*/
/*#                                                                          #*/
/*#  Config information about the libspatialaudio build                      #*/
/*#                                                                          #*/
/*#  Author(s):     Marvin Scholz                                            #*/
/*#  Licence:       LGPL + proprietary                                       #*/
/*#                                                                          #*/
/*############################################################################*/

#ifndef SPATIALAUDIO_CONFIG_H
#define SPATIALAUDIO_CONFIG_H

#define SPATIALAUDIO_MAJOR 0
#define SPATIALAUDIO_MINOR 4
#define SPATIALAUDIO_PATCH 1
#define SPATIALAUDIO_VERSION_STR "0.4.1"

#define SPATIALAUDIO_VERSION ((0 << 16) | (4 << 8) | 1)

// True if libspatialaudio was built with libmysofa support
#define SPATIALAUDIO_SUPPORTS_SOFA 0

// True if libspatialaudio was built with the integrated MIT HRTF
#define SPATIALAUDIO_SUPPORTS_MIT_HRTF 1

// Defined if libspatialaudio was built statically
//
// This is merely a hint, as both the shared and
// static library could be built, in which case this
// would be unset and is expected to be set correctly
// by library consumers as only there it can be known
// against which library is linked.
#ifndef SPATIALAUDIO_STATIC
#define SPATIALAUDIO_STATIC
#endif

#endif /* SPATIALAUDIO_CONFIG_H */
