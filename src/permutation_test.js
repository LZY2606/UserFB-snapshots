/**
 * Conducts a [permutation test](https://en.wikipedia.org/wiki/Resampling_(statistics)#Permutation_tests)
 * to determine if two data sets are *significantly* different from each other, using
 * the difference of means between the groups as the test statistic.
 * The function allows for the following hypotheses:
 * - two_side = Null hypothesis: the two distributions are equal.
 * - greater = Null hypothesis: observations from sampleX tend to be smaller than those from sampleY.
 * - less = Null hypothesis: observations from sampleX tend to be greater than those from sampleY.
 * [Learn more about one-tail vs two-tail tests.](https://en.wikipedia.org/wiki/One-_and_two-tailed_tests)
 *
 * When the requested number of permutations covers every way of splitting the
 * pooled observations into groups of the original sizes, the test is enumerated
 * exactly: the result is deterministic, does not depend on the random source,
 * and does not consume it. Otherwise the permutation distribution is sampled;
 * every permutation keeps the original group sizes and draws from the smaller
 * group, so badly unbalanced samples stay cheap.
 *
 * Comparisons are made on group sums. Data that lies on a common lattice
 * (scores, integer prices, anything with many repeated values) is mapped to
 * exact integers first, which makes the test exactly invariant under a change
 * of units, a shift of all observations, or a reversal of the measurement
 * direction, including shifts to magnitudes where ordinary floating point
 * arithmetic would blur the differences. Continuous data is normalized before
 * comparing, with a noise allowance proportional to the input magnitude.
 *
 * The sampled estimator adds one to both the extreme count and the number of
 * permutations. It therefore never returns zero and is never systematically
 * smaller than the exact p-value.
 *
 * @param {Array<number>} sampleX first dataset (e.g. treatment data)
 * @param {Array<number>} sampleY second dataset (e.g. control data)
 * @param {'two_side'|'greater'|'less'} [alternative='two_side'] alternative hypothesis
 * @param {number} k number of values in permutation distribution.
 * @param {Function} [randomSource=Math.random] an optional entropy source
 * @returns {number} p-value The probability of observing the difference between groups (as or more extreme than what we did), assuming the null hypothesis.
 *
 * @example
 * var control = [2, 5, 3, 6, 7, 2, 5];
 * var treatment = [20, 5, 13, 12, 7, 2, 2];
 * permutationTest(control, treatment); // ~0.1340
 */
