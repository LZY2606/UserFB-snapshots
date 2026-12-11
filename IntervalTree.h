#ifndef __INTERVAL_TREE_H
#define __INTERVAL_TREE_H

#include <vector>
#include <algorithm>
#include <iostream>
#include <memory>
#include <cassert>
#include <limits>
#include <cstddef>

#ifdef USE_INTERVAL_TREE_NAMESPACE
namespace interval_tree {
#endif
template <class Scalar, typename Value>
class Interval {
public:
    Scalar start;
    Scalar stop;
    Value value;
    Interval(const Scalar& s, const Scalar& e, const Value& v)
    : start(std::min(s, e))
    , stop(std::max(s, e))
    , value(v)
    {}
};

template <class Scalar, typename Value>
Value intervalStart(const Interval<Scalar,Value>& i) {
    return i.start;
}

template <class Scalar, typename Value>
Value intervalStop(const Interval<Scalar, Value>& i) {
    return i.stop;
}

template <class Scalar, typename Value>
std::ostream& operator<<(std::ostream& out, const Interval<Scalar, Value>& i) {
    out << "Interval(" << i.start << ", " << i.stop << "): " << i.value;
    return out;
}

template <class Scalar, class Value>
class IntervalTree {
public:
    typedef Interval<Scalar, Value> interval;
    typedef std::vector<interval> interval_vector;


    struct IntervalStartCmp {
        bool operator()(const interval& a, const interval& b) {
            return a.start < b.start;
        }
    };

    struct IntervalStopCmp {
        bool operator()(const interval& a, const interval& b) {
            return a.stop < b.stop;
        }
    };

    IntervalTree()
        : left(nullptr)
        , right(nullptr)
        , center(0)
        , bucketMaxStop(0)
        , bucketMinStop(0)
    {}

    ~IntervalTree() = default;

    std::unique_ptr<IntervalTree> clone() const {
        return std::unique_ptr<IntervalTree>(new IntervalTree(*this));
    }

    IntervalTree(const IntervalTree& other)
    :   intervals(other.intervals),
        left(other.left ? other.left->clone() : nullptr),
        right(other.right ? other.right->clone() : nullptr),
        center(other.center),
        bucketMaxStop(other.bucketMaxStop),
        bucketMinStop(other.bucketMinStop),
        blkMaxStop(other.blkMaxStop),
        blkMinStop(other.blkMinStop),
        subMaxStop(other.subMaxStop),
        subMinStop(other.subMinStop)
    {}

    IntervalTree& operator=(IntervalTree&&) = default;
    IntervalTree(IntervalTree&&) = default;

    IntervalTree& operator=(const IntervalTree& other) {
        center = other.center;
        intervals = other.intervals;
        bucketMaxStop = other.bucketMaxStop;
        bucketMinStop = other.bucketMinStop;
        blkMaxStop = other.blkMaxStop;
        blkMinStop = other.blkMinStop;
        subMaxStop = other.subMaxStop;
        subMinStop = other.subMinStop;
        left = other.left ? other.left->clone() : nullptr;
        right = other.right ? other.right->clone() : nullptr;
        return *this;
    }

