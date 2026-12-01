import { Matrix4 } from '../math/Matrix4.js';

const AFFINE_EPS = 1e-12;
const WEIGHT_SUM_EPS = 1e-9;
const PIVOT_EPS = 1e-12;
const RESIDUAL_EPS = 1e-8;

/*
 * Affine matrices are stored internally as row-major 3x4 arrays. The implicit
 * fourth row is always ( 0, 0, 0, 1 ). Working directly with the affine
 * entries keeps translations, shears, non-uniform scale and reflections
 * intact - nothing is ever decomposed into position, quaternion and scale.
 */

function fromMatrix4( matrix ) {

	const e = matrix.elements;

	return [
		e[ 0 ], e[ 4 ], e[ 8 ], e[ 12 ],
		e[ 1 ], e[ 5 ], e[ 9 ], e[ 13 ],
		e[ 2 ], e[ 6 ], e[ 10 ], e[ 14 ]
	];

}

function toMatrix4( affine, target ) {

	return target.set(
		affine[ 0 ], affine[ 1 ], affine[ 2 ], affine[ 3 ],
		affine[ 4 ], affine[ 5 ], affine[ 6 ], affine[ 7 ],
		affine[ 8 ], affine[ 9 ], affine[ 10 ], affine[ 11 ],
		0, 0, 0, 1
	);

}

// Pads a row-major 3x4 affine matrix to a row-major 4x4 matrix.
function pad4( affine ) {

	return [
		affine[ 0 ], affine[ 1 ], affine[ 2 ], affine[ 3 ],
		affine[ 4 ], affine[ 5 ], affine[ 6 ], affine[ 7 ],
		affine[ 8 ], affine[ 9 ], affine[ 10 ], affine[ 11 ],
		0, 0, 0, 1
	];

}

// Multiplies two row-major 4x4 matrices.
function multiply4( a, b ) {

	const out = new Array( 16 );

	for ( let r = 0; r < 4; r ++ ) {

		for ( let c = 0; c < 4; c ++ ) {

			out[ r * 4 + c ] =
				a[ r * 4 + 0 ] * b[ 0 * 4 + c ] +
				a[ r * 4 + 1 ] * b[ 1 * 4 + c ] +
				a[ r * 4 + 2 ] * b[ 2 * 4 + c ] +
				a[ r * 4 + 3 ] * b[ 3 * 4 + c ];

		}

	}

	return out;

}

function isFiniteArray( values ) {

	for ( let i = 0, l = values.length; i < l; i ++ ) {

		if ( Number.isFinite( values[ i ] ) === false ) return false;

	}

	return true;

}

function isAffineMatrix4( matrix ) {

	const e = matrix.elements;

	if ( isFiniteArray( e ) === false ) return false;

	let max = 0;
	for ( let i = 0; i < 16; i ++ ) max = Math.max( max, Math.abs( e[ i ] ) );
	const tolerance = AFFINE_EPS * ( 1 + max );

	return Math.abs( e[ 3 ] ) <= tolerance &&
		Math.abs( e[ 7 ] ) <= tolerance &&
		Math.abs( e[ 11 ] ) <= tolerance &&
		Math.abs( e[ 15 ] - 1 ) <= tolerance;

}

function determinant3( affine ) {

	const a = affine[ 0 ], b = affine[ 1 ], c = affine[ 2 ];
	const d = affine[ 4 ], e = affine[ 5 ], f = affine[ 6 ];
	const g = affine[ 8 ], h = affine[ 9 ], i = affine[ 10 ];

	return a * ( e * i - f * h ) - b * ( d * i - f * g ) + c * ( d * h - e * g );

}

function isInvertibleAffine( affine ) {

	if ( isFiniteArray( affine ) === false ) return false;

	const nx = Math.hypot( affine[ 0 ], affine[ 4 ], affine[ 8 ] );
	const ny = Math.hypot( affine[ 1 ], affine[ 5 ], affine[ 9 ] );
	const nz = Math.hypot( affine[ 2 ], affine[ 6 ], affine[ 10 ] );
	const scale = nx * ny * nz;

	if ( scale === 0 || Number.isFinite( scale ) === false ) return false;

	const det = determinant3( affine );

	return Math.abs( det ) > AFFINE_EPS * scale;

}

