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

#ifndef DE265_PICTURE_SCHEDULER_H
#define DE265_PICTURE_SCHEDULER_H

#include "libde265/de265.h"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class decoder_context;
class image_unit;
class slice_unit;
class seq_parameter_set;
struct de265_image;

namespace de265_psched {

/* Lifecycle stage of one picture job in the scheduler. */
enum JobStage {
  STAGE_PARSE = 0,             // picture headers parsed, slices may arrive
  STAGE_WAIT_DEPS = 1,         // all slices parsed, references not finished
  STAGE_READY = 2,             // dependencies satisfied, waiting for a slot
  STAGE_SLICE = 3,             // slice entropy/CTB compute in flight
  STAGE_FILTER = 4,            // deblock/SAO tasks in flight
  STAGE_DONE = 5,              // fully filtered, waiting for ordered finalize
  STAGE_FINALIZED = 6          // handed to DPB output and removed
};

} // namespace de265_psched

/* Picture-level parallel scheduling (de265_set_picture_parallelism(...,2)).
 *
 * The scheduler keeps the existing NAL parsing / header / POC / RPS /
 * reference-list order on the caller thread and reuses the existing worker
 * thread pool for all intra-picture work (WPP rows, tiles, deblocking, SAO).
 * It never creates a thread pool and it never submits a not-yet-ready picture
 * task to a worker and then blocks on a reference: a picture's compute is
 * launched only after every reference it lists has completed reconstruction,
 * deblocking and SAO (conservative whole-picture dependency). At most two
 * pictures have compute tasks in flight. Completed pictures are finalized to
 * the original DPB/reorder/output logic strictly in decoding order.
 */
class PictureScheduler
{
public:
  explicit PictureScheduler(decoder_context* ctx);
  ~PictureScheduler();

  /* Alternative body of decoder_context::decode() for mode 2. */
  de265_error decode(int* more);

  /* False once the stream is found outside the supported envelope; the
     decoder dispatcher then transparently uses decode_original(). */
  bool is_driving() const;

  /* Called from read_slice_NAL() after a slice segment was attached to its
     image unit (still on the caller/owner thread). */
  void on_slice_attached(image_unit* unit);

  /* Gate for de265_set_picture_parallelism(): no pending input NALs and no
     scheduler jobs or pool tasks in flight. */
  bool config_change_allowed() const;

  /* Clear all per-stream scheduling state (de265_reset). The configured
     parallelism value lives in decoder_context and is preserved. */
  void handle_reset();

  /* Release test handshakes and mark the current generation aborted, called
     from decoder_context::stop_thread_pool() before the pool is joined. */
  void abort_inflight();

  /* Observation seam invoked by the intra-picture task implementations on
     pool worker threads. Forwards to the test control singleton. */
  void task_hook(const char* point, int poc, int row);

  /* Thread-safe snapshot for tests. */
  struct JobInfo {
    int order = -1;
    int poc = -1;
    uint32_t image_id = 0;
    int stage = 0;       // de265_psched::JobStage
    int ref_count = 0;
    int own_holds = 0;
    bool slice_launched = false;
    bool filter_launched = false;
  };
  struct Snapshot {
    int mode = 1;
    bool driving = false;
    bool capability_locked = false;
    int worker_threads = 0;
    int active_pictures = 0;
    int max_active_pictures = 0;
    uint64_t completed_pictures = 0;
    std::vector<JobInfo> jobs;
  };
  Snapshot take_snapshot() const;

private:
  struct Job {
    int order = -1;
    int poc = -1;
    uint32_t imgId = 0;
    de265_image* img = nullptr;

    std::vector<de265_image*> refs;
    std::vector<uint32_t> refIds;
    std::vector<de265_image*> held;
    bool holdsApplied = false;

    int stage = de265_psched::STAGE_PARSE;
    bool slicePending = false;
    slice_unit* currentSlice = nullptr;
    bool saoLaunched = false;
  };

  decoder_context* m_ctx;
  mutable std::mutex m_mutex; // protects m_jobs/m_doneIds/counters vs snapshots

