import { TimelineKeyframeStyle } from '../settings/styles/timelineKeyframeStyle';
import { TimelineGroupStyle } from '../settings/styles/timelineGroupStyle';

/**
 * Segment metadata attached to a group of exactly two keyframes.
 * The smaller keyframe value is the segment start, the larger one the end.
 * Segments are treated as half open [start, end) intervals.
 */
export interface TimelineSegmentInfo {
  /**
   * Unique segment id across the whole model.
   */
  id: string;
  /**
   * Locked segments keep their position. They cannot be selected or moved
   * and make a drag candidate infeasible whenever it would require moving them.
   */
  locked?: boolean;
}
/**
 * Timeline group view model.
 */
export interface TimelineGroup {
  /**
   * Group style.
   */
  style: TimelineGroupStyle;
  /**
   * Child keyframes style.
   */
  keyframesStyle?: TimelineKeyframeStyle;
  /**
   * Whether group is draggable.
   * Considered to be false when really set as false.
   */
  draggable?: boolean;
  /**
   * Whether group keyframes are draggable.
   */
  keyframesDraggable?: boolean;
  /**
   * Whether group is hidden.
   */
  hidden?: boolean;
  /**
   * Optional segment marker. A marked group must contain exactly two keyframes:
   * the smaller value is the segment start and the larger one the end.
   */
  segment?: TimelineSegmentInfo;
}
