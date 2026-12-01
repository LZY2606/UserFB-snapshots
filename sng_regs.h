/*
  sng_regs.h -- Canonical SN76489 register decode, shared by the legacy
  SNG engine (emu76489.c) and the timed integral engine (sng_timed.c).

  Header-only on purpose: the task harness compiles the translation
  units independently, so there is exactly one copy of the decoder and
  no risk of a second parser drifting out of sync with the production
  field interpretation (10-bit tone latches, 4-bit volumes, noise
  control encoding, Game Gear routing).

  Data-byte writes to the odd volume registers keep only the low four
  bits instead of being misread as frequency high bits (the legacy
  SNG_writeIO indexed a third frequency word for latches 6/7).
*/
#ifndef SNG_REGS_H
#define SNG_REGS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Production volume table (emu76489.c), defined once per TU. */
static const int32_t sng_voltbl[16] = {
  0xff, 0xcb, 0xa1, 0x80, 0x65, 0x50, 0x40, 0x33,
  0x28, 0x20, 0x19, 0x14, 0x10, 0x0c, 0x0a, 0x00
};

struct sng_regs {
  uint16_t freq[3];      /* 10-bit tone frequencies */
  uint8_t  vol[4];       /* 0..2 tone volumes, 3 noise volume */
  uint8_t  adr;          /* currently latched register 0..7 */
  uint8_t  noise_mode;   /* 0 = periodic, 1 = white */
  uint8_t  noise_low;    /* low two bits of the noise control byte */
  uint8_t  noise_fref;   /* 1 = noise period follows tone 2 */
};

#define SNG_REG_CHANGED_NOISE_CTRL 1u

static inline void
sng_regs_reset(struct sng_regs *r)
{
  int i;
  for (i = 0; i < 3; i++) {
    r->freq[i] = 0;
    r->vol[i] = 15;
  }
  r->vol[3] = 15;
  r->adr = 0;
  r->noise_mode = 0;
  r->noise_low = 0;
  r->noise_fref = 0;
}

/*
  Apply one port-0 register write.  Returns SNG_REG_CHANGED_* flags;
  SNG_REG_CHANGED_NOISE_CTRL marks a noise control latch, which reseeds
  the LFSR and reloads its counter in both engines.
*/
static inline unsigned
sng_regs_write(struct sng_regs *r, uint8_t value)
{
  unsigned flags = 0;

  if (value & 0x80) {
    unsigned adr = (value & 0x70) >> 4;
    r->adr = (uint8_t) adr;
    switch (adr) {
    case 0:
    case 2:
    case 4:
      r->freq[adr >> 1] =
        (uint16_t) ((r->freq[adr >> 1] & 0x3F0) | (value & 0x0F));
      break;
    case 1:
    case 3:
    case 5:
      r->vol[(adr - 1) >> 1] = (uint8_t) (value & 0x0F);
      break;
    case 6:
      r->noise_mode = (uint8_t) ((value & 4) >> 2);
      r->noise_low = (uint8_t) (value & 0x03);
      r->noise_fref = (value & 0x03) == 0x03;
      flags |= SNG_REG_CHANGED_NOISE_CTRL;
      break;
    case 7:
      r->vol[3] = (uint8_t) (value & 0x0F);
      break;
    }
  } else {
    /*
      Data byte.  For even tone registers it is the high six bits of a
      10-bit frequency; for odd volume registers only the low four bits
      matter.  Data bytes after latches 6/7 have no defined target.
    */
    if ((r->adr & 1) == 0 && r->adr < 6) {
      r->freq[r->adr >> 1] =
        (uint16_t) (((value & 0x3F) << 4) | (r->freq[r->adr >> 1] & 0x0F));
    } else if (r->adr == 1 || r->adr == 3 || r->adr == 5) {
      r->vol[(r->adr - 1) >> 1] = (uint8_t) (value & 0x0F);
    }
  }
  return flags;
}

/* Reconstruct the latched value that addresses register `reg`. */
static inline uint8_t
sng_regs_read(const struct sng_regs *r, unsigned reg)
{
  switch (reg) {
  case 0: return (uint8_t) (0x80 | (r->freq[0] & 0x0F));
  case 1: return (uint8_t) (0x90 | (r->vol[0] & 0x0F));
  case 2: return (uint8_t) (0xA0 | (r->freq[1] & 0x0F));
  case 3: return (uint8_t) (0xB0 | (r->vol[1] & 0x0F));
  case 4: return (uint8_t) (0xC0 | (r->freq[2] & 0x0F));
  case 5: return (uint8_t) (0xD0 | (r->vol[2] & 0x0F));
  case 6:
    return (uint8_t) (0xE0 | (r->noise_mode << 2) | r->noise_low);
  case 7: return (uint8_t) (0xF0 | (r->vol[3] & 0x0F));
  default: return 0;
  }
}

/* Noise divider in native ticks for the current register state. */
static inline uint32_t
sng_noise_period(const struct sng_regs *r)
{
  if (r->noise_fref) {
    uint32_t p = r->freq[2];
    return p > 1 ? p : 1;
  }
  return (uint32_t) 32 << r->noise_low;
}

#ifdef __cplusplus
}
#endif

#endif
