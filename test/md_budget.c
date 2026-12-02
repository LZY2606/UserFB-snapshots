/*
 * Regression tests for the budget-limited parsing entry point md_parse_budget().
 *
 * The meters count three kinds of real production work:
 *  - records (MD_BLOCK / MD_LINE / MD_VERBATIMLINE) appended into the block
 *    record area,
 *  - the nesting depth of real list and block quote containers,
 *  - inline mark work (each candidate mark collected, and each recorded mark
 *    inspected by md_analyze_marks, including re-inspections).
 *
 * A limit only trips on the first step which would exceed it: using the whole
 * limit is still allowed and the very next step is rejected.
 */

#include "md4c.h"
#include "task_support/check.h"

#include <string.h>


/* Inputs driving the three first-rejection kinds. */
static const char TABLE_INPUT[] = "| a | b |\n| - | - |\n| 1 | 2 |\n";
static const char QUOTES_INPUT[] = "> a\n>> b\n>>> c\n";
static const char FOOTNOTE_INPUT[] =
    "para one with [^x] ref\n\nmore text after gap [^x]\n\n[^x]: footnote body words\n";
static const char PLAIN_INPUT[] = "hello world\n";

/* Measured totals (how much work each input actually performs) and the
 * reports produced one unit below the limit. */
#define TABLE_BLOCK_TOTAL       4u      /* 1 MD_BLOCK_TABLE + 3 MD_LINE. */
#define TABLE_BLOCK_REJECT      3u
#define TABLE_BLOCK_REJECT_OFF  20u     /* Start of the third (body) line. */

#define QUOTE_DEPTH_TOTAL       3u      /* Three nested block quotes. */
#define QUOTE_DEPTH_REJECT      2u
#define QUOTE_DEPTH_REJECT_OFF  9u      /* Start of the ">>> c" line. */

#define FOOTNOTE_MARK_TOTAL     32u
#define FOOTNOTE_MARK_REJECT    1u
#define FOOTNOTE_MARK_REJECT_USED 1u
#define FOOTNOTE_MARK_REJECT_OFF 15u    /* The '^' of the first "[^x]". */

#define TABLE_MARK_PROBE_BUDGET 4u      /* Table probing needs more than this. */

#define PLAIN_BLOCK_TOTAL       2u      /* 1 MD_BLOCK_P + 1 MD_LINE. */

/* Exact work each fixture performs, so an equal-limit budget must still
 * allow the whole parse. */
struct fixture_totals {
    const char* input;
    unsigned block_records;
    unsigned container_depth;
    unsigned mark_work;
};

static const struct fixture_totals FIXTURE_TOTALS[] = {
    { TABLE_INPUT,     4u,  1u, 32u },
    { QUOTES_INPUT,   12u,  3u, 12u },
    { FOOTNOTE_INPUT,  6u,  1u, 32u },
};


/* A recorder of every business parsing event. */
enum { EV_ENTER_BLOCK, EV_LEAVE_BLOCK, EV_ENTER_SPAN, EV_LEAVE_SPAN, EV_TEXT };

struct budget_event {
    int cb;
    int type;
    unsigned size;
};

struct budget_recorder {
    struct budget_event events[4096];
    size_t count;
    int stop_return;      /* Value the callbacks return; 0 = keep going. */
};

static void
recorder_reset(struct budget_recorder* rec)
{
    memset(rec, 0, sizeof(*rec));
}

static int
recorder_push(struct budget_recorder* rec, int cb, int type, unsigned size)
{
    if(rec->count < sizeof(rec->events)/sizeof(rec->events[0])) {
        rec->events[rec->count].cb = cb;
        rec->events[rec->count].type = type;
        rec->events[rec->count].size = size;
    }
    rec->count++;
    return rec->stop_return;
}

static int rec_enter_block(MD_BLOCKTYPE t, void* d, void* u)
{
    (void)d;
    return recorder_push((struct budget_recorder*)u, EV_ENTER_BLOCK, (int)t, 0);
}
static int rec_leave_block(MD_BLOCKTYPE t, void* d, void* u)
{
    (void)d;
    return recorder_push((struct budget_recorder*)u, EV_LEAVE_BLOCK, (int)t, 0);
}
static int rec_enter_span(MD_SPANTYPE t, void* d, void* u)
{
    (void)d;
    return recorder_push((struct budget_recorder*)u, EV_ENTER_SPAN, (int)t, 0);
}
static int rec_leave_span(MD_SPANTYPE t, void* d, void* u)
{
    (void)d;
    return recorder_push((struct budget_recorder*)u, EV_LEAVE_SPAN, (int)t, 0);
}
static int rec_text(MD_TEXTTYPE t, const MD_CHAR* s, MD_SIZE n, void* u)
{
    (void)s;
    return recorder_push((struct budget_recorder*)u, EV_TEXT, (int)t, (unsigned)n);
}

