// *************************************************************************************************
// RootBlendPlayer test suite.
//
// Registered with task_support/driver.c through task_cases/task_case_count; this file has no
// main(). All H3DA and H3DG fixtures are generated programmatically. Numerical expectations are
// checked against an independent double-precision scalar reference (event-partitioned RK4 with
// the exact interpolation-curve derivatives) and against hand-computed anchors. World vertices
// are checked with an independent scalar matrix reference through the real engine skinning path.
// *************************************************************************************************

#include "task_support/check.h"
#include "egRootBlend.h"

#include "Horde3D.h"
#include "egModules.h"
#include "egScene.h"
#include "egModel.h"
#include "egAnimatables.h"
#include "egAnimation.h"
#include "egGeometry.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <limits>
#include <string>
#include <vector>


using namespace Horde3D;

namespace {

const double RB_PI = 3.1415926535897932384626433832795;

// -------------------------------------------------------------------------------------------------
// Small scalar math (double), column-major matrix layout identical to Horde3D::Matrix4f
// -------------------------------------------------------------------------------------------------

struct V3d { double x, y, z; };

struct M4d
{
	double a[16];

	M4d() { for( int i = 0; i < 16; ++i ) a[i] = 0.0; a[0] = a[5] = a[10] = a[15] = 1.0; }
};

M4d m4Trans( double x, double y, double z )
{
	M4d m;
	m.a[12] = x; m.a[13] = y; m.a[14] = z;
	return m;
}

M4d m4RotY( double yaw )
{
	M4d m;
	const double c = std::cos( yaw ), s = std::sin( yaw );
	m.a[0] = c;  m.a[2] = -s;
	m.a[8] = s;  m.a[10] = c;
	return m;
}

M4d m4Mul( const M4d &m1, const M4d &m2 )
{
	M4d r;
	for( int col = 0; col < 4; ++col )
		for( int row = 0; row < 4; ++row )
		{
			double sum = 0.0;
			for( int k = 0; k < 4; ++k )
				sum += m1.a[k * 4 + row] * m2.a[col * 4 + k];
			r.a[col * 4 + row] = sum;
		}
	return r;
}

V3d m4Point( const M4d &m, double x, double y, double z )
{
	return V3d{
		m.a[0] * x + m.a[4] * y + m.a[8] * z + m.a[12],
		m.a[1] * x + m.a[5] * y + m.a[9] * z + m.a[13],
		m.a[2] * x + m.a[6] * y + m.a[10] * z + m.a[14] };
}

// Inverse of a rigid T*R (unit scale, no shear) matrix.
M4d m4InvertRigid( const M4d &m )
{
	M4d r;
	// Rotation part is orthonormal: transpose the 3x3 block.
	for( int col = 0; col < 3; ++col )
		for( int row = 0; row < 3; ++row )
			r.a[col * 4 + row] = m.a[row * 4 + col];
	r.a[15] = 1.0;
	// Translation: r.t = -R^T * t
	const double tx = m.a[12], ty = m.a[13], tz = m.a[14];
	r.a[12] = -( r.a[0] * tx + r.a[4] * ty + r.a[8] * tz );
	r.a[13] = -( r.a[1] * tx + r.a[5] * ty + r.a[9] * tz );
	r.a[14] = -( r.a[2] * tx + r.a[6] * ty + r.a[10] * tz );
	return r;
}

bool nearD( double x, double y, double eps )
{
	return std::isfinite( x ) && std::isfinite( y ) && std::fabs( x - y ) <= eps;
}

bool nearF( float x, float y, float eps )
{
	return std::isfinite( x ) && std::isfinite( y ) && std::fabs( x - y ) <= eps;
}

double angleDiff( double a, double b )
{
	double d = a - b;
	while( d > RB_PI ) d -= 2.0 * RB_PI;
	while( d < -RB_PI ) d += 2.0 * RB_PI;
	return d;
}

// -------------------------------------------------------------------------------------------------
// Programmatic binary builders (little-endian H3DA / H3DG)
// -------------------------------------------------------------------------------------------------

struct Bin
{
	std::vector< char > d;