    IntervalTree(
            interval_vector&& ivals,
            std::size_t depth = 16,
            std::size_t minbucket = 64,
            std::size_t maxbucket = 512,
            Scalar leftextent = 0,
            Scalar rightextent = 0)
      : left(nullptr)
      , right(nullptr)
      , bucketMaxStop(0)
      , bucketMinStop(0)
    {
        --depth;
        const auto minmaxStop = std::minmax_element(ivals.begin(), ivals.end(),
                                                    IntervalStopCmp());
        const auto minmaxStart = std::minmax_element(ivals.begin(), ivals.end(),
                                                     IntervalStartCmp());
        if (!ivals.empty()) {
            center = (minmaxStart.first->start + minmaxStop.second->stop) / 2;
        }
        if (leftextent == 0 && rightextent == 0) {
            // sort intervals by start
            std::sort(ivals.begin(), ivals.end(), IntervalStartCmp());
        } else {
            assert(std::is_sorted(ivals.begin(), ivals.end(), IntervalStartCmp()));
        }
        if (depth == 0 || (ivals.size() < minbucket && ivals.size() < maxbucket)) {
            std::sort(ivals.begin(), ivals.end(), IntervalStartCmp());
            intervals = std::move(ivals);
            buildBucketIndex();
            assert(is_valid().first);
            return;
        } else {
            Scalar leftp = 0;
            Scalar rightp = 0;

            if (leftextent || rightextent) {
                leftp = leftextent;
                rightp = rightextent;
            } else {
                leftp = ivals.front().start;
                rightp = std::max_element(ivals.begin(), ivals.end(),
                                          IntervalStopCmp())->stop;
            }

            interval_vector lefts;
            interval_vector rights;

            for (typename interval_vector::const_iterator i = ivals.begin();
                 i != ivals.end(); ++i) {
                const interval& interval = *i;
                if (interval.stop < center) {
                    lefts.push_back(interval);
                } else if (interval.start > center) {
                    rights.push_back(interval);
                } else {
                    assert(interval.start <= center);
                    assert(center <= interval.stop);
                    intervals.push_back(interval);
                }
            }

            if (!lefts.empty()) {
                left.reset(new IntervalTree(std::move(lefts),
                                            depth, minbucket, maxbucket,
                                            leftp, center));
            }
            if (!rights.empty()) {
                right.reset(new IntervalTree(std::move(rights),
                                             depth, minbucket, maxbucket,
                                             center, rightp));
            }
            buildBucketIndex();
        }
        assert(is_valid().first);
    }

    // Call f on all intervals near the range [start, stop]:
    template <class UnaryFunction>
    void visit_near(const Scalar& start, const Scalar& stop, UnaryFunction f) const {
        if (!intervals.empty() && ! (stop < intervals.front().start)) {
            for (auto & i : intervals) {
              f(i);
            }
        }
        if (left && start <= center) {
            left->visit_near(start, stop, f);
        }
        if (right && stop >= center) {
            right->visit_near(start, stop, f);
        }
    }

    // Call f on all intervals crossing pos
    template <class UnaryFunction>
    void visit_overlapping(const Scalar& pos, UnaryFunction f) const {
        visit_overlapping(pos, pos, f);
    }

    // Call f on all intervals overlapping [start, stop]
    template <class UnaryFunction>
    void visit_overlapping(const Scalar& start, const Scalar& stop, UnaryFunction f) const {
        walk_overlapping(start, stop, f);
    }

    // Call f on all intervals contained within [start, stop]
    template <class UnaryFunction>
    void visit_contained(const Scalar& start, const Scalar& stop, UnaryFunction f) const {
        walk_contained(start, stop, f);
    }

    interval_vector findOverlapping(const Scalar& start, const Scalar& stop) const {
        interval_vector result;
        result.reserve(64);
        visit_overlapping(start, stop,
                          [&](const interval& interval) {
                            result.emplace_back(interval);
                          });
        return result;
    }

    interval_vector findContained(const Scalar& start, const Scalar& stop) const {
        interval_vector result;
        result.reserve(64);
        visit_contained(start, stop,
                        [&](const interval& interval) {
                          result.push_back(interval);
                        });
        return result;
    }
    bool empty() const {
        if (left && !left->empty()) {
            return false;
        }
        if (!intervals.empty()) {
            return false;
        }
        if (right && !right->empty()) {
            return false;
        }
        return true;
    }

    template <class UnaryFunction>
    void visit_all(UnaryFunction f) const {
        if (left) {
            left->visit_all(f);
        }
        std::for_each(intervals.begin(), intervals.end(), f);
        if (right) {
            right->visit_all(f);
        }
    }