static void
recorder_parser(MD_PARSER* parser, unsigned flags, struct budget_recorder* rec)
{
    memset(parser, 0, sizeof(*parser));
    parser->abi_version = 0;
    parser->flags = flags;
    parser->enter_block = rec_enter_block;
    parser->leave_block = rec_leave_block;
    parser->enter_span = rec_enter_span;
    parser->leave_span = rec_leave_span;
    parser->text = rec_text;
    (void)rec;
}


/***********************
 ***  work_budget    ***
 ***********************/

/* Block metering counts records actually written, not rendered blocks: a
 * plain paragraph is one MD_BLOCK_P plus one MD_LINE. */
static int
wb_block_records_are_writes(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);

    /* Exactly the total fits. */
    memset(&budget, 0, sizeof(budget));
    budget.block_records = PLAIN_BLOCK_TOTAL;
    rc = md_parse_budget(PLAIN_INPUT, (MD_SIZE)strlen(PLAIN_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == 0);
    TASK_CHECK(report.kind == MD_BUDGET_NONE);

    /* One below trips the block-record meter before the second write. */
    budget.block_records = PLAIN_BLOCK_TOTAL - 1;
    rc = md_parse_budget(PLAIN_INPUT, (MD_SIZE)strlen(PLAIN_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_BLOCK_RECORDS);
    TASK_CHECK(report.used == PLAIN_BLOCK_TOTAL - 1);
    return 0;
}

/* Container depth metering follows the real list/quote nesting. */
static int
wb_depth_counts_nesting(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);

    memset(&budget, 0, sizeof(budget));
    budget.container_depth = QUOTE_DEPTH_TOTAL;
    rc = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == 0);
    TASK_CHECK(report.kind == MD_BUDGET_NONE);

    budget.container_depth = QUOTE_DEPTH_TOTAL - 1;
    rc = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_CONTAINER_DEPTH);
    TASK_CHECK(report.used == QUOTE_DEPTH_TOTAL - 1);
    return 0;
}

/* Table probing performs mark work: with tables enabled the same input needs
 * more mark steps than with the extension disabled at the identical budget. */
static int
wb_table_probe_is_charged(void)
{
    MD_PARSER parser_on, parser_off;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc_on, rc_off;

    memset(&budget, 0, sizeof(budget));
    budget.mark_work = TABLE_MARK_PROBE_BUDGET;

    recorder_reset(&rec);
    recorder_parser(&parser_on, MD_DIALECT_GITHUB, &rec);
    rc_on = md_parse_budget(TABLE_INPUT, (MD_SIZE)strlen(TABLE_INPUT),
                            &parser_on, &rec, &budget, &report);
    TASK_CHECK(rc_on == -2);
    TASK_CHECK(report.kind == MD_BUDGET_MARK_WORK);
    TASK_CHECK(report.used == TABLE_MARK_PROBE_BUDGET);

    recorder_reset(&rec);
    recorder_parser(&parser_off, MD_DIALECT_GITHUB & ~MD_FLAG_TABLES, &rec);
    rc_off = md_parse_budget(TABLE_INPUT, (MD_SIZE)strlen(TABLE_INPUT),
                             &parser_off, &rec, &budget, &report);
    TASK_CHECK(rc_off == 0);
    TASK_CHECK(report.kind == MD_BUDGET_NONE);
    return 0;
}


/***********************
 ***  rejection      ***
 ***********************/

/* Plain table: first block-record rejection, with no business event delivered. */
static int
rj_table_block_first(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);
    memset(&budget, 0, sizeof(budget));
    budget.block_records = TABLE_BLOCK_REJECT;

    rc = md_parse_budget(TABLE_INPUT, (MD_SIZE)strlen(TABLE_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_BLOCK_RECORDS);
    TASK_CHECK(report.used == TABLE_BLOCK_REJECT);
    TASK_CHECK(report.offset == TABLE_BLOCK_REJECT_OFF);
    TASK_CHECK(rec.count == 0);       /* Not a single business event escaped. */
    return 0;
}

/* Nested block quotes: first container-depth rejection. */
static int
rj_quote_depth_first(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);
    memset(&budget, 0, sizeof(budget));
    budget.container_depth = QUOTE_DEPTH_REJECT;

    rc = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_CONTAINER_DEPTH);
    TASK_CHECK(report.used == QUOTE_DEPTH_REJECT);
    TASK_CHECK(report.offset == QUOTE_DEPTH_REJECT_OFF);
    TASK_CHECK(rec.count == 0);
    return 0;
}