	void u32( uint32_t v ) { for( int i = 0; i < 4; ++i ) d.push_back( char( v >> ( 8 * i ) ) ); }
	void u16( unsigned v ) { d.push_back( char( v ) ); d.push_back( char( v >> 8 ) ); }
	void u8( int v ) { d.push_back( char( v ) ); }
	void f32( double v )
	{
		float f = ( float ) v;
		uint32_t bits;
		std::memcpy( &bits, &f, 4 );
		u32( bits );
	}
	void text( const char *s, std::size_t n )
	{
		std::size_t len = std::strlen( s );
		for( std::size_t i = 0; i < n; ++i ) d.push_back( i < len ? s[i] : 0 );
	}
	void floats16( const double *m ) { for( int i = 0; i < 16; ++i ) f32( m[i] ); }
};

struct AnimFrameSpec
{
	double yaw = 0.0;
	double x = 0.0, y = 0.0, z = 0.0;
	double sx = 1.0, sy = 1.0, sz = 1.0;
	bool   explicitQuat = false;
	double qx = 0.0, qy = 0.0, qz = 0.0, qw = 1.0;
};

struct AnimEntitySpec
{
	std::string name;
	bool        compressed = false;
	std::vector< AnimFrameSpec > frames;
};

Bin buildAnimation( int numFrames, const std::vector< AnimEntitySpec > &entities )
{
	Bin b;
	b.text( "H3DA", 4 );
	b.u32( 3 );
	b.u32( ( uint32_t ) entities.size() );
	b.u32( ( uint32_t ) numFrames );

	for( std::size_t e = 0; e < entities.size(); ++e )
	{
		const AnimEntitySpec &ent = entities[e];
		b.text( ent.name.c_str(), 256 );
		b.u8( ent.compressed ? 1 : 0 );

		const std::size_t count = ent.compressed ? 1 : ( std::size_t ) numFrames;
		for( std::size_t i = 0; i < count; ++i )
		{
			const AnimFrameSpec &fr = ent.frames[i];
			if( fr.explicitQuat )
			{
				b.f32( fr.qx ); b.f32( fr.qy ); b.f32( fr.qz ); b.f32( fr.qw );
			}
			else
			{
				b.f32( 0.0 );
				b.f32( std::sin( fr.yaw * 0.5 ) );
				b.f32( 0.0 );
				b.f32( std::cos( fr.yaw * 0.5 ) );
			}
			b.f32( fr.x ); b.f32( fr.y ); b.f32( fr.z );
			b.f32( fr.sx ); b.f32( fr.sy ); b.f32( fr.sz );
		}
	}
	return b;
}

struct GeoVertexSpec
{
	double x, y, z;
	int    ji[4];
	int    w[4];
};

struct MorphSpec
{
	std::string name;
	uint32_t    vert;
	double      dx, dy, dz;
};

struct GeoSpec
{
	std::vector< M4d >           invBind;
	std::vector< GeoVertexSpec > verts;
	std::vector< uint32_t >     indices;
	std::vector< MorphSpec >     morphs;
};

Bin buildGeometry( const GeoSpec &g )
{
	Bin b;
	b.text( "H3DG", 4 );
	b.u32( 5 );

	// Joints + inverse bind matrices (column-major x[] order).
	b.u32( ( uint32_t ) g.invBind.size() );
	for( std::size_t j = 0; j < g.invBind.size(); ++j )
		b.floats16( g.invBind[j].a );

	const uint32_t vertCount = ( uint32_t ) g.verts.size();
	b.u32( 6 );          // Number of vertex streams
	b.u32( vertCount ); // Vertex count

	// Stream 0: positions (elem size 12).
	b.u32( 0 ); b.u32( 12 );
	for( std::size_t i = 0; i < g.verts.size(); ++i )
	{
		b.f32( g.verts[i].x );
		b.f32( g.verts[i].y );
		b.f32( g.verts[i].z );
	}

	// Streams 1..3: normal / tangent / bitangent as normalized signed shorts.
	for( int stream = 1; stream <= 3; ++stream )
	{
		b.u32( ( uint32_t ) stream ); b.u32( 6 );
		for( std::size_t i = 0; i < g.verts.size(); ++i )
			for( int c = 0; c < 3; ++c )
				b.u16( c == stream - 1 ? 32767 : 0 );
	}

	// Stream 4: joint indices (4 bytes per vertex).
	b.u32( 4 ); b.u32( 4 );
	for( std::size_t i = 0; i < g.verts.size(); ++i )
		for( int c = 0; c < 4; ++c ) b.u8( g.verts[i].ji[c] );

	// Stream 5: weights (4 bytes per vertex).
	b.u32( 5 ); b.u32( 4 );
	for( std::size_t i = 0; i < g.verts.size(); ++i )
		for( int c = 0; c < 4; ++c ) b.u8( g.verts[i].w[c] );

	// Indices.
	b.u32( ( uint32_t ) g.indices.size() );
	for( std::size_t i = 0; i < g.indices.size(); ++i ) b.u32( g.indices[i] );

	// Morph targets.
	b.u32( ( uint32_t ) g.morphs.size() );
	for( std::size_t m = 0; m < g.morphs.size(); ++m )
	{
		const MorphSpec &mt = g.morphs[m];
		b.text( mt.name.c_str(), 256 );
		b.u32( 1 );                 // One diff
		b.u32( mt.vert );          // Vertex index
		b.u32( 1 );                 // One morph stream
		b.u32( 0 ); b.u32( 12 );    // Position diff stream
		b.f32( mt.dx ); b.f32( mt.dy ); b.f32( mt.dz );
	}
	return b;
}

// -------------------------------------------------------------------------------------------------
// Resource / scene helpers
// -------------------------------------------------------------------------------------------------

int g_nameSeq = 0;

std::string uniqueName( const char *tag )
{
	char buf[ 128 ];
	std::snprintf( buf, sizeof( buf ), "rb_%s_%d", tag, g_nameSeq++ );
	return std::string( buf );
}

H3DRes loadAnimationBlob( const Bin &b, const char *tag )
{
	const std::string name = uniqueName( tag );
	H3DRes r = h3dAddResource( H3DResTypes::Animation, name.c_str(), 0 );
	if( r != 0 ) h3dLoadResource( r, b.d.data(), ( int ) b.d.size() );
	return r;
}

H3DRes loadGeometryBlob( const Bin &b, const char *tag )
{
	const std::string name = uniqueName( tag );
	H3DRes r = h3dAddResource( H3DResTypes::Geometry, name.c_str(), 0 );
	if( r != 0 ) h3dLoadResource( r, b.d.data(), ( int ) b.d.size() );
	return r;
}

AnimationResource *animResource( H3DRes handle )
{
	return static_cast< AnimationResource * >( Modules::resMan().resolveResHandle( handle ) );
}

struct RigOpts
{
	double parentX = 0.0, parentY = 0.0, parentZ = 0.0;
	double parentYawDeg = 0.0;
	double parentScale[3] = { 1.0, 1.0, 1.0 };
	double rootScale[3] = { 1.0, 1.0, 1.0 };
	bool   parentNonUniform = false;
	bool   rootNonUniform = false;
	bool   rootUnderMid = false;
	bool   addSideBranch = true;
	bool   softwareSkinning = true;
	H3DRes sharedGeo = 0;
};

struct Rig
{
	H3DNode parent = 0, model = 0, root = 0, limb = 0, constant = 0, side = 0, mesh = 0;
	H3DRes geo = 0, material = 0;
	ModelNode   *mnode = 0;
	JointNode   *rootNode = 0;
	JointNode   *limbNode = 0;
	JointNode   *sideNode = 0;
	M4d          parentMat;
};

int createRig( const char *tag, const GeoSpec &geoSpec, const RigOpts &o, Rig &r )
{
	r = Rig();
	r.parentMat = m4Mul( m4Trans( o.parentX, o.parentY, o.parentZ ),
	                     m4RotY( o.parentYawDeg * RB_PI / 180.0 ) );

	if( o.sharedGeo != 0 ) r.geo = o.sharedGeo;
	else r.geo = loadGeometryBlob( buildGeometry( geoSpec ), tag );
	TASK_CHECK( r.geo != 0 );

	const std::string matName = uniqueName( ( std::string( tag ) + "_mat" ).c_str() );
	r.material = h3dAddResource( H3DResTypes::Material, matName.c_str(), 0 );
	TASK_CHECK( r.material != 0 );

	const std::string parentName = uniqueName( ( std::string( tag ) + "_place" ).c_str() );
	r.parent = h3dAddGroupNode( H3DRootNode, parentName.c_str() );
	TASK_CHECK( r.parent != 0 );
	h3dSetNodeTransform( r.parent, ( float ) o.parentX, ( float ) o.parentY, ( float ) o.parentZ,
	                     0.0f, ( float ) o.parentYawDeg, 0.0f,
	                     ( float ) o.parentScale[0], ( float ) o.parentScale[1], ( float ) o.parentScale[2] );

	const std::string modelName = uniqueName( ( std::string( tag ) + "_model" ).c_str() );
	r.model = h3dAddModelNode( r.parent, modelName.c_str(), r.geo );
	TASK_CHECK( r.model != 0 );
	h3dSetNodeTransform( r.model, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f, 1.0f );
	if( o.softwareSkinning )
		h3dSetNodeParamI( r.model, H3DModel::SWSkinningI, 1 );

	const std::string meshName = uniqueName( ( std::string( tag ) + "_mesh" ).c_str() );
	r.mesh = h3dAddMeshNode( r.model, meshName.c_str(), r.material,
	                         H3DMeshPrimType::TriangleList, 0, 3, 0, 2 );
	TASK_CHECK( r.mesh != 0 );

	if( o.rootUnderMid )
	{
		H3DNode mid = h3dAddJointNode( r.model, "mid", 5 );
		TASK_CHECK( mid != 0 );
		r.root = h3dAddJointNode( mid, "root", 0 );
	}
	else
	{
		r.root = h3dAddJointNode( r.model, "root", 0 );
	}
	TASK_CHECK( r.root != 0 );
	if( o.rootNonUniform )
		h3dSetNodeTransform( r.root, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
		                      ( float ) o.rootScale[0], ( float ) o.rootScale[1], ( float ) o.rootScale[2] );

	r.limb = h3dAddJointNode( r.root, "limb", 1 );
	TASK_CHECK( r.limb != 0 );
	r.constant = h3dAddJointNode( r.limb, "constant", 2 );
	TASK_CHECK( r.constant != 0 );

	if( o.addSideBranch )
	{
		r.side = h3dAddJointNode( r.root, "side", 9 );
		TASK_CHECK( r.side != 0 );
		// Non-uniform scale on a side branch is allowed and must survive updates.
		h3dSetNodeTransform( r.side, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 2.0f, 1.0f );
	}

	r.mnode = static_cast< ModelNode * >( Modules::sceneMan().resolveNodeHandle( r.model ) );
	r.rootNode = static_cast< JointNode * >( Modules::sceneMan().resolveNodeHandle( r.root ) );
	r.limbNode = static_cast< JointNode * >( Modules::sceneMan().resolveNodeHandle( r.limb ) );
	if( r.side != 0 )
		r.sideNode = static_cast< JointNode * >( Modules::sceneMan().resolveNodeHandle( r.side ) );
	TASK_CHECK( r.mnode != 0 && r.rootNode != 0 && r.limbNode != 0 );

	return 0;
}

// Standard 3-vertex skinned geometry with two non-identity inverse-bind matrices and a morph.
GeoSpec poseGeoSpec()
{
	GeoSpec g;
	g.invBind.push_back( m4Trans( 0.5, -1.0, 0.2 ) );                       // Non-unit invBind 0
	g.invBind.push_back( m4Mul( m4Trans( -0.4, 0.8, -0.3 ), m4RotY( 0.5235987756 ) ) ); // invBind 1

	GeoVertexSpec v0{ 2.0, 0.5, 0.0, { 0, 0, 0, 0 }, { 255, 0, 0, 0 } };
	GeoVertexSpec v1{ 0.0, 1.0, 0.0, { 1, 0, 0, 0 }, { 255, 0, 0, 0 } };
	GeoVertexSpec v2{ 1.0, 2.0, 1.0, { 0, 1, 0, 0 }, { 128, 127, 0, 0 } };
	g.verts.push_back( v0 );
	g.verts.push_back( v1 );
	g.verts.push_back( v2 );
	g.indices = { 0, 1, 2 };

	MorphSpec morph;
	morph.name = "lift";
	morph.vert = 0;
	morph.dx = 0.0; morph.dy = 0.6; morph.dz = 0.0;
	g.morphs.push_back( morph );
	return g;
}

// Minimal geometry (one joint, identity inverse bind) for lifecycle/invalid cases.
GeoSpec simpleGeoSpec()
{
	GeoSpec g;
	g.invBind.push_back( M4d() );
	GeoVertexSpec v0{ 0.0, 0.0, 0.0, { 0, 0, 0, 0 }, { 255, 0, 0, 0 } };
	GeoVertexSpec v1{ 1.0, 0.0, 0.0, { 0, 0, 0, 0 }, { 255, 0, 0, 0 } };
	GeoVertexSpec v2{ 0.0, 1.0, 0.0, { 0, 0, 0, 0 }, { 255, 0, 0, 0 } };
	g.verts.push_back( v0 );
	g.verts.push_back( v1 );
	g.verts.push_back( v2 );
	g.indices = { 0, 1, 2 };
	return g;
}

// Common root tracks used by the integration/pose scenarios.
std::vector< AnimEntitySpec > turnWalkEntities( int n, bool distinctSecond )
{
	AnimEntitySpec root;
	root.name = "root";
	root.frames.resize( n );
	for( int i = 0; i < n; ++i )
	{
		AnimFrameSpec f;
		if( distinctSecond )
		{
			f.yaw = -i * 0.25;
			f.x = i * 1.1;
			f.z = -i * 0.2;
		}
		else
		{
			f.yaw = i * 0.12;
			f.x = i * 0.7;
			f.z = i * 0.15;
		}
		root.frames[i] = f;
	}

	AnimEntitySpec limb;
	limb.name = "limb";
	limb.frames.resize( n );
	for( int i = 0; i < n; ++i )
	{
		AnimFrameSpec f;
		f.yaw = 0.0;
		f.x = 0.0;
		f.y = ( double ) i;   // Exact integer y values for scalar checks
		f.z = 0.0;
		limb.frames[i] = f;
	}

	AnimEntitySpec constant;
	constant.name = "constant";
	constant.compressed = true;
	AnimFrameSpec cf;
	cf.y = 1.0; cf.z = 0.0;
	constant.frames.push_back( cf );

	std::vector< AnimEntitySpec > ents;
	ents.push_back( root );
	ents.push_back( limb );
	ents.push_back( constant );
	return ents;
}

RootBlendActionDesc actionDesc( H3DRes anim, double fps, double phase, double rate )
{
	RootBlendActionDesc d;
	d.animation = animResource( anim );
	d.fps = fps;
	d.phase = phase;
	d.rate = rate;
	return d;
}

int ensureEngine()
{
	TASK_CHECK( h3dInit( static_cast< H3DRenderDevice::List >( 256 ) ) );
	h3dSetOption( H3DOptions::FastAnimation, 0.0f );
	return 0;
}

// -------------------------------------------------------------------------------------------------
// Independent scalar reference: exact curve derivatives + event-partitioned RK4 integration
// -------------------------------------------------------------------------------------------------

struct RefFrame { double qx, qy, qz, qw, px, py, pz; };
struct RefTrack
{
	int N = 2;
	bool constant = false;
	double fps = 1.0, phase = 0.0, rate = 0.0;
	std::vector< RefFrame > f;
};
struct RefKey { double t, w; };
struct RefPose { double yaw, x, y, z; };

double refWeight( const std::vector< RefKey > &keys, double t )
{
	if( keys.empty() ) return 0.0;
	if( t <= keys.front().t ) return keys.front().w;
	if( t >= keys.back().t ) return keys.back().w;
	std::size_t i = 1;
	while( i < keys.size() && keys[i].t <= t ) ++i;
	const double a = ( t - keys[i - 1].t ) / ( keys[i].t - keys[i - 1].t );
	return keys[i - 1].w + ( keys[i].w - keys[i - 1].w ) * a;
}

RefTrack trackFromResource( AnimationResource *ar, double fps, double phase, double rate )
{
	RefTrack tr;
	tr.fps = fps; tr.phase = phase; tr.rate = rate;
	AnimResEntity *ent = ar->findEntity( AnimationController::hashName( "root" ) );
	if( ent == 0 || ent->frames.empty() ) return tr;
	tr.N = ar->getElemParamI( AnimationResData::EntityElem, 0, AnimationResData::EntFrameCountI );
	tr.constant = ( ent->frames.size() == 1 );
	tr.f.resize( ent->frames.size() );
	for( std::size_t i = 0; i < ent->frames.size(); ++i )
	{
		const Frame &fr = ent->frames[i];
		RefFrame &rf = tr.f[i];
		rf.qx = fr.rotQuat.x; rf.qy = fr.rotQuat.y; rf.qz = fr.rotQuat.z; rf.qw = fr.rotQuat.w;
		rf.px = fr.transVec.x; rf.py = fr.transVec.y; rf.pz = fr.transVec.z;
	}
	return tr;
}

void refSample( const RefTrack &tr, double t, double &omega, V3d &v )
{
	omega = 0.0; v = V3d{ 0, 0, 0 };
	if( tr.constant || tr.rate == 0.0 ) return;

	const double tau = tr.phase + tr.rate * t;
	const double T = double( tr.N - 1 ) / tr.fps;
	const double cyc = std::floor( tau / T );
	const double s = ( tau - cyc * T ) * tr.fps;

	int seg = ( int ) std::floor( s );
	const int lastSeg = ( int ) tr.f.size() - 2;
	if( seg < 0 ) seg = 0;
	if( seg > lastSeg ) seg = lastSeg;
	double a = s - seg;
	if( a < 0 ) a = 0; if( a > 1 ) a = 1;

	const RefFrame &f0 = tr.f[seg];
	const RefFrame &f1 = tr.f[seg + 1];
	const double dot = f0.qx * f1.qx + f0.qy * f1.qy + f0.qz * f1.qz + f0.qw * f1.qw;
	const double sg = dot < 0.0 ? -1.0 : 1.0;
	const double q1y = f1.qy * sg, q1w = f1.qw * sg;
	const double hy = ( 1 - a ) * f0.qy + a * q1y;
	const double hw = ( 1 - a ) * f0.qw + a * q1w;
	const double dhy = q1y - f0.qy, dhw = q1w - f0.qw;
	omega = 2.0 * ( hw * dhy - hy * dhw ) / ( hy * hy + hw * hw ) * ( tr.rate * tr.fps );

	const double daDt = tr.rate * tr.fps;
	const double pxdt = ( f1.px - f0.px ) * daDt;
	const double pzdt = ( f1.pz - f0.pz ) * daDt;

	// Rotation of the normalized nlerp quaternion (pure Y in all fixtures).
	const double hx = ( 1 - a ) * f0.qx + a * f1.qx * sg;
	const double hz = ( 1 - a ) * f0.qz + a * f1.qz * sg;
	const double ql = 1.0 / std::sqrt( hx * hx + hy * hy + hz * hz + hw * hw );
	const double qx = hx * ql, qy = hy * ql, qz = hz * ql, qw = hw * ql;
	const double x2 = qx + qx, y2 = qy + qy, z2 = qz + qz;
	const double xx = qx * x2, xy = qx * y2, xz = qx * z2;
	const double yy = qy * y2, yz = qy * z2, zz = qz * z2;
	const double wx = qw * x2, wy = qw * y2, wz = qw * z2;
	const double R00 = 1 - ( yy + zz ), R02 = xz + wy;
	const double R20 = xz - wy, R22 = 1 - ( xx + yy );

	v.x = R00 * pxdt + R20 * pzdt;  // R^T * dp/dt (Y track: py=0)
	v.z = R02 * pxdt + R22 * pzdt;
}

std::vector< double > refBreaks( const std::vector< RefTrack > &acts,
                                 const std::vector< RefKey > &keys, double t,
                                 const std::vector< double > &extraSplits )
{
	std::vector< double > b;
	b.push_back( 0.0 ); b.push_back( t );
	for( std::size_t i = 0; i < keys.size(); ++i )
		if( keys[i].t > 0.0 && keys[i].t < t ) b.push_back( keys[i].t );
	for( std::size_t e = 0; e < extraSplits.size(); ++e )
		if( extraSplits[e] > 0.0 && extraSplits[e] < t ) b.push_back( extraSplits[e] );

	for( std::size_t a = 0; a < acts.size(); ++a )
	{
		const RefTrack &tr = acts[a];
		if( tr.constant || tr.rate == 0.0 ) continue;
		const double s0 = tr.fps * tr.phase;
		const double s1 = tr.fps * ( tr.phase + tr.rate * t );
		const double lo = std::min( s0, s1 ), hi = std::max( s0, s1 );
		long kLo = ( long ) std::ceil( lo - 1e-12 );
		long kHi = ( long ) std::floor( hi + 1e-12 );
		long guard = 0;
		for( long k = kLo; k <= kHi && guard < 200000; ++k, ++guard )
		{
			const double tk = ( double( k ) / tr.fps - tr.phase ) / tr.rate;
			if( tk > 0.0 && tk < t ) b.push_back( tk );
		}
	}
	std::sort( b.begin(), b.end() );
	std::vector< double > u;
	for( std::size_t i = 0; i < b.size(); ++i )
		if( u.empty() || std::fabs( b[i] - u.back() ) > 1e-11 * std::max( 1.0, std::fabs( b[i] ) ) )
			u.push_back( b[i] );
	return u;
}

RefPose refIntegrate( const std::vector< RefTrack > &acts, const std::vector< RefKey > &keys,
                      double t, const RefPose &start, const std::vector< double > &splits = {},
                      double maxStep = 0.002 )
{
	const std::vector< double > br = refBreaks( acts, keys, t, splits );
	double th = start.yaw, px = start.x, py = start.y, pz = start.z;

	for( std::size_t cell = 1; cell < br.size(); ++cell )
	{
		const double t0 = br[cell - 1], t1 = br[cell];
		const double dt = t1 - t0;
		if( !( dt > 0.0 ) ) continue;
		const int n = std::max( 1, ( int ) std::ceil( dt / maxStep ) );
		const double h = dt / n;

		for( int step = 0; step < n; ++step )
		{
			const double tt = t0 + step * h;

			auto deriv = [&]( double tm, double theta, double X, double Z,
			                  double &dth, double &dX, double &dZ )
			{
				const double w = refWeight( keys, tm );
				double o0, o1; V3d v0, v1;
				refSample( acts[0], tm, o0, v0 );
				refSample( acts[1], tm, o1, v1 );
				const double om = ( 1 - w ) * o0 + w * o1;
				const double vx = ( 1 - w ) * v0.x + w * v1.x;
				const double vz = ( 1 - w ) * v0.z + w * v1.z;
				dth = om;
				const double c = std::cos( theta ), s = std::sin( theta );
				dX = c * vx + s * vz;
				dZ = -s * vx + c * vz;
				( void ) X; ( void ) Z;
			};

			double k1t, k1x, k1z;
			deriv( tt, th, px, pz, k1t, k1x, k1z );

			double k2t, k2x, k2z;
			deriv( tt + h * 0.5, th + h * 0.5 * k1t, px + h * 0.5 * k1x, pz + h * 0.5 * k1z,
			       k2t, k2x, k2z );
			double k3t, k3x, k3z;
			deriv( tt + h * 0.5, th + h * 0.5 * k2t, px + h * 0.5 * k2x, pz + h * 0.5 * k2z,
			       k3t, k3x, k3z );
			double k4t, k4x, k4z;
			deriv( tt + h, th + h * k3t, px + h * k3x, pz + h * k3z, k4t, k4x, k4z );

			th += h / 6.0 * ( k1t + 2 * k2t + 2 * k3t + k4t );
			px += h / 6.0 * ( k1x + 2 * k2x + 2 * k3x + k4x );
			pz += h / 6.0 * ( k1z + 2 * k2z + 2 * k3z + k4z );
		}
	}
	return RefPose{ th, px, py, pz };
}

RefPose toRef( const RootBlendWorldPose &w ) { return RefPose{ w.yaw, w.x, w.y, w.z }; }

void refBlendCoeff( const std::vector< RefTrack > &acts, const std::vector< RefKey > &keys,
                    double t, double &omega, V3d &v )
{
	const double w = refWeight( keys, t );
	double o0, o1; V3d v0, v1;
	refSample( acts[0], t, o0, v0 );
	refSample( acts[1], t, o1, v1 );
	omega = ( 1.0 - w ) * o0 + w * o1;
	v.x = ( 1.0 - w ) * v0.x + w * v1.x;
	v.y = ( 1.0 - w ) * v0.y + w * v1.y;
	v.z = ( 1.0 - w ) * v0.z + w * v1.z;
}

// Independent high-precision oracle: the same event partition as the player but a separately
// written 20-point Gauss-Legendre cell integrator. Quadrature nodes are strictly inside cells,
// so knot/seam boundary branch ambiguity never affects the result.
const int REF_GL_ORDER = 20;
double refGlNode[ REF_GL_ORDER ];
double refGlWeight[ REF_GL_ORDER ];
bool refGlReady = false;

void initRefGl()
{
	if( refGlReady ) return;
	refGlReady = true;
	for( int i = 0; i < REF_GL_ORDER; ++i )
	{
		double x = std::cos( RB_PI * ( i + 0.75 ) / ( REF_GL_ORDER + 0.5 ) );
		for( int it = 0; it < 200; ++it )
		{
			double pPrev = 1.0, pCur = x;
			for( int k = 2; k <= REF_GL_ORDER; ++k )
			{
				const double pNext = ( ( 2.0 * k - 1.0 ) * x * pCur - ( k - 1.0 ) * pPrev ) / k;
				pPrev = pCur; pCur = pNext;
			}
			const double deriv = REF_GL_ORDER * ( x * pCur - pPrev ) / ( x * x - 1.0 );
			const double dx = -pCur / deriv;
			x += dx;
			if( std::fabs( dx ) < 1e-16 ) break;
		}
		refGlNode[i] = x;
		double pPrev = 1.0, pCur = x;
		for( int k = 2; k <= REF_GL_ORDER; ++k )
		{
			const double pNext = ( ( 2.0 * k - 1.0 ) * x * pCur - ( k - 1.0 ) * pPrev ) / k;
			pPrev = pCur; pCur = pNext;
		}
		const double deriv = REF_GL_ORDER * ( x * pCur - pPrev ) / ( x * x - 1.0 );
		refGlWeight[i] = 2.0 / ( ( 1.0 - x * x ) * deriv * deriv );
	}
}

RefPose refIntegrateGl( const std::vector< RefTrack > &acts, const std::vector< RefKey > &keys,
                        double t, const RefPose &start,
                        const std::vector< double > &splits = {} )
{
	initRefGl();
	const std::vector< double > br = refBreaks( acts, keys, t, splits );
	double th = start.yaw, px = start.x, py = start.y, pz = start.z;

	for( std::size_t cell = 1; cell < br.size(); ++cell )
	{
		const double t0 = br[cell - 1], t1 = br[cell];
		const double dt = t1 - t0;
		if( !( dt > 0.0 ) ) continue;
		const double half = dt * 0.5, mid = ( t0 + t1 ) * 0.5;

		double dTheta = 0.0;
		for( int i = 0; i < REF_GL_ORDER; ++i )
		{
			const double tn = mid + half * refGlNode[i];
			double om; V3d v;
			refBlendCoeff( acts, keys, tn, om, v );
			dTheta += refGlWeight[i] * om;
		}
		dTheta *= half;

		double dx = 0.0, dz = 0.0;
		for( int i = 0; i < REF_GL_ORDER; ++i )
		{
			const double tn = mid + half * refGlNode[i];
			const double subHalf = ( tn - t0 ) * 0.5;
			const double subMid = ( t0 + tn ) * 0.5;
			double thetaN = th;
			double dSub = 0.0;
			for( int j = 0; j < REF_GL_ORDER; ++j )
			{
				const double tj = subMid + subHalf * refGlNode[j];
				double om; V3d v;
				refBlendCoeff( acts, keys, tj, om, v );
				dSub += refGlWeight[j] * om;
			}
			thetaN += subHalf * dSub;

			double om; V3d v;
			refBlendCoeff( acts, keys, tn, om, v );
			const double c = std::cos( thetaN ), s = std::sin( thetaN );
			dx += refGlWeight[i] * ( c * v.x + s * v.z );
			dz += refGlWeight[i] * ( -s * v.x + c * v.z );
		}
		dx *= half; dz *= half;

		th += dTheta; px += dx; pz += dz;
	}
	return RefPose{ th, px, py, pz };
}

int checkPlayerVsRef( RootBlendPlayer &pl, const std::vector< RefTrack > &refs,
                      const std::vector< RefKey > &keys, const RootBlendWorldPose &start,
                      const std::vector< double > &times, double tol )
{
	for( std::size_t i = 0; i < times.size(); ++i )
	{
		const double t = times[i];
		TASK_CHECK( pl.evaluate( t ) );
		RootBlendWorldPose got;
		TASK_CHECK( pl.getWorldRoot( got ) );
		const RefPose exp = refIntegrateGl( refs, keys, t, toRef( start ) );
		TASK_CHECK( nearD( got.yaw, exp.yaw, tol ) );
		TASK_CHECK( nearD( got.x, exp.x, tol ) );
		TASK_CHECK( nearD( got.y, exp.y, 1e-12 ) );
		TASK_CHECK( nearD( got.z, exp.z, tol ) );
	}
	return 0;
}

void makeRefs( H3DRes a, H3DRes b, double fa, double pa, double ra,
               double fb, double pb, double rb, std::vector< RefTrack > &refs )
{
	refs.clear();
	refs.push_back( trackFromResource( animResource( a ), fa, pa, ra ) );
	refs.push_back( trackFromResource( animResource( b ), fb, pb, rb ) );
}

std::vector< RootBlendWeightKey > keysFrom( const std::vector< RefKey > &rk )
{
	std::vector< RootBlendWeightKey > k;
	for( std::size_t i = 0; i < rk.size(); ++i )
		k.push_back( RootBlendWeightKey{ rk[i].t, rk[i].w } );
	return k;
}

// Read the engine root joint's cached absolute matrix and compare to a world pose.
int checkRootMatrix( const Rig &r, const RootBlendWorldPose &w, double tol )
{
	const float *absMat = 0;
	h3dGetNodeTransMats( r.root, 0, &absMat );
	TASK_CHECK( absMat != 0 );
	TASK_CHECK( nearF( absMat[12], ( float ) w.x, ( float ) tol ) );
	TASK_CHECK( nearF( absMat[13], ( float ) w.y, ( float ) tol ) );
	TASK_CHECK( nearF( absMat[14], ( float ) w.z, ( float ) tol ) );
	const double yawFromMat = std::atan2( -( double ) absMat[2], ( double ) absMat[0] );
	TASK_CHECK( std::fabs( angleDiff( yawFromMat, w.yaw ) ) <= tol );
	return 0;
}

}  // anonymous namespace

