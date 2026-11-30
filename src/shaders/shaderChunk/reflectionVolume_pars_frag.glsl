#ifdef USE_REFLECTION_VOLUMES
    uniform samplerCube u_ReflectionVolumeMap[NUM_REFLECTION_VOLUMES];
    uniform int u_ReflectionVolumeMipLevel[NUM_REFLECTION_VOLUMES];
    uniform int u_ReflectionVolumeCount;
    uniform mat4 u_ReflectionVolumeWorldMatrix[NUM_REFLECTION_VOLUMES];
    uniform mat4 u_ReflectionVolumeInverseMatrix[NUM_REFLECTION_VOLUMES];
    uniform vec3 u_ReflectionVolumeHalfSize[NUM_REFLECTION_VOLUMES];
    uniform vec3 u_ReflectionVolumeCapturePosition[NUM_REFLECTION_VOLUMES];
    uniform float u_ReflectionVolumeBlendStart[NUM_REFLECTION_VOLUMES];
    uniform float u_ReflectionVolumeFlip[NUM_REFLECTION_VOLUMES];
    uniform float u_ReflectionVolumeSpecular;

    // Same Trowbridge-Reitz to mip level mapping as the global light probe.
    // The local cubemap's own dimensions supply its mip range, so each volume
    // gets a different maximum level from the global environment.
    float getReflectionVolumeMIPLevel(const in float roughness, const in int maximumMIPLevel) {
        float maxMIPLevelScalar = float(maximumMIPLevel);

        float sigma = PI * roughness * roughness / (1.0 + roughness);
        float desiredMIPLevel = maxMIPLevelScalar + log2(sigma);

        return clamp(desiredMIPLevel, 0.0, maxMIPLevelScalar);
    }

    // Mirrors ReflectionVolume.sample in the fragment shader.
    // Returns the corrected cubemap direction in xyz and the raw volume weight in w.
    vec4 sampleReflectionVolume(const in int index, const in vec3 worldPoint, const in vec3 worldDirection) {
        vec3 fallback = normalize(worldDirection);

        mat4 inverseMatrix = u_ReflectionVolumeInverseMatrix[index];
        vec3 halfSize = u_ReflectionVolumeHalfSize[index];

        vec3 localPoint = (inverseMatrix * vec4(worldPoint, 1.0)).xyz;
        vec3 localDirection = (inverseMatrix * vec4(worldDirection, 0.0)).xyz;

        float r = max(max(abs(localPoint.x) / halfSize.x, abs(localPoint.y) / halfSize.y), abs(localPoint.z) / halfSize.z);
        float weight = clamp((1.0 - r) / (1.0 - u_ReflectionVolumeBlendStart[index]), 0.0, 1.0);

        if (weight <= 0.0) {
            return vec4(fallback, weight);
        }

        // First non-negative exit of the local box. The direction is intentionally
        // not normalized, so the ray parameter matches the world-space ray.
        float tExit = 1.0e30;

        if (localDirection.x != 0.0) {
            float t0 = (-halfSize.x - localPoint.x) / localDirection.x;
            float t1 = (halfSize.x - localPoint.x) / localDirection.x;
            tExit = min(tExit, max(t0, t1));
        }
        if (localDirection.y != 0.0) {
            float t0 = (-halfSize.y - localPoint.y) / localDirection.y;
            float t1 = (halfSize.y - localPoint.y) / localDirection.y;
            tExit = min(tExit, max(t0, t1));
        }
        if (localDirection.z != 0.0) {
            float t0 = (-halfSize.z - localPoint.z) / localDirection.z;
            float t1 = (halfSize.z - localPoint.z) / localDirection.z;
            tExit = min(tExit, max(t0, t1));
        }

        if (tExit >= 1.0e29) {
            return vec4(fallback, weight);
        }

        if (tExit < 0.0) tExit = 0.0;

        vec3 localExit = localPoint + tExit * localDirection;

        mat4 worldMatrix = u_ReflectionVolumeWorldMatrix[index];
        vec3 worldExit = (worldMatrix * vec4(localExit, 1.0)).xyz;
        vec3 worldCapture = (worldMatrix * vec4(u_ReflectionVolumeCapturePosition[index], 1.0)).xyz;

        vec3 corrected = worldExit - worldCapture;
        float correctedLength = length(corrected);

        if (correctedLength <= 0.0) {
            return vec4(fallback, weight);
        }

        return vec4(corrected / correctedLength, weight);
    }

    // Blends the local reflection volumes that overlap this draw with the
    // global environment radiance. Evaluated per fragment, so every fragment
    // gets its own corrected cubemap direction.
    vec3 getReflectionVolumeSpecular(
        const in vec3 worldPoint,
        const in float roughness,
        const in vec3 normal,
        const in vec3 globalEnvDir,
        const in vec3 globalRadiance
    ) {
        if (u_ReflectionVolumeCount <= 0) {
            return globalRadiance;
        }

        // Normalize once; the per-volume ray parameter must preserve the
        // unnormalized inverse-transformed direction.
        vec3 envDirection = normalize(globalEnvDir);

        float totalWeight = 0.0;
        vec3 accumulated = vec3(0.0);

        #pragma unroll_loop_start
        for (int i = 0; i < NUM_REFLECTION_VOLUMES; i++) {
            if (UNROLLED_LOOP_INDEX < u_ReflectionVolumeCount) {
                vec4 volumeSample = sampleReflectionVolume(UNROLLED_LOOP_INDEX, worldPoint, envDirection);

                if (volumeSample.w > 0.0) {
                    int maximumMIPLevel = u_ReflectionVolumeMipLevel[UNROLLED_LOOP_INDEX];
                    float specularMIPLevel = getReflectionVolumeMIPLevel(roughness, maximumMIPLevel);

                    // Keep the global probe's normal/reflection mixing convention.
                    vec3 coordVec = normalize(mix(volumeSample.xyz, normal, roughness * roughness));
                    coordVec.x *= u_ReflectionVolumeFlip[UNROLLED_LOOP_INDEX];

                    vec4 envMapColor;
                    #ifdef TEXTURE_LOD_EXT
                        envMapColor = textureCubeLodEXT(u_ReflectionVolumeMap[UNROLLED_LOOP_INDEX], coordVec, specularMIPLevel);
                    #else
                        envMapColor = textureCube(u_ReflectionVolumeMap[UNROLLED_LOOP_INDEX], coordVec, specularMIPLevel);
                    #endif

                    // Local volumes support linear-encoded cubemaps only.
                    accumulated += volumeSample.w * envMapColor.rgb;
                    totalWeight += volumeSample.w;
                }
            }
        }
        #pragma unroll_loop_end

        // w0 = max(0, 1 - sum(wi)), D = max(1, sum(wi))
        float globalWeight = max(0.0, 1.0 - totalWeight);
        float denominator = max(1.0, totalWeight);

        // The volume term receives the same env specular intensity as the
        // global probe; the residual term keeps the global radiance as-is.
        return (globalWeight * globalRadiance + accumulated * u_ReflectionVolumeSpecular) / denominator;
    }
#endif
