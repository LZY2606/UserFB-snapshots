/*
 ** Read-only observation hooks for the transient regression.
 **
 ** Production translation units only see these declarations when the build
 ** defines TASK_TRANSIENT_TEST (task_support/build.sh does this for the
 ** target build only).  In a normal build every macro below expands to a
 ** no-op statement, so the encoder output, control flow and memory use are
 ** unchanged and no extra state is allocated or initialised.
 **
 ** The hooks only copy state into the test recorder (implemented in
 ** tests/transient_model.c).  They never branch on, clamp, or otherwise
 ** influence encoder state.  Because the recorder lives in the test binary,
 ** a normal build has no undefined reference.
 */
#ifndef TASK_TRANSIENT_OBSERVE_H
#define TASK_TRANSIENT_OBSERVE_H

#ifdef TASK_TRANSIENT_TEST

/* Called once at the top of psyMain(); advances the observation frame
   counter.  Record boundaries are documented in TRANSIENT_TESTS.md. */
void task_obs_frame_begin(void);

/* Channel/window context for the following detector and PreEchoControl
   calls.  windowSequence may be -1 when not yet known (BlockSwitching). */
void task_obs_context(int ch, int windowSequence);

/* Snapshot of BLOCK_SWITCHING_CONTROL after BlockSwitching. */
void task_obs_detector(const void *control, int channels);

/* Snapshot of both controls after SyncBlockSwitching. */
void task_obs_detector_sync(const void *left, const void *right, int channels);

/* Snapshot before (enter) and after (leave) a PreEchoControl call.  ch and
   windowSequence come from task_obs_context(); minRemainingFactor is the
   value from the active PSY configuration. */
void task_obs_preecho_enter(const void *thresholds, const void *history,
                            int numPb, int mdctScale, int mdctScalenm1,
                            int minRemainingFactor);
void task_obs_preecho_leave(const void *thresholds, const void *history,
                            int numPb, int mdctScale, int mdctScalenm1,
                            int minRemainingFactor);

/* Snapshot around the two history clears in psy_main.c:
   stage 2 = immediately after the START_WINDOW clear,
   stage 3 = immediately before the STOP_WINDOW clear. */
void task_obs_preecho_clear(int stage, const void *thresholds,
                            const void *history, int numPb,
                            int mdctScale, int mdctScalenm1);

#define TASK_TRANSIENT_FRAME_BEGIN()          task_obs_frame_begin()
#define TASK_TRANSIENT_CONTEXT(ch, ws)        task_obs_context((ch), (ws))
#define TASK_TRANSIENT_DETECTOR(c, nch)       \
    task_obs_detector((const void *)(c), (nch))
#define TASK_TRANSIENT_DETECTOR_SYNC(l, r, nch) \
    task_obs_detector_sync((const void *)(l), (const void *)(r), (nch))
#define TASK_TRANSIENT_PREECHO_ENTER(thr, hist, n, sc, scn, mrf) \
    task_obs_preecho_enter((const void *)(thr), (const void *)(hist), \
                           (n), (sc), (scn), (mrf))
#define TASK_TRANSIENT_PREECHO_LEAVE(thr, hist, n, sc, scn, mrf) \
    task_obs_preecho_leave((const void *)(thr), (const void *)(hist), \
                           (n), (sc), (scn), (mrf))
#define TASK_TRANSIENT_PREECHO_CLEAR(stage, thr, hist, n, sc, scn) \
    task_obs_preecho_clear((stage), (const void *)(thr), \
                           (const void *)(hist), (n), (sc), (scn))

#else /* !TASK_TRANSIENT_TEST */

#define TASK_TRANSIENT_FRAME_BEGIN()          ((void)0)
#define TASK_TRANSIENT_CONTEXT(ch, ws)        ((void)0)
#define TASK_TRANSIENT_DETECTOR(c, nch)       ((void)0)
#define TASK_TRANSIENT_DETECTOR_SYNC(l, r, nch) ((void)0)
#define TASK_TRANSIENT_PREECHO_ENTER(thr, hist, n, sc, scn, mrf) ((void)0)
#define TASK_TRANSIENT_PREECHO_LEAVE(thr, hist, n, sc, scn, mrf) ((void)0)
#define TASK_TRANSIENT_PREECHO_CLEAR(stage, thr, hist, n, sc, scn) ((void)0)

#endif

#endif /* TASK_TRANSIENT_OBSERVE_H */
