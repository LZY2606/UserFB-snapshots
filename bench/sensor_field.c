// SPDX-License-Identifier: MIT
// Warehouse floor replay, seen from above (no gravity).
//
// The pick floor is a grid of static trigger zones with parcels lying around. A few kinematic carts
// drive loops over the floor and shove parcels. Next to the floor is the storage area with a large
// number of parcels at rest. Every 25 steps the dispatcher moves one parcel to a spot on the floor
// without waking it.
//
// Prints sensor event counts, an event digest, a final pose digest and the CPU time spent in
// b2World_Step (the first step separately, it builds everything from scratch).
// Set SENSOR_FIELD_DUMP=<file> to write every sensor event.
//
// usage: sensor_field [zonesX zonesY floorParcels storageParcels carts steps seed]

#include "box2d/box2d.h"
#include "box2d/math_functions.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>

static void HashBytes( uint64_t* h, const void* data, size_t n )
{
	const unsigned char* p = data;
	for ( size_t i = 0; i < n; ++i )
	{
		*h ^= p[i];
		*h *= 1099511628211ull;
	}
}

static uint32_t g_rng = 12345u;

static float RandomFloat( float lo, float hi )
{
	g_rng = g_rng * 1664525u + 1013904223u;
	float t = (float)( g_rng >> 8 ) / 16777216.0f;
	return lo + ( hi - lo ) * t;
}

static double CpuSeconds( void )
{
	struct rusage ru;
	getrusage( RUSAGE_SELF, &ru );
	return (double)ru.ru_utime.tv_sec + 1e-6 * (double)ru.ru_utime.tv_usec + (double)ru.ru_stime.tv_sec +
		   1e-6 * (double)ru.ru_stime.tv_usec;
}

static b2BodyId CreateParcel( b2WorldId worldId, float x, float y, int k )
{
	b2BodyDef bodyDef = b2DefaultBodyDef();
	bodyDef.type = b2_dynamicBody;
	bodyDef.position = (b2Pos){ x + RandomFloat( -0.05f, 0.05f ), y + RandomFloat( -0.05f, 0.05f ) };
	bodyDef.rotation = b2MakeRot( RandomFloat( -3.1f, 3.1f ) );
	bodyDef.linearDamping = 2.0f;
	bodyDef.angularDamping = 2.0f;
	// Parcels come from the previous shift already at rest
	bodyDef.isAwake = false;
	b2BodyId bodyId = b2CreateBody( worldId, &bodyDef );

	b2ShapeDef shapeDef = b2DefaultShapeDef();
	shapeDef.enableSensorEvents = true;
	if ( k % 3 == 0 )
	{
		b2Circle circle = { { 0.0f, 0.0f }, RandomFloat( 0.12f, 0.3f ) };
		b2CreateCircleShape( bodyId, &shapeDef, &circle );
	}
	else
	{
		b2Polygon box = b2MakeBox( RandomFloat( 0.12f, 0.3f ), RandomFloat( 0.12f, 0.3f ) );
		b2CreatePolygonShape( bodyId, &shapeDef, &box );
	}
	return bodyId;
}