  std::unordered_map<image_unit*, Job> m_jobs;
  std::unordered_set<uint32_t> m_doneImgIds;

  std::atomic<bool> m_driving{true};
  bool m_capabilityLocked = false;
  int m_capWidth = 0, m_capHeight = 0;
  int m_capChroma = -1, m_capBitDepth = -1;

  bool m_reserved = false;
  uint64_t m_completed = 0;
  int m_maxActive = 0;
  int m_nextOrder = 0;
  uint64_t m_epoch = 0;

  void pump();
  bool slices_all_parsed(const image_unit* unit) const;
  bool dependencies_complete(const Job& j) const;
  void advance_slice(image_unit* unit, Job& j);
  void advance_filter(image_unit* unit, Job& j);
  void start_postfilters(image_unit* unit, Job& j);
  void finalize_heads();
  void launch_waiting();
  void apply_holds(Job& j);
  void release_holds(Job& j);
  void collect_refs(Job& j, const image_unit* unit);
  bool check_capability(const seq_parameter_set& sps);
};

/* Hook entry called from slice/deblock/SAO worker tasks. Cheap no-op unless a
   test has armed a barrier. Defined in picture-scheduler.cc. */
void picture_sched_task_hook(decoder_context* ctx,
                             const char* point, int poc, int row);


/* ----------------------------------------------------------------------- */
/* Test observation API (used by tests/picture_parallel.cc).                 */
/* The handshake machinery is compiled into the library but stays inert     */
/* unless a test arms a barrier; production decoding never touches it.      */
/* ----------------------------------------------------------------------- */

namespace de265_psched {

struct BarrierSpec {
  std::string point;  // "wpp-row", "tile-segment", "deblock-row", "sao-row"
  int poc = -1;       // match picture POC, -1 = any
  int row = -1;       // match task row/orientation code, -1 = any
  int timeout_ms = 10000; // bounded handshake wait on both sides
};

struct StageEvent {
  int order;
  int poc;
  int stage;
  uint64_t seq;
};

class TestControl
{
public:
  static TestControl& instance();

  /* Remove all barriers/events and counters. */
  void reset();

  /* Arm a one-shot barrier at the next matching task hook. The first matching
     worker task reaches the hook, signals arrival and parks until release_all()
     or the bounded timeout. Returns false if a barrier is already armed. */
  bool arm_barrier(const BarrierSpec& spec);

  /* Test-thread side of the handshake: wait until the armed barrier's worker
     has reached the observation point (bounded). */
  bool wait_barrier_arrived(int timeout_ms = 10000);

  /* Release every parked worker and wake stage waiters. */
  void release_all();

  /* Production hook entry (worker threads). */
  void enter_task_hook(const char* point, int poc, int row);

  /* Scheduler stage transition notification (owner thread). */
  void notify_job_stage(int order, int poc, int stage);

  /* Wait for a job to reach the given stage (bounded condition handshake). */
  bool wait_job_stage(int poc, int stage, int timeout_ms = 10000);

  /* Number of task-hook entries observed for a point (optionally POC). */
  uint64_t hook_count(const char* point, int poc = -1) const;

  /* Snapshot of recorded stage events (test diagnostics). */
  std::vector<StageEvent> stage_events() const;

  struct Barrier {
    BarrierSpec spec;
    bool arrived = false;
    bool released = false;
    bool tripped = false;
    bool timed_out = false;
  };

private:
  TestControl();
  TestControl(const TestControl&) = delete;
  TestControl& operator=(const TestControl&) = delete;

  mutable std::mutex m_mutex;
  std::condition_variable m_cv;
  std::unique_ptr<Barrier> m_barrier;
  std::vector<StageEvent> m_events;
  uint64_t m_event_seq = 0;
  // hook counters keyed by "point" and "point@poc"
  std::unordered_map<std::string, uint64_t> m_hook_counts;
};

/* Convenience wrapper around PictureScheduler::take_snapshot(). */
PictureScheduler::Snapshot snapshot(de265_decoder_context* ctx);

} // namespace de265_psched

#endif