// =================================================================================================
// twist group
// =================================================================================================

static int case_twist_short_arc_antipodal()
{
	if( ensureEngine() ) return 1;

	// Action with an explicitly negated quaternion on the first frame (negative identity cover)
	// and a stored target whose shortest arc is -60 degrees.
	AnimEntitySpec root;
	root.name = "root";
	root.frames.resize( 3 );
	AnimFrameSpec f0;
	f0.explicitQuat = true; f0.qx = 0.0; f0.qy = 0.0; f0.qz = 0.0; f0.qw = -1.0;  // -I
	root.frames[0] = f0;
	AnimFrameSpec f1;
	f1.explicitQuat = true;
	f1.qx = 0.0; f1.qy = -0.5; f1.qz = 0.0; f1.qw = 0.8660254037844386;  // -q(yaw=300)
	f1.x = 2.0;
	root.frames[1] = f1;
	AnimFrameSpec f2;
	f2.yaw = -RB_PI / 3.0; f2.x = 4.0;
	root.frames[2] = f2;
	std::vector< AnimEntitySpec > entsA; entsA.push_back( root );
	H3DRes animA = loadAnimationBlob( buildAnimation( 3, entsA ), "twist_sign_a" );
	TASK_CHECK( animA != 0 );

	AnimEntitySpec rootB;
	rootB.name = "root";
	rootB.frames.resize( 2 );
	rootB.frames[0].yaw = 0.0;
	rootB.frames[1].yaw = 0.0;
	std::vector< AnimEntitySpec > entsB; entsB.push_back( rootB );
	H3DRes animB = loadAnimationBlob( buildAnimation( 2, entsB ), "twist_sign_b" );
	TASK_CHECK( animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "twist_sign", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	RootBlendPlayer pl;
	const RootBlendWorldPose start{ 0.0, 0.0, 0.0, 0.0 };
	const RootBlendWeightKey keys[] = { { 0.0, 0.0 } };  // Second action fully weighted out.
	TASK_CHECK( pl.init( rig.model, "root", actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 10.0, 0.0, 0.0 ), start, keys, 1 ) );
	TASK_CHECK( pl.isBound() );

	// t=0.05 -> frame amount a=0.5 of segment 0: yaw delta is exactly -30 deg, x=1.
	TASK_CHECK( pl.evaluate( 0.05 ) );
	RootBlendWorldPose w;
	TASK_CHECK( pl.getWorldRoot( w ) );
	TASK_CHECK( nearD( w.yaw, -RB_PI / 6.0, 2e-5 ) );
	TASK_CHECK( nearD( w.x, 1.0, 2e-5 ) );
	TASK_CHECK( nearD( w.z, 0.0, 1e-9 ) );
	TASK_CHECK( checkRootMatrix( rig, w, 2e-3 ) == 0 );

	// t=0.1 -> segment endpoint frame 1: yaw delta -60 deg, x=2.
	TASK_CHECK( pl.evaluate( 0.1 ) );
	TASK_CHECK( pl.getWorldRoot( w ) );
	TASK_CHECK( nearD( w.yaw, -RB_PI / 3.0, 2e-5 ) );
	TASK_CHECK( nearD( w.x, 2.0, 2e-5 ) );
	TASK_CHECK( checkRootMatrix( rig, w, 2e-3 ) == 0 );

	// t=0 is the exact start pose.
	TASK_CHECK( pl.evaluate( 0.0 ) );
	TASK_CHECK( pl.getWorldRoot( w ) );
	TASK_CHECK( nearD( w.yaw, 0.0, 1e-12 ) && nearD( w.x, 0.0, 1e-12 ) );

	pl.unbind();
	TASK_CHECK( !pl.isBound() );
	return 0;
}