    std::pair<Scalar, Scalar> extentBruitForce() const {
        struct Extent {
            std::pair<Scalar, Scalar> x = {std::numeric_limits<Scalar>::max(),
                                                       std::numeric_limits<Scalar>::min() };
            void operator()(const interval & interval) {
                x.first  = std::min(x.first,  interval.start);
                x.second = std::max(x.second, interval.stop);
            }
                                                                };
                                            Extent extent;

        visit_all([&](const interval & interval) { extent(interval); });
        return extent.x;
                                            }

    // Check all constraints.
    // If first is false, second is invalid.
    std::pair<bool, std::pair<Scalar, Scalar>> is_valid() const {
        const auto minmaxStop = std::minmax_element(intervals.begin(), intervals.end(),
                                                    IntervalStopCmp());
        const auto minmaxStart = std::minmax_element(intervals.begin(), intervals.end(),
                                                     IntervalStartCmp());

        std::pair<bool, std::pair<Scalar, Scalar>> result = {true, { std::numeric_limits<Scalar>::max(),
                                                                     std::numeric_limits<Scalar>::min() }};
        if (!intervals.empty()) {
            result.second.first   = std::min(result.second.first,  minmaxStart.first->start);
            result.second.second  = std::min(result.second.second, minmaxStop.second->stop);
        }
        if (left) {
            auto valid = left->is_valid();
            result.first &= valid.first;
            result.second.first   = std::min(result.second.first,  valid.second.first);
            result.second.second  = std::min(result.second.second, valid.second.second);
            if (!result.first) { return result; }
            if (valid.second.second >= center) {
                result.first = false;
                return result;
            }
        }
        if (right) {
            auto valid = right->is_valid();
            result.first &= valid.first;
            result.second.first   = std::min(result.second.first,  valid.second.first);
            result.second.second  = std::min(result.second.second, valid.second.second);
            if (!result.first) { return result; }
            if (valid.second.first <= center) {
                result.first = false;
                return result;
            }
        }
        if (!std::is_sorted(intervals.begin(), intervals.end(), IntervalStartCmp())) {
            result.first = false;
        }
        return result;
    }

    friend std::ostream& operator<<(std::ostream& os, const IntervalTree& itree) {
        return writeOut(os, itree);
    }

    friend std::ostream& writeOut(std::ostream& os, const IntervalTree& itree,
                                  std::size_t depth = 0) {
        auto pad = [&]() { for (std::size_t i = 0; i != depth; ++i) { os << ' '; } };
        pad(); os << "center: " << itree.center << '\n';
        for (const interval & inter : itree.intervals) {
            pad(); os << inter << '\n';
        }
        if (itree.left) {
            pad(); os << "left:\n";
            writeOut(os, *itree.left, depth + 1);
        } else {
            pad(); os << "left: nullptr\n";
        }
        if (itree.right) {
            pad(); os << "right:\n";
            writeOut(os, *itree.right, depth + 1);
        } else {
            pad(); os << "right: nullptr\n";
        }
        return os;
    }

private:
    // Two-level stop-extremum index over each start-sorted bucket.  Outer
    // blocks of OUTER_BLOCK intervals give a coarse skip/emit-all decision
    // with one coordinate comparison per 64 entries; only blocks that are
    // neither provably empty nor provably full descend to INNER_BLOCK (8)
    // sub-blocks, and only genuinely mixed sub-blocks are scanned element by
    // element.  Enumeration always proceeds in bucket vector order, so the
    // callback sequence is identical to the original linear traversal.
    static const std::size_t OUTER_BLOCK = 64;
    static const std::size_t INNER_BLOCK = 8;

    interval_vector intervals;
    std::unique_ptr<IntervalTree> left;
    std::unique_ptr<IntervalTree> right;
    Scalar center;

