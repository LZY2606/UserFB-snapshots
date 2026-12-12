/**
 * Normal equations of the weighted least-squares problem.
 * With `J` the weighted residual Jacobian and `r` the weighted residuals:
 * `hessian = JᵀJ`, `gradient = Jᵀr`.
 */
export interface NormalEquations {
  /** n x n symmetric matrix JᵀJ, row-major flat storage */
  hessian: Float64Array;
  /** vector Jᵀr */
  gradient: Float64Array;
  /** diagonal of the Hessian (column squared norms), strictly positive */
  diagonal: Float64Array;
  /** parameters whose Jacobian column is identically zero (fixed or inactive) */
  inactive: Uint8Array;
}

/**
 * Accumulate JᵀJ and Jᵀr from Jacobian columns (one Float64Array per
 * parameter) and the weighted residuals, in a single pass over the points.
 * @param columns - weighted residual Jacobian columns
 * @param residuals - weighted residuals
 */
export function buildNormalEquations(
  columns: Float64Array[],
  residuals: Float64Array,
): NormalEquations {
  const nbParams = columns.length;
  const nbPoints = residuals.length;
  const hessian = new Float64Array(nbParams * nbParams);
  const gradient = new Float64Array(nbParams);
  const diagonal = new Float64Array(nbParams);
  const inactive = new Uint8Array(nbParams);

  for (let point = 0; point < nbPoints; point++) {
    const residual = residuals[point];
    for (let a = 0; a < nbParams; a++) {
      const ja = columns[a][point];
      if (ja === 0) continue;
      gradient[a] += ja * residual;
      const rowOffset = a * nbParams;
      for (let b = 0; b <= a; b++) {
        const jb = columns[b][point];
        hessian[rowOffset + b] += ja * jb;
      }
    }
  }

  for (let a = 0; a < nbParams; a++) {
    const h = hessian[a * nbParams + a];
    if (h > 0) {
      diagonal[a] = h;
    } else {
      // A zero (or cancelled) column carries no information about this
      // parameter: mark it inactive so the solve leaves it untouched.
      diagonal[a] = 1;
      inactive[a] = 1;
    }
    // Accumulation fills the lower triangle (b <= a); mirror it to the upper.
    for (let b = a + 1; b < nbParams; b++) {
      hessian[a * nbParams + b] = hessian[b * nbParams + a];
    }
  }

  return { hessian, gradient, diagonal, inactive };
}

export interface LmStep {
  /** physical parameter step δ = D^{-1/2} z */
  step: Float64Array;
  /** right-hand side of the scaled system, D^{-1/2} g */
  scaledRhs: Float64Array;
  /** solution of the scaled system, z = D^{1/2} δ */
  scaledStep: Float64Array;
}

/**
 * Solve the scaled Levenberg-Marquardt step
 * `(JᵀJ + λ · diag(JᵀJ)) δ = Jᵀr`.
 *
 * The system is rewritten with column scaling `D = diag(JᵀJ)` into
 * `(C + λI) z = D^{-1/2} g`, where `C = D^{-1/2} JᵀJ D^{-1/2}` is the
 * correlation matrix (unit diagonal). This scaling is the key to invariance:
 * the same fit written in different units produces identical scaled equations,
 * and badly scaled columns (e.g. an axis expressed in kilometres) stay solvable
 * in double precision. The physical step is `δ = D^{-1/2} z`.
 * @param equations - normal equations
 * @param damping - current relative damping λ
 * @returns the step, or `null` when the damped matrix is not positive-definite
 */
export function solveLmStep(
  equations: NormalEquations,
  damping: number,
): LmStep | null {
  const { hessian, gradient, diagonal, inactive } = equations;
  const n = diagonal.length;
  const scaled = new Float64Array(n * n);
  const scaledRhs = new Float64Array(n);

  for (let a = 0; a < n; a++) {
    const scaleA = 1 / Math.sqrt(diagonal[a]);
    scaledRhs[a] = inactive[a] ? 0 : gradient[a] * scaleA;
    const rowOffset = a * n;
    for (let b = 0; b <= a; b++) {
      const scaleB = 1 / Math.sqrt(diagonal[b]);
      const value = hessian[rowOffset + b] * scaleA * scaleB;
      scaled[rowOffset + b] = value;
      scaled[b * n + a] = value;
    }
    scaled[rowOffset + a] = inactive[a] ? 1 : 1 + damping;
  }

  const scaledStep = choleskySolve(scaled, scaledRhs, n);
  if (scaledStep === null) return null;

  const step = new Float64Array(n);
  for (let a = 0; a < n; a++) {
    step[a] = inactive[a] ? 0 : scaledStep[a] / Math.sqrt(diagonal[a]);
  }
  return { step, scaledRhs, scaledStep };
}

/**
 * In-place Cholesky solution of a symmetric positive-definite system
 * `A x = b` with flat row-major storage. Returns `null` if `A` is not
 * positive-definite (the caller then increases the damping).
 */
function choleskySolve(
  matrix: Float64Array,
  rhs: Float64Array,
  n: number,
): Float64Array | null {
  const lower = new Float64Array(n * n);
  for (let i = 0; i < n; i++) {
    const rowOffset = i * n;
    for (let j = 0; j <= i; j++) {
      let sum = matrix[rowOffset + j];
      for (let k = 0; k < j; k++) {
        sum -= lower[rowOffset + k] * lower[j * n + k];
      }
      if (i === j) {
        if (sum <= Number.EPSILON * Math.abs(matrix[rowOffset + i] || 1)) {
          return null;
        }
        lower[rowOffset + j] = Math.sqrt(sum);
      } else {
        lower[rowOffset + j] = sum / lower[j * n + j];
      }
    }
  }

  const x = new Float64Array(n);
  for (let i = 0; i < n; i++) {
    let sum = rhs[i];
    const rowOffset = i * n;
    for (let k = 0; k < i; k++) {
      sum -= lower[rowOffset + k] * x[k];
    }
    x[i] = sum / lower[rowOffset + i];
  }
  for (let i = n - 1; i >= 0; i--) {
    let sum = x[i];
    const rowOffset = i * n;
    for (let k = i + 1; k < n; k++) {
      sum -= lower[k * n + i] * x[k];
    }
    x[i] = sum / lower[rowOffset + i];
  }
  return x;
}

/**
 * Predicted reduction of the weighted sum of squares for a linearized step,
 * used as the denominator of the LM gain ratio. It is strictly positive for a
 * positive-definite damped system.
 * @param scaledRhs - D^{-1/2} g
 * @param scaledStep - z = D^{1/2} δ
 * @param damping - current relative damping λ
 */
export function predictedReduction(
  scaledRhs: Float64Array,
  scaledStep: Float64Array,
  damping: number,
): number {
  let linearTerm = 0;
  let squaredTerm = 0;
  for (let i = 0; i < scaledStep.length; i++) {
    linearTerm += scaledRhs[i] * scaledStep[i];
    squaredTerm += scaledStep[i] * scaledStep[i];
  }
  return linearTerm + damping * squaredTerm;
}
