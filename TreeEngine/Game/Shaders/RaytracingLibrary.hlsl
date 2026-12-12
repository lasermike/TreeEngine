//--------------------------------------------------------------------------------------
// RaytracingLibrary.hlsl
//
// Single HLSL file containing a Ray Generation, Miss, Any-Hit and Closest Hit Shader
// Compiled as a single /Tlib_6_3 DXIL shader library.
//
// Advanced Technology Group (ATG)
// Copyright (C) Microsoft Corporation. All rights reserved.
//--------------------------------------------------------------------------------------

#include "Materials.fx"
#include "SharedTypes.hlsli"

#include "LocalRootSignature.hlsl"

RaytracingAccelerationStructure Scene : register(t0);
RWTexture2D<float4> renderOutput : register(u0);

StructuredBuffer<ShaderMaterial> materialBuffer : register(t1);
StructuredBuffer<DxrGeometryInfo> geometryInfoBuffer : register(t2);
ByteAddressBuffer vertexBuffer : register(t3);   // VBWorld (float4 per vertex)
ByteAddressBuffer indexBuffer : register(t4);    // Basic index buffer
ByteAddressBuffer originalVertexBuffer : register(t5); // SimpleVertex (48 bytes per vertex)
ByteAddressBuffer skinnedVertexBuffer : register(t6); // SkinnedVertex (60 bytes per vertex)
StructuredBuffer<InstancedData> instanceDataBuffer : register(t7);
ByteAddressBuffer skinnedIndexBuffer : register(t8); // Skinned index buffer
Texture2D<float4> sceneTextures[64] : register(t0, space1); // MaxSceneTextures in RenderPlatform.h (its own space: t9 up
                                                            // stayed where the 32 it once had ended)
StructuredBuffer<TerrainLayer> terrainLayers : register(t44);   // Terrain material layers; see Shaders/Terrain.hlsli.
TextureCube<float4> skyTexture : register(t41);
TextureCube<float4> environmentDiffuse : register(t42);
TextureCube<float4> environmentSpecular : register(t43);

// Leaves from a texture atlas read their region from the instance slot AtlasRegion names.
float2 AtlasUv(float2 uv, uint atlasRegion)
{
    // Not ?:, which evaluates both sides and would read slot 0xFFFFFFFF.
    if (atlasRegion == 0)
        return uv;
    return ApplyAtlasRect(uv, instanceDataBuffer[atlasRegion - 1].World[0]);
}

SamplerState samLinear : register(s0);
SamplerState samLinearClamp : register(s1);

float4 SampleSpecularTexture(int slot, float2 uv, bool clampTexture)
{
    return clampTexture
        ? sceneTextures[NonUniformResourceIndex(slot)].SampleLevel(samLinearClamp, uv, 0)
        : sceneTextures[NonUniformResourceIndex(slot)].SampleLevel(samLinear, uv, 0);
}

cbuffer Params : register(b0)
{
    uint dispatchWidth;
    uint dispatchHeight;
    uint rayFlags;
    int skyInstanceIndex;
    float4 backgroundColor;
};

struct RayPayload
{
    float4 color;
    uint depth;
    uint isShadow;
};

// SimpleVertex: Position(float3=12), Normal(float3=12), Tex(float2=8), Tangent(float4=16) = 48 bytes
// SkinnedVertex: Position(float3=12), Normal(float3=12), Tex(float2=8), Tangent(float4=16), Weights(float3=12) = 60 bytes
// Normal offset = 12, Tex offset = 24 — same for both layouts
static const uint SIMPLE_VERTEX_STRIDE = 48;
static const uint SKINNED_VERTEX_STRIDE = 60;
static const uint NORMAL_OFFSET = 12;
static const uint TEX_OFFSET = 24;
static const uint TANGENT_OFFSET = 32;

struct SimpleVertexData
{
    float3 position;    // The mesh's own position, for biplanar mapping.
    float3 normal;
    float2 tex;
    float4 tangent;
};

SimpleVertexData LoadSimpleVertex(uint vertexIndex)
{
    uint address = vertexIndex * SIMPLE_VERTEX_STRIDE;
    SimpleVertexData v;
    v.position = asfloat(originalVertexBuffer.Load3(address));
    v.normal = asfloat(uint3(
        originalVertexBuffer.Load(address + NORMAL_OFFSET),
        originalVertexBuffer.Load(address + NORMAL_OFFSET + 4),
        originalVertexBuffer.Load(address + NORMAL_OFFSET + 8)));
    v.tex = asfloat(uint2(
        originalVertexBuffer.Load(address + TEX_OFFSET),
        originalVertexBuffer.Load(address + TEX_OFFSET + 4)));
    v.tangent = asfloat(originalVertexBuffer.Load4(address + TANGENT_OFFSET));
    return v;
}

SimpleVertexData LoadSkinnedVertex(uint vertexIndex)
{
    uint address = vertexIndex * SKINNED_VERTEX_STRIDE;
    SimpleVertexData v;
    v.position = asfloat(skinnedVertexBuffer.Load3(address));
    v.normal = asfloat(uint3(
        skinnedVertexBuffer.Load(address + NORMAL_OFFSET),
        skinnedVertexBuffer.Load(address + NORMAL_OFFSET + 4),
        skinnedVertexBuffer.Load(address + NORMAL_OFFSET + 8)));
    v.tex = asfloat(uint2(
        skinnedVertexBuffer.Load(address + TEX_OFFSET),
        skinnedVertexBuffer.Load(address + TEX_OFFSET + 4)));
    v.tangent = asfloat(skinnedVertexBuffer.Load4(address + TANGENT_OFFSET));
    return v;
}

SimpleVertexData LoadOriginalVertex(uint vertexIndex, uint isSkinned)
{
    if (isSkinned)
        return LoadSkinnedVertex(vertexIndex);
    else
        return LoadSimpleVertex(vertexIndex);
}

