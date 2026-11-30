/*
xop.h

diStorm3 - Powerful disassembler for X86/AMD64
http://ragestorm.net/distorm/
distorm at gmail dot com
Copyright (C) 2003-2021 Gil Dabah
This library is licensed under the BSD license. See the file COPYING.
*/


#ifndef XOP_H
#define XOP_H

#include "config.h"
#include "decoder.h"
#include "prefix.h"

/* Return values of xop_decode. */
#define XOP_NOT_PRESENT 0
#define XOP_DECODED 1
#define XOP_INVALID (-1)

/*
 * Try to decode an AMD XOP instruction whose first byte is 0x8F.
 *
 * The XOP escape byte 0x8F overlaps the normal POP r/m16/m32/m64 opcode.
 * It is only an XOP prefix when the low five bits of the following byte
 * encode map 8 or 9; every other second byte keeps the ordinary POP route.
 *
 * On entry ci->code points at the first instruction byte (a legacy prefix or
 * the 0x8F itself) and startCode marks that same position for size accounting.
 * Only Decode32Bits and Decode64Bits are supported; Decode16Bits never takes
 * this path and preserves the legacy behavior.
 *
 * Returns:
 *   XOP_DECODED (1)     - a supported XOP instruction was decoded into di,
 *   XOP_NOT_PRESENT (0) - not an XOP prefix, normal decoding must proceed,
 *   XOP_INVALID (-1)    - looks like XOP but an unsupported/invalid encoding.
 */
int xop_decode(_CodeInfo* ci, _PrefixState* ps, const uint8_t* startCode, _DInst* di);

#endif /* XOP_H */
