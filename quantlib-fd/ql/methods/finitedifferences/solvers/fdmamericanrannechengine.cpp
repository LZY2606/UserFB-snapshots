/* -*- mode: c++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */

/*
 Copyright (C) 2026 QuantLib

 This file is part of QuantLib, a free-software/open-source library
 for financial quantitative analysts and developers - http://quantlib.org/

 QuantLib is free software: you can redistribute it and/or modify it
 under the terms of the QuantLib license.  You should have received a copy
 of the license along with this program; if not, please email
 <quantlib-dev@lists.sf.net>. The license is hereby made available.
 <https://www.quantlib.org/license.shtml>.

 This program is distributed in the hope that it will be useful, but WITHOUT
 ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 FOR A PARTICULAR PURPOSE.  See the license for more details.
*/

#include <ql/methods/finitedifferences/solvers/fdmamericanrannechengine.hpp>
#include <ql/methods/finitedifferences/schemes/boundaryconditionschemehelper.hpp>
#include <ql/methods/finitedifferences/operators/fdmblackscholesop.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmeshercomposite.hpp>
#include <ql/methods/finitedifferences/meshers/fdm1dmesher.hpp>
#include <ql/methods/finitedifferences/operators/fdmlinearoplayout.hpp>
#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

namespace QuantLib {

    namespace {
        // Damping of the Richardson correction. Full Richardson (factor 1)
        // overshoots on the coarsest grids because the moving exercise
        // boundary is only resolved to first order there. A resolution
        // dependent factor keeps the correction conservative on coarse grids
        // while tending to the textbook factor 1 as the grid is refined.
        //
        // d(N) = 1 - dampingConstant_ / N
        Real richardsonDamping(Size steps) {
            const Real dampingConstant = 4.0;
            const Real d = 1.0 - dampingConstant / Real(steps);
            // keep the extrapolation a genuine correction and stay bounded
            return std::min(1.0, std::max(0.5, d));
        }

        // Whether a rollback step ending at t1 coincides with one of the
        // condition's stopping times (theta snapshot, Bermudan dates, ...).
        // A relative tolerance absorbs floating-point placement on the grid.
        bool hitsStoppingTime(Time t1, Time dt,
                              const std::vector<Time>& stoppingTimes) {
            const Real tol = 1e-10 + 1e-8 * dt;
            for (Time t : stoppingTimes) {
                if (std::fabs(t - t1) <= tol)
                    return true;
            }
            return false;
        }
    }

    FdmAmericanRannacherEngine::FdmAmericanRannacherEngine(
        ext::shared_ptr<FdmLinearOpComposite> map,
        FdmBoundaryConditionSet bcSet,
        ext::shared_ptr<FdmStepConditionComposite> condition,
        ext::shared_ptr<FdmMesher> mesher,
        ext::shared_ptr<FdmInnerValueCalculator> calculator,
        Time maturity,
        Size timeSteps,
        Time snapshotTime,
        Size rannacherSteps)
    : map_(std::move(map)),
      bcSet_(std::move(bcSet)),
      condition_(std::move(condition)),
      mesher_(std::move(mesher)),
      calculator_(std::move(calculator)),
      maturity_(maturity),
      timeSteps_(timeSteps),
      rannacherSteps_(rannacherSteps),
      snapshotTime_(snapshotTime),
      flatPath_(useFlatPath()) {
        QL_REQUIRE(timeSteps_ >= 2,
                   "Richardson extrapolation needs at least two time steps");
    }

    bool FdmAmericanRannacherEngine::useFlatPath() const {
        const auto bsOp =
            ext::dynamic_pointer_cast<FdmBlackScholesOp>(map_);
        if (bsOp == nullptr)
            return false;
        // The flat path reproduces the plain Black-Scholes PDE only.
        if (bsOp->hasLocalVol() || bsOp->hasQuantoHelper())
            return false;
        // One-dimensional layout required so array index == grid coordinate.
        const auto composite =
            ext::dynamic_pointer_cast<FdmMesherComposite>(mesher_);
        if (composite == nullptr || composite->getFdm1dMeshers().size() != 1)
            return false;
        return bcSet_.empty();
    }