uint LoadIndex(uint indexOffset, uint isSkinned)
{
    if (isSkinned)
        return skinnedIndexBuffer.Load(indexOffset * 4);
    else
        return indexBuffer.Load(indexOffset * 4);
}

// World-vertex buffer positions are in the BLAS's object space (layout space for instanced trees, whose TLAS
// instance carries the object transform); this maps one to world space.
float3 ObjectToWorldPosition(float3 position)
{
    return mul(float4(position, 1.0f), ObjectToWorld4x3());
}

float3 LoadVertexPosition(uint vertexIndex)
{
    // VBWorld stores float4 per vertex (16 bytes stride)
    uint address = vertexIndex * 16;
    float4 pos = asfloat(vertexBuffer.Load4(address));
    return pos.xyz;
}

// Ray lengths: camera rays reach the far plane (at least 200 m), and shadow, reflection and transmission rays as far
// (at least 100 m), so a large terrain shades and shadows to the horizon. A camera ray reaches the plane, as raster
// does, so it is longer the further it leans from the view axis (cosine: its direction dotted with the axis).
float PrimaryRayLength(float cosine) { return max(200.0f, renderScale.z / max(cosine, 0.05f)); }
float SecondaryRayLength() { return max(100.0f, renderScale.z); }

// A hit triangle's vertex position (in the BLAS's object space): from the world-vertex buffer, or for pooled geometry
// from the original vertex buffer, where it is already world space.
float3 LoadHitPosition(DxrGeometryInfo geometry, uint index)
{
    if (geometry.vertexBufferOffset == PooledVertices)
        return asfloat(originalVertexBuffer.Load3((geometry.baseVertexLocation + index) * SIMPLE_VERTEX_STRIDE));
    return LoadVertexPosition(geometry.vertexBufferOffset + index);
}

// The hit's index in the per-geometry tables: each TLAS instance's InstanceID is its BLAS's first table entry.
uint GeometryRecord()
{
    return InstanceID() + GeometryIndex();
}

// The hit's geometry, narrowed to its instance. A BLAS geometry holds a draw record's instances, each with
// trianglesPerInstance triangles and vertexCount world vertices; primitiveId is the triangle within the instance.
DxrGeometryInfo HitGeometry(out uint primitiveId)
{
    DxrGeometryInfo geometry = geometryInfoBuffer[GeometryRecord()];
    const uint instance = PrimitiveIndex() / geometry.trianglesPerInstance;
    primitiveId = PrimitiveIndex() - instance * geometry.trianglesPerInstance;
    geometry.instanceIndex += instance;
    geometry.vertexBufferOffset += instance * geometry.vertexCount;
    return geometry;
}

// Estimate a pixel footprint by intersecting neighboring camera rays with the
// hit triangle plane. Secondary transmission uses this camera footprint as an
// approximation; full refracted ray differentials are not propagated yet.
// baryDx/baryDy are the footprint in barycentrics (weights of vertex 1 and 2), for other per-vertex attributes.
void ComputeTextureFootprint(DxrGeometryInfo geometry, uint3 indices,
    float2 uv0, float2 uv1, float2 uv2, out float2 uvDx, out float2 uvDy, out float2 baryDx, out float2 baryDy)
{
    uvDx = uvDy = baryDx = baryDy = 0.0f;
    float3 p0 = ObjectToWorldPosition(LoadHitPosition(geometry, indices.x));
    float3 edge1 = ObjectToWorldPosition(LoadHitPosition(geometry, indices.y)) - p0;
    float3 edge2 = ObjectToWorldPosition(LoadHitPosition(geometry, indices.z)) - p0;
    float3 planeNormal = cross(edge1, edge2);
    float areaSquared = dot(planeNormal, planeNormal);
    if (areaSquared < 1e-16f)
        return;

    float3 hit = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
    float4 projected = mul(mul(float4(hit, 1), View), Projection);
    if (projected.w <= 1e-6f)
        return;
    float2 ndc = projected.xy / projected.w;
    // While upscaling, a display pixel's footprint (renderScale.y is render / display), so textures keep its detail.
    float2 pixelStep = 2.0f * renderScale.y / float2(DispatchRaysDimensions().xy);
    // Neighboring rays through points at the near plane (depth 1: depth is reversed).
    float4 worldX = mul(float4(ndc + float2(pixelStep.x, 0), 1, 1), InverseViewProjection);
    float4 worldY = mul(float4(ndc + float2(0, -pixelStep.y), 1, 1), InverseViewProjection);
    float3 directionX = worldX.xyz / worldX.w - eyePos.xyz;
    float3 directionY = worldY.xyz / worldY.w - eyePos.xyz;
    float denominatorX = dot(planeNormal, directionX);
    float denominatorY = dot(planeNormal, directionY);
    if (abs(denominatorX) < 1e-8f || abs(denominatorY) < 1e-8f)
        return;
    float planeDistance = dot(planeNormal, hit - eyePos.xyz);
    float3 deltaX = eyePos.xyz + directionX * (planeDistance / denominatorX) - hit;
    float3 deltaY = eyePos.xyz + directionY * (planeDistance / denominatorY) - hit;
    float3 dual1 = cross(edge2, planeNormal) / areaSquared;
    float3 dual2 = cross(planeNormal, edge1) / areaSquared;
    baryDx = float2(dot(deltaX, dual1), dot(deltaX, dual2));
    baryDy = float2(dot(deltaY, dual1), dot(deltaY, dual2));
    uvDx = baryDx.x * (uv1 - uv0) + baryDx.y * (uv2 - uv0);
    uvDy = baryDy.x * (uv1 - uv0) + baryDy.y * (uv2 - uv0);
}

