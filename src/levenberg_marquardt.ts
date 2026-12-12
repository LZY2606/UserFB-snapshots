import checkOptions from './check_options.ts';
import buildJacobian, {
  evaluateModel,
  relativeStepSize,
} from './gradient_function.ts';
import {
  buildNormalEquations,
  predictedReduction,
  solveLmStep,
} from './step.ts';
import type {
  Data2D,
  LevenbergMarquardtOptions,
  LevenbergMarquardtReturn,
  ParameterizedFunction,
} from './types.ts';

const MAX_DAMPING = 1e7;
const MIN_DAMPING = 1e-14;
/** documented default of the errorTolerance option (see checkOptions) */
const DEFAULT_ERROR_TOLERANCE = 1e-7;
/** number of finite-difference refinements attempted before a recovery step */
const MAX_FD_REFINEMENTS = 3;
/** factor by which a finite-difference step is shrunk on each refinement */
const FD_REFINEMENT_FACTOR = 100;
/** relative parameter-step convergence threshold */
const STEP_TOLERANCE = 1e-13;
/** dimensionless stationarity threshold (scaled gradient over RMS residual) */
const GRADIENT_TOLERANCE = 1e-12;
/** relative chi-square change convergence threshold */
const CHI_CHANGE_TOLERANCE = 1e-14;

/**
 * Curve fitting algorithm
 * @param data - Array of points to fit in the format [x1, x2, ... ], [y1, y2, ... ]
 * @param parameterizedFunction - Takes an array of parameters and returns a function with the independent variable as its sole argument
 * @param options - Options object
 */