function maxAbsElements( affine ) {

	let max = 0;
	for ( let i = 0; i < 12; i ++ ) max = Math.max( max, Math.abs( affine[ i ] ) );
	return max;

}

function cloneTerms( terms ) {

	const result = new Array( terms.length );

	for ( let i = 0; i < terms.length; i ++ ) {

		const term = terms[ i ];
		result[ i ] = {
			target: term.target,
			weight: term.weight,
			offset: term.offset.clone()
		};

	}

	return result;

}

/**
 * Solves a graph of coupled affine world matrices for a scene.
 *
 * Every constrained node `n` satisfies
 *
 * ```js
 * W( n ) = sum( weight_i * W( target_i ) * offset_i ) * L( n )
 * ```
 *
 * while unconstrained nodes keep the ordinary parent relation
 *
 * ```js
 * W( n ) = W( parent ) * L( n )
 * ```
 *
 * Full affine matrices are weighted: translations, shear, non-uniform scale
 * and reflections are preserved. Cycles with a unique finite solution are
 * solved simultaneously per strongly connected component. The local
 * `position`, `quaternion`, `scale` (or the raw `matrix` when
 * `matrixAutoUpdate` is `false` ) of every node stays editable and is read on
 * every update.
 *
 * All candidate world matrices are computed and validated before any
 * `matrixWorld` is written, so a failing update never publishes a partial
 * result.
 */
class AffineRig {

	/**
	 * Constructs a new affine rig for the given scene and assigns it to
	 * `scene.affineRig`.
	 *
	 * @param {Scene} scene - The scene whose nodes are controlled.
	 */
	constructor( scene ) {

		if ( scene === null || scene === undefined || scene.isObject3D !== true ) {

			throw new TypeError( 'AffineRig: scene must be an Object3D.' );

		}

		/**
		 * This flag can be used for type testing.
		 *
		 * @type {boolean}
		 * @readonly
		 * @default true
		 */
		this.isAffineRig = true;

		/**
		 * The scene this rig belongs to.
		 *
		 * @type {Scene}
		 */
		this.scene = scene;

		/**
		 * The constraint rules, indexed by node.
		 *
		 * @type {Map<Object3D, Array<Object>>}
		 * @private
		 */
		this._rules = new Map();

		scene.affineRig = this;

	}

	/**
	 * Replaces the constraint of a non-root node.
	 *
	 * Invalid structural arguments leave the previously stored constraint
	 * untouched.
	 *
	 * @param {Object3D} node - The constrained node.
	 * @param {Array<{target: Object3D, weight: number, offset: Matrix4}>} terms - The terms.
	 * @return {AffineRig} A reference to this instance.
	 */
	set( node, terms ) {

		if ( this._isValidNode( node ) === false || node === this.scene ) {

			throw new TypeError( 'AffineRig.set: node must be a non-root node of the scene.' );

		}

		if ( Array.isArray( terms ) === false || terms.length === 0 ) {

			throw new TypeError( 'AffineRig.set: terms must be a non-empty array.' );

		}

		const copy = new Array( terms.length );

		for ( let i = 0; i < terms.length; i ++ ) {

			const term = terms[ i ];

			if ( term === null || typeof term !== 'object' ) {

				throw new TypeError( 'AffineRig.set: invalid term.' );

			}

			if ( term.target === null || typeof term.target !== 'object' || term.target.isObject3D !== true ) {

				throw new TypeError( 'AffineRig.set: term.target must be an Object3D.' );

			}

			if ( typeof term.weight !== 'number' ) {

				throw new TypeError( 'AffineRig.set: term.weight must be a number.' );

			}

			if ( term.offset === null || typeof term.offset !== 'object' || term.offset.isMatrix4 !== true ) {

				throw new TypeError( 'AffineRig.set: term.offset must be a Matrix4.' );

			}

			copy[ i ] = {
				target: term.target,
				weight: term.weight,
				offset: term.offset.clone()
			};

		}

		this._rules.set( node, copy );

		return this;

	}