    // Extremes of this node's own bucket (valid when intervals is non-empty).
    Scalar bucketMaxStop;
    Scalar bucketMinStop;
    // Outer (OUTER_BLOCK-wide) per-block stop extremes; empty for small buckets.
    std::vector<Scalar> blkMaxStop;
    std::vector<Scalar> blkMinStop;
    // Inner (INNER_BLOCK-wide) per-block stop extremes; empty for buckets of
    // at most INNER_BLOCK entries.
    std::vector<Scalar> subMaxStop;
    std::vector<Scalar> subMinStop;

    static Scalar blockMax(const interval_vector& iv, std::size_t bs, std::size_t be) {
        Scalar mx = iv[bs].stop;
        for (std::size_t i = bs + 1; i < be; ++i) {
            if (mx < iv[i].stop) { mx = iv[i].stop; }
        }
        return mx;
    }

    static Scalar blockMin(const interval_vector& iv, std::size_t bs, std::size_t be) {
        Scalar mn = iv[bs].stop;
        for (std::size_t i = bs + 1; i < be; ++i) {
            if (iv[i].stop < mn) { mn = iv[i].stop; }
        }
        return mn;
    }

    void buildBucketIndex() {
        const std::size_t n = intervals.size();
        blkMaxStop.clear();
        blkMinStop.clear();
        subMaxStop.clear();
        subMinStop.clear();
        if (n == 0) {
            return;
        }
        Scalar mx = intervals.front().stop;
        Scalar mn = intervals.front().stop;
        for (std::size_t i = 1; i < n; ++i) {
            const Scalar& s = intervals[i].stop;
            if (mx < s) { mx = s; }
            if (s < mn) { mn = s; }
        }
        bucketMaxStop = mx;
        bucketMinStop = mn;

        if (n > INNER_BLOCK) {
            const std::size_t nb = (n + INNER_BLOCK - 1) / INNER_BLOCK;
            subMaxStop.resize(nb);
            subMinStop.resize(nb);
            for (std::size_t b = 0; b < nb; ++b) {
                const std::size_t bs = b * INNER_BLOCK;
                const std::size_t be = std::min(n, bs + INNER_BLOCK);
                subMaxStop[b] = blockMax(intervals, bs, be);
                subMinStop[b] = blockMin(intervals, bs, be);
            }
        }

        if (n > OUTER_BLOCK) {
            const std::size_t nb = (n + OUTER_BLOCK - 1) / OUTER_BLOCK;
            blkMaxStop.resize(nb);
            blkMinStop.resize(nb);
            for (std::size_t b = 0; b < nb; ++b) {
                const std::size_t bs = b * OUTER_BLOCK;
                const std::size_t be = std::min(n, bs + OUTER_BLOCK);
                blkMaxStop[b] = blockMax(intervals, bs, be);
                blkMinStop[b] = blockMin(intervals, bs, be);
            }
        }
    }

    // Walk the exact same node order as visit_near and enumerate each bucket
    // in vector order, invoking f only for intervals satisfying the original
    // overlap predicate (stop >= qs && start <= qe).  The index only skips
    // ranges that are provably irrelevant; every reported interval still goes
    // through the original predicate and callbacks fire in the original order.
    template <class UnaryFunction>
    void walk_overlapping(const Scalar& start, const Scalar& stop,
                          UnaryFunction f) const {
        if (!intervals.empty() && !(stop < intervals.front().start)) {
            emit_overlapping_bucket(intervals, start, stop, f);
        }
        if (left && start <= center) {
            left->walk_overlapping(start, stop, f);
        }
        if (right && stop >= center) {
            right->walk_overlapping(start, stop, f);
        }
    }

