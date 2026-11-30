import { SceneData } from './SceneData.js';
import { LightingData } from './LightingData.js';
import { RenderStates } from './RenderStates.js';
import { RenderQueue } from './RenderQueue.js';
import { Sphere } from '../math/Sphere.js';
import { Box3 } from '../math/Box3.js';

const MAX_REFLECTION_VOLUMES = 4;

const _meshBox = new Box3();
const _volumeBox = new Box3();

/**
 * RenderCollector traverses the scene graph and collects all necessary rendering information.
 * It manages scene data, lighting data, and per-camera render states/queues.
 */
class RenderCollector {

	/**
	 * Creates a new RenderCollector instance.
	 * In most cases, RenderCollector does not need to be created manually,
	 * as Scene will automatically create one. See {@link Scene#collector}.
	 */
	constructor() {
		// collects scene and lighting data for single scene

		this.sceneData = new SceneData();
		this.lightingData = new LightingData();

		// collects render states and render queues for each camera

		this._renderStatesMap = new WeakMap();
		this._renderQueueMap = new WeakMap();

		// internal states

		this._lightingNeedsUpdate = true;
		this._skeletonVersion = 1;

		// Reflection volumes seen during the current scene traversal.
		this._reflectionVolumes = [];

		const _boundingSphere = new Sphere();

		/**
		 * Visibility checking function called during scene traversal.
		 * Determines whether an object should be included in the render queue.
		 * Can be overridden to implement custom culling logic (LOD, distance, etc.).
		 * @param {Object3D} object - The object to test for visibility.
		 * @param {Camera} camera - The camera to test against.
		 * @returns {boolean} True if the object should be rendered, false to cull it.
		 * @type {Function}
		 * @example
		 * // Custom visibility check that always returns true
		 * collector.checkVisibility = function(object, camera) {
		 *     return true;
		 * };
		 */
		this.checkVisibility = function(object, camera) {
			if (!object.renderable) {
				return false;
			}

			if (!object.frustumCulled || !camera.frustumCulled) {
				return true;
			}

			_boundingSphere.copy(object.geometry.boundingSphere).applyMatrix4(object.worldMatrix);

			return camera.frustum.intersectsSphere(_boundingSphere);
		};
	}

	/**
	 * Setting this property to `true` indicates the lighting data needs to be updated.
	 * Lighting data updates are triggered by the {@link RenderCollector#traverseAndCollect} method.
	 * @type {boolean}
	 * @default false
	 * @param {boolean} value
	 */
	set lightingNeedsUpdate(value) {
		if (value) {
			this._lightingNeedsUpdate = true;
		}
	}

	/**
	 * Setting this property to `true` indicates all skeletons in the scene should be updated.
	 * Skeleton updates are triggered by the {@link RenderCollector#traverseAndCollect} method.
	 * @type {boolean}
	 * @default false
	 * @param {boolean} value
	 */
	set skeletonNeedsUpdate(value) {
		if (value) {
			this._skeletonVersion++;
		}
	}

	/**
	 * Get the RenderStates for the scene and camera.
	 * If the RenderStates for the camera does not exist, it will be created.
	 * @param {Camera} camera - The render camera.
	 * @returns {RenderStates} The target render states.
	 */
	getRenderStates(camera) {
		let renderStates = this._renderStatesMap.get(camera);
		if (!renderStates) {
			// every camera has its own RenderStates
			// but they share the same scene and lighting data
			renderStates = new RenderStates(this.sceneData, this.lightingData);
			this._renderStatesMap.set(camera, renderStates);
		}
		return renderStates;
	}

	/**
	 * Get the RenderQueue for the scene and camera.
	 * If the RenderQueue for the camera does not exist, it will be created.
	 * @param {Camera} camera - The render camera.
	 * @returns {RenderQueue} The target render queue.
	 */
	getRenderQueue(camera) {
		let renderQueue = this._renderQueueMap.get(camera);
		if (!renderQueue) {
			renderQueue = new RenderQueue();
			this._renderQueueMap.set(camera, renderQueue);
		}
		return renderQueue;
	}

