/*---------------------------------------------------------------------------*\

  FILE........: softlsp.h
  AUTHOR......: soft LSP decoding for Codec2 1300 bit/s
  DATE CREATED: 2026

  Soft (LLR driven) line spectrum pair decoding for the 1300 bit/s
  mode.  The ten scalar LSP codebooks and the minimum separation
  constraints form a bounded forward/backward chain whose output is
  the marginal posterior expectation of each of the ten endpoints.

\*---------------------------------------------------------------------------*/

/*
  All rights reserved.

  This program is free software; you can redistribute it and/or modify
  it under the terms of the GNU Lesser General Public License version 2.1, as
  published by the Free Software Foundation.  This program is
  distributed in the hope that it will be useful, but WITHOUT ANY
  WARRANTY; without even the implied warranty of MERCHANTABILITY or
  FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public
  License for more details.

  You should have received a copy of the GNU Lesser General Public License
  along with this program; if not, see <http://www.gnu.org/licenses/>.
*/

#ifndef __SOFTLSP__
#define __SOFTLSP__

/*
  Posterior soft LSP decoder for the Codec2 1300 bit/s frame format.

  llr[0..nbits-1] follows the MSB-first packed bit ordering of the
  hard decoder bit stream.  Only the ten scalar LSP fields (the last
  36 of the 52 bits) are consumed softly; the four voicing bits, Wo
  and energy fields keep their hard sign decisions.

  prev_lsp_hz[10] is the previous committed endpoint in Hz; lsp_hz[10]
  receives the marginal posterior endpoint in Hz.

  Returns 0 on success, -1 if no legal chain exists with the supplied
  (possibly future replacement) codebooks.
*/
int soft_lsp_posterior_1300(const float *llr, int nbits, int gray,
                            const float *prev_lsp_hz, float *lsp_hz);

/*
  Hard sign decision (positive/zero LLR => bit 0, negative => bit 1)
  packed MSB-first into bytes, matching the c2dec --softdec convention.
*/
void soft_lsp_pack_hard(const float *llr, int nbits, unsigned char *bits);

#endif