    // Enumerate [r0, r1) of a start-bound-restricted bucket using the inner
    // (8-wide) extremum index.  Every index is visited in order and f is called
    // exactly on entries whose stop satisfies the remaining predicate.
    template <class UnaryFunction>
    void overlapInnerRange(const interval_vector& iv, std::size_t r0, std::size_t r1,
                          const Scalar& qs, UnaryFunction& f) const {
        const std::size_t n = iv.size();
        if (r0 >= r1) {
            return;
        }
        if (subMaxStop.empty()) {
            for (std::size_t i = r0; i < r1; ++i) {
                if (iv[i].stop >= qs) {
                    f(iv[i]);
                }
            }
            return;
        }
        const std::size_t b0 = r0 / INNER_BLOCK;
        const std::size_t b1 = (r1 + INNER_BLOCK - 1) / INNER_BLOCK;
        for (std::size_t b = b0; b < b1; ++b) {
            const std::size_t bs = b * INNER_BLOCK;
            const std::size_t be = std::min(n, bs + INNER_BLOCK);
            const std::size_t s0 = std::max(bs, r0);
            const std::size_t s1 = std::min(be, r1);
            if (s0 == bs && s1 == be) {
                if (subMaxStop[b] < qs) {
                    continue;
                }
                if (subMinStop[b] >= qs) {
                    for (std::size_t i = bs; i < be; ++i) {
                        f(iv[i]);
                    }
                    continue;
                }
            }
            for (std::size_t i = s0; i < s1; ++i) {
                const interval& in = iv[i];
                if (in.stop >= qs) {
                    f(in);
                }
            }
        }
    }

    template <class UnaryFunction>
    void emit_overlapping_bucket(const interval_vector& iv,
                                 const Scalar& qs, const Scalar& qe,
                                 UnaryFunction& f) const {
        const std::size_t n = iv.size();
        // Every stop is below qs -> no interval can pass stop >= qs.
        if (bucketMaxStop < qs) {
            return;
        }
        // Prefix [0, k) of the start-sorted bucket has start <= qe.
        std::size_t lo = 0;
        std::size_t hi = n;
        while (lo < hi) {
            const std::size_t m = lo + (hi - lo) / 2;
            if (iv[m].start <= qe) {
                lo = m + 1;
            } else {
                hi = m;
            }
        }
        const std::size_t k = lo;
        if (k == 0) {
            return;
        }

        // Buckets without an outer index are small: use the inner hierarchy
        // directly, with a whole-bucket proven-match shortcut.
        if (blkMaxStop.empty()) {
            if (k == n && bucketMinStop >= qs) {
                for (std::size_t i = 0; i < n; ++i) {
                    f(iv[i]);
                }
                return;
            }
            overlapInnerRange(iv, 0, k, qs, f);
            return;
        }

        const std::size_t nb = blkMaxStop.size();
        for (std::size_t b = 0; b < nb; ++b) {
            const std::size_t obs = b * OUTER_BLOCK;
            if (obs >= k) {
                break;
            }
            const std::size_t obeAll = std::min(n, obs + OUTER_BLOCK);
            const std::size_t seg1 = std::min(obeAll, k);
            const bool fullOuter = (seg1 == obeAll);
            if (fullOuter) {
                // Outer maximum stop below qs: the whole block fails.
                if (blkMaxStop[b] < qs) {
                    continue;
                }
                // Outer minimum stop at/above qs and the start bound covers
                // the whole block: every interval in it matches.
                if (blkMinStop[b] >= qs) {
                    for (std::size_t i = obs; i < obeAll; ++i) {
                        f(iv[i]);
                    }
                    continue;
                }
            }
            // Mixed outer block or the partial block at the start bound:
            // descend to the inner index (or scan the boundary segment).
            overlapInnerRange(iv, obs, seg1, qs, f);
        }
    }

    // Same traversal/order preservation for the contained predicate
    // (qs <= start && stop <= qe).
    template <class UnaryFunction>
    void walk_contained(const Scalar& start, const Scalar& stop,
                        UnaryFunction f) const {
        if (!intervals.empty() && !(stop < intervals.front().start)) {
            emit_contained_bucket(intervals, start, stop, f);
        }
        if (left && start <= center) {
            left->walk_contained(start, stop, f);
        }
        if (right && stop >= center) {
            right->walk_contained(start, stop, f);
        }
    }