	/**
	 * Traverse the scene and collect all renderable objects, lights and skeletons.
	 * This method will update the RenderQueue and RenderStates for the camera.
	 * @param {Scene} scene - The scene to traverse.
	 * @param {Camera} camera - The camera to collect renderable objects for.
	 * @returns {RenderQueue} The collected render queue.
	 */
	traverseAndCollect(scene, camera) {
		const sceneData = this.sceneData;
		const lightingData = this.lightingData;

		const lightingNeedsUpdate = this._lightingNeedsUpdate;

		const renderQueue = this.getRenderQueue(camera);

		if (lightingNeedsUpdate) {
			lightingData.begin();
		}

		renderQueue.begin();

		// Reflection volumes can be children of any node, so they have to be
		// gathered before meshes are pushed into the queue.
		this._reflectionVolumes.length = 0;

		try {
			if (scene.reflectionVolumesEnabled !== false) {
				this._collectReflectionVolumes(scene);
			}

			this._traverseAndCollect(scene, camera, renderQueue);
		} finally {
			// Always close the queue and the lighting batch, even when a
			// per-mesh check throws (for example too many volumes).
			renderQueue.end();

			if (lightingNeedsUpdate) {
				lightingData.end(sceneData);
				this._lightingNeedsUpdate = false;
			}
		}

		// Since skeletons may be referenced by different mesh,
		// it is necessary to collect skeletons in the scene in order to avoid repeated updates.
		// For IOS platform, we should try to avoid repeated texture updates within one frame,
		// otherwise the performance will be seriously degraded.
		const skeletonVersion = this._skeletonVersion;
		for (const skeleton of _skeletons) {
			// Skeleton version ensures uncollected skeletons will be updated in subsequent frames
			if (skeleton._version !== skeletonVersion) {
				skeleton.updateBones(sceneData);
				skeleton._version = skeletonVersion;
			}
		}
		_skeletons.clear();

		return renderQueue;
	}

	_traverseAndCollect(object, camera, renderQueue) {
		if (!object.visible) {
			return;
		}

		if (object.isMesh) {
			if (this.checkVisibility(object, camera)) {
				renderQueue.push(object, camera, this._getReflectionVolumeCandidates(object));
				if (object.skeleton) {
					_skeletons.add(object.skeleton);
				}
			}
		} else if (object.isLight) {
			this.lightingData.collect(object);
		}

		const children = object.children;
		for (let i = 0, l = children.length; i < l; i++) {
			this._traverseAndCollect(children[i], camera, renderQueue);
		}
	}

	_collectReflectionVolumes(object) {
		if (!object.visible) {
			return;
		}

		if (object.isReflectionVolume) {
			this._reflectionVolumes.push(object);
		}

		const children = object.children;
		for (let i = 0, l = children.length; i < l; i++) {
			this._collectReflectionVolumes(children[i]);
		}
	}

	/**
	 * Build the per-mesh list of local reflection volume candidates.
	 * Only visible volumes attached to the scene are considered; the test is a
	 * conservative world-space AABB overlap so meshes crossing a volume box are
	 * kept even when their center is outside.
	 * @private
	 * @param {Object3D} object - The mesh.
	 * @returns {Array|null} The sorted candidate snapshot, or null when there are none.
	 */
	_getReflectionVolumeCandidates(object) {
		const volumes = this._reflectionVolumes;

		if (volumes.length === 0) {
			return null;
		}

		const geometry = object.geometry;
		const geometryBox = geometry.boundingBox;

		if (!geometryBox || geometryBox.isEmpty()) {
			geometry.computeBoundingBox();
		}

		const hasMeshBox = !!geometryBox && !geometryBox.isEmpty();

		if (hasMeshBox) {
			_meshBox.copy(geometryBox).applyMatrix4(object.worldMatrix);
		} else {
			// Without geometry bounds we cannot cull anything conservatively.
			_meshBox.makeEmpty();
		}

		const candidates = [];

		for (let i = 0, l = volumes.length; i < l; i++) {
			const volume = volumes[i];

			if (!hasMeshBox) {
				candidates.push(volume);
				continue;
			}

			volume.getWorldBox(_volumeBox);

			if (boxesOverlap(_meshBox, _volumeBox)) {
				candidates.push(volume);
			}
		}

		if (candidates.length > MAX_REFLECTION_VOLUMES) {
			throw new RangeError(
				'RenderCollector: mesh "' + (object.name || object.id) + '" overlaps ' + candidates.length +
				' reflection volumes, but at most ' + MAX_REFLECTION_VOLUMES + ' are supported.'
			);
		}

		candidates.sort(sortByVolumeId);

		return candidates;
	}

}

function sortByVolumeId(a, b) {
	return a.id - b.id;
}

function boxesOverlap(a, b) {
	return a.min.x <= b.max.x && a.max.x >= b.min.x &&
		a.min.y <= b.max.y && a.max.y >= b.min.y &&
		a.min.z <= b.max.z && a.max.z >= b.min.z;
}

const _skeletons = new Set();

export { RenderCollector };