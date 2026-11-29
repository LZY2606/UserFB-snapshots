/**
 * @module CompositionClip
 * A clip whose source is an entire child Timeline (a nested composition).
 *
 * The child Timeline is composited independently on a transparent offscreen
 * surface; the instance's `opacity` is then applied once to that whole group
 * before it is blended onto the parent track.
 *
 * Time mapping (no fps rounding at either level):
 *
 *   childTime(t) = inPoint + (t - startTime) * playbackRate
 *
 * so the clip occupies `duration = (outPoint - inPoint) / playbackRate`
 * seconds on the parent timeline.
 */

import Clip from '../core/Clip.js';
import { CLIP_TYPES } from '../utils/Constants.js';

function assertFinite(name, value) {
  if (typeof value !== 'number' || !Number.isFinite(value)) {
    throw new RangeError(`${name} must be a finite number.`);
  }
  return value;
}

class CompositionClip extends Clip {
  /**
   * @param {import('../core/Timeline.js').default} childTimeline
   *        The timeline whose tracks are composited by this clip.
   * @param {object} options
   * @param {number} [options.startTime=0]  - Parent-timeline position (seconds).
   * @param {number} [options.inPoint=0]    - Child-timeline in-point (seconds).
   * @param {number} options.outPoint       - Child-timeline out-point (seconds). Required.
   * @param {number} [options.playbackRate=1] - Speed multiplier (> 0).
   * @param {number} [options.opacity=1]    - Group opacity in [0, 1].
   */
  constructor(childTimeline, options = {}) {
    super(null, { ...options, type: CLIP_TYPES.COMPOSITION });

    const startTime = assertFinite('startTime', options.startTime ?? 0);
    const inPoint = assertFinite('inPoint', options.inPoint ?? 0);
    const outPoint = assertFinite('outPoint', options.outPoint);
    const playbackRate = assertFinite('playbackRate', options.playbackRate ?? 1);
    const opacity = assertFinite('opacity', options.opacity ?? 1);

    if (inPoint < 0) throw new RangeError('inPoint must be >= 0.');
    if (inPoint >= outPoint) throw new RangeError('outPoint must be > inPoint.');
    if (startTime < 0) throw new RangeError('startTime must be >= 0.');
    if (playbackRate <= 0) throw new RangeError('playbackRate must be > 0.');
    if (opacity < 0 || opacity > 1) throw new RangeError('opacity must be in [0, 1].');

    /** @type {import('../core/Timeline.js').default} */
    this.childTimeline = childTimeline;

    this.startTime = startTime;
    this.inPoint = inPoint;
    this.outPoint = outPoint;

    /** @type {number} Child-timeline seconds consumed per parent second. */
    this.playbackRate = playbackRate;

    /** @type {number} Group opacity applied once to the composited child. */
    this.opacity = opacity;
  }

  // ─── Computed properties ─────────────────────────────────────────────────────

  /**
   * Playback duration on the parent timeline (seconds).
   * @returns {number}
   */
  get duration() {
    return (this.outPoint - this.inPoint) / this.playbackRate;
  }

  // ─── Editing verbs ────────────────────────────────────────────────────────────

  /**
   * Split the instance at a parent-timeline absolute time.
   *
   * The split point is converted to child time with the clip's own rate, so
   * that the head and tail agree with the original at every visible time.
   *
   * @param {number} time - Absolute parent-timeline time (seconds).
   * @returns {{ head: CompositionClip, tail: CompositionClip }}
   */
  split(time) {
    if (!(time > this.startTime && time < this.endTime)) {
      throw new RangeError(
        `Split time ${time}s is outside clip range [${this.startTime}, ${this.endTime}]`,
      );
    }

    const splitChildTime = this.inPoint + (time - this.startTime) * this.playbackRate;

    const tail = this.copy();
    tail.startTime = time;
    tail.inPoint = splitChildTime;
    tail.outPoint = this.outPoint;

    this.outPoint = splitChildTime;

    if (this._track) {
      this._track._insertClipAfter(this, tail);
    }

    return { head: this, tail };
  }

  /**
   * Deep copy with a new id, keeping the same childTimeline reference.
   * @returns {CompositionClip}
   */
  copy() {
    const clone = super.copy();
    clone.childTimeline = this.childTimeline;
    clone.playbackRate = this.playbackRate;
    clone.opacity = this.opacity;
    return clone;
  }

  // ─── Protected ────────────────────────────────────────────────────────────────

  _createInstance() {
    // Fields are overwritten by Clip.copy(); the constructor just needs a
    // temporally valid placeholder.
    return new CompositionClip(this.childTimeline, { outPoint: 1 });
  }
}

export default CompositionClip;