export function levenbergMarquardt(
  data: Data2D,
  parameterizedFunction: ParameterizedFunction,
  options: LevenbergMarquardtOptions,
): LevenbergMarquardtReturn {
  const checkedOptions = checkOptions(data, options);
  const {
    checkTimeout,
    minValues,
    maxValues,
    parameters,
    sigma,
    dampingStepUp,
    dampingStepDown,
    maxIterations,
    errorTolerance,
    centralDifference,
    gradientDifference,
    improvementThreshold,
  } = checkedOptions;
  const { jacobianFunction } = options;
  const nbPoints = data.x.length;
  const nbParams = parameters.length;

  // When the user does not provide a finite-difference step, an adaptive
  // relative step (a fixed fraction of each parameter's scale) is used so the
  // approximation is invariant under changes of units / scaling.
  const explicitDifference = options.gradientDifference !== undefined;

  // Largest magnitude observed for every parameter; the fallback of 1 keeps
  // parameters starting at zero differentiable instead of being frozen.
  const typicalScale = parameters.map((value) => Math.max(1, Math.abs(value)));

  let damping = checkedOptions.damping;
  let fdSteps = finiteDifferenceSteps(
    parameters,
    typicalScale,
    gradientDifference,
    explicitDifference,
  );
  let refinements = 0;

  // Current point: model values, weighted residuals and weighted SSE.
  let current = evaluateModel(data, parameters, parameterizedFunction, sigma);
  let chiSquare = current.chiSquare;
  let bestChiSquare = chiSquare;
  const bestParameters = parameters.slice();

  // Reusable buffers for trial evaluations.
  const trialValues = new Float64Array(nbPoints);
  const trialResiduals = new Float64Array(nbPoints);

  // A non-default errorTolerance keeps its historical meaning as an absolute
  // weighted-SSE stopping target. The default value (including an explicit
  // pass of that same value) instead lets the scale-free step/gradient tests
  // decide convergence, so the fit is invariant to units or signal scaling.
  const explicitErrorTolerance =
    options.errorTolerance !== undefined &&
    errorTolerance !== DEFAULT_ERROR_TOLERANCE
      ? errorTolerance
      : null;
  let converged = false;
  let iteration = 0;

  let columns: Float64Array[] = [];
  let equations = buildEquations(fdSteps);
  let equationsDirty = false;

  for (; iteration < maxIterations && !converged; iteration++) {
    if (equationsDirty) {
      equations = buildEquations(fdSteps);
      equationsDirty = false;
    }

    let accepted = false;
    let candidate: number[] = parameters;
    let trialChiSquare = chiSquare;

    // Inner trust-region loop: the same Jacobian is reused while the damping
    // is adjusted, so a rejected step costs only one model evaluation.
    while (!accepted) {
      const lmStep = solveLmStep(equations, damping);
      if (lmStep === null) {
        if (!handleDampingFailure()) {
          return finish(bestParameters, bestChiSquare, iteration);
        }
        continue;
      }

      candidate = new Array<number>(nbParams);
      let zeroStep = true;
      for (let k = 0; k < nbParams; k++) {
        const value = Math.min(
          Math.max(minValues[k], parameters[k] - lmStep.step[k]),
          maxValues[k],
        );
        candidate[k] = value;
        if (value !== parameters[k]) zeroStep = false;
      }
      if (zeroStep) {
        return finish(bestParameters, bestChiSquare, iteration);
      }

      const trial = evaluateModel(
        data,
        candidate,
        parameterizedFunction,
        sigma,
        { values: trialValues, residuals: trialResiduals },
      );
      trialChiSquare = trial.chiSquare;

      if (!Number.isFinite(trialChiSquare)) {
        // The model leaves its valid domain (e.g. Math.pow of a negative base):
        // shrink the trust region instead of accepting garbage or giving up.
        if (!handleDampingFailure()) {
          return finish(bestParameters, bestChiSquare, iteration);
        }
        continue;
      }

      const reduction = predictedReduction(
        lmStep.scaledRhs,
        lmStep.scaledStep,
        damping,
      );
      const gainRatio =
        reduction > 0 ? (chiSquare - trialChiSquare) / reduction : -1;

      if (gainRatio > improvementThreshold) {
        accepted = true;
        if (dampingStepDown > 1) {
          // Historical behavior: divide by the configured factor (default 9),
          // which relaxes the trust region after a successful step.
          damping = Math.max(damping / dampingStepDown, MIN_DAMPING);
        } else {
          // A factor <= 1 would not relax the trust region; use the Nielsen
          // (1999) adaptive factor so damping still recovers as the local model
          // becomes accurate (factor ranges from 1/3 at rho = 1 to 1).
          const nielsenFactor = Math.max(1 / 3, 1 - (2 * gainRatio - 1) ** 3);
          damping = Math.max(damping * nielsenFactor, MIN_DAMPING);
        }
      } else if (!handleDampingFailure()) {
        return finish(bestParameters, bestChiSquare, iteration);
      }
    }

    // Commit the accepted step: the trial evaluation becomes the current one.
    const previousChiSquare = chiSquare;
    const previousParameters = parameters.slice();
    for (let k = 0; k < nbParams; k++) {
      parameters[k] = candidate[k];
    }
    current = {
      values: trialValues.slice(),
      residuals: trialResiduals.slice(),
      chiSquare: trialChiSquare,
    };
    chiSquare = trialChiSquare;
    for (let k = 0; k < nbParams; k++) {
      typicalScale[k] = Math.max(typicalScale[k], Math.abs(parameters[k]));
    }
    // A fresh point restarts the finite-difference refinement budget and
    // invalidates the Jacobian; it is rebuilt lazily at the next iteration.
    refinements = 0;
    equationsDirty = true;

    if (chiSquare < bestChiSquare) {
      bestChiSquare = chiSquare;
      for (let k = 0; k < nbParams; k++) {
        bestParameters[k] = parameters[k];
      }
    }

    if (checkTimeout()) {
      throw new Error(
        `The execution time is over to ${options.timeout} seconds`,
      );
    }

    fdSteps = finiteDifferenceSteps(
      parameters,
      typicalScale,
      gradientDifference,
      explicitDifference,
    );

    converged =
      (explicitErrorTolerance !== null &&
        chiSquare <= explicitErrorTolerance) ||
      hasConverged(
        parameters,
        previousParameters,
        equations,
        chiSquare,
        previousChiSquare,
        typicalScale,
        nbPoints,
      );
  }

  return finish(bestParameters, bestChiSquare, iteration);

  /**
   * Deal with a step that cannot be accepted: first shrink the trust region.
   * When the trust region is already minimal, refine a finite-difference
   * Jacobian (a coarse difference can point in the wrong direction) and retry;
   * once no refinement is possible, signal failure so the caller returns the
   * best point found so far.
   * @returns false when no further progress can be attempted
   */
  function handleDampingFailure(): boolean {
    if (damping < MAX_DAMPING) {
      // A non-increasing factor (some callers pass 1) must still shrink the
      // trust region, otherwise a rejected step would loop forever.
      const factor = dampingStepUp > 1 ? dampingStepUp : 2;
      damping = Math.min(damping * factor, MAX_DAMPING);
      return true;
    }

    if (refineFiniteDifferenceSteps()) {
      equations = buildEquations(fdSteps);
      equationsDirty = false;
      damping = Math.max(checkedOptions.damping, 1);
      return true;
    }

    return false;
  }

  /**
   * Evaluate the weighted residual Jacobian at the current point and form the
   * normal equations. Centralized so the initial build, every regular
   * iteration and every finite-difference refinement share one code path.
   */
  function buildEquations(steps: number[]) {
    columns = buildJacobian(
      data,
      parameters,
      current.values,
      parameterizedFunction,
      steps,
      sigma,
      centralDifference,
      jacobianFunction,
    );
    return buildNormalEquations(columns, current.residuals);
  }

  /**
   * Shrink the finite-difference steps toward machine-precision scale when the
   * current Jacobian fails to yield a descent direction. No-op (returns false)
   * for analytical Jacobians, fixed parameters, or once the refinement budget
   * is exhausted.
   */
  function refineFiniteDifferenceSteps(): boolean {
    if (jacobianFunction || refinements >= MAX_FD_REFINEMENTS) {
      return false;
    }
    let refinedAny = false;
    fdSteps = fdSteps.map((step, k) => {
      if (step === 0) return 0;
      const floor = 1e-10 * Math.max(1, Math.abs(parameters[k]));
      const refined = Math.max(step / FD_REFINEMENT_FACTOR, floor);
      if (refined < step) refinedAny = true;
      return refined;
    });
    if (!refinedAny) return false;
    refinements++;
    return true;
  }
}

