import {
    GeometryBase, IGeometryAttributeBuffer, IGeometryBufferChunk,
    IStaticGeometryAttribute, IDefaultStaticGeometryAttributes
} from './GeometryBase';
import { Base } from './core/Base';
import { BoundingBox } from './math/BoundingBox';
import { Matrix4 } from './math/Matrix4';
import { IMorphDescriptor } from './Morph';


export class Geometry extends GeometryBase {

    boundingBox: BoundingBox;

    /**
     * Present only on geometries created for a glTF primitive with morph
     * targets. Holds the shared immutable base shape and target deltas.
     */
    morph?: IMorphDescriptor;

    isUniqueVertex(): boolean;

    getEnabledAttributes(): string[];

    generateVertexNormals(): void;

    generateFaceNormals(): void;

    generateTangents(): void;

    generateUniqueVertex(): void;

    generateBarycentric(): void;

    applyTransform(matrix: Matrix4): void;

    static STATIC_DRAW: number;
    static DYNAMIC_DRAW: number;
    static STREAM_DRAW: number;
}