/* Cross-paragraph footnote: first mark-work rejection, attributed to a mark. */
static int
rj_footnote_mark_first(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);
    memset(&budget, 0, sizeof(budget));
    budget.mark_work = FOOTNOTE_MARK_REJECT;

    rc = md_parse_budget(FOOTNOTE_INPUT, (MD_SIZE)strlen(FOOTNOTE_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_MARK_WORK);
    TASK_CHECK(report.used == FOOTNOTE_MARK_REJECT_USED);
    TASK_CHECK(report.offset == FOOTNOTE_MARK_REJECT_OFF);
    TASK_CHECK(FOOTNOTE_INPUT[report.offset] == '^');
    TASK_CHECK(rec.count == 0);
    return 0;
}

/* When one action crosses two limits, container depth wins. */
static int
rj_depth_takes_precedence(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_reset(&rec);
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);
    memset(&budget, 0, sizeof(budget));
    budget.block_records = 6u;        /* Would also reject on this input. */
    budget.container_depth = QUOTE_DEPTH_REJECT;

    rc = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                         &parser, &rec, &budget, &report);
    TASK_CHECK(rc == -2);
    TASK_CHECK(report.kind == MD_BUDGET_CONTAINER_DEPTH);
    TASK_CHECK(report.used == QUOTE_DEPTH_REJECT);
    TASK_CHECK(report.offset == QUOTE_DEPTH_REJECT_OFF);
    return 0;
}

/* The report must not depend on which syntax callbacks are registered. */
static int
rj_report_independent_of_callbacks(void)
{
    MD_PARSER full, sparse;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report_full, report_sparse;
    int rc_full, rc_sparse;

    memset(&budget, 0, sizeof(budget));
    budget.container_depth = QUOTE_DEPTH_REJECT;

    recorder_reset(&rec);
    recorder_parser(&full, MD_DIALECT_GITHUB, &rec);
    rc_full = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                              &full, &rec, &budget, &report_full);

    /* A parser with most syntax callbacks missing. */
    recorder_reset(&rec);
    recorder_parser(&sparse, MD_DIALECT_GITHUB, &rec);
    sparse.enter_span = NULL;
    sparse.leave_span = NULL;
    sparse.text = NULL;
    sparse.enter_block = NULL;
    rc_sparse = md_parse_budget(QUOTES_INPUT, (MD_SIZE)strlen(QUOTES_INPUT),
                                &sparse, &rec, &budget, &report_sparse);

    TASK_CHECK(rc_full == -2 && rc_sparse == -2);
    TASK_CHECK(memcmp(&report_full, &report_sparse, sizeof(report_full)) == 0);
    TASK_CHECK(rec.count == 0);
    return 0;
}


/***********************
 ***  compatibility ***
 ***********************/

/* Limits set to the exact amount of work still allow the full parse. */
static int
cp_equal_limits_succeed(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    size_t i;

    recorder_parser(&parser, MD_DIALECT_GITHUB, NULL);

    for(i = 0; i < sizeof(FIXTURE_TOTALS)/sizeof(FIXTURE_TOTALS[0]); i++) {
        const struct fixture_totals* f = &FIXTURE_TOTALS[i];

        recorder_reset(&rec);
        memset(&budget, 0, sizeof(budget));
        budget.block_records = f->block_records;
        budget.container_depth = f->container_depth;
        budget.mark_work = f->mark_work;

        int rc = md_parse_budget(f->input, (MD_SIZE)strlen(f->input),
                                 &parser, &rec, &budget, &report);
        TASK_CHECK(rc == 0);
        TASK_CHECK(report.kind == MD_BUDGET_NONE);
        TASK_CHECK(rec.count > 0);    /* Events are delivered on the second pass. */
    }
    return 0;
}

/* All-zero limits impose no restriction and report no rejection. */
static int
cp_zero_limits_unconstrained(void)
{
    static const char* const inputs[] = {
        TABLE_INPUT, QUOTES_INPUT, FOOTNOTE_INPUT, PLAIN_INPUT
    };
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET budget;
    MD_BUDGET_REPORT report;
    size_t i;

    memset(&budget, 0, sizeof(budget));   /* Every limit zero = unlimited. */
    recorder_parser(&parser, MD_DIALECT_GITHUB, &rec);

    for(i = 0; i < sizeof(inputs)/sizeof(inputs[0]); i++) {
        recorder_reset(&rec);
        int rc = md_parse_budget(inputs[i], (MD_SIZE)strlen(inputs[i]),
                                 &parser, &rec, &budget, &report);
        TASK_CHECK(rc == 0);
        TASK_CHECK(report.kind == MD_BUDGET_NONE);
        TASK_CHECK(rec.count > 0);
    }
    return 0;
}

static int
events_match(const struct budget_recorder* a, const struct budget_recorder* b)
{
    if(a->count != b->count)
        return 0;
    return memcmp(a->events, b->events,
                  a->count * sizeof(a->events[0])) == 0;
}

/* The limited entry, when not rejecting, emits exactly the old entry's events;
 * the isolated pre-check contributes no business events. */
