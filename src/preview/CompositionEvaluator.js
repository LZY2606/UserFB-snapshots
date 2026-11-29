/**
 * @module CompositionEvaluator
 * CPU-side, dependency-free compositor used by PreviewRenderer's `cpu` mode.
 *
 * Evaluation is organised around immutable per-request snapshots:
 *
 *   - Everything reachable from the root timeline (track order, membership,
 *     visibility, trim, playback rates and opacities) is captured synchronously
 *     before the first `await`.
 *   - The snapshot is then evaluated against float, premultiplied-alpha
 *     surfaces.  CompositionClip children render onto their own transparent
 *     offscreen surface and only that finished group is scaled by the
 *     instance's opacity.
 *   - Frames from `readFrame` are decoded once per (leaf object, source time)
 *     per request and copied immediately, so caller-owned buffers are never
 *     mutated or shared between results.
 *
 * The only byte conversion (premultiplied float → straight 8-bit RGBA) happens
 * when the final frame is returned.
 */

import { CLIP_TYPES } from '../utils/Constants.js';
import VideoClip from '../clips/VideoClip.js';

const MAX_COMPOSITION_NESTING = 32;

// ─── Small helpers ────────────────────────────────────────────────────────────

function isFiniteNumber(value) {
  return typeof value === 'number' && Number.isFinite(value);
}

function assertFiniteNumber(name, value) {
  if (!isFiniteNumber(value)) {
    throw new RangeError(`${name} must be a finite number.`);
  }
}

function validateCpuOptions(cpu) {
  if (cpu === null || typeof cpu !== 'object') {
    throw new TypeError('options.cpu must be an object: { width, height, readFrame }.');
  }
  const { width, height, readFrame } = cpu;
  if (!Number.isSafeInteger(width) || width <= 0) {
    throw new RangeError('options.cpu.width must be a positive integer.');
  }
  if (!Number.isSafeInteger(height) || height <= 0) {
    throw new RangeError('options.cpu.height must be a positive integer.');
  }
  if (typeof readFrame !== 'function') {
    throw new TypeError('options.cpu.readFrame must be a function.');
  }
  return { width, height, readFrame };
}

function validateFrame(frame, width, height) {
  const bytes = width * height * 4;
  if (frame === null || typeof frame !== 'object') {
    throw new TypeError('readFrame must return a frame object { width, height, data }.');
  }
  if (frame.width !== width || frame.height !== height) {
    throw new RangeError(
      `readFrame returned a ${frame.width}x${frame.height} frame; expected ${width}x${height}.`,
    );
  }
  if (!(frame.data instanceof Uint8ClampedArray)) {
    throw new TypeError('readFrame frame.data must be a Uint8ClampedArray.');
  }
  if (frame.data.length !== bytes) {
    throw new RangeError(
      `readFrame frame.data has ${frame.data.length} bytes; expected ${bytes}.`,
    );
  }
}

function hasActiveEffects(effects) {
  return effects.some((fx) => fx.enabled);
}

// ─── Evaluator ────────────────────────────────────────────────────────────────

class CompositionEvaluator {
  /**
   * @param {import('../core/Timeline.js').default} timeline - Root timeline.
   * @param {{width:number,height:number,readFrame:Function}} cpu
   */
  constructor(timeline, cpu) {
    /** @type {import('../core/Timeline.js').default} */
    this.timeline = timeline;

    const options = validateCpuOptions(cpu);
    /** @type {number} */
    this.width = options.width;
    /** @type {number} */
    this.height = options.height;
    /** @type {Function} */
    this.readFrame = options.readFrame;
  }

  // ─── Public API ─────────────────────────────────────────────────────────────

  /**
   * Composite the root timeline at `time` into a fresh RGBA frame.
   *
   * The snapshot is taken synchronously, before any provider call can yield.
   *
   * @param {number} time - Root timeline time in seconds.
   * @returns {Promise<{width:number,height:number,data:Uint8ClampedArray}>}
   */
  async render(time) {
    assertFiniteNumber('time', time);

    // ── Snapshot phase (synchronous, before the first await) ──
    const request = {
      root: null,
      ancestors: [],
      frameCache: new Map(), // leaf clip -> Map(sourceTime -> Promise<Float32Array>)
    };
    request.root = this._captureTimeline(this.timeline, request.ancestors, 0);

    // ── Evaluation phase ──
    const surface = await this._renderTimeline(request.root, time, request, [this.timeline]);
    return this._toFrame(surface);
  }

