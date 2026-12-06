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

#include "libde265/picture-scheduler.h"

#include "libde265/decctx.h"
#include "libde265/dpb.h"
#include "libde265/image.h"
#include "libde265/sei.h"
#include "libde265/slice.h"
#include "libde265/threads.h"
#include "libde265/util.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <utility>

/*
 * PictureScheduler implementation.  See picture-scheduler.h for the threading
 * and ownership model.  The scheduling policy is intentionally conservative:
 * a picture starts only after *all* its references have fully completed
 * reconstruction, deblocking and SAO (their pp_decode_finished flag is set at
 * the end of the picture pipeline), and at most two picture pipelines run at
 * once.  Each picture pipeline reuses the existing sequential slice decode and
 * sequential filter kernels, so a picture task never submits nested pool tasks
 * and cannot deadlock against the fixed-size worker pool.  The existing
 * intra-picture WPP/tiles/parallel-filter paths remain the mode-1 path.
 */

namespace {

class PictureComputeTask : public thread_task
{
public:
  PictureScheduler* scheduler = nullptr;
  PictureJob* job = nullptr;

  void work() override {
    scheduler->run_job_pipeline(job);
    // The pool does not own tasks; the scheduler owns the job and reaps it on
    // the owner thread.  The task object is self-deleting exactly like the
    // per-slice tasks are deleted by their driver after completion elsewhere.
    delete this;
  }

  std::string name() const override { return "picture-parallel-job"; }
};

} // namespace


// ---------------------------------------------------------------------------
// Test observation hooks
// ---------------------------------------------------------------------------

PictureParallelTestState& pp_test_state()
{
  static PictureParallelTestState state;
  return state;
}

void pp_test_reset()
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);

  s.barrier_armed = false;
  s.barrier_stage = -1;
  s.barrier_seq = -1;
  s.barrier_poc = -1;
  s.barrier_timeout_ms = 10000;
  s.barrier_release = false;
  s.barrier_timed_out = false;
  s.barrier_arrivals = 0;
  s.last_barrier_stage = -1;
  s.last_barrier_seq = 0;

  for (int i=0;i<PP_EVENT_COUNT;i++) {
    s.event_count[i].store(0, std::memory_order_relaxed);
  }

  s.events_log.clear();
  s.retire_order.clear();
  s.dependency_wait_seqs.clear();
  s.reuse_held_violations.store(0, std::memory_order_relaxed);
  s.deferred_removal_flushes.store(0, std::memory_order_relaxed);
  s.pending_removals_peak.store(0, std::memory_order_relaxed);
}

void pp_hook_event(int stage, uint64_t seq, int poc)
{
  if (stage < 0 || stage >= PP_EVENT_COUNT) return;

  PictureParallelTestState& s = pp_test_state();
  s.event_count[stage].fetch_add(1, std::memory_order_relaxed);

  {
    std::lock_guard<std::mutex> lk(s.mtx);
    s.events_log.push_back(PictureParallelEventRecord{stage, seq, poc, std::this_thread::get_id()});
    if (s.events_log.size() > 8192) {
      s.events_log.erase(s.events_log.begin(), s.events_log.begin() + 4096);
    }
    if (stage == PP_EV_RETIRE) {
      s.retire_order.push_back(seq);
    }
    else if (stage == PP_EV_DEPENDENCY_WAIT) {
      s.dependency_wait_seqs.push_back(seq);
    }
  }

  s.cv.notify_all();
}

void pp_hook_barrier(int stage, uint64_t seq, int poc)
{
  PictureParallelTestState& s = pp_test_state();
  std::unique_lock<std::mutex> lk(s.mtx);

  if (!s.barrier_armed || s.barrier_stage != stage) return;
  if (s.barrier_seq >= 0 && static_cast<uint64_t>(s.barrier_seq) != seq) return;
  if (s.barrier_poc >= 0 && s.barrier_poc != poc) return;

  ++s.barrier_arrivals;
  s.last_barrier_stage = stage;
  s.last_barrier_seq = seq;
  s.cv.notify_all();

  const int timeout_ms = s.barrier_timeout_ms > 0 ? s.barrier_timeout_ms : 10000;
  auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);

  while (!s.barrier_release) {
    if (s.cv.wait_until(lk, deadline) == std::cv_status::timeout) {
      s.barrier_timed_out = true;
      break;
    }
  }
}

