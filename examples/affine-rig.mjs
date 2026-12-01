import fs from 'node:fs';
import path from 'node:path';
import {
	Scene,
	Object3D,
	Matrix4,
	ObjectLoader
} from '../src/Three.Core.js';
import { AffineRig } from '../src/core/AffineRig.js';

// Builds a solvable two-node feedback graph, writes it to `scene.json`,
// reloads it, edits it again and writes `edited.json`.

const outputDirectory = process.argv[ 2 ];

if ( typeof outputDirectory !== 'string' || outputDirectory === '' ) {

	console.error( 'Usage: node examples/affine-rig.mjs <output-directory>' );
	process.exit( 1 );

}

function assertFinite( values, label ) {

	for ( let i = 0; i < values.length; i ++ ) {

		if ( Number.isFinite( values[ i ] ) === false ) {

			throw new Error( `Non-finite value in ${label} at index ${i}.` );

		}

	}

}

function assertFiniteMatrix( matrix, label ) {

	assertFinite( matrix.elements, label );

}

// A feedback pair where each node is pulled halfway towards the other node,
// rotated, and halfway towards the scene root. Both equations are coupled but
// the resulting system has a unique finite solution.

function createScene() {

	const scene = new Scene();

	const left = new Object3D();
	left.name = 'left';
	left.position.set( - 2, 0.5, 0 );

	const right = new Object3D();
	right.name = 'right';
	right.position.set( 3, - 1, 0 );

	scene.add( left, right );

	const rig = new AffineRig( scene );

	const leftRotation = new Matrix4().makeRotationZ( Math.PI / 6 );
	const rightRotation = new Matrix4().makeRotationZ( - Math.PI / 8 );
	const identity = new Matrix4();

	rig.set( left, [
		{ target: right, weight: 0.5, offset: leftRotation },
		{ target: scene, weight: 0.5, offset: identity.clone() }
	] );

	rig.set( right, [
		{ target: left, weight: 0.5, offset: rightRotation },
		{ target: scene, weight: 0.5, offset: identity.clone() }
	] );

	rig.update();

	return { scene, left, right };

}

function validateWorlds( scene, label ) {

	scene.traverse( ( object ) => {

		assertFiniteMatrix( object.matrixWorld, `${label} ${object.name || object.type} world matrix` );

	} );

}

const { scene } = createScene();

scene.updateMatrixWorld( true );
validateWorlds( scene, 'source' );

const sceneJSON = JSON.parse( JSON.stringify( scene.toJSON() ) );
assertFinite( [ 1 ], 'example marker' );

if ( fs.existsSync( outputDirectory ) === false ) {

	fs.mkdirSync( outputDirectory, { recursive: true } );

}

fs.writeFileSync( path.join( outputDirectory, 'scene.json' ), JSON.stringify( sceneJSON, null, 2 ) );

// -- reload and edit --------------------------------------------------------

const rules = sceneJSON.object.affineRig;

if ( Array.isArray( rules ) === false || rules.length !== 2 ) {

	throw new Error( 'Serialized feedback graph is missing.' );

}

for ( const rule of rules ) {

	if ( typeof rule.node !== 'string' ) throw new Error( 'Missing node reference.' );

	for ( const term of rule.terms ) {

		assertFinite( term.offset, 'serialized offset' );
		assertFinite( [ term.weight ], 'serialized weight' );

	}

}

const loaded = new ObjectLoader().parse( sceneJSON );

if ( loaded.affineRig === undefined ) {

	throw new Error( 'Reloaded scene lost its affine rig.' );

}

const loadedLeft = loaded.getObjectByName( 'left' );
const loadedRight = loaded.getObjectByName( 'right' );

if ( loadedLeft === undefined || loadedRight === undefined ) {

	throw new Error( 'Reloaded scene lost its nodes.' );

}

// Edit the reloaded local transforms and re-solve.
loadedLeft.position.x -= 1.5;
loadedRight.position.y += 2.0;

loaded.affineRig.update();
validateWorlds( loaded, 'edited' );

const editedJSON = JSON.parse( JSON.stringify( loaded.toJSON() ) );
fs.writeFileSync( path.join( outputDirectory, 'edited.json' ), JSON.stringify( editedJSON, null, 2 ) );

console.log( 'AFFINE_EXAMPLE_OK nodes=2 rules=' + editedJSON.object.affineRig.length );
