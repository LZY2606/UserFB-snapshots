/*
 * Regression tests for per-current_next PSI table gathering.
 *
 * Sections are produced by the library's real generators, injected through
 * dvbpsi_packet_push(), and observed through the regular table callbacks.
 * Multi-section fixtures are made by hand-editing section_number in the
 * generated section list and recomputing the CRC with dvbpsi_CalculateCRC32().
 */

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "dvbpsi.h"
#include "psi.h"
#include "descriptor.h"
#include "demux.h"
#include "tables/pat.h"
#include "tables/pmt.h"
#include "tables/sdt.h"
#include "tables/bat.h"
#include "../task_support/check.h"

/* ------------------------------------------------------------------------- */
/* Fixtures and helpers                                                      */
/* ------------------------------------------------------------------------- */

typedef struct pat_log_s
{
    int      count;
    uint16_t ts_id;
    uint8_t  version;
    bool     current_next;
    uint16_t first_program;
    uint16_t first_pid;
} pat_log_t;

typedef struct pmt_log_s
{
    int      count;
    uint8_t  version;
    bool     current_next;
    uint16_t pcr_pid;
    uint16_t first_es_pid;
} pmt_log_t;

typedef struct sdt_log_s
{
    int      count;
    uint16_t extension;
    uint8_t  version;
    bool     current_next;
    uint16_t service_id;
} sdt_log_t;

static void log_pat(void *p, dvbpsi_pat_t *pat)
{
    pat_log_t *l = (pat_log_t *)p;
    ++l->count;
    l->ts_id = pat->i_ts_id;
    l->version = pat->i_version;
    l->current_next = pat->b_current_next;
    if (pat->p_first_program)
    {
        l->first_program = pat->p_first_program->i_number;
        l->first_pid = pat->p_first_program->i_pid;
    }
    /* Callback owns the table; delete it right away on purpose. */
    dvbpsi_pat_delete(pat);
}

static void log_pmt(void *p, dvbpsi_pmt_t *pmt)
{
    pmt_log_t *l = (pmt_log_t *)p;
    ++l->count;
    l->version = pmt->i_version;
    l->current_next = pmt->b_current_next;
    l->pcr_pid = pmt->i_pcr_pid;
    l->first_es_pid = pmt->p_first_es ? pmt->p_first_es->i_pid : 0;
    dvbpsi_pmt_delete(pmt);
}

static void log_sdt(void *p, dvbpsi_sdt_t *sdt)
{
    sdt_log_t *l = (sdt_log_t *)p;
    ++l->count;
    l->extension = sdt->i_extension;
    l->version = sdt->i_version;
    l->current_next = sdt->b_current_next;
    l->service_id = sdt->p_first_service ? sdt->p_first_service->i_service_id : 0;
    dvbpsi_sdt_delete(sdt);
}

static void log_bat(void *p, dvbpsi_bat_t *bat)
{
    (void)p;
    dvbpsi_bat_delete(bat);
}

/* A valid, single-section BAT on table id 0x4a. */
static dvbpsi_psi_section_t *make_bat_section(dvbpsi_t *tx, uint16_t bouquet)
{
    dvbpsi_bat_t *bat = dvbpsi_bat_new(0x4a, bouquet, 1, true);
    dvbpsi_psi_section_t *s;
    if (!bat)
        return NULL;
    if (!dvbpsi_bat_ts_add(bat, 1, 2))
    {
        dvbpsi_bat_delete(bat);
        return NULL;
    }
    s = dvbpsi_bat_sections_generate(tx, bat);
    dvbpsi_bat_delete(bat);
    return s;
}

/*
 * Inject one complete section as a single TS packet.  Used only for fixtures
 * that fit in one packet (all one- and two-section tables here are small).
 * cc is the continuity counter for the handle; a gap is produced by skipping
 * values.
 */
