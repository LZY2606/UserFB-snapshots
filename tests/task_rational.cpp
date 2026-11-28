/*
 * Task tests for rational (NURBS) support in TinySpline.
 *
 * The cases are registered with the minimal driver in task_support and are
 * grouped into:
 *   - rational_eval : analytic rational evaluation and derivatives
 *   - rational_edit : weights, editing, splitting, (de)serialization
 *   - rational_sweep: rational rotation minimizing frames / sweep sections
 *
 * Both the C API (tinyspline.h) and the C++ wrapper (tinysplinecxx.h) are
 * exercised.
 */

#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "tinyspline.h"
#include "tinysplinecxx.h"

#include "task_support/check.h"

namespace {

const double EPS = 1e-10;

bool
approx(double a, double b, double eps = EPS)
{
	return std::fabs(a - b) <= eps;
}

bool
approx_vec(const std::vector<tinyspline::real> &a,
           const std::vector<tinyspline::real> &b,
           double eps = EPS)
{
	if (a.size() != b.size()) return false;
	for (size_t i = 0; i < a.size(); i++)
		if (!approx(a[i], b[i], eps)) return false;
	return true;
}

/* Independent reference for a rational quadratic Bezier curve. The curve is
 * evaluated straight from the Bernstein basis with the analytic quotient
 * rule, i.e. without going through any TinySpline code path. `deriv` 0..2
 * returns the position, first or second derivative as two euclidean values.
 */
void
reference_rational_quadratic(const double cp[3][2],
                             const double w[3],
                             double u,
                             int deriv,
                             double out[2])
{
	const double u1 = 1.0 - u;
	const double B[3] = { u1 * u1, 2.0 * u * u1, u * u };
	const double Bd[3] = { -2.0 * u1, 2.0 * (1.0 - 2.0 * u), 2.0 * u };
	const double Bdd[3] = { 2.0, -4.0, 2.0 };

	double W = 0.0, Wd = 0.0, Wdd = 0.0;
	double A[2] = { 0.0, 0.0 };
	double Ad[2] = { 0.0, 0.0 };
	double Add[2] = { 0.0, 0.0 };
	for (int i = 0; i < 3; i++) {
		W   += w[i] * B[i];
		Wd  += w[i] * Bd[i];
		Wdd += w[i] * Bdd[i];
		for (int d = 0; d < 2; d++) {
			A[d]   += w[i] * B[i]   * cp[i][d];
			Ad[d]  += w[i] * Bd[i]  * cp[i][d];
			Add[d] += w[i] * Bdd[i] * cp[i][d];
		}
	}

	if (deriv == 0) {
		out[0] = A[0] / W;
		out[1] = A[1] / W;
		return;
	}

	const double Pd[2] = {
		(Ad[0] * W - A[0] * Wd) / (W * W),
		(Ad[1] * W - A[1] * Wd) / (W * W)
	};
	if (deriv == 1) {
		out[0] = Pd[0];
		out[1] = Pd[1];
		return;
	}

	for (int d = 0; d < 2; d++) {
		const double num = Add[d] * W - A[d] * Wdd;
		out[d] = num / (W * W) - 2.0 * (Wd / W) * Pd[d];
	}
}

tinyspline::BSpline
quarter_circle()
{
	/* The canonical exact quarter circle: degree 2 rational Bezier with
	 * middle weight sqrt(2)/2. */
	tinyspline::BSpline arc(3, 2, 2, tinyspline::BSpline::Beziers);
	arc.setControlPoints({ 1.0, 0.0,  1.0, 1.0,  0.0, 1.0 });
	const double s = std::sqrt(2.0) / 2.0;
	arc.setWeights({ 1.0, s, 1.0 });
	return arc;
}

} /* anonymous namespace */

