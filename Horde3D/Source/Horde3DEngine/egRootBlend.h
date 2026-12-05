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

#ifndef _egRootBlend_H_
#define _egRootBlend_H_

#include <cstddef>


namespace Horde3D {

class AnimationResource;

// =================================================================================================
// RootBlendPlayer
//
// Dual-action root-motion player.
//
// The player drives two AnimationResources on the two existing same-layer, non-additive animation
// stages of one ModelNode. All bones except the root joint keep using the engine's standard local
// TRS stage blending. The planar motion of the animated root is discarded and replaced by a world
// root trajectory that is integrated from the two actions' body velocities and yaw rates:
//
//   action time:   tau_j(t) = phase_j + rate_j * t                 (t in absolute seconds)
//   cycle length:  T_j = (N_j - 1) / fps_j                         (N_j = resource frame count)
//   body speed:    v_j = R_j(u)^T * dp_j/dt,  omega_j = dyaw_j/dt  (rate/fps included)
//   blend weight:  w(t) from the key track (second action gets w, first gets 1-w)
//   world root:    dtheta/dt = (1-w)*omega0 + w*omega1
//                  dx/dt     = R(theta) * ((1-w)*v0 + w*v1)
//
// Integration is split at weight keys, frame knots and cycle boundaries and uses the exact
// derivatives of the stored linear position / shortest-arc nlerp rotation curves (no finite
// differences). Evaluation is stateless with respect to the requested time, so times may be
// queried out of order, backwards or interleaved.
//
// Lifetime and ownership
// ----------------------
// * The player does NOT own the AnimationResource objects, the ModelNode or the root JointNode.
//   Both animation resources, the model and all of its nodes must stay valid (loaded and not
//   released/unloaded) until unbind() (or destruction) has returned. The shared animation resources
//   are only read; they are never modified.
// * While bound, the player exclusively owns animation stages 0 and 1 of the model. The application
//   must not reconfigure or drive those stages itself. Other stages are untouched.
// * unbind() (and the destructor) clears stages 0 and 1 so the ordinary stage API can be used
//   again. The player must be unbound/destroyed before h3dRelease() or before the model is removed.
//
// Return values / failure atomicity
// ---------------------------------
// * init() returns false and leaves the player unbound (and any previously successful binding of
//   this player untouched) when any input is invalid: null or wrong-type/unloaded animation,
//   non-finite or non-positive fps, non-finite phase/rate/start pose, missing root joint (no
//   direct Joint child of the model with the given name), a non-rigid root or ancestor transform,
//   null key pointer with a positive key count, non-finite/non-strictly-increasing key times or
//   weights outside [0,1], or an invalid model handle. No scene node, stage or existing world root
//   is modified by a failed init.
// * evaluate() returns false without touching the scene or the cached world root when the player
//   is not bound or the requested time is non-finite or outside the supported range [0, 30]
//   seconds. A successful evaluate() updates the root JointNode, the inverse-bind skin palette,
//   morphs and the software-skinned vertices through the normal ModelNode update path.
// * getWorldRoot() returns false until the first successful evaluate() and after unbind().
// =================================================================================================

struct RootBlendActionDesc
{
	AnimationResource  *animation;  // Shared, fully loaded H3DA resource (never modified by player)
	double              fps;        // Track frames per second; finite and strictly greater than 0
	double              phase;     // Seconds offset: tau = phase + rate * t; finite (may be negative)
	double              rate;       // Signed playback rate in animation-seconds per real-second;
	                                // finite; 0 freezes the action; negative plays backwards
};

struct RootBlendWeightKey
{
	double  time;    // Absolute seconds on the player's time axis; key times strictly increase
	double  weight;  // Blend weight w of the SECOND action; must be within [0, 1]
};

struct RootBlendWorldPose
{
	double  yaw;  // Integrated world yaw about +Y in radians (unwrapped, may exceed +/- pi)
	double  x;    // World position X
	double  y;    // World position Y; stays equal to the start pose Y for the whole query
	double  z;    // World position Z
};


class RootBlendPlayer
{
public:
	RootBlendPlayer();
	~RootBlendPlayer();

	RootBlendPlayer( const RootBlendPlayer & ) = delete;
	RootBlendPlayer &operator=( const RootBlendPlayer & ) = delete;

	// Binds the two actions to modelNode and its direct child Joint named rootJointName.
	// weightKeys/weightKeyCount describe w(t) for the second action; keys are linearly interpolated
	// between keys and clamped to the end values outside the key range. A null pointer with
	// weightKeyCount == 0 yields a constant w = 0 (first action only).
	// See the class documentation for lifetime and failure guarantees.
	bool init( int modelNode, const char *rootJointName,
	          const RootBlendActionDesc &firstAction,
	          const RootBlendActionDesc &secondAction,
	          const RootBlendWorldPose &startWorld,
	          const RootBlendWeightKey *weightKeys, std::size_t weightKeyCount );

	// Evaluates the blend at absolute time absoluteTime (seconds from zero, supported range
	// [0, 30]), integrates the world root and applies the result to the scene graph, including
	// the two-stage skeleton blend, root replacement, skin palette, morph and CPU skinning.
	bool evaluate( double absoluteTime );

	// Copies the world root pose produced by the last successful evaluate().
	bool getWorldRoot( RootBlendWorldPose &out ) const;

	// Releases exclusive ownership of stages 0 and 1. Safe to call multiple times and on an
	// unbound player. Does not modify node transforms.
	void unbind();

	bool isBound() const;

private:
	struct Impl;
	Impl  *_impl;
};

}  // namespace Horde3D

#endif  // _egRootBlend_H_