static bool push_section(dvbpsi_t *rx, dvbpsi_psi_section_t *s, unsigned pid,
                         unsigned cc)
{
    uint8_t packet[188];
    size_t n = 3 + s->i_length;
    if (s->p_next || n > 183)
        return false;
    if (!dvbpsi_ValidPSISection(s))
        return false;
    memset(packet, 0xff, sizeof(packet));
    packet[0] = 0x47;
    packet[1] = 0x40 | ((pid >> 8) & 0x1f);
    packet[2] = pid & 0xff;
    packet[3] = 0x10 | (cc & 0x0f);
    packet[4] = 0;
    memcpy(packet + 5, s->p_data, n);
    bool r = dvbpsi_packet_push(rx, packet);
    return r;
}

/*
 * Build a one-program PAT and split it into `sections` sections by moving
 * section numbers.  The generator puts everything into section 0, so for a
 * two-section fixture the second copy is created by renumbering a fresh
 * (identical) generated table to number 1.  The caller supplies distinct
 * program lists per section.
 */
typedef struct pat_section_build_s
{
    uint16_t ts_id;
    uint8_t  version;
    bool     current_next;
    uint16_t number;
    uint16_t last_number;
    uint16_t program;
    uint16_t pid;
} pat_section_build_t;

/* Build a PAT section with an explicit section_number/last_section_number. */
static dvbpsi_psi_section_t *make_pat_section(dvbpsi_t *tx,
                                              const pat_section_build_t *b)
{
    dvbpsi_pat_t *pat = dvbpsi_pat_new(b->ts_id, b->version, b->current_next);
    dvbpsi_psi_section_t *s;
    if (!pat)
        return NULL;
    if (!dvbpsi_pat_program_add(pat, b->program, b->pid))
    {
        dvbpsi_pat_delete(pat);
        return NULL;
    }
    s = dvbpsi_pat_sections_generate(tx, pat, 253);
    dvbpsi_pat_delete(pat);
    if (!s)
        return NULL;
    s->i_number = (uint8_t)b->number;
    s->i_last_number = (uint8_t)b->last_number;
    s->p_data[6] = s->i_number;
    s->p_data[7] = s->i_last_number;
    dvbpsi_CalculateCRC32(s);
    return s;
}

typedef struct pmt_section_build_s
{
    uint16_t program;
    uint8_t  version;
    bool     current_next;
    uint16_t pcr_pid;
    uint16_t es_pid;
    uint16_t number;
    uint16_t last_number;
} pmt_section_build_t;

static dvbpsi_psi_section_t *make_pmt_section(dvbpsi_t *tx,
                                              const pmt_section_build_t *b)
{
    dvbpsi_pmt_t *pmt = dvbpsi_pmt_new(b->program, b->version,
                                       b->current_next, b->pcr_pid);
    dvbpsi_psi_section_t *s;
    if (!pmt)
        return NULL;
    if (!dvbpsi_pmt_es_add(pmt, 0x1b, b->es_pid))
    {
        dvbpsi_pmt_delete(pmt);
        return NULL;
    }
    s = dvbpsi_pmt_sections_generate(tx, pmt);
    dvbpsi_pmt_delete(pmt);
    if (!s)
        return NULL;
    s->i_number = (uint8_t)b->number;
    s->i_last_number = (uint8_t)b->last_number;
    s->p_data[6] = s->i_number;
    s->p_data[7] = s->i_last_number;
    dvbpsi_CalculateCRC32(s);
    return s;
}

typedef struct sdt_section_build_s
{
    uint8_t  table_id;
    uint16_t ts_id;
    uint8_t  version;
    bool     current_next;
    uint16_t network_id;
    uint16_t service_id;
    uint16_t number;
    uint16_t last_number;
} sdt_section_build_t;

static dvbpsi_psi_section_t *make_sdt_section(dvbpsi_t *tx,
                                              const sdt_section_build_t *b)
{
    dvbpsi_sdt_t *sdt = dvbpsi_sdt_new(b->table_id, b->ts_id, b->version,
                                       b->current_next, b->network_id);
    dvbpsi_sdt_service_t *service;
    dvbpsi_psi_section_t *s;
    if (!sdt)
        return NULL;
    service = dvbpsi_sdt_service_add(sdt, b->service_id, false, true, 4, false);
    if (!service)
    {
        dvbpsi_sdt_delete(sdt);
        return NULL;
    }
    if (!dvbpsi_sdt_service_descriptor_add(service, 0x80, 3,
                                           (uint8_t *)"abc"))
    {
        dvbpsi_sdt_delete(sdt);
        return NULL;
    }
    s = dvbpsi_sdt_sections_generate(tx, sdt);
    dvbpsi_sdt_delete(sdt);
    if (!s)
        return NULL;
    s->i_number = (uint8_t)b->number;
    s->i_last_number = (uint8_t)b->last_number;
    s->p_data[6] = s->i_number;
    s->p_data[7] = s->i_last_number;
    dvbpsi_CalculateCRC32(s);
    return s;
}

