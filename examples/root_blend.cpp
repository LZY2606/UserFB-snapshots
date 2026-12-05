// *************************************************************************************************
//
// RootBlendPlayer minimal example.
//
// Program-generated H3DA animations and a tiny skinned H3DG mesh; no window, GPU or third-party
// library is required (the engine runs with the Null render device). The example creates two
// root-motion actions, a time-varying blend-weight track, binds a RootBlendPlayer to a model whose
// root joint is a direct child of the model, and evaluates the integrated world root over time.
//
// Build (see task_support/run.sh target):
//   c++ -std=c++14 -DH3D_STATIC_LIBS -DCMAKE -I. \
//       -IHorde3D/Source/Horde3DEngine -IHorde3D/Source/Shared -IHorde3D/Bindings/C++ \
//       -I.task-build examples/root_blend.cpp <engine objects> -o root_blend_example
//
// *************************************************************************************************

#include "egRootBlend.h"
#include "Horde3D.h"
#include "egModules.h"
#include "egAnimation.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <string>
#include <vector>


namespace {

// Minimal little-endian binary writer for the synthetic H3DA/H3DG fixtures.
struct ByteWriter
{
	std::vector< char > data;

	void u32( uint32_t v ) { for( int i = 0; i < 4; ++i ) data.push_back( char( v >> ( 8 * i ) ) ); }
	void u16( unsigned v ) { data.push_back( char( v ) ); data.push_back( char( v >> 8 ) ); }
	void u8( int v ) { data.push_back( char( v ) ); }
	void f32( double v )
	{
		float f = ( float ) v;
		uint32_t bits;
		std::memcpy( &bits, &f, 4 );
		u32( bits );
	}
	void fixedText( const char *s, std::size_t n )
	{
		std::size_t len = std::strlen( s );
		for( std::size_t i = 0; i < n; ++i ) data.push_back( i < len ? s[i] : 0 );
	}
	void yawFrame( double yaw, double x, double y, double z )
	{
		f32( 0.0 );
		f32( std::sin( yaw * 0.5 ) );
		f32( 0.0 );
		f32( std::cos( yaw * 0.5 ) );
		f32( x ); f32( y ); f32( z );
		f32( 1.0 ); f32( 1.0 ); f32( 1.0 );  // Unit scale.
	}
};

struct AnimSpec
{
	std::string name;
	int frames;
	std::vector< double > yaw;
	std::vector< double > px, py, pz;
};

// Builds a version-3 H3DA with one root entity (and an optional limb entity) at N frames.
H3DRes makeAnimation( const char *resName, int numFrames,
                      const AnimSpec &root, const AnimSpec *limb )
{
	ByteWriter b;
	b.fixedText( "H3DA", 4 );
	b.u32( 3 );
	b.u32( limb != 0 ? 2 : 1 );
	b.u32( ( uint32_t ) numFrames );

	const AnimSpec *ents[2] = { &root, limb };
	for( int e = 0; e < ( limb != 0 ? 2 : 1 ); ++e )
	{
		const AnimSpec &a = *ents[e];
		b.fixedText( a.name.c_str(), 256 );
		b.u8( 0 );  // Uncompressed: all frames present.
		for( int i = 0; i < numFrames; ++i )
			b.yawFrame( a.yaw[i], a.px[i], a.py[i], a.pz[i] );
	}

	H3DRes res = h3dAddResource( H3DResTypes::Animation, resName, 0 );
	if( res == 0 || !h3dLoadResource( res, b.data.data(), ( int ) b.data.size() ) )
	{
		std::fprintf( stderr, "Failed to load animation '%s'\n", resName );
		return 0;
	}
	return res;
}

// Builds a tiny H3DG with three root-skinned vertices, one identity inverse-bind joint and a
// single triangle index list.
H3DRes makeGeometry( const char *resName )
{
	ByteWriter b;
	b.fixedText( "H3DG", 4 );
	b.u32( 5 );        // Version 5.
	b.u32( 1 );        // One joint.
	for( int i = 0; i < 16; ++i ) b.f32( i == 0 || i == 5 || i == 10 || i == 15 ? 1.0 : 0.0 );

	b.u32( 6 );        // Six vertex streams.
	b.u32( 3 );        // Three vertices.

	// Stream 0: positions.
	b.u32( 0 ); b.u32( 12 );
	const float positions[3][3] = { { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, 1.0f, 0.0f } };
	for( int v = 0; v < 3; ++v ) for( int c = 0; c < 3; ++c ) b.f32( positions[v][c] );

	// Streams 1..3: normal / tangent / bitangent (signed shorts).
	for( int stream = 1; stream <= 3; ++stream )
	{
		b.u32( ( uint32_t ) stream ); b.u32( 6 );
		for( int v = 0; v < 3; ++v )
			for( int c = 0; c < 3; ++c ) b.u16( c == stream - 1 ? 32767 : 0 );
	}

	// Stream 4: joint indices (all joint 0).
	b.u32( 4 ); b.u32( 4 );
	for( int v = 0; v < 3; ++v ) { b.u8( 0 ); b.u8( 0 ); b.u8( 0 ); b.u8( 0 ); }

	// Stream 5: weights (full weight on joint 0).
	b.u32( 5 ); b.u32( 4 );
	for( int v = 0; v < 3; ++v ) { b.u8( 255 ); b.u8( 0 ); b.u8( 0 ); b.u8( 0 ); }

	// Indices.
	b.u32( 3 );
	b.u32( 0 ); b.u32( 1 ); b.u32( 2 );

	// No morph targets.
	b.u32( 0 );

	H3DRes res = h3dAddResource( H3DResTypes::Geometry, resName, 0 );
	if( res == 0 || !h3dLoadResource( res, b.data.data(), ( int ) b.data.size() ) )
	{
		std::fprintf( stderr, "Failed to load geometry '%s'\n", resName );
		return 0;
	}
	return res;
}

}  // namespace


