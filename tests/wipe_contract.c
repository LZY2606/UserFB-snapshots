/* Wipe-contract regression tests for Monocypher's AEAD cleanup paths.
 *
 * Registered per task_support/README.md: groups authentication,
 * lifetime and compatibility, driven by task_support/driver.c.
 *
 * Two builds run the same cases:
 *  - TASK_WIPE_TEST defined (observed): the real C paths report wipe
 *    observations (call number, region identity, logical length,
 *    phase) through the probes in task_support/wipe_probe.h, and the
 *    lifetime cases check them against per-call checklists.
 *  - TASK_WIPE_TEST undefined (release): no probe code exists in the
 *    library; the same cases assert the original public results, and
 *    the compatibility case pins the original outputs byte for byte.
 *
 * All keys and messages are fixed, self-made local test data.  The
 * observer only reads a few fixed synthetic offsets of each region
 * while the owning object is still alive, and only ever logs call
 * number, category, length and pass status -- never key material,
 * addresses, or unauthenticated plaintext.
 */
#include "task_support/check.h"
#include "monocypher.h"
#include <stdint.h>
#include <string.h>

#ifdef TASK_WIPE_TEST
#include "task_support/wipe_probe.h"
#include <stdio.h>
#endif

/* ---------------------------------------------------------------- */
/* Fixed self-made test inputs                                       */
/* ---------------------------------------------------------------- */

static const uint8_t key1[32] = {
    0x01,0x23,0x45,0x67,0x89,0xab,0xcd,0xef,
    0xfe,0xdc,0xba,0x98,0x76,0x54,0x32,0x10,
    0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,
    0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff,0x00
};
static const uint8_t key2[32] = { /* second fixed key: rejections */
    0xf1,0xe2,0xd3,0xc4,0xb5,0xa6,0x97,0x88,
    0x79,0x6a,0x5b,0x4c,0x3d,0x2e,0x1f,0x00,
    0x0f,0x1e,0x2d,0x3c,0x4b,0x5a,0x69,0x78,
    0x87,0x96,0xa5,0xb4,0xc3,0xd2,0xe1,0xf0
};
static const uint8_t nonce[24] = {
    0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
    0x38,0x39,0x3a,0x3b,0x3c,0x3d,0x3e,0x3f,
    0x40,0x41,0x42,0x43,0x44,0x45,0x46,0x47
};
static const uint8_t ad[]   = "aead-header";
static const uint8_t msg1[] = "first segment!";
static const uint8_t msg2[] = "2nd";
#define AD_LEN   (sizeof(ad)   - 1)
#define MSG1_LEN (sizeof(msg1) - 1)
#define MSG2_LEN (sizeof(msg2) - 1)

#define SENTINEL 0x5a

/* ---------------------------------------------------------------- */
/* Test-only observer (observed build only)                          */
/* ---------------------------------------------------------------- */

#ifdef TASK_WIPE_TEST

struct wipe_event {
    unsigned call;   /* which top-level API call of this case */
    int      region; /* entity identity                        */
    int      phase;  /* TASK_PHASE_LIVE / TASK_PHASE_WIPED     */
    size_t   len;    /* logical length of the observed range   */
    int      pass;   /* 1 = contract held at this observation  */
};

static struct wipe_event events[256];
static size_t   event_count;
static unsigned call_no;
static struct {
    int          active;
    int          region;
    const void  *ptr;
    size_t       size;
} pending;

static const char *region_name(int region)
{
    switch (region) {
    case TASK_REGION_STREAM_CTX:  return "stream_ctx";
    case TASK_REGION_AUTH_KEY:    return "auth_key";
    case TASK_REGION_REAL_MAC:    return "real_mac";
    case TASK_REGION_ONESHOT_CTX: return "oneshot_ctx";
    default:                      return "unknown";
    }
}

static const char *phase_name(int phase)
{
    return phase == TASK_PHASE_LIVE ? "live" : "wiped";
}

static void record_event(int region, int phase, size_t len, int pass)
{
    if (event_count < sizeof(events) / sizeof(events[0])) {
        events[event_count].call   = call_no;
        events[event_count].region = region;
        events[event_count].phase  = phase;
        events[event_count].len    = len;
        events[event_count].pass   = pass;
        event_count++;
    }
    /* The log carries only number, category, length and status. */
    printf("WIPE_EVENT call=%u region=%s phase=%s len=%lu pass=%d\n",
           call_no, region_name(region), phase_name(phase),
           (unsigned long)len, pass);
}

