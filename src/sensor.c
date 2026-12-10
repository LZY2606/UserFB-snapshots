// SPDX-FileCopyrightText: 2023 Erin Catto
// SPDX-License-Identifier: MIT

#include "sensor.h"

#include "body.h"
#include "physics_world.h"
#include "platform.h"
#include "qsort.h"
#include "shape.h"
#include "solver_set.h"
#include "task.h"

#include "box2d/collision.h"

#include <stddef.h>

struct b2SensorQueryContext
{
	b2World* world;
	b2SensorTaskContext* taskContext;
	b2Sensor* sensor;
	b2Shape* sensorShape;
	b2WorldTransform transform;
};

// Sensor shapes need to
// - detect begin and end overlap events
// - events must be reported in deterministic order
// - maintain an active list of overlaps for query

// Assumption
// - sensors don't detect shapes on the same body

// Algorithm
// Every sensor overlap is recomputed from a broad-phase query plus an exact distance test.
// A full pass recomputes every sensor (used on the first step and after a full invalidation).
// Steady-state steps only recompute sensors that could have changed: a sensor is affected when
// it is itself a changed shape or when a changed shape currently overlaps it or was listed as an
// overlap of it. Unaffected sensors keep their previous overlap list untouched, which is already
// the exact current state.

// Data structures
// Each sensor has a double buffered array of overlaps
// These overlaps use a shape reference with index and generation

void b2CreateSensorState( b2SensorState* state )
{
	state->hostChangedShapes = b2CreateBitSet( 256 );
	state->workingChangedShapes = b2CreateBitSet( 256 );
	state->affectedSensors = b2CreateBitSet( 128 );
	state->forceFullRebuild = true;
}

void b2DestroySensorState( b2SensorState* state )
{
	b2DestroyBitSet( &state->hostChangedShapes );
	b2DestroyBitSet( &state->workingChangedShapes );
	b2DestroyBitSet( &state->affectedSensors );
	memset( state, 0, sizeof( b2SensorState ) );
}

void b2InvalidateSensorState( b2World* world )
{
	b2SensorState* state = &world->sensorState;

	// Force every sensor to be recomputed from scratch on the next pass. Any accumulated change
	// markers are stale now and get discarded when the pass finishes.
	state->forceFullRebuild = true;
	b2SetBitCountAndClear( &state->hostChangedShapes, b2GetIdCapacity( &world->shapeIdPool ) );
	for ( int i = 0; i < world->workerCount; ++i )
	{
		b2SetBitCountAndClear( &world->taskContexts.data[i].sensorChangedShapes,
							   b2GetIdCapacity( &world->shapeIdPool ) );
	}
}

void b2SensorState_MarkShape( b2World* world, int shapeId )
{
	// No sensors means no overlap tracking: avoid the bitset write and any growth on busy
	// sensor-free scenes.
	if ( world->sensors.count == 0 )
	{
		return;
	}

	B2_ASSERT( 0 <= shapeId );
	b2SetBitGrow( &world->sensorState.hostChangedShapes, (uint32_t)shapeId );
}

void b2SensorState_MarkShapeWorker( b2World* world, int workerIndex, int shapeId )
{
	if ( world->sensors.count == 0 )
	{
		return;
	}

	B2_ASSERT( 0 <= workerIndex && workerIndex < world->taskContexts.count );
	B2_ASSERT( 0 <= shapeId );
	b2BitSet* bitSet = &world->taskContexts.data[workerIndex].sensorChangedShapes;
	b2SetBitGrow( bitSet, (uint32_t)shapeId );
}

