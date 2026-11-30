/**
 * mux.js
 *
 * Copyright (c) Brightcove
 * Licensed Apache-2.0 https://github.com/videojs/mux.js/blob/master/LICENSE
 *
 * Per-service scheduling for the CEA-708 DLY (delay), DLC (delay cancel)
 * and RST (reset) commands.
 *
 * DLY takes a parameter in units of 0.1 second and video PTS values tick
 * at 90kHz, so a delay tick is 9000 PTS. The scheduler is driven purely by
 * the video PTS watermark passed to `advanceTo`; no timers are used and
 * every service keeps an independent queue.
 *
 * While a delay is active every complete command (including a nested DLY)
 * is snapshotted into the active entry instead of executing. DLC and RST
 * are control opcodes and are handled immediately, never buffered. When
 * the watermark reaches an entry's `duePts` its commands are replayed in
 * original stream order; a nested DLY encountered during that replay uses
 * the replay PTS as the base of a second deadline and the commands after
 * it keep waiting in the new entry.
 */

'use strict';

var PTS_TICKS_PER_SECOND = 90000;
var DLY_TICKS = PTS_TICKS_PER_SECOND / 10;

// CEA-708 control opcodes relevant to delay scheduling.
var DLY = 0x8d;
var DLC = 0x8e;
var RST = 0x8f;

var CaptionDelayScheduler = function() {
  // Newest video PTS watermark reported by the player.
  this.clock = null;
  // serviceNum -> { queue: [{ duePts: Number, commands: [{ bytes }] }] }
  this.services = {};
};

/**
 * Lazily create the independent scheduling state for a service.
 */
CaptionDelayScheduler.prototype.state = function(serviceNum) {
  if (!this.services[serviceNum]) {
    this.services[serviceNum] = {
      queue: []
    };
  }
  return this.services[serviceNum];
};

/**
 * Whether complete commands from this service must be held back.
 */
CaptionDelayScheduler.prototype.isDelayed = function(serviceNum) {
  var state = this.services[serviceNum];

  return !!state && state.queue.length > 0;
};

/**
 * Open a new delay deadline in response to a DLY executing while the
 * service is idle.
 *
 * @param {Number} serviceNum Service the DLY belongs to
 * @param {Number} param      DLY parameter, in 0.1 second units
 * @param {Number} pts        PTS the DLY is executed at
 */
CaptionDelayScheduler.prototype.beginDelay = function(serviceNum, param, pts) {
  var state = this.state(serviceNum);

  state.queue.push({
    duePts: pts + param * DLY_TICKS,
    commands: []
  });
};

/**
 * Buffer a complete command (already sliced into its full byte span) for
 * a delayed service.
 */
CaptionDelayScheduler.prototype.enqueue = function(serviceNum, bytes) {
  var state = this.state(serviceNum);

  state.queue[state.queue.length - 1].commands.push({ bytes: bytes });
};

/**
 * Whether this service still has buffered commands.
 */
CaptionDelayScheduler.prototype.hasPending = function(serviceNum) {
  var state = this.services[serviceNum];

  return !!state && state.queue.length > 0;
};

/**
 * Remove and return the head entry if it is due at the watermark.
 *
 * @param {Number} serviceNum Service to pump
 * @param {Number} watermark  Current video PTS
 * @return {Object|null}      The due entry, or null when nothing is ready
 */
CaptionDelayScheduler.prototype.shiftDueEntry = function(serviceNum, watermark) {
  var state = this.services[serviceNum];

  if (!state || !state.queue.length || state.queue[0].duePts > watermark) {
    return null;
  }

  return state.queue.shift();
};

/**
 * DLC: drop every deadline and hand back all buffered commands so they
 * can be replayed immediately, in stream order, at the DLC's PTS.
 *
 * @return {Object[]} Snapshots of every buffered command
 */
CaptionDelayScheduler.prototype.cancel = function(serviceNum) {
  var state = this.state(serviceNum);
  var commands = [];

  state.queue.forEach(function(entry) {
    commands = commands.concat(entry.commands);
  });
  state.queue = [];

  return commands;
};

/**
 * RST: throw away buffered commands and pending deadlines without
 * replaying anything.
 */
CaptionDelayScheduler.prototype.resetService = function(serviceNum) {
  var state = this.services[serviceNum];

  if (state) {
    state.queue = [];
  }
};

/**
 * Number of bytes consumed by the complete command starting at `i` in
 * `data`. Mirrors the command grammar implemented by Cea708Stream so a
 * delayed command can be snapshotted without being executed. Parameter
 * bytes are skipped wholesale, so e.g. a 0x8e byte inside an SPA command
 * is never mistaken for a DLC opcode.
 *
 * @param {Number[]} data Service block bytes
 * @param {Number}   i    Index of the command's first byte
 * @return {Number}       Exclusive end index of the command
 */
var commandLength = function(data, i) {
  var b = data[i];

  if (isTextByte(b)) {
    // Plain text character
    return i + 1;
  } else if (b === 0x18) {
    // Multi-byte character: leader plus two text bytes, otherwise the
    // leader is consumed on its own.
    if (isTextByte(data[i + 1]) && isTextByte(data[i + 2])) {
      return i + 3;
    }
    return i + 1;
  } else if (b === 0x10) {
    // Extended command/character, one following byte
    return i + 2;
  } else if (0x98 <= b && b <= 0x9f) {
    // DF# define window
    return i + 7;
  } else if (b === 0x97) {
    // SWA set window attributes
    return i + 5;
  } else if (b === 0x91) {
    // SPC set pen color
    return i + 4;
  } else if (b === 0x90 || b === 0x92) {
    // SPA set pen attributes / SPL set pen location
    return i + 3;
  } else if (b === 0x88 || b === 0x89 || b === 0x8a || b === 0x8b ||
             b === 0x8c || b === DLY) {
    // CLW/DSW/HDW/TGW/DLW take one parameter, DLY takes its delay value
    return i + 2;
  }

  // CW# and all single-byte commands including DLC and RST
  return i + 1;
};

var isTextByte = function(b) {
  return (0x20 <= b && b <= 0x7f) || (0xa0 <= b && b <= 0xff);
};

module.exports = {
  DLY: DLY,
  DLC: DLC,
  RST: RST,
  DLY_TICKS: DLY_TICKS,
  CaptionDelayScheduler: CaptionDelayScheduler,
  commandLength: commandLength
};