float4 SampleFilteredMaterialTexture(int slot, float2 uv, bool clampTexture,
    ShaderMaterial material, uint role, float2 uvDx, float2 uvDy)
{
    float2 dx = float2(dot(material.uvTransformRow0[role].xy, uvDx),
        dot(material.uvTransformRow1[role].xy, uvDx));
    float2 dy = float2(dot(material.uvTransformRow0[role].xy, uvDy),
        dot(material.uvTransformRow1[role].xy, uvDy));
    return clampTexture
        ? sceneTextures[NonUniformResourceIndex(slot)].SampleGrad(samLinearClamp, uv, dx, dy)
        : sceneTextures[NonUniformResourceIndex(slot)].SampleGrad(samLinear, uv, dx, dy);
}

float4 SampleTerrainTexture(int slot, bool clampMap, float2 uv, float2 uvDx, float2 uvDy)
{
    return clampMap ? sceneTextures[NonUniformResourceIndex(slot)].SampleGrad(samLinearClamp, uv, uvDx, uvDy)
        : sceneTextures[NonUniformResourceIndex(slot)].SampleGrad(samLinear, uv, uvDx, uvDy);
}

#include "Terrain.hlsli"

// A material map through the model's UVs, or blended over the biplanar projections when the material has them.
float4 SampleMaterialMap(int slot, bool clampTexture, ShaderMaterial material, uint role, float2 uv,
    float2 uvDx, float2 uvDy, Biplanar biplanar)
{
    if (material.biplanarParams.x <= 0 && UsesAntiTiling(material))
    {
        // The two anti-tiling offsets (Shaders/AntiTiling.hlsli); the ray footprint's gradients are the un-offset ones.
        const float2 roleUv = TransformMaterialUv(material, uv, role);
        const AntiTile tile = AntiTileAt(TransformMaterialUv(material, uv, BaseColorTextureRole));
        if (tile.blend <= 0.001f || tile.blend >= 0.999f)
            return SampleFilteredMaterialTexture(slot, roleUv + (tile.blend < 0.5f ? tile.offsetA : tile.offsetB), clampTexture,
                material, role, uvDx, uvDy);
        return lerp(SampleFilteredMaterialTexture(slot, roleUv + tile.offsetA, clampTexture, material, role, uvDx, uvDy),
            SampleFilteredMaterialTexture(slot, roleUv + tile.offsetB, clampTexture, material, role, uvDx, uvDy), tile.blend);
    }
    if (material.biplanarParams.x <= 0)
        return SampleFilteredMaterialTexture(slot, TransformMaterialUv(material, uv, role), clampTexture, material, role, uvDx, uvDy);
    float4 result = 0;
    [unroll] for (uint i = 0; i < 2; ++i)
        if (biplanar.weight[i] > 0)
            result += biplanar.weight[i] * SampleFilteredMaterialTexture(slot, TransformMaterialUv(material, biplanar.uv[i], role),
                clampTexture, material, role, biplanar.uvDx[i], biplanar.uvDy[i]);
    return result;
}

[shader("anyhit")]
void AnyHitShader(inout RayPayload payload, in BuiltInTriangleIntersectionAttributes attr)
{
    if (globalFlags & 0x10)
        return;     // Cost diagnostic: every hit counts, as if alpha-tested surfaces were solid.
    ShaderMaterial mat = materialBuffer[GeometryRecord()];
    uint primitiveId;
    DxrGeometryInfo geoInfo = HitGeometry(primitiveId);

    if (payload.isShadow != 0 && mat.opticalParams.y > 0.0f)
    {
        IgnoreHit();
        return;
    }
    // Ground cover (road surfaces, a few centimeters over the ground) casts no shadow and occludes nothing: its edges,
    // lifted over a ditch or riding a crease, would otherwise lay dark bands on the ground beside it.
    if ((payload.isShadow == 1 || payload.isShadow == 2) && mat.normalTextures.w > 0)
    {
        IgnoreHit();
        return;
    }

    // Alpha-blended glTF geometry already has mirrored back-facing triangles.
    // Cull their back faces to avoid coplanar hits with opposite normals.
    if ((mat.flags.z == 0 || mat.flags.x > 0) && HitKind() == HIT_KIND_TRIANGLE_BACK_FACE)
    {
        IgnoreHit();
        return;
    }

    // A road surface's ragged edge, as raster cuts it (Shaders/RoadWear.hlsli): the place across from the tangents' w.
    if (mat.opticalParams.w > 0)
    {
        float3 bary = float3(1 - attr.barycentrics.x - attr.barycentrics.y, attr.barycentrics.x, attr.barycentrics.y);
        SimpleVertexData sv[3];
        [unroll] for (uint corner = 0; corner < 3; ++corner)
            sv[corner] = LoadOriginalVertex(geoInfo.baseVertexLocation
                + LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + corner, geoInfo.isSkinned), geoInfo.isSkinned);
        const float across = abs(sv[0].tangent.w * bary.x + sv[1].tangent.w * bary.y + sv[2].tangent.w * bary.z) - 1;
        // The base color as shaded: at the anti-tiling offsets when the surface has them (Shaders/AntiTiling.hlsli).
        // Any-hit has no ray footprint, so it reads the finest level; the stones it keeps are the shaded ones.
        float3 color = mat.Diffuse.rgb;
        if (mat.flags.y > 0 && geoInfo.textureIndex >= 0)
        {
            const float2 uv = TransformMaterialUv(mat, sv[0].tex * bary.x + sv[1].tex * bary.y + sv[2].tex * bary.z,
                BaseColorTextureRole);
            const bool clampTexture = mat.specularColor.w > 0;
            if (UsesAntiTiling(mat) && mat.biplanarParams.x <= 0)
            {
                const AntiTile tile = AntiTileAt(uv);
                color *= lerp(SampleSpecularTexture(geoInfo.textureIndex, uv + tile.offsetA, clampTexture),
                    SampleSpecularTexture(geoInfo.textureIndex, uv + tile.offsetB, clampTexture), tile.blend).rgb;
            }
            else
                color *= SampleSpecularTexture(geoInfo.textureIndex, uv, clampTexture).rgb;
        }
        if (!RoadEdgeKeeps(mat, across, WorldRayOrigin() + WorldRayDirection() * RayTCurrent(), color))
        {
            IgnoreHit();
            return;
        }
    }

    // Alpha clip on the base color's alpha, the factor times the texture's (1 without a texture), as raster does.
    if (mat.flags.z > 0 && mat.Diffuse.a < mat.flags.z)
    {
        IgnoreHit();
        return;
    }
    if (mat.flags.z > 0 && mat.flags.y > 0 && geoInfo.textureIndex >= 0)
    {
        float3 bary = float3(1 - attr.barycentrics.x - attr.barycentrics.y, attr.barycentrics.x, attr.barycentrics.y);

        uint i0 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 0, geoInfo.isSkinned);
        uint i1 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 1, geoInfo.isSkinned);
        uint i2 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 2, geoInfo.isSkinned);

        SimpleVertexData sv0 = LoadOriginalVertex(geoInfo.baseVertexLocation + i0, geoInfo.isSkinned);
        SimpleVertexData sv1 = LoadOriginalVertex(geoInfo.baseVertexLocation + i1, geoInfo.isSkinned);
        SimpleVertexData sv2 = LoadOriginalVertex(geoInfo.baseVertexLocation + i2, geoInfo.isSkinned);

        float2 texCoord = AtlasUv(sv0.tex * bary.x + sv1.tex * bary.y + sv2.tex * bary.z,
            instanceDataBuffer[geoInfo.instanceIndex].AtlasRegion);

        float4 textureColor = SampleSpecularTexture(geoInfo.textureIndex, TransformMaterialUv(mat, texCoord, BaseColorTextureRole), mat.specularColor.w > 0);

        if (mat.Diffuse.a * textureColor.a < mat.flags.z)
        {
            IgnoreHit();
            return;
        }
    }
}

