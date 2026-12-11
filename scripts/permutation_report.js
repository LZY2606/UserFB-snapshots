// Quick report used when comparing two experiment arms with permutationTest.
// Run with: node scripts/permutation_report.js
import { performance } from "node:perf_hooks";
import { permutationTest } from "../index.js";

function seeded(a) {
    return function () {
        a |= 0;
        a = (a + 0x6d2b79f5) | 0;
        let t = Math.imul(a ^ (a >>> 15), 1 | a);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
}

const fmt = (p) => p.toFixed(4);

console.log("== documented example (control vs treatment, 7 vs 7) ==");
const control = [2, 5, 3, 6, 7, 2, 5];
const treatment = [20, 5, 13, 12, 7, 2, 2];
for (const s of [1, 2, 3]) {
    console.log(`  random source #${s}: p = ${fmt(permutationTest(control, treatment, "two_side", undefined, seeded(s)))}`);
}

console.log("== review scores, same data in different units, same random source ==");
const oldStars = [3, 4, 1, 5, 1, 1, 2, 4, 2, 1, 2, 4];
const newStars = [2, 1, 3, 4, 3, 2, 3, 4, 2, 4, 5, 3, 2, 5, 2, 3, 4, 2, 2, 2];
for (const [label, a, c] of [
    ["stars (1-5)", 1, 0],
    ["tenths of a point", 0.1, 0],
    ["percent of max + 100 offset", 0.01, 100]
]) {
    const p = permutationTest(
        oldStars.map((v) => a * v + c),
        newStars.map((v) => a * v + c),
        "two_side",
        10000,
        seeded(1)
    );
    console.log(`  ${label.padEnd(30)} p = ${fmt(p)}`);
}

console.log("== clearly separated small groups (10 vs 10) ==");
const low = [1, 2, 1, 3, 2, 1, 2, 3, 1, 2];
const high = [8, 9, 7, 9, 8, 9, 7, 8, 9, 8];
console.log(`  less:     p = ${fmt(permutationTest(low, high, "less", 10000, seeded(4)))}`);
console.log(`  two_side: p = ${fmt(permutationTest(low, high, "two_side", 10000, seeded(4)))}`);

console.log("== unbalanced arms (12 canary vs 1500 baseline latencies), 10000 permutations ==");
const r = seeded(9);
const canary = Array.from({ length: 12 }, () => 200 + r() * 40);
const baseline = Array.from({ length: 1500 }, () => 195 + r() * 40);
const t0 = performance.now();
const p = permutationTest(canary, baseline, "two_side", 10000, seeded(5));
console.log(`  p = ${fmt(p)}  elapsed ${(performance.now() - t0).toFixed(0)} ms`);