static int case_twist_opposite_quaternion_invariant()
{
	if( ensureEngine() ) return 1;

	// Two resources with identical geometry tracks but every root quaternion negated. The
	// shortest-arc nlerp curve (and therefore the integrated trajectory) must be identical.
	auto buildSignAnim = []( bool negate ) -> H3DRes
	{
		AnimEntitySpec root;
		root.name = "root";
		root.frames.resize( 4 );
		const double yaws[4] = { 0.0, 0.9, 1.7, 2.4 };
		const double xs[4] = { 0.0, 1.0, 2.2, 3.6 };
		for( int i = 0; i < 4; ++i )
		{
			AnimFrameSpec f;
			if( negate )
			{
				f.explicitQuat = true;
				const double h = yaws[i] * 0.5;
				f.qx = 0.0; f.qy = -std::sin( h ); f.qz = 0.0; f.qw = -std::cos( h );
			}
			else
			{
				f.yaw = yaws[i];
			}
			f.x = xs[i];
			root.frames[i] = f;
		}
		std::vector< AnimEntitySpec > ents; ents.push_back( root );
		return loadAnimationBlob( buildAnimation( 4, ents ), negate ? "twist_neg" : "twist_pos" );
	};
	H3DRes animPos = buildSignAnim( false );
	H3DRes animNeg = buildSignAnim( true );
	TASK_CHECK( animPos != 0 && animNeg != 0 );

	Rig rigA, rigB;
	TASK_CHECK( createRig( "twist_qA", simpleGeoSpec(), RigOpts(), rigA ) == 0 );
	RigOpts optsB; optsB.parentYawDeg = 17.0; optsB.parentX = 2.0;
	TASK_CHECK( createRig( "twist_qB", simpleGeoSpec(), optsB, rigB ) == 0 );

	RootBlendPlayer pA, pB;
	const RootBlendWorldPose start{ 0.1, 0.0, 0.0, 0.0 };
	const RootBlendWeightKey keys[] = { { 0.0, 0.0 } };
	TASK_CHECK( pA.init( rigA.model, "root", actionDesc( animPos, 9.0, 0.0, 1.0 ),
	                     actionDesc( animPos, 9.0, 0.0, 0.0 ), start, keys, 1 ) );
	TASK_CHECK( pB.init( rigB.model, "root", actionDesc( animNeg, 9.0, 0.0, 1.0 ),
	                     actionDesc( animNeg, 9.0, 0.0, 0.0 ), start, keys, 1 ) );

	const double times[] = { 0.02, 0.05, 0.09, 0.13, 0.2, 0.28, 0.33 };
	for( std::size_t i = 0; i < sizeof( times ) / sizeof( times[0] ); ++i )
	{
		TASK_CHECK( pA.evaluate( times[i] ) );
		TASK_CHECK( pB.evaluate( times[i] ) );
		RootBlendWorldPose wA, wB;
		TASK_CHECK( pA.getWorldRoot( wA ) && pB.getWorldRoot( wB ) );
		TASK_CHECK( nearD( wA.yaw, wB.yaw, 1e-10 ) );
		TASK_CHECK( nearD( wA.x, wB.x, 1e-10 ) );
		TASK_CHECK( nearD( wA.z, wB.z, 1e-10 ) );
	}
	return 0;
}

static int case_twist_fps_phase_sampling()
{
	if( ensureEngine() ) return 1;

	// Different fps and a nonzero phase place the initial sample mid-segment; compare against
	// the independent reference at knot and interior times.
	const int nA = 5, nB = 4;
	std::vector< AnimEntitySpec > entsA = turnWalkEntities( nA, false );
	std::vector< AnimEntitySpec > entsB = turnWalkEntities( nB, true );
	H3DRes animA = loadAnimationBlob( buildAnimation( nA, entsA ), "twist_fpsA" );
	H3DRes animB = loadAnimationBlob( buildAnimation( nB, entsB ), "twist_fpsB" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "twist_fps", poseGeoSpec(), RigOpts(), rig ) == 0 );

	const std::vector< RefKey > rk = { { 0.0, 0.2 }, { 0.5, 0.8 } };
	const RootBlendWorldPose start{ 0.2, -1.0, 0.0, 0.5 };
	RootBlendPlayer pl;
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	TASK_CHECK( pl.init( rig.model, "root",
	                     actionDesc( animA, 12.0, 0.0833333333, 1.0 ),
	                     actionDesc( animB, 24.0, -0.05, -0.5 ),
	                     start, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 12.0, 0.0833333333, 1.0, 24.0, -0.05, -0.5, refs );

	const double times[] = { 0.0, 0.01, 0.0417, 0.0833, 0.12, 0.2, 0.33, 0.5, 0.75, 1.0 };
	std::vector< double > tv( times, times + sizeof( times ) / sizeof( times[0] ) );
	TASK_CHECK( checkPlayerVsRef( pl, refs, rk, start, tv, 2e-5 ) == 0 );
	return 0;
}

// =================================================================================================
// integration group
// =================================================================================================