	/**
	 * Returns an independent copy of the constraint of the given node, or
	 * `null` when the node is unconstrained.
	 *
	 * @param {Object3D} node - The node.
	 * @return {?Array<{target: Object3D, weight: number, offset: Matrix4}>} The terms.
	 */
	get( node ) {

		const terms = this._rules.get( node );

		if ( terms === undefined ) return null;

		return cloneTerms( terms );

	}

	/**
	 * Removes the constraint of the given node, restoring the ordinary parent
	 * relation.
	 *
	 * @param {Object3D} node - The node.
	 * @return {AffineRig} A reference to this instance.
	 */
	clear( node ) {

		this._rules.delete( node );

		return this;

	}

	/**
	 * Reads the latest local edits, solves the coupled system and publishes the
	 * resulting world matrices.
	 *
	 * @return {AffineRig} A reference to this instance.
	 * @throws {RangeError} When the graph cannot be solved reliably.
	 */
	update() {

		const scene = this.scene;

		// -- gather the live scene and the latest local matrices ----------

		const order = [];
		scene.traverse( ( object ) => order.push( object ) );

		const live = new Set( order );
		const count = order.length;
		const local = new Map();

		const scratchMatrix = new Matrix4();

		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node.matrixAutoUpdate === true ) {

				node.updateMatrix();

			}

			scratchMatrix.copy( node.matrix );

			if ( isAffineMatrix4( scratchMatrix ) === false ) {

				throw new RangeError( 'AffineRig: local matrix is not a finite affine matrix.' );

			}

