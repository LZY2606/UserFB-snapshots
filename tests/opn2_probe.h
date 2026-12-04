/*
 * opn2_probe.h - read-only test observation hooks.
 *
 * Every helper here only reads fields of the public ym3438_t structure or the
 * real public entry points (OPN2_Read / OPN2_ReadIRQPin). No field is ever
 * written through these hooks: the device is driven exclusively by
 * OPN2_Reset/OPN2_Write/OPN2_Clock. The normal library therefore gains no new
 * callback and no layout-visible behaviour.
 */
#ifndef OPN2_PROBE_H
#define OPN2_PROBE_H

#include "ym3438.h"

/* visible status / IRQ signals */
static inline unsigned probe_status(ym3438_t *chip)
{
    return OPN2_Read(chip, 0);
}
static inline unsigned probe_irq(ym3438_t *chip)
{
    return OPN2_ReadIRQPin(chip) & 1u;
}
static inline unsigned probe_busy(ym3438_t *chip)
{
    return chip->busy & 1u;
}
static inline unsigned probe_a_flag(ym3438_t *chip)
{
    return chip->timer_a_overflow_flag & 1u;
}
static inline unsigned probe_b_flag(ym3438_t *chip)
{
    return chip->timer_b_overflow_flag & 1u;
}
static inline unsigned probe_a_strobe(ym3438_t *chip)
{
    return chip->timer_a_overflow & 1u;
}
static inline unsigned probe_b_strobe(ym3438_t *chip)
{
    return chip->timer_b_overflow & 1u;
}
static inline unsigned probe_a_cnt(ym3438_t *chip)
{
    return chip->timer_a_cnt & 0x3ffu;
}
static inline unsigned probe_b_cnt(ym3438_t *chip)
{
    return chip->timer_b_cnt & 0xffu;
}
static inline unsigned probe_b_sub(ym3438_t *chip)
{
    return chip->timer_b_subcnt & 0x0fu;
}
static inline unsigned probe_a_load_latch(ym3438_t *chip)
{
    return chip->timer_a_load_latch & 1u;
}
static inline unsigned probe_b_load_latch(ym3438_t *chip)
{
    return chip->timer_b_load_latch & 1u;
}

/* CSM / key-on pipeline observations */
static inline unsigned probe_koncsm(ym3438_t *chip)
{
    return chip->mode_kon_csm & 1u;
}
static inline unsigned probe_gate(ym3438_t *chip, unsigned slot)
{
    return chip->eg_kon_latch[slot] & 1u;
}
static inline unsigned probe_csm_flag(ym3438_t *chip, unsigned slot)
{
    return chip->eg_kon_csm[slot] & 1u;
}
static inline unsigned probe_pg_reset(ym3438_t *chip, unsigned slot)
{
    return chip->pg_reset[slot] & 1u;
}
static inline unsigned probe_pg_phase(ym3438_t *chip, unsigned slot)
{
    return chip->pg_phase[slot] & 0xfffffu;
}
static inline unsigned probe_eg_level(ym3438_t *chip, unsigned slot)
{
    return chip->eg_level[slot] & 0x3ffu;
}
static inline unsigned probe_eg_state(ym3438_t *chip, unsigned slot)
{
    return chip->eg_state[slot] & 3u;
}
static inline unsigned probe_mode_csm(ym3438_t *chip)
{
    return chip->mode_csm & 1u;
}
static inline unsigned probe_mode_ch3(ym3438_t *chip)
{
    return chip->mode_ch3 & 3u;
}

#endif /* OPN2_PROBE_H */