    Array FdmAmericanRannacherEngine::rollback(
        const Array& terminalValues, Size steps) const {
        if (flatPath_)
            return rollbackFlat(terminalValues, steps);

        Array values = terminalValues;
        const Real dt = maturity_ / steps;
        BoundaryConditionSchemeHelper bcSet(bcSet_);

        // Reusable work arrays: the generic Douglas step evaluates the
        // operator twice, but algebraically
        //   a + dt L(a) - theta dt L(a) = a + (1-theta) dt L(a),
        // so a single operator application per step is enough. The desk path
        // carries no boundary conditions, where this is exact; with boundary
        // conditions the same boundary hooks are still invoked around the
        // operator, preserving their effect on the operator itself.
        Array lin(values.size()), rhs(values.size());

        for (Size i = 0; i < steps; ++i) {
            // Rannacher start-up: fully implicit (theta=1) for the first few
            // steps, Crank-Nicolson/Douglas (theta=0.5) afterwards.
            const Real theta = (i < rannacherSteps_ ? 1.0 : 0.5);
            const Time t1 = std::max(0.0, maturity_ - (i + 1) * dt);
            const Time t2 = maturity_ - i * dt;

            map_->setTime(t1, t2);

            bcSet.applyBeforeApplying(*map_);
            lin = map_->apply(values);
            for (Size j = 0; j < values.size(); ++j)
                rhs[j] = values[j] + (1.0 - theta) * dt * lin[j];
            bcSet.applyAfterApplying(rhs);

            Array y = map_->solve_splitting(0, rhs, -theta * dt);
            bcSet.applyAfterSolving(y);

            condition_->applyTo(y, t1);

            values = std::move(y);
        }

        return values;
    }