void pp_hook_generation_reset()
{
  PictureParallelTestState& s = pp_test_state();
  {
    std::lock_guard<std::mutex> lk(s.mtx);
    s.barrier_release = true;
  }
  s.cv.notify_all();
}


namespace pp_test {

void reset() { pp_test_reset(); }

void arm_barrier(int stage, int seq, int timeout_ms, int poc)
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  s.barrier_armed = true;
  s.barrier_stage = stage;
  s.barrier_seq = seq;
  s.barrier_poc = poc;
  s.barrier_timeout_ms = timeout_ms;
  s.barrier_release = false;
  s.barrier_timed_out = false;
  s.barrier_arrivals = 0;
  s.last_barrier_stage = -1;
  s.last_barrier_seq = 0;
}

void disarm_barrier()
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  s.barrier_armed = false;
  s.barrier_release = true; // unblock any parked production thread
  s.cv.notify_all();
}

void release_barrier()
{
  PictureParallelTestState& s = pp_test_state();
  {
    std::lock_guard<std::mutex> lk(s.mtx);
    s.barrier_release = true;
  }
  s.cv.notify_all();
}

bool barrier_arrived(int stage, int seq)
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  return s.barrier_arrivals > 0 &&
         s.last_barrier_stage == stage &&
         (seq < 0 || s.last_barrier_seq == static_cast<uint64_t>(seq));
}

bool wait_for_arrival(int stage, int seq, int timeout_ms)
{
  PictureParallelTestState& s = pp_test_state();
  std::unique_lock<std::mutex> lk(s.mtx);

  auto pred = [&]() {
    return s.barrier_arrivals > 0 &&
           s.last_barrier_stage == stage &&
           (seq < 0 || s.last_barrier_seq == static_cast<uint64_t>(seq));
  };

  return s.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred);
}

bool wait_for_event(int stage, long at_least, int timeout_ms)
{
  PictureParallelTestState& s = pp_test_state();
  std::unique_lock<std::mutex> lk(s.mtx);

  auto pred = [&]() {
    return s.event_count[stage].load(std::memory_order_acquire) >= at_least;
  };

  return s.cv.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred);
}

long events(int stage)
{
  if (stage < 0 || stage >= PP_EVENT_COUNT) return 0;
  return pp_test_state().event_count[stage].load(std::memory_order_acquire);
}

std::vector<PictureParallelEventRecord> event_records()
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  return s.events_log;
}

std::vector<uint64_t> retire_order()
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  return s.retire_order;
}

std::vector<uint64_t> dependency_waits()
{
  PictureParallelTestState& s = pp_test_state();
  std::lock_guard<std::mutex> lk(s.mtx);
  return s.dependency_wait_seqs;
}

long reuse_held_violations() { return pp_test_state().reuse_held_violations.load(); }
long deferred_removal_flushes() { return pp_test_state().deferred_removal_flushes.load(); }
long pending_removals_peak() { return pp_test_state().pending_removals_peak.load(); }

} // namespace pp_test


// ---------------------------------------------------------------------------
// PictureScheduler
// ---------------------------------------------------------------------------

PictureScheduler::PictureScheduler(decoder_context* ctx)
  : ctx(ctx)
{
}

PictureScheduler::~PictureScheduler()
{
  reset_for_new_stream();
}

bool PictureScheduler::active() const
{
  return ctx->picture_parallelism == 2 && ctx->get_num_worker_threads() > 0;
}

