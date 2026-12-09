/*
 * Offline replay of the ptpd2 slave servo path.
 *
 * Drives the real updateOffset / updateDelay / checkOffset / updateClock
 * code from src/dep/servo.c against a simulated slave oscillator, a perfect
 * grandmaster and a symmetric network with queueing jitter. Clock
 * adjustment calls are captured instead of touching the kernel, so this
 * builds and runs on any POSIX host.
 *
 * Usage: ptp_replay [-v] SCENARIO_FILE
 *
 * Each non-comment line of the scenario file is a list of key=value
 * pairs (see parse_scenario() for keys and defaults).
 */

#include "../src/ptpd.h"

/* ------------------------------------------------------------------ */
/* simulated world                                                     */
/* ------------------------------------------------------------------ */

static long double sim_now_ns;     /* true (grandmaster) time */
static long double slave_off_ns;   /* slave clock - true time */
static double      slave_adj_ppb;  /* last frequency adjustment */
static double      osc_ppb;        /* free-running oscillator error */
static unsigned long adj_calls;

/* ---- stubs for the parts of ptpd that touch the OS ---------------- */

Boolean adjFreq(double adj) { slave_adj_ppb = adj; adj_calls++; return TRUE; }

static void ns_to_ti(long double ns, TimeInternal *t)
{
	long double s = floorl(ns / 1e9L);
	t->seconds = (Integer32)s;
	t->nanoseconds = (Integer32)(ns - s * 1e9L);
}

void getTime(TimeInternal *t) { ns_to_ti(sim_now_ns + slave_off_ns, t); }
void getTimeMonotonic(TimeInternal *t) { ns_to_ti(sim_now_ns, t); }
void setTime(TimeInternal *t)
{
	long double want = t->seconds * 1e9L + t->nanoseconds;
	slave_off_ns = want - sim_now_ns;
}
void logMessage(int priority, const char *format, ...) { (void)priority; (void)format; }
void logStatistics(PtpClock *p) { (void)p; }
void msgDump(PtpClock *p) { (void)p; }
void timerStart(IntervalTimer *t, double i) { (void)t; (void)i; }
void timerStop(IntervalTimer *t) { (void)t; }
void toState(UInteger8 s, const RunTimeOpts *r, PtpClock *p) { (void)s; (void)r; (void)p; }
void setAlarmCondition(AlarmEntry *a, Boolean c, PtpClock *p) { (void)a; (void)c; (void)p; }
void restoreDrift(PtpClock *p, const RunTimeOpts *r, Boolean q) { (void)p; (void)r; (void)q; }
void saveDrift(PtpClock *p, const RunTimeOpts *r, Boolean q) { (void)p; (void)r; (void)q; }

/* ------------------------------------------------------------------ */
/* deterministic RNG (xorshift64*)                                     */
/* ------------------------------------------------------------------ */

static uint64_t rng_state;
static double urand(void)
{
	rng_state ^= rng_state >> 12;
	rng_state ^= rng_state << 25;
	rng_state ^= rng_state >> 27;
	return ((rng_state * 2685821657736338717ULL) >> 11) * (1.0 / 9007199254740992.0);
}
static double erand(double mean) { double u = urand(); if (u < 1e-300) u = 1e-300; return -mean * log(u); }
static double nrand(void)
{
	double u1 = urand(), u2 = urand();
	if (u1 < 1e-300) u1 = 1e-300;
	return sqrt(-2.0 * log(u1)) * cos(2.0 * M_PI * u2);
}

/* ------------------------------------------------------------------ */
/* scenario                                                            */
/* ------------------------------------------------------------------ */

typedef struct {
	char   name[64];
	double duration;      /* s */
	int    log_sync;      /* log2 sync interval */
	int    log_sync2;     /* sync interval after switch_at */
	double switch_at;     /* s, 0 = never */
	int    log_delay;     /* log2 delay request interval */
	double osc;           /* ppb, free-running oscillator error */
	double wander;        /* ppb/sqrt(h) random walk of oscillator */
	double owd;           /* ns, base one-way delay (both directions) */
	double jitter;        /* ns, mean of exponential queueing delay */
	double quantum;       /* ns, timestamp granularity */
	int    s;             /* delay filter stiffness */
	double kp, ki;
	double init_drift;    /* ppb, drift restored at startup */
	double init_offset;   /* ns, slave offset at startup */
	double conv;          /* ns, convergence band */
	uint64_t seed;
} Scenario;

static void defaults(Scenario *sc)
{
	memset(sc, 0, sizeof(*sc));
	strcpy(sc->name, "unnamed");
	sc->duration = 7200; sc->log_sync = 0; sc->log_sync2 = 0; sc->switch_at = 0;
	sc->log_delay = 0; sc->osc = 12000; sc->wander = 0; sc->owd = 20000;
	sc->jitter = 200; sc->quantum = 8; sc->s = DEFAULT_DELAY_S;
	sc->kp = 0.1; sc->ki = 0.001; sc->init_drift = 0; sc->init_offset = 0;
	sc->conv = 100; sc->seed = 1;
}

