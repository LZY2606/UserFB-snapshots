import { Node } from '../Node';

export type MorphInterpolation = 'STEP' | 'LINEAR' | 'CUBICSPLINE';

export class SamplerTrack {

    constructor(opts?: {
        name?: string,
        target?: Node
    });

    name: string;

    position: Float32Array;

    rotation: Float32Array;

    scale: Float32Array;

    /** Current morph weights; populated by a glTF `weights` channel. */
    weights: Float32Array | null;

    channels: {
        time: Float32Array;
        position: Float32Array;
        rotation: Float32Array;
        scale: Float32Array;
        /** Flat SCALAR sampler output, interpreted per morph target. */
        weights: Float32Array | null;
    }

    /** Interpolation mode per channel (glTF defaults to LINEAR). */
    interpolations: {
        position: MorphInterpolation;
        rotation: MorphInterpolation;
        scale: MorphInterpolation;
        weights: MorphInterpolation;
    }

    /** Sample the track at the given time in milliseconds. */
    setTime(time: number): void;

    getSubClip(startTime: number, endTime: number): SamplerTrack;
}