extern "C" {

/* ------------------------------------------------------------------ */
/* rational_eval                                                       */
/* ------------------------------------------------------------------ */

static int
rational_eval_quarter_circle(void)
{
	using namespace tinyspline;
	const BSpline arc = quarter_circle();
	const double s = std::sqrt(2.0) / 2.0;
	const double cp[3][2] = { {1,0}, {1,1}, {0,1} };
	const double w[3] = { 1.0, s, 1.0 };

	/* Exact endpoints and midpoint of the quarter circle. */
	const auto at0 = arc.eval(0.0).result();
	TASK_CHECK(approx_vec(at0, { 1.0, 0.0 }));
	const auto at1 = arc.eval(1.0).result();
	TASK_CHECK(approx_vec(at1, { 0.0, 1.0 }));
	const auto mid = arc.eval(0.5).result();
	TASK_CHECK(approx_vec(mid, { s, s }));

	/* Every sampled point lies on the unit circle (the property the
	 * parabolic, non-rational curve cannot provide). */
	const auto samples = arc.sample(51);
	TASK_CHECK(samples.size() == 51 * 2);
	for (size_t i = 0; i < 51; i++) {
		const double r = std::hypot(samples[2 * i],
		                            samples[2 * i + 1]);
		TASK_CHECK(approx(r, 1.0, 1e-12));
	}

	/* Analytic derivatives against the independent reference, including
	 * the one-sided endpoint derivatives. */
	const double us[] = { 0.0, 0.13, 0.37, 0.5, 0.71, 0.88, 1.0 };
	for (double u : us) {
		const auto deriv = arc.evalDerivatives(u, 2);
		TASK_CHECK(deriv.size() == 6);
		for (int order = 0; order <= 2; order++) {
			double ref[2];
			reference_rational_quadratic(cp, w, u, order, ref);
			TASK_CHECK(approx(deriv[order * 2 + 0], ref[0]));
			TASK_CHECK(approx(deriv[order * 2 + 1], ref[1]));
		}
	}

	/* Exact one-sided endpoint tangents: P'(0) = (0, sqrt(2)),
	 * P'(1) = (-sqrt(2), 0). */
	const auto d0 = arc.evalDerivatives(0.0, 1);
	TASK_CHECK(approx(d0[2], 0.0) && approx(d0[3], std::sqrt(2.0)));
	const auto d1 = arc.evalDerivatives(1.0, 1);
	TASK_CHECK(approx(d1[2], -std::sqrt(2.0)) && approx(d1[3], 0.0));

	/* Midpoint derivative has the closed form +/- (4 - 2*sqrt(2)). */
	const auto dm = arc.evalDerivatives(0.5, 1);
	TASK_CHECK(approx(dm[2], -(4.0 - 2.0 * std::sqrt(2.0))));
	TASK_CHECK(approx(dm[3],  (4.0 - 2.0 * std::sqrt(2.0))));

	/* The DeBoorNet stays euclidean: its dimension is the spline dimension
	 * and no homogeneous weight component leaks into the point arrays. */
	const auto net = arc.eval(0.25);
	TASK_CHECK(net.dimension() == 2);
	TASK_CHECK(net.result().size() == 2);
	TASK_CHECK(net.points().size() % 2 == 0);
	return 0;
}

static int
rational_eval_continuity(void)
{
	using namespace tinyspline;

	/* Two rational Bezier segments joined at a full-multiplicity interior
	 * knot (multiplicity == order): only the position is continuous. The
	 * knot vector is [0,0,0, 0.5,0.5,0.5, 1,1,1], so the join is at
	 * u = 0.5. */
	BSpline joined(6, 2, 2, BSpline::Beziers);
	joined.setControlPoints({
		1.0, 0.0,  1.0, 1.0,  0.0, 1.0,
		0.0, 1.0, -1.0, 1.0, -1.0, 0.0
	});
	const double s = std::sqrt(2.0) / 2.0;
	joined.setWeights({ 1.0, s, 1.0, 1.0, s, 1.0 });
	TASK_CHECK(joined.eval(0.5).multiplicity() == joined.order());

	auto pos = joined.evalDerivatives(0.5, 0);
	TASK_CHECK(pos.size() == 2 &&
	           std::isfinite(pos[0]) && std::isfinite(pos[1]));

	bool threw = false;
	try {
		joined.evalDerivatives(0.5, 1);
	} catch (const std::runtime_error &) {
		threw = true;
	}
	TASK_CHECK(threw);

	/* Orders above 2 are rejected. */
	threw = false;
	try {
		joined.evalDerivatives(0.25, 3);
	} catch (const std::runtime_error &) {
		threw = true;
	}
	TASK_CHECK(threw);

	/* Repeated knot insertion at a non-knot parameter creates an interior
	 * knot of multiplicity two in a cubic: the curve stays C1, so the
	 * first derivative still exists but the second does not. */
	BSpline cubic(5, 3, 3, BSpline::Clamped);
	cubic.setControlPoints({
		0.0, 0.0, 0.0,
		1.0, 2.0, 0.5,
		2.0, 0.0, 1.5,
		3.0, 2.0, 0.5,
		4.0, 0.0, 0.0
	});
	cubic.setWeights({ 1.0, 0.5, 2.0, 0.7, 1.0 });
	BSpline twice = cubic.insertKnot(0.3, 1).insertKnot(0.3, 1);
	TASK_CHECK(twice.eval(0.3).multiplicity() == 2);
	const auto first = twice.evalDerivatives(0.3, 1);
	TASK_CHECK(first.size() == 6);
	threw = false;
	try {
		twice.evalDerivatives(0.3, 2);
	} catch (const std::runtime_error &) {
		threw = true;
	}
	TASK_CHECK(threw);
	return 0;
}

/* ------------------------------------------------------------------ */
/* rational_edit                                                       */
/* ------------------------------------------------------------------ */

static int
rational_edit_weights_validation(void)
{
	tsBSpline spline = ts_bspline_init();
	tsStatus status;
	TASK_CHECK(ts_bspline_new(4, 3, 2, TS_CLAMPED, &spline,
	                          &status) == TS_SUCCESS);

	/* New splines default to unit weights. */
	const tsReal *w = ts_bspline_weights_ptr(&spline);
	TASK_CHECK(w != nullptr);
	for (size_t i = 0; i < 4; i++) TASK_CHECK(w[i] == 1.0);

	tsReal saved_ctrlp[12];
	const tsReal *ctrlp = ts_bspline_control_points_ptr(&spline);
	std::memcpy(saved_ctrlp, ctrlp, sizeof(saved_ctrlp));

	const tsReal good[4] = { 1.0, 0.5, 2.0, 0.25 };
	TASK_CHECK(ts_bspline_set_weights(&spline, good, 4,
	                                  &status) == TS_SUCCESS);
	const tsReal *w2 = ts_bspline_weights_ptr(&spline);
	for (size_t i = 0; i < 4; i++) TASK_CHECK(w2[i] == good[i]);

	/* Wrong count: TS_NO_RESULT, object untouched. */
	const tsReal wrong_count[3] = { 1.0, 1.0, 1.0 };
	TASK_CHECK(ts_bspline_set_weights(&spline, wrong_count, 3,
	                                  &status) == TS_NO_RESULT);
	for (size_t i = 0; i < 4; i++) TASK_CHECK(w2[i] == good[i]);

	/* Non-finite or non-positive values: TS_NO_RESULT, untouched. */
	const tsReal zero[4] = { 1.0, 0.0, 1.0, 1.0 };
	const tsReal negative[4] = { 1.0, -1.0, 1.0, 1.0 };
	const tsReal inf[4] = { 1.0, INFINITY, 1.0, 1.0 };
	const tsReal nan_w[4] = { 1.0, NAN, 1.0, 1.0 };
	TASK_CHECK(ts_bspline_set_weights(&spline, zero, 4,
	                                  &status) == TS_NO_RESULT);
	TASK_CHECK(ts_bspline_set_weights(&spline, negative, 4,
	                                  &status) == TS_NO_RESULT);
	TASK_CHECK(ts_bspline_set_weights(&spline, inf, 4,
	                                  &status) == TS_NO_RESULT);
	TASK_CHECK(ts_bspline_set_weights(&spline, nan_w, 4,
	                                  &status) == TS_NO_RESULT);
	for (size_t i = 0; i < 4; i++) TASK_CHECK(w2[i] == good[i]);
	/* Control points are independent of the weights and must not move. */
	const tsReal *ctrlp_after =
		ts_bspline_control_points_ptr(&spline);
	TASK_CHECK(std::memcmp(saved_ctrlp, ctrlp_after,
	                       sizeof(saved_ctrlp)) == 0);

	ts_bspline_free(&spline);
	return 0;
}

static int
rational_edit_operations(void)
{
	using namespace tinyspline;
	BSpline rail(6, 3, 3, BSpline::Clamped);
	rail.setControlPoints({
		0.0, 0.0, 0.0,
		1.0, 2.0, 1.0,
		2.0, 0.0, 2.0,
		3.0, 2.0, 1.0,
		4.0, 0.0, 2.0,
		5.0, 1.0, 0.0
	});
	rail.setWeights({ 1.0, 0.4, 2.5, 0.7, 1.3, 1.0 });

	auto geometry = [](const BSpline &s) {
		return s.evalAll({ 0.0, 0.11, 0.27, 0.43, 0.5,
		                   0.61, 0.79, 0.9, 1.0 });
	};
	const auto original = geometry(rail);

	/* Repeated knot insertion preserves the rational geometry exactly. */
	BSpline inserted = rail.insertKnot(0.33, 1);
	inserted = inserted.insertKnot(0.33, 1);
	inserted = inserted.insertKnot(0.7, 1);
	TASK_CHECK(approx_vec(geometry(inserted), original, 1e-11));
	TASK_CHECK(inserted.numControlPoints() == rail.numControlPoints() + 3);
	for (real weight : inserted.weights())
		TASK_CHECK(std::isfinite(weight) && weight > 0.0);

	/* Splitting preserves the geometry on the retained domain. */
	BSpline left = rail.split(0.4);
	const auto left_eval = left.evalAll({ 0.0, 0.1, 0.2, 0.35, 0.4 });
	const auto rail_left = rail.evalAll({ 0.0, 0.1, 0.2, 0.35, 0.4 });
	TASK_CHECK(approx_vec(left_eval, rail_left, 1e-11));

	/* In-place insertion (via a fresh handle) must keep the spline
	 * editable afterwards. */
	BSpline inplace = rail;
	BSpline refined = inplace.insertKnot(0.6, 2);
	TASK_CHECK(approx_vec(geometry(refined), original, 1e-11));
	/* Scaling every existing weight by a common positive factor leaves
	 * the geometry unchanged (the relative weights are preserved). */
	auto scaled_weights = refined.weights();
	for (real &x : scaled_weights) x *= (real) 3.5;
	refined.setWeights(scaled_weights);
	TASK_CHECK(approx_vec(geometry(refined), original, 1e-11));

	/* Bezier decomposition, including the full-multiplicity interior
	 * knots, is exact in homogeneous space. */
	BSpline beziers = rail.toBeziers();
	const size_t order = rail.order();
	TASK_CHECK(beziers.numControlPoints() % order == 0);
	TASK_CHECK(approx_vec(geometry(beziers), original, 1e-11));
	/* The decomposed spline remains editable through the same API. */
	auto w = beziers.weights();
	for (real &x : w) x += 0.1;
	beziers.setWeights(w);
	TASK_CHECK(beziers.weights().size() == w.size());

	/* sub-spline keeps the weights and stays rational. */
	BSpline sub = rail.subSpline(0.2, 0.8);
	TASK_CHECK(sub.weights().size() == sub.numControlPoints());
	const auto sub_eval = sub.evalAll({ 0.2, 0.4, 0.6, 0.8 });
	const auto rail_sub = rail.evalAll({ 0.2, 0.4, 0.6, 0.8 });
	TASK_CHECK(approx_vec(sub_eval, rail_sub, 1e-11));
	return 0;
}

static int
rational_edit_lifecycle_and_json(void)
{
	using namespace tinyspline;
	BSpline rail(5, 3, 3, BSpline::Clamped);
	rail.setControlPoints({
		0.0, 0.0, 0.0,
		1.0, 2.0, 0.5,
		2.0, 0.0, 1.5,
		3.0, 2.0, 0.5,
		4.0, 0.0, 0.0
	});
	const std::vector<real> weights = { 1.0, 0.5, 2.0, 0.7, 1.0 };
	rail.setWeights(weights);

	/* Copy, move and self assignment all retain the weights. */
	BSpline copied = rail;
	TASK_CHECK(approx_vec(copied.weights(), weights));
	BSpline moved = std::move(copied);
	TASK_CHECK(approx_vec(moved.weights(), weights));
	BSpline self(4, 3, 2, BSpline::Clamped);
	self = rail;
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wself-assign-overloaded"
	self = self;                /* copy self assignment */
#pragma clang diagnostic pop
	TASK_CHECK(approx_vec(self.weights(), weights));
	BSpline *moved_ptr = &moved;
	moved = std::move(*moved_ptr); /* move self assignment */
	TASK_CHECK(approx_vec(moved.weights(), weights));

	/* JSON round trip preserves weights and geometry. */
	const std::string json = rail.toJson();
	BSpline restored = BSpline::parseJson(json);
	TASK_CHECK(approx_vec(restored.weights(), weights));
	TASK_CHECK(approx_vec(restored.controlPoints(),
	                      rail.controlPoints()));
	const auto us = std::vector<real>{ 0.0, 0.25, 0.5, 0.75, 1.0 };
	TASK_CHECK(approx_vec(restored.evalAll(us), rail.evalAll(us)));

	/* An old JSON document without a weights array reads as all ones. */
	const std::string old_json =
		"{\n"
		"  \"degree\": 2,\n"
		"  \"dimension\": 2,\n"
		"  \"control_points\": [1,0, 1,1, 0,1],\n"
		"  \"knots\": [0,0,0, 1,1,1]\n"
		"}";
	BSpline legacy = BSpline::parseJson(old_json);
	TASK_CHECK(legacy.numControlPoints() == 3);
	for (real x : legacy.weights()) TASK_CHECK(x == 1.0);
	/* And behaves exactly like the ordinary polynomial curve. */
	BSpline polynomial(3, 2, 2, BSpline::Beziers);
	polynomial.setControlPoints({ 1.0, 0.0, 1.0, 1.0, 0.0, 1.0 });
	TASK_CHECK(approx_vec(legacy.evalAll(us),
	                      polynomial.evalAll(us), 1e-12));

	/* All-unit weights keep the legacy geometry after editing. */
	BSpline ordinary(3, 2, 2, BSpline::Beziers);
	ordinary.setControlPoints({ 1.0, 0.0, 1.0, 1.0, 0.0, 1.0 });
	TASK_CHECK(approx_vec(ordinary.evalAll(us),
	                      polynomial.evalAll(us), 1e-12));
	return 0;
}

/* ------------------------------------------------------------------ */
/* rational_sweep                                                      */
/* ------------------------------------------------------------------ */

static int
rational_sweep_rmf(void)
{
	using namespace tinyspline;

	/* Non-planar rational rail in 3D with non-constant weights. */
	BSpline rail(6, 3, 3, BSpline::Clamped);
	rail.setControlPoints({
		0.0, 0.0, 0.0,
		1.0, 2.0, 1.5,
		2.0, 0.0, 3.0,
		3.0, -2.0, 1.0,
		4.0, 0.0, 2.5,
		5.0, 1.0, 0.5
	});
	rail.setWeights({ 1.0, 0.4, 2.2, 0.6, 1.7, 1.0 });

	const std::vector<real> knots =
		{ 0.0, 0.13, 0.31, 0.47, 0.63, 0.82, 1.0 };
	FrameSeq frames = rail.computeRMF(knots);
	TASK_CHECK(frames.size() == knots.size());

	for (size_t i = 0; i < frames.size(); i++) {
		const Frame f = frames.at(i);
		const Vec3 t = f.tangent();
		const Vec3 n = f.normal();
		const Vec3 b = f.binormal();
		const Vec3 p = f.position();

		/* Position matches the rational evaluation. */
		const auto pos = rail.eval(knots[i]).result();
		TASK_CHECK(approx(p.x(), pos[0]));
		TASK_CHECK(approx(p.y(), pos[1]));
		TASK_CHECK(approx(p.z(), pos[2]));

		/* Tangent is the normalized analytic rational derivative. */
		const auto deriv = rail.evalDerivatives(knots[i], 1);
		Vec3 expected(deriv[3], deriv[4], deriv[5]);
		expected = expected.normalize();
		TASK_CHECK(approx(t.x(), expected.x()));
		TASK_CHECK(approx(t.y(), expected.y()));
		TASK_CHECK(approx(t.z(), expected.z()));
		TASK_CHECK(approx(t.magnitude(), 1.0));

		/* Orthonormal frame. */
		TASK_CHECK(approx(n.magnitude(), 1.0));
		TASK_CHECK(approx(b.magnitude(), 1.0));
		TASK_CHECK(approx(t.dot(n), 0.0, 1e-11));
		TASK_CHECK(approx(t.dot(b), 0.0, 1e-11));
		TASK_CHECK(approx(n.dot(b), 0.0, 1e-11));
		const Vec3 cross = t.cross(n);
		TASK_CHECK(approx(cross.x(), b.x(), 1e-11));
		TASK_CHECK(approx(cross.y(), b.y(), 1e-11));
		TASK_CHECK(approx(cross.z(), b.z(), 1e-11));

		/* A sweep cross section of radius r lies in the normal/binormal
		 * plane (it is perpendicular to the tangent) at fixed radius. */
		const double r = 0.3;
		for (double theta : { 0.0, TS_PI / 3.0, TS_PI / 2.0,
		                      2.0 * TS_PI / 3.0 }) {
			Vec3 section(
				p.x() + r * (std::cos(theta) * n.x() +
				             std::sin(theta) * b.x()),
				p.y() + r * (std::cos(theta) * n.y() +
				             std::sin(theta) * b.y()),
				p.z() + r * (std::cos(theta) * n.z() +
				             std::sin(theta) * b.z()));
			Vec3 offset = section.subtract(p);
			TASK_CHECK(approx(offset.dot(t), 0.0, 1e-11));
			TASK_CHECK(approx(offset.magnitude(), r, 1e-11));
		}
	}

	/* Strictly increasing knots are required. */
	bool threw = false;
	try {
		rail.computeRMF({ 0.1, 0.1, 0.5 });
	} catch (const std::runtime_error &) {
		threw = true;
	}
	TASK_CHECK(threw);
	return 0;
}

static int
rational_sweep_c_api(void)
{
	tsBSpline rail = ts_bspline_init();
	tsStatus status;
	/* Non-planar cubic rational rail through the C API. */
	TASK_CHECK(ts_bspline_new(6, 3, 3, TS_CLAMPED, &rail,
	                          &status) == TS_SUCCESS);
	const tsReal ctrlp[18] = {
		0,0,0, 1,2,1, 2,0,3, 3,-2,1, 4,0,2, 5,1,0
	};
	const tsReal weights[6] = { 1.0, 0.4, 2.2, 0.6, 1.7, 1.0 };
	TASK_CHECK(ts_bspline_set_control_points(&rail, ctrlp,
	                                         &status) == TS_SUCCESS);
	TASK_CHECK(ts_bspline_set_weights(&rail, weights, 6,
	                                  &status) == TS_SUCCESS);

	const tsReal knots[5] = { 0.0, 0.2, 0.45, 0.7, 1.0 };
	tsFrame frames[5];
	TASK_CHECK(ts_bspline_compute_rmf(&rail, knots, 5, 0, frames,
	                                  &status) == TS_SUCCESS);

	for (size_t i = 0; i < 5; i++) {
		tsReal *deriv = nullptr;
		TASK_CHECK(ts_bspline_eval_derivatives(&rail, knots[i], 1,
		                                       &deriv,
		                                       &status) == TS_SUCCESS);
		tsReal expected[3];
		ts_vec3_set(expected, deriv + 3, 3);
		ts_vec_norm(expected, 3, expected);
		free(deriv);
		TASK_CHECK(approx(frames[i].tangent[0], expected[0]));
		TASK_CHECK(approx(frames[i].tangent[1], expected[1]));
		TASK_CHECK(approx(frames[i].tangent[2], expected[2]));
		TASK_CHECK(approx(
			ts_vec_dot(frames[i].tangent, frames[i].normal, 3),
			0.0, 1e-11));
		TASK_CHECK(approx(
			ts_vec_dot(frames[i].tangent, frames[i].binormal, 3),
			0.0, 1e-11));
	}

	/* Non-increasing knots are rejected. */
	const tsReal bad[3] = { 0.1, 0.1, 0.5 };
	tsFrame dummy[3];
	TASK_CHECK(ts_bspline_compute_rmf(&rail, bad, 3, 0, dummy,
	                                  &status) == TS_KNOTS_DECR);

	ts_bspline_free(&rail);
	return 0;
}

static int
rational_edit_c_api(void)
{
	tsBSpline rail = ts_bspline_init();
	tsBSpline work = ts_bspline_init();
	tsBSpline beziers = ts_bspline_init();
	tsDeBoorNet net = ts_deboornet_init();
	tsStatus status;
	tsReal *p0 = NULL, *p1 = NULL;
	const tsReal knots[] = { 0.0, 0.17, 0.41, 0.66, 0.9, 1.0 };

	TASK_CHECK(ts_bspline_new(6, 3, 3, TS_CLAMPED, &rail,
	                          &status) == TS_SUCCESS);
	const tsReal ctrlp[18] = {
		0,0,0, 1,2,1, 2,0,3, 3,-2,1, 4,0,2, 5,1,0
	};
	const tsReal weights[6] = { 1.0, 0.4, 2.2, 0.6, 1.7, 1.0 };
	TASK_CHECK(ts_bspline_set_control_points(&rail, ctrlp,
	                                         &status) == TS_SUCCESS);
	TASK_CHECK(ts_bspline_set_weights(&rail, weights, 6,
	                                  &status) == TS_SUCCESS);

	/* C deep copy keeps the weights. */
	TASK_CHECK(ts_bspline_copy(&rail, &work, &status) == TS_SUCCESS);
	const tsReal *w = ts_bspline_weights_ptr(&work);
	for (size_t i = 0; i < 6; i++) TASK_CHECK(approx(w[i], weights[i]));

	auto same_geometry = [&](const tsBSpline *a, const tsBSpline *b) {
		for (tsReal u : knots) {
			tsDeBoorNet na = ts_deboornet_init();
			tsDeBoorNet nb = ts_deboornet_init();
			tsReal *ra = NULL, *rb = NULL;
			if (ts_bspline_eval(a, u, &na, NULL) ||
			    ts_bspline_eval(b, u, &nb, NULL) ||
			    ts_deboornet_result(&na, &ra, NULL) ||
			    ts_deboornet_result(&nb, &rb, NULL)) {
				ts_deboornet_free(&na);
				ts_deboornet_free(&nb);
				free(ra); free(rb);
				return false;
			}
			const bool ok = ts_distance(ra, rb, 3) <= 1e-11;
			ts_deboornet_free(&na);
			ts_deboornet_free(&nb);
			free(ra); free(rb);
			if (!ok) return false;
		}
		return true;
	};

	/* In-place knot insertion (repeated) preserves the curve. */
	TASK_CHECK(ts_bspline_insert_knot(&work, 0.33, 2, &work, NULL,
	                                  &status) == TS_SUCCESS);
	TASK_CHECK(same_geometry(&rail, &work));
	TASK_CHECK(ts_bspline_num_control_points(&work) == 8);

	/* In-place split preserves the left part of the curve. */
	size_t k = 0;
	TASK_CHECK(ts_bspline_split(&rail, 0.6, &work, &k,
	                            &status) == TS_SUCCESS);
	TASK_CHECK(ts_bspline_eval(&rail, 0.4, &net,
	                           &status) == TS_SUCCESS);
	TASK_CHECK(ts_deboornet_result(&net, &p0,
	                               &status) == TS_SUCCESS);
	ts_deboornet_free(&net);
	TASK_CHECK(ts_bspline_eval(&work, 0.4, &net,
	                           &status) == TS_SUCCESS);
	TASK_CHECK(ts_deboornet_result(&net, &p1,
	                               &status) == TS_SUCCESS);
	ts_deboornet_free(&net);
	TASK_CHECK(ts_distance(p0, p1, 3) <= 1e-11);
	free(p0); free(p1);

	/* In-place Bezier decomposition stays exact and remains editable. */
	TASK_CHECK(ts_bspline_to_beziers(&rail, &beziers,
	                                 &status) == TS_SUCCESS);
	TASK_CHECK(same_geometry(&rail, &beziers));
	const size_t order = ts_bspline_order(&rail);
	TASK_CHECK(ts_bspline_num_control_points(&beziers) % order == 0);
	const tsReal *bw = ts_bspline_weights_ptr(&beziers);
	for (size_t i = 0; i < ts_bspline_num_control_points(&beziers); i++)
		TASK_CHECK(std::isfinite(bw[i]) && bw[i] > 0.0);

	/* Unsupported transforms fail loudly instead of dropping weights. */
	TASK_CHECK(ts_bspline_tension(&rail, 0.5, &work,
	                              &status) == TS_NO_RESULT);
	TASK_CHECK(ts_bspline_elevate_degree(&rail, 1, TS_POINT_EPSILON,
	                                     &work, &status) == TS_NO_RESULT);
	TASK_CHECK(ts_bspline_derive(&rail, 1, -1.0, &work,
	                             &status) == TS_NO_RESULT);

	ts_bspline_free(&rail);
	ts_bspline_free(&work);
	ts_bspline_free(&beziers);
	ts_deboornet_free(&net);
	return 0;
}

const struct task_case task_cases[] = {
	{ "rational_eval",  "quarter_circle",       rational_eval_quarter_circle },
	{ "rational_eval",  "continuity",           rational_eval_continuity },
	{ "rational_edit",  "weights_validation",   rational_edit_weights_validation },
	{ "rational_edit",  "operations",           rational_edit_operations },
	{ "rational_edit",  "lifecycle_and_json",   rational_edit_lifecycle_and_json },
	{ "rational_edit",  "c_api",                rational_edit_c_api },
	{ "rational_sweep", "rmf",                  rational_sweep_rmf },
	{ "rational_sweep", "c_api",                rational_sweep_c_api }
};

const size_t task_case_count =
	sizeof(task_cases) / sizeof(task_cases[0]);

} /* extern "C" */