// Local diffuse visibility with distance falloff and stable cosine-weighted probes.
float ComputeContactVisibility(float3 hit, float3 surfaceNormal, float3 geometricNormal)
{
    // Settings::m_contactProbes and the rest (sunShadowParams.zw, sceneTime.z): the probe count, fewer beyond a distance,
    // optionally rotated per pixel and frame, and optionally treating every surface as opaque.
    uint sampleCount = sunShadowParams.z > 0 ? (uint)sunShadowParams.z : 16u;
    if (sceneTime.z > 0)
    {
        const float distance = length(hit - eyePos.xyz);
        if (distance > sceneTime.z)
            sampleCount = max(2u, (uint)round(sampleCount * sceneTime.z / distance));
    }
    const uint probeFlags = (uint)sunShadowParams.w;
    float angleOffset = 0, radiusOffset = 0.5f;
    if (probeFlags & 1)
    {
        const uint3 h = HashPcg3d(uint3(DispatchRaysIndex().xy, (uint)sceneTime.y));
        angleOffset = (h.x >> 8) * (6.28318531f / 16777216.0f);
        radiusOffset = (h.y >> 8) * (1.0f / 16777216.0f);
    }
    const uint probeRayFlags = (probeFlags & 2) ? RAY_FLAG_FORCE_OPAQUE : RAY_FLAG_NONE;
    float3 tangent = normalize(cross(abs(surfaceNormal.y) < 0.99f
        ? float3(0, 1, 0) : float3(1, 0, 0), surfaceNormal));
    float3 bitangent = cross(surfaceNormal, tangent);
    float visibility = 0;
    float bias = min(0.002f, ambientOcclusionRadius * 0.01f);
    for (uint i = 0; i < sampleCount; ++i)
    {
        float diskRadiusSquared = (i + radiusOffset) / sampleCount;
        float angle = i * 2.39996323f + angleOffset;
        float2 disk = sqrt(diskRadiusSquared) * float2(cos(angle), sin(angle));
        float3 direction = disk.x * tangent + disk.y * bitangent
            + sqrt(1.0f - diskRadiusSquared) * surfaceNormal;
        // Interpolated normals can point below the actual triangle plane.
        if (dot(direction, geometricNormal) <= 0)
        {
            visibility += 1;
            continue;
        }
        RayDesc ray;
        ray.Origin = hit + geometricNormal * bias;
        ray.Direction = direction;
        ray.TMin = bias;
        ray.TMax = ambientOcclusionRadius;
        RayPayload probe = { float4(1, 1, 1, 1), 0, 2 };
        // The closest hit records the distance: opacity micromaps can accept leaf hits without running any-hit.
        TraceRay(Scene, probeRayFlags, RayFadeMask(DispatchRaysIndex().xy), 0, 0, 0, ray, probe);
        visibility += smoothstep(0.0f, 1.0f, probe.color.x);
    }
    return lerp(1.0f, visibility / sampleCount, ambientOcclusionStrength);
}