int main( int argc, char** argv )
{
	int zonesX = argc > 1 ? atoi( argv[1] ) : 40;
	int zonesY = argc > 2 ? atoi( argv[2] ) : 25;
	int floorCount = argc > 3 ? atoi( argv[3] ) : 2400;
	int storageCount = argc > 4 ? atoi( argv[4] ) : 30000;
	int cartCount = argc > 5 ? atoi( argv[5] ) : 12;
	int stepCount = argc > 6 ? atoi( argv[6] ) : 600;
	g_rng = argc > 7 ? (uint32_t)strtoul( argv[7], NULL, 10 ) : 12345u;

	float pitch = 4.0f;
	float width = pitch * zonesX;
	float height = pitch * zonesY;

	b2WorldDef worldDef = b2DefaultWorldDef();
	worldDef.gravity = (b2Vec2){ 0.0f, 0.0f };
	b2WorldId worldId = b2CreateWorld( &worldDef );

	// Walls around the pick floor
	{
		b2BodyDef bodyDef = b2DefaultBodyDef();
		b2BodyId groundId = b2CreateBody( worldId, &bodyDef );
		b2ShapeDef shapeDef = b2DefaultShapeDef();
		b2Segment s1 = { { -1.0f, -1.0f }, { width + 1.0f, -1.0f } };
		b2Segment s2 = { { width + 1.0f, -1.0f }, { width + 1.0f, height + 1.0f } };
		b2Segment s3 = { { width + 1.0f, height + 1.0f }, { -1.0f, height + 1.0f } };
		b2Segment s4 = { { -1.0f, height + 1.0f }, { -1.0f, -1.0f } };
		b2CreateSegmentShape( groundId, &shapeDef, &s1 );
		b2CreateSegmentShape( groundId, &shapeDef, &s2 );
		b2CreateSegmentShape( groundId, &shapeDef, &s3 );
		b2CreateSegmentShape( groundId, &shapeDef, &s4 );
	}

	// Trigger zones, one static body each
	int zoneCount = zonesX * zonesY;
	for ( int j = 0; j < zonesY; ++j )
	{
		for ( int i = 0; i < zonesX; ++i )
		{
			b2BodyDef bodyDef = b2DefaultBodyDef();
			bodyDef.position = (b2Pos){ pitch * ( i + 0.5f ), pitch * ( j + 0.5f ) };
			b2BodyId zoneId = b2CreateBody( worldId, &bodyDef );
			b2ShapeDef shapeDef = b2DefaultShapeDef();
			shapeDef.isSensor = true;
			shapeDef.enableSensorEvents = true;
			b2Polygon box = b2MakeBox( 0.5f * pitch - 0.2f, 0.5f * pitch - 0.2f );
			b2CreatePolygonShape( zoneId, &shapeDef, &box );
		}
	}

	int parcelCount = floorCount + storageCount;
	b2BodyId* parcels = malloc( sizeof( b2BodyId ) * (size_t)( parcelCount > 0 ? parcelCount : 1 ) );

	// Floor parcels on a 1 m lattice, slots picked by a fixed stride so none overlap
	int floorColumns = (int)width;
	int floorSlots = floorColumns * (int)height;
	for ( int k = 0; k < floorCount; ++k )
	{
		int slot = (int)( ( (uint64_t)k * 7919u ) % (uint64_t)floorSlots );
		parcels[k] = CreateParcel( worldId, (float)( slot % floorColumns ) + 0.5f, (float)( slot / floorColumns ) + 0.5f, k );
	}

	// Storage area above the floor, 0.8 m lattice, row by row
	int storageColumns = (int)( width / 0.8f );
	for ( int k = 0; k < storageCount; ++k )
	{
		float x = 0.8f * (float)( k % storageColumns ) + 0.4f;
		float y = height + 4.0f + 0.8f * (float)( k / storageColumns );
		parcels[floorCount + k] = CreateParcel( worldId, x, y, floorCount + k );
	}

	// Carts on rectangular loops
	b2BodyId* carts = malloc( sizeof( b2BodyId ) * (size_t)( cartCount > 0 ? cartCount : 1 ) );
	for ( int c = 0; c < cartCount; ++c )
	{
		b2BodyDef bodyDef = b2DefaultBodyDef();
		bodyDef.type = b2_kinematicBody;
		bodyDef.position = (b2Pos){ RandomFloat( 2.0f, width - 2.0f ), RandomFloat( 2.0f, height - 2.0f ) };
		carts[c] = b2CreateBody( worldId, &bodyDef );
		b2ShapeDef shapeDef = b2DefaultShapeDef();
		shapeDef.enableSensorEvents = true;
		b2Polygon box = b2MakeBox( 0.8f, 0.5f );
		b2CreatePolygonShape( carts[c], &shapeDef, &box );
	}

	uint64_t eventHash = 1469598103934665603ull;
	long beginTotal = 0, endTotal = 0;
	double stepCpu = 0.0;
	double firstStepCpu = 0.0;
	FILE* dump = getenv( "SENSOR_FIELD_DUMP" ) != NULL ? fopen( getenv( "SENSOR_FIELD_DUMP" ), "w" ) : NULL;

	for ( int step = 0; step < stepCount; ++step )
	{
		// Cart steering is open loop so it does not depend on the simulation
		for ( int c = 0; c < cartCount; ++c )
		{
			int phase = ( step / 90 + c ) & 3;
			float speed = 3.0f + 0.25f * (float)( c % 5 );
			b2Vec2 v = phase == 0 ? (b2Vec2){ speed, 0.0f }
					   : phase == 1 ? (b2Vec2){ 0.0f, speed }
					   : phase == 2 ? (b2Vec2){ -speed, 0.0f }
									: (b2Vec2){ 0.0f, -speed };
			b2Body_SetLinearVelocity( carts[c], v );
		}

		// The dispatcher relocates a parcel now and then without waking it
		if ( parcelCount > 0 && step % 25 == 7 )
		{
			int k = (int)( ( (uint32_t)step * 2654435761u ) % (uint32_t)parcelCount );
			float x = pitch * (float)( ( step / 25 ) % zonesX ) + 1.3f;
			float y = pitch * (float)( ( step / 25 * 7 ) % zonesY ) + 2.1f;
			b2Body_SetTransform( parcels[k], (b2Pos){ x, y }, b2MakeRot( 0.3f ) );
		}

		double t0 = CpuSeconds();
		b2World_Step( worldId, 1.0f / 60.0f, 4 );
		if ( step == 0 )
		{
			// The first step builds every pair and overlap from scratch, report it on its own
			firstStepCpu = CpuSeconds() - t0;
		}
		else
		{
			stepCpu += CpuSeconds() - t0;
		}

		b2SensorEvents events = b2World_GetSensorEvents( worldId );
		beginTotal += events.beginCount;
		endTotal += events.endCount;
		HashBytes( &eventHash, &step, sizeof( step ) );
		for ( int i = 0; i < events.beginCount; ++i )
		{
			b2ShapeId a = events.beginEvents[i].sensorShapeId;
			b2ShapeId b = events.beginEvents[i].visitorShapeId;
			int rec[5] = { 1, a.index1, a.generation, b.index1, b.generation };
			HashBytes( &eventHash, rec, sizeof( rec ) );
			if ( dump != NULL )
			{
				fprintf( dump, "%d begin %d:%d %d:%d\n", step, a.index1, a.generation, b.index1, b.generation );
			}
		}
		for ( int i = 0; i < events.endCount; ++i )
		{
			b2ShapeId a = events.endEvents[i].sensorShapeId;
			b2ShapeId b = events.endEvents[i].visitorShapeId;
			int rec[5] = { 2, a.index1, a.generation, b.index1, b.generation };
			HashBytes( &eventHash, rec, sizeof( rec ) );
			if ( dump != NULL )
			{
				fprintf( dump, "%d end %d:%d %d:%d\n", step, a.index1, a.generation, b.index1, b.generation );
			}
		}
	}

	if ( dump != NULL )
	{
		fclose( dump );
	}

	uint64_t poseHash = 1469598103934665603ull;
	for ( int k = 0; k < parcelCount; ++k )
	{
		b2WorldTransform xf = b2Body_GetTransform( parcels[k] );
		HashBytes( &poseHash, &xf, sizeof( xf ) );
	}

	printf( "zones=%d floor_parcels=%d storage_parcels=%d carts=%d steps=%d\n", zoneCount, floorCount, storageCount,
			cartCount, stepCount );
	printf( "awake_bodies=%d\n", b2World_GetAwakeBodyCount( worldId ) );
	printf( "sensor_begin=%ld sensor_end=%ld\n", beginTotal, endTotal );
	printf( "event_digest=%016llx\n", (unsigned long long)eventHash );
	printf( "pose_digest=%016llx\n", (unsigned long long)poseHash );
	printf( "first_step_cpu_ms=%.1f\n", 1000.0 * firstStepCpu );
	printf( "step_cpu_ms=%.1f\n", 1000.0 * stepCpu );

	free( parcels );
	free( carts );
	b2DestroyWorld( worldId );
	return 0;
}