static int case_integration_blended_turns_30s()
{
	if( ensureEngine() ) return 1;

	const int nA = 6, nB = 5;
	std::vector< AnimEntitySpec > entsA = turnWalkEntities( nA, false );
	std::vector< AnimEntitySpec > entsB = turnWalkEntities( nB, true );
	H3DRes animA = loadAnimationBlob( buildAnimation( nA, entsA ), "int_walk" );
	H3DRes animB = loadAnimationBlob( buildAnimation( nB, entsB ), "int_run" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "int_blend", poseGeoSpec(), RigOpts(), rig ) == 0 );

	// Time-varying weights: turn-in during the blend, then back.
	const std::vector< RefKey > rk = {
		{ 0.0, 0.0 }, { 1.0, 0.2 }, { 2.5, 0.9 }, { 4.0, 1.0 }, { 6.0, 0.3 }, { 12.0, 0.3 }
	};
	const RootBlendWorldPose start{ 0.0, 0.0, 0.0, 0.0 };
	RootBlendPlayer pl;
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	TASK_CHECK( pl.init( rig.model, "root",
	                     actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 15.0, 0.0, 1.2 ),
	                     start, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 10.0, 0.0, 1.0, 15.0, 0.0, 1.2, refs );

	// Deliberately unordered / shuffled absolute queries, including the 30 s limit and exact
	// key times and frame-knot-ish values.
	const double times[] = {
		30.0, 12.0, 0.0, 7.37, 2.5, 0.93, 18.25, 4.0, 5.11, 1.0, 22.6, 0.37,
		9.9, 15.5, 2.5001, 6.0, 1.234567, 27.9, 0.0667, 11.01
	};
	std::vector< double > tv( times, times + sizeof( times ) / sizeof( times[0] ) );
	TASK_CHECK( checkPlayerVsRef( pl, refs, rk, start, tv, 2e-5 ) == 0 );

	// Same absolute time queried again after other times must be bit-identical (stateless).
	TASK_CHECK( pl.evaluate( 7.37 ) );
	RootBlendWorldPose again;
	TASK_CHECK( pl.getWorldRoot( again ) );
	TASK_CHECK( pl.evaluate( 18.25 ) );
	TASK_CHECK( pl.evaluate( 7.37 ) );
	RootBlendWorldPose again2;
	TASK_CHECK( pl.getWorldRoot( again2 ) );
	TASK_CHECK( again.yaw == again2.yaw && again.x == again2.x && again.z == again2.z );

	// Split consistency: the scalar reference integrated with arbitrary extra split points must
	// agree with the player's single from-zero query within 2e-6.
	const double probeTimes[] = { 0.93, 5.11, 15.5, 22.6, 27.9 };
	const std::vector< double > splits = { 0.137, 0.71, 1.91, 4.2, 7.7, 13.3, 22.1, 25.5 };
	for( std::size_t i = 0; i < sizeof( probeTimes ) / sizeof( probeTimes[0] ); ++i )
	{
		const double t = probeTimes[i];
		TASK_CHECK( pl.evaluate( t ) );
		RootBlendWorldPose got; TASK_CHECK( pl.getWorldRoot( got ) );
		const RefPose whole = refIntegrateGl( refs, rk, t, toRef( start ), {} );
		const RefPose split = refIntegrateGl( refs, rk, t, toRef( start ), splits );
		TASK_CHECK( nearD( whole.yaw, split.yaw, 1e-8 ) );
		TASK_CHECK( nearD( whole.x, split.x, 1e-8 ) );
		TASK_CHECK( nearD( whole.z, split.z, 1e-8 ) );
		TASK_CHECK( nearD( got.yaw, split.yaw, 2e-6 ) );
		TASK_CHECK( nearD( got.x, split.x, 2e-6 ) );
		TASK_CHECK( nearD( got.z, split.z, 2e-6 ) );
	}
	return 0;
}

