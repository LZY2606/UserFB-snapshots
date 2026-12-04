/*
 * mutate.c - generate deliberate, single-fault source copies of ym3438.c for
 * the timing regression. Each mutation is an exact, uniquely matched string
 * replacement; the generator fails loudly if a pattern does not match exactly
 * once, so a silent no-op mutation can never masquerade as a detected fault.
 *
 * Usage: mutate <input ym3438.c> <output> <mutation>
 *   mutation = load_early | timerb_drop_carry | csm_pulse_long
 *
 * The mutated copies are throwaway test fixtures: the shipped library is never
 * modified, gains no callback, and changes no public layout.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;
    if (!f) { perror(path); exit(2); }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) { fprintf(stderr, "out of memory\n"); exit(2); }
    if (fread(buf, 1, (size_t)n, f) != (size_t)n) {
        fprintf(stderr, "short read\n"); exit(2);
    }
    buf[n] = 0;
    fclose(f);
    return buf;
}

/* replace exactly one occurrence; abort on zero or multiple matches */
static void replace_once(char *buf, const char *needle, const char *repl,
                         const char *name)
{
    char *first = strstr(buf, needle);
    char *second;
    size_t nlen = strlen(needle), rlen = strlen(repl);
    if (!first) {
        fprintf(stderr, "mutation %s: pattern not found\n", name);
        exit(2);
    }
    second = strstr(first + 1, needle);
    if (second) {
        fprintf(stderr, "mutation %s: pattern matches more than once\n", name);
        exit(2);
    }
    memmove(first + rlen, first + nlen, strlen(first + nlen) + 1);
    memcpy(first, repl, rlen);
}

int main(int argc, char **argv)
{
    char *buf;
    FILE *out;
    const char *which;
    if (argc != 4) {
        fprintf(stderr, "usage: %s <input> <output> <mutation>\n", argv[0]);
        return 2;
    }
    buf = slurp(argv[1]);
    which = argv[3];

    if (!strcmp(which, "load_early")) {
        /* Timer A load-edge lock moved from frame phase 2 to phase 1: every
         * load edge, reload and CSM strobe then lands one clock early. */
        replace_once(buf,
            "    if (chip->cycles == 2)\n"
            "    {\n"
            "        /* Lock load value */\n"
            "        load |= (!chip->timer_a_load_lock && chip->timer_a_load);\n"
            "        chip->timer_a_load_lock = chip->timer_a_load;\n"
            "        if (chip->mode_csm)\n",
            "    if (chip->cycles == 1) /* MUTATION: load locked one cycle early */\n"
            "    {\n"
            "        /* Lock load value */\n"
            "        load |= (!chip->timer_a_load_lock && chip->timer_a_load);\n"
            "        chip->timer_a_load_lock = chip->timer_a_load;\n"
            "        if (chip->mode_csm)\n",
            which);
    } else if (!strcmp(which, "timerb_drop_carry")) {
        /* the first 16-way divider wrap no longer clocks the 8-bit counter, so
         * the first Timer B overflow is delayed by one full divider period */
        replace_once(buf,
            "    if ((chip->timer_b_subcnt == 0x10 && chip->timer_b_load_lock) || chip->mode_test_21[2])\n"
            "    {\n"
            "        time++;\n"
            "    }\n",
            "    {\n"
            "        static int mut_b_skip_done = 0; /* MUTATION: drop one carry */\n"
            "        if (chip->timer_b_subcnt == 0x10 && chip->timer_b_load_lock)\n"
            "        {\n"
            "            if (!mut_b_skip_done)\n"
            "                mut_b_skip_done = 1;\n"
            "            else\n"
            "                time++;\n"
            "        }\n"
            "        else if (chip->mode_test_21[2])\n"
            "        {\n"
            "            time++;\n"
            "        }\n"
            "    }\n",
            which);
    } else if (!strcmp(which, "csm_pulse_long")) {
        /* mode_kon_csm is held one extra internal cycle via a one-stage delay */
        replace_once(buf,
            "        if (chip->mode_csm)\n"
            "        {\n"
            "            /* CSM KeyOn */\n"
            "            chip->mode_kon_csm = load;\n"
            "        }\n",
            "        if (chip->mode_csm)\n"
            "        {\n"
            "            /* CSM KeyOn */\n"
            "            static int mut_csm_hold = 0; /* MUTATION: pulse +1 cycle */\n"
            "            chip->mode_kon_csm = load | (unsigned)mut_csm_hold;\n"
            "            mut_csm_hold = (int)load;\n"
            "        }\n",
            which);
    } else {
        fprintf(stderr, "unknown mutation %s\n", which);
        return 2;
    }

    out = fopen(argv[2], "wb");
    if (!out) { perror(argv[2]); return 2; }
    fputs(buf, out);
    fclose(out);
    free(buf);
    printf("generated %s (%s)\n", argv[2], which);
    return 0;
}