bool PictureScheduler::configuration_allowed() const
{
  // Input queues must be empty.
  if (ctx->nal_parser.number_of_NAL_units_pending() != 0) return false;
  if (ctx->nal_parser.bytes_in_input_queue() != 0) return false;

  // No picture work may be queued, computing or waiting for ordered retirement.
  if (!jobs.empty()) return false;
  if (active_count.load(std::memory_order_acquire) != 0) return false;

  return true;
}

size_t PictureScheduler::debug_job_count() const
{
  return jobs.size();
}

int PictureScheduler::debug_active_count() const
{
  return active_count.load(std::memory_order_acquire);
}

int PictureScheduler::debug_job_state(uint64_t seq) const
{
  for (const auto& j : jobs) {
    if (j->seq == seq) return static_cast<int>(j->state);
  }
  return -1;
}

size_t PictureScheduler::debug_pending_removal_count() const
{
  return pending_removal_ids.size();
}

void PictureScheduler::note_image_unit(image_unit* /*iu*/)
{
  reconcile_jobs();
}

de265_error PictureScheduler::decode_pump(int* more)
{
  NAL_Parser& parser = ctx->nal_parser;

  // Service the pipeline first so jobs already in flight make progress even when
  // the input queue is momentarily empty or the DPB window is full.
  pump();

  // No complete NALs and no end marker: the caller must feed more data.
  if (!parser.is_end_of_stream() && !parser.is_end_of_frame() &&
      parser.get_NAL_queue_length() == 0) {
    if (more) *more = 1;
    return DE265_ERROR_WAITING_FOR_INPUT_DATA;
  }

  // DPB back-pressure (hold-aware variant of the sequential gate).
  if (!ctx->dpb.has_space_for_new_picture()) {
    if (more) *more = 1;
    return DE265_ERROR_IMAGE_BUFFER_FULL;
  }

  // Bounded scheduler window: do not parse another VCL NAL that could start a
  // new picture while too many jobs are unretired.  Non-VCL NALs (parameter
  // sets, SEI, EOS) are still parsed.
  if (jobs.size() >= static_cast<size_t>(DE265_PICTURE_JOB_WINDOW)) {
    const int nextType = parser.next_NAL_unit_type();
    if (nextType >= 0 && nextType < 32) {
      if (more) *more = 1;
      return DE265_ERROR_IMAGE_BUFFER_FULL;
    }
  }

  if (parser.get_NAL_queue_length() > 0) {
    std::unique_ptr<NAL_unit> nal = parser.pop_from_NAL_queue();
    assert(nal);

    // decode_NAL() parses headers in order and appends to ctx->image_units;
    // read_slice_NAL() routes back into this scheduler via note_image_unit().
    de265_error err = ctx->decode_NAL(std::move(nal));

    pump();

    if (err != DE265_OK) {
      if (more) *more = 0;
      return err;
    }
  }
  else {
    pump();
  }

  // Quiescent end of stream: flush the DPB reorder buffer once the parse-order
  // pipeline is empty.  This check runs after the post-parse pump as well, so
  // the final pictures are flushed even when the last jobs are retired by that
  // pump (the top-of-call terminal check would have run before they finished).
  // Mirrors decoder_context::decode()'s terminal flush and guarantees the
  // reorder-held tail reaches the output queue before 'more' can become 0.
  if (parser.get_NAL_queue_length() == 0 &&
      (parser.is_end_of_stream() || parser.is_end_of_frame()) &&
      ctx->image_units.empty()) {
    ctx->dpb.flush_reorder_buffer();
    if (more) *more = ctx->dpb.num_pictures_in_output_queue();
    return DE265_OK;
  }

  if (more) {
    *more = (parser.get_NAL_queue_length() > 0 || !jobs.empty()) ? 1 : 0;
  }

  return DE265_OK;
}