    // Contained analogue of overlapInnerRange: remaining predicate stop <= qe.
    template <class UnaryFunction>
    void containedInnerRange(const interval_vector& iv, std::size_t r0, std::size_t r1,
                             const Scalar& qe, UnaryFunction& f) const {
        const std::size_t n = iv.size();
        if (r0 >= r1) {
            return;
        }
        if (subMinStop.empty()) {
            for (std::size_t i = r0; i < r1; ++i) {
                if (iv[i].stop <= qe) {
                    f(iv[i]);
                }
            }
            return;
        }
        const std::size_t b0 = r0 / INNER_BLOCK;
        const std::size_t b1 = (r1 + INNER_BLOCK - 1) / INNER_BLOCK;
        for (std::size_t b = b0; b < b1; ++b) {
            const std::size_t bs = b * INNER_BLOCK;
            const std::size_t be = std::min(n, bs + INNER_BLOCK);
            const std::size_t s0 = std::max(bs, r0);
            const std::size_t s1 = std::min(be, r1);
            if (s0 == bs && s1 == be) {
                if (subMinStop[b] > qe) {
                    continue;
                }
                if (subMaxStop[b] <= qe) {
                    for (std::size_t i = bs; i < be; ++i) {
                        f(iv[i]);
                    }
                    continue;
                }
            }
            for (std::size_t i = s0; i < s1; ++i) {
                const interval& in = iv[i];
                if (in.stop <= qe) {
                    f(in);
                }
            }
        }
    }

    template <class UnaryFunction>
    void emit_contained_bucket(const interval_vector& iv,
                               const Scalar& qs, const Scalar& qe,
                               UnaryFunction& f) const {
        const std::size_t n = iv.size();
        // Every stop is above qe -> no interval can pass stop <= qe.
        if (bucketMinStop > qe) {
            return;
        }
        // Suffix [l, n) of the start-sorted bucket has qs <= start.
        std::size_t lo = 0;
        std::size_t hi = n;
        while (lo < hi) {
            const std::size_t m = lo + (hi - lo) / 2;
            if (qs <= iv[m].start) {
                hi = m;
            } else {
                lo = m + 1;
            }
        }
        const std::size_t l = lo;
        if (l == n) {
            return;
        }

        // Small bucket without an outer index.
        if (blkMinStop.empty()) {
            if (l == 0 && bucketMaxStop <= qe) {
                for (std::size_t i = 0; i < n; ++i) {
                    f(iv[i]);
                }
                return;
            }
            containedInnerRange(iv, l, n, qe, f);
            return;
        }

        const std::size_t nb = blkMinStop.size();
        for (std::size_t b = 0; b < nb; ++b) {
            const std::size_t obs = b * OUTER_BLOCK;
            const std::size_t obeAll = std::min(n, obs + OUTER_BLOCK);
            if (obeAll <= l) {
                continue;
            }
            const std::size_t seg0 = std::max(obs, l);
            const bool fullOuter = (seg0 == obs);
            if (fullOuter) {
                // Outer minimum stop above qe: the whole block fails.
                if (blkMinStop[b] > qe) {
                    continue;
                }
                // Outer maximum stop at most qe and the start bound covers
                // the whole block: every interval in it is contained.
                if (blkMaxStop[b] <= qe) {
                    for (std::size_t i = obs; i < obeAll; ++i) {
                        f(iv[i]);
                    }
                    continue;
                }
            }
            // Mixed outer block or the partial block at the start bound.
            containedInnerRange(iv, seg0, obeAll, qe, f);
        }
    }
};
#ifdef USE_INTERVAL_TREE_NAMESPACE
}
#endif

#endif