/* A few fixed synthetic offsets, always inside [0, size). */
static size_t sample_pos(size_t size, unsigned i)
{
    switch (i & 7) {
    case 0:  return 0;
    case 1:  return size / 8;
    case 2:  return size / 4;
    case 3:  return size / 2;
    case 4:  return size / 2 + size / 4;
    case 5:  return size - 1 - size / 4;
    case 6:  return size - 1 - size / 8;
    default: return size - 1;
    }
}

static int sampled_all_zero(const uint8_t *p, size_t size)
{
    unsigned i;
    for (i = 0; i < 8; i++)
        if (p[sample_pos(size, i)] != 0)
            return 0;
    return 1;
}

static int sampled_any_nonzero(const uint8_t *p, size_t size)
{
    unsigned i;
    for (i = 0; i < 8; i++)
        if (p[sample_pos(size, i)] != 0)
            return 1;
    return 0;
}

/* Probe entry points, called from the real C paths (see
 * task_support/wipe_probe.h).  They run while the observed object is
 * still alive; nothing is read back after its scope has ended. */

void task_wipe_live(int region, const void *data, size_t size)
{
    /* Last protocol use is done; the region must not be erased yet. */
    record_event(region, TASK_PHASE_LIVE, size,
                 sampled_any_nonzero((const uint8_t *)data, size));
}

void task_wipe_expect(int region, const void *data, size_t size)
{
    if (pending.active) {
        /* The previous expectation never reached crypto_wipe:
         * that region's wipe is missing entirely. */
        record_event(pending.region, TASK_PHASE_WIPED, pending.size, 0);
    }
    pending.active = 1;
    pending.region = region;
    pending.ptr    = data;
    pending.size   = size;
}

void task_wipe_wiped(const void *data, size_t size)
{
    int pass;
    if (!pending.active)
        return; /* untagged internal wipe: outside the contract */
    /* The real crypto_wipe just completed over (data, size).  It must
     * be exactly the armed entity -- not a wrong neighbour, not a
     * partial range -- and the sampled bytes must all be zero. */
    pass = data == pending.ptr
        && size == pending.size
        && sampled_all_zero((const uint8_t *)data, size);
    record_event(pending.region, TASK_PHASE_WIPED, size, pass);
    pending.active = 0;
}

/* ---- per-call checklists ---------------------------------------- */

struct expected_event {
    int    region;
    int    phase;
    size_t len;
};
#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CTX_LEN  sizeof(crypto_aead_ctx)

/* crypto_aead_write (also the body of the one-shot lock) */
static const struct expected_event write_events[] = {
    { TASK_REGION_AUTH_KEY,   TASK_PHASE_LIVE,  64      },
    { TASK_REGION_STREAM_CTX, TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_AUTH_KEY,   TASK_PHASE_WIPED, 64      },
};
/* crypto_aead_read (also the body of the one-shot unlock) */
static const struct expected_event read_events[] = {
    { TASK_REGION_AUTH_KEY,   TASK_PHASE_LIVE,  64      },
    { TASK_REGION_REAL_MAC,   TASK_PHASE_LIVE,  16      },
    { TASK_REGION_STREAM_CTX, TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_AUTH_KEY,   TASK_PHASE_WIPED, 64      },
    { TASK_REGION_REAL_MAC,   TASK_PHASE_WIPED, 16      },
};
static const struct expected_event lock_events[] = {
    { TASK_REGION_AUTH_KEY,    TASK_PHASE_LIVE,  64      },
    { TASK_REGION_STREAM_CTX,  TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_AUTH_KEY,    TASK_PHASE_WIPED, 64      },
    { TASK_REGION_ONESHOT_CTX, TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_ONESHOT_CTX, TASK_PHASE_WIPED, CTX_LEN },
};
static const struct expected_event unlock_events[] = {
    { TASK_REGION_AUTH_KEY,    TASK_PHASE_LIVE,  64      },
    { TASK_REGION_REAL_MAC,    TASK_PHASE_LIVE,  16      },
    { TASK_REGION_STREAM_CTX,  TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_AUTH_KEY,    TASK_PHASE_WIPED, 64      },
    { TASK_REGION_REAL_MAC,    TASK_PHASE_WIPED, 16      },
    { TASK_REGION_ONESHOT_CTX, TASK_PHASE_LIVE,  CTX_LEN },
    { TASK_REGION_ONESHOT_CTX, TASK_PHASE_WIPED, CTX_LEN },
};
/* Independent exit-path checklist: what a rejected unlock must erase,
 * in order, on its way out. */