static int case_integration_reverse_crossing_loops()
{
	if( ensureEngine() ) return 1;

	// Reverse playback with nonzero phase: the wrapped coordinate crosses cycle seams in the
	// negative direction. Query exact seam instants and many loop crossings up to 30 s.
	const int n = 4;
	std::vector< AnimEntitySpec > ents = turnWalkEntities( n, false );
	// Give the root a monotone turning track with larger deltas.
	for( int i = 0; i < n; ++i )
	{
		ents[0].frames[i].yaw = i * 0.55;
		ents[0].frames[i].x = i * 1.3;
		ents[0].frames[i].z = i * 0.4;
	}
	H3DRes animA = loadAnimationBlob( buildAnimation( n, ents ), "int_rev" );

	// Second action frozen at its first frame (rate 0), weighted out by the single key w=0.
	AnimEntitySpec rootB;
	rootB.name = "root"; rootB.frames.resize( 2 );
	std::vector< AnimEntitySpec > entsB; entsB.push_back( rootB );
	H3DRes animB = loadAnimationBlob( buildAnimation( 2, entsB ), "int_rev_frozen" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "int_rev_rig", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	const std::vector< RefKey > rk = { { 0.0, 0.0 } };
	const RootBlendWorldPose start{ 0.0, 3.0, 0.0, -2.0 };
	RootBlendPlayer pl;
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	TASK_CHECK( pl.init( rig.model, "root",
	                     actionDesc( animA, 8.0, 0.1, -1.0 ),
	                     actionDesc( animB, 8.0, 0.0, 0.0 ),
	                     start, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 8.0, 0.1, -1.0, 8.0, 0.0, 0.0, refs );

	// Seam times: tau = 0.1 - t = m*T with T=(4-1)/8=0.375, m negative -> t = 0.1 - m*0.375.
	std::vector< double > tv;
	for( int m = -1; m >= -80; --m )
	{
		const double ts = 0.1 - m * 0.375;
		if( ts >= 0.0 && ts <= 30.0 ) tv.push_back( ts );
	}
	const double extra[] = { 0.0, 0.05, 0.475, 0.63, 1.225, 3.333, 7.77, 15.1, 23.4, 29.99 };
	for( std::size_t i = 0; i < sizeof( extra ) / sizeof( extra[0] ); ++i ) tv.push_back( extra[i] );
	std::sort( tv.begin(), tv.end() );
	tv.erase( std::unique( tv.begin(), tv.end(), []( double a, double b ) { return std::fabs( a - b ) < 1e-9; } ), tv.end() );

	TASK_CHECK( checkPlayerVsRef( pl, refs, rk, start, tv, 2e-5 ) == 0 );

	// The Y coordinate must remain the start value everywhere.
	TASK_CHECK( pl.evaluate( 12.345 ) );
	RootBlendWorldPose w; TASK_CHECK( pl.getWorldRoot( w ) );
	TASK_CHECK( nearD( w.y, start.y, 1e-12 ) );
	return 0;
}

static int case_integration_weight_clamp_and_range()
{
	if( ensureEngine() ) return 1;

	const int nA = 4, nB = 4;
	std::vector< AnimEntitySpec > entsA = turnWalkEntities( nA, false );
	std::vector< AnimEntitySpec > entsB = turnWalkEntities( nB, true );
	H3DRes animA = loadAnimationBlob( buildAnimation( nA, entsA ), "int_clamp_a" );
	H3DRes animB = loadAnimationBlob( buildAnimation( nB, entsB ), "int_clamp_b" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "int_clamp_rig", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	// Keys only cover [2,5]; outside the range the end weights are clamped.
	const std::vector< RefKey > rk = { { 2.0, 0.1 }, { 5.0, 0.9 } };
	const RootBlendWorldPose start{ 0.0, 0.0, 0.0, 0.0 };
	RootBlendPlayer pl;
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	TASK_CHECK( pl.init( rig.model, "root",
	                     actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 10.0, 0.0, 1.0 ),
	                     start, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 10.0, 0.0, 1.0, 10.0, 0.0, 1.0, refs );

	const double times[] = { 0.0, 0.5, 1.999, 2.0, 3.5, 4.999, 5.0, 5.001, 8.0, 20.0, 30.0 };
	std::vector< double > tv( times, times + sizeof( times ) / sizeof( times[0] ) );
	TASK_CHECK( checkPlayerVsRef( pl, refs, rk, start, tv, 2e-5 ) == 0 );

	// Explicit clamp semantics at the first/last key outside range.
	TASK_CHECK( pl.evaluate( 0.0 ) );
	RootBlendWorldPose w0; TASK_CHECK( pl.getWorldRoot( w0 ) );
	const RefPose ref0 = refIntegrateGl( refs, rk, 0.0, toRef( start ) );
	TASK_CHECK( nearD( w0.x, ref0.x, 2e-5 ) );  // w clamped to 0.1 for all t <= 2... at t=0 exactly
	return 0;
}

// =================================================================================================
// pose group
// =================================================================================================

static int case_pose_skinned_morph_pipeline()
{
	if( ensureEngine() ) return 1;

	const int n = 6;
	std::vector< AnimEntitySpec > entsA = turnWalkEntities( n, false );
	std::vector< AnimEntitySpec > entsB = turnWalkEntities( n, true );
	H3DRes animA = loadAnimationBlob( buildAnimation( n, entsA ), "pose_a" );
	H3DRes animB = loadAnimationBlob( buildAnimation( n, entsB ), "pose_b" );
	TASK_CHECK( animA != 0 && animB != 0 );

	RigOpts opts;
	opts.parentX = 4.0; opts.parentY = 0.0; opts.parentZ = -2.0;
	opts.parentYawDeg = 28.0;
	Rig rig;
	TASK_CHECK( createRig( "pose_main", poseGeoSpec(), opts, rig ) == 0 );

	// Morph target weight (persists across evaluates, applied through the real geometry path).
	TASK_CHECK( h3dSetModelMorpher( rig.model, "lift", 0.4f ) );

	const std::vector< RefKey > rk = { { 0.0, 0.0 }, { 0.4, 1.0 } };
	const RootBlendWorldPose start{ 0.35, 1.25, 0.0, -0.75 };
	RootBlendPlayer pl;
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	TASK_CHECK( pl.init( rig.model, "root",
	                     actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 10.0, 0.0, 1.0 ),
	                     start, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 10.0, 0.0, 1.0, 10.0, 0.0, 1.0, refs );

	const GeoSpec gs = poseGeoSpec();
	const M4d inv0 = gs.invBind[0];
	const M4d inv1 = gs.invBind[1];

	const double queryTimes[2] = { 0.15, 0.35 };
	const double limbY[2] = { 1.5, 3.5 };  // Limb track y = frame index, s = 10*t -> integer+0.5
	for( int q = 0; q < 2; ++q )
	{
		const double t = queryTimes[q];
		TASK_CHECK( pl.evaluate( t ) );
		RootBlendWorldPose W; TASK_CHECK( pl.getWorldRoot( W ) );
		const RefPose refW = refIntegrateGl( refs, rk, t, toRef( start ) );
		TASK_CHECK( nearD( W.yaw, refW.yaw, 2e-5 ) && nearD( W.x, refW.x, 2e-5 ) && nearD( W.z, refW.z, 2e-5 ) );

		// Independent scalar pipeline reference in model space.
		const M4d Wm = m4Mul( m4Trans( W.x, W.y, W.z ), m4RotY( W.yaw ) );
		const M4d rootRel = m4Mul( m4InvertRigid( rig.parentMat ), Wm );
		const M4d limbRel = m4Trans( 0.0, limbY[q], 0.0 );
		const M4d pal0 = m4Mul( rootRel, inv0 );
		const M4d pal1 = m4Mul( m4Mul( rootRel, limbRel ), inv1 );

		const Vec3f *pos = rig.mnode->getGeometryResource()->getVertPosData();
		TASK_CHECK( pos != 0 );
		const float *absMat = 0;
		h3dGetNodeTransMats( rig.model, 0, &absMat );
		TASK_CHECK( absMat != 0 );

		// Vertex 0: root-only joint, morph +0.24 Y applied before skinning.
		const V3d e0 = m4Point( pal0, gs.verts[0].x, gs.verts[0].y + 0.6 * 0.4, gs.verts[0].z );
		TASK_CHECK( nearF( pos[0].x, ( float ) e0.x, 2e-3f ) );
		TASK_CHECK( nearF( pos[0].y, ( float ) e0.y, 2e-3f ) );
		TASK_CHECK( nearF( pos[0].z, ( float ) e0.z, 2e-3f ) );
		const Vec3f w0engine = rig.mnode->getAbsTrans() * pos[0];
		const V3d w0ref = m4Point( rig.parentMat, e0.x, e0.y, e0.z );
		TASK_CHECK( nearF( w0engine.x, ( float ) w0ref.x, 3e-3f ) );
		TASK_CHECK( nearF( w0engine.y, ( float ) w0ref.y, 3e-3f ) );
		TASK_CHECK( nearF( w0engine.z, ( float ) w0ref.z, 3e-3f ) );

		// Vertex 1: limb-only joint (child chain through the overridden root).
		const V3d e1 = m4Point( pal1, gs.verts[1].x, gs.verts[1].y, gs.verts[1].z );
		TASK_CHECK( nearF( pos[1].x, ( float ) e1.x, 2e-3f ) );
		TASK_CHECK( nearF( pos[1].y, ( float ) e1.y, 2e-3f ) );
		TASK_CHECK( nearF( pos[1].z, ( float ) e1.z, 2e-3f ) );
		const Vec3f w1engine = rig.mnode->getAbsTrans() * pos[1];
		const V3d w1ref = m4Point( rig.parentMat, e1.x, e1.y, e1.z );
		TASK_CHECK( nearF( w1engine.x, ( float ) w1ref.x, 3e-3f ) );
		TASK_CHECK( nearF( w1engine.y, ( float ) w1ref.y, 3e-3f ) );
		TASK_CHECK( nearF( w1engine.z, ( float ) w1ref.z, 3e-3f ) );

		// Vertex 2: 128/127 root+limb weight blend.
		const V3d p2a = m4Point( pal0, gs.verts[2].x, gs.verts[2].y, gs.verts[2].z );
		const V3d p2b = m4Point( pal1, gs.verts[2].x, gs.verts[2].y, gs.verts[2].z );
		const double wA = 128.0 / 255.0, wB = 127.0 / 255.0;
		const V3d e2{ wA * p2a.x + wB * p2b.x, wA * p2a.y + wB * p2b.y, wA * p2a.z + wB * p2b.z };
		TASK_CHECK( nearF( pos[2].x, ( float ) e2.x, 3e-3f ) );
		TASK_CHECK( nearF( pos[2].y, ( float ) e2.y, 3e-3f ) );
		TASK_CHECK( nearF( pos[2].z, ( float ) e2.z, 3e-3f ) );

		// Root JointNode world matrix matches the integrated W.
		TASK_CHECK( checkRootMatrix( rig, W, 2e-3 ) == 0 );

		// Non-uniform scale on the side branch survives the root subtree update.
		const float *sideAbs = 0;
		h3dGetNodeTransMats( rig.side, 0, &sideAbs );
		TASK_CHECK( sideAbs != 0 );
		const float colYlen = std::sqrt( sideAbs[4] * sideAbs[4] + sideAbs[5] * sideAbs[5] + sideAbs[6] * sideAbs[6] );
		const float colXlen = std::sqrt( sideAbs[0] * sideAbs[0] + sideAbs[1] * sideAbs[1] + sideAbs[2] * sideAbs[2] );
		TASK_CHECK( nearF( colYlen, 2.0f, 2e-3f ) );
		TASK_CHECK( nearF( colXlen, 1.0f, 2e-3f ) );
	}

	// Morph toggle off: vertex 0 must follow the un-morphed scalar reference and differ from
	// the morphed result, proving the morph path really ran.
	TASK_CHECK( h3dSetModelMorpher( rig.model, "lift", 0.0f ) );
	TASK_CHECK( pl.evaluate( 0.35 ) );
	RootBlendWorldPose W2; TASK_CHECK( pl.getWorldRoot( W2 ) );
	const M4d Wm2 = m4Mul( m4Trans( W2.x, W2.y, W2.z ), m4RotY( W2.yaw ) );
	const M4d rootRel2 = m4Mul( m4InvertRigid( rig.parentMat ), Wm2 );
	const M4d pal02 = m4Mul( rootRel2, inv0 );
	const V3d e0nomorph = m4Point( pal02, gs.verts[0].x, gs.verts[0].y, gs.verts[0].z );
	const Vec3f *pos = rig.mnode->getGeometryResource()->getVertPosData();
	TASK_CHECK( nearF( pos[0].y, ( float ) e0nomorph.y, 2e-3f ) );
	TASK_CHECK( std::fabs( pos[0].y - ( float ) ( e0nomorph.y + 0.24 ) ) > 0.1f );

	pl.unbind();
	return 0;
}

static int case_pose_two_models_vertex_isolation()
{
	if( ensureEngine() ) return 1;

	const int n = 5;
	std::vector< AnimEntitySpec > entsA = turnWalkEntities( n, false );
	std::vector< AnimEntitySpec > entsB = turnWalkEntities( n, true );
	H3DRes animA = loadAnimationBlob( buildAnimation( n, entsA ), "pose2_a" );
	H3DRes animB = loadAnimationBlob( buildAnimation( n, entsB ), "pose2_b" );
	TASK_CHECK( animA != 0 && animB != 0 );

	const GeoSpec gs = poseGeoSpec();
	H3DRes sharedGeo = loadGeometryBlob( buildGeometry( gs ), "pose2_geo" );
	TASK_CHECK( sharedGeo != 0 );

	Rig rigA, rigB;
	RigOpts oA; oA.parentX = 1.0; oA.parentZ = 2.0; oA.parentYawDeg = 12.0; oA.sharedGeo = sharedGeo;
	RigOpts oB; oB.parentX = -3.0; oB.parentZ = 1.0; oB.parentYawDeg = -40.0; oB.sharedGeo = sharedGeo;
	TASK_CHECK( createRig( "pose2_A", gs, oA, rigA ) == 0 );
	TASK_CHECK( createRig( "pose2_B", gs, oB, rigB ) == 0 );
	TASK_CHECK( h3dSetModelMorpher( rigA.model, "lift", 0.2f ) );
	TASK_CHECK( h3dSetModelMorpher( rigB.model, "lift", 0.6f ) );

	const std::vector< RefKey > rk = { { 0.0, 0.3 }, { 1.0, 0.7 } };
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	const RootBlendWorldPose startA{ 0.1, 0.0, 0.0, 0.0 };
	const RootBlendWorldPose startB{ -0.6, 0.5, 0.0, 1.0 };

	RootBlendPlayer pA, pB;
	TASK_CHECK( pA.init( rigA.model, "root", actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 10.0, 0.0, 1.0 ), startA, keys.data(), keys.size() ) );
	TASK_CHECK( pB.init( rigB.model, "root", actionDesc( animA, 10.0, 0.0, 1.0 ),
	                     actionDesc( animB, 10.0, 0.0, 1.0 ), startB, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 10.0, 0.0, 1.0, 10.0, 0.0, 1.0, refs );

	// Interleave evaluations; each model's vertices must match its own reference.
	const double tA = 0.25, tB = 0.45;
	TASK_CHECK( pA.evaluate( tA ) );
	TASK_CHECK( pB.evaluate( tB ) );
	TASK_CHECK( pA.evaluate( tA + 0.1 ) );
	TASK_CHECK( pB.evaluate( tB - 0.1 ) );

	struct ModelCheck { Rig *rig; RootBlendPlayer *pl; double t; RootBlendWorldPose start; double morphW; };
	ModelCheck checks[2] = {
		{ &rigA, &pA, tA + 0.1, startA, 0.2 },
		{ &rigB, &pB, tB - 0.1, startB, 0.6 },
	};
	for( int mi = 0; mi < 2; ++mi )
	{
		Rig &r = *checks[mi].rig;
		RootBlendPlayer &pl = *checks[mi].pl;
		const double t = checks[mi].t;
		RootBlendWorldPose W; TASK_CHECK( pl.getWorldRoot( W ) );
		const RefPose refW = refIntegrateGl( refs, rk, t, toRef( checks[mi].start ) );
		TASK_CHECK( nearD( W.yaw, refW.yaw, 2e-5 ) && nearD( W.x, refW.x, 2e-5 ) );

		const double limbY = 10.0 * t;  // s = 10*t, limb y = frame index (fractional lerp)
		const int i0 = ( int ) std::floor( limbY );
		const double amount = limbY - i0;
		const double limbYInterpolated = ( double ) i0 + amount;  // Frames y == index.

		const M4d Wm = m4Mul( m4Trans( W.x, W.y, W.z ), m4RotY( W.yaw ) );
		const M4d rootRel = m4Mul( m4InvertRigid( r.parentMat ), Wm );
		const M4d limbRel = m4Trans( 0.0, limbYInterpolated, 0.0 );
		const M4d pal0 = m4Mul( rootRel, gs.invBind[0] );
		const M4d pal1 = m4Mul( m4Mul( rootRel, limbRel ), gs.invBind[1] );

		const Vec3f *pos = r.mnode->getGeometryResource()->getVertPosData();
		const V3d e0 = m4Point( pal0, gs.verts[0].x, gs.verts[0].y + 0.6 * checks[mi].morphW, gs.verts[0].z );
		TASK_CHECK( nearF( pos[0].x, ( float ) e0.x, 3e-3f ) && nearF( pos[0].y, ( float ) e0.y, 3e-3f ) );
		const V3d e1 = m4Point( pal1, gs.verts[1].x, gs.verts[1].y, gs.verts[1].z );
		TASK_CHECK( nearF( pos[1].x, ( float ) e1.x, 3e-3f ) && nearF( pos[1].y, ( float ) e1.y, 3e-3f ) );

		// Root matrix readback belongs to this model only.
		TASK_CHECK( checkRootMatrix( r, W, 2e-3 ) == 0 );
	}

	// After driving B, A's cached pose and root matrix are untouched.
	RootBlendWorldPose wA; TASK_CHECK( pA.getWorldRoot( wA ) );
	const float *absA = 0; h3dGetNodeTransMats( rigA.root, 0, &absA );
	TASK_CHECK( nearF( absA[12], ( float ) wA.x, 2e-3f ) );

	pA.unbind(); pB.unbind();
	return 0;
}

// =================================================================================================
// lifecycle group
// =================================================================================================

static int case_lifecycle_unbind_restores_normal_stage()
{
	if( ensureEngine() ) return 1;

	// Simple 3-frame animation with a limb track y = 0,2,4.
	AnimEntitySpec root; root.name = "root"; root.frames.resize( 3 );
	AnimEntitySpec limb; limb.name = "limb"; limb.frames.resize( 3 );
	for( int i = 0; i < 3; ++i )
	{
		root.frames[i].yaw = i * 0.3;
		root.frames[i].x = i;
		limb.frames[i].y = 2.0 * i;
	}
	std::vector< AnimEntitySpec > ents; ents.push_back( root ); ents.push_back( limb );
	H3DRes anim = loadAnimationBlob( buildAnimation( 3, ents ), "life_stage" );
	TASK_CHECK( anim != 0 );

	Rig rig;
	TASK_CHECK( createRig( "life_unbind", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	RootBlendPlayer pl;
	const RootBlendWeightKey keys[] = { { 0.0, 0.0 } };
	TASK_CHECK( pl.init( rig.model, "root", actionDesc( anim, 10.0, 0.0, 1.0 ),
	                     actionDesc( anim, 10.0, 0.0, 0.0 ),
	                     RootBlendWorldPose{ 0, 0, 0, 0 }, keys, 1 ) );
	TASK_CHECK( pl.evaluate( 0.2 ) );
	TASK_CHECK( pl.isBound() );

	pl.unbind();
	TASK_CHECK( !pl.isBound() );
	TASK_CHECK( !pl.evaluate( 0.2 ) );
	RootBlendWorldPose dummy;
	TASK_CHECK( !pl.getWorldRoot( dummy ) );
	pl.unbind();  // Idempotent.

	// Ordinary stage playback must work again on the same model.
	h3dSetupModelAnimStage( rig.model, 0, anim, 0, "", false );
	h3dSetModelAnimParams( rig.model, 0, 1.5f, 1.0f );
	h3dUpdateModel( rig.model, H3DModelUpdateFlags::Animation | H3DModelUpdateFlags::Geometry );

	const float *rel = 0;
	h3dGetNodeTransMats( rig.limb, &rel, 0 );
	TASK_CHECK( rel != 0 );
	// Frame 1 -> 2 at amount 0.5: limb y = lerp(2,4,0.5) = 3.
	TASK_CHECK( nearF( rel[13], 3.0f, 3e-4f ) );
	TASK_CHECK( !h3dGetError() );
	return 0;
}

static int case_lifecycle_interleaved_queries()
{
	if( ensureEngine() ) return 1;

	const int n = 4;
	std::vector< AnimEntitySpec > ents = turnWalkEntities( n, false );
	H3DRes animA = loadAnimationBlob( buildAnimation( n, ents ), "life_intA" );
	H3DRes animB = loadAnimationBlob( buildAnimation( n, turnWalkEntities( n, true ) ), "life_intB" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rig;
	TASK_CHECK( createRig( "life_inter", simpleGeoSpec(), RigOpts(), rig ) == 0 );
	const std::vector< RefKey > rk = { { 0.0, 0.5 }, { 2.0, 0.5 } };
	const std::vector< RootBlendWeightKey > keys = keysFrom( rk );
	RootBlendPlayer pl;
	TASK_CHECK( pl.init( rig.model, "root", actionDesc( animA, 8.0, 0.0, 1.0 ),
	                     actionDesc( animB, 12.0, 0.2, -1.0 ),
	                     RootBlendWorldPose{ 0.2, 1.0, 0.0, 0.0 }, keys.data(), keys.size() ) );

	std::vector< RefTrack > refs;
	makeRefs( animA, animB, 8.0, 0.0, 1.0, 12.0, 0.2, -1.0, refs );
	const RootBlendWorldPose start{ 0.2, 1.0, 0.0, 0.0 };

	// Backwards, forwards and repeated queries; a "pause" is just not calling.
	const double seq[] = { 1.7, 0.2, 1.7, 0.9, 2.5, 0.05, 3.0 };
	for( std::size_t i = 0; i < sizeof( seq ) / sizeof( seq[0] ); ++i )
	{
		TASK_CHECK( pl.evaluate( seq[i] ) );
		RootBlendWorldPose w; TASK_CHECK( pl.getWorldRoot( w ) );
		const RefPose ref = refIntegrateGl( refs, rk, seq[i], toRef( start ) );
		TASK_CHECK( nearD( w.yaw, ref.yaw, 2e-5 ) && nearD( w.x, ref.x, 2e-5 ) && nearD( w.z, ref.z, 2e-5 ) );
	}
	RootBlendWorldPose w1, w2;
	TASK_CHECK( pl.evaluate( 1.7 ) ); TASK_CHECK( pl.getWorldRoot( w1 ) );
	TASK_CHECK( pl.evaluate( 1.7 ) ); TASK_CHECK( pl.getWorldRoot( w2 ) );
	TASK_CHECK( w1.yaw == w2.yaw && w1.x == w2.x );
	pl.unbind();
	return 0;
}

static int case_lifecycle_reinit_and_destructor()
{
	if( ensureEngine() ) return 1;

	H3DRes anim = loadAnimationBlob( buildAnimation( 3, turnWalkEntities( 3, false ) ), "life_reinit" );
	TASK_CHECK( anim != 0 );

	Rig rigA, rigB;
	TASK_CHECK( createRig( "life_reA", simpleGeoSpec(), RigOpts(), rigA ) == 0 );
	RigOpts optsB; optsB.parentYawDeg = 33.0;
	TASK_CHECK( createRig( "life_reB", simpleGeoSpec(), optsB, rigB ) == 0 );

	// Failed init on a fresh stack player leaves it unbound; a later valid init succeeds.
	RootBlendPlayer q;
	RootBlendWeightKey badKeys[] = { { 1.0, 0.5 }, { 0.5, 0.5 } };  // Decreasing times.
	TASK_CHECK( !q.init( rigA.model, "root", actionDesc( anim, 10, 0, 1 ),
	                     actionDesc( anim, 10, 0, 1 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                     badKeys, 2 ) );
	TASK_CHECK( !q.isBound() );
	const RootBlendWeightKey goodKeys[] = { { 0.0, 0.0 } };
	TASK_CHECK( q.init( rigA.model, "root", actionDesc( anim, 10, 0, 1 ),
	                    actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                    goodKeys, 1 ) );
	TASK_CHECK( q.isBound() && q.evaluate( 0.2 ) );
	q.unbind();

	// Re-init a bound player with a different model: the old binding is released and the new
	// one works; the heap player's destructor must unbind cleanly.
	RootBlendPlayer *heap = new RootBlendPlayer();
	TASK_CHECK( heap->init( rigA.model, "root", actionDesc( anim, 10, 0, 1 ),
	                        actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                        goodKeys, 1 ) );
	TASK_CHECK( heap->evaluate( 0.1 ) );
	TASK_CHECK( heap->init( rigB.model, "root", actionDesc( anim, 12, 0.1, -1 ),
	                        actionDesc( anim, 12, 0, 0 ), RootBlendWorldPose{ 0.5, 0, 0, 0.5 },
	                        goodKeys, 1 ) );
	TASK_CHECK( heap->isBound() && heap->evaluate( 0.3 ) );
	RootBlendWorldPose w; TASK_CHECK( heap->getWorldRoot( w ) );
	TASK_CHECK( std::isfinite( w.x ) && std::isfinite( w.yaw ) );
	TASK_CHECK( checkRootMatrix( rigB, w, 2e-3 ) == 0 );
	delete heap;  // Destructor calls unbind on rigB.
	TASK_CHECK( h3dGetNodeParamI( rigB.model, H3DModel::AnimCountI ) == 0 );
	TASK_CHECK( !h3dGetError() );
	return 0;
}

// =================================================================================================
// invalid group
// =================================================================================================

static int case_invalid_init_argument_matrix()
{
	if( ensureEngine() ) return 1;

	H3DRes anim = loadAnimationBlob( buildAnimation( 3, turnWalkEntities( 3, false ) ), "inv_good" );
	H3DRes animOne = loadAnimationBlob( buildAnimation( 1, turnWalkEntities( 1, false ) ), "inv_oneframe" );
	TASK_CHECK( anim != 0 && animOne != 0 );

	Rig rig;
	TASK_CHECK( createRig( "inv_matrix", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	// Snapshot the root rel matrix before any failed init.
	const float rootRelBefore[16] = {
		rig.rootNode->getRelTrans().x[0],  rig.rootNode->getRelTrans().x[1],
		rig.rootNode->getRelTrans().x[2],  rig.rootNode->getRelTrans().x[3],
		rig.rootNode->getRelTrans().x[4],  rig.rootNode->getRelTrans().x[5],
		rig.rootNode->getRelTrans().x[6],  rig.rootNode->getRelTrans().x[7],
		rig.rootNode->getRelTrans().x[8],  rig.rootNode->getRelTrans().x[9],
		rig.rootNode->getRelTrans().x[10], rig.rootNode->getRelTrans().x[11],
		rig.rootNode->getRelTrans().x[12], rig.rootNode->getRelTrans().x[13],
		rig.rootNode->getRelTrans().x[14], rig.rootNode->getRelTrans().x[15]
	};

	RootBlendActionDesc goodA = actionDesc( anim, 10.0, 0.0, 1.0 );
	RootBlendActionDesc goodB = actionDesc( anim, 10.0, 0.0, 0.0 );
	const RootBlendWorldPose goodStart{ 0.0, 0.0, 0.0, 0.0 };
	const RootBlendWeightKey goodKeys[1] = { { 0.0, 0.5 } };

	RootBlendPlayer pl;

	// Invalid model handle.
	TASK_CHECK( !pl.init( 0, "root", goodA, goodB, goodStart, goodKeys, 1 ) );
	TASK_CHECK( !pl.init( 999999, "root", goodA, goodB, goodStart, goodKeys, 1 ) );

	// Missing / null root name.
	TASK_CHECK( !pl.init( rig.model, "nope", goodA, goodB, goodStart, goodKeys, 1 ) );
	TASK_CHECK( !pl.init( rig.model, 0, goodA, goodB, goodStart, goodKeys, 1 ) );

	// Null / wrong-type / too-short-frame animation.
	RootBlendActionDesc bad = goodA; bad.animation = 0;
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA;
	bad.animation = static_cast< AnimationResource * >(
		Modules::resMan().resolveResHandle( rig.material ) );
	TASK_CHECK( bad.animation != 0 );
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.animation = animResource( animOne );
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );

	// Non-finite / non-positive fps and non-finite phase/rate.
	bad = goodA; bad.fps = 0.0;
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.fps = -3.0;
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.fps = std::numeric_limits< double >::quiet_NaN();
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.fps = std::numeric_limits< double >::infinity();
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.phase = std::numeric_limits< double >::quiet_NaN();
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );
	bad = goodA; bad.rate = std::numeric_limits< double >::infinity();
	TASK_CHECK( !pl.init( rig.model, "root", bad, goodB, goodStart, goodKeys, 1 ) );

	// Non-finite start pose.
	RootBlendWorldPose badStart = goodStart; badStart.yaw = std::numeric_limits< double >::quiet_NaN();
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, badStart, goodKeys, 1 ) );
	badStart = goodStart; badStart.x = std::numeric_limits< double >::infinity();
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, badStart, goodKeys, 1 ) );

	// Bad weight keys: equal times, decreasing times, out-of-range / NaN weights, NaN time,
	// null pointer with positive count.
	RootBlendWeightKey eqKeys[2] = { { 1.0, 0.2 }, { 1.0, 0.8 } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, eqKeys, 2 ) );
	RootBlendWeightKey decKeys[2] = { { 1.0, 0.2 }, { 0.5, 0.8 } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, decKeys, 2 ) );
	RootBlendWeightKey wLow[1] = { { 0.0, -0.01 } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, wLow, 1 ) );
	RootBlendWeightKey wHigh[1] = { { 0.0, 1.01 } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, wHigh, 1 ) );
	RootBlendWeightKey wNan[1] = { { 0.0, std::numeric_limits< double >::quiet_NaN() } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, wNan, 1 ) );
	RootBlendWeightKey tNan[1] = { { std::numeric_limits< double >::quiet_NaN(), 0.5 } };
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, tNan, 1 ) );
	TASK_CHECK( !pl.init( rig.model, "root", goodA, goodB, goodStart, 0, 3 ) );

	// Player stays unbound and the model has no active animation stages; root transform intact.
	TASK_CHECK( !pl.isBound() );
	TASK_CHECK( h3dGetNodeParamI( rig.model, H3DModel::AnimCountI ) == 0 );
	const Matrix4f &rootRelAfter = rig.rootNode->getRelTrans();
	for( int i = 0; i < 16; ++i )
		TASK_CHECK( rootRelAfter.x[i] == rootRelBefore[i] );

	// Legal call on the same player after all failures succeeds and applies.
	TASK_CHECK( pl.init( rig.model, "root", goodA, goodB, goodStart, goodKeys, 1 ) );
	TASK_CHECK( pl.isBound() && pl.evaluate( 0.1 ) );
	pl.unbind();
	return 0;
}

