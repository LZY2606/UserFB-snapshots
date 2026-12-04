import { Geometry } from './Geometry';

/**
 * A single glTF morph target. Delta arrays are relative to the base shape.
 * A null attribute means the target does not modify that attribute.
 */
export class MorphTarget {
    constructor(opts?: {
        name?: string;
        position?: Float32Array;
        normal?: Float32Array;
        tangent?: Float32Array;
    });

    name: string;

    /** POSITION deltas, vec3 per vertex (read-only shared data). */
    position: Float32Array | null;

    /** NORMAL deltas, vec3 per vertex (read-only shared data). */
    normal: Float32Array | null;

    /** TANGENT xyz deltas, vec3 per vertex (read-only shared data). */
    tangent: Float32Array | null;
}

export interface IMorphDescriptor {
    targets: MorphTarget[];
    weightCount: number;
    basePosition: Float32Array;
    baseNormal: Float32Array | null;
    baseTangent: Float32Array | null;
}

/**
 * Build the dynamic geometry of a morphable primitive template.
 */
export function createMorphGeometry(geometry: Geometry, targets: MorphTarget[]): Geometry;

/**
 * Create a per-node work geometry that shares the immutable morph descriptor.
 */
export function createInstanceMorphGeometry(geometry: Geometry): Geometry;

/**
 * Evaluate morph weights into the writable draw attributes of a geometry
 * in mesh bind space and notify the buffer upload mechanism.
 */
export function applyMorphWeights(geometry: Geometry, weights: ArrayLike<number>): void;