  // ─── Snapshot ───────────────────────────────────────────────────────────────

  _captureTimeline(timeline, ancestors, depth) {
    if (timeline == null) {
      return { tracks: [] };
    }
    if (ancestors.includes(timeline)) {
      throw new Error('Composition cycle detected: a child timeline is its own ancestor.');
    }

    const project = timeline._project ?? null;
    const tracks = project ? project.getTracks() : [];

    const captured = {
      tracks: tracks.map((track) => ({
        visible: track.visible !== false,
        clips: track.getClips().map((clip) => this._captureClip(clip, [...ancestors, timeline], depth)),
      })),
    };

    return captured;
  }

  _captureClip(clip, ancestors, depth) {
    const type = clip.type;
    const snapshot = {
      clip,
      kind: 'other',
      visible: clip.visible !== false,
      startTime: clip.startTime,
      inPoint: clip.inPoint,
      effects: (clip.effects ?? []).map((fx) => ({ enabled: fx.enabled !== false })),
    };

    if (clip instanceof VideoClip || type === CLIP_TYPES.VIDEO) {
      snapshot.kind = 'video';
      snapshot.outPoint = clip.outPoint;
      snapshot.playbackRate = isFiniteNumber(clip._playbackRate) ? clip._playbackRate : 1;
      snapshot.reversed = clip._reversed === true;
      snapshot.duration = (snapshot.outPoint - snapshot.inPoint) / snapshot.playbackRate;
    } else if (type === CLIP_TYPES.COMPOSITION) {
      snapshot.kind = 'composition';
      snapshot.childTimeline = clip.childTimeline;
      snapshot.outPoint = clip.outPoint;
      snapshot.playbackRate = clip.playbackRate;
      snapshot.opacity = clip.opacity;
      snapshot.duration =
        (snapshot.outPoint - snapshot.inPoint) / snapshot.playbackRate;

      if (depth + 1 > MAX_COMPOSITION_NESTING) {
        throw new Error(
          `Composition nesting exceeds ${MAX_COMPOSITION_NESTING} levels.`,
        );
      }

      // Recursion happens now, so cycles / excessive depth are rejected before
      // any readFrame invocation.
      snapshot.child = this._captureTimeline(
        snapshot.childTimeline,
        ancestors,
        depth + 1,
      );
    } else {
      snapshot.outPoint = clip.outPoint;
      snapshot.duration = (snapshot.outPoint - snapshot.inPoint) / 1;
    }

    snapshot.endTime = snapshot.startTime + snapshot.duration;
    return snapshot;
  }

  // ─── Evaluation ─────────────────────────────────────────────────────────────

  _isActive(clip, time) {
    return clip.startTime <= time && time < clip.endTime;
  }

  async _renderTimeline(timelineSnapshot, time, request, timelinePath) {
    const surface = new Float32Array(this.width * this.height * 4);

    for (const track of timelineSnapshot.tracks) {
      if (!track.visible) continue;

      for (const clip of track.clips) {
        if (!clip.visible) continue;
        if (!this._isActive(clip, time)) continue;
        await this._drawClip(surface, clip, time, request, timelinePath);
      }
    }

    return surface;
  }