static bool b2SensorQueryCallback( int proxyId, uint64_t userData, void* context )
{
	B2_UNUSED( proxyId );

	int shapeId = (int)userData;

	struct b2SensorQueryContext* queryContext = context;
	b2Shape* sensorShape = queryContext->sensorShape;
	int sensorShapeId = sensorShape->id;

	if ( shapeId == sensorShapeId )
	{
		return true;
	}

	b2World* world = queryContext->world;
	b2Shape* otherShape = b2Array_Get( world->shapes, shapeId );

	// Are sensor events enabled on the other shape?
	if ( otherShape->enableSensorEvents == false )
	{
		return true;
	}

	// Skip shapes on the same body
	if ( otherShape->bodyId == sensorShape->bodyId )
	{
		return true;
	}

	// Check filter
	if ( b2ShouldFiltersCollide( sensorShape->filter, otherShape->filter ) == false )
	{
		return true;
	}

	// Custom user filter
	if ( sensorShape->enableCustomFiltering || otherShape->enableCustomFiltering )
	{
		b2CustomFilterCallbackFcn* customFilterFcn = queryContext->world->customFilterFcn;
		if ( customFilterFcn != NULL )
		{
			b2ShapeId idA = { sensorShapeId + 1, world->worldId, sensorShape->generation };
			b2ShapeId idB = { shapeId + 1, world->worldId, otherShape->generation };
			bool shouldCollide = customFilterFcn( idA, idB, queryContext->world->customFilterContext );
			if ( shouldCollide == false )
			{
				return true;
			}
		}
	}

	// The relative pose is differenced in double so sensor overlap stays exact far from the origin
	b2WorldTransform otherTransform = b2GetBodyTransform( world, otherShape->bodyId );

	b2DistanceInput input;
	input.proxyA = b2MakeShapeDistanceProxy( sensorShape );
	input.proxyB = b2MakeShapeDistanceProxy( otherShape );
	input.transform = b2InvMulWorldTransforms( queryContext->transform, otherTransform );
	input.useRadii = true;
	b2SimplexCache cache = { 0 };
	b2DistanceOutput output = b2ComputeShapeDistance( &input, &cache, NULL, 0 );

	bool overlaps = output.distance < 10.0f * FLT_EPSILON;
	if ( overlaps == false )
	{
		return true;
	}

	// Record the overlap
	b2Sensor* sensor = queryContext->sensor;
	b2Visitor* shapeRef = b2Array_Emplace( sensor->overlaps2 );
	shapeRef->shapeId = shapeId;
	shapeRef->generation = otherShape->generation;

	return true;
}