/*
 * Convenience: push a freshly made section and release it.
 *
 * The section is deliberately pushed from a copy.  make_*_section() returns
 * the generator's section object, but push_section() hands the same p_data
 * buffer to the receive path; the packet_push decoder keeps pointers into the
 * copied TS packet, so freeing the generator object afterwards is safe.  The
 * section is released only after push_section() returns.
 */
static bool push_pat(dvbpsi_t *rx, dvbpsi_t *tx, const pat_section_build_t *b,
                     unsigned cc)
{
    dvbpsi_psi_section_t *s = make_pat_section(tx, b);
    bool ok = s && push_section(rx, s, 0, cc);
    dvbpsi_DeletePSISections(s);
    return ok;
}

static bool push_pmt(dvbpsi_t *rx, dvbpsi_t *tx, const pmt_section_build_t *b,
                     unsigned cc)
{
    dvbpsi_psi_section_t *s = make_pmt_section(tx, b);
    bool ok = s && push_section(rx, s, 100, cc);
    dvbpsi_DeletePSISections(s);
    return ok;
}

static bool push_sdt(dvbpsi_t *rx, dvbpsi_t *tx, const sdt_section_build_t *b,
                     unsigned cc)
{
    dvbpsi_psi_section_t *s = make_sdt_section(tx, b);
    bool ok = s && push_section(rx, s, 17, cc);
    dvbpsi_DeletePSISections(s);
    return ok;
}

/* ------------------------------------------------------------------------- */
/* Attach helpers                                                            */
/* ------------------------------------------------------------------------- */

static void found_sdt_cb(dvbpsi_t *rx, uint8_t table_id, uint16_t extension,
                         void *p)
{
    sdt_log_t *log = (sdt_log_t *)p;
    /* The demux callback contract returns nothing; failures surface as the
     * section being dropped, which the cases assert against. */
    (void)dvbpsi_sdt_attach(rx, table_id, extension, log_sdt, log);
}

/* ------------------------------------------------------------------------- */
/* lanes: PAT / PMT / SDT current vs next                                    */
/* ------------------------------------------------------------------------- */