static const struct expected_event reject_exit_wipes[] = {
    { TASK_REGION_AUTH_KEY,    TASK_PHASE_WIPED, 64      },
    { TASK_REGION_REAL_MAC,    TASK_PHASE_WIPED, 16      },
    { TASK_REGION_ONESHOT_CTX, TASK_PHASE_WIPED, CTX_LEN },
};

static void begin_call(void)
{
    call_no++;
    event_count   = 0;
    pending.active = 0; /* a leftover here already failed the last
                         * checklist's missing-event check */
}

/* Full ordered sequence for the call that just ran. */
static int check_events(const struct expected_event *exp, size_t n)
{
    size_t i;
    if (pending.active)
        return 0; /* armed but never wiped: missed wipe */
    if (event_count != n)
        return 0;
    for (i = 0; i < n; i++) {
        if (events[i].call   != call_no       ||
            events[i].region != exp[i].region ||
            events[i].phase  != exp[i].phase  ||
            events[i].len    != exp[i].len    ||
            !events[i].pass)
            return 0;
    }
    return 1;
}

/* Independent view: only the WIPED-phase events, in order. */
static int check_exit_wipes(const struct expected_event *exp, size_t n)
{
    size_t i, j = 0;
    if (pending.active)
        return 0;
    for (i = 0; i < event_count; i++) {
        if (events[i].phase != TASK_PHASE_WIPED)
            continue;
        if (j >= n)
            return 0;
        if (events[i].region != exp[j].region ||
            events[i].len    != exp[j].len    ||
            !events[i].pass)
            return 0;
        j++;
    }
    return j == n;
}

#else /* !TASK_WIPE_TEST */

#define begin_call() ((void)0)

#endif /* TASK_WIPE_TEST */

/* ---------------------------------------------------------------- */
/* Shared scenarios                                                  */
/* ---------------------------------------------------------------- */

static void lock_msg1(uint8_t *cipher, uint8_t *mac)
{
    crypto_aead_lock(cipher, mac, key1, nonce, ad, AD_LEN, msg1, MSG1_LEN);
}

/* ---------------------------------------------------------------- */
/* authentication                                                    */
/* ---------------------------------------------------------------- */

