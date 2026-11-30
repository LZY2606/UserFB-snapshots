/**
 * mux.js
 *
 * Copyright (c) Brightcove
 * Licensed Apache-2.0 https://github.com/videojs/mux.js/blob/master/LICENSE
 *
 * Scheduling for the CEA-708 DLY (delay) command.
 *
 * DLY is followed by a one-byte parameter measured in tenths of a second.
 * PTS values are in 90kHz ticks, so one tenth of a second is 9000 ticks.
 * Commands that follow a DLY for a service are held until the PTS watermark
 * reaches the deadline, at which point they are replayed at that deadline.
 * A DLY that is itself replayed starts a new deadline from the PTS at which
 * it actually executes, and the commands behind it stay queued.
 */
'use strict';

var PTS_PER_SECOND = 90000;
var PTS_PER_TENTH = PTS_PER_SECOND / 10;

var DLY = 0x8d;

var within708TextBlock = function(b) {
  return (0x20 <= b && b <= 0x7f) || (0xa0 <= b && b <= 0xff);
};

/**
 * Determine the length in bytes of the complete command that starts at
 * `index`. The lengths mirror the indices consumed by the command handlers
 * on Cea708Stream so that a command can be held and replayed as a unit.
 *
 * @param  {Array}   data  The 708 packet data
 * @param  {Integer} index Index of the command byte
 * @return {Integer}       Number of bytes in the command
 */
var commandLength = function(data, index) {
  var b = data[index];
  var available = data.length - index;
  var length = 1;

  if (b === 0x18) {
    // P16: the command plus the two bytes of a valid multi-byte character
    length = (available >= 3 &&
      within708TextBlock(data[index + 1]) &&
      within708TextBlock(data[index + 2])) ? 3 : 1;
  } else if (b === 0x10) {
    // EXT1
    length = 2;
  } else if (b === 0x90) {
    // SPA
    length = 3;
  } else if (b === 0x91) {
    // SPC
    length = 4;
  } else if (b === 0x92) {
    // SPL
    length = 3;
  } else if (b === 0x97) {
    // SWA
    length = 5;
  } else if (0x98 <= b && b <= 0x9f) {
    // DF0-DF7
    length = 7;
  } else if (b === 0x88 || b === 0x89 || b === 0x8a || b === 0x8b ||
    b === 0x8c || b === DLY) {
    // CLW, DSW, HDW, TGW, DLW and DLY all carry one parameter byte
    length = 2;
  }

  return Math.min(length, available);
};

/**
 * Per-service delay queues.
 *
 * Each service owns its own deadline and pending command list so that a
 * delay on one service never holds back another service.
 */
var CaptionDelay = function() {
  this.services_ = {};
  this.sequence_ = 0;
};

/**
 * Whether commands for a service are currently being held.
 *
 * @param  {Integer} serviceNum Service number
 * @return {Boolean}            True while a deadline or queue is active
 */
CaptionDelay.prototype.isDelayed = function(serviceNum) {
  var state = this.services_[serviceNum];

  return !!state && state.deadline !== null;
};

/**
 * Start delaying a service.
 *
 * @param {Integer} serviceNum Service number
 * @param {Integer} pts        PTS at which the DLY command was read
 * @param {Integer} tenths     DLY parameter, in tenths of a second
 */
CaptionDelay.prototype.begin = function(serviceNum, pts, tenths) {
  var state = this.services_[serviceNum];

  if (!state) {
    state = this.services_[serviceNum] = {
      deadline: null,
      commands: []
    };
  }

  state.deadline = pts + (tenths * PTS_PER_TENTH);
};

/**
 * Hold a complete command until the service's deadline.
 *
 * @param {Integer} serviceNum Service number
 * @param {Array}   bytes      Complete command bytes
 */
CaptionDelay.prototype.enqueue = function(serviceNum, bytes) {
  var state = this.services_[serviceNum];

  if (!state || !bytes.length) {
    return;
  }

  state.commands.push({
    bytes: bytes,
    sequence: this.sequence_++
  });
};

/**
 * Drop a service's deadline and all held commands.
 *
 * @param {Integer} serviceNum Service number
 */
