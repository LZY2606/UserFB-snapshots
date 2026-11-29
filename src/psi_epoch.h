/*****************************************************************************
 * psi_epoch.h: per-current_next PSI table gathering epochs
 *----------------------------------------------------------------------------
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *****************************************************************************/

#ifndef _DVBPSI_PSI_EPOCH_H_
#define _DVBPSI_PSI_EPOCH_H_

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * A decoder keeps one epoch per current_next lane.  An epoch gathers the
 * sections of one logical table identity:
 *
 *     table_id, extension, version, last_section_number, current_next
 *
 * A table is only handed to the application once every section number in
 * [0, last_section_number] has been received for that identity.  The two
 * lanes never borrow sections from each other.
 *
 * The epoch also remembers every identity already delivered on this lane, so
 * that a later rotation of it does not produce a second callback.  The record
 * is keyed on the full identity: a version change (including 31 -> 0) or an
 * extension change (e.g. a PAT carrying a new transport_stream_id) is a new
 * identity and is delivered normally.
 */

typedef struct dvbpsi_epoch_delivered_s
{
    uint8_t  i_table_id;
    uint16_t i_extension;
    uint8_t  i_version;
    uint8_t  i_last_section_number;
    bool     b_current_next;
} dvbpsi_epoch_delivered_t;

typedef struct dvbpsi_epoch_s
{
    bool                    b_active;
    uint8_t                 i_table_id;
    uint16_t                i_extension;
    uint8_t                 i_version;
    uint8_t                 i_last_section_number;
    bool                    b_current_next;
    int                     i_section_count;
    struct dvbpsi_psi_section_s *p_sections;

    /* Table structure built for this epoch.  Released with pf_free_table by
     * dvbpsi_epoch_clear()/reset(); NULL once handed to the application. */
    void *                  p_table;
    void                  (*pf_free_table)(void *);

    /* Identities already delivered on this lane. */
    dvbpsi_epoch_delivered_t *p_delivered;
    size_t                  i_delivered_count;
    size_t                  i_delivered_alloc;
} dvbpsi_epoch_t;

typedef enum dvbpsi_epoch_result_e
{
    DVBPSI_EPOCH_IGNORED = 0,
    DVBPSI_EPOCH_ACCEPTED,
    DVBPSI_EPOCH_DUPLICATE,
    DVBPSI_EPOCH_COMPLETE
} dvbpsi_epoch_result_t;

/* Reset an epoch to the empty state (no identity, no delivered record). */
void dvbpsi_epoch_init(dvbpsi_epoch_t *p_epoch);

/* Release everything owned by an epoch (call before discarding it). */
void dvbpsi_epoch_destroy(dvbpsi_epoch_t *p_epoch);

/* Drop the in-progress table and its sections, but keep the delivered
 * identities so that a later rotation of them is still suppressed. */
void dvbpsi_epoch_clear(dvbpsi_epoch_t *p_epoch);

/* Drop the in-progress table and the delivered identities. */
void dvbpsi_epoch_reset(dvbpsi_epoch_t *p_epoch);

/* Does the section belong to an identity already handed to the application? */
bool dvbpsi_epoch_is_delivered(const dvbpsi_epoch_t *p_epoch,
                               const struct dvbpsi_psi_section_s *p_section);

/* Does the section belong to the table currently being built? */
bool dvbpsi_epoch_matches(const dvbpsi_epoch_t *p_epoch,
                          const struct dvbpsi_psi_section_s *p_section);

/* Register the table object being built for this epoch. */
void dvbpsi_epoch_attach_table(dvbpsi_epoch_t *p_epoch, void *p_table,
                               void (*pf_free_table)(void *));

/*
 * Add a section to the lane's generation.  Ownership of p_section is taken in
 * every case; ignored/duplicate sections are deleted.  *pb_started is set when
 * this section started a new generation (the previous in-progress table of
 * this lane, if any, was dropped).  Returns COMPLETE when sections
 * 0..last_section_number are all present for the identity.
 */
dvbpsi_epoch_result_t dvbpsi_epoch_add(dvbpsi_epoch_t *p_epoch,
                                       struct dvbpsi_psi_section_s *p_section,
                                       bool *pb_started);

/* Remember the identity of the table that is about to be delivered. */
void dvbpsi_epoch_mark_delivered(dvbpsi_epoch_t *p_epoch);

/*
 * Release the gathered sections and hand the built table to the caller.  The
 * epoch stops building but keeps its delivered identities for deduplication.
 * Must be called after dvbpsi_epoch_mark_delivered().
 */
void *dvbpsi_epoch_take_table(dvbpsi_epoch_t *p_epoch);

#ifdef __cplusplus
};
#endif

#endif
