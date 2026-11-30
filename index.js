var parse = require('ret');
var types = parse.types;

module.exports = function (re, opts) {
    if (!opts) opts = {};
    var replimit = opts.limit === undefined ? 25 : opts.limit;

    if (isRegExp(re)) re = re.source;
    else if (typeof re !== 'string') re = String(re);

    try { re = parse(re) }
    catch (err) { return false }

    var reps = 0;
    return (function walk (node, starHeight) {
        if (node.type === types.REPETITION) {
            starHeight ++;
            reps ++;
            if (starHeight > 1) return false;
            if (reps > replimit) return false;
        }

        if (node.options) {
            for (var i = 0, len = node.options.length; i < len; i++) {
                var ok = walk({ stack: node.options[i] }, starHeight);
                if (!ok) return false;
            }
        }
        var stack = node.stack || (node.value && node.value.stack);
        if (!stack) return true;

        for (var i = 0; i < stack.length; i++) {
            var ok = walk(stack[i], starHeight);
            if (!ok) return false;
        }

        return true;
    })(re, 0);
};

// --- Incremental, parse-only session -------------------------------------
//
// The tree returned by `ret` is walked exactly once in a fixed pre-order
// (the node itself, then each alternative branch, then its child sequence),
// so the way a caller splits the step budget never changes which nodes have
// been visited, the evidence order, or the final conclusion. Every check is
// static: the expression is parsed once at construction and is never
// executed.

var DEFAULT_MAX_REPETITIONS = 25;
var DEFAULT_MAX_EVIDENCE = 32;

