// SPDX-FileCopyrightText: 2023 Erin Catto
// SPDX-License-Identifier: MIT

#pragma once

#include "bitset.h"
#include "container.h"

typedef struct b2Shape b2Shape;
typedef struct b2World b2World;

// Used to track shapes that hit sensors using time of impact
typedef struct b2SensorHit
{
	int sensorId;
	int visitorId;
} b2SensorHit;

b2DeclareArray( b2SensorHit );

typedef struct b2Visitor
{
	int shapeId;
	uint16_t generation;
} b2Visitor;

b2DeclareArray( b2Visitor );

typedef struct b2Sensor
{
	// todo find a way to pool these
	b2Array( b2Visitor ) hits;
	b2Array( b2Visitor ) overlaps1;
	b2Array( b2Visitor ) overlaps2;
	int shapeId;
} b2Sensor;

b2DeclareArray( b2Sensor );

typedef struct b2SensorTaskContext
{
	b2BitSet eventBits;
} b2SensorTaskContext;

b2DeclareArray( b2SensorTaskContext );

// Incremental sensor overlap tracking.
//
// A full sensor pass queries every sensor against every broad-phase tree every step, which costs
// O(sensors * tree size) even when almost nothing is moving. Instead a steady-state pass only
// recomputes the sensors that can actually have changed because a relevant shape was created,
// destroyed, moved, or had its sensor-relevant state (filter, sensor-event flag) changed.
//
// Two change sets are kept:
// - hostChangedShapes is filled serially by the between-step API (SetTransform, SetFilter, create,
//   destroy, enable/disable, ...).
// - one sensorChangedShapes bitset per worker is filled during the step (every shape on an awake
//   body is marked in the finalize task, which captures all in-step motion including bullets).
// At the start of the sensor pass they are unioned into workingChangedShapes, which is then used
// to gather the affected sensors. The sets are cleared once the pass has consumed them.
typedef struct b2SensorState
{
	// Changes reported serially from the public API between steps.
	b2BitSet hostChangedShapes;

	// Union of hostChangedShapes and every worker's change set for the current pass.
	b2BitSet workingChangedShapes;

	// Sensor indices that must be recomputed during the current pass.
	b2BitSet affectedSensors;

	// True until the first complete pass has run, or after a full invalidation (snapshot restore,
	// custom filter callback change). Forces every sensor to be recomputed regardless of the
	// change sets.
	bool forceFullRebuild;
} b2SensorState;

void b2BeginSensors( b2World* world );
void b2EndSensors( b2World* world );

void b2DestroySensor( b2World* world, b2Shape* sensorShape );

// Lifecycle of the incremental overlap state.
void b2CreateSensorState( b2SensorState* state );
void b2DestroySensorState( b2SensorState* state );

// Drop all cached change state so the next sensor pass rebuilds every sensor from scratch.
void b2InvalidateSensorState( b2World* world );

// Record a between-step (serial) change to a shape's proxy or sensor-relevant state.
void b2SensorState_MarkShape( b2World* world, int shapeId );

// Record an in-step change from a worker task (finalize/CCD). Each worker owns its own bitset.
void b2SensorState_MarkShapeWorker( b2World* world, int workerIndex, int shapeId );