// Recompute one sensor's current overlap list from scratch and flag it when the list changed.
// This is the exact per-sensor work the original full pass performed for every sensor.
static void b2RecomputeSensor( b2World* world, int sensorIndex, b2SensorTaskContext* taskContext )
{
	b2Sensor* sensor = b2Array_Get( world->sensors, sensorIndex );
	b2Shape* sensorShape = b2Array_Get( world->shapes, sensor->shapeId );

	// Swap overlap arrays
	b2Array( b2Visitor ) temp = sensor->overlaps1;
	sensor->overlaps1 = sensor->overlaps2;
	sensor->overlaps2 = temp;
	b2Array_Clear( sensor->overlaps2 );

	// Append sensor hits
	int hitCount = sensor->hits.count;
	for ( int i = 0; i < hitCount; ++i )
	{
		b2Array_Push( sensor->overlaps2, sensor->hits.data[i] );
	}

	// Clear the hits
	b2Array_Clear( sensor->hits );

	b2Body* body = b2Array_Get( world->bodies, sensorShape->bodyId );
	if ( body->setIndex == b2_disabledSet || sensorShape->enableSensorEvents == false )
	{
		if ( sensor->overlaps1.count != 0 )
		{
			// This sensor is dropping all overlaps because it has been disabled.
			b2SetBit( &taskContext->eventBits, sensorIndex );
		}
		return;
	}

	b2WorldTransform transform = b2GetBodyTransformQuick( world, body );

	struct b2SensorQueryContext queryContext = {
		.world = world,
		.taskContext = taskContext,
		.sensor = sensor,
		.sensorShape = sensorShape,
		.transform = transform,
	};

	B2_ASSERT( sensorShape->sensorIndex == sensorIndex );
	b2AABB queryBounds = sensorShape->aabb;

	// Query all trees
	b2DynamicTree* trees = world->broadPhase.trees;
	b2DynamicTree_OverlapAABB( trees + 0, queryBounds, sensorShape->filter.maskBits, b2SensorQueryCallback,
							   &queryContext );
	b2DynamicTree_OverlapAABB( trees + 1, queryBounds, sensorShape->filter.maskBits, b2SensorQueryCallback,
							   &queryContext );
	b2DynamicTree_OverlapAABB( trees + 2, queryBounds, sensorShape->filter.maskBits, b2SensorQueryCallback,
							   &queryContext );

	// Sort the overlaps to enable finding begin and end events.
	{
		b2Visitor* visitors = sensor->overlaps2.data;
#define LESS( i, j ) ( visitors[(int)( i )].shapeId < visitors[(int)( j )].shapeId )
#define SWAP( i, j )                                                                                                   \
	do                                                                                                                 \
	{                                                                                                                  \
		b2Visitor swapTemp = visitors[(int)( i )];                                                                     \
		visitors[(int)( i )] = visitors[(int)( j )];                                                                   \
		visitors[(int)( j )] = swapTemp;                                                                               \
	}                                                                                                                  \
	while ( 0 )

		QSORT( sensor->overlaps2.count, LESS, SWAP );

#undef LESS
#undef SWAP
	}

	// Remove duplicates from overlaps2 (sorted). Duplicates are possible due to the hit events appended earlier.
	int uniqueCount = 0;
	int overlapCount = sensor->overlaps2.count;
	b2Visitor* overlapData = sensor->overlaps2.data;
	for ( int i = 0; i < overlapCount; ++i )
	{
		if ( uniqueCount == 0 || overlapData[i].shapeId != overlapData[uniqueCount - 1].shapeId )
		{
			overlapData[uniqueCount] = overlapData[i];
			uniqueCount += 1;
		}
	}
	sensor->overlaps2.count = uniqueCount;

	int count1 = sensor->overlaps1.count;
	int count2 = sensor->overlaps2.count;
	if ( count1 != count2 )
	{
		// something changed
		b2SetBit( &taskContext->eventBits, sensorIndex );
	}
	else
	{
		for ( int i = 0; i < count1; ++i )
		{
			b2Visitor* s1 = sensor->overlaps1.data + i;
			b2Visitor* s2 = sensor->overlaps2.data + i;

			if ( s1->shapeId != s2->shapeId || s1->generation != s2->generation )
			{
				// something changed
				b2SetBit( &taskContext->eventBits, sensorIndex );
				break;
			}
		}
	}
}

// Full pass: recompute every sensor.
static void b2SensorTask( int startIndex, int endIndex, int threadIndex, void* context )
{
	b2TracyCZoneNC( sensor_task, "Overlap", b2_colorBrown, true );

	b2World* world = context;
	b2SensorTaskContext* taskContext = world->sensorTaskContexts.data + threadIndex;

	B2_ASSERT( startIndex < endIndex );

	for ( int sensorIndex = startIndex; sensorIndex < endIndex; ++sensorIndex )
	{
		b2RecomputeSensor( world, sensorIndex, taskContext );
	}

	b2TracyCZoneEnd( sensor_task );
}

// Context used while gathering the sensors that a changed shape can affect.
struct b2SensorMarkContext
{
	b2World* world;
};

// Broad-phase query that flags every sensor overlapping a changed shape's bounds. This catches
// overlaps that may have begun. The exact overlap decision is left to the sensor recompute, so a
// conservative mark here only costs an extra recompute, never a wrong event.
static bool b2SensorMarkCallback( int proxyId, uint64_t userData, void* context )
{
	B2_UNUSED( proxyId );

	int shapeId = (int)userData;
	struct b2SensorMarkContext* markContext = context;
	b2World* world = markContext->world;
	b2Shape* shape = b2Array_Get( world->shapes, shapeId );

	if ( shape->sensorIndex != B2_NULL_INDEX )
	{
		b2SetBitGrow( &world->sensorState.affectedSensors, (uint32_t)shape->sensorIndex );
	}

	return true;
}