			local.set( node, fromMatrix4( scratchMatrix ) );

		}

		// -- validate the rules and their structural requirements ---------

		for ( const [ node ] of this._rules ) {

			if ( live.has( node ) === false ) {

				throw new RangeError( 'AffineRig: constrained node is no longer part of the scene.' );

			}

		}

		// Determine the participating subtrees: constrained nodes, their term
		// targets and every descendant of those. Auto-update must stay enabled
		// throughout, otherwise a later matrixWorld write could be overwritten
		// by the ordinary parent chain.
		const participating = new Set();

		const markSubtree = ( root ) => {

			root.traverse( ( object ) => participating.add( object ) );

		};

		for ( const [ node, terms ] of this._rules ) {

			markSubtree( node );

			for ( let i = 0; i < terms.length; i ++ ) {

				const target = terms[ i ].target;

				if ( target !== null && typeof target === 'object' && live.has( target ) ) {

					markSubtree( target );

				}

			}

		}

		for ( const node of participating ) {

			if ( node !== scene && node.matrixWorldAutoUpdate !== true ) {

				throw new RangeError( 'AffineRig: participating nodes require matrixWorldAutoUpdate=true.' );

			}

		}

		const validated = new Map();

		for ( const [ node, terms ] of this._rules ) {

			let sum = 0;
			const validTerms = new Array( terms.length );

			for ( let i = 0; i < terms.length; i ++ ) {

				const term = terms[ i ];

				if ( term.target === null || typeof term.target !== 'object' || term.target.isObject3D !== true || live.has( term.target ) === false ) {

					throw new RangeError( 'AffineRig: term target is not part of the scene.' );

				}

				const weight = term.weight;

				if ( typeof weight !== 'number' || Number.isFinite( weight ) === false || weight < 0 ) {

					throw new RangeError( 'AffineRig: invalid term weight.' );

				}

				if ( isAffineMatrix4( term.offset ) === false ) {

					throw new RangeError( 'AffineRig: term offset is not a finite affine matrix.' );

				}

				sum += weight;

				validTerms[ i ] = {
					target: term.target,
					weight: weight,
					offset: pad4( fromMatrix4( term.offset ) )
				};

			}

			if ( Math.abs( sum - 1 ) > WEIGHT_SUM_EPS ) {

				throw new RangeError( 'AffineRig: term weights must sum to 1.' );

			}

			validated.set( node, validTerms );

		}

		// -- build the dependency graph -----------------------------------

		const unknown = [];
		const index = new Map();

		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node === scene ) continue;
			if ( node.matrixWorldAutoUpdate !== true ) continue;

			index.set( node, unknown.length );
			unknown.push( node );

		}

		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node === scene ) continue;

			if ( node.matrixWorldAutoUpdate !== true ) {

				const affine = fromMatrix4( node.matrixWorld );

				if ( isFiniteArray( affine ) === false ) {

					throw new RangeError( 'AffineRig: non-finite fixed world matrix.' );

				}

			}

		}

		const n = unknown.length;
		const adjacency = new Array( n );

		for ( let i = 0; i < n; i ++ ) {

			const node = unknown[ i ];
			const deps = [];
			const terms = validated.get( node );

			if ( terms !== undefined ) {

				for ( let t = 0; t < terms.length; t ++ ) {

					const targetIndex = index.get( terms[ t ].target );
					if ( targetIndex !== undefined && deps.indexOf( targetIndex ) === - 1 ) deps.push( targetIndex );

				}

			} else {

				const parentIndex = index.get( node.parent );
				if ( parentIndex !== undefined ) deps.push( parentIndex );

			}

			adjacency[ i ] = deps;

		}

		const components = stronglyConnectedComponents( adjacency );

		// -- solve components in dependency order -------------------------

		const worlds = new Map();
		worlds.set( scene, local.get( scene ).slice() );

		// Nodes with matrixWorldAutoUpdate === false are owned by the app;
		// their world matrix is a known input and is never rewritten.
		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node === scene || node.matrixWorldAutoUpdate === true ) continue;

			worlds.set( node, fromMatrix4( node.matrixWorld ) );

		}

		for ( let c = 0; c < components.length; c ++ ) {

			solveComponent( components[ c ], unknown, validated, local, worlds, index );

		}

		// -- verify equations and final matrices before publishing ---------

		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node !== scene && node.matrixWorldAutoUpdate !== true ) continue;

			const world = worlds.get( node );

			if ( world === undefined ) {

				throw new RangeError( 'AffineRig: missing world matrix.' );

			}

			if ( isInvertibleAffine( world ) === false ) {

				throw new RangeError( 'AffineRig: world matrix is not invertible.' );

			}

			if ( node === scene ) continue;

			const terms = validated.get( node );

			if ( terms !== undefined ) {

				const ln = local.get( node );
				const predicted = new Array( 12 ).fill( 0 );
				let scale = 1 + maxAbsElements( world );

				for ( let t = 0; t < terms.length; t ++ ) {

					const term = terms[ t ];
					const targetWorld = worlds.get( term.target );

					if ( targetWorld === undefined ) {

						throw new RangeError( 'AffineRig: unresolved target.' );

					}

					scale = Math.max( scale, 1 + maxAbsElements( targetWorld ) );

					const product = multiply4( pad4( targetWorld ), multiply4( term.offset, pad4( ln ) ) );

					for ( let r = 0; r < 3; r ++ ) {

						for ( let col = 0; col < 4; col ++ ) {

							predicted[ r * 4 + col ] += term.weight * product[ r * 4 + col ];

						}

					}

				}

				checkResidual( world, predicted, scale );

			} else {

				const parentWorld = worlds.get( node.parent );

				if ( parentWorld === undefined ) {

					throw new RangeError( 'AffineRig: unresolved parent.' );

				}

				const product = multiply4( pad4( parentWorld ), pad4( local.get( node ) ) );
				const predicted = new Array( 12 );
				for ( let r = 0; r < 3; r ++ ) {

					for ( let col = 0; col < 4; col ++ ) {

						predicted[ r * 4 + col ] = product[ r * 4 + col ];

					}

				}

				const scale = 1 + Math.max( maxAbsElements( world ), maxAbsElements( parentWorld ) );
				checkResidual( world, predicted, scale );

			}

		}

		// -- publish -------------------------------------------------------

		for ( let i = 0; i < count; i ++ ) {

			const node = order[ i ];

			if ( node !== scene && node.matrixWorldAutoUpdate !== true ) continue;

			toMatrix4( worlds.get( node ), node.matrixWorld );
			node.matrixWorldNeedsUpdate = false;

		}

		return this;

	}

	/**
	 * Serializes the constraints of this rig.
	 *
	 * @return {Array<Object>} The serialized rules.
	 */
	toJSON() {

		const rules = [];

		for ( const [ node, terms ] of this._rules ) {

			rules.push( {
				node: node.uuid,
				terms: terms.map( ( term ) => ( {
					target: term.target.uuid,
					weight: term.weight,
					offset: term.offset.toArray()
				} ) )
			} );

		}

		return rules;

	}

	/**
	 * Restores serialized constraints after a complete object tree exists.
	 * Forward and cyclic references are resolved here.
	 *
	 * @param {Array<Object>} rules - The serialized rules.
	 * @return {AffineRig} A reference to this instance.
	 * @private
	 */
	_restore( rules ) {

		if ( Array.isArray( rules ) === false ) {

			throw new Error( 'AffineRig: invalid serialized rules.' );

		}

		const resolved = new Map();
		const seen = new Set();

		for ( let i = 0; i < rules.length; i ++ ) {

			const rule = rules[ i ];

			if ( rule === null || typeof rule !== 'object' || typeof rule.node !== 'string' ) {

				throw new Error( 'AffineRig: invalid serialized rule.' );

			}

			if ( seen.has( rule.node ) ) {

				throw new Error( 'AffineRig: duplicate serialized node reference ' + rule.node + '.' );

			}

			seen.add( rule.node );

			const node = this.scene.getObjectByProperty( 'uuid', rule.node );

			if ( node === undefined || node === this.scene ) {

				throw new Error( 'AffineRig: missing node reference ' + rule.node + '.' );

			}

			if ( Array.isArray( rule.terms ) === false || rule.terms.length === 0 ) {

				throw new Error( 'AffineRig: invalid serialized terms.' );

			}

			const terms = new Array( rule.terms.length );

			for ( let t = 0; t < rule.terms.length; t ++ ) {

				const term = rule.terms[ t ];

				if ( term === null || typeof term !== 'object' || typeof term.target !== 'string' ) {

					throw new Error( 'AffineRig: invalid serialized term.' );

				}

				const target = this.scene.getObjectByProperty( 'uuid', term.target );

				if ( target === undefined ) {

					throw new Error( 'AffineRig: missing target reference ' + term.target + '.' );

				}

				if ( typeof term.weight !== 'number' || Number.isFinite( term.weight ) === false ) {

					throw new Error( 'AffineRig: invalid serialized weight.' );

				}

				if ( Array.isArray( term.offset ) === false || term.offset.length !== 16 ) {

					throw new Error( 'AffineRig: invalid serialized offset.' );

				}

				for ( let j = 0; j < 16; j ++ ) {

					if ( typeof term.offset[ j ] !== 'number' || Number.isFinite( term.offset[ j ] ) === false ) {

						throw new Error( 'AffineRig: invalid serialized offset.' );

					}

				}

				const offset = new Matrix4().fromArray( term.offset );

				if ( isAffineMatrix4( offset ) === false ) {

					throw new Error( 'AffineRig: serialized offset is not affine.' );

				}

				terms[ t ] = {
					target: target,
					weight: term.weight,
					offset: offset
				};

			}

			resolved.set( node, terms );

		}

		this._rules = resolved;
		return this;

	}

	/**
	 * Copies the rules of another rig onto this one, remapping every node
	 * through the given map.
	 *
	 * @param {AffineRig} source - The source rig.
	 * @param {Map<Object3D, Object3D>} map - Source to clone node mapping.
	 * @return {AffineRig} A reference to this instance.
	 * @private
	 */
	_adopt( source, map ) {

		const rules = new Map();

		for ( const [ node, terms ] of source._rules ) {

			const cloneNode = map.get( node );
			if ( cloneNode === undefined ) continue;

			const cloneTerms = new Array( terms.length );

			for ( let i = 0; i < terms.length; i ++ ) {

				const term = terms[ i ];
				const cloneTarget = map.get( term.target );
				if ( cloneTarget === undefined ) continue;

				cloneTerms[ i ] = {
					target: cloneTarget,
					weight: term.weight,
					offset: term.offset.clone()
				};

			}

			rules.set( cloneNode, cloneTerms );

		}

		this._rules = rules;
		return this;

	}

	_isValidNode( node ) {

		if ( node === null || node === undefined || node.isObject3D !== true ) return false;

		let current = node;

		while ( current !== null ) {

			if ( current === this.scene ) return true;
			current = current.parent;

		}

		return false;

	}

}