module.exports.createSession = function createSession (re, opts) {
    if (!opts) opts = {};
    var maxRepetitions = opts.maxRepetitions === undefined
        ? DEFAULT_MAX_REPETITIONS : opts.maxRepetitions;
    var maxEvidence = opts.maxEvidence === undefined
        ? DEFAULT_MAX_EVIDENCE : opts.maxEvidence;

    if (isRegExp(re)) re = re.source;
    else if (typeof re !== 'string') re = String(re);

    // A malformed expression is its own failure mode, reported at
    // construction time and kept distinct from a bad step() argument.
    var tree;
    try {
        tree = parse(re);
    }
    catch (err) {
        if (err instanceof SyntaxError) throw err;
        throw new SyntaxError('Invalid regular expression: ' + err.message);
    }

    // Worklist of suspended DFS frames. Each frame visits one node once;
    // a popped frame is never re-walked, so resuming never rechecks a tree.
    var worklist = [ {
        node: tree,
        path: [],
        // REPETITION frames still on the active ancestor chain of this
        // frame's node. Alternatives are separate chains: a repetition in a
        // sibling branch never appears here.
        ancestors: [],
        optionIndex: 0,
        sequenceIndex: 0,
        phase: 0, // 0: check node, 1: branches, 2: child sequence, 3: done
    } ];

    var done = false;
    var repetitionCount = 0;
    var violationCount = 0;
    var evidence = [];
    var evidenceTruncated = false;

    function addEvidence (entry) {
        violationCount ++;
        Object.freeze(entry.path);
        Object.freeze(entry.ancestorPath);
        Object.freeze(entry.ancestors);
        Object.freeze(entry);
        if (evidence.length < maxEvidence) {
            evidence.push(entry);
        }
        else {
            // The display cap only clips the list; the counters that drive
            // the conclusion keep accumulating.
            evidenceTruncated = true;
        }
    }

    function processFrame (frame) {
        var node = frame.node;

        if (frame.phase === 0) {
            frame.phase = 1;

            if (node.type === types.REPETITION) {
                // The nearest enclosing choice branch and sequence position
                // are read off the path so a repetition nested inside an
                // alternative still reports the branch it belongs to.
                var branch = null;
                var sequence = null;
                for (var p = frame.path.length - 1; p >= 0; p--) {
                    var marker = frame.path[p];
                    if (branch === null && marker.branch !== null) {
                        branch = marker.branch;
                    }
                    if (sequence === null && marker.sequence !== null) {
                        sequence = marker.sequence;
                    }
                    if (branch !== null && sequence !== null) break;
                }

                // Repetition depth: repetitions on this branch's actual
                // ancestor chain plus this node. Depth > 1 is a risk, which
                // is the same star-height rule the legacy function applies.
                var depth = frame.ancestors.length + 1;
                var ancestorRefs = frame.ancestors.map(function (ancestor) {
                    return {
                        path: ancestor.path.slice(),
                        branch: ancestor.branch,
                        sequence: ancestor.sequence,
                    };
                });

                if (depth > 1) {
                    addEvidence({
                        kind: 'depth',
                        path: frame.path.slice(),
                        ancestorPath: frame.ancestors.length
                            ? frame.ancestors[frame.ancestors.length - 1].path.slice()
                            : [],
                        limit: 1,
                        value: depth,
                        branch: branch,
                        sequence: sequence,
                        ancestors: ancestorRefs,
                    });
                }

                // Repetition total: one cross-tree counter, independent of
                // which alternative branch a repetition lives in.
                repetitionCount ++;
                if (repetitionCount > maxRepetitions) {
                    addEvidence({
                        kind: 'repetitions',
                        path: frame.path.slice(),
                        ancestorPath: [],
                        limit: maxRepetitions,
                        value: repetitionCount,
                        branch: branch,
                        sequence: sequence,
                        ancestors: ancestorRefs,
                    });
                }

                // Child frames inherit the extended chain; concat keeps the
                // parent frame's array untouched for its other children.
                frame.ancestors = frame.ancestors.concat([ {
                    node: node,
                    path: frame.path.slice(),
                    branch: branch,
                    sequence: sequence,
                } ]);
            }
            return;
        }

        if (frame.phase === 1) {
            // Alternatives live on a group node's `options`; a repetition can
            // wrap such a group, in which case the choices are on
            // node.value.options and must still be descended into.
            var options = node.options
                || (node.value && node.value.options);
            if (options && frame.optionIndex < options.length) {
                var optionBranch = frame.optionIndex;
                frame.optionIndex ++;
                // A synthetic wrapper mirrors the legacy walk, which visits
                // each alternative as `{ stack: option }`. The branch index
                // is the zero-based position inside the options array,
                // including choice branches nested inside a repeated node.
                worklist.push({
                    node: { stack: options[optionBranch] },
                    path: frame.path.concat([ {
                        type: 'option',
                        branch: optionBranch,
                        sequence: null,
                    } ]),
                    ancestors: frame.ancestors,
                    optionIndex: 0,
                    sequenceIndex: 0,
                    phase: 0,
                });
                return;
            }
            frame.phase = 2;
            frame.sequenceIndex = 0;
            return;
        }

        if (frame.phase === 2) {
            var stack = node.stack || (node.value && node.value.stack);
            if (stack && frame.sequenceIndex < stack.length) {
                var index = frame.sequenceIndex;
                frame.sequenceIndex ++;
                worklist.push({
                    node: stack[index],
                    path: frame.path.concat([ {
                        type: 'sequence',
                        branch: null,
                        sequence: index,
                    } ]),
                    ancestors: frame.ancestors,
                    optionIndex: 0,
                    sequenceIndex: 0,
                    phase: 0,
                });
                return;
            }
            frame.phase = 3;
            return;
        }

        // phase === 3: node fully checked, pop it for good.
        worklist.pop();
        if (worklist.length === 0) done = true;
    }

    function snapshot () {
        // A fresh, detached copy: mutating or retaining one snapshot never
        // affects later snapshots or the underlying session.
        return {
            done: done,
            safe: done ? violationCount === 0 : null,
            evidence: structuredClone(evidence),
            stats: {
                repetitionCount: repetitionCount,
                violationCount: violationCount,
                maxRepetitions: maxRepetitions,
                maxEvidence: maxEvidence,
                evidenceTruncated: evidenceTruncated,
                pendingFrames: worklist.length,
            },
        };
    }

    return {
        step: function step (budget) {
            // Validate before touching any state: an illegal call must never
            // mutate the session, so a later legal call resumes unchanged.
            if (typeof budget !== 'number' || !isFinite(budget)
                || Math.floor(budget) !== budget || budget < 1) {
                throw new RangeError(
                    'step() expects a positive integer number of node steps');
            }

            var remaining = budget;
            while (remaining > 0 && worklist.length > 0) {
                processFrame(worklist[worklist.length - 1]);
                remaining --;
            }
            return snapshot();
        },
        snapshot: snapshot,
    };
};

function isRegExp (x) {
    return {}.toString.call(x) === '[object RegExp]';
}