// Build the set of sensors whose overlap list can differ this step.
static void b2GatherAffectedSensors( b2World* world, const b2BitSet* changedShapes )
{
	b2SensorState* state = &world->sensorState;
	b2SetBitCountAndClear( &state->affectedSensors, world->sensors.count );

	struct b2SensorMarkContext markContext = { .world = world };
	b2DynamicTree* trees = world->broadPhase.trees;
	const b2Shape* shapes = world->shapes.data;
	const b2AABB* fatAABBs = world->fatAABBs.data;

	uint32_t blockCount = changedShapes->blockCount;
	for ( uint32_t k = 0; k < blockCount; ++k )
	{
		uint64_t word = changedShapes->bits[k];
		while ( word != 0 )
		{
			uint32_t ctz = b2CTZ64( word );
			int shapeId = (int)( 64 * k + ctz );

			// The slot may have been freed (and possibly recycled) after it was marked. Only live
			// shapes own a proxy and current bounds; freed ids are covered by the overlap scan below.
			if ( shapeId >= world->shapes.count || shapes[shapeId].id != shapeId )
			{
				word = word & ( word - 1 );
				continue;
			}

			const b2Shape* shape = shapes + shapeId;

			// A changed sensor always recomputes itself.
			if ( shape->sensorIndex != B2_NULL_INDEX )
			{
				b2SetBitGrow( &state->affectedSensors, (uint32_t)shape->sensorIndex );
			}

			// Sensors currently overlapping the changed shape's broad-phase bounds. Using the fat
			// AABB and an all-ones mask keeps this conservative.
			b2AABB bounds = fatAABBs[shapeId];
			for ( int t = 0; t < b2_bodyTypeCount; ++t )
			{
				b2DynamicTree_OverlapAABB( trees + t, bounds, ~(uint64_t)0, b2SensorMarkCallback, &markContext );
			}

			word = word & ( word - 1 );
		}
	}

	// Sensors that currently list a changed shape. This catches overlaps that may have ended,
	// including teleports where the shape's new bounds no longer reach the sensor.
	int sensorCount = world->sensors.count;
	for ( int sensorIndex = 0; sensorIndex < sensorCount; ++sensorIndex )
	{
		b2Sensor* sensor = world->sensors.data + sensorIndex;
		int overlapCount = sensor->overlaps2.count;
		const b2Visitor* visitors = sensor->overlaps2.data;
		for ( int i = 0; i < overlapCount; ++i )
		{
			if ( b2GetBit( changedShapes, (uint32_t)visitors[i].shapeId ) )
			{
				b2SetBitGrow( &state->affectedSensors, (uint32_t)sensorIndex );
				break;
			}
		}
	}
}

// Incremental pass: recompute only the affected sensors within the assigned range.
static void b2SensorIncrementalTask( int startIndex, int endIndex, int threadIndex, void* context )
{
	b2TracyCZoneNC( sensor_task, "Overlap Incremental", b2_colorBrown, true );

	b2World* world = context;
	b2SensorTaskContext* taskContext = world->sensorTaskContexts.data + threadIndex;
	const b2BitSet* affected = &world->sensorState.affectedSensors;

	B2_ASSERT( startIndex < endIndex );

	for ( int sensorIndex = startIndex; sensorIndex < endIndex; ++sensorIndex )
	{
		if ( b2GetBit( affected, (uint32_t)sensorIndex ) )
		{
			b2RecomputeSensor( world, sensorIndex, taskContext );
		}
	}

	b2TracyCZoneEnd( sensor_task );
}

// Union the per-worker changed shape bitsets with the host (between-step) bitset.
static void b2CollectChangedShapes( b2World* world )
{
	b2SensorState* state = &world->sensorState;
	int shapeCapacity = b2GetIdCapacity( &world->shapeIdPool );
	uint32_t blockCount = (uint32_t)( ( shapeCapacity + 63 ) / 64 );

	// Grow every change bitset to the full shape id range without clearing existing bits.
	if ( state->hostChangedShapes.blockCount < blockCount )
	{
		b2GrowBitSet( &state->hostChangedShapes, blockCount );
	}
	if ( state->workingChangedShapes.blockCount < blockCount )
	{
		b2GrowBitSet( &state->workingChangedShapes, blockCount );
	}
	for ( int i = 0; i < world->workerCount; ++i )
	{
		b2BitSet* workerSet = &world->taskContexts.data[i].sensorChangedShapes;
		if ( workerSet->blockCount < blockCount )
		{
			b2GrowBitSet( workerSet, blockCount );
		}
	}

	b2BitSet* working = &state->workingChangedShapes;
	for ( uint32_t k = 0; k < blockCount; ++k )
	{
		uint64_t bits = state->hostChangedShapes.bits[k];
		for ( int i = 0; i < world->workerCount; ++i )
		{
			bits |= world->taskContexts.data[i].sensorChangedShapes.bits[k];
		}
		working->bits[k] = bits;
	}
}