[shader("closesthit")]
void ClosestHitShader(inout RayPayload payload, in BuiltInTriangleIntersectionAttributes attr)
{
    if (payload.isShadow == 2)
    {
        // Ambient-occlusion probe: only the distance to the nearest occluder matters. Ground cover (road surfaces)
        // occludes nothing, as in the any-hit shader; probes may be forced opaque and skip any-hit, so it's checked
        // here too (an occluder behind a road surface, close to the ground, is missed).
        payload.color.x = materialBuffer[GeometryRecord()].normalTextures.w > 0 ? 1.0f : RayTCurrent() / ambientOcclusionRadius;
        return;
    }

    // Barycentric weights
    float3 bary = float3(1 - attr.barycentrics.x - attr.barycentrics.y, attr.barycentrics.x, attr.barycentrics.y);

    // Look up per-geometry material and geometry info
    ShaderMaterial mat = materialBuffer[GeometryRecord()];
    uint primitiveId;
    DxrGeometryInfo geoInfo = HitGeometry(primitiveId);

    // Load triangle indices from the correct index buffer
    uint i0 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 0, geoInfo.isSkinned);
    uint i1 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 1, geoInfo.isSkinned);
    uint i2 = LoadIndex(geoInfo.indexBufferOffset + primitiveId * 3 + 2, geoInfo.isSkinned);

    // Load normals and UVs from original vertex buffer, interpolate with barycentrics
    SimpleVertexData sv0 = LoadOriginalVertex(geoInfo.baseVertexLocation + i0, geoInfo.isSkinned);
    SimpleVertexData sv1 = LoadOriginalVertex(geoInfo.baseVertexLocation + i1, geoInfo.isSkinned);
    SimpleVertexData sv2 = LoadOriginalVertex(geoInfo.baseVertexLocation + i2, geoInfo.isSkinned);
    float3 normal = normalize(sv0.normal * bary.x + sv1.normal * bary.y + sv2.normal * bary.z);
    float4 tangentData = sv0.tangent * bary.x + sv1.tangent * bary.y + sv2.tangent * bary.z;
    if (HitKind() == HIT_KIND_TRIANGLE_BACK_FACE)
    {
        // Two-sided alpha-masked surfaces (leaf sprites keep only their front quad): shade the side the ray sees.
        // Texture axes keep their world directions, so the binormal sign flips with the normal.
        normal = -normal;
        tangentData.w = -tangentData.w;
    }
    float3 tangent = normalize(tangentData.xyz);

    const uint atlasRegion = instanceDataBuffer[geoInfo.instanceIndex].AtlasRegion;
    sv0.tex = AtlasUv(sv0.tex, atlasRegion);
    sv1.tex = AtlasUv(sv1.tex, atlasRegion);
    sv2.tex = AtlasUv(sv2.tex, atlasRegion);
    float2 texCoord = sv0.tex * bary.x + sv1.tex * bary.y + sv2.tex * bary.z;
    float2 uvDx, uvDy, baryDx, baryDy;
    ComputeTextureFootprint(geoInfo, uint3(i0, i1, i2),
        sv0.tex, sv1.tex, sv2.tex, uvDx, uvDy, baryDx, baryDy);
    const float3 normalL = normal;

    Biplanar biplanar = (Biplanar)0;
    if (mat.biplanarParams.x > 0)
    {
        // The same object-space projections as raster, with the footprint carried to object space by barycentrics.
        const float3 positionL = sv0.position * bary.x + sv1.position * bary.y + sv2.position * bary.z;
        const float3 edge1 = sv1.position - sv0.position;
        const float3 edge2 = sv2.position - sv0.position;
        biplanar = BiplanarSetup(mat, positionL, baryDx.x * edge1 + baryDx.y * edge2, baryDy.x * edge1 + baryDy.y * edge2,
            normalL, texCoord, uvDx, uvDy);
    }

    // Transform the mesh normal to world space: the instance's (branch's) matrix, then the TLAS instance's object
    // transform (an instanced tree's placement; identity otherwise).
    const float3x3 worldMatrix = mul((float3x3)instanceDataBuffer[geoInfo.instanceIndex].World, (float3x3)ObjectToWorld4x3());
    normal = normalize(mul(normal, worldMatrix));
    tangent = normalize(mul(tangent, worldMatrix));
    tangent = normalize(tangent - normal * dot(normal, tangent));
    float3 surfaceNormal = normal; // Keep texture normals out of the AO hemisphere.


    if (mat.normalTextures.x >= 0 && mat.biplanarParams.x > 0)
    {
        // Each projection's normal in its own frame, blended in world space; see Tree.hlsl ShadeSurface.
        const float3 upW = normalize(mul(float3(0, 1, 0), worldMatrix));
        float3 blended = 0;
        [unroll] for (uint i = 0; i < 2; ++i)
        {
            if (biplanar.weight[i] <= 0)
                continue;
            float3 tangentNormal = SampleFilteredMaterialTexture((int)mat.normalTextures.x,
                TransformMaterialUv(mat, biplanar.uv[i], NormalTextureRole), mat.normalTextures.z > 0, mat, NormalTextureRole,
                biplanar.uvDx[i], biplanar.uvDy[i]).xyz * 2.0f - 1.0f;
            tangentNormal.xy *= mat.normalTextures.y;
            float3 projectionTangent, projectionBinormal;
            if (biplanar.axis[i] == 1)
            {
                projectionTangent = tangent;
                projectionBinormal = normalize(cross(normal, tangent)) * (tangentData.w < 0 ? -1.0f : 1.0f);
                TransformNormalBasis(mat, projectionTangent, projectionBinormal);
            }
            else
                BiplanarSideFrame(mat, biplanar.axis[i], normalL, surfaceNormal, upW, projectionTangent, projectionBinormal);
            blended += biplanar.weight[i] * normalize(tangentNormal.x * projectionTangent
                + tangentNormal.y * projectionBinormal + tangentNormal.z * surfaceNormal);
        }
        normal = normalize(blended);
    }
    else if (mat.normalTextures.x >= 0)
    {
        float2 normalUv = TransformMaterialUv(mat, texCoord, NormalTextureRole);
        float2 normalUv1 = normalUv + mat.normalMotion.xy * sceneTime.x;
        float4 normalSample;
        if (UsesAntiTiling(mat))
            normalSample = SampleMaterialMap((int)mat.normalTextures.x, mat.normalTextures.z > 0, mat, NormalTextureRole, texCoord, uvDx, uvDy, biplanar);
        else
            normalSample = SampleFilteredMaterialTexture((int)mat.normalTextures.x, normalUv1, mat.normalTextures.z > 0, mat, NormalTextureRole, uvDx, uvDy);
        float3 tangentNormal = normalSample.xyz * 2.0f - 1.0f;
        if (any(mat.normalMotion != 0))
        {
            float2 normalUv2 = normalUv + mat.normalMotion.zw * sceneTime.x;
            float3 secondNormal = SampleFilteredMaterialTexture((int)mat.normalTextures.x, normalUv2, mat.normalTextures.z > 0, mat, NormalTextureRole, uvDx, uvDy).xyz * 2.0f - 1.0f;
            tangentNormal = normalize(tangentNormal + secondNormal);
        }
        tangentNormal.xy *= mat.normalTextures.y;
        float3 binormal = normalize(cross(normal, tangent)) * (tangentData.w < 0 ? -1.0f : 1.0f);
        TransformNormalBasis(mat, tangent, binormal);
        normal = normalize(tangentNormal.x * tangent + tangentNormal.y * binormal + tangentNormal.z * normal);
    }

    // Compute view direction for lighting
    float3 toEye = normalize(-WorldRayDirection());

    // Sample texture if material uses one
    float4 textureColor = float4(1.0f, 1.0f, 1.0f, 1.0f);
    if (mat.flags.y > 0 && geoInfo.textureIndex >= 0)
    {
        textureColor = SampleMaterialMap(geoInfo.textureIndex, mat.specularColor.w > 0, mat, BaseColorTextureRole, texCoord, uvDx, uvDy, biplanar);
    }
    if (mat.tintTextures.x >= 0)
        textureColor.rgb *= 2 * SampleFilteredMaterialTexture(int(mat.tintTextures.x), TransformMaterialUv(mat, texCoord, TintTextureRole),
            mat.tintTextures.y > 0, mat, TintTextureRole, uvDx, uvDy).rgb;

    float skirtLift = 0;
    if (IsTerrainMaterial(mat))
    {
        // Its layers, with the ray footprint carried to world space by barycentrics (terrain vertices are world space).
        // A skirt seen through a crack is covered, and below lit, as its edge is (see TerrainMaterialHeight).
        const float3 positionW = sv0.position * bary.x + sv1.position * bary.y + sv2.position * bary.z;
        skirtLift = TerrainMaterialHeight(positionW, tangentData.w) - positionW.y;
        const float3 edge1 = sv1.position - sv0.position;
        const float3 edge2 = sv2.position - sv0.position;
        const float3 binormal = normalize(cross(surfaceNormal, tangent)) * (tangentData.w < 0 ? -1.0f : 1.0f);
        mat = TerrainSurface(mat, positionW, TerrainMaterialHeight(positionW, tangentData.w),
            baryDx.x * edge1 + baryDx.y * edge2, baryDy.x * edge1 + baryDy.y * edge2,
            surfaceNormal, tangent, binormal, texCoord, uvDx, uvDy, normal);
        textureColor = float4(1, 1, 1, 1);
    }

    if (mat.flags.w > 0)
    {
        payload.color = mat.Diffuse * textureColor;
        payload.color.rgb = ToSceneColor(payload.color.rgb);
        payload.color.a = 1.0f;
        return;
    }

    // Cast shadow ray toward the light
    float3 hitPos = WorldRayOrigin() + WorldRayDirection() * RayTCurrent();
    hitPos.y += skirtLift;
    float3 lightDir = normalize(-light.Direction);
    float shadowFactor = (globalFlags & 0x2) ? 1.0f : 0.0f;

    RayDesc shadowRay;
    shadowRay.Origin = hitPos + normal * 0.001f;  // Offset to avoid self-intersection
    shadowRay.Direction = lightDir;
    shadowRay.TMin = 0.001;
    shadowRay.TMax = SecondaryRayLength();

    // Shadow ray payload: initialized to 0 (in shadow).
    // If the ray misses all geometry, ShadowMissShader sets it to 1 (lit).
    // RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH + RAY_FLAG_SKIP_CLOSEST_HIT_SHADER
    // makes the shadow ray stop at the first blocker and skip ClosestHit.
    uint sampleCount = (payload.depth == 0 && sunShadowParams.x > 0) ? clamp((uint)sunShadowParams.y, 1u, 32u) : 1u;
    float3 reference = abs(lightDir.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0);
    float3 sunTangent = normalize(cross(reference, lightDir));
    float3 sunBitangent = cross(lightDir, sunTangent);
    for (uint i = 0; i < sampleCount && !(globalFlags & 0x2); ++i)
    {
        if (sampleCount > 1)
        {
            // Uniform disk samples across the apparent sun; fixed positions are stable over time.
            float r = sqrt((i + 0.5f) / sampleCount) * sunShadowParams.x;
            float phi = i * 2.39996323f;
            shadowRay.Direction = normalize(lightDir + r * (cos(phi) * sunTangent + sin(phi) * sunBitangent));
        }
        RayPayload shadowPayload = { float4(0, 0, 0, 0), payload.depth + 1, 1 };
        TraceRay(Scene,
            RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER,
            RayFadeMask(DispatchRaysIndex().xy), 0, 0, 0, shadowRay, shadowPayload);
        shadowFactor += shadowPayload.color.x;
    }
    if (!(globalFlags & 0x2)) shadowFactor /= sampleCount;

    if (mat.specularTextures.x >= 0)
        mat.specularParams.w *= SampleMaterialMap((int)mat.specularTextures.x, mat.specularTextures.z > 0, mat, SpecularStrengthTextureRole, texCoord, uvDx, uvDy, biplanar).a;
    if (mat.specularTextures.y >= 0)
        mat.specularColor.rgb *= SampleMaterialMap((int)mat.specularTextures.y, mat.specularTextures.w > 0, mat, SpecularColorTextureRole, texCoord, uvDx, uvDy, biplanar).rgb;
    if (mat.metallicRoughnessTextures.x >= 0)
    {
        float4 mr = SampleMaterialMap((int)mat.metallicRoughnessTextures.x, mat.metallicRoughnessTextures.y > 0, mat, MetallicRoughnessTextureRole, texCoord, uvDx, uvDy, biplanar);
        mat.specularParams.y *= mr.b;
        mat.specularParams.z *= mr.g;
    }
    if (UsesAntiTiling(mat))
    {
        // An anti-tiled surface's color drift (the terrain applied its own in TerrainSurface, and cleared the mark).
        const float4 drift = AntiTileDrift(mat, WorldRayOrigin() + WorldRayDirection() * RayTCurrent());
        textureColor.rgb *= drift.rgb;
        mat.specularParams.z *= drift.a;
    }
    if (mat.metallicRoughnessTextures.z > 0)
    {
        // A road surface's wear across its width: the tangent's w is 1 + the place across (its sign is handedness).
        const float4 wear = RoadWear(mat, abs(tangentData.w) - 1, WorldRayOrigin() + WorldRayDirection() * RayTCurrent());
        textureColor.rgb *= wear.rgb;
        mat.specularParams.z *= wear.a;
    }
    if (HasRoadLitter(mat))
    {
        // Needle litter over a road surface (Shaders/RoadWear.hlsli), the ray footprint carried to world space by
        // barycentrics as for the terrain (road surfaces are world space).
        const float3 edge1 = sv1.position - sv0.position;
        const float3 edge2 = sv2.position - sv0.position;
        ApplyRoadLitter(mat, abs(tangentData.w) - 1, WorldRayOrigin() + WorldRayDirection() * RayTCurrent(),
            baryDx.x * edge1 + baryDx.y * edge2, baryDy.x * edge1 + baryDy.y * edge2, surfaceNormal, textureColor,
            mat.specularParams.z, normal);
    }
    float4 A, D, S;
    ComputeDirectionalLight(mat, textureColor, light, normal, toEye, A, D, S);
    uint cubeWidth, cubeHeight, mipCount;
    environmentSpecular.GetDimensions(0, cubeWidth, cubeHeight, mipCount);
    float roughness = saturate(mat.specularParams.z);
    float3 reflected = reflect(-toEye, normal);
    float3 irradiance = environmentDiffuse.SampleLevel(samLinearClamp, RotateEnvironmentDirection(normal), 0).rgb * sceneTime.w;
    float3 prefiltered = environmentSpecular.SampleLevel(samLinearClamp, RotateEnvironmentDirection(reflected),
        roughness * (mipCount - 1)).rgb * sceneTime.w;
    float3 ibl = ComputeGltfEnvironmentLight(mat, textureColor, normal, toEye,
        irradiance, prefiltered);
    float contactVisibility = 1;
    // Not on reflection samples (payload 3): each reflecting pixel averages up to 32 of them, so 16 contact probes at each
    // hit were most of the ray time in scenes with water, for no visible difference in the blurred reflection.
    if (ambientOcclusionRadius > 0 && ambientOcclusionStrength > 0 && mat.opticalParams.y == 0 && payload.isShadow != 3)
    {
        float3 p0 = ObjectToWorldPosition(LoadHitPosition(geoInfo, i0));
        float3 p1 = ObjectToWorldPosition(LoadHitPosition(geoInfo, i1));
        float3 p2 = ObjectToWorldPosition(LoadHitPosition(geoInfo, i2));
        float3 geometricNormal = normalize(cross(p1 - p0, p2 - p0));
        if (dot(geometricNormal, surfaceNormal) < 0)
            geometricNormal = -geometricNormal;
        contactVisibility = ComputeContactVisibility(hitPos, surfaceNormal, geometricNormal);
    }
    // Block ambient diffuse lighting while preserving the sun and reflections.
    float3 diffuseIbl = ComputeGltfEnvironmentLight(mat, textureColor, normal, toEye, irradiance, 0);
    float3 surfaceColor = (A + shadowFactor * (D + S)).rgb + ibl
        - (1.0f - contactVisibility) * (A.rgb + diffuseIbl);
    if (mat.opticalParams.y > 0.0f && payload.depth == 0)
    {
        // Trace once through the thin surface to reveal opaque scene geometry.
        // The exit interface and multiple transmissive layers remain approximated.
        float3 incident = normalize(WorldRayDirection());
        bool entering = dot(incident, normal) < 0.0f;
        float3 faceNormal = entering ? normal : -normal;
        float ior = max(mat.opticalParams.x, 1.0f);
        float3 direction = refract(incident, faceNormal, entering ? 1.0f / ior : ior);
        if (dot(direction, direction) < 1e-8f)
            direction = reflect(incident, faceNormal);
        RayDesc transmittedRay;
        transmittedRay.Origin = hitPos + direction * 0.001f;
        transmittedRay.Direction = direction;
        transmittedRay.TMin = 0.001f;
        transmittedRay.TMax = SecondaryRayLength();
        RayPayload transmitted = { float4(0, 0, 0, 1), payload.depth + 1, 0 };
        TraceRay(Scene, rayFlags, RayFadeMask(DispatchRaysIndex().xy), 0, 0, 1, transmittedRay, transmitted);
        float3 specularIbl = ComputeGltfEnvironmentLight(mat, textureColor, normal, toEye,
            float3(0, 0, 0), prefiltered);
        float3 reflection = ToSceneColor((shadowFactor * S).rgb + specularIbl);
        float f0 = ComputeDielectricF0(mat.opticalParams.x);
        float fresnel = f0 + (1.0f - f0) * pow(1.0f - saturate(dot(normal, toEye)), 5.0f);
        if (reflectionRayCount > 0)
        {
            // Deterministic GGX half-vector samples: skip transmissive surfaces
            // on reflected rays to avoid hitting the water interface again.
            RayDesc reflectedRay;
            reflectedRay.Origin = hitPos + faceNormal * 0.002f;
            reflectedRay.TMin = 0.001f;
            reflectedRay.TMax = SecondaryRayLength();
            float3 axis = abs(faceNormal.y) < 0.99f ? float3(0, 1, 0) : float3(1, 0, 0);
            float3 tangentR = normalize(cross(axis, faceNormal));
            float3 bitangentR = cross(faceNormal, tangentR);
            float3 sumR = 0;
            float countR = 0;
            float alphaR = max(roughness * roughness, 0.0001f);
            uint samples = min(reflectionRayCount, 32u);
            // Settings::m_reflectionAdaptive: a smooth surface's lobe is narrow, so its samples nearly coincide; the count
            // scales with roughness up to the full count at 0.5.
            if (globalFlags & 0x40)
                samples = clamp((uint)ceil(samples * saturate(roughness / 0.5f)), 1u, samples);
            // Settings::m_reflectionRotate: a per-pixel, per-frame offset for TAA to accumulate.
            float uOffset = 0.5f, phiOffset = 0;
            if (globalFlags & 0x20)
            {
                const uint3 h = HashPcg3d(uint3(DispatchRaysIndex().xy, (uint)sceneTime.y + 7919u));
                uOffset = (h.x >> 8) * (1.0f / 16777216.0f);
                phiOffset = (h.y >> 8) * (6.28318531f / 16777216.0f);
            }
            for (uint i = 0; i < samples; ++i)
            {
                float u = (i + uOffset) / samples;
                float phi = i * 2.39996323f + phiOffset;
                float cosTheta = rsqrt(1.0f + alphaR * alphaR * u / (1.0f - u));
                float sinTheta = sqrt(max(0.0f, 1.0f - cosTheta * cosTheta));
                float3 h = normalize(faceNormal * cosTheta + sinTheta *
                    (cos(phi) * tangentR + sin(phi) * bitangentR));
                reflectedRay.Direction = reflect(incident, h);
                if (dot(reflectedRay.Direction, faceNormal) <= 0) continue;
                RayPayload sampleR = { float4(0, 0, 0, 1), payload.depth + 1, 3 };
                TraceRay(Scene, rayFlags, RayFadeMask(DispatchRaysIndex().xy), 0, 0, 1, reflectedRay, sampleR);
                sumR += sampleR.color.rgb;
                countR += 1;
            }
            float3 environmentReflection = ToSceneColor(prefiltered);
            float3 tracedColor = countR > 0 ? sumR / countR : environmentReflection;
            float3 reflectedColor = lerp(tracedColor, environmentReflection, roughness * roughness);
            reflection = ToSceneColor((shadowFactor * S).rgb) + reflectedColor * fresnel;
        }
        float3 throughColor = transmitted.color.rgb * mat.Diffuse.rgb * textureColor.rgb * (1.0f - fresnel);
        payload.color = float4(lerp(ToSceneColor(surfaceColor), reflection + throughColor,
            saturate(mat.opticalParams.y)), 1);
    }
    else
        payload.color = float4(ToSceneColor(surfaceColor), 1);
}

