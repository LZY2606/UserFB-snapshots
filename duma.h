
/*
 * DUMA - Red-Zone memory allocator.
 * Copyright (C) 2006 Michael Eddington <meddington@gmail.com>
 * Copyright (C) 2002-2005 Hayati Ayguen <h_ayguen@web.de>, Procitec GmbH
 * Copyright (C) 1987-1999 Bruce Perens <bruce@perens.com>
 * License: GNU GPL (GNU General Public License, see COPYING-GPL)
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 *
 * FILE CONTENTS:
 * header file for inclusion from YOUR application code
 */

/* explicitly no "#ifndef _DUMA_H_" to allow mutliple inclusions
 * within single source file with inclusion of noduma.h in between
 */

#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>

/*
 * #include <stdlib.h>
 *
 * You must include <stdlib.h> before including <duma.h> !
 *
 */

/* for enabling inclusion of duma.h after inclusion of efencint.h */
/* remove previous definitions */
#define SKIP_DUMA_NO_CXX
#include "noduma.h"
#undef SKIP_DUMA_NO_CXX

#include "duma_config.h"

#ifdef __cplusplus
  #define DUMA_EXTERN_C   extern "C"
#else
  #define DUMA_EXTERN_C   extern
#endif

#ifndef DUMA_ACCESS_API_DEFINED
#define DUMA_ACCESS_API_DEFINED

/* Return codes for the access diagnostics.  0 is success. */
#define DUMA_ACCESS_OK           0
#define DUMA_ACCESS_EINVAL       1  /* bad argument or illegal state */
#define DUMA_ACCESS_EOVERFLOW    2  /* integer address addition wrapped */
#define DUMA_ACCESS_ENOTFOUND    3  /* no such live allocation */
#define DUMA_ACCESS_EDISABLED    4  /* internal storage ran out, latched */
#define DUMA_ACCESS_ECOMPLEX     5  /* too many fragments to report */
#define DUMA_ACCESS_ENOMEM       6  /* internal storage allocation failed */
#define DUMA_ACCESS_ESTATE       7  /* identity state is not legal here */

/*
 * Offline, allocation-identity aware access diagnostics.
 *
 * Every address handed to this interface is an integer (uintptr_t).  The
 * diagnostics never dereference the address under analysis and never
 * install a signal handler.  Facts about the real red-zone layout are
 * supplied by the allocator adapter while DUMA's normal lock is held.
 */

typedef unsigned long long duma_alloc_identity;

typedef struct duma_access_ref   duma_access_ref;   /* opaque owning reference */
typedef struct duma_access_event duma_access_event; /* opaque frozen observation */

enum duma_access_kind
{
    DUMA_ACCESS_READ  = 1
  , DUMA_ACCESS_WRITE = 2
};

enum duma_access_ref_state
{
    DUMA_ACCESS_UNASSOCIATED = 0  /* no reference was supplied */
  , DUMA_ACCESS_LIVE         = 1
  , DUMA_ACCESS_FREED        = 2  /* block freed */
  , DUMA_ACCESS_REALLOCATED  = 3  /* old block ended by a successful realloc */
};

/* Physical role of an observed address range at capture time. */
enum duma_access_segment_kind
{
    DUMA_ACCESS_SEG_REQUEST   = 0 /* user request bytes of a live allocation */
  , DUMA_ACCESS_SEG_ALIGNMENT = 1 /* readable alignment slack, outside request */
  , DUMA_ACCESS_SEG_GUARD     = 2 /* red-zone / inaccessible protection page */
  , DUMA_ACCESS_SEG_FREED     = 3 /* mapping retained after free (two-stage) */
  , DUMA_ACCESS_SEG_UNKNOWN   = 4 /* no allocation claims the range */
  , DUMA_ACCESS_SEG_INTERNAL  = 5 /* allocator or diagnostic internal storage */
  , DUMA_ACCESS_SEG_FOREIGN   = 6 /* request/slack of a *different* identity */
};

/* Allocation source categories recorded by the real allocator adapter. */
enum duma_access_source
{
    DUMA_ACCESS_SRC_UNKNOWN = 0
  , DUMA_ACCESS_SRC_MALLOC  = 1
  , DUMA_ACCESS_SRC_CALLOC  = 2
  , DUMA_ACCESS_SRC_MEMALIGN = 3
  , DUMA_ACCESS_SRC_POSIX_MEMALIGN = 4
  , DUMA_ACCESS_SRC_REALLOC = 5
  , DUMA_ACCESS_SRC_VALLOC  = 6
  , DUMA_ACCESS_SRC_STRDUP  = 7
  , DUMA_ACCESS_SRC_INTERNAL = 8
};

