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

/*! \file fdmamericanrannechengine.hpp
    \brief One-dimensional American engine with Rannacher time stepping and
           two-level Richardson extrapolation.

    The desk's Crank-Nicolson (Douglas) scheme combined with once-per-step
    exercise projection converges only linearly in the time step for American
    options, because the moving exercise boundary is sampled on the time grid.
    This engine keeps the same spatial discretisation, operator and exercise
    condition, but:
      - starts the rollback with a few fully implicit (Rannacher) steps to
        damp the high-frequency error introduced by the kink in the payoff;
      - solves the problem twice, on the caller's grid of N time steps and on
        a nested N/2 grid (no more time steps than the caller requested are
        used in either individual solve);
      - combines the two answers with damped Richardson extrapolation.

    Only the temporal treatment changes; the mesh, operator, boundary
    conditions, exercise condition, interpolation and all public interfaces
    are untouched.
*/

#ifndef quantlib_fdm_american_rannacher_engine_hpp
#define quantlib_fdm_american_rannacher_engine_hpp

#include <ql/methods/finitedifferences/operators/fdmlinearopcomposite.hpp>
#include <ql/methods/finitedifferences/stepconditions/fdmstepconditioncomposite.hpp>
#include <ql/methods/finitedifferences/utilities/fdmboundaryconditionset.hpp>
#include <ql/methods/finitedifferences/utilities/fdminnervaluecalculator.hpp>
#include <ql/methods/finitedifferences/meshers/fdmmesher.hpp>

namespace QuantLib {

    class FdmAmericanRannacherEngine {
      public:
        FdmAmericanRannacherEngine(
            ext::shared_ptr<FdmLinearOpComposite> map,
            FdmBoundaryConditionSet bcSet,
            ext::shared_ptr<FdmStepConditionComposite> condition,
            ext::shared_ptr<FdmMesher> mesher,
            ext::shared_ptr<FdmInnerValueCalculator> calculator,
            Time maturity,
            Size timeSteps,
            Time snapshotTime,
            Size rannacherSteps = 2);

        // Rolls the terminal values back to time zero on the caller's time
        // grid and returns the resulting grid values.
        Array solve(const Array& terminalValues) const;

      private:
        // One rollback with an explicit number of equal time steps. The first
        // rannacherSteps use the implicit Euler theta (=1), the remainder use
        // the Crank-Nicolson theta (=0.5).
        Array rollback(const Array& terminalValues, Size steps) const;

        // Specialised, allocation-light rollback for the plain one-dimensional
        // Black-Scholes operator (no local vol, no quanto adjustment).
        Array rollbackFlat(const Array& terminalValues, Size steps) const;
        bool useFlatPath() const;

        const ext::shared_ptr<FdmLinearOpComposite> map_;
        const FdmBoundaryConditionSet bcSet_;
        const ext::shared_ptr<FdmStepConditionComposite> condition_;
        const ext::shared_ptr<FdmMesher> mesher_;
        const ext::shared_ptr<FdmInnerValueCalculator> calculator_;
        const Time maturity_;
        const Size timeSteps_, rannacherSteps_;
        const Time snapshotTime_;
        const bool flatPath_;
    };

}

#endif
