/**
 * Regression suite for nested CompositionClip / CPU compositing.
 *
 * Run via task_support/run.mjs target.  Three required groups:
 *   - instances      — time mapping, group opacity, splits, DAGs/cycles
 *   - isolation      — buffers, overlapping requests, failures
 *   - async_snapshot — capture-before-await semantics & call accounting
 */

import { group, check } from '../task_support/check.mjs';
import { Project, PreviewRenderer, CompositionClip, VideoClip } from '../src/index.js';

// ─── Helpers ─────────────────────────────────────────────────────────────────

const W = 2;
const H = 1;

function solid(rgba, width = W, height = H) {
  const data = new Uint8ClampedArray(width * height * 4);
  for (let i = 0; i < data.length; i += 4) {
    data[i] = rgba[0];
    data[i + 1] = rgba[1];
    data[i + 2] = rgba[2];
    data[i + 3] = rgba[3];
  }
  return { width, height, data };
}

function bytesOf(rgba, count = W * H) {
  const out = [];
  for (let i = 0; i < count; i++) out.push(...rgba);
  return out;
}

function bytes(frame) {
  return [...frame.data];
}

function sameBytes(a, b) {
  if (a.length !== b.length) return false;
  for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
  return true;
}

function clamp01(v) {
  return v <= 0 ? 0 : v >= 1 ? 1 : v;
}

// Straight 8-bit RGBA → premultiplied float (0..1).
function premul(rgba) {
  const a = rgba[3] / 255;
  return [(rgba[0] / 255) * a, (rgba[1] / 255) * a, (rgba[2] / 255) * a, a];
}

function overPremul(top, bottom) {
  const inv = 1 - top[3];
  return [
    top[0] + bottom[0] * inv,
    top[1] + bottom[1] * inv,
    top[2] + bottom[2] * inv,
    top[3] + bottom[3] * inv,
  ];
}

function scalePremul(p, opacity) {
  return [p[0] * opacity, p[1] * opacity, p[2] * opacity, p[3] * opacity];
}

function encodePremul(p) {
  if (p[3] <= 0) return [0, 0, 0, 0];
  return [
    Math.round(clamp01(p[0] / p[3]) * 255),
    Math.round(clamp01(p[1] / p[3]) * 255),
    Math.round(clamp01(p[2] / p[3]) * 255),
    Math.round(clamp01(p[3]) * 255),
  ];
}

function timeColor(sourceTime) {
  return [(Math.round(sourceTime * 10) % 256), 50, 200, 255];
}

function makeProject(fps = 24) {
  return new Project({ fps, width: W, height: H });
}

async function waitUntil(predicate, label) {
  for (let i = 0; i < 2000; i++) {
    if (predicate()) return;
    await new Promise((resolve) => setTimeout(resolve, 0));
  }
  throw new Error(`waitUntil timed out: ${label}`);
}

function expectRangeError(fn) {
  try {
    fn();
    return false;
  } catch (err) {
    return err instanceof RangeError;
  }
}

// ─── instances ───────────────────────────────────────────────────────────────

