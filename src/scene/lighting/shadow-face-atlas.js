// Per-face allocation of clustered shadow faces inside a single square shadow atlas.
//
// The pool is a square quadtree (buddy) block pool. Its root covers the whole atlas
// resolution and its smallest allocatable blocks are `minFaceSize` pixels on a side.
// Every allocation is a power-of-two square, and blocks are always axis aligned at
// their own size grid, so sibling blocks can be merged back when a light is released.
//
// A spot light owns one face; an omni (point) light owns the six cubemap faces in the
// engine's fixed face order. The six faces of an omni are allocated as one transaction:
// if any face cannot be placed, the temporary occupation of that light is rolled back
// and the whole light is reported as rejected.

const DEFAULT_MIN_FACE_SIZE = 16;

const isPositivePowerOfTwo = (value) => {
    return Number.isInteger(value) && value > 0 && (value & (value - 1)) === 0;
};

// A node of the quadtree. A node is either a free/occupied leaf (children === null)
// or an internal node with exactly four children ordered by y then x:
// [top-left, top-right, bottom-left, bottom-right].
class FaceBlockNode {
    constructor(x, y, size, parent) {
        this.x = x;
        this.y = y;
        this.size = size;
        this.parent = parent;
        this.children = null;
        // true while this leaf block is occupied by a shadow face
        this.occupied = false;
    }
}

class ShadowFaceAtlas {
    /**
     * @param {number} resolution - Side length of the square atlas in pixels, a positive
     * power of two.
     * @param {number} [minFaceSize] - Smallest allocatable face/block size in pixels, a
     * positive power of two >= 16 and <= resolution.
     */
    constructor(resolution, minFaceSize = DEFAULT_MIN_FACE_SIZE) {
        if (!isPositivePowerOfTwo(resolution)) {
            throw new RangeError(`ShadowFaceAtlas: resolution must be a positive power of two, got ${resolution}`);
        }
        if (!isPositivePowerOfTwo(minFaceSize) || minFaceSize < DEFAULT_MIN_FACE_SIZE) {
            throw new RangeError(`ShadowFaceAtlas: minFaceSize must be a power of two >= ${DEFAULT_MIN_FACE_SIZE}, got ${minFaceSize}`);
        }
        if (resolution < minFaceSize) {
            throw new RangeError(`ShadowFaceAtlas: resolution (${resolution}) must be >= minFaceSize (${minFaceSize})`);
        }

        this._resolution = resolution;
        this._minFaceSize = minFaceSize;
        this._root = new FaceBlockNode(0, 0, resolution, null);

        // id -> committed entry: { id, type, faceSize, faces: [[x, y, size], ...], nodes }
        // The plain `faces` data is the owned snapshot returned to callers; `nodes` are
        // the live quadtree leaves backing the allocation.
        this._entries = new Map();
    }

    /** @type {number} */
    get resolution() {
        return this._resolution;
    }

    /** @type {number} */
    get minFaceSize() {
        return this._minFaceSize;
    }

    // Validate a full request batch up front. Every check is performed before any pool
    // state is touched, so invalid input leaves the previous result intact.
    _validateRequests(requests) {
        if (!Array.isArray(requests)) {
            throw new RangeError('ShadowFaceAtlas.update: requests must be an array');
        }

        const seenIds = new Set();
        const validated = new Array(requests.length);

        for (let i = 0; i < requests.length; i++) {
            const request = requests[i];
            if (!request || typeof request !== 'object') {
                throw new RangeError(`ShadowFaceAtlas.update: request[${i}] must be an object`);
            }

            const { id, type, faceSize, priority } = request;

            if (!Number.isSafeInteger(id) || id < 0) {
                throw new RangeError(`ShadowFaceAtlas.update: request[${i}] id must be a non-negative safe integer, got ${id}`);
            }
            if (seenIds.has(id)) {
                throw new RangeError(`ShadowFaceAtlas.update: duplicate request id ${id}`);
            }
            seenIds.add(id);

            if (type !== 'spot' && type !== 'omni') {
                throw new RangeError(`ShadowFaceAtlas.update: request id ${id} has unsupported type ${String(type)} (expected 'spot' or 'omni')`);
            }

            if (!isPositivePowerOfTwo(faceSize) || faceSize < this._minFaceSize || faceSize > this._resolution) {
                throw new RangeError(`ShadowFaceAtlas.update: request id ${id} faceSize must be a power of two in [${this._minFaceSize}, ${this._resolution}], got ${faceSize}`);
            }

            if (!Number.isFinite(priority)) {
                throw new RangeError(`ShadowFaceAtlas.update: request id ${id} priority must be a finite number, got ${priority}`);
            }

            validated[i] = { id, type, faceSize, priority };
        }

        return validated;
    }

    // Find the smallest free leaf block that can hold a face of `size`. Blocks of the
    // same size are ordered by y then x.
    _findBestFreeLeaf(size) {
        let best = null;
        const visit = (node) => {
            if (node.children === null) {
                if (!node.occupied && node.size >= size) {
                    if (!best || node.size < best.size ||
                        (node.size === best.size && (node.y < best.y || (node.y === best.y && node.x < best.x)))) {
                        best = node;
                    }
                }
                return;
            }
            for (let i = 0; i < 4; i++) {
                visit(node.children[i]);
            }
        };
        visit(this._root);
        return best;
    }