int main()
{
	// 256 selects the built-in Null render device used by the headless test harness.
	if( !h3dInit( static_cast< H3DRenderDevice::List >( 256 ) ) )
	{
		std::fprintf( stderr, "h3dInit failed\n" );
		return 1;
	}
	h3dSetOption( H3DOptions::FastAnimation, 0.0f );

	// --- Action 0: calm walk, fps 12, gentle right turn, forward X motion. ---------------
	AnimSpec walkRoot;
	walkRoot.name = "root"; walkRoot.frames = 4;
	walkRoot.yaw = { 0.0, 0.10, 0.20, 0.30 };
	walkRoot.px  = { 0.0, 0.6, 1.2, 1.8 };
	walkRoot.py  = { 0.0, 0.0, 0.0, 0.0 };
	walkRoot.pz  = { 0.0, 0.0, 0.0, 0.0 };
	AnimSpec walkLimb;
	walkLimb.name = "limb"; walkLimb.frames = 4;
	walkLimb.yaw = { 0.0, 0.0, 0.0, 0.0 };
	walkLimb.px  = { 0.0, 0.0, 0.0, 0.0 };
	walkLimb.py  = { 0.0, 1.0, 0.0, -1.0 };
	walkLimb.pz  = { 0.0, 0.0, 0.0, 0.0 };
	H3DRes walkAnim = makeAnimation( "example.walk", 4, walkRoot, &walkLimb );

	// --- Action 1: faster run with a stronger turn, fps 18, different timing. ------------
	AnimSpec runRoot;
	runRoot.name = "root"; runRoot.frames = 5;
	runRoot.yaw = { 0.0, -0.20, -0.50, -0.90, -1.30 };
	runRoot.px  = { 0.0, 0.8, 1.6, 2.4, 3.2 };
	runRoot.py  = { 0.0, 0.0, 0.0, 0.0, 0.0 };
	runRoot.pz  = { 0.0, -0.2, -0.4, -0.6, -0.8 };
	AnimSpec runLimb;
	runLimb.name = "limb"; runLimb.frames = 5;
	runLimb.yaw = { 0.0, 0.0, 0.0, 0.0, 0.0 };
	runLimb.px  = { 0.0, 0.0, 0.0, 0.0, 0.0 };
	runLimb.py  = { 0.0, 1.5, 0.0, -1.5, 0.0 };
	runLimb.pz  = { 0.0, 0.0, 0.0, 0.0, 0.0 };
	H3DRes runAnim = makeAnimation( "example.run", 5, runRoot, &runLimb );

	H3DRes geo = makeGeometry( "example.geo" );
	H3DRes material = h3dAddResource( H3DResTypes::Material, "example.material", 0 );
	if( walkAnim == 0 || runAnim == 0 || geo == 0 || material == 0 )
	{
		std::fprintf( stderr, "Resource creation failed\n" );
		h3dRelease();
		return 1;
	}

	// --- Scene hierarchy: transformed rigid parent -> model -> root joint (direct child). -
	H3DNode parent = h3dAddGroupNode( H3DRootNode, "placement" );
	h3dSetNodeTransform( parent, 2.0f, 0.0f, -1.0f, 0.0f, 15.0f, 0.0f, 1.0f, 1.0f, 1.0f );

	H3DNode model = h3dAddModelNode( parent, "character", geo );
	h3dSetNodeParamI( model, H3DModel::SWSkinningI, 1 );  // CPU skinning path.
	h3dAddMeshNode( model, "triangle", material, H3DMeshPrimType::TriangleList, 0, 3, 0, 2 );

	H3DNode rootJoint = h3dAddJointNode( model, "root", 0 );
	H3DNode limbJoint = h3dAddJointNode( rootJoint, "limb", 1 );
	( void ) limbJoint;

	// --- Player configuration. -------------------------------------------------------------
	Horde3D::RootBlendActionDesc first;
	first.animation = static_cast< Horde3D::AnimationResource * >(
		Horde3D::Modules::resMan().resolveResHandle( walkAnim ) );
	first.fps = 12.0;
	first.phase = 0.0;
	first.rate = 1.0;

	Horde3D::RootBlendActionDesc second;
	second.animation = static_cast< Horde3D::AnimationResource * >(
		Horde3D::Modules::resMan().resolveResHandle( runAnim ) );
	second.fps = 18.0;
	second.phase = 0.0;
	second.rate = 1.0;

	// w is the weight of the SECOND (run) action; keys are absolute seconds and strictly
	// increasing; weights stay in [0,1] and are clamped to the end values outside the range.
	const Horde3D::RootBlendWeightKey keys[] = {
		{ 0.0, 0.0 },
		{ 0.5, 0.2 },
		{ 1.5, 0.8 },
		{ 2.5, 1.0 },
	};

	Horde3D::RootBlendWorldPose startWorld{ 0.0, 0.0, 0.0, 0.0 };

	Horde3D::RootBlendPlayer player;
	if( !player.init( model, "root", first, second, startWorld, keys,
	                  sizeof( keys ) / sizeof( keys[0] ) ) )
	{
		std::fprintf( stderr, "RootBlendPlayer::init failed\n" );
		h3dRelease();
		return 1;
	}

	std::printf( "RootBlend example: dual-action integrated root (w = run weight track)\n" );
	for( double t = 0.0; t <= 2.5 + 1e-9; t += 0.25 )
	{
		if( !player.evaluate( t ) )
		{
			std::fprintf( stderr, "evaluate(%.2f) failed\n", t );
			player.unbind();
			h3dRelease();
			return 1;
		}
		Horde3D::RootBlendWorldPose w;
		if( !player.getWorldRoot( w ) )
		{
			std::fprintf( stderr, "getWorldRoot failed\n" );
			player.unbind();
			h3dRelease();
			return 1;
		}
		std::printf( "  t=%4.2f  worldRoot x=%7.3f y=%5.2f z=%7.3f yaw=%7.3f rad (%.1f deg)\n",
		             t, w.x, w.y, w.z, w.yaw, w.yaw * 180.0 / 3.14159265358979323846 );
	}

	// The applied root JointNode world matrix must agree with the read-back world root.
	const float *absMat = 0;
	h3dGetNodeTransMats( rootJoint, 0, &absMat );
	if( absMat != 0 )
		std::printf( "  root joint abs translation from scene graph: (%.3f, %.3f, %.3f)\n",
		             absMat[12], absMat[13], absMat[14] );

	// Release the exclusive stage ownership; ordinary stage playback remains available.
	player.unbind();
	std::printf( "ROOT_BLEND_EXAMPLE_OK\n" );

	h3dRelease();
	return 0;
}