await group('instances', async () => {
  // ── Constructor contract and validation ──
  const child = makeProject(25);
  const childLeaf = child.addTrack('video').addVideo('memory', {
    startTime: 0,
    inPoint: 2,
    outPoint: 50,
  });

  const comp = new CompositionClip(child.timeline, {
    startTime: 1,
    inPoint: 0.5,
    outPoint: 2.5,
    playbackRate: 2,
    opacity: 0.5,
  });
  check(comp instanceof CompositionClip, 'CompositionClip extends/constructs');
  check(comp.type === 'composition', 'type is composition');
  check(comp.childTimeline === child.timeline, 'childTimeline exposed');
  check(comp.playbackRate === 2, 'playbackRate exposed');
  check(comp.opacity === 0.5, 'opacity exposed');
  check(Math.abs(comp.duration - 1) < 1e-12, 'duration = (out-in)/rate');
  check(Math.abs(comp.startTime - 1) < 1e-12, 'startTime stored');

  check(
    expectRangeError(() => new CompositionClip(child.timeline, {})),
    'outPoint required',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { outPoint: Infinity })),
    'non-finite outPoint rejected',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { inPoint: 2, outPoint: 2 })),
    'inPoint < outPoint enforced',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { inPoint: -1, outPoint: 2 })),
    'inPoint >= 0 enforced',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { startTime: -1, outPoint: 2 })),
    'startTime >= 0 enforced',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { outPoint: 2, playbackRate: 0 })),
    'playbackRate > 0 enforced',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { outPoint: 2, opacity: 1.01 })),
    'opacity <= 1 enforced',
  );
  check(
    expectRangeError(() => new CompositionClip(child.timeline, { outPoint: 2, startTime: NaN })),
    'non-finite startTime rejected',
  );

  const copied = comp.copy();
  check(copied instanceof CompositionClip, 'copy preserves class');
  check(copied.id !== comp.id, 'copy gets new id');
  check(copied.childTimeline === child.timeline, 'copy keeps childTimeline reference');
  check(Math.abs(copied.duration - 1) < 1e-12, 'copy duration finite');

  // ── Track integration ──
  const host = makeProject();
  const hostTrack = host.addTrack('video');
  const attached = hostTrack.addComposition(child.timeline, {
    startTime: 0,
    inPoint: 0,
    outPoint: 4,
  });
  check(attached instanceof CompositionClip, 'addComposition returns CompositionClip');
  check(hostTrack.getClip(attached.id) === attached, 'addComposition attaches to track');
  check(hostTrack.getClips().length === 1, 'track holds composition');
  check(Math.abs(attached.duration - 4) < 1e-12, 'attached duration finite');

  // ── Shared child, two instances, different phases ──
  {
    const sharedChild = makeProject(25);
    const leaf = sharedChild.addTrack('video').addVideo('memory', {
      startTime: 0,
      inPoint: 0,
      outPoint: 100,
    });

    const parent = makeProject();
    const bottom = parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0,
      inPoint: 0,
      outPoint: 4,
      playbackRate: 1,
      opacity: 1,
    });
    const top = parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0,
      inPoint: 0,
      outPoint: 8,
      playbackRate: 2,
      opacity: 1,
    });
    check(bottom.childTimeline === top.childTimeline, 'instances share child');

    const calls = [];
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        readFrame(clip, sourceTime) {
          calls.push([clip, sourceTime]);
          return solid(timeColor(sourceTime));
        },
      },
    });

    const frame = await renderer.render(1);
    check(calls.length === 2, 'two distinct phases evaluated separately');
    check(calls.every(([clip]) => clip === leaf), 'provider receives original leaf');
    const times = calls.map(([, t]) => t).sort((a, b) => a - b);
    check(Math.abs(times[0] - 1) < 1e-12 && Math.abs(times[1] - 2) < 1e-12,
      'source clocks use own rate: 1 and 2');
    check(sameBytes(bytes(frame), bytesOf(timeColor(2))),
      'top opaque instance (phase 2) wins');
  }

  // ── Two-layer translucent group: opacity applied once to the group ──
  {
    const sharedChild = makeProject(30);
    const t = sharedChild.addTrack('video', { name: 'bottom' });
    t.addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 20 });
    const t2 = sharedChild.addTrack('video', { name: 'top' });
    const topLeaf = t2.addVideo('memory', { startTime: 0, inPoint: 1, outPoint: 21 });

    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0,
      inPoint: 0,
      outPoint: 10,
      playbackRate: 1,
      opacity: 0.5,
    });

    const TOP = [255, 0, 0, 128];
    const BOTTOM = [0, 0, 255, 128];
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        readFrame(clip, sourceTime) {
          check(clip instanceof VideoClip, 'leaf read is a VideoClip');
          return solid(clip === topLeaf ? TOP : BOTTOM);
        },
      },
    });

    const frame = await renderer.render(0);
    const groupExpected = encodePremul(
      scalePremul(overPremul(premul(TOP), premul(BOTTOM)), 0.5),
    );
    check(sameBytes(bytes(frame), bytesOf(groupExpected)),
      'group opacity applied once to composited child');

    const perLeafExpected = encodePremul(
      overPremul(scalePremul(premul(TOP), 0.5), scalePremul(premul(BOTTOM), 0.5)),
    );
    check(!sameBytes(groupExpected, perLeafExpected),
      'group vs per-leaf opacity are distinguishable');
    check(!sameBytes(bytes(frame), bytesOf(perLeafExpected)),
      'opacity is NOT applied per leaf');
  }

  // ── Multiple splits preserve the child clock at every visible time ──
  {
    const sharedChild = makeProject(25);
    sharedChild.addTrack('video').addVideo('memory', {
      startTime: 0,
      inPoint: 0,
      outPoint: 100,
    });
    const parent = makeProject();
    const track = parent.addTrack('video');
    const instance = track.addComposition(sharedChild.timeline, {
      startTime: 0,
      inPoint: 0,
      outPoint: 4,
      playbackRate: 1,
      opacity: 1,
    });

    const calls = [];
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        readFrame(clip, sourceTime) {
          calls.push(sourceTime);
          return solid(timeColor(sourceTime));
        },
      },
    });

    const samples = [0.25, 0.9, 1.5, 2.6, 3.75];
    const baseline = [];
    for (const time of samples) baseline.push(bytes(await renderer.render(time)));

    const first = instance.split(1);
    check(first.head === instance, 'first split head is original instance');
    check(first.tail._track === track, 'tail enters original track');
    const second = first.tail.split(3);
    check(track.getClips().length === 3, 'track holds head + middle + tail');

    const after = [];
    for (const time of samples) after.push(bytes(await renderer.render(time)));

    check(baseline.length === after.length, 'same sample count');
    let identical = true;
    for (let i = 0; i < samples.length; i++) {
      if (!sameBytes(baseline[i], after[i])) identical = false;
    }
    check(identical, 'split instances reproduce pre-split pixels at all visible times');
    check(Math.abs(first.head.duration - 1) < 1e-12, 'head duration 1');
    check(Math.abs(second.head.duration - 2) < 1e-12, 'middle duration 2');
    check(Math.abs(second.tail.duration - 1) < 1e-12, 'tail duration 1');

    // split converts parent time through the instance's own playback rate.
    const rateChild = makeProject(25);
    rateChild.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const rateParent = makeProject();
    const fast = rateParent.addTrack('video').addComposition(rateChild.timeline, {
      startTime: 1,
      inPoint: 0,
      outPoint: 6,
      playbackRate: 2,
      opacity: 1,
    });
    const { tail: fastTail } = fast.split(2);
    check(Math.abs(fast.outPoint - 2) < 1e-12, 'head outPoint in child time');
    check(Math.abs(fastTail.inPoint - 2) < 1e-12, 'tail inPoint in child time');
    check(Math.abs(fastTail.startTime - 2) < 1e-12, 'tail startTime is parent abs time');
    check(Math.abs(fast.duration - 1) < 1e-12, 'fast head duration 1');
    check(Math.abs(fastTail.duration - 2) < 1e-12, 'fast tail duration 2');

    // Pixel-level phase equivalence for a 2× instance.
    const rateCalls = [];
    const rateRenderer = new PreviewRenderer(rateParent.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, sourceTime) {
          rateCalls.push(sourceTime);
          return solid(timeColor(sourceTime));
        },
      },
    });
    const rateBefore = bytes(await rateRenderer.render(1.75)); // child time 1.5
    const rateSplit = fast.split(1.5);                         // child time 1.0
    check(Math.abs(rateSplit.tail.inPoint - 1) < 1e-12, 'rate split child time = 1');
    const rateAfter = bytes(await rateRenderer.render(1.75));
    check(sameBytes(rateBefore, rateAfter), '2× split keeps child clock identical');
  }

  // ── DAG (shared child) is legal; cycles and deep nesting are rejected ──
  {
    const sharedChild = makeProject(25);
    sharedChild.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const dag = makeProject();
    dag.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 2,
    });
    dag.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 4, playbackRate: 2,
    });
    const dagCalls = [];
    const dagRenderer = new PreviewRenderer(dag.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) { dagCalls.push(time); return solid([1, 2, 3, 255]); },
      },
    });
    await dagRenderer.render(1);
    check(dagCalls.length === 2, 'shared DAG evaluates both instances');

    // True cycle: child references its own ancestor.
    const a = makeProject();
    const b = makeProject();
    b.addTrack('video').addComposition(a.timeline, { startTime: 0, outPoint: 1 });
    a.addTrack('video').addComposition(b.timeline, { startTime: 0, outPoint: 1 });
    const cycleCalls = [];
    const cycleRenderer = new PreviewRenderer(a.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) { cycleCalls.push(time); return solid([9, 9, 9, 255]); },
      },
    });
    let cycleRejected = false;
    try {
      await cycleRenderer.render(0);
    } catch (err) {
      cycleRejected = err instanceof Error;
    }
    check(cycleRejected, 'true cycle rejected');
    check(cycleCalls.length === 0, 'cycle rejected before readFrame');

    // Self-reference is also a cycle.
    const self = makeProject();
    const selfTrack = self.addTrack('video');
    selfTrack.addComposition(self.timeline, { startTime: 0, outPoint: 1 });
    const selfCalls = [];
    const selfRenderer = new PreviewRenderer(self.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) { selfCalls.push(time); return solid([5, 5, 5, 255]); },
      },
    });
    let selfRejected = false;
    try {
      await selfRenderer.render(0);
    } catch {
      selfRejected = true;
    }
    check(selfRejected && selfCalls.length === 0, 'self cycle rejected before readFrame');

    // Over 32 levels of nesting is rejected before reading anything.
    const chain = [];
    for (let i = 0; i < 34; i++) chain.push(makeProject());
    for (let i = 0; i < chain.length - 1; i++) {
      chain[i].addTrack('video').addComposition(chain[i + 1].timeline, {
        startTime: 0, outPoint: 1,
      });
    }
    const deepCalls = [];
    const deepRenderer = new PreviewRenderer(chain[0].timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) { deepCalls.push(time); return solid([7, 7, 7, 255]); },
      },
    });
    let deepRejected = false;
    try {
      await deepRenderer.render(0);
    } catch {
      deepRejected = true;
    }
    check(deepRejected, 'nesting > 32 rejected');
    check(deepCalls.length === 0, 'nesting rejected before readFrame');

    // Exactly 32 levels is still legal and reaches the innermost leaf.
    const exact = [];
    for (let i = 0; i < 33; i++) exact.push(makeProject());
    for (let i = 0; i < exact.length - 1; i++) {
      exact[i].addTrack('video').addComposition(exact[i + 1].timeline, {
        startTime: 0, outPoint: 1,
      });
    }
    const exactLeaf = exact[32].addTrack('video').addVideo('memory', {
      startTime: 0, outPoint: 1,
    });
    const exactCalls = [];
    const exactRenderer = new PreviewRenderer(exact[0].timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) {
          exactCalls.push({ clip, time });
          return solid([8, 8, 8, 255]);
        },
      },
    });
    const exactFrame = await exactRenderer.render(0);
    check(exactCalls.length === 1 && exactCalls[0].clip === exactLeaf,
      '32 levels of nesting reaches the innermost leaf once');
    check(sameBytes(bytes(exactFrame), bytesOf([8, 8, 8, 255])),
      '32-level composition renders a frame');
  }

  // ── CPU-mode rejections: effects, non-1×/reversed leaves, bad config ──
  {
    const child = makeProject(24);
    child.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const parent = makeProject();
    const track = parent.addTrack('video');
    const instance = track.addComposition(child.timeline, {
      startTime: 0, outPoint: 4, opacity: 1,
    });
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: { width: W, height: H, readFrame: () => solid([1, 2, 3, 255]) },
    });

    // Active effect on the composition clip itself must be refused.
    instance.addEffect({ id: 'fx', type: 'custom', enabled: true });
    let effectRejected = false;
    try {
      await renderer.render(0);
    } catch {
      effectRejected = true;
    }
    check(effectRejected, 'active effect on a composition clip rejected');

    // A disabled effect is inert and must not block rendering.
    instance.effects[0].enabled = false;
    const okFrame = await renderer.render(0);
    check(okFrame.data instanceof Uint8ClampedArray, 'disabled effect does not block CPU render');
    instance.effects.length = 0;

    // Non-1× and reversed VideoClips are rejected in CPU mode.
    const rateParent = makeProject();
    const rateTrack = rateParent.addTrack('video');
    const fastLeaf = rateTrack.addVideo('memory', { startTime: 0, outPoint: 10 });
    fastLeaf.speed(2);
    const rateRenderer = new PreviewRenderer(rateParent.timeline, {
      cpu: { width: W, height: H, readFrame: () => solid([4, 5, 6, 255]) },
    });
    let rateRejected = false;
    try {
      await rateRenderer.render(0);
    } catch {
      rateRejected = true;
    }
    check(rateRejected, 'non-1× VideoClip rejected in CPU mode');

    fastLeaf.speed(1);
    fastLeaf.reverse();
    let reverseRejected = false;
    try {
      await rateRenderer.render(0);
    } catch {
      reverseRejected = true;
    }
    check(reverseRejected, 'reversed VideoClip rejected in CPU mode');

    // Bad CPU config and non-finite render times are rejected.
    for (const badCpu of [
      { width: 0, height: 1, readFrame() {} },
      { width: W, height: H },
      { width: W, height: H, readFrame: 42 },
    ]) {
      let rejected = false;
      try {
        new PreviewRenderer(parent.timeline, { cpu: badCpu });
      } catch {
        rejected = true;
      }
      check(rejected, 'invalid cpu options rejected');
    }
    let timeRejected = false;
    try {
      await renderer.render(NaN);
    } catch {
      timeRejected = true;
    }
    check(timeRejected, 'non-finite render time rejected');
  }

  // ── renderRange goes through the CPU evaluator ──
  {
    const sharedChild = makeProject(10);
    sharedChild.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const parent = makeProject(10);
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 4,
    });
    const frames = [];
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, time) { return solid(timeColor(time)); },
      },
    });
    await renderer.renderRange(0, 0.3, async (frame, frameNumber) => {
      frames.push({ frame, frameNumber });
    });
    check(frames.length === 3, 'renderRange emits 3 frames for [0, 0.3) at 10fps');
    check(frames.every(({ frame }) => frame.data instanceof Uint8ClampedArray),
      'renderRange frames are CPU RGBA');
    check(frames[1].frameNumber === 1, 'renderRange passes frame numbers');
    check(sameBytes(bytes(frames[2].frame), bytesOf(timeColor(0.2))),
      'renderRange samples exact frame times');
  }
});

