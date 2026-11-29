/*****************************************************************************
 * psi_epoch.c: per-current_next PSI table gathering epochs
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
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301  USA
 *
 *****************************************************************************/

#include "config.h"

#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#if defined(HAVE_INTTYPES_H)
#include <inttypes.h>
#elif defined(HAVE_STDINT_H)
#include <stdint.h>
#endif

#include <assert.h>

#include "dvbpsi.h"
#include "psi.h"
#include "psi_epoch.h"

/*****************************************************************************
 * dvbpsi_epoch_init
 *****************************************************************************/
void dvbpsi_epoch_init(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);
    memset(p_epoch, 0, sizeof(*p_epoch));
}

/*****************************************************************************
 * dvbpsi_epoch_destroy
 *****************************************************************************/
void dvbpsi_epoch_destroy(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);
    dvbpsi_epoch_clear(p_epoch);
    free(p_epoch->p_delivered);
    p_epoch->p_delivered = NULL;
    p_epoch->i_delivered_count = 0;
    p_epoch->i_delivered_alloc = 0;
}

/*****************************************************************************
 * dvbpsi_epoch_clear
 *****************************************************************************
 * Drop the table currently being built.  The identities already delivered
 * are kept: a later rotation of them must still be suppressed.
 *****************************************************************************/
void dvbpsi_epoch_clear(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);

    if (p_epoch->p_sections)
    {
        dvbpsi_DeletePSISections(p_epoch->p_sections);
        p_epoch->p_sections = NULL;
    }
    if (p_epoch->p_table && p_epoch->pf_free_table)
        p_epoch->pf_free_table(p_epoch->p_table);
    p_epoch->p_table = NULL;
    p_epoch->pf_free_table = NULL;
    p_epoch->b_active = false;
    p_epoch->i_section_count = 0;
}

/*****************************************************************************
 * dvbpsi_epoch_reset
 *****************************************************************************/
void dvbpsi_epoch_reset(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);
    dvbpsi_epoch_clear(p_epoch);
    p_epoch->i_delivered_count = 0;
}

/*****************************************************************************
 * epoch_identity_matches
 *****************************************************************************/
static bool epoch_identity_matches(const dvbpsi_epoch_delivered_t *p_identity,
                                   const dvbpsi_psi_section_t *p_section)
{
    return p_identity->i_table_id == p_section->i_table_id
        && p_identity->i_extension == p_section->i_extension
        && p_identity->i_version == p_section->i_version
        && p_identity->i_last_section_number == p_section->i_last_number
        && p_identity->b_current_next == p_section->b_current_next;
}

/*****************************************************************************
 * dvbpsi_epoch_is_delivered
 *****************************************************************************/
bool dvbpsi_epoch_is_delivered(const dvbpsi_epoch_t *p_epoch,
                               const dvbpsi_psi_section_t *p_section)
{
    assert(p_epoch);
    assert(p_section);

    for (size_t i = 0; i < p_epoch->i_delivered_count; ++i)
    {
        if (epoch_identity_matches(&p_epoch->p_delivered[i], p_section))
            return true;
    }
    return false;
}

/*****************************************************************************
 * dvbpsi_epoch_matches
 *****************************************************************************/
bool dvbpsi_epoch_matches(const dvbpsi_epoch_t *p_epoch,
                          const dvbpsi_psi_section_t *p_section)
{
    assert(p_epoch);
    assert(p_section);

    return p_epoch->b_active
        && p_epoch->i_table_id == p_section->i_table_id
        && p_epoch->i_extension == p_section->i_extension
        && p_epoch->i_version == p_section->i_version
        && p_epoch->i_last_section_number == p_section->i_last_number
        && p_epoch->b_current_next == p_section->b_current_next;
}

/*****************************************************************************
 * dvbpsi_epoch_attach_table
 *****************************************************************************/
void dvbpsi_epoch_attach_table(dvbpsi_epoch_t *p_epoch, void *p_table,
                               void (*pf_free_table)(void *))
{
    assert(p_epoch);
    p_epoch->p_table = p_table;
    p_epoch->pf_free_table = p_table ? pf_free_table : NULL;
}

/*****************************************************************************
 * dvbpsi_epoch_take_table
 *****************************************************************************
 * Release the gathered sections and hand the built table to the caller.  The
 * epoch stops building but keeps its delivered identities for deduplication.
 *****************************************************************************/
void *dvbpsi_epoch_take_table(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);

    void *p_table = p_epoch->p_table;

    if (p_epoch->p_sections)
    {
        dvbpsi_DeletePSISections(p_epoch->p_sections);
        p_epoch->p_sections = NULL;
    }
    p_epoch->p_table = NULL;
    p_epoch->pf_free_table = NULL;
    p_epoch->b_active = false;
    p_epoch->i_section_count = 0;
    return p_table;
}

/*****************************************************************************
 * epoch_begin
 *****************************************************************************/
static void epoch_begin(dvbpsi_epoch_t *p_epoch,
                        const dvbpsi_psi_section_t *p_section)
{
    p_epoch->b_active = true;
    p_epoch->i_table_id = p_section->i_table_id;
    p_epoch->i_extension = p_section->i_extension;
    p_epoch->i_version = p_section->i_version;
    p_epoch->i_last_section_number = p_section->i_last_number;
    p_epoch->b_current_next = p_section->b_current_next;
    p_epoch->i_section_count = 0;
    p_epoch->p_sections = NULL;
    p_epoch->p_table = NULL;
    p_epoch->pf_free_table = NULL;
}