#define DUMA_ACCESS_MAX_SEGMENTS  32
#define DUMA_ACCESS_MAX_FRAGMENTS 8

struct duma_access_segment
{
    uintptr_t                 start;
    size_t                    length;
    enum duma_access_segment_kind kind;
    duma_alloc_identity       owner;        /* current owning identity, 0 = none */
    uintptr_t                 owner_start;  /* owner's original request start, 0 = n/a */
    size_t                    owner_size;   /* owner's original request size */
    int                       owner_live;   /* 1 = owner currently live */
};

struct duma_access_fragment
{
    uintptr_t start;
    size_t    length;
    int       before_request;  /* 1 = before original request, 0 = after */
};

/*
 * Serialisable explanation of a single frozen observation.
 *
 * Lifecycle failure (stale_reference) and spatial violation (out_of_bounds)
 * are independent bits and may both be set.  valid is set only for a live
 * reference with a positive-length access entirely inside the original
 * request.  A zero-length observation sets no_access and never reports a
 * spatial violation.  With no reference the report is unassociated and
 * contains only physical facts.
 */
struct duma_access_report
{
    enum duma_access_kind  kind;
    uintptr_t              address;
    size_t                 length;

    int                    overflowed;
    int                    has_reference;
    int                    unassociated;
    int                    no_access;

    duma_alloc_identity    ref_identity;
    unsigned               ref_source;
    enum duma_access_ref_state ref_state;
    unsigned long long     ref_transition_seq;

    int                    valid;
    int                    out_of_bounds;
    int                    stale_reference;
    int                    reused_by_other;

    size_t                 segment_count;
    struct duma_access_segment segments[DUMA_ACCESS_MAX_SEGMENTS];

    size_t                 fragment_count;
    struct duma_access_fragment fragments[DUMA_ACCESS_MAX_FRAGMENTS];
};

struct duma_access_ref_facts
{
    duma_alloc_identity identity;
    uintptr_t           start;
    size_t              size;
    unsigned            source;
    const char         *source_name;
};

/*
 * Acquire an owning diagnostic reference for the exact user start of a
 * positive-length live allocation.  Internal addresses, zero-length
 * allocations, unknown addresses and addresses of already freed blocks
 * return NULL.  The reference does not pin, protect or delay the user
 * allocation in any way.
 */
DUMA_EXTERN_C duma_access_ref * duma_access_acquire(uintptr_t user_start);

/* Read-only query of the facts captured by a reference. */
DUMA_EXTERN_C int duma_access_ref_facts(const duma_access_ref *ref,
                                        struct duma_access_ref_facts *out);

/*
 * Freeze one observation.  ref may be NULL (unassociated physical facts).
 * The address and length are integers and are never dereferenced.  Returns
 * 0 on success and stores a new event in *out_event (which must not be NULL
 * and is left untouched on failure).  Parameter errors and address+length
 * wrap fail without publishing a partial event.
 */
DUMA_EXTERN_C int duma_access_capture(duma_access_ref *ref,
                                      uintptr_t address,
                                      size_t length,
                                      enum duma_access_kind kind,
                                      duma_access_event **out_event);

/* Copy a frozen event into a caller-owned serialisable record. */
DUMA_EXTERN_C int duma_access_explain(const duma_access_event *event,
                                      struct duma_access_report *out_report);

/* Explicit release; passing NULL has no effect. */
DUMA_EXTERN_C void duma_access_ref_release(duma_access_ref *ref);
DUMA_EXTERN_C void duma_access_event_release(duma_access_event *event);

/* Static name for a source category, for reporting. */
DUMA_EXTERN_C const char * duma_access_source_name(unsigned source);

/*
 * Deterministic integer-address input for the same interpreter used by
 * real captures.  Identities, lifecycle facts and physical layout segments
 * are caller-owned arrays of integers.  Conflicting identity facts,
 * overlapping or wrapping ranges and illegal states are rejected.  A
 * successful call publishes an event that explains exactly like a real
 * capture.
 */