void PictureScheduler::reconcile_jobs()
{
  // Adopt every image_unit that the parse path created.  Jobs and image_units
  // are created in the same order and both advance from the front at
  // retirement, so their ordering stays identical.
  for (image_unit* iu : ctx->image_units) {
    bool known = false;
    for (const auto& j : jobs) {
      if (j->imgunit == iu) { known = true; break; }
    }
    if (known) continue;

    auto job = std::make_unique<PictureJob>();
    job->seq = next_seq++;
    job->imgunit = iu;
    job->img = iu->img;
    job->poc = iu->img ? iu->img->PicOrderCntVal : -1;
    jobs.push_back(std::move(job));
  }
}

void PictureScheduler::update_parse_completeness()
{
  NAL_Parser& parser = ctx->nal_parser;
  const bool inputDrained =
      parser.get_NAL_queue_length() == 0 &&
      (parser.is_end_of_stream() || parser.is_end_of_frame());

  for (const auto& jp : jobs) {
    PictureJob& j = *jp;
    if (j.parse_complete) continue;

    bool hasLaterPicture = false;
    for (size_t u = 0; u < ctx->image_units.size(); ++u) {
      if (ctx->image_units[u] == j.imgunit) {
        hasLaterPicture = (u + 1 < ctx->image_units.size());
        break;
      }
    }

    if (hasLaterPicture || inputDrained) {
      j.parse_complete = true;
    }
  }
}

void PictureScheduler::sync_job_references(PictureJob& j)
{
  if (!j.img) return;

  // Collect the images this job will access: its own image plus every DPB
  // reference baked into any of its slice headers.  RefPicList entries are
  // DPB indices resolved during parse-order header processing.
  std::vector<de265_image*> desired;
  desired.push_back(j.img);

  for (const slice_segment_header* sh : j.img->slices) {
    for (int r = 0; r < sh->num_ref_idx_l0_active; ++r) {
      int idx = sh->RefPicList[0][r];
      if (idx >= 0) {
        if (de265_image* ref = ctx->dpb.get_image(static_cast<uint16_t>(idx))) {
          desired.push_back(ref);
        }
      }
    }
    if (sh->slice_type == SLICE_TYPE_B) {
      for (int r = 0; r < sh->num_ref_idx_l1_active; ++r) {
        int idx = sh->RefPicList[1][r];
        if (idx >= 0) {
          if (de265_image* ref = ctx->dpb.get_image(static_cast<uint16_t>(idx))) {
            desired.push_back(ref);
          }
        }
      }
    }

    for (uint32_t id : sh->RemoveReferencesList) {
      if (std::find(j.remove_ids.begin(), j.remove_ids.end(), id) == j.remove_ids.end()) {
        j.remove_ids.push_back(id);
      }
    }
  }

  // Unique the desired set.
  std::sort(desired.begin(), desired.end());
  desired.erase(std::unique(desired.begin(), desired.end()), desired.end());

  // Release holds no longer needed (normally the set only grows).
  for (de265_image* held : j.held) {
    if (std::find(desired.begin(), desired.end(), held) == desired.end()) {
      if (held->pp_hold_count > 0) held->pp_hold_count--;
    }
  }

  // Add holds for newly referenced images.  A non-zero hold count makes
  // decoded_picture_buffer::new_image() skip the slot.
  for (de265_image* ref : desired) {
    if (std::find(j.held.begin(), j.held.end(), ref) == j.held.end()) {
      ref->pp_hold_count++;
      j.held.push_back(ref);
    }
  }
}

bool PictureScheduler::references_complete(const PictureJob& j) const
{
  for (const de265_image* ref : j.held) {
    if (ref == j.img) continue; // a picture never references itself
    if (!ref->pp_decode_finished.load(std::memory_order_acquire)) {
      return false;
    }
  }
  return true;
}

void PictureScheduler::reap_completed()
{
  for (const auto& jp : jobs) {
    PictureJob& j = *jp;
    if (j.state == PictureJob::Active && j.done.load(std::memory_order_acquire)) {
      j.state = PictureJob::Computed;
      active_count.fetch_sub(1, std::memory_order_release);
    }
  }
}