static int lanes_pat_current_next_not_mixed(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* current section 0, next section 1: neither lane is complete. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 3, .current_next = true,
        .number = 0, .last_number = 1, .program = 42, .pid = 100 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 3, .current_next = false,
        .number = 1, .last_number = 1, .program = 43, .pid = 101 }, 1));
    TASK_CHECK(log.count == 0);

    /* Complete current with its own section 1 (program 42/100). */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 3, .current_next = true,
        .number = 1, .last_number = 1, .program = 43, .pid = 101 }, 2));
    TASK_CHECK(log.count == 1);
    TASK_CHECK(log.current_next == true);
    TASK_CHECK(log.first_program == 42 && log.first_pid == 100);

    /* Complete next independently; it keeps b_current_next == false. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 3, .current_next = false,
        .number = 0, .last_number = 1, .program = 44, .pid = 102 }, 3));
    TASK_CHECK(log.count == 2);
    TASK_CHECK(log.current_next == false);
    TASK_CHECK(log.first_program == 44 && log.first_pid == 102);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_pat_separate_lanes_and_rotation_dedup(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* Interleaved current/next sections of the same identity. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = true,
        .number = 0, .last_number = 1, .program = 10, .pid = 200 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = false,
        .number = 0, .last_number = 1, .program = 11, .pid = 201 }, 1));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = true,
        .number = 1, .last_number = 1, .program = 12, .pid = 202 }, 2));
    TASK_CHECK(log.count == 1 && log.current_next == true);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = false,
        .number = 1, .last_number = 1, .program = 13, .pid = 203 }, 3));
    TASK_CHECK(log.count == 2 && log.current_next == false);

    /* Duplicate rotation of both lanes: no further callbacks. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = true,
        .number = 0, .last_number = 1, .program = 10, .pid = 200 }, 4));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = true,
        .number = 1, .last_number = 1, .program = 12, .pid = 202 }, 5));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = false,
        .number = 1, .last_number = 1, .program = 13, .pid = 203 }, 6));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 9, .current_next = false,
        .number = 0, .last_number = 1, .program = 11, .pid = 201 }, 7));
    TASK_CHECK(log.count == 2);

    /* A retired identity rotating again is also suppressed. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 8, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 300 }, 8));
    TASK_CHECK(log.count == 3);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 8, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 300 }, 9));
    TASK_CHECK(log.count == 3);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_pmt_current_next_not_mixed(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pmt_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pmt_attach(rx, 42, log_pmt, &log));

    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = true,
        .pcr_pid = 256, .es_pid = 256, .number = 0, .last_number = 1 }, 0));
    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = false,
        .pcr_pid = 300, .es_pid = 300, .number = 1, .last_number = 1 }, 1));
    TASK_CHECK(log.count == 0);

    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = true,
        .pcr_pid = 256, .es_pid = 257, .number = 1, .last_number = 1 }, 2));
    TASK_CHECK(log.count == 1 && log.current_next == true);
    TASK_CHECK(log.pcr_pid == 256 && log.first_es_pid == 256);

    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = false,
        .pcr_pid = 300, .es_pid = 301, .number = 0, .last_number = 1 }, 3));
    TASK_CHECK(log.count == 2 && log.current_next == false);
    /* PMT decoder keeps the PCR_PID from the section that started the
     * table; ES list is in section_number order, so section 0 (301) is first. */
    TASK_CHECK(log.pcr_pid == 300 && log.first_es_pid == 301);

    /* Rotation of either delivered identity is suppressed, and a duplicate
     * section does not advance a generation. */
    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = false,
        .pcr_pid = 300, .es_pid = 300, .number = 1, .last_number = 1 }, 4));
    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = true,
        .pcr_pid = 256, .es_pid = 256, .number = 0, .last_number = 1 }, 5));
    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 5, .current_next = true,
        .pcr_pid = 256, .es_pid = 257, .number = 1, .last_number = 1 }, 6));
    TASK_CHECK(log.count == 2);

    dvbpsi_pmt_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_single_lane_version_change_keeps_other(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* Both lanes have a half table for version 4. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 4, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 400 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 4, .current_next = false,
        .number = 0, .last_number = 1, .program = 2, .pid = 401 }, 1));
    TASK_CHECK(log.count == 0);

    /* current moves to version 5: only its half table is dropped. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 5, .current_next = true,
        .number = 0, .last_number = 0, .program = 3, .pid = 402 }, 2));
    TASK_CHECK(log.count == 1 && log.version == 5 && log.current_next == true);

    /* next (still version 4) completes with its own section 1. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 4, .current_next = false,
        .number = 1, .last_number = 1, .program = 4, .pid = 403 }, 3));
    TASK_CHECK(log.count == 2 && log.version == 4 && log.current_next == false);
    TASK_CHECK(log.first_program == 2 && log.first_pid == 401);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_last_section_change_resets_only_that_lane(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* current lane builds a 3-section table; next lane a 2-section one. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = true,
        .number = 0, .last_number = 2, .program = 1, .pid = 410 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = false,
        .number = 0, .last_number = 1, .program = 2, .pid = 411 }, 1));
    TASK_CHECK(log.count == 0);

    /* current now says last_section_number == 1: its old half table is
     * dropped; the 2-section current table completes on its own. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = true,
        .number = 0, .last_number = 1, .program = 3, .pid = 412 }, 2));
    TASK_CHECK(log.count == 0);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = true,
        .number = 1, .last_number = 1, .program = 4, .pid = 413 }, 3));
    TASK_CHECK(log.count == 1 && log.current_next == true);
    TASK_CHECK(log.first_program == 3 && log.first_pid == 412);

    /* next lane was untouched and still completes with its old identity. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = false,
        .number = 1, .last_number = 1, .program = 5, .pid = 414 }, 4));
    TASK_CHECK(log.count == 2 && log.current_next == false);
    TASK_CHECK(log.first_program == 2 && log.first_pid == 411);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_version_wrap_31_to_0(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 31, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 500 }, 0));
    TASK_CHECK(log.count == 1 && log.version == 31);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 0, .current_next = true,
        .number = 0, .last_number = 0, .program = 2, .pid = 501 }, 1));
    TASK_CHECK(log.count == 2 && log.version == 0 && log.first_program == 2);

    /* 31 rotating again is a new identity only once; already delivered. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 31, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 500 }, 2));
    TASK_CHECK(log.count == 2);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_new_tsid_same_version(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 3, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 600 }, 0));
    TASK_CHECK(log.count == 1 && log.ts_id == 7);

    /* Same version, different transport_stream_id: must not be swallowed. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 8, .version = 3, .current_next = true,
        .number = 0, .last_number = 0, .program = 2, .pid = 601 }, 1));
    TASK_CHECK(log.count == 2 && log.ts_id == 8 && log.first_program == 2);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_sdt_current_next_not_mixed(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &log));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &log));

    /* current section 0 and next section 1: neither lane is complete. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 0));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = false,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 1));
    TASK_CHECK(log.count == 0);

    /* Complete each lane on its own; next keeps b_current_next == false. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = true,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 2));
    TASK_CHECK(log.count == 1 && log.current_next == true);
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = false,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 3));
    TASK_CHECK(log.count == 2 && log.current_next == false);

    /* Rotation of both lanes is suppressed. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 4));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = true,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 5));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 31, .current_next = false,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 6));
    TASK_CHECK(log.count == 2);

    /* Version 31 -> 0 is a new generation on the current lane. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 0, .current_next = true,
        .network_id = 70, .service_id = 702, .number = 0, .last_number = 0 }, 7));
    TASK_CHECK(log.count == 3 && log.version == 0 && log.current_next == true);

    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lanes_sdt_subtables_are_independent(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t a = {0}, b = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &a));

    /* Two subtable decoders on one demux, one per TS id. */
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &a));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 8, log_sdt, &b));

    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 0));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 0, .last_number = 1 }, 1));
    TASK_CHECK(a.count == 0 && b.count == 0);

    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 2));
    TASK_CHECK(a.count == 1 && b.count == 0);
    TASK_CHECK(a.service_id == 700);

    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 801, .number = 1, .last_number = 1 }, 3));
    TASK_CHECK(a.count == 1 && b.count == 1);
    TASK_CHECK(b.service_id == 800);

    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_sdt_detach(rx, 0x42, 8);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* discontinuity                                                             */
