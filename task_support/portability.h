#ifndef TASK_SUPPORT_PORTABILITY_H
#define TASK_SUPPORT_PORTABILITY_H
/* Scalar build configuration; no codec feature or pixel arithmetic is replaced. */
#ifndef CONFIG_BIG_ENDIAN
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
#define CONFIG_BIG_ENDIAN 1
#else
#define CONFIG_BIG_ENDIAN 0
#endif
#endif
/* The scalar intrinsic facade omits this zero-valued constructor. */
#ifndef u32_zero
#define u32_zero() 0U
#endif
#endif