function permutationTest(sampleX, sampleY, alternative, k, randomSource) {
    // Set default arguments
    if (k === undefined) {
        k = 10000;
    } else {
        k = Math.floor(k);
    }
    if (alternative === undefined) {
        alternative = "two_side";
    }
    if (
        alternative !== "two_side" &&
        alternative !== "greater" &&
        alternative !== "less"
    ) {
        throw new Error(
            "`alternative` must be either 'two_side', 'greater', or 'less'."
        );
    }
    if (k < 1) {
        k = 1;
    }
    // Keep `k` a safe integer so the exact-versus-sampled comparison below can
    // be done in integer arithmetic. Effectively infinite requests enumerate
    // every possible split anyway.
    if (!(k <= Number.MAX_SAFE_INTEGER)) {
        k = Number.MAX_SAFE_INTEGER;
    }

    const nx = sampleX.length;
    const ny = sampleY.length;
    if (nx === 0 || ny === 0) {
        throw new Error("mean requires at least one data point");
    }
    const n = nx + ny;

    // Pool the observations once. Every permutation is a relabelling of these
    // positions, so the pooled values are all we need.
    const pooled = new Float64Array(n);
    let min = Infinity;
    let max = -Infinity;
    for (let i = 0; i < nx; i++) {
        const value = sampleX[i];
        pooled[i] = value;
        if (value < min) min = value;
        if (value > max) max = value;
    }
    for (let i = 0; i < ny; i++) {
        const value = sampleY[i];
        pooled[nx + i] = value;
        if (value < min) min = value;
        if (value > max) max = value;
    }

    // A permutation is determined by which positions land in one of the
    // groups. Work with the smaller group: the number of distinct splits is
    // the same for either group, and the group sum orders the possible splits
    // the same way. This also keeps the sampling loop cheap for unbalanced
    // samples.
    const smallerIsX = nx <= ny;
    const groupSize = smallerIsX ? nx : ny;
    const otherSize = n - groupSize;
    const groupStart = smallerIsX ? 0 : nx;

    const lattice = findLattice(pooled, min, max, n);

    // The comparison is expressed through group sums. `direction` is +1 when
    // the smaller group is X, in which case the group sum grows with
    // meanX - meanY, and -1 when it is Y, where the roles of the means trade
    // places.
    const direction = smallerIsX ? 1 : -1;
    const twoSide = alternative === "two_side";
    const greaterMode = alternative === "greater";
    let values;
    let total;
    let observedSum;
    let observedMeasure;
    let isExtreme;
    // Constants for the inlined sampling comparison, set by the branch below.
    let integerSlope = 0;
    let integerConstant = 0;
    let observedNumerator = 0;
    let observedAbsolute = 0;
    let aboveCut = Infinity;
    let belowCut = -Infinity;
    let checkAbove = false;
    let checkBelow = false;

    if (lattice !== null) {
        values = lattice;
        total = 0;
        for (let i = 0; i < n; i++) {
            total += values[i];
        }
        observedSum = 0;
        for (let i = 0; i < groupSize; i++) {
            observedSum += values[groupStart + i];
        }

        /*
         * With integer values, meanX - meanY is
         *   direction * (n * sum - groupSize * total) / (groupSize * otherSize).
         * The denominator is positive and constant across permutations, so
         * the integer numerator alone orders every split, exactly and without
         * floating point error.
         */
        observedMeasure = direction * (n * observedSum - groupSize * total);
        isExtreme = function (sum) {
            const measure = direction * (n * sum - groupSize * total);
            if (twoSide) {
                const absolute = measure < 0 ? -measure : measure;
                const observedAbsoluteMeasure =
                    observedMeasure < 0 ? -observedMeasure : observedMeasure;
                return absolute >= observedAbsoluteMeasure;
            }
            if (greaterMode) {
                return measure >= observedMeasure;
            }
            return measure <= observedMeasure;
        };

        // Same comparison with the per-permutation work reduced to one multiply
        // and one compare, for the sampling loop.
        integerSlope = direction * n;
        integerConstant = direction * groupSize * total;
        observedNumerator = integerSlope * observedSum - integerConstant;
        observedAbsolute =
            observedNumerator < 0 ? -observedNumerator : observedNumerator;
    } else {
        // Continuous data: normalize to [0, 1] by removing location and
        // scale, so a change of units or a shift does not move the cut points
        // relative to the observations.
        values = new Float64Array(n);
        const range = max - min;
        for (let i = 0; i < n; i++) {
            values[i] = range > 0 ? (pooled[i] - min) / range : 0;
        }
        total = 0;
        for (let i = 0; i < n; i++) {
            total += values[i];
        }
        observedSum = 0;
        for (let i = 0; i < groupSize; i++) {
            observedSum += values[groupStart + i];
        }

        const coefficient = 1 / groupSize + 1 / otherSize;
        const offset = total / otherSize;
        const observedStatistic = coefficient * observedSum - offset;
        observedMeasure = observedStatistic;

        // The statistic is monotone in the group sum, so the extreme region is
        // a set of sums beyond fixed cut points. `greater` keeps sums above
        // the observed boundary for X and below it for Y; `less` is the
        // reverse; `two_side` keeps sums far from the centre either way.
        //
        // The tolerance absorbs floating point noise. Its second term grows
        // with the magnitude of the input: shifting data to a large offset
        // leaves rounding noise of order `epsilon * |offset|`, which after
        // normalization is that divided by the range. Exact integer
        // comparisons (the lattice path above) bypass this entirely wherever
        // the data supports them.
        const magnitude = Math.max(Math.abs(min), Math.abs(max));
        const tolerance =
            1e-12 * (Math.abs(observedStatistic) + 1) +
            (Number.EPSILON * magnitude * 8 * (n + 1)) /
                (range > 0 ? range : 1);
        const center = offset / coefficient;

        let aboveCutLocal = Infinity;
        let belowCutLocal = -Infinity;
        let checkAboveLocal = false;
        let checkBelowLocal = false;
        if (alternative === "two_side") {
            const deviation = Math.abs(observedStatistic) - tolerance;
            checkAboveLocal = true;
            checkBelowLocal = true;
            aboveCutLocal = center + deviation / coefficient;
            belowCutLocal = center - deviation / coefficient;
        } else if (alternative === "greater") {
            if (smallerIsX) {
                checkAboveLocal = true;
                aboveCutLocal =
                    center + (observedStatistic - tolerance) / coefficient;
            } else {
                checkBelowLocal = true;
                belowCutLocal =
                    center + (observedStatistic + tolerance) / coefficient;
            }
        } else {
            if (smallerIsX) {
                checkBelowLocal = true;
                belowCutLocal =
                    center + (observedStatistic + tolerance) / coefficient;
            } else {
                checkAboveLocal = true;
                aboveCutLocal =
                    center + (observedStatistic - tolerance) / coefficient;
            }
        }
        aboveCut = aboveCutLocal;
        belowCut = belowCutLocal;
        checkAbove = checkAboveLocal;
        checkBelow = checkBelowLocal;
        isExtreme = function (sum) {
            return (
                (checkAboveLocal && sum >= aboveCutLocal) ||
                (checkBelowLocal && sum <= belowCutLocal)
            );
        };
    }

    // If `k` is large enough to visit every group assignment, enumerate all of
    // them. The result is then exact and does not depend on the random source.
    // Use integer arithmetic for the count so the comparison with `k` cannot
    // be misled by floating point rounding.
    let numberOfSplits = 1n;
    let exceedsBudget = false;
    for (let i = 1; i <= groupSize; i++) {
        numberOfSplits =
            (numberOfSplits * BigInt(n - groupSize + i)) / BigInt(i);
        if (numberOfSplits > BigInt(k)) {
            exceedsBudget = true;
            break;
        }
    }

    if (!exceedsBudget) {
        // Walk through every combination of `groupSize` positions. The running
        // sum is updated in place while advancing the combination, so the
        // work is proportional to the number of splits rather than to their
        // number times the group size.
        const indices = new Int32Array(groupSize);
        for (let i = 0; i < groupSize; i++) {
            indices[i] = i;
        }
        let sum = 0;
        for (let i = 0; i < groupSize; i++) {
            sum += values[i];
        }

        let extreme = 0;
        while (true) {
            if (isExtreme(sum)) {
                extreme += 1;
            }

            let position = groupSize - 1;
            while (
                position >= 0 &&
                indices[position] === n - groupSize + position
            ) {
                position -= 1;
            }
            if (position < 0) {
                break;
            }

            for (let i = position; i < groupSize; i++) {
                sum -= values[indices[i]];
            }
            indices[position] += 1;
            for (let i = position; i < groupSize; i++) {
                if (i > position) {
                    indices[i] = indices[i - 1] + 1;
                }
                sum += values[indices[i]];
            }
        }

        // The observed assignment is one of the enumerated splits, so the
        // numerator is at least one and the exact p-value is never zero.
        return extreme / Number(numberOfSplits);
    }

    // Sampling. A partial Fisher-Yates shuffle of the smaller group costs
    // `groupSize` uniform draws instead of `n`, which is what makes badly
    // unbalanced samples fast. The caller's random source seeds an internal
    // generator so the same source keeps controlling the result while the
    // per-permutation cost stays low.
    if (randomSource === undefined) {
        randomSource = Math.random;
    }
    let seedX = (randomSource() * 4294967296) | 0;
    let seedY = (randomSource() * 4294967296) | 0;
    let seedZ = (randomSource() * 4294967296) | 0;
    let seedW = (randomSource() * 4294967296) | 0;
    // xorshift128 must not start from the all-zero state.
    if ((seedX | seedY | seedZ | seedW) === 0) {
        seedX = 1;
    }

    const positions = new Int32Array(n);
    for (let i = 0; i < n; i++) {
        positions[i] = i;
    }

    // Sort the pooled values into a canonical order before sampling. Sorting
    // does not change which group sums are possible, but it means the same
    // random source produces the same sequence of group assignments no matter
    // which sample the caller passed first, or how the observations were
    // ordered inside the two samples. That makes the sampled result symmetric
    // under swapping the groups.
    values.sort();

    let extreme = 0;
    if (lattice !== null) {
        // Integer data: compare the exact integer numerator. Keeping this
        // branch separate lets the engine stay on its integer path.
        for (let permutation = 0; permutation < k; permutation++) {
            let sum = 0;
            for (let i = 0; i < groupSize; i++) {
                const t = seedX ^ (seedX << 11);
                seedX = seedY;
                seedY = seedZ;
                seedZ = seedW;
                seedW = seedW ^ (seedW >>> 19) ^ (t ^ (t >>> 8));

                const uniform = (seedW >>> 0) / 4294967296;
                const j = i + ((uniform * (n - i)) | 0);
                const temporary = positions[i];
                positions[i] = positions[j];
                positions[j] = temporary;
                sum += values[positions[i]];
            }
            const numerator = integerSlope * sum - integerConstant;
            if (twoSide) {
                const absolute = numerator < 0 ? -numerator : numerator;
                if (absolute >= observedAbsolute) {
                    extreme += 1;
                }
            } else if (greaterMode) {
                if (numerator >= observedNumerator) {
                    extreme += 1;
                }
            } else if (numerator <= observedNumerator) {
                extreme += 1;
            }
        }
    } else {
        for (let permutation = 0; permutation < k; permutation++) {
            let sum = 0;
            for (let i = 0; i < groupSize; i++) {
                const t = seedX ^ (seedX << 11);
                seedX = seedY;
                seedY = seedZ;
                seedZ = seedW;
                seedW = seedW ^ (seedW >>> 19) ^ (t ^ (t >>> 8));

                const uniform = (seedW >>> 0) / 4294967296;
                const j = i + ((uniform * (n - i)) | 0);
                const temporary = positions[i];
                positions[i] = positions[j];
                positions[j] = temporary;
                sum += values[positions[i]];
            }
            if (
                (checkAbove && sum >= aboveCut) ||
                (checkBelow && sum <= belowCut)
            ) {
                extreme += 1;
            }
        }
    }

    // The sampling loop is written twice, once per comparison style, so the
    // inner iteration pays neither for a call nor for a mode branch. The two
    // copies differ only in the final test; keep them in sync.

    // Adding one to both counts makes the estimate conservative and keeps it
    // away from zero even when no sampled permutation was extreme.
    return (extreme + 1) / (k + 1);
}

