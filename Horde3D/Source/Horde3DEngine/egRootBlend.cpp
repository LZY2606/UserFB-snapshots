// *************************************************************************************************
//
// Horde3D
//   Next-Generation Graphics Engine
// --------------------------------------
// Copyright (C) 2006-2021 Nicolas Schulz and Horde3D team
//
// This software is distributed under the terms of the Eclipse Public License v1.0.
// A copy of the license may be obtained at: http://www.eclipse.org/legal/epl-v10.html
//
// *************************************************************************************************

#include "egRootBlend.h"

#include "egModules.h"
#include "egScene.h"
#include "egModel.h"
#include "egAnimatables.h"
#include "egAnimation.h"
#include "utMath.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>


namespace Horde3D {

namespace {

// -------------------------------------------------------------------------------------------------
// Double precision scalar helpers
// -------------------------------------------------------------------------------------------------

inline bool finiteD( double v )
{
	return std::isfinite( v );
}

inline double clampD( double v, double lo, double hi )
{
	return v < lo ? lo : ( v > hi ? hi : v );
}

struct Vec3d
{
	double x, y, z;
};

struct FrameD
{
	double qx, qy, qz, qw;
	double px, py, pz;
	double sx, sy, sz;
};

struct TrackData
{
	int                      numFrames;    // N from the animation header (>= 2)
	bool                     constant;     // Root entity is a single compressed/constant frame
	double                   fps;
	double                   phase;
	double                   rate;
	std::vector< FrameD >    frames;       // N frames for a complete track, 1 for a constant one
};

struct KeyData
{
	double time;
	double weight;
};

struct PlayerImpl
{
	int                    modelHandle;
	ModelNode              *model;
	JointNode              *root;
	RootBlendWorldPose     start;
	TrackData              actions[2];
	std::vector< KeyData > keys;
	bool                   bound;
	bool                   hasPose;
	RootBlendWorldPose     pose;
};


// -------------------------------------------------------------------------------------------------
// Weight track
// -------------------------------------------------------------------------------------------------

double weightAt( const std::vector< KeyData > &keys, double t )
{
	if( keys.empty() ) return 0.0;  // No keys: second action has weight 0.

	if( t <= keys.front().time ) return keys.front().weight;
	if( t >= keys.back().time ) return keys.back().weight;

	// Keys are strictly increasing, so upper_bound is well defined.
	std::size_t i = 1;
	while( i < keys.size() && keys[i].time <= t ) ++i;
	const KeyData &k0 = keys[i - 1];
	const KeyData &k1 = keys[i];
	const double span = k1.time - k0.time;  // > 0 by validation
	const double a = ( t - k0.time ) / span;
	return k0.weight + ( k1.weight - k0.weight ) * a;
}


// -------------------------------------------------------------------------------------------------
// Gauss-Legendre quadrature (20 point, nodes/weights generated once)
// -------------------------------------------------------------------------------------------------

const int GL_ORDER = 20;
double glNode[GL_ORDER];
double glWeight[GL_ORDER];
bool glInitialized = false;

void initGaussLegendre()
{
	if( glInitialized ) return;
	glInitialized = true;

	for( int i = 0; i < GL_ORDER; ++i )
	{
		double x = std::cos( 3.14159265358979323846 * ( i + 0.75 ) / ( GL_ORDER + 0.5 ) );

		for( int it = 0; it < 200; ++it )
		{
			double pPrev = 1.0;  // P0
			double pCur = x;      // P1
			for( int k = 2; k <= GL_ORDER; ++k )
			{
				double pNext = ( ( 2.0 * k - 1.0 ) * x * pCur - ( k - 1.0 ) * pPrev ) / k;
				pPrev = pCur;
				pCur = pNext;
			}
			// pCur = P_n(x), pPrev = P_{n-1}(x)
			double deriv = GL_ORDER * ( x * pCur - pPrev ) / ( x * x - 1.0 );
			double dx = -pCur / deriv;
			x += dx;
			if( std::fabs( dx ) < 1e-16 ) break;
		}

		glNode[i] = x;

		double pPrev = 1.0, pCur = x;
		for( int k = 2; k <= GL_ORDER; ++k )
		{
			double pNext = ( ( 2.0 * k - 1.0 ) * x * pCur - ( k - 1.0 ) * pPrev ) / k;
			pPrev = pCur;
			pCur = pNext;
		}
		double deriv = GL_ORDER * ( x * pCur - pPrev ) / ( x * x - 1.0 );
		glWeight[i] = 2.0 / ( ( 1.0 - x * x ) * deriv * deriv );
	}
}


// -------------------------------------------------------------------------------------------------
// Per-action body velocity and yaw rate at absolute time t.
//
// The frame coordinate is s = fps * (phase + rate * t). The cycle spans frame indices
// [0, N-1]; the last frame is the period endpoint and there is deliberately no segment from
// the last frame back to the first. Wrapping is done with floor() (cycle count), so negative
// rates and phases are handled correctly.
// -------------------------------------------------------------------------------------------------

struct Coeffs
{
	double  omega;  // Blended/per-action yaw rate about Y in radians per real second
	Vec3d   v;      // Body-frame linear velocity (R(u)^T dp/dt), units per real second
};

Coeffs sampleAction( const TrackData &tr, double t )
{
	Coeffs c;
	c.omega = 0.0;
	c.v.x = c.v.y = c.v.z = 0.0;

	if( tr.constant || tr.rate == 0.0 )
	{
		// A constant root track has no motion derivative; a zero rate freezes it.
		return c;
	}

	const double tau = tr.phase + tr.rate * t;
	const double cycleSeconds = double( tr.numFrames - 1 ) / tr.fps;
	const double cycleIndex = std::floor( tau / cycleSeconds );
	const double u = tau - cycleIndex * cycleSeconds;  // [0, cycleSeconds)
	const double s = u * tr.fps;                       // [0, N-1)

	int seg = ( int ) std::floor( s );
	const int lastSeg = ( int ) tr.frames.size() - 2;
	if( seg < 0 ) seg = 0;
	if( seg > lastSeg ) seg = lastSeg;
	double a = s - seg;
	a = clampD( a, 0.0, 1.0 );

	const FrameD &f0 = tr.frames[seg];
	const FrameD &f1 = tr.frames[seg + 1];

	// Shortest-arc choice exactly like Horde3D::Quaternion::nlerp (dot < 0 flips target).
	const double dot = f0.qx * f1.qx + f0.qy * f1.qy + f0.qz * f1.qz + f0.qw * f1.qw;
	const double sign = dot < 0.0 ? -1.0 : 1.0;
	const double q1x = f1.qx * sign, q1y = f1.qy * sign;
	const double q1z = f1.qz * sign, q1w = f1.qw * sign;

	// Unnormalized linear interpolation in quaternion space. For a valid root track the
	// rotation is pure Y, so the interpolated quaternion stays in the (y, w) plane and its
	// yaw is theta(a) = 2 * atan2(hy(a), hw(a)). Differentiating gives the exact derivative of
	// the nlerp curve (normalization does not change the angle).
	const double hx = ( 1.0 - a ) * f0.qx + a * q1x;
	const double hy = ( 1.0 - a ) * f0.qy + a * q1y;
	const double hz = ( 1.0 - a ) * f0.qz + a * q1z;
	const double hw = ( 1.0 - a ) * f0.qw + a * q1w;

	const double dhyDa = q1y - f0.qy;
	const double dhwDa = q1w - f0.qw;
	const double planeDenom = hy * hy + hw * hw;
	double dthetaDa = 0.0;
	if( planeDenom > 1e-30 )
		dthetaDa = 2.0 * ( hw * dhyDa - hy * dhwDa ) / planeDenom;

	const double daDt = tr.rate * tr.fps;
	c.omega = dthetaDa * daDt;

	// Position is linear in the frame amount: dp/dt = (p1 - p0) * da/dt.
	const double dpxDt = ( f1.px - f0.px ) * daDt;
	const double dpyDt = ( f1.py - f0.py ) * daDt;
	const double dpzDt = ( f1.pz - f0.pz ) * daDt;

	// Rotation matrix of the normalized nlerp quaternion (same coefficient layout as
	// Matrix4f(const Quaternion&), row-major R[r][c] for the M*v convention).
	const double qLenInv = 1.0 / std::sqrt( hx * hx + hy * hy + hz * hz + hw * hw );
	const double qx = hx * qLenInv, qy = hy * qLenInv;
	const double qz = hz * qLenInv, qw = hw * qLenInv;

	const double x2 = qx + qx, y2 = qy + qy, z2 = qz + qz;
	const double xx = qx * x2, xy = qx * y2, xz = qx * z2;
	const double yy = qy * y2, yz = qy * z2, zz = qz * z2;
	const double wx = qw * x2, wy = qw * y2, wz = qw * z2;

	const double R00 = 1.0 - ( yy + zz ), R01 = xy - wz,       R02 = xz + wy;
	const double R10 = xy + wz,       R11 = 1.0 - ( xx + zz ), R12 = yz - wx;
	const double R20 = xz - wy,       R21 = yz + wx,       R22 = 1.0 - ( xx + yy );

	// v_body = R(u)^T * dp/dt
	c.v.x = R00 * dpxDt + R10 * dpyDt + R20 * dpzDt;
	c.v.y = R01 * dpxDt + R11 * dpyDt + R21 * dpzDt;
	c.v.z = R02 * dpxDt + R12 * dpyDt + R22 * dpzDt;

	return c;
}

Coeffs blendAt( const PlayerImpl &p, double t, double *weightOut = 0 )
{
	const double w = weightAt( p.keys, t );
	if( weightOut ) *weightOut = w;

	const Coeffs c0 = sampleAction( p.actions[0], t );
	const Coeffs c1 = sampleAction( p.actions[1], t );

	Coeffs c;
	c.omega = ( 1.0 - w ) * c0.omega + w * c1.omega;
	c.v.x = ( 1.0 - w ) * c0.v.x + w * c1.v.x;
	c.v.y = ( 1.0 - w ) * c0.v.y + w * c1.v.y;
	c.v.z = ( 1.0 - w ) * c0.v.z + w * c1.v.z;
	return c;
}


// Wrapped frame coordinate (in frame units) that the engine stage should sample so that the
// remaining skeleton uses exactly the same action time as the root integration.
double wrappedFrameTime( const TrackData &tr, double t )
{
	if( tr.constant ) return 0.0;
	const double tau = tr.phase + tr.rate * t;
	const double cycleSeconds = double( tr.numFrames - 1 ) / tr.fps;
	const double cyc = std::floor( tau / cycleSeconds );
	double s = ( tau - cyc * cycleSeconds ) * tr.fps;
	// The engine clamps the last segment at the final frame; keep the coordinate inside the
	// half-open cycle domain.
	const double maxS = double( tr.numFrames - 1 );
	if( s < 0.0 ) s = 0.0;
	if( s >= maxS ) s = 0.0;  // Boundary instant: post-seam first frame for stage sampling.
	return s;
}


// -------------------------------------------------------------------------------------------------
// Segmentation: weight keys plus every integer frame-knot crossing of either action. Cycle
// seams are a subset of the integer crossings (k = m*(N-1)).
// -------------------------------------------------------------------------------------------------

std::vector< double > buildBreaks( const PlayerImpl &p, double t )
{
	std::vector< double > breaks;
	breaks.reserve( 64 );
	breaks.push_back( 0.0 );
	breaks.push_back( t );

	for( std::size_t i = 0; i < p.keys.size(); ++i )
	{
		const double kt = p.keys[i].time;
		if( kt > 0.0 && kt < t ) breaks.push_back( kt );
	}

	for( int a = 0; a < 2; ++a )
	{
		const TrackData &tr = p.actions[a];
		if( tr.constant || tr.rate == 0.0 ) continue;

		const double s0 = tr.fps * tr.phase;
		const double s1 = tr.fps * ( tr.phase + tr.rate * t );
		if( !finiteD( s0 ) || !finiteD( s1 ) ) continue;

		const double lo = std::min( s0, s1 );
		const double hi = std::max( s0, s1 );
		if( hi - lo > 1.0e6 ) continue;  // Pathological parameter: quadrature stays exact at nodes.

		const long kLo = ( long ) std::ceil( lo - 1e-12 );
		const long kHi = ( long ) std::floor( hi + 1e-12 );
		long guard = 0;
		for( long k = kLo; k <= kHi && guard < 200000; ++k, ++guard )
		{
			const double tk = ( double( k ) / tr.fps - tr.phase ) / tr.rate;
			if( tk > 0.0 && tk < t ) breaks.push_back( tk );
		}
	}

	std::sort( breaks.begin(), breaks.end() );

	std::vector< double > unique;
	unique.reserve( breaks.size() );
	for( std::size_t i = 0; i < breaks.size(); ++i )
	{
		const double x = breaks[i];
		if( unique.empty() || std::fabs( x - unique.back() ) > 1e-11 * std::max( 1.0, std::fabs( x ) ) )
			unique.push_back( x );
	}
	return unique;
}


struct IntegrState
{
	double theta, x, y, z;
};


// Integrate one smooth cell [t0, t1] with Gauss-Legendre quadrature. The yaw equation is
// integrated first; the position equation is then integrated with R(theta(t)) evaluated at the
// quadrature nodes (theta at each node is obtained with an independent GL integration of omega).
void integrateCell( const PlayerImpl &p, double t0, double t1, IntegrState &s )
{
	const double dt = t1 - t0;
	if( !( dt > 0.0 ) ) return;

	initGaussLegendre();

	const double half = dt * 0.5;
	const double mid = ( t0 + t1 ) * 0.5;

	// Theta increment over the cell.
	double dTheta = 0.0;
	for( int i = 0; i < GL_ORDER; ++i )
	{
		const double t = mid + half * glNode[i];
		dTheta += glWeight[i] * blendAt( p, t ).omega;
	}
	dTheta *= half;

	// XZ increment with the coupled orientation.
	double dx = 0.0, dz = 0.0;
	for( int i = 0; i < GL_ORDER; ++i )
	{
		const double tn = mid + half * glNode[i];

		// theta(tn) = s.theta + integral of omega over [t0, tn]
		const double subHalf = ( tn - t0 ) * 0.5;
		const double subMid = ( t0 + tn ) * 0.5;
		double thetaN = s.theta;
		double dThetaSub = 0.0;
		for( int j = 0; j < GL_ORDER; ++j )
		{
			const double tj = subMid + subHalf * glNode[j];
			dThetaSub += glWeight[j] * blendAt( p, tj ).omega;
		}
		thetaN += subHalf * dThetaSub;

		const Coeffs c = blendAt( p, tn );
		const double ct = std::cos( thetaN );
		const double st = std::sin( thetaN );

		// dx/dt = R(theta) * v, with the Horde Y-yaw convention
		// R(theta) = [[cos,0, sin],[0,1,0],[-sin,0,cos]]
		const double wx = ct * c.v.x + st * c.v.z;
		const double wz = -st * c.v.x + ct * c.v.z;

		dx += glWeight[i] * wx;
		dz += glWeight[i] * wz;
	}
	dx *= half;
	dz *= half;

	s.theta += dTheta;
	s.x += dx;
	s.z += dz;
	// s.y is intentionally untouched: Y stays at the start value.
}


bool integrateTo( const PlayerImpl &p, double t, RootBlendWorldPose &out )
{
	const std::vector< double > breaks = buildBreaks( p, t );

	IntegrState s;
	s.theta = p.start.yaw;
	s.x = p.start.x;
	s.y = p.start.y;
	s.z = p.start.z;

	for( std::size_t i = 1; i < breaks.size(); ++i )
		integrateCell( p, breaks[i - 1], breaks[i], s );

	if( !finiteD( s.theta ) || !finiteD( s.x ) || !finiteD( s.y ) || !finiteD( s.z ) )
		return false;

	out.yaw = s.theta;
	out.x = s.x;
	out.y = s.y;
	out.z = s.z;
	return true;
}


// -------------------------------------------------------------------------------------------------
// Validation / scene helpers
// -------------------------------------------------------------------------------------------------

bool rigidTransform( const Matrix4f &m )
{
	const Vec3f c0( m.x[0], m.x[1], m.x[2] );
	const Vec3f c1( m.x[4], m.x[5], m.x[6] );
	const Vec3f c2( m.x[8], m.x[9], m.x[10] );

	const float tol = 1.0e-3f;
	if( std::fabs( c0.length() - 1.0f ) > tol ) return false;
	if( std::fabs( c1.length() - 1.0f ) > tol ) return false;
	if( std::fabs( c2.length() - 1.0f ) > tol ) return false;

	if( std::fabs( c0.dot( c1 ) ) > tol ) return false;
	if( std::fabs( c0.dot( c2 ) ) > tol ) return false;
	if( std::fabs( c1.dot( c2 ) ) > tol ) return false;

	const float det = m.determinant();
	return det > 0.99f && det < 1.01f;
}

// Compose the world matrix of a node by walking its rel matrices (does not rely on cached
// absolute matrices, which may be stale before the first scene update).
Matrix4f composeWorld( SceneNode *node )
{
	Matrix4f m = node->getRelTrans();
	for( SceneNode *p = node->getParent(); p != 0; p = p->getParent() )
		m = p->getRelTrans() * m;
	return m;
}

bool validateAction( const RootBlendActionDesc &desc, TrackData &out )
{
	AnimationResource *anim = desc.animation;
	if( anim == 0 ) return false;
	if( anim->getType() != ResourceTypes::Animation ) return false;
	if( !anim->isLoaded() ) return false;

	if( !finiteD( desc.fps ) || desc.fps <= 0.0 ) return false;
	if( !finiteD( desc.phase ) || !finiteD( desc.rate ) ) return false;

	const int numFrames = anim->getElemParamI( AnimationResData::EntityElem, 0,
	                                          AnimationResData::EntFrameCountI );
	if( numFrames < 2 ) return false;

	out.numFrames = numFrames;
	out.fps = desc.fps;
	out.phase = desc.phase;
	out.rate = desc.rate;
	return true;
}

// Extract and validate the root entity track. The root track must contain the full frame set
// (a single-frame compressed constant root is accepted as a zero-derivative track) and may only
// contain XZ translation, pure Y rotation and unit scale.
bool extractRootTrack( AnimationResource *anim, const char *rootName, double fps,
                       double phase, double rate, TrackData &out )
{
	const uint32 nameId = AnimationController::hashName( rootName ? rootName : "" );
	AnimResEntity *entity = anim->findEntity( nameId );
	if( entity == 0 || entity->frames.empty() ) return false;

	const std::size_t frameCount = entity->frames.size();
	const bool constant = ( frameCount == 1 );
	if( !constant && frameCount != ( std::size_t ) out.numFrames ) return false;

	out.constant = constant;
	out.fps = fps;
	out.phase = phase;
	out.rate = rate;
	out.frames.resize( frameCount );

	const float trackTol = 1.0e-4f;
	for( std::size_t i = 0; i < frameCount; ++i )
	{
		const Frame &fr = entity->frames[i];
		FrameD &fd = out.frames[i];

		const float vals[13] = {
			fr.rotQuat.x, fr.rotQuat.y, fr.rotQuat.z, fr.rotQuat.w,
			fr.transVec.x, fr.transVec.y, fr.transVec.z,
			fr.scaleVec.x, fr.scaleVec.y, fr.scaleVec.z
		};
		for( std::size_t k = 0; k < sizeof( vals ) / sizeof( vals[0] ); ++k )
			if( !std::isfinite( vals[k] ) ) return false;

		// Only XZ translation.
		if( std::fabs( fr.transVec.y ) > trackTol ) return false;
		// Only rotation about Y (quaternion x and z components must be zero).
		if( std::fabs( fr.rotQuat.x ) > trackTol || std::fabs( fr.rotQuat.z ) > trackTol )
			return false;
		// Unit scale.
		if( std::fabs( fr.scaleVec.x - 1.0f ) > trackTol ||
		    std::fabs( fr.scaleVec.y - 1.0f ) > trackTol ||
		    std::fabs( fr.scaleVec.z - 1.0f ) > trackTol )
			return false;

		const float qNorm2 = fr.rotQuat.x * fr.rotQuat.x + fr.rotQuat.y * fr.rotQuat.y +
		                     fr.rotQuat.z * fr.rotQuat.z + fr.rotQuat.w * fr.rotQuat.w;
		if( qNorm2 < 0.25f ) return false;  // Degenerate quaternion.

		fd.qx = fr.rotQuat.x; fd.qy = fr.rotQuat.y; fd.qz = fr.rotQuat.z; fd.qw = fr.rotQuat.w;
		fd.px = fr.transVec.x; fd.py = fr.transVec.y; fd.pz = fr.transVec.z;
		fd.sx = fr.scaleVec.x; fd.sy = fr.scaleVec.y; fd.sz = fr.scaleVec.z;
	}

	return true;
}

Matrix4f worldPoseToMatrix( const RootBlendWorldPose &w )
{
	Matrix4f m;  // Identity
	const float c = ( float ) std::cos( w.yaw );
	const float s = ( float ) std::sin( w.yaw );

	// Column-major layout matching Matrix4f(Quaternion(0, sin(yaw/2), 0, cos(yaw/2))).
	m.x[0] = c;    m.x[1] = 0.0f;  m.x[2] = -s;   m.x[3] = 0.0f;
	m.x[4] = 0.0f; m.x[5] = 1.0f;  m.x[6] = 0.0f; m.x[7] = 0.0f;
	m.x[8] = s;    m.x[9] = 0.0f;  m.x[10] = c;   m.x[11] = 0.0f;
	m.x[12] = ( float ) w.x;
	m.x[13] = ( float ) w.y;
	m.x[14] = ( float ) w.z;
	m.x[15] = 1.0f;
	return m;
}

}  // anonymous namespace


// The header only forward-declares RootBlendPlayer::Impl; the full runtime state lives in the
// internal PlayerImpl above.
struct RootBlendPlayer::Impl : PlayerImpl
{
};


// -------------------------------------------------------------------------------------------------
// RootBlendPlayer
// -------------------------------------------------------------------------------------------------

RootBlendPlayer::RootBlendPlayer() :
	_impl( 0 )
{
}


RootBlendPlayer::~RootBlendPlayer()
{
	unbind();
}


bool RootBlendPlayer::init( int modelNode, const char *rootJointName,
                            const RootBlendActionDesc &firstAction,
                            const RootBlendActionDesc &secondAction,
                            const RootBlendWorldPose &startWorld,
                            const RootBlendWeightKey *weightKeys, std::size_t weightKeyCount )
{
	// ---- Validate everything before touching the scene or the existing binding. ----------

	if( rootJointName == 0 || rootJointName[0] == '\0' ) return false;
	if( !finiteD( startWorld.yaw ) || !finiteD( startWorld.x ) ||
	    !finiteD( startWorld.y ) || !finiteD( startWorld.z ) )
		return false;

	if( weightKeyCount > 0 && weightKeys == 0 ) return false;
	for( std::size_t i = 0; i < weightKeyCount; ++i )
	{
		const RootBlendWeightKey &k = weightKeys[i];
		if( !finiteD( k.time ) || !finiteD( k.weight ) ) return false;
		if( k.weight < 0.0 || k.weight > 1.0 ) return false;
		if( i > 0 && !( k.time > weightKeys[i - 1].time ) ) return false;  // Strictly increasing.
	}

	SceneNode *sceneNode = Modules::sceneMan().resolveNodeHandle( ( NodeHandle ) modelNode );
	if( sceneNode == 0 || sceneNode->getType() != SceneNodeTypes::Model ) return false;
	ModelNode *model = static_cast< ModelNode * >( sceneNode );

	// The root must be a direct Joint child of the model with the requested name.
	JointNode *root = 0;
	const std::vector< SceneNode * > &children = model->getChildren();
	for( std::size_t i = 0; i < children.size(); ++i )
	{
		SceneNode *child = children[i];
		if( child->getType() == SceneNodeTypes::Joint && child->getName() == rootJointName )
		{
			root = static_cast< JointNode * >( child );
			break;
		}
	}
	if( root == 0 ) return false;

	// Rigidity checks: the root node itself and the whole ancestor chain above it (the model
	// node and the placement parent). A non-rigid transform cannot represent the rigid world
	// root that the integrator produces.
	if( !rigidTransform( root->getRelTrans() ) ) return false;
	if( !rigidTransform( composeWorld( model ) ) ) return false;

	// Validate both action descriptions and their root tracks (read-only access to resources).
	PlayerImpl candidate;
	candidate.modelHandle = modelNode;
	candidate.model = model;
	candidate.root = root;
	candidate.start = startWorld;
	candidate.bound = false;
	candidate.hasPose = false;

	if( !validateAction( firstAction, candidate.actions[0] ) ) return false;
	if( !validateAction( secondAction, candidate.actions[1] ) ) return false;

	if( !extractRootTrack( firstAction.animation, rootJointName,
	                        firstAction.fps, firstAction.phase, firstAction.rate,
	                        candidate.actions[0] ) )
		return false;
	if( !extractRootTrack( secondAction.animation, rootJointName,
	                       secondAction.fps, secondAction.phase, secondAction.rate,
	                       candidate.actions[1] ) )
		return false;

	candidate.keys.reserve( weightKeyCount );
	for( std::size_t i = 0; i < weightKeyCount; ++i )
		candidate.keys.push_back( KeyData{ weightKeys[i].time, weightKeys[i].weight } );

	// ---- Commit: replace a previous binding of this player, then install the stages. --------

	if( _impl != 0 )
	{
		if( _impl->bound && _impl->model != 0 )
		{
			_impl->model->setupAnimStage( 0, 0, 0, std::string(), false );
			_impl->model->setupAnimStage( 1, 0, 0, std::string(), false );
		}
		delete _impl;
		_impl = 0;
	}

	RootBlendPlayer::Impl *impl = new RootBlendPlayer::Impl();
	*static_cast< PlayerImpl * >( impl ) = candidate;
	impl->bound = true;
	impl->pose = RootBlendWorldPose();

	// Two existing same-layer, non-additive stages. Stage 0 is the first action (weight 1-w),
	// stage 1 is the second action (weight w); the engine's equal-layer normalization blends
	// them exactly with these weights.
	model->setupAnimStage( 0, firstAction.animation, 0, std::string(), false );
	model->setupAnimStage( 1, secondAction.animation, 0, std::string(), false );

	_impl = impl;
	return true;
}


bool RootBlendPlayer::evaluate( double absoluteTime )
{
	if( _impl == 0 || !_impl->bound || _impl->model == 0 || _impl->root == 0 )
		return false;

	// Query range and finiteness are checked before any scene mutation.
	if( !finiteD( absoluteTime ) || absoluteTime < 0.0 || absoluteTime > 30.0 )
		return false;

	PlayerImpl &p = *_impl;

	// Pure integration first; a failure here must leave the scene and cached pose untouched.
	RootBlendWorldPose world;
	if( !integrateTo( p, absoluteTime, world ) ) return false;

	const double w = weightAt( p.keys, absoluteTime );
	const double frameTime0 = wrappedFrameTime( p.actions[0], absoluteTime );
	const double frameTime1 = wrappedFrameTime( p.actions[1], absoluteTime );

	// Make sure ancestor absolute matrices (e.g. a transformed placement parent) are current.
	Modules::sceneMan().updateNodes();

	// Drive the standard two-stage local TRS blend for every bone except the root override.
	p.model->setAnimParams( 0, ( float ) frameTime0, ( float )( 1.0 - w ) );
	p.model->setAnimParams( 1, ( float ) frameTime1, ( float ) w );

	// Run the animation controller and the tree update: all non-root joints get their blended
	// local transforms and the JointNode skin palette is rebuilt. This also writes the animated
	// planar root transform into the root node, which we replace immediately afterwards.
	p.model->update( ModelUpdateFlags::Animation );

	// Remove all planar motion of the animated root and place the integrated world root into
	// the root joint's parent (the ModelNode) coordinate space:
	//   rootRel = modelAbs^-1 * W
	Matrix4f worldMat = worldPoseToMatrix( world );
	Matrix4f rootRel = p.model->getAbsTrans().inverted() * worldMat;
	p.root->setTransform( rootRel );

	// Rebuild the root subtree (root _relModelMat + inverse-bind palette and child chains).
	p.root->updateTree();

	// Run the real ModelNode geometry path: morph application and software skinning with the
	// updated palette (and the engine's own vertex buffers / skinned data, no custom skinner).
	p.model->update( ModelUpdateFlags::Geometry );

	p.pose = world;
	p.hasPose = true;
	return true;
}


bool RootBlendPlayer::getWorldRoot( RootBlendWorldPose &out ) const
{
	if( _impl == 0 || !_impl->bound || !_impl->hasPose ) return false;
	out = _impl->pose;
	return true;
}


void RootBlendPlayer::unbind()
{
	if( _impl == 0 ) return;

	if( _impl->bound && _impl->model != 0 )
	{
		// Release the player's exclusive hold on stages 0 and 1; afterwards the ordinary stage
		// API is usable again.
		_impl->model->setupAnimStage( 0, 0, 0, std::string(), false );
		_impl->model->setupAnimStage( 1, 0, 0, std::string(), false );
	}

	delete _impl;
	_impl = 0;
}


bool RootBlendPlayer::isBound() const
{
	return _impl != 0 && _impl->bound;
}

}  // namespace Horde3D