/* ------------------------------------------------------------------------- */

/* A continuity gap on one handle invalidates both lanes of a PAT decoder. */
static int discontinuity_pat_drops_both_lanes(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 700 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = false,
        .number = 0, .last_number = 1, .program = 2, .pid = 701 }, 1));
    TASK_CHECK(log.count == 0);

    /* Skip cc 2 -> gap at cc 3.  The section carried by the gap packet is
     * accepted but must not complete a pre-gap half table. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 700 }, 3));
    TASK_CHECK(log.count == 0);

    /* Post-gap section 1 for current: this starts a fresh generation that is
     * complete only with both sections after the gap. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 3, .pid = 702 }, 4));
    TASK_CHECK(log.count == 1 && log.current_next == true);
    TASK_CHECK(log.first_program == 1 && log.first_pid == 700);

    /* next was also invalidated: it needs both sections again. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = false,
        .number = 1, .last_number = 1, .program = 4, .pid = 703 }, 5));
    TASK_CHECK(log.count == 1);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = false,
        .number = 0, .last_number = 1, .program = 2, .pid = 701 }, 6));
    TASK_CHECK(log.count == 2 && log.current_next == false);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

/* Delivered identities must not survive a gap either. */
static int discontinuity_dedup_does_not_survive_gap(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 800 }, 0));
    TASK_CHECK(log.count == 1);

    /* Gap, then the same identity rotates: it is delivered again. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 6, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 800 }, 3));
    TASK_CHECK(log.count == 2);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

/* All affected subdecoders see a demux gap, in either arrival order. */
static int discontinuity_sdt_two_subtables_recover(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t a = {0}, b = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &a));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &a));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 8, log_sdt, &b));

    /* Pre-gap: B has a half table (section 0 of 2). */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 0, .last_number = 1 }, 0));
    TASK_CHECK(b.count == 0);

    /* Gap: cc 0 -> 3.  Arrival order A first, then B. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 1, .last_number = 1 }, 3));
    TASK_CHECK(a.count == 0);
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 801, .number = 1, .last_number = 1 }, 4));
    /* Both half tables were invalidated, so neither can complete. */
    TASK_CHECK(a.count == 0 && b.count == 0);

    /* Both subtables recover with a new full pair. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 0, .last_number = 1 }, 5));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 801, .number = 1, .last_number = 1 }, 6));
    TASK_CHECK(b.count == 1 && b.service_id == 800);
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 7));
    TASK_CHECK(a.count == 1 && a.service_id == 700);

    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_sdt_detach(rx, 0x42, 8);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int discontinuity_other_subtable_does_not_consume(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t sa = {0}, sb = {0};

    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &sa));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &sa));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 8, log_sdt, &sb));

    TASK_CHECK(dvbpsi_bat_attach(rx, 0x4a, 5, log_bat, NULL));

    /* SDT B holds a half table (section 0 of 2). */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 0, .last_number = 1 }, 0));

    /* The gap is seen by the shared demux (cc 0 -> 3).  The first section to
     * arrive afterwards belongs to another subtable (a BAT); it must not
     * consume the invalidation on behalf of the SDT subdecoders. */
    {
        dvbpsi_psi_section_t *bs = make_bat_section(tx, 5);
        TASK_CHECK(bs != NULL);
        TASK_CHECK(push_section(rx, bs, 17, 3));
        dvbpsi_DeletePSISections(bs);
    }
    TASK_CHECK(sa.count == 0 && sb.count == 0);

    /* A post-gap SDT section must not complete B's pre-gap half table. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 801, .number = 1, .last_number = 1 }, 4));
    TASK_CHECK(sb.count == 0);

    /* A and B recover independently, in different arrival orders. */
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 5));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 1, .last_number = 1 }, 6));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 8, .version = 1, .current_next = true,
        .network_id = 80, .service_id = 800, .number = 0, .last_number = 1 }, 7));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 1, .last_number = 1 }, 8));
    TASK_CHECK(sa.count == 1 && sb.count == 1);

    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_sdt_detach(rx, 0x42, 8);
    dvbpsi_bat_detach(rx, 0x4a, 5);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