static int auth_oneshot_roundtrip(void)
{
    uint8_t cipher[MSG1_LEN], mac[16], out[MSG1_LEN];
    lock_msg1(cipher, mac);
    TASK_CHECK(memcmp(cipher, msg1, MSG1_LEN) != 0);
    memset(out, SENTINEL, MSG1_LEN);
    TASK_CHECK(crypto_aead_unlock(out, mac, key1, nonce,
                                  ad, AD_LEN, cipher, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(out, msg1, MSG1_LEN) == 0);
    return 0;
}

static int auth_stream_two_segments(void)
{
    crypto_aead_ctx writer, reader;
    crypto_aead_ctx initial, after_seg1;
    uint8_t c1[MSG1_LEN], m1[16], c2[MSG2_LEN], m2[16];
    uint8_t o1[MSG1_LEN], o2[MSG2_LEN];

    crypto_aead_init_x(&writer, key1, nonce);
    crypto_aead_init_x(&reader, key1, nonce);
    initial = writer;

    crypto_aead_write(&writer, c1, m1, ad, AD_LEN, msg1, MSG1_LEN);
    after_seg1 = writer;
    crypto_aead_write(&writer, c2, m2, ad, AD_LEN, msg2, MSG2_LEN);

    TASK_CHECK(crypto_aead_read(&reader, o1, m1, ad, AD_LEN, c1, MSG1_LEN) == 0);
    /* Public state progression: both sides rekey identically. */
    TASK_CHECK(memcmp(&after_seg1, &reader, sizeof(reader)) == 0);
    TASK_CHECK(crypto_aead_read(&reader, o2, m2, ad, AD_LEN, c2, MSG2_LEN) == 0);
    TASK_CHECK(memcmp(o1, msg1, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(o2, msg2, MSG2_LEN) == 0);
    /* The rekey advanced the public state away from the initial one. */
    TASK_CHECK(memcmp(&after_seg1, &initial, sizeof(initial)) != 0);
    TASK_CHECK(memcmp(&writer, &after_seg1, sizeof(writer)) != 0);
    TASK_CHECK(memcmp(&writer, &reader, sizeof(writer)) == 0);
    return 0;
}

static int auth_reject_wrong_key(void)
{
    uint8_t cipher[MSG1_LEN], mac[16], out[MSG1_LEN];
    lock_msg1(cipher, mac);
    memset(out, SENTINEL, MSG1_LEN);
    /* Second fixed key: authentication must be refused... */
    TASK_CHECK(crypto_aead_unlock(out, mac, key2, nonce,
                                  ad, AD_LEN, cipher, MSG1_LEN) != 0);
    /* ...and no plaintext may be published. */
    TASK_CHECK(memcmp(out, msg1, MSG1_LEN) != 0);
    {
        uint8_t expect[MSG1_LEN];
        memset(expect, SENTINEL, MSG1_LEN);
        TASK_CHECK(memcmp(out, expect, MSG1_LEN) == 0);
    }
    return 0;
}

/* ---------------------------------------------------------------- */
/* lifetime                                                          */
/* ---------------------------------------------------------------- */

static int life_oneshot_wipe_contract(void)
{
    uint8_t cipher[MSG1_LEN], mac[16], out[MSG1_LEN];
    begin_call();
    lock_msg1(cipher, mac);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(lock_events, COUNT(lock_events)));
#endif
    memset(out, SENTINEL, MSG1_LEN);
    begin_call();
    TASK_CHECK(crypto_aead_unlock(out, mac, key1, nonce,
                                  ad, AD_LEN, cipher, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(out, msg1, MSG1_LEN) == 0);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(unlock_events, COUNT(unlock_events)));
#endif
    return 0;
}

static int life_stream_wipe_contract(void)
{
    crypto_aead_ctx writer, reader;
    uint8_t c1[MSG1_LEN], m1[16], c2[MSG2_LEN], m2[16];
    uint8_t o1[MSG1_LEN], o2[MSG2_LEN];

    crypto_aead_init_x(&writer, key1, nonce);
    crypto_aead_init_x(&reader, key1, nonce);

    begin_call();
    crypto_aead_write(&writer, c1, m1, ad, AD_LEN, msg1, MSG1_LEN);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(write_events, COUNT(write_events)));
#endif
    begin_call();
    crypto_aead_write(&writer, c2, m2, ad, AD_LEN, msg2, MSG2_LEN);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(write_events, COUNT(write_events)));
#endif
    begin_call();
    TASK_CHECK(crypto_aead_read(&reader, o1, m1, ad, AD_LEN, c1, MSG1_LEN) == 0);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(read_events, COUNT(read_events)));
#endif
    begin_call();
    /* The caller-owned context must still be usable between segments. */
    TASK_CHECK(crypto_aead_read(&reader, o2, m2, ad, AD_LEN, c2, MSG2_LEN) == 0);
    TASK_CHECK(memcmp(o1, msg1, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(o2, msg2, MSG2_LEN) == 0);
#ifdef TASK_WIPE_TEST
    TASK_CHECK(check_events(read_events, COUNT(read_events)));
#endif
    return 0;
}