CaptionDelay.prototype.clear = function(serviceNum) {
  delete this.services_[serviceNum];
};

/**
 * Collect the commands that are due at `pts`, in stream order. Every command
 * is returned with the PTS at which it should execute. A held DLY re-arms the
 * service deadline from its execution PTS and leaves the commands behind it
 * queued.
 *
 * @param  {Integer} pts Watermark PTS
 * @return {Array}       Commands to execute, ordered by PTS then stream order
 */
CaptionDelay.prototype.drain = function(pts) {
  var ops = [];
  var serviceNums = Object.keys(this.services_);
  var serviceNum;
  var state;

  for (var i = 0; i < serviceNums.length; i++) {
    serviceNum = serviceNums[i];
    state = this.services_[serviceNum];

    while (state && state.deadline !== null && state.deadline <= pts) {
      if (!state.commands.length) {
        // The watermark moved strictly past a deadline with nothing held,
        // so the delay is over and later commands execute immediately. At
        // exactly the deadline, leave it armed: the command that reaches the
        // watermark is the one that trips it.
        if (state.deadline < pts) {
          state.deadline = null;
        }
        break;
      }

      this.collect_(serviceNum, state, state.deadline, ops);
    }

    if (state && state.deadline === null) {
      delete this.services_[serviceNum];
    }
  }

  return this.sort_(ops);
};

/**
 * Immediately replay a service's held commands at `pts`, as requested by a
 * DLC. A DLY among the held commands still starts a new deadline.
 *
 * @param  {Integer} serviceNum Service number
 * @param  {Integer} pts        PTS of the DLC command
 * @return {Array}              Commands to execute
 */
CaptionDelay.prototype.replayAt = function(serviceNum, pts) {
  var state = this.services_[serviceNum];
  var ops = [];

  if (!state || state.deadline === null) {
    return ops;
  }

  if (!state.commands.length) {
    delete this.services_[serviceNum];
    return ops;
  }

  // Drop the pending deadline before replaying so that a DLY among the
  // replayed commands re-arms it from the replay PTS. Without a nested DLY
  // the delay is cancelled for good.
  state.deadline = null;
  this.collect_(serviceNum, state, pts, ops);

  if (state.deadline === null) {
    delete this.services_[serviceNum];
  }

  return this.sort_(ops);
};

/**
 * Move held commands at `replayPts` into `ops` until the queue empties or a
 * DLY is found. On a DLY the service's next deadline is derived from the PTS
 * at which that DLY executes.
 *
 * @param {Integer} serviceNum Service number
 * @param {Object}  state      Service delay state
 * @param {Integer} replayPts  PTS at which held commands execute
 * @param {Array}   ops        Output list
 */
CaptionDelay.prototype.collect_ = function(serviceNum, state, replayPts, ops) {
  var command;
  var tenths;

  while (state.commands.length) {
    command = state.commands.shift();

    if (command.bytes[0] === DLY) {
      tenths = command.bytes.length > 1 ? command.bytes[1] : 0;
      state.deadline = replayPts + (tenths * PTS_PER_TENTH);
      ops.push({
        serviceNum: serviceNum,
        bytes: command.bytes,
        pts: replayPts,
        sequence: command.sequence,
        delay: true
      });
      return;
    }

    ops.push({
      serviceNum: serviceNum,
      bytes: command.bytes,
      pts: replayPts,
      sequence: command.sequence,
      delay: false
    });
  }

  state.deadline = null;
};

/**
 * Order commands by execution PTS, preserving the original stream order for
 * commands that share a PTS.
 *
 * @param  {Array} ops Commands
 * @return {Array}     Sorted commands
 */
CaptionDelay.prototype.sort_ = function(ops) {
  return ops.sort(function(a, b) {
    if (a.pts === b.pts) {
      return a.sequence - b.sequence;
    }
    return a.pts - b.pts;
  });
};

module.exports = {
  CaptionDelay: CaptionDelay,
  commandLength: commandLength,
  DLY: DLY,
  PTS_PER_TENTH: PTS_PER_TENTH
};