void b2BeginSensors( b2World* world )
{
	int sensorCount = world->sensors.count;
	if ( sensorCount == 0 )
	{
		return;
	}

	B2_ASSERT( world->workerCount > 0 );

	for ( int i = 0; i < world->workerCount; ++i )
	{
		b2SetBitCountAndClear( &world->sensorTaskContexts.data[i].eventBits, sensorCount );
	}

	b2SensorState* state = &world->sensorState;

	// A full pass recomputes every sensor once (sensorCount broad-phase queries). The incremental
	// pass instead pays one broad-phase query per changed shape to find the affected sensors, then
	// recomputes only those. When changed shapes outnumber the sensors themselves, the gather cannot
	// possibly save work and just adds queries, so fall back to a full recompute. This keeps busy
	// scenes with few sensors (e.g. a moving pile beside a handful of trigger zones) at the original
	// full-pass cost.
	if ( state->forceFullRebuild )
	{
		b2StageParallelFor( world, b2_taskSensors, &b2SensorTask, sensorCount, 16, world );
		return;
	}

	b2CollectChangedShapes( world );

	int changedCount = b2CountSetBits( &state->workingChangedShapes );
	if ( changedCount >= sensorCount )
	{
		// Incremental gathering would run at least as many queries as a full pass.
		b2StageParallelFor( world, b2_taskSensors, &b2SensorTask, sensorCount, 16, world );
		return;
	}

	b2GatherAffectedSensors( world, &state->workingChangedShapes );

	int minRange = 16;
	b2StageParallelFor( world, b2_taskSensors, &b2SensorIncrementalTask, sensorCount, minRange, world );
}