function checkResidual( world, predicted, scale ) {

	const tolerance = RESIDUAL_EPS * scale;

	for ( let i = 0; i < 12; i ++ ) {

		const residual = world[ i ] - predicted[ i ];

		if ( Number.isFinite( residual ) === false || Math.abs( residual ) >= tolerance ) {

			throw new RangeError( 'AffineRig: the coupled system could not be solved accurately.' );

		}

	}

}

// Solves one strongly connected component. Each node contributes 12 unknowns
// (three rows times four columns of its affine world matrix). Known matrices
// (scene root, app-controlled nodes and already solved components) are moved
// to the right hand side.
function solveComponent( component, unknown, validated, local, worlds, index ) {

	const size = component.length;
	const m = size * 12;
	const matrix = new Float64Array( m * m );
	const rhs = new Float64Array( m );

	const slot = new Map();
	for ( let s = 0; s < size; s ++ ) slot.set( unknown[ component[ s ] ], s );

	const variable = ( s, r, c ) => ( s * 12 + r * 4 + c );

	for ( let s = 0; s < size; s ++ ) {

		const node = unknown[ component[ s ] ];
		const ln = pad4( local.get( node ) );
		const terms = validated.get( node );

		for ( let r = 0; r < 3; r ++ ) {

			for ( let c = 0; c < 4; c ++ ) {

				const eq = variable( s, r, c );
				matrix[ eq * m + eq ] += 1;

				if ( terms !== undefined ) {

					for ( let t = 0; t < terms.length; t ++ ) {

						const term = terms[ t ];
						const k = multiply4( term.offset, ln );
						const targetSlot = slot.get( term.target );

						if ( targetSlot !== undefined ) {

							// W( t ) * K: coefficient on W( t )[ r ][ kCol ].
							for ( let kCol = 0; kCol < 4; kCol ++ ) {

								matrix[ eq * m + variable( targetSlot, r, kCol ) ] -=
									term.weight * k[ kCol * 4 + c ];

							}

						} else {

							const targetWorld = worlds.get( term.target );
							if ( targetWorld === undefined ) throw new RangeError( 'AffineRig: unresolved target.' );

							const product = multiply4( pad4( targetWorld ), k );
							rhs[ eq ] += term.weight * product[ r * 4 + c ];

						}

					}

				} else {

					const parent = node.parent;
					const parentSlot = slot.get( parent );

					if ( parentSlot !== undefined ) {

						for ( let kCol = 0; kCol < 4; kCol ++ ) {

							matrix[ eq * m + variable( parentSlot, r, kCol ) ] -= ln[ kCol * 4 + c ];

						}

					} else {

						const parentWorld = worlds.get( parent );
						if ( parentWorld === undefined ) throw new RangeError( 'AffineRig: unresolved parent.' );

						const product = multiply4( pad4( parentWorld ), ln );
						rhs[ eq ] += product[ r * 4 + c ];

					}

				}

			}

		}

	}

	solveLinearSystem( matrix, rhs, m );

	for ( let s = 0; s < size; s ++ ) {

		const node = unknown[ component[ s ] ];
		const affine = new Array( 12 );

		for ( let r = 0; r < 3; r ++ ) {

			for ( let c = 0; c < 4; c ++ ) {

				const value = rhs[ variable( s, r, c ) ];

				if ( Number.isFinite( value ) === false ) {

					throw new RangeError( 'AffineRig: non-finite solution.' );

				}

				affine[ r * 4 + c ] = value;

			}

		}

		worlds.set( node, affine );

	}

}