static int parse_scenario(char *line, Scenario *sc)
{
	char *tok, *save = NULL;
	defaults(sc);
	for (tok = strtok_r(line, " \t\r\n", &save); tok; tok = strtok_r(NULL, " \t\r\n", &save)) {
		char *eq = strchr(tok, '=');
		if (!eq) return -1;
		*eq = 0;
		const char *k = tok, *v = eq + 1;
		if (!strcmp(k, "name")) snprintf(sc->name, sizeof(sc->name), "%s", v);
		else if (!strcmp(k, "duration")) sc->duration = atof(v);
		else if (!strcmp(k, "log_sync")) sc->log_sync = sc->log_sync2 = atoi(v);
		else if (!strcmp(k, "log_sync2")) sc->log_sync2 = atoi(v);
		else if (!strcmp(k, "switch_at")) sc->switch_at = atof(v);
		else if (!strcmp(k, "log_delay")) sc->log_delay = atoi(v);
		else if (!strcmp(k, "osc")) sc->osc = atof(v);
		else if (!strcmp(k, "wander")) sc->wander = atof(v);
		else if (!strcmp(k, "owd")) sc->owd = atof(v);
		else if (!strcmp(k, "jitter")) sc->jitter = atof(v);
		else if (!strcmp(k, "quantum")) sc->quantum = atof(v);
		else if (!strcmp(k, "s")) sc->s = atoi(v);
		else if (!strcmp(k, "kp")) sc->kp = atof(v);
		else if (!strcmp(k, "ki")) sc->ki = atof(v);
		else if (!strcmp(k, "init_drift")) sc->init_drift = atof(v);
		else if (!strcmp(k, "init_offset")) sc->init_offset = atof(v);
		else if (!strcmp(k, "conv")) sc->conv = atof(v);
		else if (!strcmp(k, "seed")) sc->seed = strtoull(v, NULL, 10);
		else return -1;
	}
	return 0;
}

/* ------------------------------------------------------------------ */
/* simulation                                                          */
/* ------------------------------------------------------------------ */

static long double quant(long double ns, double q)
{
	if (q <= 0) return ns;
	return floorl(ns / q) * q;
}

/* advance true time, integrating the slave clock offset */
static void advance_to(long double t)
{
	long double dt = t - sim_now_ns;
	if (dt <= 0) return;
	slave_off_ns += (long double)(osc_ppb + slave_adj_ppb) * dt / 1e9L;
	sim_now_ns = t;
}

typedef struct {
	unsigned long syncs;
	unsigned long last_out;   /* index of last sync outside the band */
	double last_out_t;
	/* steady-state window (second half) */
	double ema;
	unsigned long n_ss;
	double sum_x, sum_x2;
	double sum_ferr;
	double max_abs_ss;
} Result;