void b2EndSensors( b2World* world )
{
	int sensorCount = world->sensors.count;
	if ( sensorCount == 0 )
	{
		return;
	}

	b2TracyCZoneNC( sensor_state, "Sensor Events", b2_colorLightSlateGray, true );

	b2BitSet* bitSet = &world->sensorTaskContexts.data[0].eventBits;
	for ( int i = 1; i < world->workerCount; ++i )
	{
		b2InPlaceUnion( bitSet, &world->sensorTaskContexts.data[i].eventBits );
	}

	// Iterate sensors bits and publish events
	// Process sensor state changes. Iterate over set bits
	uint64_t* bits = bitSet->bits;
	uint32_t blockCount = bitSet->blockCount;

	for ( uint32_t k = 0; k < blockCount; ++k )
	{
		uint64_t word = bits[k];
		while ( word != 0 )
		{
			uint32_t ctz = b2CTZ64( word );
			int sensorIndex = (int)( 64 * k + ctz );

			b2Sensor* sensor = b2Array_Get( world->sensors, sensorIndex );
			b2Shape* sensorShape = b2Array_Get( world->shapes, sensor->shapeId );
			b2ShapeId sensorId = { sensor->shapeId + 1, world->worldId, sensorShape->generation };

			int count1 = sensor->overlaps1.count;
			int count2 = sensor->overlaps2.count;
			const b2Visitor* refs1 = sensor->overlaps1.data;
			const b2Visitor* refs2 = sensor->overlaps2.data;

			// overlaps1 can have overlaps that end
			// overlaps2 can have overlaps that begin
			int index1 = 0, index2 = 0;
			while ( index1 < count1 && index2 < count2 )
			{
				const b2Visitor* r1 = refs1 + index1;
				const b2Visitor* r2 = refs2 + index2;
				if ( r1->shapeId == r2->shapeId )
				{
					if ( r1->generation < r2->generation )
					{
						// end
						b2ShapeId visitorId = { r1->shapeId + 1, world->worldId, r1->generation };
						b2SensorEndTouchEvent event = {
							.sensorShapeId = sensorId,
							.visitorShapeId = visitorId,
						};
						b2Array_Push( world->sensorEndEvents[world->endEventArrayIndex], event );
						index1 += 1;
					}
					else if ( r1->generation > r2->generation )
					{
						// begin
						b2ShapeId visitorId = { r2->shapeId + 1, world->worldId, r2->generation };
						b2SensorBeginTouchEvent event = { sensorId, visitorId };
						b2Array_Push( world->sensorBeginEvents, event );
						index2 += 1;
					}
					else
					{
						// persisted
						index1 += 1;
						index2 += 1;
					}
				}
				else if ( r1->shapeId < r2->shapeId )
				{
					// end
					b2ShapeId visitorId = { r1->shapeId + 1, world->worldId, r1->generation };
					b2SensorEndTouchEvent event = { sensorId, visitorId };
					b2Array_Push( world->sensorEndEvents[world->endEventArrayIndex], event );
					index1 += 1;
				}
				else
				{
					// begin
					b2ShapeId visitorId = { r2->shapeId + 1, world->worldId, r2->generation };
					b2SensorBeginTouchEvent event = { sensorId, visitorId };
					b2Array_Push( world->sensorBeginEvents, event );
					index2 += 1;
				}
			}

			while ( index1 < count1 )
			{
				// end
				const b2Visitor* r1 = refs1 + index1;
				b2ShapeId visitorId = { r1->shapeId + 1, world->worldId, r1->generation };
				b2SensorEndTouchEvent event = { sensorId, visitorId };
				b2Array_Push( world->sensorEndEvents[world->endEventArrayIndex], event );
				index1 += 1;
			}

			while ( index2 < count2 )
			{
				// begin
				const b2Visitor* r2 = refs2 + index2;
				b2ShapeId visitorId = { r2->shapeId + 1, world->worldId, r2->generation };
				b2SensorBeginTouchEvent event = { sensorId, visitorId };
				b2Array_Push( world->sensorBeginEvents, event );
				index2 += 1;
			}

			// Clear the smallest set bit
			word = word & ( word - 1 );
		}
	}

	// The changed shape sets have been consumed. Clear them so markers accumulate a fresh set for
	// the next step. The full-rebuild flag is cleared after the first complete pass.
	b2SensorState* state = &world->sensorState;
	state->forceFullRebuild = false;
	b2SetBitCountAndClear( &state->hostChangedShapes, b2GetIdCapacity( &world->shapeIdPool ) );
	for ( int i = 0; i < world->workerCount; ++i )
	{
		b2SetBitCountAndClear( &world->taskContexts.data[i].sensorChangedShapes,
							   b2GetIdCapacity( &world->shapeIdPool ) );
	}

	b2TracyCZoneEnd( sensor_state );
}

void b2DestroySensor( b2World* world, b2Shape* sensorShape )
{
	b2Sensor* sensor = b2Array_Get( world->sensors, sensorShape->sensorIndex );
	for ( int i = 0; i < sensor->overlaps2.count; ++i )
	{
		b2Visitor* ref = sensor->overlaps2.data + i;
		b2SensorEndTouchEvent event = {
			.sensorShapeId =
				{
					.index1 = sensorShape->id + 1,
					.world0 = world->worldId,
					.generation = sensorShape->generation,
				},
			.visitorShapeId =
				{
					.index1 = ref->shapeId + 1,
					.world0 = world->worldId,
					.generation = ref->generation,
				},
		};

		b2Array_Push( world->sensorEndEvents[world->endEventArrayIndex], event );
	}

	// Destroy sensor
	b2Array_Destroy( sensor->hits );
	b2Array_Destroy( sensor->overlaps1 );
	b2Array_Destroy( sensor->overlaps2 );

	int movedIndex = b2Array_RemoveSwap( world->sensors, sensorShape->sensorIndex );
	if ( movedIndex != B2_NULL_INDEX )
	{
		// Fixup moved sensor
		b2Sensor* movedSensor = b2Array_Get( world->sensors, sensorShape->sensorIndex );
		b2Shape* otherSensorShape = b2Array_Get( world->shapes, movedSensor->shapeId );
		otherSensorShape->sensorIndex = sensorShape->sensorIndex;
	}
}
