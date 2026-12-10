/* -*- mode: c++; tab-width: 4; indent-tabs-mode: nil; c-basic-offset: 4 -*- */

/*
 Copyright (C) 2011 Klaus Spanderen

 This file is part of QuantLib, a free-software/open-source library
 for financial quantitative analysts and developers - http://quantlib.org/

 QuantLib is free software: you can redistribute it and/or modify it
 under the terms of the QuantLib license.  You should have received a
 copy of the license along with this program; if not, please email
 <quantlib-dev@lists.sf.net>. The license is also available online at
 <https://www.quantlib.org/license.shtml>.

 This program is distributed in the hope that it will be useful, but WITHOUT
 ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
 FOR A PARTICULAR PURPOSE.  See the license for more details.
*/

#include <ql/math/interpolations/cubicinterpolation.hpp>
#include <ql/methods/finitedifferences/finitedifferencemodel.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmesher.hpp>
#include <ql/methods/finitedifferences/operators/fdmlinearoplayout.hpp>
#include <ql/methods/finitedifferences/solvers/fdm1dimsolver.hpp>
#include <ql/methods/finitedifferences/solvers/fdmamericanrannechengine.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmsnapshotcondition.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmamericanstepcondition.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmstepconditioncomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <cmath>
#include <utility>

namespace QuantLib {

    namespace {
        // Whether the one-dimensional American Rannacher/Richardson fast path
        // applies. Only the temporal rollback is replaced when it is true.
        bool useFastAmericanPath(const FdmSchemeDesc& schemeDesc,
                                 const FdmSolverDesc& solverDesc,
                                 const ext::shared_ptr<FdmStepConditionComposite>&
                                     joinedConditions) {
            const bool cnScheme =
                (schemeDesc.type == FdmSchemeDesc::DouglasType ||
                 schemeDesc.type == FdmSchemeDesc::CrankNicolsonType) &&
                std::fabs(schemeDesc.theta - 0.5) < 1e-12;
            if (!cnScheme || solverDesc.dampingSteps != 0 ||
                solverDesc.timeSteps < 2)
                return false;

            // The American condition can be nested inside the joined composite.
            std::vector<ext::shared_ptr<StepCondition<Array> > > flat;
            flat.push_back(joinedConditions);
            while (!flat.empty()) {
                const auto current = flat.back();
                flat.pop_back();
                if (ext::dynamic_pointer_cast<FdmAmericanStepCondition>(current))
                    return true;
                if (const auto nested =
                        ext::dynamic_pointer_cast<FdmStepConditionComposite>(
                            current)) {
                    for (const auto& inner : nested->conditions())
                        flat.push_back(inner);
                }
            }
            return false;
        }
    }

    Fdm1DimSolver::Fdm1DimSolver(const FdmSolverDesc& solverDesc,
                                 const FdmSchemeDesc& schemeDesc,
                                 ext::shared_ptr<FdmLinearOpComposite> op)
    : solverDesc_(solverDesc), schemeDesc_(schemeDesc), op_(std::move(op)),
      thetaCondition_(ext::make_shared<FdmSnapshotCondition>(
          0.99 * std::min(1.0 / 365.0,
                          solverDesc.condition->stoppingTimes().empty() ?
                              solverDesc.maturity :
                              solverDesc.condition->stoppingTimes().front()))),
      conditions_(FdmStepConditionComposite::joinConditions(thetaCondition_, solverDesc.condition)),
      x_(solverDesc.mesher->layout()->size()), initialValues_(solverDesc.mesher->layout()->size()),
      resultValues_(solverDesc.mesher->layout()->size()) {

        for (const auto& iter : *solverDesc.mesher->layout()) {
            initialValues_[iter.index()]
                 = solverDesc_.calculator->avgInnerValue(iter,
                                                         solverDesc.maturity);
            x_[iter.index()] = solverDesc.mesher->location(iter, 0);
        }
    }


    void Fdm1DimSolver::performCalculations() const {
        Array rhs(initialValues_.size());
        std::copy(initialValues_.begin(), initialValues_.end(), rhs.begin());

        // American options on a Crank-Nicolson/Douglas grid converge only
        // linearly in the time step because the moving exercise boundary is
        // sampled on the time grid. Use the Rannacher + damped Richardson
        // engine for that case; everything else keeps the original path bit
        // for bit identical (in particular European prices are unchanged).
        const bool useFastAmericanPathFlag =
            useFastAmericanPath(schemeDesc_, solverDesc_, conditions_);

        if (useFastAmericanPathFlag) {
            FdmAmericanRannacherEngine engine(
                op_, solverDesc_.bcSet, conditions_, solverDesc_.mesher,
                solverDesc_.calculator,
                solverDesc_.maturity, solverDesc_.timeSteps,
                thetaCondition_->getTime());
            rhs = engine.solve(rhs);
        } else {
            FdmBackwardSolver(op_, solverDesc_.bcSet, conditions_, schemeDesc_)
                .rollback(rhs, solverDesc_.maturity, 0.0,
                          solverDesc_.timeSteps, solverDesc_.dampingSteps);
        }

        std::copy(rhs.begin(), rhs.end(), resultValues_.begin());
        interpolation_ = ext::make_shared<MonotonicCubicNaturalSpline>(x_.begin(), x_.end(),
                                        resultValues_.begin());
    }

    Real Fdm1DimSolver::interpolateAt(Real x) const {
        calculate();
        return (*interpolation_)(x);
    }

    Real Fdm1DimSolver::thetaAt(Real x) const {
        if (conditions_->stoppingTimes().front() == 0.0)
            return Null<Real>();

        calculate();
        Array thetaValues(resultValues_.size());

        const Array& rhs = thetaCondition_->getValues();
        std::copy(rhs.begin(), rhs.end(), thetaValues.begin());

        Real temp = MonotonicCubicNaturalSpline(
            x_.begin(), x_.end(), thetaValues.begin())(x);
        return ( temp - interpolateAt(x) ) / thetaCondition_->getTime();
    }


    Real Fdm1DimSolver::derivativeX(Real x) const {
        calculate();
        return interpolation_->derivative(x);
    }

    Real Fdm1DimSolver::derivativeXX(Real x) const {
        calculate();
        return interpolation_->secondDerivative(x);
    }
}