struct duma_access_identity_fact
{
    duma_alloc_identity    identity;
    uintptr_t              request_start;
    size_t                 request_size;
    enum duma_access_ref_state state;  /* LIVE, FREED or REALLOCATED only */
    unsigned long long     transition_seq;
};

struct duma_access_layout_segment
{
    uintptr_t              start;
    size_t                 length;
    enum duma_access_segment_kind kind;
    duma_alloc_identity    owner;
};

struct duma_access_input
{
    const struct duma_access_identity_fact    *identities;
    size_t                                     identity_count;
    const struct duma_access_layout_segment   *segments;
    size_t                                     segment_count;

    int                    has_reference;
    duma_alloc_identity    ref_identity;
    uintptr_t              address;
    size_t                 length;
    enum duma_access_kind  kind;
};

DUMA_EXTERN_C int duma_access_synthetic_capture(const struct duma_access_input *input,
                                                duma_access_event **out_event);

/* Small accounting record, useful for leak/reclaim checks. */
struct duma_access_stats
{
    size_t identities;       /* identity records retained now */
    size_t live;             /* live identities */
    size_t freed_mapped;     /* freed identities whose mapping is retained */
    size_t refs;
    size_t events;
    size_t chunks;           /* internal diagnostic storage pages */
    size_t allocs_total;     /* identities ever created in this process */
    size_t allocation_failures;
    int    disabled;         /* latched diagnostic-unavailable state */
};

DUMA_EXTERN_C int duma_access_stats(struct duma_access_stats *out);

#endif /* DUMA_ACCESS_API_DEFINED */

#ifdef DUMA_NO_DUMA

  /* enable these macros even in release code, but do nothing */
  #define DUMA_newFrame()             do { } while(0)
  #define DUMA_delFrame()             do { } while(0)

  #define DUMA_SET_ALIGNMENT(V)       do { } while(0)
  #define DUMA_SET_PROTECT_BELOW(V)   do { } while(0)
  #define DUMA_SET_FILL(V)            do { } while(0)

  #define DUMA_ASSERT(EXPR)           do { } while(0)

  #define DUMA_CHECK(BASEADR)         do { } while(0)
  #define DUMA_CHECKALL()             do { } while(0)

  #define CA_DECLARE(NAME,SIZE)       do { } while(0)
  #define CA_DEFINE(TYPE,NAME,SIZE)   TYPE NAME[SIZE]
  #define CA_REF(NAME,INDEX)          NAME[INDEX]