void PictureScheduler::retire_completed()
{
  // Strict decode order: only the front job can be retired.  Out-of-order
  // completion simply leaves later Computed jobs queued behind it.
  while (!jobs.empty() && jobs.front()->state == PictureJob::Computed) {
    PictureJob& j = *jobs.front();
    image_unit* iu = j.imgunit;

    // Suffix SEI messages are processed after the filters, as in
    // decoder_context::decode_some().
    for (const sei_message& sei : iu->suffix_SEIs) {
      de265_error seiErr = process_sei(&sei, j.img);
      if (seiErr != DE265_OK) break;
    }

    // Hand the completed picture to the unchanged DPB reorder/output logic.
    ctx->push_picture_to_output_queue(iu);

    pp_hook_event(PP_EV_RETIRE, j.seq, j.poc);

    // Release this job's holds; the images stay in the DPB and are now
    // protected only by the usual output/reference state until slot reuse.
    for (de265_image* held : j.held) {
      if (held && held->pp_hold_count > 0) {
        held->pp_hold_count--;
      }
    }

    // Defer RPS reference-state removal until the flush below can prove that
    // no remaining job still reads those images.
    for (uint32_t id : j.remove_ids) {
      pending_removal_ids.push_back(id);
    }

    // Delete the image unit (slice units/NALs) and pop ctx->image_units.
    ctx->scheduler_retire_front_image_unit(iu);

    jobs.pop_front();
  }
}

void PictureScheduler::flush_pending_removals()
{
  if (pending_removal_ids.empty()) return;

  PictureParallelTestState& hooks = pp_test_state();
  hooks.pending_removals_peak.store(
      std::max<long>(hooks.pending_removals_peak.load(),
                     static_cast<long>(pending_removal_ids.size())),
      std::memory_order_relaxed);

  std::vector<uint32_t> stillPending;
  stillPending.reserve(pending_removal_ids.size());

  for (uint32_t id : pending_removal_ids) {
    int idx = ctx->dpb.DPB_index_of_picture_with_ID(id);
    if (idx < 0) {
      // The image is gone (only happens across a reset, which clears the
      // pending list); nothing to do.
      continue;
    }

    de265_image* img = ctx->dpb.get_image(static_cast<uint16_t>(idx));
    if (!img) continue;

    // Another live (queued/active) job still references this image: keep its
    // PicState as reference so motion compensation's state check cannot treat
    // it as missing, and keep the slot protected by the hold count.
    if (img->pp_hold_count > 0) {
      stillPending.push_back(id);
      continue;
    }

    ctx->dpb.mark_picture_unused_at_index(idx);
    hooks.deferred_removal_flushes.fetch_add(1, std::memory_order_relaxed);
  }

  pending_removal_ids.swap(stillPending);
}

void PictureScheduler::dispatch_ready()
{
  for (const auto& jp : jobs) {
    if (active_count.load(std::memory_order_acquire) >= DE265_PICTURE_PARALLEL_MAX) {
      break;
    }

    PictureJob& j = *jp;
    if (j.state == PictureJob::Active || j.state == PictureJob::Computed) continue;
    if (!j.parse_complete) continue;

    if (!references_complete(j)) {
      j.state = PictureJob::Waiting;
      if (!j.dependency_wait_logged) {
        j.dependency_wait_logged = true;
        pp_hook_event(PP_EV_DEPENDENCY_WAIT, j.seq, j.poc);
      }
      continue;
    }

    // Replicate the per-picture reorder flush that the sequential decode_some
    // path performs before decoding a slice carrying flush_reorder_buffer
    // (set by an IRAP with NoRaslOutputFlag).  This mutates the output queues
    // and therefore runs on the owner thread, never inside a worker task.
    for (const slice_unit* su : j.imgunit->slice_units) {
      if (su->flush_reorder_buffer) {
        ctx->dpb.flush_reorder_buffer();
        break;
      }
    }

    j.state = PictureJob::Active;
    active_count.fetch_add(1, std::memory_order_release);

    pp_hook_event(PP_EV_DISPATCH, j.seq, j.poc);

    auto* task = new PictureComputeTask;
    task->scheduler = this;
    task->job = &j;
    ctx->thread_pool_.add_task(task);
  }
}