    // Allocate one square face of `size` pixels, splitting a larger free block down to
    // the requested size. Splits always descend through the y-then-x first child.
    _allocateFace(size) {
        const block = this._findBestFreeLeaf(size);
        if (!block) {
            return null;
        }

        let node = block;
        while (node.size > size) {
            const half = node.size >> 1;
            const { x, y } = node;
            node.children = [
                new FaceBlockNode(x, y, half, node),             // top-left
                new FaceBlockNode(x + half, y, half, node),      // top-right
                new FaceBlockNode(x, y + half, half, node),      // bottom-left
                new FaceBlockNode(x + half, y + half, half, node) // bottom-right
            ];
            // y then x ordering: continue into the first child
            node = node.children[0];
        }

        node.occupied = true;
        return { x: node.x, y: node.y, size: node.size, node };
    }

    // Release an occupied leaf and merge free siblings up the tree as far as possible.
    _releaseLeaf(node) {
        node.occupied = false;

        let child = node;
        let parent = node.parent;
        while (parent && parent.children) {
            const siblings = parent.children;
            let allFree = true;
            for (let i = 0; i < 4; i++) {
                const sibling = siblings[i];
                if (sibling.children !== null || sibling.occupied) {
                    allFree = false;
                    break;
                }
            }
            if (!allFree) {
                break;
            }

            // all four children are free leaves: collapse them back into one free block
            parent.children = null;
            parent.occupied = false;
            child = parent;
            parent = parent.parent;
        }

        return child;
    }

    _releaseEntry(entry) {
        for (const node of entry.nodes) {
            this._releaseLeaf(node);
        }
    }

    static _cloneFaces(faces) {
        return faces.map(face => [face[0], face[1], face[2]]);
    }

    static _facesEqual(a, b) {
        if (a.length !== b.length) {
            return false;
        }
        for (let i = 0; i < a.length; i++) {
            if (a[i][0] !== b[i][0] || a[i][1] !== b[i][1] || a[i][2] !== b[i][2]) {
                return false;
            }
        }
        return true;
    }

    /**
     * Runs one allocation frame.
     *
     * Lights still present with an unchanged face size (and type) keep their whole
     * allocation first. Lights that disappeared or changed size are released and their
     * free sibling blocks merged. The remaining lights are allocated in priority
     * descending, then id ascending order. Each omni light's six faces are committed
     * together; a failure rolls back its temporary blocks and rejects the whole light.
     *
     * @param {Array<{id: number, type: 'spot'|'omni', faceSize: number, priority: number}>} requests
     * @returns {{allocations: Array<{id: number, faces: Array<[number, number, number]>}>, rejected: number[], moved: number[]}}
     * An owned snapshot; mutating it never affects later results.
     */
    update(requests) {
        const validated = this._validateRequests(requests);

        const oldEntries = this._entries;
        const requestedById = new Map();
        for (const request of validated) {
            requestedById.set(request.id, request);
        }

        const newEntries = new Map();
        const keepIds = new Set();

        // Phase 1 - preserve lights whose request is unchanged, whole and in place.
        for (const [id, oldEntry] of oldEntries) {
            const request = requestedById.get(id);
            if (request && request.faceSize === oldEntry.faceSize && request.type === oldEntry.type) {
                keepIds.add(id);
                newEntries.set(id, {
                    id,
                    type: oldEntry.type,
                    faceSize: oldEntry.faceSize,
                    faces: ShadowFaceAtlas._cloneFaces(oldEntry.faces),
                    nodes: oldEntry.nodes
                });
            }
        }

        // Phase 2 - recycle lights that disappeared or changed their requirements,
        // merging free buddy siblings.
        for (const [id, oldEntry] of oldEntries) {
            if (!keepIds.has(id)) {
                this._releaseEntry(oldEntry);
            }
        }

        // Phase 3 - allocate the remaining lights: priority desc, id asc.
        const pending = validated.filter(request => !keepIds.has(request.id));
        pending.sort((a, b) => (b.priority - a.priority) || (a.id - b.id));

        const rejected = [];
        const moved = [];

        for (const request of pending) {
            const faceCount = request.type === 'spot' ? 1 : 6;
            const placed = [];
            let failed = false;

            for (let face = 0; face < faceCount; face++) {
                const block = this._allocateFace(request.faceSize);
                if (!block) {
                    failed = true;
                    break;
                }
                placed.push(block);
            }

            if (failed) {
                // roll back every temporary block of this light, then reject it whole
                for (const block of placed) {
                    this._releaseLeaf(block.node);
                }
                rejected.push(request.id);
                continue;
            }

            const faces = placed.map(block => [block.x, block.y, block.size]);
            newEntries.set(request.id, {
                id: request.id,
                type: request.type,
                faceSize: request.faceSize,
                faces,
                nodes: placed.map(block => block.node)
            });

            // moved = newly successful id, or an existing id whose face rects changed
            const oldEntry = oldEntries.get(request.id);
            if (!oldEntry || !ShadowFaceAtlas._facesEqual(oldEntry.faces, faces)) {
                moved.push(request.id);
            }
        }

        // Commit the new result. The tree already reflects the same state.
        this._entries = newEntries;

        const allocations = [...newEntries.values()]
        .sort((a, b) => a.id - b.id)
        .map(entry => ({
            id: entry.id,
            faces: ShadowFaceAtlas._cloneFaces(entry.faces)
        }));

        rejected.sort((a, b) => a - b);
        moved.sort((a, b) => a - b);

        return { allocations, rejected, moved };
    }

    /**
     * Returns an owned copy of the allocation of `id`, or null when the id is not
     * currently allocated.
     *
     * @param {number} id
     * @returns {{id: number, faces: Array<[number, number, number]>}|null}
     */
    get(id) {
        const entry = this._entries.get(id);
        if (!entry) {
            return null;
        }
        return {
            id: entry.id,
            faces: ShadowFaceAtlas._cloneFaces(entry.faces)
        };
    }
}

export { ShadowFaceAtlas, DEFAULT_MIN_FACE_SIZE as SHADOW_FACE_ATLAS_MIN_SIZE };
