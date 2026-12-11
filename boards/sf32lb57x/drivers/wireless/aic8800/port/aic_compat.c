/* SPDX-License-Identifier: Apache-2.0
 *
 * Newlib ABI compatibility hooks for the prebuilt AIC8800 host archive.
 * Newlib ctype macros index (_ctype_ + 1)[c] where index 0 represents EOF (-1).
 */

#include <nuttx/config.h>
#include <stdint.h>

#define _U  0x01
#define _L  0x02
#define _N  0x04
#define _S  0x08
#define _P  0x10
#define _C  0x20
#define _X  0x40
#define _B  0x80

const char _ctype_[1 + 256] =
{
  0,
  /* 0x00..0x07 */ _C,    _C,    _C,    _C,    _C,    _C,    _C,    _C,
  /* 0x08..0x0f */ _C,    _C|_S, _C|_S, _C|_S, _C|_S, _C|_S, _C,    _C,
  /* 0x10..0x17 */ _C,    _C,    _C,    _C,    _C,    _C,    _C,    _C,
  /* 0x18..0x1f */ _C,    _C,    _C,    _C,    _C,    _C,    _C,    _C,
  /* 0x20..0x27 */ _S|_B, _P,    _P,    _P,    _P,    _P,    _P,    _P,
  /* 0x28..0x2f */ _P,    _P,    _P,    _P,    _P,    _P,    _P,    _P,
  /* 0x30..0x37 */ _N,    _N,    _N,    _N,    _N,    _N,    _N,    _N,
  /* 0x38..0x3f */ _N,    _N,    _P,    _P,    _P,    _P,    _P,    _P,
  /* 0x40..0x47 */ _P,    _U|_X, _U|_X, _U|_X, _U|_X, _U|_X, _U|_X, _U,
  /* 0x48..0x4f */ _U,    _U,    _U,    _U,    _U,    _U,    _U,    _U,
  /* 0x50..0x57 */ _U,    _U,    _U,    _U,    _U,    _U,    _U,    _U,
  /* 0x58..0x5f */ _U,    _U,    _U,    _P,    _P,    _P,    _P,    _P,
  /* 0x60..0x67 */ _P,    _L|_X, _L|_X, _L|_X, _L|_X, _L|_X, _L|_X, _L,
  /* 0x68..0x6f */ _L,    _L,    _L,    _L,    _L,    _L,    _L,    _L,
  /* 0x70..0x77 */ _L,    _L,    _L,    _L,    _L,    _L,    _L,    _L,
  /* 0x78..0x7f */ _L,    _L,    _L,    _P,    _P,    _P,    _P,    _C,
  /* 0x80..0xff are zero-initialized */
};