#else /* ifndef DUMA_NO_DUMA */

  #ifndef DUMA_EXTERNS_DECLARED
  #define DUMA_EXTERNS_DECLARED
  /* global DUMA variables */
  DUMA_EXTERN_C int DUMA_OUTPUT_DEBUG;
  DUMA_EXTERN_C int DUMA_OUTPUT_STDOUT;
  DUMA_EXTERN_C int DUMA_OUTPUT_STDERR;
  DUMA_EXTERN_C char* DUMA_OUTPUT_FILE;
  DUMA_EXTERN_C int DUMA_OUTPUT_STACKTRACE;
  #endif /* DUMA_EXTERNS_DECLARED */



  /* set Maximum Delete Depth (depth of recursive destructor calls) */
  #ifndef DUMA_MAX_DEL_DEPTH
    #define DUMA_MAX_DEL_DEPTH    256
  #endif


  #ifndef DUMA_TLSVARTYPE_DEFINED
  #define DUMA_TLSVARTYPE_DEFINED
    /* TODO following variables should exist per thread ("thread-local") */
    typedef struct
    {
      /*
       * ALIGNMENT is a global variable used to control the default alignment
       * of buffers returned by malloc(), calloc(), and realloc(). It is all-caps
       * so that its name matches the name of the environment variable that is used
       * to set it. This gives the programmer one less name to remember.
       */
      int           ALIGNMENT;

      /*
       * PROTECT_BELOW is used to modify the behavior of the allocator. When
       * its value is non-zero, the allocator will place an inaccessable page
       * immediately _before_ the malloc buffer in the address space, instead
       * of _after_ it. Use this to detect malloc buffer under-runs, rather than
       * over-runs. It won't detect both at the same time, so you should test your
       * software twice, once with this value clear, and once with it set.
       */
      int           PROTECT_BELOW;

      /*
       * FILL is set to 0-255 if DUMA should fill all new allocated
       * memory with the specified value. Set to -1 when DUMA should not
       * initialise allocated memory.
       * default is set to initialise with 255, cause many programs rely on
       * initialisation to 0!
       */
      int           FILL;

    #if !defined(DUMA_NO_CPP_SUPPORT) && !defined(DUMA_NO_LEAKDETECTION)
      int           Magic;
      int           DelPtr;
      const char *  DelFile[DUMA_MAX_DEL_DEPTH];
      int           DelLine[DUMA_MAX_DEL_DEPTH];
    #endif
    } DUMA_TLSVARS_T;
  #endif


  #ifndef DUMA_GLOBALS_DEFINED
  #define DUMA_GLOBALS_DEFINED

    typedef struct
    {
      /* Protection Space A */
      char  acSpaceA[2 * DUMA_PAGE_SIZE];

      /* Variable: _duma_allocList
       *
       * _DUMA_allocList points to the array of slot structures used to manage the
       * malloc arena.
       */
      struct _DUMA_Slot * allocList;

      /* Variable: _duma_null_addr
       *
       * _duma_null_addr is the address malloc() or C++ operator new returns, when size is 0
       * two pages get reserved and protected
       */
      void * null_addr;


      /* Variable */
      DUMA_TLSVARS_T TLS;


      /* Protection Space B */
      char  acSpaceB[2 * DUMA_PAGE_SIZE];

    } DUMA_GLOBALVARS_T;

    DUMA_EXTERN_C DUMA_GLOBALVARS_T _duma_g;

  #endif /* DUMA_GLOBALS_DEFINED */



  #define GET_DUMA_TLSVARS()  (&_duma_g.TLS)


  #ifndef DUMA_SET_ALIGNMENT
    #define DUMA_SET_ALIGNMENT(V)      GET_DUMA_TLSVARS()->ALIGNMENT = (V)
  #endif
  #ifndef DUMA_SET_PROTECT_BELOW
    #define DUMA_SET_PROTECT_BELOW(V)  GET_DUMA_TLSVARS()->PROTECT_BELOW = (V)
  #endif
  #ifndef DUMA_SET_FILL
    #define DUMA_SET_FILL(V)           GET_DUMA_TLSVARS()->FILL = (V)
  #endif


  #ifndef DUMA_ENUMS_DECLARED
  #define DUMA_ENUMS_DECLARED

    /* allocator defines the type of calling allocator/deallocator function */
    enum _DUMA_Allocator
    {
      EFA_INT_ALLOC
    , EFA_INT_DEALLOC
    , EFA_MALLOC
    , EFA_CALLOC
    , EFA_FREE
    , EFA_MEMALIGN
    , EFA_POSIX_MEMALIGN
    , EFA_REALLOC
    , EFA_VALLOC
    , EFA_STRDUP
    , EFA_NEW_ELEM
    , EFA_DEL_ELEM
    , EFA_NEW_ARRAY
    , EFA_DEL_ARRAY

    /* use following enums when calling _duma_allocate()/_duma_deallocate()
     * from user defined member operators
     */
    , EFA_MEMBER_NEW_ELEM
    , EFA_MEMBER_DEL_ELEM
    , EFA_MEMBER_NEW_ARRAY
    , EFA_MEMBER_DEL_ARRAY
    };

    enum _DUMA_FailReturn
    {
      DUMA_FAIL_NULL
    , DUMA_FAIL_ENV
    };

  #endif /* DUMA_ENUMS_DECLARED */


  #ifndef DUMA_FUNCTIONS_DECLARED
  #define DUMA_FUNCTIONS_DECLARED

    DUMA_EXTERN_C void _duma_init(void);
    DUMA_EXTERN_C void _duma_assert(const char * exprstr, const char * filename, int lineno);

    DUMA_EXTERN_C void duma_check(void * address);
    DUMA_EXTERN_C void duma_checkAll();

    DUMA_EXTERN_C void * duma_alloc_return( void * address );

    #ifdef DUMA_EXPLICIT_INIT
      DUMA_EXTERN_C void   duma_init(void);
    #endif

    #ifndef DUMA_NO_LEAKDETECTION
      DUMA_EXTERN_C void * _duma_allocate(size_t alignment, size_t userSize, int protectBelow, int fillByte, int protectAllocList, enum _DUMA_Allocator allocator, enum _DUMA_FailReturn fail, const char * filename, int lineno);
      DUMA_EXTERN_C void   _duma_deallocate(void * baseAdr, int protectAllocList, enum _DUMA_Allocator allocator, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_malloc(size_t size, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_calloc(size_t elemCount, size_t elemSize, const char * filename, int lineno);
      DUMA_EXTERN_C void   _duma_free(void * baseAdr, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_memalign(size_t alignment, size_t userSize, const char * filename, int lineno);
      DUMA_EXTERN_C int    _duma_posix_memalign(void **memptr, size_t alignment, size_t userSize, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_realloc(void * baseAdr, size_t newSize, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_valloc(size_t size, const char * filename, int lineno);
      DUMA_EXTERN_C char * _duma_strdup(const char *str, const char * filename, int lineno);
      DUMA_EXTERN_C void * _duma_memcpy(void *dest, const void *src, size_t size, const char * filename, int lineno);
      DUMA_EXTERN_C char * _duma_strcpy(char *dest, const char *src, const char * filename, int lineno);
      DUMA_EXTERN_C char * _duma_strncpy(char *dest, const char *src, size_t size, const char * filename, int lineno);
      DUMA_EXTERN_C char * _duma_strcat(char *dest, const char *src, const char * filename, int lineno);
      DUMA_EXTERN_C char * _duma_strncat(char *dest, const char *src, size_t size, const char * filename, int lineno);
      DUMA_EXTERN_C void  DUMA_newFrame(void);
      DUMA_EXTERN_C void  DUMA_delFrame(void);
    #else /* DUMA_NO_LEAKDETECTION */
      DUMA_EXTERN_C void * _duma_allocate(size_t alignment, size_t userSize, int protectBelow, int fillByte, int protectAllocList, enum _DUMA_Allocator allocator, enum _DUMA_FailReturn fail);
      DUMA_EXTERN_C void   _duma_deallocate(void * baseAdr, int protectAllocList, enum _DUMA_Allocator allocator);
      DUMA_EXTERN_C void * _duma_malloc(size_t size);
      DUMA_EXTERN_C void * _duma_calloc(size_t elemCount, size_t elemSize);
      DUMA_EXTERN_C void   _duma_free(void * baseAdr);
      DUMA_EXTERN_C void * _duma_memalign(size_t alignment, size_t userSize);
      DUMA_EXTERN_C int    _duma_posix_memalign(void **memptr, size_t alignment, size_t userSize);
      DUMA_EXTERN_C void * _duma_realloc(void * baseAdr, size_t newSize);
      DUMA_EXTERN_C void * _duma_valloc(size_t size);
      DUMA_EXTERN_C char * _duma_strdup(const char *str);
      DUMA_EXTERN_C void * _duma_memcpy(void *dest, const void *src, size_t size);
      DUMA_EXTERN_C char * _duma_strcpy(char *dest, const char *src);
      DUMA_EXTERN_C char * _duma_strncpy(char *dest, const char *src, size_t size);
      DUMA_EXTERN_C char * _duma_strcat(char *dest, const char *src);
      DUMA_EXTERN_C char * _duma_strncat(char *dest, const char *src, size_t size);
    #endif /* DUMA_NO_LEAKDETECTION */

  #endif /* DUMA_FUNCTIONS_DECLARED */


  #ifndef DUMA_SKIP_SETUP
    #ifndef DUMA_NO_LEAKDETECTION
      #define malloc(SIZE)                _duma_malloc(SIZE, __FILE__, __LINE__)
      #define calloc(ELEMCOUNT, ELEMSIZE) _duma_calloc(ELEMCOUNT, ELEMSIZE, __FILE__, __LINE__)
      #define free(BASEADR)               _duma_free(BASEADR, __FILE__, __LINE__)
      #define memalign(ALIGNMENT, SIZE)   _duma_memalign(ALIGNMENT, SIZE, __FILE__, __LINE__)
      #define posix_memalign(MEMPTR, ALIGNMENT, SIZE)  _duma_posix_memalign(MEMPTR, ALIGNMENT, SIZE, __FILE__, __LINE__)
      #define realloc(BASEADR, NEWSIZE)   _duma_realloc(BASEADR, NEWSIZE, __FILE__, __LINE__)
      #define valloc(SIZE)                _duma_valloc(SIZE, __FILE__, __LINE__)
      #define strdup(STR)                 _duma_strdup(STR, __FILE__, __LINE__)
      #define memcpy(DEST, SRC, SIZE)     _duma_memcpy(DEST, SRC, SIZE, __FILE__, __LINE__)
      #define strcpy(DEST, SRC)           _duma_strcpy(DEST, SRC, __FILE__, __LINE__)
      #define strncpy(DEST, SRC, SIZE)    _duma_strncpy(DEST, SRC, SIZE, __FILE__, __LINE__)
      #define strcat(DEST, SRC)           _duma_strcat(DEST, SRC, __FILE__, __LINE__)
      #define strncat(DEST, SRC, SIZE)    _duma_strncat(DEST, SRC, SIZE, __FILE__, __LINE__)
    #else /* DUMA_NO_LEAKDETECTION */
      #define DUMA_newFrame()             do { } while(0)
      #define DUMA_delFrame()             do { } while(0)
    #endif /* DUMA_NO_LEAKDETECTION */
  #endif // DUMA_SKIP_SETUP


  #ifndef DUMA_ASSERT
    #define DUMA_ASSERT(EXPR)    (  (EXPR) || ( _duma_assert(#EXPR, __FILE__, __LINE__), 0 )  )
  #endif
  #ifndef DUMA_CHECK
    #define DUMA_CHECK(BASEADR)         duma_check(BASEADR)
  #endif
  #ifndef DUMA_CHECKALL
    #define DUMA_CHECKALL()             duma_checkAll()
  #endif


  /*
   * protection of functions return address
   */
  #ifdef __GNUC__
    #define DUMA_FN_PROT_START      const void * DUMA_RET_ADDR = __builtin_return_address(0); {
    #define DUMA_FN_PROT_END        } DUMA_ASSERT( __builtin_return_address(0) == DUMA_RET_ADDR );

    #define DUMA_FN_PROT_RET(EXPR)  do {  DUMA_ASSERT( __builtin_return_address(0) == DUMA_RET_ADDR );  return( EXPR ); }  while (0)
    #define DUMA_FN_PROT_RET_VOID() do {  DUMA_ASSERT( __builtin_return_address(0) == DUMA_RET_ADDR );  return;         }  while (0)
  #else
    #define DUMA_FN_PROT_START      int aiDUMA_PROT[ 4 ] = { 'E', 'F', 'P', 'R' }; {
    #define DUMA_FN_PROT_END        } DUMA_ASSERT( 'E'==aiDUMA_PROT[0] && 'F'==aiDUMA_PROT[1] && 'P'==aiDUMA_PROT[2] && 'R'==aiDUMA_PROT[3] );
    #define DUMA_FN_PROT_RET(EXPR)  do {  DUMA_ASSERT( 'E'==aiDUMA_PROT[0] && 'F'==aiDUMA_PROT[1] && 'P'==aiDUMA_PROT[2] && 'R'==aiDUMA_PROT[3] );  return( EXPR ); }  while (0)
    #define DUMA_FN_PROT_RET_VOID() do {  DUMA_ASSERT( 'E'==aiDUMA_PROT[0] && 'F'==aiDUMA_PROT[1] && 'P'==aiDUMA_PROT[2] && 'R'==aiDUMA_PROT[3] );  return;         }  while (0)
  #endif

  /* declaration of an already defined array to enable checking at every reference
   * when using CA_REF()
   */
  #define CA_DECLARE(NAME,SIZE) \
    const unsigned long NAME ## _checkedsize = (SIZE); \
    unsigned long NAME ## _checkedidx

  /* definition of a checked array adds definitions for its size and an extra temporary.
   * every array gets its own temporary to avoid problems with threading
   * a global temporary would have.
   */
  #define CA_DEFINE(TYPE,NAME,SIZE)  TYPE NAME[SIZE]; CA_DECLARE(NAME,SIZE)

  /* every access to a checked array is preceded an assert() on the index;
   * the index parameter is stored to a temporary to avoid double execution of index,
   * when index contains f.e. a "++".
   */
  #define CA_REF(NAME,INDEX) \
    NAME[ DUMA_ASSERT( (NAME ## _checkedidx = (INDEX)) < NAME ## _checkedsize ), NAME ## _checkedidx ]


#endif /* end ifdef DUMA_NO_DUMA */