// Solves `matrix * x = rhs` in place (rhs receives the solution) with partial
// pivoting. Rejects pivot magnitudes that are small relative to the matrix.
function solveLinearSystem( matrix, rhs, m ) {

	let scale = 0;
	for ( let i = 0; i < matrix.length; i ++ ) {

		const value = Math.abs( matrix[ i ] );
		if ( value > scale ) scale = value;

	}

	const pivotTolerance = PIVOT_EPS * Math.max( 1, scale );

	for ( let k = 0; k < m; k ++ ) {

		let pivotRow = k;
		let pivotValue = Math.abs( matrix[ k * m + k ] );

		for ( let i = k + 1; i < m; i ++ ) {

			const value = Math.abs( matrix[ i * m + k ] );
			if ( value > pivotValue ) {

				pivotValue = value;
				pivotRow = i;

			}

		}

		if ( Number.isFinite( pivotValue ) === false || pivotValue <= pivotTolerance ) {

			throw new RangeError( 'AffineRig: singular coupled system.' );

		}

		if ( pivotRow !== k ) {

			for ( let j = k; j < m; j ++ ) {

				const tmp = matrix[ k * m + j ];
				matrix[ k * m + j ] = matrix[ pivotRow * m + j ];
				matrix[ pivotRow * m + j ] = tmp;

			}

			const tmp = rhs[ k ];
			rhs[ k ] = rhs[ pivotRow ];
			rhs[ pivotRow ] = tmp;

		}

		const pivot = matrix[ k * m + k ];

		for ( let i = k + 1; i < m; i ++ ) {

			const factor = matrix[ i * m + k ] / pivot;

			if ( factor === 0 ) continue;

			matrix[ i * m + k ] = 0;

			for ( let j = k + 1; j < m; j ++ ) {

				matrix[ i * m + j ] -= factor * matrix[ k * m + j ];

			}

			rhs[ i ] -= factor * rhs[ k ];

		}

	}

	for ( let i = m - 1; i >= 0; i -- ) {

		let value = rhs[ i ];

		for ( let j = i + 1; j < m; j ++ ) {

			value -= matrix[ i * m + j ] * rhs[ j ];

		}

		const result = value / matrix[ i * m + i ];

		if ( Number.isFinite( result ) === false ) {

			throw new RangeError( 'AffineRig: non-finite solution.' );

		}

		rhs[ i ] = result;

	}

}

