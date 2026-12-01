// Local ReflectionVolume sampling.
// Only the indirect specular radiance is replaced; the diffuse environment path
// and the clearcoat specular path keep using the global environment cubemap.
// This block is self-contained so it also works when no global environment exists.
#if defined(USE_PBR) && defined(USE_LOCAL_REFLECTION)
    #define LOCAL_REFLECTION_VOLUME_COUNT 4

    // Forward world matrices and their inverses, one slot per candidate volume.
    uniform mat4 u_LocalVolumeMatrix[LOCAL_REFLECTION_VOLUME_COUNT];
    uniform mat4 u_LocalVolumeInvMatrix[LOCAL_REFLECTION_VOLUME_COUNT];
    // xyz: local half size, w: blendStart
    uniform vec4 u_LocalVolumeParams[LOCAL_REFLECTION_VOLUME_COUNT];
    // xyz: local capture position
    uniform vec4 u_LocalVolumeCapture[LOCAL_REFLECTION_VOLUME_COUNT];
    uniform samplerCube u_LocalEnvMap[LOCAL_REFLECTION_VOLUME_COUNT];
    // Each local probe carries its own max mip level, derived from its own texture size.
    uniform int u_LocalMaxMipLevel[LOCAL_REFLECTION_VOLUME_COUNT];
    // Cubemap coordinate convention: +1 for render-to-texture probes, -1 otherwise,
    // matching the global environment path's envMapParams.z.
    uniform int u_LocalEnvFlip[LOCAL_REFLECTION_VOLUME_COUNT];
    uniform int u_LocalVolumeCount;
    // Specular intensity shared with the global path (scene * material envMapIntensity).
    uniform float u_LocalEnvSpecular;

    // Trowbridge-Reitz distribution to MIP level, same logic as the global env path.
    float getLocalSpecularMIPLevel(const in float roughness, const in int maxMipLevel) {
        float maxMIPLevelScalar = float(maxMipLevel);
        float sigma = PI * roughness * roughness / (1.0 + roughness);
        float desiredMIPLevel = maxMIPLevelScalar + log2(sigma);
        return clamp(desiredMIPLevel, 0.0, maxMIPLevelScalar);
    }

    // Same weight as ReflectionVolume.sample on the CPU.
    float localReflectionWeight(const in int index, const in vec3 worldPoint) {
        vec3 localPoint = (u_LocalVolumeInvMatrix[index] * vec4(worldPoint, 1.0)).xyz;
        vec3 halfSize = u_LocalVolumeParams[index].xyz;

        float r = max(
            max(abs(localPoint.x) / halfSize.x, abs(localPoint.y) / halfSize.y),
            abs(localPoint.z) / halfSize.z
        );

        return clamp((1.0 - r) / (1.0 - u_LocalVolumeParams[index].w), 0.0, 1.0);
    }

    // Corrected cubemap direction: first non-negative exit of the world ray out of
    // the local box, converted back to world space and aimed at the capture position.
    vec3 localReflectionDirection(const in int index, const in vec3 worldPoint, const in vec3 worldDirection) {
        mat4 invMatrix = u_LocalVolumeInvMatrix[index];

        vec3 localPoint = (invMatrix * vec4(worldPoint, 1.0)).xyz;
        // The inverse-transformed direction must not be normalized, otherwise the
        // shared ray parameter no longer matches the world ray.
        vec3 localDirection = (invMatrix * vec4(worldDirection, 0.0)).xyz;
        vec3 halfSize = u_LocalVolumeParams[index].xyz;

        float tExit = 3.402823466e38;

        if (localDirection.x != 0.0) {
            float t1 = (-halfSize.x - localPoint.x) / localDirection.x;
            float t2 = (halfSize.x - localPoint.x) / localDirection.x;
            tExit = min(tExit, max(t1, t2));
        }
        if (localDirection.y != 0.0) {
            float t1 = (-halfSize.y - localPoint.y) / localDirection.y;
            float t2 = (halfSize.y - localPoint.y) / localDirection.y;
            tExit = min(tExit, max(t1, t2));
        }
        if (localDirection.z != 0.0) {
            float t1 = (-halfSize.z - localPoint.z) / localDirection.z;
            float t2 = (halfSize.z - localPoint.z) / localDirection.z;
            tExit = min(tExit, max(t1, t2));
        }

        tExit = max(tExit, 0.0);

        vec3 localExit = localPoint + tExit * localDirection;
        vec3 worldExit = (u_LocalVolumeMatrix[index] * vec4(localExit, 1.0)).xyz;
        vec3 worldCapture = (u_LocalVolumeMatrix[index] * vec4(u_LocalVolumeCapture[index].xyz, 1.0)).xyz;

        return normalize(worldExit - worldCapture);
    }

    // Local probes use linear-encoded cubemaps, so no decode is needed.
    vec3 getLocalReflectionRadiance(const in int index, const in float roughness, const in vec3 normal, const in vec3 envDir) {
        float specularMIPLevel = getLocalSpecularMIPLevel(roughness, u_LocalMaxMipLevel[index]);

        vec3 coordVec = normalize(mix(envDir, normal, roughness * roughness));

        // Honor the cubemap's own coordinate convention (handedness flip for RTT probes).
        coordVec.x *= float(u_LocalEnvFlip[index]);

        #ifdef TEXTURE_LOD_EXT
            vec4 envMapColor = textureCubeLodEXT(u_LocalEnvMap[index], coordVec, specularMIPLevel);
        #else
            vec4 envMapColor = textureCube(u_LocalEnvMap[index], coordVec, specularMIPLevel);
        #endif

        return envMapColor.rgb * u_LocalEnvSpecular;
    }

    // Blended indirect specular radiance:
    // w0 = max(0, 1 - sum(wi)), D = max(1, sum(wi))
    // result = (w0 * global + sum(wi * local)) / D
    vec3 getBlendedIndirectRadiance(const in float roughness, const in int globalMaxMipLevel, const in vec3 normal, const in vec3 envDir, const in vec3 worldPoint) {
        float weightSum = 0.0;
        vec3 localRadiance = vec3(0.0);

        for (int i = 0; i < LOCAL_REFLECTION_VOLUME_COUNT; i++) {
            if (i >= u_LocalVolumeCount) break;

            float w = localReflectionWeight(i, worldPoint);

            if (w > 0.0) {
                vec3 correctedDir = localReflectionDirection(i, worldPoint, envDir);
                localRadiance += w * getLocalReflectionRadiance(i, roughness, normal, correctedDir);
            }

            weightSum += w;
        }

        float globalWeight = max(0.0, 1.0 - weightSum);
        float denominator = max(1.0, weightSum);

        // The global term is black when no scene/material environment is available.
        vec3 globalRadiance = vec3(0.0);
        #ifdef USE_ENV_MAP
            globalRadiance = getLightProbeIndirectRadiance(roughness, globalMaxMipLevel, normal, envDir);
        #endif

        return (globalWeight * globalRadiance + localRadiance) / denominator;
    }
#endif
