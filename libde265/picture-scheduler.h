/*
 * H.265 video codec.
 * Copyright (c) 2013-2026 struktur AG, Dirk Farin <farin@struktur.de>
 *
 * This file is part of libde265.
 *
 * libde265 is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Lesser General Public License as
 * published by the Free Software Foundation, either version 3 of
 * the License, or (at your option) any later version.
 *
 * libde265 is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public License
 * along with libde265.  If not, see <http://www.gnu.org/licenses/>.
 */

#ifndef LIBDE265_PICTURE_SCHEDULER_H
#define LIBDE265_PICTURE_SCHEDULER_H

/*
 * Picture-level parallel scheduler (mode 2 of
 * de265_set_picture_parallelism()).
 *
 * The scheduler keeps the parse-order pipeline of decoder_context intact:
 * NAL headers, POC, RPS and reference lists are parsed on the owner thread
 * exactly as in the original path.  Each parsed picture becomes a
 * PictureJob.  A job is dispatched to the existing decoder thread pool only
 * when all pictures it references have completed reconstruction, deblocking
 * and SAO.  At most DE265_PICTURE_PARALLEL_MAX jobs are computing at the same
 * time.  Jobs finish out of order on worker threads, but the owner thread
 * retires them strictly in decode order and feeds the unchanged DPB reorder /
 * output queue.
 *
 * The test observation hooks at the bottom of this header are compiled into
 * the production library but stay inert unless a test arms a barrier.  They
 * let tests pin the scheduling order with bounded condition-variable
 * handshakes instead of sleeping or measuring wall time.
 */

#include "libde265/de265.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

class decoder_context;
class image_unit;
struct de265_image;

constexpr int DE265_PICTURE_PARALLEL_MAX = 2;

/* Upper bound on the number of parsed-but-not-yet-retired picture jobs.
   Together with DE265_PICTURE_PARALLEL_MAX and the DPB capacity this bounds
   the amount of buffered pictures/task state; the scheduler never accumulates
   a whole decoded stream. */
constexpr int DE265_PICTURE_JOB_WINDOW = 8;


/* Stage observation points.  The numeric values are part of the test ABI of
   this internal header. */
enum PictureParallelStage {
  PP_EV_DISPATCH            = 0, // job submitted to the worker pool (owner thread)
  PP_EV_COMPUTE_BEGIN       = 1, // picture task entered its pipeline (worker)
  PP_EV_BEFORE_POSTFILTER   = 2, // slice reconstruction done, deblock/SAO ahead (worker)
  PP_EV_AFTER_POSTFILTER    = 3, // deblock/SAO finished (worker)
  PP_EV_COMPUTE_END         = 4, // pipeline finished, job about to be marked done (worker)
  PP_EV_RETIRE              = 5, // picture handed to the DPB output logic, in order (owner)
  PP_EV_DEPENDENCY_WAIT     = 6  // pump skipped a job because a reference is not complete (owner)
};

constexpr int PP_EVENT_COUNT = 7;


struct PictureJob {
  uint64_t seq = 0;          // decode-order sequence, starting at 0 per stream
  int poc = -1;              // PicOrderCntVal of the picture
  image_unit* imgunit = nullptr; // owned by decoder_context::image_units until retirement
  de265_image* img = nullptr;    // DPB-owned image of this picture

  enum State { Parsing,       // all slice NALs of the picture may still arrive
               Waiting,       // parsing complete, waiting for references
               Active,        // compute task is running on the thread pool
               Computed } state = Parsing;

  bool parse_complete = false;
  bool dependency_wait_logged = false;

  // Images (including this job's own image) that must not be recycled or have
  // their reference state changed while this job is alive.  Owned pointers
  // into decoder_context::dpb; the DPB objects outlive the job because the
  // scheduler retires jobs in order and reset/free quiesce first.
  std::vector<de265_image*> held;

  // Picture IDs listed in the slice headers' RemoveReferencesList.  Their
  // PicState transition to UnusedForReference is deferred until no live job
  // references the image (see flush_pending_removals()).
  std::vector<uint32_t> remove_ids;

  std::atomic<bool> done{false};
  std::mutex done_mtx;
  std::condition_variable done_cv;

  de265_error error = DE265_OK;
};


class PictureScheduler {
public:
  explicit PictureScheduler(decoder_context* ctx);
  ~PictureScheduler();