[shader("miss")]
void ShadowMissShader(inout RayPayload payload)
{
    // Shadow ray missed all geometry — surface is lit
    payload.color = float4(1, 1, 1, 1);
}

[shader("miss")]
void MissShader(inout RayPayload payload)
{
    payload.color = float4(DisplayToScene(backgroundColor.rgb), backgroundColor.a);
    if (skyInstanceIndex >= 0)
    {
        float3x3 skyWorld =
            (float3x3)instanceDataBuffer[skyInstanceIndex].World;
        float3 a = skyWorld[0];
        float3 b = skyWorld[1];
        float3 c = skyWorld[2];
        float determinant = dot(a, cross(b, c));

        if (abs(determinant) > 1e-8)
        {
            // Undo the skybox's rotation and scale.
            // SkyBoxVS samples the negative local position.
            float3 direction = WorldRayDirection();
            float3 localDirection = float3(
                dot(direction, cross(b, c)),
                dot(direction, cross(c, a)),
                dot(direction, cross(a, b))) / determinant;

            float3 sky = skyTexture.SampleLevel(samLinear, -localDirection, 0).rgb;
            // HDR skies can hold infinities or NaNs where the sun overflowed half floats (kiara_3_morning does);
            // treat them as the brightest half-float value instead of letting them turn reflections black.
            sky = select(or(isnan(sky), isinf(sky)), 65504.0f, sky);
            payload.color = float4(DisplayToScene(sky), 1);
        }
    }
}