// Iterative Tarjan. Components are emitted dependency-first: a component is
// emitted after every component reachable through its dependency edges.
function stronglyConnectedComponents( adjacency ) {

	const n = adjacency.length;
	const indices = new Int32Array( n ).fill( - 1 );
	const low = new Int32Array( n );
	const onStack = new Uint8Array( n );
	const stack = [];
	const components = [];
	let counter = 0;

	for ( let start = 0; start < n; start ++ ) {

		if ( indices[ start ] !== - 1 ) continue;

		const frames = [ { node: start, next: 0 } ];
		indices[ start ] = low[ start ] = counter ++;
		stack.push( start );
		onStack[ start ] = 1;

		while ( frames.length > 0 ) {

			const frame = frames[ frames.length - 1 ];
			const node = frame.node;
			const edges = adjacency[ node ];

			if ( frame.next < edges.length ) {

				const next = edges[ frame.next ++ ];

				if ( indices[ next ] === - 1 ) {

					indices[ next ] = low[ next ] = counter ++;
					stack.push( next );
					onStack[ next ] = 1;
					frames.push( { node: next, next: 0 } );

				} else if ( onStack[ next ] === 1 ) {

					if ( indices[ next ] < low[ node ] ) low[ node ] = indices[ next ];

				}

			} else {

				frames.pop();

				if ( frames.length > 0 ) {

					const parent = frames[ frames.length - 1 ].node;
					if ( low[ node ] < low[ parent ] ) low[ parent ] = low[ node ];

				}

				if ( low[ node ] === indices[ node ] ) {

					const component = [];

					while ( true ) {

						const member = stack.pop();
						onStack[ member ] = 0;
						component.push( member );
						if ( member === node ) break;

					}

					components.push( component );

				}

			}

		}

	}

	return components;

}

export { AffineRig };