  /* True when picture-parallel scheduling is configured (value 2) and worker
     threads are available.  With zero workers the caller keeps the original
     sequential path. */
  bool active() const;

  /* Called from decoder_context::decode() on the owner thread when active().
     Drives NAL parsing, job dispatch, completion reaping and ordered
     retirement.  Returns the de265_error that de265_decode() should return. */
  de265_error decode_pump(int* more);

  /* Adopt an image_unit that was just created/extended by read_slice_NAL(). */
  void note_image_unit(image_unit* iu);

  /* Stop all picture tasks, drop all jobs and pending removal state.  The
     decoder configuration (picture_parallelism) is kept.  Called from
     decoder_context::reset() and de265_free_decoder(). */
  void reset_for_new_stream();

  /* Whether de265_set_picture_parallelism() may change the value right now:
     no pending input bytes/NALs and no scheduler jobs/in-flight work. */
  bool configuration_allowed() const;

  /* Entry point of the pool task for one picture (runs on a worker thread). */
  void run_job_pipeline(PictureJob* job);

  // --- test/introspection helpers (safe to call from the owner thread) ---
  size_t debug_job_count() const;
  int    debug_active_count() const;
  int    debug_job_state(uint64_t seq) const; // -1 if unknown
  size_t debug_pending_removal_count() const;

private:
  decoder_context* ctx;

  // Only the owner thread mutates this deque and the job state machine.
  // Worker threads only touch the job's atomic done flag / done_cv and the
  // image data of their own job plus reference images held for them.
  std::deque<std::unique_ptr<PictureJob>> jobs;
  uint64_t next_seq = 0;
  std::atomic<int> active_count{0};
  bool resetting = false;

  std::vector<uint32_t> pending_removal_ids;

  void pump();
  void reconcile_jobs();
  void update_parse_completeness();
  void sync_job_references(PictureJob& job);
  void reap_completed();
  void retire_completed();
  void dispatch_ready();
  bool references_complete(const PictureJob& job) const;
  void flush_pending_removals();
  void wait_for_active_jobs();
  void run_one_picture(PictureJob& job);
};


/* -----------------------------------------------------------------------
 * Test observation hooks.  The state is a process-wide singleton so that the
 * test binary and the linked production object share it.  Everything is
 * inert (one atomic load / a function call that returns immediately) unless a
 * test arms a barrier.
 * ----------------------------------------------------------------------- */

struct PictureParallelEventRecord {
  int stage;
  uint64_t seq;
  int poc;
  std::thread::id thread_id;
};

struct PictureParallelTestState {
  std::mutex mtx;
  std::condition_variable cv;

  bool barrier_armed = false;
  int  barrier_stage = -1;
  int  barrier_seq = -1;       // decode-order seq to match, -1 = any
  int  barrier_poc = -1;
  int  barrier_timeout_ms = 10000;
  bool barrier_release = false;
  bool barrier_timed_out = false;
  long barrier_arrivals = 0;
  int  last_barrier_stage = -1;
  uint64_t last_barrier_seq = 0;

  std::atomic<long> event_count[PP_EVENT_COUNT]{};
  std::vector<PictureParallelEventRecord> events_log;
  std::vector<uint64_t> retire_order;
  std::vector<uint64_t> dependency_wait_seqs;

  std::atomic<long> reuse_held_violations{0};
  std::atomic<long> deferred_removal_flushes{0};
  std::atomic<long> pending_removals_peak{0};
};

PictureParallelTestState& pp_test_state();
void pp_test_reset();

/* Production call sites. */
void pp_hook_event(int stage, uint64_t seq, int poc);
void pp_hook_barrier(int stage, uint64_t seq, int poc);
void pp_hook_generation_reset();

/* Test-side control API. */
namespace pp_test {
  void reset();
  void arm_barrier(int stage, int seq, int timeout_ms = 10000, int poc = -1);
  void disarm_barrier();
  void release_barrier();

  bool barrier_arrived(int stage, int seq = -1);
  bool wait_for_arrival(int stage, int seq = -1, int timeout_ms = 10000);
  bool wait_for_event(int stage, long at_least, int timeout_ms = 10000);

  long events(int stage);
  std::vector<PictureParallelEventRecord> event_records();
  std::vector<uint64_t> retire_order();
  std::vector<uint64_t> dependency_waits();

  long reuse_held_violations();
  long deferred_removal_flushes();
  long pending_removals_peak();
}

#endif // LIBDE265_PICTURE_SCHEDULER_H