function finish(
  parameterValues: number[],
  parameterError: number,
  iterations: number,
): LevenbergMarquardtReturn {
  return { parameterValues, parameterError, iterations };
}

/**
 * Absolute finite-difference step per parameter. Explicit user-provided steps
 * keep their absolute meaning (a zero step fixes the parameter); otherwise an
 * adaptive relative step is derived from the parameter's current scale.
 */
function finiteDifferenceSteps(
  parameters: number[],
  typicalScale: number[],
  configured: number[],
  explicit: boolean,
): number[] {
  if (explicit) {
    return configured.slice();
  }
  return parameters.map((value, k) =>
    configured[k] === 0 ? 0 : relativeStepSize(value, typicalScale[k]),
  );
}

/**
 * Scale-free convergence tests: relative parameter step, dimensionless
 * stationarity (each scaled gradient component divided by the RMS weighted
 * residual, so rescaling the data or the weights does not change the test)
 * and relative change of the weighted sum of squares.
 */
function hasConverged(
  parameters: number[],
  previous: number[],
  equations: { gradient: Float64Array; diagonal: Float64Array },
  chiSquare: number,
  previousChiSquare: number,
  typicalScale: number[],
  nbPoints: number,
): boolean {
  let maxRelativeStep = 0;
  let maxScaledGradient = 0;
  for (let k = 0; k < parameters.length; k++) {
    const scale = Math.max(Math.abs(parameters[k]), typicalScale[k]);
    maxRelativeStep = Math.max(
      maxRelativeStep,
      Math.abs(parameters[k] - previous[k]) / scale,
    );
    if (equations.diagonal[k] > 0) {
      maxScaledGradient = Math.max(
        maxScaledGradient,
        Math.abs(equations.gradient[k]) / Math.sqrt(equations.diagonal[k]),
      );
    }
  }

  const rmsResidual = Math.sqrt(chiSquare / nbPoints);
  const relativeChiChange =
    Math.abs(previousChiSquare - chiSquare) / Math.max(1, Math.abs(chiSquare));

  return (
    maxRelativeStep <= STEP_TOLERANCE ||
    maxScaledGradient <= GRADIENT_TOLERANCE * Math.max(1, rmsResidual) ||
    relativeChiChange <= CHI_CHANGE_TOLERANCE
  );
}