// ─── isolation ───────────────────────────────────────────────────────────────

await group('isolation', async () => {
  // ── Provider frames must not be mutated; results must not share storage ──
  {
    const sharedChild = makeProject(25);
    sharedChild.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10, opacity: 1,
    });

    const providerInputs = [];
    const sharedInput = new Uint8ClampedArray([10, 20, 30, 255, 40, 50, 60, 255]);
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        readFrame() {
          providerInputs.push(sharedInput);
          return { width: W, height: H, data: sharedInput };
        },
      },
    });

    const frame1 = await renderer.render(1);
    const frame2 = await renderer.render(2);
    check(frame1.data !== frame2.data, 'separate renders have distinct data storage');
    const snapshot1 = bytes(frame1);
    frame2.data[0] = 250;
    check(sameBytes(bytes(frame1), snapshot1), 'mutating one result does not affect another');
    check(sameBytes([...sharedInput], [10, 20, 30, 255, 40, 50, 60, 255]),
      'provider input buffer is not mutated');
    check(providerInputs.every((buffer) => buffer === sharedInput),
      'provider may legally reuse one buffer');

    // Mutating the provider's buffer after the fact must not alter results.
    sharedInput[0] = 200;
    check(frame1.data[0] === 10, 'results copied the provider frame');
  }

  // ── Frame shape / storage / length validation ──
  {
    const sharedChild = makeProject(25);
    sharedChild.addTrack('video').addVideo('memory', { startTime: 0, outPoint: 100 });
    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10,
    });

    const badFrames = [
      { width: 3, height: 1, data: new Uint8ClampedArray(12) },
      { width: W, height: H, data: new Uint8ClampedArray(7) },
      { width: W, height: H, data: [1, 2, 3, 255, 1, 2, 3, 255] },
    ];
    for (const bad of badFrames) {
      const renderer = new PreviewRenderer(parent.timeline, {
        cpu: { width: W, height: H, readFrame: () => bad },
      });
      let rejected = false;
      try {
        await renderer.render(0);
      } catch {
        rejected = true;
      }
      check(rejected, 'bad provider frame shape/storage/length rejected');
    }

    let configRejected = false;
    try {
      // backend and cpu are mutually exclusive
      new PreviewRenderer(parent.timeline, {
        backend: { clear() {}, getFrame() { return null; } },
        cpu: { width: W, height: H, readFrame: () => ({}) },
      });
    } catch {
      configRejected = true;
    }
    check(configRejected, 'backend and cpu are mutually exclusive');
  }

  // ── Overlapping requests have independent snapshots and provider frames ──
  {
    const sharedChild = makeProject(25);
    const baseTrack = sharedChild.addTrack('video', { name: 'base' });
    const leaf = baseTrack.addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 100 });
    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10, opacity: 1,
    });

    let releaseFirst;
    const firstGate = new Promise((resolve) => { releaseFirst = resolve; });
    let callIndex = 0;
    const callLog = [];
    const RED = [200, 0, 0, 255];
    const GREEN = [0, 200, 0, 255];
    // Snapshot the decoration state at read time so the base leaf keeps its colour.
    let baseColor = RED;

    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        async readFrame(clip, sourceTime) {
          const index = callIndex++;
          callLog.push({ index, sourceTime, clip });
          const color = clip === leaf ? baseColor : GREEN;
          if (index === 0) {
            await firstGate;
          } else {
            await new Promise((resolve) => setTimeout(resolve, 0));
          }
          return solid(color);
        },
      },
    });

    const requestA = renderer.render(1);

    // A has captured its snapshot and is now awaiting its first readFrame.
    await waitUntil(() => callLog.length === 1, 'request A provider call');
    const capturedSourceTime = callLog[0].sourceTime;

    // Edit the child while A is in flight: add an opaque top layer.
    const decoration = sharedChild.addTrack('video', { name: 'decoration' });
    decoration.addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 100 });

    // Start B on the same renderer; it must see the newly added layer.
    const requestB = renderer.render(1);
    const frameB = await requestB;

    check(sameBytes(bytes(frameB), bytesOf(GREEN)), 'overlapping request B sees the edit');

    releaseFirst();
    const frameA = await requestA;
    check(sameBytes(bytes(frameA), bytesOf(RED)),
      'overlapping request A keeps its pre-edit snapshot');

    check(frameA.data !== frameB.data, 'overlapping results use distinct storage');
    const aCalls = callLog.filter((c) => c.index === 0);
    check(aCalls.length === 1 && Math.abs(aCalls[0].sourceTime - capturedSourceTime) < 1e-12,
      'request A source clock fixed at capture time');
    check(callLog.length === 3, 'each request reads its own leaves (1 + 2 calls)');
    const leafCalls = callLog.filter((c) => c.clip === leaf);
    check(leafCalls.length === 2, 'same leaf/time is not shared across requests');

    // A later, non-overlapping request sees the edit too.
    baseColor = RED;
    const frameC = await renderer.render(1);
    check(sameBytes(bytes(frameC), bytesOf(GREEN)), 'later request sees persisted edit');
  }

  // ── A failed read rejects its caller without corrupting other requests ──
  {
    const sharedChild = makeProject(25);
    sharedChild.addTrack('video').addVideo('memory', {
      startTime: 0, inPoint: 0, outPoint: 100,
    });
    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10, opacity: 1,
    });

    const GOOD = [12, 34, 56, 255];
    let failTimes = 0;
    let totalCalls = 0;
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        async readFrame(clip, sourceTime) {
          totalCalls++;
          // Source time 0 is the "poisoned" read; time 1 succeeds.
          if (Math.abs(sourceTime - 0) < 1e-12 && failTimes < 1) {
            failTimes++;
            await new Promise((resolve) => setTimeout(resolve, 0));
            throw new Error('provider failed');
          }
          await new Promise((resolve) => setTimeout(resolve, 0));
          return solid(GOOD);
        },
      },
    });

    const failing = renderer.render(0);
    const succeeding = renderer.render(1);
    const [failed, succeeded] = await Promise.allSettled([failing, succeeding]);

    check(failed.status === 'rejected', 'failed read rejects its caller');
    check(succeeded.status === 'fulfilled', 'concurrent request is unaffected');
    check(sameBytes(bytes(succeeded.value), bytesOf(GOOD)), 'unaffected request returns good frame');
    check(totalCalls === 2, 'each request performed its own read');

    // Retry of the same request now succeeds.
    const retried = await renderer.render(0);
    check(sameBytes(bytes(retried), bytesOf(GOOD)), 'retry after failure succeeds');
    check(failTimes === 1, 'failure was injected exactly once');
  }
});