static int case_invalid_nonrigid_scene()
{
	if( ensureEngine() ) return 1;

	H3DRes anim = loadAnimationBlob( buildAnimation( 3, turnWalkEntities( 3, false ) ), "inv_rigid" );
	TASK_CHECK( anim != 0 );

	// Non-uniformly scaled placement parent.
	Rig rigP;
	RigOpts optsP; optsP.parentNonUniform = true;
	optsP.parentScale[0] = 1.0; optsP.parentScale[1] = 2.0; optsP.parentScale[2] = 1.0;
	optsP.parentYawDeg = 15.0;
	TASK_CHECK( createRig( "inv_parent", simpleGeoSpec(), optsP, rigP ) == 0 );
	RootBlendPlayer pP;
	TASK_CHECK( !pP.init( rigP.model, "root", actionDesc( anim, 10, 0, 1 ),
	                      actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                      ( const RootBlendWeightKey * ) 0, 0 ) );
	TASK_CHECK( !pP.isBound() );
	float sx = 0, sy = 0, sz = 0;
	h3dGetNodeTransform( rigP.parent, 0, 0, 0, 0, 0, 0, &sx, &sy, &sz );
	TASK_CHECK( nearF( sy, 2.0f, 1e-5f ) && nearF( sx, 1.0f, 1e-5f ) && nearF( sz, 1.0f, 1e-5f ) );
	TASK_CHECK( h3dGetNodeParamI( rigP.model, H3DModel::AnimCountI ) == 0 );

	// Non-uniformly scaled root joint.
	Rig rigR;
	RigOpts optsR; optsR.rootNonUniform = true;
	optsR.rootScale[0] = 1.0; optsR.rootScale[1] = 2.0; optsR.rootScale[2] = 1.0;
	TASK_CHECK( createRig( "inv_root", simpleGeoSpec(), optsR, rigR ) == 0 );
	RootBlendPlayer pR;
	TASK_CHECK( !pR.init( rigR.model, "root", actionDesc( anim, 10, 0, 1 ),
	                      actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                      ( const RootBlendWeightKey * ) 0, 0 ) );
	TASK_CHECK( !pR.isBound() );
	h3dGetNodeTransform( rigR.root, 0, 0, 0, 0, 0, 0, &sx, &sy, &sz );
	TASK_CHECK( nearF( sy, 2.0f, 1e-5f ) );
	TASK_CHECK( h3dGetNodeParamI( rigR.model, H3DModel::AnimCountI ) == 0 );

	// Root is not a direct child of the model (nested under "mid").
	Rig rigN;
	RigOpts optsN; optsN.rootUnderMid = true; optsN.addSideBranch = false;
	TASK_CHECK( createRig( "inv_nested", simpleGeoSpec(), optsN, rigN ) == 0 );
	RootBlendPlayer pN;
	TASK_CHECK( !pN.init( rigN.model, "root", actionDesc( anim, 10, 0, 1 ),
	                      actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 },
	                      ( const RootBlendWeightKey * ) 0, 0 ) );
	TASK_CHECK( !pN.isBound() );
	return 0;
}

