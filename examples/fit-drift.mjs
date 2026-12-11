// 荧光衰减拟合复现：同一批测量，只换时间单位、信号量纲、测量误差或起点。
// 用法：npm run tsc && node examples/fit-drift.mjs
/* eslint-disable no-console */
import { levenbergMarquardt } from '../lib/index.js';

function lcg(seed) {
  let s = seed >>> 0;
  return () => {
    s = (Math.imul(s, 1664525) + 1013904223) >>> 0;
    return (s + 0.5) / 4294967296;
  };
}
const rand = lcg(12345);
const noise = () =>
  Math.sqrt(-2 * Math.log(rand())) * Math.cos(2 * Math.PI * rand());

const decay =
  ([amplitude, rate, offset]) =>
  (t) =>
    amplitude * Math.exp(-rate * t) + offset;
const decayGradient =
  ([amplitude, rate]) =>
  (t) => {
    const e = Math.exp(-rate * t);
    return [e, -amplitude * t * e, 1];
  };

const seconds = Array.from({ length: 150 }, (_, i) => (8 * i) / 149);
const signal = seconds.map((t) => decay([2.7, 0.85, 0.4])(t) + 0.03 * noise());

let calls = 0;
const counted = (make) => (p) => {
  const f = make(p);
  return (x) => {
    calls++;
    return f(x);
  };
};

function fit(label, x, y, options, toSeconds = (p) => p) {
  calls = 0;
  const result = levenbergMarquardt({ x, y }, counted(decay), {
    jacobianFunction: counted(decayGradient),
    ...options,
  });
  const p = toSeconds(result.parameterValues);
  console.log(
    `${label.padEnd(34)} A=${p[0].toPrecision(9)} k=${p[1].toPrecision(9)} C=${p[2].toPrecision(9)}  iterations=${result.iterations} calls=${calls}`,
  );
}

fit('seconds', seconds, signal, { initialValues: [2, 0.5, 0] });
fit(
  'milliseconds',
  seconds.map((t) => t * 1000),
  signal,
  { initialValues: [2, 0.0005, 0] },
  ([a, k, c]) => [a, k * 1000, c],
);
fit(
  'signal in counts (x5000)',
  seconds,
  signal.map((v) => v * 5000),
  { initialValues: [10000, 0.5, 0] },
  ([a, k, c]) => [a / 5000, k, c / 5000],
);
fit('uniform weights 1/0.03', seconds, signal, {
  initialValues: [2, 0.5, 0],
  weights: 1 / 0.03,
});
fit('start from k=3', seconds, signal, { initialValues: [2, 3, 0] });