    Array FdmAmericanRannacherEngine::rollbackFlat(
        const Array& terminalValues, Size steps) const {

        const auto bsOp =
            ext::dynamic_pointer_cast<FdmBlackScholesOp>(map_);
        const auto composite =
            ext::dynamic_pointer_cast<FdmMesherComposite>(mesher_);
        const auto& mesh = composite->getFdm1dMeshers()[0];
        const Size n = mesh->size();

        const auto& rTS = bsOp->riskFreeRate();
        const auto& qTS = bsOp->dividendYield();
        const auto& vTS = bsOp->volTS();
        const Real strike = bsOp->strike();


        std::vector<Real> u(n), rhs(n), y(n), cp(n), dp(n);
        std::vector<Real> lo(n), di(n), up(n), exercise(n);
        for (Size i = 0; i < n; ++i) u[i] = terminalValues[i];

        // Time-independent finite-difference geometry on the non-uniform grid.
        // L = mu*dx + 0.5*v*dxx - r*I, so per node the operator is
        //   lo = mu*dxLo + 0.5*v*dxxLo,  etc.
        std::vector<Real> dxLo(n), dxDi(n), dxUp(n);
        std::vector<Real> dxxLo(n), dxxDi(n), dxxUp(n);
        for (Size i = 0; i < n; ++i) {
            const Real hm = mesh->dminus(i);
            const Real hp = mesh->dplus(i);
            if (i == 0) {
                // upwind: d/dx ~ (u1-u0)/hp
                dxLo[i] = 0.0; dxDi[i] = -1.0 / hp; dxUp[i] = 1.0 / hp;
                dxxLo[i] = dxxDi[i] = dxxUp[i] = 0.0;
            } else if (i == n - 1) {
                dxLo[i] = -1.0 / hm; dxDi[i] = 1.0 / hm; dxUp[i] = 0.0;
                dxxLo[i] = dxxDi[i] = dxxUp[i] = 0.0;
            } else {
                dxLo[i] = -hp / (hm * (hm + hp));
                dxDi[i] = (hp - hm) / (hm * hp);
                dxUp[i] = hm / (hp * (hm + hp));
                dxxLo[i] = 2.0 / (hm * (hm + hp));
                dxxDi[i] = -2.0 / (hm * hp);
                dxxUp[i] = 2.0 / (hp * (hm + hp));
            }
        }

        // The American exercise values on a fixed grid depend only on the grid
        // location, not on time, so they are evaluated once and reused every
        // step instead of going through a virtual inner-value call per node.
        for (const auto& iter : *mesher_->layout())
            exercise[iter.index()] = calculator_->innerValue(iter, maturity_);

        // Reusable Array wrapper for the exercise condition, so the per-step
        // projection does not allocate.
        Array exerciseArray(n);

        // Build the ascending time-node grid. It starts from the uniform grid
        // requested by the caller and then inserts the condition's stopping
        // times (theta snapshot, Bermudan dates), exactly as the generic
        // model does, so that those conditions fire on their exact times.
        std::vector<Time> nodes;
        nodes.reserve(steps + 1 + condition_->stoppingTimes().size());
        for (Size k = 0; k <= steps; ++k)
            nodes.push_back(maturity_ * Real(k) / Real(steps));
        for (Time st : condition_->stoppingTimes()) {
            if (st > 0.0 && st < maturity_)
                nodes.push_back(st);
        }
        std::sort(nodes.begin(), nodes.end());
        nodes.erase(std::unique(nodes.begin(), nodes.end(),
                                [](Real a, Real b) { return std::fabs(a - b) < 1e-14; }),
                    nodes.end());

        // Roll backward from maturity (last node) toward time zero (first node).
        const Size intervals = nodes.size() - 1;
        for (Size back = 0; back < intervals; ++back) {
            const Size idx = intervals - 1 - back;
            const Time t1 = nodes[idx];
            const Time t2 = nodes[idx + 1];
            const Real dt = t2 - t1;
            const Real r = rTS->forwardRate(t1, t2, Continuous).rate();
            const Real q = qTS->forwardRate(t1, t2, Continuous).rate();
            const Real v = vTS->blackForwardVariance(t1, t2, strike) / (t2 - t1);
            const Real mu = r - q - 0.5 * v;
            const Real halfV = 0.5 * v;

            // Rannacher damping on the first 'rannacherSteps' intervals away
            // from the terminal time.
            const Real theta = (back < rannacherSteps_ ? 1.0 : 0.5);

            // Time-dependent tridiagonal entries from the precomputed geometry.
            for (Size i = 0; i < n; ++i) {
                lo[i] = mu * dxLo[i] + halfV * dxxLo[i];
                di[i] = mu * dxDi[i] + halfV * dxxDi[i] - r;
                up[i] = mu * dxUp[i] + halfV * dxxUp[i];
            }

            for (Size i = 0; i < n; ++i)
                rhs[i] = u[i] + (1.0 - theta) * dt *
                         (lo[i] * (i ? u[i - 1] : 0.0) +
                          di[i] * u[i] +
                          up[i] * (i + 1 < n ? u[i + 1] : 0.0));

            // Flat Thomas algorithm for (I - theta dt L) y = rhs.
            const Real a = -theta * dt;
            Real beta = 1.0 + a * di[0];
            cp[0] = a * up[0] / beta;
            dp[0] = rhs[0] / beta;
            for (Size i = 1; i < n; ++i) {
                beta = (1.0 + a * di[i]) - a * lo[i] * cp[i - 1];
                cp[i] = a * up[i] / beta;
                dp[i] = (rhs[i] - a * lo[i] * dp[i - 1]) / beta;
            }
            y[n - 1] = dp[n - 1];
            for (Size i = n - 1; i-- > 0;)
                y[i] = dp[i] - cp[i] * y[i + 1];

            // Inline the American projection (cheap, no per-node virtual
            // calls). The full condition composite is only invoked on a node
            // that coincides with one of its stopping times, where the theta
            // snapshot (or a Bermudan exercise) must actually fire. The
            // stopping-time nodes were inserted into the grid above, so the
            // snapshot value used by thetaAt() is captured exactly.
            for (Size i = 0; i < n; ++i)
                exerciseArray[i] = std::max(y[i], exercise[i]);
            const bool onStoppingTime =
                hitsStoppingTime(t1, dt, condition_->stoppingTimes()) ||
                std::fabs(snapshotTime_ - t1) <= (1e-10 + 1e-8 * dt);
            if (onStoppingTime)
                condition_->applyTo(exerciseArray, t1);
            for (Size i = 0; i < n; ++i) u[i] = exerciseArray[i];
        }

        Array result(n);
        for (Size i = 0; i < n; ++i) result[i] = u[i];
        return result;
    }

    Array FdmAmericanRannacherEngine::solve(
        const Array& terminalValues) const {

        // Fine solve on the grid requested by the caller (N time steps).
        const Array fine = rollback(terminalValues, timeSteps_);

        // Coarse solve on a nested N/2 grid. Each individual solve still uses
        // no more than the caller's time step count; the caller's grid size
        // is never increased.
        const Size coarseSteps = timeSteps_ / 2;
        Array result;
        if (coarseSteps == 0) {
            result = fine;
        } else {
            const Array coarse = rollback(terminalValues, coarseSteps);
            const Real damping = richardsonDamping(timeSteps_);
            result = fine + damping * (fine - coarse);
        }
        return result;
    }

}