/* CC wraparound (15 -> 0) is normal, not a gap. */
static int discontinuity_cc_wrap_is_not_gap(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 900 }, 14));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 900 }, 15));
    TASK_CHECK(log.count == 0);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 2, .pid = 901 }, 0));
    TASK_CHECK(log.count == 1 && log.version == 2);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int discontinuity_independent_handle_unaffected(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx1 = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx2 = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t l1 = {0}, l2 = {0};
    TASK_CHECK(tx && rx1 && rx2);
    TASK_CHECK(dvbpsi_pat_attach(rx1, log_pat, &l1));
    TASK_CHECK(dvbpsi_pat_attach(rx2, log_pat, &l2));

    /* Both handles hold half of the same identity. */
    TASK_CHECK(push_pat(rx1, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 910 }, 0));
    TASK_CHECK(push_pat(rx2, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 910 }, 0));

    /* Gap only on rx1. */
    TASK_CHECK(push_pat(rx1, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 2, .pid = 911 }, 3));
    TASK_CHECK(l1.count == 0);

    /* rx2 has no gap: its normal continuation still completes. */
    TASK_CHECK(push_pat(rx2, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 2, .pid = 911 }, 1));
    TASK_CHECK(l2.count == 1 && l2.current_next == true);

    dvbpsi_pat_detach(rx1);
    dvbpsi_pat_detach(rx2);
    dvbpsi_delete(rx1);
    dvbpsi_delete(rx2);
    dvbpsi_delete(tx);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* lifetime: bad CRC, invalid numbers, detach/re-attach                      */
