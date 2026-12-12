import type {
  Data2D,
  JacobianFunction,
  ParameterizedFunction,
} from './types.ts';

const EPSILON = Number.EPSILON;

export interface ModelEvaluation {
  /** model values f(params, x_i) */
  values: Float64Array;
  /** weighted residuals r_i = (y_i - f_i) / sigma_i */
  residuals: Float64Array;
  /** weighted sum of squared residuals */
  chiSquare: number;
}

/**
 * Evaluate the model at `params`, filling the model values, the weighted
 * residuals and the weighted sum of squared residuals in a single pass over
 * the points. `sigma` holds the per-point measurement uncertainty (weights are
 * interpreted as 1 / sigma^2, see checkOptions).
 * @param data - points to fit
 * @param params - parameter values
 * @param parameterizedFunction - model factory
 * @param sigma - per-point measurement uncertainty
 * @param target - reused arrays when provided
 */
export function evaluateModel(
  data: Data2D,
  params: number[],
  parameterizedFunction: ParameterizedFunction,
  sigma: Float64Array,
  target?: { values: Float64Array; residuals: Float64Array },
): ModelEvaluation {
  const m = data.x.length;
  const values = target?.values ?? new Float64Array(m);
  const residuals = target?.residuals ?? new Float64Array(m);
  const func = parameterizedFunction(params);
  let chiSquare = 0;
  for (let i = 0; i < m; i++) {
    const value = func(data.x[i]);
    values[i] = value;
    const residual = (data.y[i] - value) / sigma[i];
    residuals[i] = residual;
    chiSquare += residual * residual;
  }
  return { values, residuals, chiSquare };
}

/**
 * Build the weighted Jacobian of the residuals, one column per parameter.
 * The residual is `(y - model) / sigma`, so each column is the negative model
 * derivative divided by sigma. A zero step size freezes the corresponding
 * parameter (its column stays zero).
 * @param data - points to fit
 * @param params - current parameter values
 * @param baseValues - model already evaluated at `params`
 * @param parameterizedFunction - model factory
 * @param stepSizes - absolute finite difference step per parameter (0 = fixed)
 * @param sigma - per-point measurement uncertainty
 * @param centralDifference - use central instead of forward differences
 * @param jacobianFunction - optional analytical Jacobian, replaces finite differences
 */
export default function buildJacobian(
  data: Data2D,
  params: number[],
  baseValues: Float64Array,
  parameterizedFunction: ParameterizedFunction,
  stepSizes: number[],
  sigma: Float64Array,
  centralDifference: boolean,
  jacobianFunction?: JacobianFunction,
): Float64Array[] {
  const nbParams = params.length;
  const nbPoints = data.x.length;
  const columns: Float64Array[] = Array.from(
    { length: nbParams },
    () => new Float64Array(nbPoints),
  );

  if (jacobianFunction) {
    const gradient = jacobianFunction(params);
    for (let point = 0; point < nbPoints; point++) {
      const partials = gradient(data.x[point]);
      const invSigma = 1 / sigma[point];
      for (let param = 0; param < nbParams; param++) {
        columns[param][point] = -partials[param] * invSigma;
      }
    }
    return columns;
  }

  for (let param = 0; param < nbParams; param++) {
    const delta = stepSizes[param];
    if (delta === 0) continue;
    const column = columns[param];
    const perturbed = params.slice();
    perturbed[param] += delta;
    const funcPlus = parameterizedFunction(perturbed);
    if (!centralDifference) {
      const invDelta = 1 / delta;
      for (let point = 0; point < nbPoints; point++) {
        // residual jacobian is -(f(p+h) - f(p)) / h, weighted by 1/sigma
        column[point] =
          ((baseValues[point] - funcPlus(data.x[point])) * invDelta) /
          sigma[point];
      }
    } else {
      const minusParams = params.slice();
      minusParams[param] -= delta;
      const funcMinus = parameterizedFunction(minusParams);
      const invTwoDelta = 1 / (2 * delta);
      for (let point = 0; point < nbPoints; point++) {
        column[point] =
          ((funcMinus(data.x[point]) - funcPlus(data.x[point])) * invTwoDelta) /
          sigma[point];
      }
    }
  }

  return columns;
}

/**
 * Relative finite difference step for one parameter: a small fraction of its
 * current magnitude (or of its largest observed magnitude when it is near
 * zero), which keeps the approximation invariant under parameter rescaling.
 * @param value - current parameter value
 * @param typicalScale - largest magnitude seen for this parameter
 */
export function relativeStepSize(value: number, typicalScale: number): number {
  return Math.sqrt(EPSILON) * Math.max(Math.abs(value), typicalScale);
}