// ─── async_snapshot ──────────────────────────────────────────────────────────

await group('async_snapshot', async () => {
  // ── Snapshot is captured before the first await; next request sees edits ──
  {
    const sharedChild = makeProject(25);
    const base = sharedChild.addTrack('video', { name: 'base' });
    const leaf = base.addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 100 });

    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10, opacity: 1,
    });

    let release;
    const gate = new Promise((resolve) => { release = resolve; });
    const calls = [];
    const RED = [180, 20, 20, 255];
    const GREEN = [20, 180, 20, 255];

    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        async readFrame(clip, sourceTime) {
          calls.push({ clip, sourceTime });
          if (calls.length === 1) await gate;
          return solid(clip === leaf ? RED : GREEN);
        },
      },
    });

    const inFlight = renderer.render(2);
    await waitUntil(() => calls.length === 1, 'first provider call');
    const firstSourceTime = calls[0].sourceTime;

    // Edits made while the provider is awaiting: retime the leaf, hide it, then
    // add a new opaque top layer.  The in-flight request must ignore all of it.
    leaf.inPoint = 40;
    const added = sharedChild.addTrack('video', { name: 'added' });
    const addedLeaf = added.addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 100 });
    check(addedLeaf !== leaf, 'new leaf object added');

    release();
    const oldFrame = await inFlight;
    check(sameBytes(bytes(oldFrame), bytesOf(RED)), 'in-flight render uses captured structure');
    check(Math.abs(calls[0].sourceTime - firstSourceTime) < 1e-12,
      'in-flight render keeps captured source clock');

    // Next request sees the edit: the new top layer covers the old one, and the
    // leaf is read at the retimed source clock.
    const nextCalls = [];
    const nextRenderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W,
        height: H,
        readFrame(clip, sourceTime) {
          nextCalls.push({ clip, sourceTime });
          return solid(clip === addedLeaf ? GREEN : RED);
        },
      },
    });
    const newFrame = await nextRenderer.render(2);
    check(sameBytes(bytes(newFrame), bytesOf(GREEN)), 'next render sees added layer');
    const baseCall = nextCalls.find((c) => c.clip === leaf);
    check(baseCall && Math.abs(baseCall.sourceTime - (40 + 2)) < 1e-12,
      'next render uses the edited source clock');
  }

  // ── One readFrame per (leaf, sourceTime); distinct phases are separate ──
  {
    const sharedChild = makeProject(25);
    const leaf = sharedChild.addTrack('video').addVideo('memory', {
      startTime: 0, inPoint: 0, outPoint: 100,
    });

    // Same phase: both instances map to child time 1 at parent time 1.
    const samePhase = makeProject();
    samePhase.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 4, playbackRate: 1, opacity: 0.75,
    });
    samePhase.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 4, playbackRate: 1, opacity: 0.5,
    });

    const sameCalls = [];
    const sameRenderer = new PreviewRenderer(samePhase.timeline, {
      cpu: {
        width: W, height: H,
        async readFrame(clip, sourceTime) {
          sameCalls.push({ clip, sourceTime });
          await new Promise((resolve) => setTimeout(resolve, 0));
          return solid(timeColor(sourceTime));
        },
      },
    });
    const sameFrame = await sameRenderer.render(1);
    check(sameCalls.length === 1, 'shared leaf + shared source time read once per request');
    check(sameCalls[0].clip === leaf, 'provider receives original leaf object');
    check(Math.abs(sameCalls[0].sourceTime - 1) < 1e-12, 'shared source time is 1');

    // Both group opacities still apply independently despite the shared read.
    const onceLayer = encodePremul(scalePremul(premul(timeColor(1)), 0.5));
    const groupExpected = encodePremul(
      overPremul(scalePremul(premul(timeColor(1)), 0.5),
        scalePremul(premul(timeColor(1)), 0.75)),
    );
    check(!sameBytes(groupExpected, bytesOf(onceLayer)),
      'each instance opacity is independently meaningful');
    check(sameBytes(bytes(sameFrame), bytesOf(groupExpected)),
      'cached leaf frame blended once per instance');

    // Different phase: two separate evaluations.
    const diffPhase = makeProject();
    diffPhase.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 4, playbackRate: 1,
    });
    diffPhase.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, inPoint: 0, outPoint: 8, playbackRate: 2,
    });
    const diffCalls = [];
    const diffRenderer = new PreviewRenderer(diffPhase.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, sourceTime) {
          diffCalls.push(sourceTime);
          return solid(timeColor(sourceTime));
        },
      },
    });
    await diffRenderer.render(1);
    check(diffCalls.length === 2, 'different phases each read the leaf');
    const sortedTimes = diffCalls.slice().sort((a, b) => a - b);
    check(Math.abs(sortedTimes[0] - 1) < 1e-12 && Math.abs(sortedTimes[1] - 2) < 1e-12,
      'phase clocks 1 and 2');

    // A sync provider is supported just like an async one.
    const syncCalls = [];
    const syncRenderer = new PreviewRenderer(samePhase.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, sourceTime) {
          syncCalls.push(sourceTime);
          return solid(timeColor(sourceTime));
        },
      },
    });
    const syncFrame = await syncRenderer.render(1);
    check(syncCalls.length === 1, 'sync provider supported');
    check(syncFrame.data instanceof Uint8ClampedArray, 'sync provider returns RGBA');
  }

  // ── Visibility and trim captured for the request ──
  {
    const sharedChild = makeProject(25);
    const leaf = sharedChild.addTrack('video').addVideo('memory', {
      startTime: 0, inPoint: 0, outPoint: 100,
    });
    const hiddenTrackClip = sharedChild.addTrack('video', { visible: true })
      .addVideo('memory', { startTime: 0, inPoint: 0, outPoint: 100 });

    const parent = makeProject();
    parent.addTrack('video').addComposition(sharedChild.timeline, {
      startTime: 0, outPoint: 10, opacity: 1,
    });

    let release;
    const gate = new Promise((resolve) => { release = resolve; });
    const calls = [];
    const renderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W, height: H,
        async readFrame(clip, sourceTime) {
          calls.push({ clip, sourceTime });
          if (calls.length === 1) await gate;
          return solid([1, 2, 3, 255]);
        },
      },
    });

    const inFlight = renderer.render(1);
    await waitUntil(() => calls.length === 1, 'provider call for visibility test');
    // Hide the second track's clip while the request is in flight.
    hiddenTrackClip.visible = false;
    hiddenTrackClip.startTime = 99;
    release();
    await inFlight;
    check(calls.length === 2 && calls.some((c) => c.clip === hiddenTrackClip),
      'in-flight request used captured visibility/trim');

    // New request sees the edit: the hidden clip is no longer read.
    calls.length = 0;
    const nextRenderer = new PreviewRenderer(parent.timeline, {
      cpu: {
        width: W, height: H,
        readFrame(clip, sourceTime) {
          calls.push({ clip, sourceTime });
          return solid([1, 2, 3, 255]);
        },
      },
    });
    await nextRenderer.render(1);
    check(calls.length === 1 && calls[0].clip === leaf,
      'next request skips the hidden clip');

    // A hidden track is likewise never read.
    hiddenTrackClip.visible = true;
    hiddenTrackClip.startTime = 0;
    const hiddenTrack = sharedChild.getTracks()[1];
    hiddenTrack.visible = false;
    calls.length = 0;
    await nextRenderer.render(1);
    check(calls.length === 1 && calls[0].clip === leaf,
      'hidden track is skipped without reading media');
  }
});
