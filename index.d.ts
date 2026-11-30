export default class Martini {
  constructor(gridSize?: number);
  createTile(terrain: ArrayLike<number>): Tile;
  createTerrainTransition(tiles: TransitionTileSpec[]): TerrainTransition;
}

export class Tile {
  constructor(terrain: ArrayLike<number>, martini: Martini);
  update(): void;
  getMesh(maxError?: number): {
    vertices: Uint16Array;
    triangles: Uint32Array;
  };
}

export type TransitionSide = 'S' | 'T' | 'W' | 'E';
export type EndpointName = 'A' | 'B';

export interface EndpointSpec {
  /** Endpoint heights; falls back to the tile's shared terrain when omitted. */
  terrain?: ArrayLike<number>;
  /** Non-negative RTIN error threshold for this endpoint. */
  maxError: number;
}

export interface TransitionTileSpec {
  /** Integer lattice cell coordinate (cell origin is i * (gridSize - 1)). */
  i: number;
  j: number;
  /** Optional shared (2^k+1)^2 heights reused by endpoints without their own. */
  terrain?: ArrayLike<number>;
  A: EndpointSpec;
  B: EndpointSpec;
}

export class TerrainTransition {
  readonly gridSize: number;
  readonly vertexCount: number;
  readonly triangleCount: number;
  /** Global integer lattice XY (two ints per vertex) of the common mesh. */
  readonly vertices: Int32Array;
  /** Triangle indices of the fixed common refinement. */
  readonly triangles: Uint32Array;
  /** Per-vertex heights of the surface interpolated at u in [0, 1]. */
  getHeights(u?: number): Float64Array;
  /** Height of one common lattice vertex at u. */
  getHeightAt(X: number, Y: number, u?: number): number;
  /** Surface height at any covered global point (need not be a vertex). */
  sampleHeight(X: number, Y: number, u?: number): number;
  /** Endpoint vertex index grid (gridSize^2, -1 where unused), as a copy. */
  getEndpointIndexGrid(endpoint: EndpointName, i: number, j: number): Int32Array;
  /** Finalized endpoint leaf triangles as common vertex index triples. */
  getEndpointTriangles(endpoint: EndpointName, i: number, j: number): number[][];
  /** Welded common vertex indices along one tile side, in lattice order. */
  getSideChain(i: number, j: number, side: TransitionSide): number[];
}

export function createTerrainTransition(
  MartiniClass: typeof Martini,
  tiles: TransitionTileSpec[],
): TerrainTransition;
