import {
	Scene,
	Object3D,
	Matrix4,
	Vector3,
	Mesh,
	BufferGeometry,
	Float32BufferAttribute,
	MeshBasicMaterial,
	Raycaster,
	ObjectLoader,
	DoubleSide
} from '../src/Three.Core.js';
import { AffineRig } from '../src/core/AffineRig.js';

// ---------------------------------------------------------------------------
// Independent equation helpers. These operate on Matrix4 directly and do not
// share any code with AffineRig, so the residuals they compute are genuinely
// independent.

const near = ( a, b, eps = 1e-8 ) => Math.abs( a - b ) <= eps;function allFinite( values ) {

	for ( let i = 0; i < values.length; i ++ ) {

		if ( Number.isFinite( values[ i ] ) === false ) return false;

	}

	return true;

}

function matrixResidual( actual, expected ) {

	let max = 0;
	for ( let i = 0; i < 16; i ++ ) {

		max = Math.max( max, Math.abs( actual.elements[ i ] - expected.elements[ i ] ) );

	}

	return max;

}

// Checks W(n) = sum( w * W(t) * offset * L(n) ) with an independent residual.
function checkCoupled( check, node, terms, label ) {

	const computed = new Matrix4();
	computed.elements.fill( 0 );
	const acc = new Matrix4();

	for ( const term of terms ) {

		const local = new Matrix4();
		if ( node.matrixAutoUpdate ) {

			local.compose( node.position, node.quaternion, node.scale );

		} else {

			local.copy( node.matrix );

		}

		acc.multiplyMatrices( term.target.matrixWorld, term.offset );
		acc.multiply( local );
		acc.multiplyScalar( term.weight );

		for ( let i = 0; i < 16; i ++ ) computed.elements[ i ] += acc.elements[ i ];

	}

	const residual = matrixResidual( node.matrixWorld, computed );
	const maxElement = Math.max( 1, ...Array.from( node.matrixWorld.elements, Math.abs ) );
	check( residual < 1e-8 * ( 1 + maxElement ), `${label} residual ${residual}` );

}

function makeTransform( x, y, z, angle = 0 ) {

	const matrix = new Matrix4();
	matrix.makeTranslation( x, y, z );
	if ( angle !== 0 ) matrix.multiply( new Matrix4().makeRotationZ( angle ) );
	return matrix;

}

function readWorld( object ) {

	return [ ...object.matrixWorld.elements ];

}

// ---------------------------------------------------------------------------