/* ------------------------------------------------------------------------- */

static int lifetime_bad_crc_rejected(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    dvbpsi_psi_section_t *s;
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    s = make_pat_section(tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 920 });
    TASK_CHECK(s != NULL);
    s->p_data[3 + s->i_length - 1] ^= 0xff;      /* corrupt the CRC */
    {
        uint8_t packet[188];
        size_t n = 3 + s->i_length;
        memset(packet, 0xff, sizeof(packet));
        packet[0] = 0x47; packet[1] = 0x40; packet[2] = 0; packet[3] = 0x10;
        packet[4] = 0;
        memcpy(packet + 5, s->p_data, n);
        TASK_CHECK(dvbpsi_packet_push(rx, packet));
    }
    TASK_CHECK(log.count == 0);
    dvbpsi_DeletePSISections(s);

    /* A good section of the same identity is still delivered afterwards. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 0, .program = 1, .pid = 920 }, 1));
    TASK_CHECK(log.count == 1);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lifetime_section_number_past_last_dropped(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* section_number 2 > last_section_number 1: ignored, no completion. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 930 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 2, .last_number = 1, .program = 2, .pid = 931 }, 1));
    TASK_CHECK(log.count == 0);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 3, .pid = 932 }, 2));
    TASK_CHECK(log.count == 1);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lifetime_callback_deletes_table(void)
{
    /* log_pat/log_pmt/log_sdt all delete their table inside the callback.
     * Push a table and confirm the decoder is still usable afterwards. */
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pmt_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pmt_attach(rx, 42, log_pmt, &log));

    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 1, .current_next = true,
        .pcr_pid = 256, .es_pid = 256, .number = 0, .last_number = 0 }, 0));
    TASK_CHECK(log.count == 1);
    TASK_CHECK(push_pmt(rx, tx, &(pmt_section_build_t){
        .program = 42, .version = 2, .current_next = true,
        .pcr_pid = 257, .es_pid = 257, .number = 0, .last_number = 0 }, 1));
    TASK_CHECK(log.count == 2 && log.pcr_pid == 257);

    dvbpsi_pmt_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lifetime_pat_half_table_detach(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    pat_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));

    /* Both lanes hold a half table when detach happens; nothing must leak
     * or fire, and the state must not carry over to a fresh decoder. */
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 940 }, 0));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = false,
        .number = 0, .last_number = 1, .program = 2, .pid = 942 }, 1));
    TASK_CHECK(log.count == 0);
    dvbpsi_pat_detach(rx);

    /* Re-attach a fresh decoder on the same handle: no pre-detach state. */
    TASK_CHECK(dvbpsi_pat_attach(rx, log_pat, &log));
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 1, .last_number = 1, .program = 2, .pid = 941 }, 0));
    TASK_CHECK(log.count == 0);
    TASK_CHECK(push_pat(rx, tx, &(pat_section_build_t){
        .ts_id = 7, .version = 2, .current_next = true,
        .number = 0, .last_number = 1, .program = 1, .pid = 940 }, 1));
    TASK_CHECK(log.count == 1);

    dvbpsi_pat_detach(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lifetime_sdt_half_table_detach_reattach(void)
{
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t log = {0};
    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &log));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &log));

    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 0));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = false,
        .network_id = 70, .service_id = 702, .number = 0, .last_number = 1 }, 1));
    TASK_CHECK(log.count == 0);

    /* Detach with both lanes half built, then attach a new decoder for the
     * same id: the old sections must not be reused. */
    dvbpsi_sdt_detach(rx, 0x42, 7);
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &log));
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 701, .number = 1, .last_number = 1 }, 2));
    TASK_CHECK(log.count == 0);
    TASK_CHECK(push_sdt(rx, tx, &(sdt_section_build_t){
        .table_id = 0x42, .ts_id = 7, .version = 1, .current_next = true,
        .network_id = 70, .service_id = 700, .number = 0, .last_number = 1 }, 3));
    TASK_CHECK(log.count == 1 && log.service_id == 700);

    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