static int
cp_output_matches_md_parse(void)
{
    static const char* const inputs[] = {
        TABLE_INPUT, QUOTES_INPUT, FOOTNOTE_INPUT, PLAIN_INPUT
    };
    MD_PARSER parser;
    MD_BUDGET unlimited;
    MD_BUDGET_REPORT report;
    struct budget_recorder via_parse, via_budget;
    size_t i;

    memset(&unlimited, 0, sizeof(unlimited));
    recorder_parser(&parser, MD_DIALECT_GITHUB, NULL);

    for(i = 0; i < sizeof(inputs)/sizeof(inputs[0]); i++) {
        MD_SIZE size = (MD_SIZE)strlen(inputs[i]);

        recorder_reset(&via_parse);
        TASK_CHECK(md_parse(inputs[i], size, &parser, &via_parse) == 0);

        recorder_reset(&via_budget);
        TASK_CHECK(md_parse_budget(inputs[i], size, &parser, &via_budget,
                                   &unlimited, &report) == 0);
        TASK_CHECK(report.kind == MD_BUDGET_NONE);
        TASK_CHECK(events_match(&via_parse, &via_budget));
    }
    return 0;
}

/* After a budget failure, the same input with no limits succeeds through both
 * entries and yields identical events. */
static int
cp_after_failure_unlimited_matches(void)
{
    MD_PARSER parser;
    MD_BUDGET tight, unlimited;
    MD_BUDGET_REPORT report;
    struct budget_recorder rec_fail, rec_parse, rec_budget;
    MD_SIZE size = (MD_SIZE)strlen(FOOTNOTE_INPUT);

    recorder_parser(&parser, MD_DIALECT_GITHUB, NULL);
    memset(&tight, 0, sizeof(tight));
    tight.mark_work = FOOTNOTE_MARK_REJECT;
    memset(&unlimited, 0, sizeof(unlimited));

    recorder_reset(&rec_fail);
    TASK_CHECK(md_parse_budget(FOOTNOTE_INPUT, size, &parser, &rec_fail,
                               &tight, &report) == -2);
    TASK_CHECK(rec_fail.count == 0);

    /* Same input, unlimited, through the new entry and the old entry. */
    recorder_reset(&rec_budget);
    TASK_CHECK(md_parse_budget(FOOTNOTE_INPUT, size, &parser, &rec_budget,
                               &unlimited, &report) == 0);
    recorder_reset(&rec_parse);
    TASK_CHECK(md_parse(FOOTNOTE_INPUT, size, &parser, &rec_parse) == 0);

    TASK_CHECK(events_match(&rec_parse, &rec_budget));
    TASK_CHECK(rec_budget.count > 0);
    return 0;
}

/* A callback's own early-stop value is preserved and never confused with the
 * budget rejection code. */
static int
cp_callback_stop_distinct_from_budget(void)
{
    MD_PARSER parser;
    struct budget_recorder rec;
    MD_BUDGET unlimited;
    MD_BUDGET_REPORT report;
    int rc;

    recorder_parser(&parser, MD_DIALECT_GITHUB, NULL);
    memset(&unlimited, 0, sizeof(unlimited));
    recorder_reset(&rec);
    rec.stop_return = 7;     /* Old-style early stop from a business callback. */

    rc = md_parse_budget(PLAIN_INPUT, (MD_SIZE)strlen(PLAIN_INPUT),
                         &parser, &rec, &unlimited, &report);
    TASK_CHECK(rc == 7);     /* Propagated, distinct from the -2 budget code. */
    TASK_CHECK(report.kind == MD_BUDGET_NONE);
    return 0;
}


const struct task_case task_cases[] = {
    { "work_budget",   "block_records_are_writes",   wb_block_records_are_writes },
    { "work_budget",   "depth_counts_nesting",       wb_depth_counts_nesting },
    { "work_budget",   "table_probe_is_charged",     wb_table_probe_is_charged },

    { "rejection",     "table_block_first",          rj_table_block_first },
    { "rejection",     "quote_depth_first",          rj_quote_depth_first },
    { "rejection",     "footnote_mark_first",        rj_footnote_mark_first },
    { "rejection",     "depth_takes_precedence",     rj_depth_takes_precedence },
    { "rejection",     "report_independent_of_cbs",  rj_report_independent_of_callbacks },

    { "compatibility", "equal_limits_succeed",       cp_equal_limits_succeed },
    { "compatibility", "zero_limits_unconstrained",  cp_zero_limits_unconstrained },
    { "compatibility", "output_matches_md_parse",     cp_output_matches_md_parse },
    { "compatibility", "after_failure_unlimited",    cp_after_failure_unlimited_matches },
    { "compatibility", "callback_stop_distinct",     cp_callback_stop_distinct_from_budget },
};

const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