const tests = {

	coupled: [
		[ 'two-node translation feedback', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();

			a.position.x = 1;
			b.position.x = 3;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [
				{ target: b, weight: 0.5, offset: identity.clone() },
				{ target: scene, weight: 0.5, offset: identity.clone() }
			] );
			rig.set( b, [
				{ target: a, weight: 0.5, offset: identity.clone() },
				{ target: scene, weight: 0.5, offset: identity.clone() }
			] );

			rig.update();

			const registryTerms = ( node ) => rig.get( node ).map( ( term ) => ( {
				target: term.target,
				weight: term.weight,
				offset: term.offset
			} ) );

			checkCoupled( check, a, registryTerms( a ), 'a' );
			checkCoupled( check, b, registryTerms( b ), 'b' );
			check( near( a.matrixWorld.elements[ 12 ], 10 / 3 ), 'a translation solved simultaneously' );
			check( near( b.matrixWorld.elements[ 12 ], 14 / 3 ), 'b translation solved simultaneously' );

		} ],
		[ 'cycle with rotation and shear', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();

			a.position.set( 1, 2, 0 );
			b.position.set( 3, -1, 0 );
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const rotation = new Matrix4().makeRotationZ( 0.7 );
			const shear = new Matrix4().makeShear( 0.3, 0.1, 0, 0, 0, 0 );

			rig.set( a, [
				{ target: b, weight: 0.4, offset: rotation.clone() },
				{ target: scene, weight: 0.6, offset: shear.clone().multiply( makeTransform( 2, 0, 0 ) ) }
			] );
			rig.set( b, [
				{ target: a, weight: 0.5, offset: shear.clone() },
				{ target: scene, weight: 0.5, offset: rotation.clone() }
			] );

			rig.update();

			checkCoupled( check, a, rig.get( a ).map( ( t ) => ( { ...t, target: t.target } ) ), 'a' );
			checkCoupled( check, b, rig.get( b ).map( ( t ) => ( { ...t, target: t.target } ) ), 'b' );

			// Shear and rotation survive: the upper 3x3 is not a pure scale.
			const e = a.matrixWorld.elements;
			check( Math.abs( e[ 1 ] ) > 1e-4 && Math.abs( e[ 4 ] ) > 1e-4, 'shear preserved in solved cycle' );

		} ],
		[ 'three-node dependency chain solves dependency-first', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			const c = new Object3D();

			a.position.x = 1;
			b.position.x = 2;
			c.position.x = 4;
			scene.add( a, b, c );

			const rig = new AffineRig( scene );
			const shift = new Matrix4().makeTranslation( 0, 1, 0 );

			rig.set( b, [ { target: a, weight: 1, offset: shift.clone() } ] );
			rig.set( c, [ { target: b, weight: 1, offset: shift.clone() } ] );

			rig.update();

			const wa = new Matrix4().makeTranslation( 1, 0, 0 );
			const wb = new Matrix4().multiplyMatrices( wa, shift ).multiply( makeTransform( 2, 0, 0 ) );
			const wc = new Matrix4().multiplyMatrices( wb, shift ).multiply( makeTransform( 4, 0, 0 ) );

			check( matrixResidual( a.matrixWorld, wa ) < 1e-9, 'a world' );
			check( matrixResidual( b.matrixWorld, wb ) < 1e-9, 'b world' );
			check( matrixResidual( c.matrixWorld, wc ) < 1e-9, 'c world' );

		} ],
		[ 'multiple independent components stay separate', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			const c = new Object3D();
			const d = new Object3D();

			a.position.x = 1;
			b.position.x = 2;
			c.position.x = 5;
			d.position.x = 7;
			scene.add( a, b, c, d );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();

			rig.set( a, [ { target: b, weight: 1, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 1, offset: identity.clone() } ] );
			rig.set( c, [ { target: d, weight: 1, offset: identity.clone() } ] );
			rig.set( d, [ { target: c, weight: 1, offset: identity.clone() } ] );

			// Both pairs are singular but the cycles are separate equations.
			// Solve them by mixing in the scene with a zero offset each.
			rig.set( a, [ { target: b, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( c, [ { target: d, weight: 1, offset: identity.clone() } ] );
			rig.set( d, [ { target: scene, weight: 1, offset: identity.clone() } ] );

			rig.update();

			checkCoupled( check, a, rig.get( a ), 'a' );
			checkCoupled( check, b, rig.get( b ), 'b' );
			checkCoupled( check, c, rig.get( c ), 'c' );
			checkCoupled( check, d, rig.get( d ), 'd' );

			// The two pairs are independent cycles: solving one must not
			// couple the other. Swapping a's target changes only that pair.
			const beforeC = readWorld( c );
			rig.set( a, [ { target: d, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.update();
			check( beforeC.every( ( value, i ) => near( value, c.matrixWorld.elements[ i ] ) ), 'independent component unchanged' );

		} ]
	],

	publication: [
		[ 'descendant reads use published constraint result', async ( { check } ) => {

			const scene = new Scene();
			const group = new Object3D();
			const mesh = new Mesh( new BufferGeometry(), new MeshBasicMaterial() );

			scene.add( group );
			group.add( mesh );
			group.position.x = 2;
			mesh.position.x = 1;

			const rig = new AffineRig( scene );
			const shear = new Matrix4().makeShear( 0.5, 0, 0.25, 0, 0, 0 );
			rig.set( group, [ { target: scene, weight: 1, offset: shear.clone() } ] );

			rig.update();

			const worldGroup = shear.clone().multiply( makeTransform( 2, 0, 0 ) );
			const worldMesh = worldGroup.clone().multiply( makeTransform( 1, 0, 0 ) );

			check( matrixResidual( group.matrixWorld, worldGroup ) < 1e-9, 'group world' );
			check( matrixResidual( mesh.matrixWorld, worldMesh ) < 1e-9, 'mesh world' );

			mesh.updateWorldMatrix( true, false );
			check( matrixResidual( mesh.matrixWorld, worldMesh ) < 1e-9, 'updateWorldMatrix keeps constrained result' );

			mesh.getWorldPosition( new Vector3() );
			check( matrixResidual( mesh.matrixWorld, worldMesh ) < 1e-9, 'getWorldPosition keeps constrained result' );

			const point = mesh.localToWorld( new Vector3( 0, 0, 0 ) );
			check( allFinite( [ point.x, point.y, point.z ] ), 'localToWorld finite' );
			check( matrixResidual( mesh.matrixWorld, worldMesh ) < 1e-9, 'localToWorld keeps constrained result' );

		} ],
		[ 'multiple rounds of local edits re-solve', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();

			a.position.x = 1;
			b.position.x = 3;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [ { target: b, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );

			rig.update();
			const firstA = readWorld( a );

			b.position.x = 9;
			rig.update();
			const secondA = readWorld( a );
			check( firstA.some( ( value, i ) => ! near( value, secondA[ i ] ) ), 'edit changes the solution' );

			// scene.updateMatrixWorld also re-solves.
			a.position.x = 5;
			scene.updateMatrixWorld( true );
			const thirdA = readWorld( a );
			check( thirdA.some( ( value, i ) => ! near( value, secondA[ i ] ) ), 'updateMatrixWorld re-solves' );
			checkCoupled( check, a, rig.get( a ), 'a after scene update' );
			checkCoupled( check, b, rig.get( b ), 'b after scene update' );

		} ],
		[ 'matrixAutoUpdate=false uses the supplied local matrix', async ( { check } ) => {

			const scene = new Scene();
			const node = new Object3D();
			scene.add( node );

			node.matrixAutoUpdate = false;
			node.matrix.set( 2, 0.5, 0, 4, 0, 1, 0, 2, 0, 0, 1, 0, 0, 0, 0, 1 );

			const rig = new AffineRig( scene );
			rig.set( node, [ { target: scene, weight: 1, offset: new Matrix4() } ] );
			rig.update();

			const expected = node.matrix.clone();
			check( matrixResidual( node.matrixWorld, expected ) < 1e-9, 'raw local matrix used verbatim' );

		} ],
		[ 'failed solve leaves all matrices untouched', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();

			a.position.x = 2;
			b.position.x = 3;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [ { target: scene, weight: 1, offset: identity.clone() } ] );
			rig.update();

			const beforeA = readWorld( a );
			const beforeB = readWorld( b );

			rig.set( a, [ { target: b, weight: 1, offset: identity.clone() }, { target: scene, weight: 0, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 1, offset: identity.clone() }, { target: scene, weight: 0, offset: identity.clone() } ] );

			let threw = false;
			try {

				rig.update();

			} catch ( error ) {

				threw = error instanceof RangeError;

			}

			check( threw, 'singular system throws RangeError' );
			check( beforeA.every( ( value, i ) => near( value, a.matrixWorld.elements[ i ] ) ), 'a not partially published' );
			check( beforeB.every( ( value, i ) => near( value, b.matrixWorld.elements[ i ] ) ), 'b not partially published' );

		} ],
		[ 'invalid structural arguments keep the previous constraint', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const offset = new Matrix4().makeTranslation( 1, 2, 3 );
			rig.set( a, [ { target: b, weight: 1, offset } ] );

			let threw = false;
			try {

				rig.set( a, [ { target: b, weight: 1, offset: 'not a matrix' } ] );

			} catch ( error ) {

				threw = error instanceof TypeError;

			}

			check( threw, 'invalid offset rejected' );
			const terms = rig.get( a );
			check( terms !== null && terms.length === 1, 'previous constraint still present' );
			check( terms[ 0 ].offset.elements[ 12 ] === 1, 'previous offset preserved' );

		} ],
		[ 'get returns independent copies', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const offset = new Matrix4().makeTranslation( 3, 0, 0 );
			rig.set( a, [ { target: b, weight: 1, offset } ] );

			const terms = rig.get( a );
			terms[ 0 ].offset.elements[ 12 ] = 99;
			terms[ 0 ].weight = 0.1;
			terms[ 0 ].target = scene;

			const again = rig.get( a );
			check( again[ 0 ].offset.elements[ 12 ] === 3, 'offset copy is independent' );
			check( again[ 0 ].weight === 1, 'weight copy is independent' );
			check( again[ 0 ].target === b, 'target reference preserved' );

			check( rig.clear( a ) === rig, 'clear returns rig' );
			check( rig.get( a ) === null, 'clear removes the constraint' );

		} ]
	],

	roundtrip: [
		[ 'scene clone remaps the feedback graph', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			a.position.x = 1;
			b.position.x = 3;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [ { target: b, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.update();

			const clone = scene.clone();
			const clonedA = clone.children[ 0 ];
			const clonedB = clone.children[ 1 ];

			check( clone.affineRig !== undefined, 'clone has a rig' );
			const cloneTerms = clone.affineRig.get( clonedA );
			check( cloneTerms !== null, 'clone constraints copied' );
			check( cloneTerms[ 0 ].target === clonedB, 'target remapped to clone node' );
			check( cloneTerms[ 1 ].target === clone, 'scene target remapped to clone scene' );

			clone.affineRig.update();
			check( matrixResidual( clonedA.matrixWorld, a.matrixWorld ) < 1e-9, 'clone solves to the same world' );

			// Editing the clone must not touch the original.
			const originalOffset = rig.get( a )[ 0 ].offset.elements[ 12 ];
			cloneTerms[ 0 ].offset.elements[ 12 ] = 5;
			clonedB.position.x = 11;
			clone.affineRig.update();
			check( rig.get( a )[ 0 ].offset.elements[ 12 ] === originalOffset, 'original terms untouched' );
			check( b.position.x === 3, 'original local edit untouched' );

		} ],
		[ 'JSON roundtrip through parse', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			a.position.x = 1;
			b.position.x = 3;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [ { target: b, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.update();

			const json = JSON.parse( JSON.stringify( scene.toJSON() ) );
			check( Array.isArray( json.object.affineRig ), 'affineRig stored under object' );
			check( json.object.affineRig.length === 2, 'both rules serialized' );
			check( json.object.affineRig.every( ( rule ) => typeof rule.node === 'string' && rule.terms.every( ( term ) => Array.isArray( term.offset ) && term.offset.length === 16 ) ), 'rule shape' );

			const loaded = new ObjectLoader().parse( json );
			check( loaded.affineRig !== undefined, 'rig restored' );
			check( loaded.affineRig.get( loaded.children[ 0 ] )[ 0 ].target === loaded.children[ 1 ], 'forward references resolved' );

			loaded.affineRig.update();
			check( matrixResidual( loaded.children[ 0 ].matrixWorld, a.matrixWorld ) < 1e-9, 'loaded scene matches' );
			check( matrixResidual( loaded.children[ 1 ].matrixWorld, b.matrixWorld ) < 1e-9, 'loaded scene matches b' );

		} ],
		[ 'parseAsync roundtrip and re-edit', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			a.position.x = 2;
			b.position.x = 5;
			scene.add( a, b );

			const rig = new AffineRig( scene );
			const identity = new Matrix4();
			rig.set( a, [ { target: b, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.set( b, [ { target: a, weight: 0.5, offset: identity.clone() }, { target: scene, weight: 0.5, offset: identity.clone() } ] );
			rig.update();

			const loaded = await new ObjectLoader().parseAsync( JSON.parse( JSON.stringify( scene.toJSON() ) ) );
			check( loaded.affineRig !== undefined, 'async rig restored' );
			loaded.affineRig.update();
			check( matrixResidual( loaded.children[ 0 ].matrixWorld, a.matrixWorld ) < 1e-9, 'async world a' );

			// Re-edit the loaded scene only.
			loaded.children[ 1 ].position.x = 8;
			loaded.affineRig.update();
			check( ! near( loaded.children[ 0 ].matrixWorld.elements[ 12 ], a.matrixWorld.elements[ 12 ] ), 'edited loaded scene moves' );
			check( b.position.x === 5, 'original unchanged' );
			checkCoupled( check, loaded.children[ 0 ], loaded.affineRig.get( loaded.children[ 0 ] ), 'loaded a equation' );

		} ],
		[ 'missing and duplicate references are rejected', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const b = new Object3D();
			scene.add( a, b );
			const rig = new AffineRig( scene );
			rig.set( a, [ { target: b, weight: 1, offset: new Matrix4() } ] );

			const json = JSON.parse( JSON.stringify( scene.toJSON() ) );

			const missing = JSON.parse( JSON.stringify( json ) );
			missing.object.affineRig[ 0 ].node = '00000000-0000-0000-0000-000000000000';
			let missingThrew = false;
			try {

				new ObjectLoader().parse( missing );

			} catch ( error ) {

				missingThrew = /missing/i.test( error.message );

			}

			check( missingThrew, 'missing node rejected' );

			const missingTarget = JSON.parse( JSON.stringify( json ) );
			missingTarget.object.affineRig[ 0 ].terms[ 0 ].target = '00000000-0000-0000-0000-000000000000';
			let targetThrew = false;
			try {

				new ObjectLoader().parse( missingTarget );

			} catch ( error ) {

				targetThrew = /missing/i.test( error.message );

			}

			check( targetThrew, 'missing target rejected' );

			const duplicate = JSON.parse( JSON.stringify( json ) );
			duplicate.object.affineRig.push( duplicate.object.affineRig[ 0 ] );
			let duplicateThrew = false;
			try {

				new ObjectLoader().parse( duplicate );

			} catch ( error ) {

				duplicateThrew = /duplicate/i.test( error.message );

			}

			check( duplicateThrew, 'duplicate node rejected' );

		} ]
	],

	native: [
		[ 'raycast uses the constrained world matrix', async ( { check } ) => {

			const scene = new Scene();
			const mesh = new Mesh(
				new BufferGeometry(),
				new MeshBasicMaterial( { side: DoubleSide } )
			);
			mesh.geometry.setAttribute( 'position', new Float32BufferAttribute( [
				- 1, - 1, 0,
				1, - 1, 0,
				0, 1, 0
			], 3 ) );
			scene.add( mesh );

			const shear = new Matrix4().makeShear( 0.8, 0, 0.3, 0, 0, 0 );
			const rig = new AffineRig( scene );
			rig.set( mesh, [ { target: scene, weight: 1, offset: shear.clone() } ] );
			rig.update();

			const center = new Vector3( 0, 0, 0 ).applyMatrix4( mesh.matrixWorld );
			const direction = new Vector3( 0, 0, 1 ).transformDirection( mesh.matrixWorld ).normalize();
			const ray = new Raycaster( center.clone().addScaledVector( direction, 5 ), direction.clone().negate() );
			const hits = ray.intersectObject( mesh );

			check( allFinite( [ center.x, center.y, center.z ] ), 'mesh center finite' );
			check( hits.length === 1, 'native raycast hits sheared mesh' );
			check( hits[ 0 ].point.distanceTo( center ) < 1e-6, 'hit point matches constrained world' );

			// A ray far from the sheared plane must miss.
			const away = new Raycaster( center.clone().add( new Vector3( 0, 0, 5 ) ).add( new Vector3( 50, 0, 0 ) ), new Vector3( 0, 0, - 1 ) );
			check( away.intersectObject( mesh ).length === 0, 'ray outside misses' );

		} ],
		[ 'raycast after a local edit', async ( { check } ) => {

			const scene = new Scene();
			const group = new Object3D();
			const mesh = new Mesh(
				new BufferGeometry(),
				new MeshBasicMaterial( { side: DoubleSide } )
			);
			mesh.geometry.setAttribute( 'position', new Float32BufferAttribute( [
				- 1, - 1, 0,
				1, - 1, 0,
				0, 1, 0
			], 3 ) );
			scene.add( group );
			group.add( mesh );

			const rig = new AffineRig( scene );
			rig.set( group, [ { target: scene, weight: 1, offset: new Matrix4().makeRotationZ( Math.PI / 2 ) } ] );
			rig.update();

			const localPoint = new Vector3( 0.25, 0.5, 0 );
			const worldPoint = mesh.localToWorld( localPoint.clone() );
			const direction = new Vector3( 0, 0, 1 ).transformDirection( mesh.matrixWorld ).normalize();
			const ray = new Raycaster( worldPoint.clone().addScaledVector( direction, 4 ), direction.clone().negate() );
			check( ray.intersectObject( mesh ).length === 1, 'hit after parent constraint' );

			// Edit the local transform; the next update must move the hit.
			mesh.position.x = 3;
			scene.updateMatrixWorld( true );
			const moved = mesh.localToWorld( localPoint.clone() );
			check( moved.distanceTo( worldPoint ) > 1e-3, 'local edit moved the mesh' );
			check( allFinite( [ moved.x, moved.y, moved.z ] ), 'moved point finite' );
			const ray2 = new Raycaster( moved.clone().addScaledVector( direction, 4 ), direction.clone().negate() );
			check( ray2.intersectObject( mesh ).length === 1, 'hit after local edit' );

		} ],
		[ 'world position reads match the raycast frame', async ( { check } ) => {

			const scene = new Scene();
			const a = new Object3D();
			const mesh = new Mesh(
				new BufferGeometry(),
				new MeshBasicMaterial( { side: DoubleSide } )
			);
			mesh.geometry.setAttribute( 'position', new Float32BufferAttribute( [
				- 1, - 1, 0,
				1, - 1, 0,
				0, 1, 0
			], 3 ) );
			scene.add( a );
			a.add( mesh );

			const rig = new AffineRig( scene );
			rig.set( a, [ { target: scene, weight: 1, offset: new Matrix4().makeShear( 0.5, 0, 0.5, 0, 0, 0 ) } ] );
			rig.update();

			const position = mesh.getWorldPosition( new Vector3() );
			check( allFinite( [ position.x, position.y, position.z ] ), 'world position finite' );
			check( matrixResidual( mesh.matrixWorld, new Matrix4().multiplyMatrices( a.matrixWorld, mesh.matrix ) ) < 1e-9, 'mesh follows parent world' );

			const direction = new Vector3( 0, 0, 1 ).transformDirection( mesh.matrixWorld ).normalize();
			const ray = new Raycaster( position.clone().addScaledVector( direction, 3 ), direction.clone().negate() );
			check( ray.intersectObject( mesh ).length === 1, 'ray hits from world position' );

		} ]
	]

};

export default function register( registry ) {

	for ( const group of Object.keys( tests ) ) {

		for ( const [ name, run ] of tests[ group ] ) {

			registry.add( group, name, run );

		}

	}

}