static int lifetime_single_section_and_descriptors(void)
{
    /* Plain single-section round trip with descriptor content preserved. */
    dvbpsi_t *tx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    dvbpsi_t *rx = dvbpsi_new(NULL, DVBPSI_MSG_NONE);
    sdt_log_t log = {0};
    dvbpsi_sdt_t *sdt;
    dvbpsi_sdt_service_t *service;
    dvbpsi_psi_section_t *s;

    TASK_CHECK(tx && rx);
    TASK_CHECK(dvbpsi_AttachDemux(rx, found_sdt_cb, &log));
    TASK_CHECK(dvbpsi_sdt_attach(rx, 0x42, 7, log_sdt, &log));

    sdt = dvbpsi_sdt_new(0x42, 7, 3, true, 8);
    TASK_CHECK(sdt != NULL);
    service = dvbpsi_sdt_service_add(sdt, 42, false, true, 4, false);
    TASK_CHECK(service != NULL);
    TASK_CHECK(dvbpsi_sdt_service_descriptor_add(service, 0x80, 3,
                                                 (uint8_t *)"abc") != NULL);
    s = dvbpsi_sdt_sections_generate(tx, sdt);
    TASK_CHECK(s != NULL);
    TASK_CHECK(push_section(rx, s, 17, 0));
    TASK_CHECK(log.count == 1 && log.service_id == 42);
    TASK_CHECK(log.version == 3 && log.current_next == true);

    dvbpsi_DeletePSISections(s);
    dvbpsi_sdt_delete(sdt);
    dvbpsi_sdt_detach(rx, 0x42, 7);
    dvbpsi_DetachDemux(rx);
    dvbpsi_delete(rx);
    dvbpsi_delete(tx);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Case table                                                                */
/* ------------------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "lanes", "pat_current_next_not_mixed",
      lanes_pat_current_next_not_mixed },
    { "lanes", "pat_separate_lanes_and_rotation_dedup",
      lanes_pat_separate_lanes_and_rotation_dedup },
    { "lanes", "pmt_current_next_not_mixed",
      lanes_pmt_current_next_not_mixed },
    { "lanes", "single_lane_version_change_keeps_other",
      lanes_single_lane_version_change_keeps_other },
    { "lanes", "last_section_change_resets_only_that_lane",
      lanes_last_section_change_resets_only_that_lane },
    { "lanes", "version_wrap_31_to_0",
      lanes_version_wrap_31_to_0 },
    { "lanes", "pat_new_tsid_same_version",
      lanes_new_tsid_same_version },
    { "lanes", "sdt_current_next_not_mixed",
      lanes_sdt_current_next_not_mixed },
    { "lanes", "sdt_subtables_are_independent",
      lanes_sdt_subtables_are_independent },

    { "discontinuity", "pat_drops_both_lanes",
      discontinuity_pat_drops_both_lanes },
    { "discontinuity", "dedup_does_not_survive_gap",
      discontinuity_dedup_does_not_survive_gap },

    { "discontinuity", "other_subtable_does_not_consume",
      discontinuity_other_subtable_does_not_consume },
    { "discontinuity", "cc_wrap_is_not_gap",
      discontinuity_cc_wrap_is_not_gap },
    { "discontinuity", "independent_handle_unaffected",
      discontinuity_independent_handle_unaffected },

    { "lifetime", "bad_crc_rejected",
      lifetime_bad_crc_rejected },
    { "lifetime", "section_number_past_last_dropped",
      lifetime_section_number_past_last_dropped },
    { "lifetime", "callback_deletes_table",
      lifetime_callback_deletes_table },
    { "lifetime", "pat_half_table_detach",
      lifetime_pat_half_table_detach },
    { "lifetime", "sdt_half_table_detach_reattach",
      lifetime_sdt_half_table_detach_reattach },
    { "lifetime", "single_section_and_descriptors",
      lifetime_single_section_and_descriptors },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