  async _drawClip(surface, clip, time, request, timelinePath) {
    if (clip.kind === 'other') return;

    if (hasActiveEffects(clip.effects)) {
      throw new Error(
        `CPU preview cannot evaluate active effects on clip "${clip.clip.id}".`,
      );
    }

    if (clip.kind === 'video') {
      if (clip.reversed) {
        throw new Error(
          `CPU preview cannot evaluate reversed VideoClip "${clip.clip.id}".`,
        );
      }
      if (clip.playbackRate !== 1) {
        throw new Error(
          `CPU preview only supports VideoClip playbackRate of 1 (clip "${clip.clip.id}" has ${clip.playbackRate}).`,
        );
      }

      const sourceTime = clip.inPoint + (time - clip.startTime);
      const premultiplied = await this._readLeaf(clip.clip, sourceTime, request);
      this._blend(surface, premultiplied);
      return;
    }

    // CompositionClip: render the child independently, then apply group opacity
    // once to the finished premultiplied surface.
    const childTimeline = clip.childTimeline;
    if (timelinePath.includes(childTimeline)) {
      throw new Error('Composition cycle detected while rendering.');
    }
    if (timelinePath.length > MAX_COMPOSITION_NESTING + 1) {
      throw new Error(
        `Composition nesting exceeds ${MAX_COMPOSITION_NESTING} levels.`,
      );
    }

    const childTime = clip.inPoint + (time - clip.startTime) * clip.playbackRate;
    const childSurface = await this._renderTimeline(
      clip.child,
      childTime,
      request,
      [...timelinePath, childTimeline],
    );

    const groupOpacity = clip.opacity;
    if (groupOpacity !== 1) {
      for (let i = 0; i < childSurface.length; i++) {
        childSurface[i] *= groupOpacity;
      }
    }

    this._blend(surface, childSurface);
  }

  // ─── Leaf frame reading ─────────────────────────────────────────────────────

  /**
   * Read (or reuse) one leaf frame, returning its premultiplied float copy.
   * Exactly one provider call per (clip identity, sourceTime) per request.
   */
  _readLeaf(clip, sourceTime, request) {
    let byTime = request.frameCache.get(clip);
    if (!byTime) {
      byTime = new Map();
      request.frameCache.set(clip, byTime);
    }
    if (byTime.has(sourceTime)) {
      return byTime.get(sourceTime);
    }

    const pending = (async () => {
      const frame = await this.readFrame(clip, sourceTime);
      validateFrame(frame, this.width, this.height);

      // Copy immediately: the provider's buffer must never be mutated or
      // reused across results.
      const premultiplied = new Float32Array(this.width * this.height * 4);
      const data = frame.data;
      for (let i = 0; i < data.length; i += 4) {
        const alpha = data[i + 3] / 255;
        premultiplied[i] = (data[i] / 255) * alpha;
        premultiplied[i + 1] = (data[i + 1] / 255) * alpha;
        premultiplied[i + 2] = (data[i + 2] / 255) * alpha;
        premultiplied[i + 3] = alpha;
      }
      return premultiplied;
    })();

    byTime.set(sourceTime, pending);
    // A failed read must not poison later evaluation within this request.
    pending.catch(() => {
      if (byTime.get(sourceTime) === pending) byTime.delete(sourceTime);
    });
    return pending;
  }

  // ─── Blending & output ──────────────────────────────────────────────────────

  /** Source-over one premultiplied surface onto another (both float). */
  _blend(destination, source) {
    for (let i = 0; i < destination.length; i += 4) {
      const sourceAlpha = source[i + 3];
      if (sourceAlpha <= 0) continue;
      const inverse = 1 - sourceAlpha;
      destination[i] = source[i] + destination[i] * inverse;
      destination[i + 1] = source[i + 1] + destination[i + 1] * inverse;
      destination[i + 2] = source[i + 2] + destination[i + 2] * inverse;
      destination[i + 3] = sourceAlpha + destination[i + 3] * inverse;
    }
  }

  /** Premultiplied float surface → straight 8-bit RGBA. */
  _toFrame(surface) {
    const data = new Uint8ClampedArray(this.width * this.height * 4);
    for (let i = 0; i < data.length; i += 4) {
      const alpha = surface[i + 3];
      if (alpha <= 0) {
        data[i] = 0;
        data[i + 1] = 0;
        data[i + 2] = 0;
        data[i + 3] = 0;
        continue;
      }
      const inverse = 1 / alpha;
      data[i] = Math.round(clampUnit(surface[i] * inverse) * 255);
      data[i + 1] = Math.round(clampUnit(surface[i + 1] * inverse) * 255);
      data[i + 2] = Math.round(clampUnit(surface[i + 2] * inverse) * 255);
      data[i + 3] = Math.round(clampUnit(alpha) * 255);
    }
    return { width: this.width, height: this.height, data };
  }
}

function clampUnit(value) {
  if (value <= 0) return 0;
  if (value >= 1) return 1;
  return value;
}

export default CompositionEvaluator;