static int case_invalid_query_bounds_and_pose_kept()
{
	if( ensureEngine() ) return 1;

	H3DRes anim = loadAnimationBlob( buildAnimation( 3, turnWalkEntities( 3, false ) ), "inv_query" );
	TASK_CHECK( anim != 0 );
	Rig rig;
	TASK_CHECK( createRig( "inv_query_rig", simpleGeoSpec(), RigOpts(), rig ) == 0 );

	RootBlendPlayer pl;
	const RootBlendWeightKey keys[] = { { 0.0, 0.0 } };
	TASK_CHECK( pl.init( rig.model, "root", actionDesc( anim, 10, 0, 1 ),
	                     actionDesc( anim, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 }, keys, 1 ) );
	TASK_CHECK( pl.evaluate( 0.25 ) );
	RootBlendWorldPose saved;
	TASK_CHECK( pl.getWorldRoot( saved ) );
	TASK_CHECK( std::isfinite( saved.x ) && std::isfinite( saved.yaw ) );

	// Out-of-range / non-finite queries fail and leave the cached world root untouched.
	TASK_CHECK( !pl.evaluate( -0.001 ) );
	TASK_CHECK( !pl.evaluate( 30.0001 ) );
	TASK_CHECK( !pl.evaluate( std::numeric_limits< double >::quiet_NaN() ) );
	TASK_CHECK( !pl.evaluate( std::numeric_limits< double >::infinity() ) );
	RootBlendWorldPose afterBad;
	TASK_CHECK( pl.getWorldRoot( afterBad ) );
	TASK_CHECK( saved.yaw == afterBad.yaw && saved.x == afterBad.x && saved.z == afterBad.z );

	// Boundary 30 s is legal; a later back-query reproduces the earlier pose exactly.
	TASK_CHECK( pl.evaluate( 30.0 ) );
	TASK_CHECK( pl.evaluate( 0.5 ) );
	TASK_CHECK( pl.evaluate( 0.25 ) );
	RootBlendWorldPose reproduced;
	TASK_CHECK( pl.getWorldRoot( reproduced ) );
	TASK_CHECK( reproduced.yaw == saved.yaw && reproduced.x == saved.x && reproduced.z == saved.z );
	pl.unbind();

	// evaluate on an unbound player fails.
	TASK_CHECK( !pl.evaluate( 1.0 ) );
	return 0;
}

static int case_invalid_failed_init_isolation()
{
	if( ensureEngine() ) return 1;

	H3DRes animA = loadAnimationBlob( buildAnimation( 3, turnWalkEntities( 3, false ) ), "inv_iso_a" );
	H3DRes animB = loadAnimationBlob( buildAnimation( 4, turnWalkEntities( 4, true ) ), "inv_iso_b" );
	TASK_CHECK( animA != 0 && animB != 0 );

	Rig rigA, rigB;
	TASK_CHECK( createRig( "inv_iso_rigA", simpleGeoSpec(), RigOpts(), rigA ) == 0 );
	RigOpts optsB; optsB.parentYawDeg = -25.0;
	TASK_CHECK( createRig( "inv_iso_rigB", simpleGeoSpec(), optsB, rigB ) == 0 );

	RootBlendPlayer pA, pB;
	const RootBlendWeightKey goodKeys[] = { { 0.0, 0.0 } };
	TASK_CHECK( pA.init( rigA.model, "root", actionDesc( animA, 10, 0, 1 ),
	                     actionDesc( animA, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 }, goodKeys, 1 ) );
	TASK_CHECK( pA.evaluate( 0.3 ) );

	// pB gets a bad key track: init fails, pA keeps working.
	RootBlendWeightKey badKeys[2] = { { 1.0, 0.5 }, { 1.0, 0.5 } };
	TASK_CHECK( !pB.init( rigB.model, "root", actionDesc( animB, 10, 0, 1 ),
	                      actionDesc( animB, 10, 0, 0 ), RootBlendWorldPose{ 0, 0, 0, 0 }, badKeys, 2 ) );
	TASK_CHECK( !pB.isBound() );
	TASK_CHECK( pA.evaluate( 0.4 ) );
	RootBlendWorldPose wA; TASK_CHECK( pA.getWorldRoot( wA ) );
	TASK_CHECK( checkRootMatrix( rigA, wA, 2e-3 ) == 0 );
	TASK_CHECK( h3dGetNodeParamI( rigB.model, H3DModel::AnimCountI ) == 0 );

	// pB recovers with a valid init and drives only rigB.
	TASK_CHECK( pB.init( rigB.model, "root", actionDesc( animB, 10, 0, 1 ),
	                      actionDesc( animB, 10, 0, 0 ), RootBlendWorldPose{ 0.2, 0, 0, 0.3 }, goodKeys, 1 ) );
	TASK_CHECK( pB.isBound() && pB.evaluate( 0.2 ) );
	RootBlendWorldPose wB; TASK_CHECK( pB.getWorldRoot( wB ) );
	TASK_CHECK( checkRootMatrix( rigB, wB, 2e-3 ) == 0 );

	// rigA root still matches pA's last query and was not touched by pB.
	const float *absA = 0; h3dGetNodeTransMats( rigA.root, 0, &absA );
	TASK_CHECK( nearF( absA[12], ( float ) wA.x, 2e-3f ) );

	pA.unbind(); pB.unbind();
	return 0;
}

// -------------------------------------------------------------------------------------------------
// Case registry (driver.c iterates task_cases and requires every group to appear)
// -------------------------------------------------------------------------------------------------

const struct task_case task_cases[] = {
	{ "twist",       "short_arc_antipodal_quaternion", case_twist_short_arc_antipodal },
	{ "twist",       "opposite_quaternion_invariant",  case_twist_opposite_quaternion_invariant },
	{ "twist",       "fps_phase_sampling_reference",   case_twist_fps_phase_sampling },

	{ "integration", "blended_turns_30s_shuffled",     case_integration_blended_turns_30s },
	{ "integration", "reverse_crossing_loops",         case_integration_reverse_crossing_loops },
	{ "integration", "weight_clamp_and_query_range",   case_integration_weight_clamp_and_range },

	{ "pose",        "skinned_morph_pipeline",         case_pose_skinned_morph_pipeline },
	{ "pose",        "two_models_vertex_isolation",    case_pose_two_models_vertex_isolation },

	{ "lifecycle",   "unbind_restores_normal_stage",   case_lifecycle_unbind_restores_normal_stage },
	{ "lifecycle",   "interleaved_backward_queries",   case_lifecycle_interleaved_queries },
	{ "lifecycle",   "reinit_and_destructor",          case_lifecycle_reinit_and_destructor },

	{ "invalid",     "init_argument_matrix",           case_invalid_init_argument_matrix },
	{ "invalid",     "nonrigid_scene_and_missing_root", case_invalid_nonrigid_scene },
	{ "invalid",     "query_bounds_pose_kept",         case_invalid_query_bounds_and_pose_kept },
	{ "invalid",     "failed_init_isolation_recovery",  case_invalid_failed_init_isolation },
};

const size_t task_case_count = sizeof( task_cases ) / sizeof( task_cases[0] );