static void run_scenario(const Scenario *sc, int verbose, Result *r)
{
	RunTimeOpts *rt = calloc(1, sizeof(RunTimeOpts));
	PtpClock *pc = calloc(1, sizeof(PtpClock));
	TimeInternal cf = {0, 0};
	long double t_sync, t_dreq, t_end;
	double wander_step;

	memset(r, 0, sizeof(*r));
	r->ema = sc->init_offset;
	rng_state = sc->seed * 0x9E3779B97F4A7C15ULL + 0x1234567ULL;
	if (!rng_state) rng_state = 1;

	rt->servoKP = sc->kp;
	rt->servoKI = sc->ki;
	rt->servoMaxPpb = ADJ_FREQ_MAX; /* ppm * 1000 after config parsing */
	rt->servoDtMethod = DT_CONSTANT;
	rt->servoMaxdT = 5.0;
	rt->s = sc->s;

	pc->portDS.delayMechanism = E2E;
	pc->portDS.logSyncInterval = sc->log_sync;
	pc->clockControl.granted = TRUE;
	pc->pastStartup = TRUE;
	setupPIservo(&pc->servo, rt);
	resetPIservo(&pc->servo);
	initClock(rt, pc);
	pc->servo.observedDrift = sc->init_drift;
	adjFreq(-pc->servo.observedDrift);

	sim_now_ns = 1000.0L * 1e9L;
	slave_off_ns = sc->init_offset;
	osc_ppb = sc->osc;
	adj_calls = 0;
	slave_adj_ppb = -pc->servo.observedDrift;

	t_sync = sim_now_ns + 0.37e9L;
	t_dreq = sim_now_ns + 0.61e9L;
	t_end = sim_now_ns + sc->duration * 1e9L;
	wander_step = sc->wander / sqrt(3600.0);

	while (1) {
		int log_sync = (sc->switch_at > 0 && t_sync - 1000.0L * 1e9L >= sc->switch_at * 1e9L)
			? sc->log_sync2 : sc->log_sync;
		long double sync_iv = ldexpl(1e9L, log_sync);
		long double dreq_iv = ldexpl(1e9L, sc->log_delay);
		long double next = t_sync < t_dreq ? t_sync : t_dreq;
		if (next > t_end) break;

		if (t_sync <= t_dreq) {
			/* Sync (two-step: precise origin timestamp from Follow_Up) */
			TimeInternal send, recv;
			long double depart = t_sync + urand() * sc->quantum;
			long double origin = quant(depart, sc->quantum);
			long double arrive = depart + sc->owd + erand(sc->jitter);
			long double x_true, elapsed;
			advance_to(arrive);
			ns_to_ti(origin, &send);
			ns_to_ti(quant(arrive + slave_off_ns, sc->quantum), &recv);
			pc->portDS.logSyncInterval = log_sync;
			updateOffset(&send, &recv, &pc->ofm_filt, rt, pc, &cf);
			checkOffset(rt, pc);
			if (pc->clockControl.updateOK)
				updateClock(rt, pc);

			x_true = slave_off_ns;
			elapsed = (sim_now_ns - 1000.0L * 1e9L) / 1e9L;
			r->syncs++;
			{
				/* 10 s exponential average of the true offset */
				double a = (double)(sync_iv / 1e9L) / 10.0;
				if (a > 1.0) a = 1.0;
				r->ema += a * ((double)x_true - r->ema);
			}
			if (fabs(r->ema) > sc->conv) {
				r->last_out = r->syncs;
				r->last_out_t = (double)elapsed;
			}
			if (elapsed >= sc->duration / 2) {
				double x = (double)x_true;
				r->n_ss++;
				r->sum_x += x;
				r->sum_x2 += x * x;
				r->sum_ferr += (double)pc->servo.observedDrift - osc_ppb;
				if (fabs(x) > r->max_abs_ss) r->max_abs_ss = fabs(x);
			}
			if (verbose > 1)
				printf("%s t=%.3f ofm=%d mpd=%d true=%.1f drift=%.3f osc=%.3f\n", sc->name,
				    (double)elapsed, pc->currentDS.offsetFromMaster.nanoseconds,
				    pc->currentDS.meanPathDelay.nanoseconds, (double)x_true,
				    (double)pc->servo.observedDrift, osc_ppb);
			if (wander_step > 0)
				osc_ppb += wander_step * sqrt(sync_iv / 1e9L) * nrand();
			t_sync += sync_iv;
		} else {
			/* Delay_Req / Delay_Resp */
			long double sent_local, arrive;
			advance_to(t_dreq);
			sent_local = quant(t_dreq + slave_off_ns, sc->quantum);
			arrive = t_dreq + sc->owd + erand(sc->jitter);
			ns_to_ti(sent_local, &pc->delay_req_send_time);
			ns_to_ti(quant(arrive, sc->quantum), &pc->delay_req_receive_time);
			updateDelay(&pc->mpd_filt, rt, pc, &cf);
			t_dreq += dreq_iv * (0.75 + 0.5 * urand());
		}
	}
	free(rt);
	free(pc);
}

int main(int argc, char **argv)
{
	int verbose = 0, argi = 1;
	FILE *f;
	char line[1024];
	if (argc > 1 && !strcmp(argv[1], "-v")) { verbose = 1; argi++; }
	if (argc > 2 && !strcmp(argv[1], "-vv")) { verbose = 2; argi++; }
	if (argi >= argc) {
		fprintf(stderr, "usage: %s [-v|-vv] SCENARIO_FILE\n", argv[0]);
		return 2;
	}
	f = fopen(argv[argi], "r");
	if (!f) { perror(argv[argi]); return 2; }
	printf("%-22s %8s %10s %10s %10s %10s %12s\n", "scenario", "syncs", "settle", "settle_s",
	    "mean_ns", "std_ns", "drift_err");
	while (fgets(line, sizeof(line), f)) {
		Scenario sc;
		Result r;
		char *p = line;
		while (*p == ' ' || *p == '\t') p++;
		if (*p == '#' || *p == '\n' || *p == 0) continue;
		if (parse_scenario(p, &sc)) { fprintf(stderr, "bad scenario line\n"); return 2; }
		run_scenario(&sc, verbose, &r);
		{
			double n = r.n_ss ? (double)r.n_ss : 1.0;
			double mean = r.sum_x / n;
			double var = r.sum_x2 / n - mean * mean;
			printf("%-22s %8lu %10lu %10.1f %10.2f %10.2f %12.4f\n", sc.name, r.syncs,
			    r.last_out, r.last_out_t, mean, var > 0 ? sqrt(var) : 0.0, r.sum_ferr / n);
		}
	}
	fclose(f);
	return 0;
}