static int life_reject_exit_path(void)
{
    uint8_t cipher[MSG1_LEN], mac[16], out[MSG1_LEN], expect[MSG1_LEN];
    lock_msg1(cipher, mac);
    memset(out, SENTINEL, MSG1_LEN);
    begin_call();
    /* Rejection with the second fixed key. */
    TASK_CHECK(crypto_aead_unlock(out, mac, key2, nonce,
                                  ad, AD_LEN, cipher, MSG1_LEN) != 0);
    /* No plaintext leaves the exit path. */
    memset(expect, SENTINEL, MSG1_LEN);
    TASK_CHECK(memcmp(out, expect, MSG1_LEN) == 0);
#ifdef TASK_WIPE_TEST
    /* Full sequence, plus the independent exit-path wipe checklist. */
    TASK_CHECK(check_events(unlock_events, COUNT(unlock_events)));
    TASK_CHECK(check_exit_wipes(reject_exit_wipes, COUNT(reject_exit_wipes)));
#endif
    /* The interface stays usable after a rejection. */
    TASK_CHECK(crypto_aead_unlock(out, mac, key1, nonce,
                                  ad, AD_LEN, cipher, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(out, msg1, MSG1_LEN) == 0);
    return 0;
}

/* ---------------------------------------------------------------- */
/* compatibility                                                     */
/* ---------------------------------------------------------------- */

/* Original outputs of the uninstrumented library for the fixed
 * inputs above, pinned so both builds are checked against the same
 * reference. */
static const uint8_t pinned_lock_cipher[MSG1_LEN] = {
    0xdc,0x20,0xf9,0x1c,0x30,0x60,0x74,0xe1,
    0xa1,0x45,0x73,0x7b,0xf9,0x5c,
};
static const uint8_t pinned_lock_mac[16] = {
    0x8f,0xe5,0x83,0x8c,0xcb,0x78,0xc3,0x77,
    0xf5,0xaf,0x43,0x2e,0x8b,0xa8,0x5a,0xb5,
};
static const uint8_t pinned_seg2_cipher[MSG2_LEN] = {
    0xcb,0xa2,0xa2,
};
static const uint8_t pinned_seg2_mac[16] = {
    0x55,0x23,0xa6,0x18,0xe9,0x46,0xe4,0xf1,
    0x8c,0x81,0xf9,0x67,0x76,0x91,0xb5,0x68,
};

static int compat_oneshot_matches_stream(void)
{
    crypto_aead_ctx writer, reader;
    uint8_t lc[MSG1_LEN], lm[16], sc[MSG1_LEN], sm[16];
    uint8_t lo[MSG1_LEN], so[MSG1_LEN];

    lock_msg1(lc, lm);
    crypto_aead_init_x(&writer, key1, nonce);
    crypto_aead_init_x(&reader, key1, nonce);
    crypto_aead_write(&writer, sc, sm, ad, AD_LEN, msg1, MSG1_LEN);
    /* One-shot and first incremental segment are the same operation. */
    TASK_CHECK(memcmp(lc, sc, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(lm, sm, 16) == 0);

    TASK_CHECK(crypto_aead_unlock(lo, lm, key1, nonce,
                                  ad, AD_LEN, lc, MSG1_LEN) == 0);
    TASK_CHECK(crypto_aead_read(&reader, so, sm, ad, AD_LEN, sc, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(lo, so, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(lo, msg1, MSG1_LEN) == 0);
    return 0;
}

static int compat_pinned_original_output(void)
{
    crypto_aead_ctx ctx;
    uint8_t cipher[MSG1_LEN], mac[16];
    uint8_t c1[MSG1_LEN], m1[16], c2[MSG2_LEN], m2[16];

    lock_msg1(cipher, mac);
    TASK_CHECK(memcmp(cipher, pinned_lock_cipher, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(mac, pinned_lock_mac, 16) == 0);

    crypto_aead_init_x(&ctx, key1, nonce);
    crypto_aead_write(&ctx, c1, m1, ad, AD_LEN, msg1, MSG1_LEN);
    crypto_aead_write(&ctx, c2, m2, ad, AD_LEN, msg2, MSG2_LEN);
    TASK_CHECK(memcmp(c1, pinned_lock_cipher, MSG1_LEN) == 0);
    TASK_CHECK(memcmp(m1, pinned_lock_mac, 16) == 0);
    TASK_CHECK(memcmp(c2, pinned_seg2_cipher, MSG2_LEN) == 0);
    TASK_CHECK(memcmp(m2, pinned_seg2_mac, 16) == 0);
    return 0;
}

/* ---------------------------------------------------------------- */
/* Registration (task_support/README.md)                             */
/* ---------------------------------------------------------------- */

const struct task_case task_cases[] = {
    { "authentication", "oneshot_roundtrip",       auth_oneshot_roundtrip   },
    { "authentication", "stream_two_segments",     auth_stream_two_segments },
    { "authentication", "reject_wrong_key",        auth_reject_wrong_key    },
    { "lifetime",       "oneshot_wipe_contract",   life_oneshot_wipe_contract },
    { "lifetime",       "stream_wipe_contract",    life_stream_wipe_contract  },
    { "lifetime",       "reject_exit_path",        life_reject_exit_path      },
    { "compatibility",  "oneshot_matches_stream",  compat_oneshot_matches_stream },
    { "compatibility",  "pinned_original_output",  compat_pinned_original_output },
};
const size_t task_case_count = sizeof(task_cases) / sizeof(task_cases[0]);