[shader("raygeneration")]
void RayGenerationShader()
{
    float2 xy = DispatchRaysIndex().xy + 0.5f; // center in the middle of the pixel.
    float2 screenPos = xy / DispatchRaysDimensions().xy * 2.0 - 1.0;

    // Invert Y for DirectX-style coordinates.
    screenPos.y = -screenPos.y;

    // Unproject the pixel coordinate into a ray.
    // A point on the pixel's ray at the near plane: depth 1, as depth is reversed. (Unprojecting the far plane, depth 0,
    // loses precision when far is thousands of times near.)
    float4 world = mul(float4(screenPos, 1, 1), InverseViewProjection);

    world.xyz /= world.w;
    
    float3 origin = eyePos.xyz;
    float3 direction = normalize(world.xyz - origin); 

    // Trace the ray.
    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    // The view axis: from the eye through the screen's center.
    const float4 center = mul(float4(0, 0, 1, 1), InverseViewProjection);
    const float3 axis = normalize(center.xyz / center.w - origin);
    ray.TMin = 0.001;
    ray.TMax = PrimaryRayLength(dot(direction, axis));
    RayPayload payload = { float4(0, 0, 0, 1), 0, 0 };

    uint missShaderIndex = 1;
    TraceRay(Scene, rayFlags, RayFadeMask(DispatchRaysIndex().xy), 0, 0, missShaderIndex, ray, payload);

    // Write final color from payload to output
    renderOutput[DispatchRaysIndex().xy] = payload.color;
}