/**
 * Detects whether the pooled observations lie on a common additive lattice
 * `min + step * integer`, coarse enough that the integer representatives can
 * be summed exactly. Returns those integers, or null when the data is
 * continuous.
 *
 * The smallest gap between observations is a multiple of the true step, so
 * candidate steps are that gap divided by a small integer. Each candidate is
 * refined by least squares and then validated against every observation. A
 * candidate is accepted only when all values sit within the input's own
 * rounding resolution of a multiple of the step, which continuous data
 * cannot satisfy. Working relative to the minimum and allowing for that
 * resolution means a rescaled or shifted encoding of the same discrete data
 * yields the same integers.
 *
 * @param {Float64Array} pooled observations
 * @param {number} min smallest observation
 * @param {number} max largest observation
 * @param {number} n number of observations
 * @returns {Float64Array|null} exact integer representatives
 */
function findLattice(pooled, min, max, n) {
    const range = max - min;
    if (!(range > 0) || !Number.isFinite(range) || !Number.isFinite(min)) {
        return null;
    }

    // The comparisons form `n * sum - groupSize * total`. Keeping every such
    // term below 2^52 makes all integer arithmetic exact.
    const maxInteger = Math.floor(4503599627370496 / (n * n));
    if (maxInteger < 1) {
        return null;
    }

    // Work relative to the minimum so a large common offset cancels exactly.
    // Subtracting the minimum leaves rounding error of at most about one unit
    // in the last place of the original magnitude; that is the finest
    // resolution the data can carry.
    const differences = new Float64Array(n);
    for (let i = 0; i < n; i++) {
        differences[i] = pooled[i] - min;
    }
    const resolution = Number.EPSILON * Math.max(Math.abs(min), Math.abs(max));
    if (!(resolution > 0)) {
        return null;
    }

    const sorted = differences.slice().sort();
    let gap = Infinity;
    for (let i = 1; i < n; i++) {
        const difference = sorted[i] - sorted[i - 1];
        if (difference > 0 && difference < gap) {
            gap = difference;
        }
    }
    // A gap at the resolution limit carries no lattice information.
    if (!(gap >= 2 * resolution)) {
        return null;
    }

    // Screen candidate steps on a spread-out subset first. Continuous data has
    // no common step, so every candidate is rejected here without touching all
    // `n` observations, which keeps the continuous path fast. Genuine lattice
    // data passes the screen and is then validated in full below.
    const sampleSize = Math.min(n, 48);
    const sample = new Int32Array(sampleSize);
    for (let i = 0; i < sampleSize; i++) {
        sample[i] = Math.floor((i * (n - 1)) / Math.max(1, sampleSize - 1));
    }

    // A true step is larger than the resolution, so it can only be the
    // smallest gap divided by a bounded integer.
    const candidates = Math.min(Math.floor(gap / (2 * resolution)), 64);
    for (let divisor = 1; divisor <= candidates; divisor++) {
        let step = gap / divisor;
        for (let iteration = 0; iteration < 3; iteration++) {
            let numerator = 0;
            let denominator = 0;
            let sane = true;
            for (let s = 0; s < sampleSize; s++) {
                const difference = differences[sample[s]];
                if (difference === 0) {
                    continue;
                }
                const index = Math.round(difference / step);
                if (!(index > 0) || index > maxInteger) {
                    sane = false;
                    break;
                }
                numerator += difference * index;
                denominator += index * index;
            }
            if (!sane || denominator === 0) {
                step = 0;
                break;
            }
            const refined = numerator / denominator;
            if (!(refined > 0) || !(range / refined <= maxInteger)) {
                step = 0;
                break;
            }
            if (refined === step) {
                break;
            }
            step = refined;
        }
        if (!(step > 0)) {
            continue;
        }

        // Every observation has to sit within the input's resolution of a
        // multiple of the step. This is the test that rejects continuous data:
        // with no common step, residuals are spread over the whole interval
        // between multiples instead of shrinking to the resolution.
        const inverse = 1 / step;
        const tolerance = Math.max(1e-9, (8 * resolution) / step);
        if (tolerance > 0.05) {
            continue;
        }
        let screened = true;
        for (let s = 0; s < sampleSize; s++) {
            const scaled = differences[sample[s]] * inverse;
            const index = Math.round(scaled);
            if (Math.abs(scaled - index) > tolerance) {
                screened = false;
                break;
            }
        }
        if (!screened) {
            continue;
        }

        const integers = new Float64Array(n);
        let valid = true;
        for (let i = 0; i < n; i++) {
            const scaled = differences[i] * inverse;
            const index = Math.round(scaled);
            if (Math.abs(scaled - index) > tolerance || index > maxInteger) {
                valid = false;
                break;
            }
            integers[i] = index;
        }
        if (valid) {
            return integers;
        }
    }
    return null;
}

export default permutationTest;