/*****************************************************************************
 * epoch_insert_section
 *****************************************************************************
 * Insert p_section in section_number order.  An existing section with the
 * same number is replaced; that does not increase the completion count.
 *****************************************************************************/
static bool epoch_insert_section(dvbpsi_epoch_t *p_epoch,
                                 dvbpsi_psi_section_t *p_section)
{
    dvbpsi_psi_section_t *p = p_epoch->p_sections;
    dvbpsi_psi_section_t *p_prev = NULL;

    while (p && p->i_number < p_section->i_number)
    {
        p_prev = p;
        p = p->p_next;
    }

    if (p && p->i_number == p_section->i_number)
    {
        /* Replace the old copy, completion does not change */
        p_section->p_next = p->p_next;
        if (p_prev)
            p_prev->p_next = p_section;
        else
            p_epoch->p_sections = p_section;
        p->p_next = NULL;
        dvbpsi_DeletePSISections(p);
        return false;
    }

    p_section->p_next = p;
    if (p_prev)
        p_prev->p_next = p_section;
    else
        p_epoch->p_sections = p_section;

    ++p_epoch->i_section_count;
    return true;
}

/*****************************************************************************
 * dvbpsi_epoch_add
 *****************************************************************************/
dvbpsi_epoch_result_t dvbpsi_epoch_add(dvbpsi_epoch_t *p_epoch,
                                       dvbpsi_psi_section_t *p_section,
                                       bool *pb_started)
{
    assert(p_epoch);
    assert(p_section);

    if (pb_started)
        *pb_started = false;

    /* Invalid section numbers never contribute to any generation */
    if (p_section->i_number > p_section->i_last_number)
    {
        dvbpsi_DeletePSISections(p_section);
        return DVBPSI_EPOCH_IGNORED;
    }

    if (!p_epoch->b_active)
    {
        if (dvbpsi_epoch_is_delivered(p_epoch, p_section))
        {
            /* Rotation of an identity that has already been handed over */
            dvbpsi_DeletePSISections(p_section);
            return DVBPSI_EPOCH_IGNORED;
        }
        epoch_begin(p_epoch, p_section);
        if (pb_started)
            *pb_started = true;
    }
    else if (!dvbpsi_epoch_matches(p_epoch, p_section))
    {
        if (dvbpsi_epoch_is_delivered(p_epoch, p_section))
        {
            /* An older, already decoded identity is still rotating on the
             * wire.  Do not let it destroy the generation being built. */
            dvbpsi_DeletePSISections(p_section);
            return DVBPSI_EPOCH_IGNORED;
        }

        /* The identity of this lane changed: drop only this lane and start
         * a new generation.  The other current_next lane is untouched. */
        dvbpsi_epoch_clear(p_epoch);
        epoch_begin(p_epoch, p_section);
        if (pb_started)
            *pb_started = true;
    }

    bool b_new = epoch_insert_section(p_epoch, p_section);

    if (b_new && p_epoch->i_section_count == p_epoch->i_last_section_number + 1)
        return DVBPSI_EPOCH_COMPLETE;

    return b_new ? DVBPSI_EPOCH_ACCEPTED : DVBPSI_EPOCH_DUPLICATE;
}

/*****************************************************************************
 * dvbpsi_epoch_mark_delivered
 *****************************************************************************/
void dvbpsi_epoch_mark_delivered(dvbpsi_epoch_t *p_epoch)
{
    assert(p_epoch);

    if (!p_epoch->b_active)
        return;

    /* Bound the history; the oldest identity is forgotten first.  Version
     * numbers are 5 bits, so this is far more than one rotation. */
    if (p_epoch->i_delivered_count >= 128)
    {
        memmove(&p_epoch->p_delivered[0], &p_epoch->p_delivered[1],
                (p_epoch->i_delivered_count - 1) * sizeof(*p_epoch->p_delivered));
        --p_epoch->i_delivered_count;
    }

    /* Grow the delivered-identity list if needed. */
    if (p_epoch->i_delivered_count == p_epoch->i_delivered_alloc)
    {
        size_t i_alloc = p_epoch->i_delivered_alloc ? p_epoch->i_delivered_alloc * 2 : 4;
        dvbpsi_epoch_delivered_t *p_delivered =
            realloc(p_epoch->p_delivered, i_alloc * sizeof(*p_delivered));
        if (p_delivered == NULL)
            return; /* deduplication is best effort if memory is exhausted */
        p_epoch->p_delivered = p_delivered;
        p_epoch->i_delivered_alloc = i_alloc;
    }

    dvbpsi_epoch_delivered_t *p_identity =
        &p_epoch->p_delivered[p_epoch->i_delivered_count];
    p_identity->i_table_id = p_epoch->i_table_id;
    p_identity->i_extension = p_epoch->i_extension;
    p_identity->i_version = p_epoch->i_version;
    p_identity->i_last_section_number = p_epoch->i_last_section_number;
    p_identity->b_current_next = p_epoch->b_current_next;
    ++p_epoch->i_delivered_count;
}