void PictureScheduler::pump()
{
  if (resetting) return;

  reconcile_jobs();
  update_parse_completeness();

  for (const auto& jp : jobs) {
    sync_job_references(*jp);
  }

  reap_completed();
  retire_completed();
  flush_pending_removals();
  dispatch_ready();
}

void PictureScheduler::run_one_picture(PictureJob& j)
{
  image_unit* iu = j.imgunit;

  // Decode all slice segments of the picture in their parse order using the
  // same sequential kernel path as the zero-worker configuration.  Reference
  // removal is handled by the scheduler's deferred mechanism, not here.
  for (size_t i = 0; i < iu->slice_units.size(); ++i) {
    slice_unit* su = iu->slice_units[i];

    su->state = slice_unit::InProgress;

    de265_error err = ctx->decode_slice_unit_sequential(iu, su, false);
    if (err != DE265_OK) {
      j.error = err;
      break;
    }

    su->state = slice_unit::Decoded;
    ctx->mark_whole_slice_as_processed(iu, su, CTB_PROGRESS_PREFILTER);
  }

  if (j.error == DE265_OK) {
    // Faulty streams may miss part of a picture: mark all CTBs decoded so the
    // filters do not wait on stale progress (mirrors decode_some()).
    j.img->mark_all_CTB_progress(CTB_PROGRESS_PREFILTER);

    pp_hook_event(PP_EV_BEFORE_POSTFILTER, j.seq, j.poc);
    pp_hook_barrier(PP_EV_BEFORE_POSTFILTER, j.seq, j.poc);

    // Existing in-picture filter algorithms, applied whole-picture and
    // sequentially inside this picture task.  The functions honor the
    // deblock/SAO disable parameters themselves.
    ctx->run_postprocessing_filters_sequential(j.img);

    pp_hook_event(PP_EV_AFTER_POSTFILTER, j.seq, j.poc);

    pp_hook_event(PP_EV_COMPUTE_END, j.seq, j.poc);
    pp_hook_barrier(PP_EV_COMPUTE_END, j.seq, j.poc);

    // This picture is now a fully completed reference.
    j.img->pp_decode_finished.store(true, std::memory_order_release);
  }

  j.done.store(true, std::memory_order_release);
  {
    std::lock_guard<std::mutex> lk(j.done_mtx);
    j.done_cv.notify_all();
  }
}

void PictureScheduler::run_job_pipeline(PictureJob* job)
{
  // Attribute log output from this worker thread to the picture it decodes
  // (the logging POC state is thread-local since picture-parallel decoding
  // runs several pictures concurrently).
  log_set_current_POC(job->poc);

  pp_hook_event(PP_EV_COMPUTE_BEGIN, job->seq, job->poc);
  pp_hook_barrier(PP_EV_COMPUTE_BEGIN, job->seq, job->poc);

  run_one_picture(*job);
}

void PictureScheduler::wait_for_active_jobs()
{
  // Wait only for tasks that were actually dispatched.  The worker signals
  // done_cv as its last scheduler action; test barriers are released by
  // pp_hook_generation_reset() before this wait runs.
  for (const auto& jp : jobs) {
    PictureJob& j = *jp;
    if (j.state != PictureJob::Active) continue;

    std::unique_lock<std::mutex> lk(j.done_mtx);
    j.done_cv.wait_for(lk, std::chrono::seconds(30),
                       [&]() { return j.done.load(std::memory_order_acquire); });
  }
}

void PictureScheduler::reset_for_new_stream()
{
  resetting = true;

  // Make sure a test barrier parked inside a worker task cannot stall reset/free.
  pp_hook_generation_reset();

  wait_for_active_jobs();

  jobs.clear();
  pending_removal_ids.clear();
  active_count.store(0, std::memory_order_release);
  next_seq = 0;

  resetting = false;
}
