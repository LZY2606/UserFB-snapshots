import assert from "node:assert/strict";
import { describe, it } from "node:test";
import * as Random from "random-js";

const random = new Random.Random(Random.MersenneTwister19937.seed(0));

import * as ss from "../index.js";

function rng() {
    return random.real(0, 1);
}

// Small deterministic generator, independent of random-js, so tests can prove
// results stay identical across different random sources.
function seededRandom(seed) {
    let state = seed | 0;
    return function () {
        state |= 0;
        state = (state + 0x6d2b79f5) | 0;
        let t = Math.imul(state ^ (state >>> 15), 1 | state);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
}

const control = [2, 5, 3, 6, 7, 2, 5];
const treatment = [20, 5, 13, 12, 7, 2, 2];
// C(14, 7) = 3432 distinct splits: enough k enumerates the whole distribution.
const exactControlP = 460 / 3432;

describe("permutation test", function () {
    it("P-value of identical distributions being different should be 1", function () {
        assert.equal(
            ss.permutationTest([2, 2, 2, 2, 2], [2, 2, 2, 2, 2]),
            1,
            undefined,
            rng
        );
    });
    it("P-value of distribution less than itself should be 1", function () {
        assert.equal(
            ss.permutationTest(
                [2, 2, 2, 2, 2],
                [2, 2, 2, 2, 2],
                "greater",
                undefined,
                rng
            ),
            1
        );
    });
    it("P-value of small sample greater than large sample should be near 0 but never 0", function () {
        const p = ss.permutationTest(
            [1, 1, 1, 1, 1, 1, 1, 1, 1, 1],
            [
                99999, 99999, 99999, 99999, 99999, 99999, 99999, 99999, 99999,
                99999
            ],
            "less",
            undefined,
            rng
        );
        assert.ok(p > 0);
        assert.ok(p < ss.epsilon);
    });

    it("permutationTest should throw error if wrong argument received", function () {
        assert.throws(function () {
            ss.permutationTest([1, 69, 420], [42, 42, 42], "one-tailed");
        });
    });

    it("handles samples of unequal length", function () {
        // Each permutation keeps the original group sizes (3 and 1). The
        // observed difference is mean([10, 10, 10]) - mean([0]) = 10, which a
        // permutation can match only when the single 0 lands in the second
        // group, one quarter of the time. Splitting the pool in half instead
        // compared this against 2-vs-2 permutations, whose mean difference can
        // never reach 10, so the p-value collapsed to 0.
        const seeded = new Random.Random(Random.MersenneTwister19937.seed(42));
        const p = ss.permutationTest([10, 10, 10], [0], "two_side", 10000, () =>
            seeded.real(0, 1)
        );
        assert.ok(Math.abs(p - 0.25) < 0.05);
    });

    it("is exact and deterministic when k covers every split", function () {
        const p = ss.permutationTest(control, treatment, "two_side", 3432);
        assert.equal(p, exactControlP);

        // Same answer for any k past the number of splits, with any random
        // source, and with no random source at all.
        assert.equal(
            ss.permutationTest(
                control,
                treatment,
                "two_side",
                3432,
                seededRandom(1)
            ),
            exactControlP
        );
        assert.equal(
            ss.permutationTest(
                control,
                treatment,
                "two_side",
                5000,
                seededRandom(2)
            ),
            exactControlP
        );
        assert.equal(
            ss.permutationTest(control, treatment, "two_side", 1e9, undefined),
            exactControlP
        );
    });

    it("does not consume the random source when enumerating exactly", function () {
        let calls = 0;
        const randomSource = function () {
            calls += 1;
            return 0.5;
        };
        const p = ss.permutationTest(
            control,
            treatment,
            "two_side",
            3432,
            randomSource
        );
        assert.equal(p, exactControlP);
        assert.equal(calls, 0);
    });

    it("matches the exact p-value for the documented example in one and two tails", function () {
        assert.equal(
            ss.permutationTest(control, treatment, "greater", 3432),
            3256 / 3432
        );
        assert.equal(
            ss.permutationTest(control, treatment, "less", 3432),
            230 / 3432
        );
    });

    it("keeps the same p-value after a change of units or a shift", function () {
        const oldStars = [3, 4, 1, 5, 1, 1, 2, 4, 2, 1, 2, 4];
        const newStars = [
            2, 1, 3, 4, 3, 2, 3, 4, 2, 4, 5, 3, 2, 5, 2, 3, 4, 2, 2, 2
        ];
        for (const k of [10, 10000]) {
            const base = ss.permutationTest(
                oldStars,
                newStars,
                "two_side",
                k,
                seededRandom(7)
            );
            for (const [scale, offset] of [
                [1, 0],
                [10, 0],
                [0.1, 0],
                [0.01, 100],
                [0.001, 100],
                [1, 1000000000],
                [0.01, 1000000000],
                [1, -1000000000],
                [1000, -1000000000]
            ]) {
                const scaled = ss.permutationTest(
                    oldStars.map((value) => value * scale + offset),
                    newStars.map((value) => value * scale + offset),
                    "two_side",
                    k,
                    seededRandom(7)
                );
                assert.equal(
                    scaled,
                    base,
                    `scale ${scale}, offset ${offset}, k ${k}`
                );
            }
        }
    });

    it("is unchanged when the measurement direction is reversed", function () {
        const a = [1, 2, 1, 3, 2, 1, 2, 3, 1, 2];
        const b = [8, 9, 7, 9, 8, 9, 7, 8, 9, 8];
        for (const k of [10, 10000]) {
            const base = ss.permutationTest(
                a,
                b,
                "two_side",
                k,
                seededRandom(3)
            );
            assert.equal(
                ss.permutationTest(
                    a.map((v) => -v),
                    b.map((v) => -v),
                    "two_side",
                    k,
                    seededRandom(3)
                ),
                base
            );
            assert.equal(
                ss.permutationTest(b, a, "two_side", k, seededRandom(3)),
                base
            );
        }
    });

    it("treats greater(a, b) and less(b, a) as the same test", function () {
        const a = [1, 5, 2, 8, 3];
        const b = [9, 4, 7, 2, 6, 1];
        for (const k of [10, 10000]) {
            assert.equal(
                ss.permutationTest(a, b, "greater", k, seededRandom(11)),
                ss.permutationTest(b, a, "less", k, seededRandom(11))
            );
        }
    });

    it("gets the direction right for one-sided tests on separated groups", function () {
        const low = [1, 2, 1, 3, 2, 1, 2, 3, 1, 2];
        const high = [8, 9, 7, 9, 8, 9, 7, 8, 9, 8];
        assert.ok(ss.permutationTest(low, high, "less", 10000, rng) < 0.01);
        assert.equal(ss.permutationTest(low, high, "greater", 3432), 1);
        assert.ok(ss.permutationTest(low, high, "two_side", 10000, rng) < 0.01);
    });

    it("samples close to the exact p-value, including data with many ties", function () {
        const a = [1, 1, 2, 2, 3, 3];
        const b = [2, 2, 3, 3, 4, 4];
        const exact = ss.permutationTest(a, b, "two_side", 1e9);
        for (let seed = 1; seed <= 20; seed++) {
            const sampled = ss.permutationTest(
                a,
                b,
                "two_side",
                2000,
                seededRandom(seed)
            );
            assert.ok(
                Math.abs(sampled - exact) < 0.05,
                `seed ${seed}: ${sampled} vs ${exact}`
            );
        }
    });

    it("is not systematically anti-conservative when there is no effect", function () {
        // Two standard normal samples: the share of p <= 0.1 must stay near
        // the nominal 10%, including with very small k.
        for (const k of [10, 100, 10000]) {
            let significant = 0;
            const trials = 400;
            for (let trial = 0; trial < trials; trial++) {
                const source = seededRandom(1000 + trial);
                const normal = function () {
                    const u = 1 - source();
                    const v = source();
                    return (
                        Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v)
                    );
                };
                const a = Array.from({ length: 8 }, normal);
                const b = Array.from({ length: 8 }, normal);
                const p = ss.permutationTest(
                    a,
                    b,
                    "two_side",
                    k,
                    seededRandom(trial * 17 + k)
                );
                if (p <= 0.1) {
                    significant += 1;
                }
            }
            assert.ok(
                significant / trials <= 0.115,
                `k ${k}: ${significant}/${trials} significant`
            );
        }
    });

    it("never returns zero when sampling", function () {
        const low = [1, 2, 1, 3, 2, 1, 2, 3, 1, 2];
        const high = [8, 9, 7, 9, 8, 9, 7, 8, 9, 8];
        for (const k of [1, 2, 5, 10, 20]) {
            for (const alternative of ["two_side", "greater", "less"]) {
                for (let seed = 0; seed < 10; seed++) {
                    const p = ss.permutationTest(
                        low,
                        high,
                        alternative,
                        k,
                        seededRandom(seed)
                    );
                    assert.ok(p > 0, `k ${k}, ${alternative}, seed ${seed}`);
                }
            }
        }
    });
});
