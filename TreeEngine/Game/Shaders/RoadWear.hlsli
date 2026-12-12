//--------------------------------------------------------------------------------------
// RoadWear.hlsli: wear across a road's width (a terrain's "roadWear"; see SceneDefinition.h TerrainDefinition),
// shared by raster (Tree.hlsl) and ray tracing (RaytracingLibrary.hlsl) through Terrain.hlsli.
//
// The road mesh carries each vertex's place across the road in its tangent's w: 1 at one edge to 2 at the other
// (RoadMesh.cpp; only the sign of w means anything else). From it, by the surface's wear profile:
//   1 loose (gravel, patchy gravel, pad gravel): two wheel ruts, darker and smoother where stones are pressed in;
//     a mossy strip down the middle; dirt and fines at the edges.
//   2 hard (paved, chip seal): four polished wheel paths, darker and smoother; lighter fines along the edges.
//   3 dirt: bare, lighter ruts; weeds down the middle and along the edges.
// Every band wanders with noise along the road and is broken up by finer noise, so none is a ruled line. The
// material carries the profile in metallicRoughnessTextures.z and the strength (0 to 1) in .w (Materials.h).
//
// The constants below shape the effect. Places and widths are fractions of the road's width (0 one edge, 1 the
// other); a band is full within half its width of its centre and gone at its width. Colors multiply the base color;
// roughness factors multiply the roughness. The terrain's roadWear scales them all toward no change. Edit and
// rebuild (the shaders compile with RenderPlatform12).
//--------------------------------------------------------------------------------------

#ifndef ROAD_WEAR_HLSLI
#define ROAD_WEAR_HLSLI

#include "AntiTiling.hlsli"

// Noise, for all profiles.
static const float RoadWearWander = 0.06f;          // How far the bands wander across the road (fraction of width).
static const float RoadWearWanderScale = 0.35f;     // Its noise per meter: lower wanders over longer stretches.
static const float RoadWearGrainScale = 3.1f;       // The breakup noise per meter: higher is finer speckle.
static const float RoadWearEdgeWidth = 0.08f;       // Each edge band, from the edge inward.

// 1: loose surfaces (gravel, patchy gravel, pad gravel).
static const float2 LooseRuts = float2(0.3f, 0.7f); // The two wheel ruts' centres,
static const float LooseRutWidth = 0.08f;           // and their width.
static const float LooseRutBreakup = 0.4f;          // How much the grain thins the ruts (0 solid, 1 broken).
static const float LooseRutDarken = 0.8f;           // Color in the ruts (stones pressed into darker fines).
static const float LooseRutRoughness = 0.85f;       // Roughness in the ruts (packed smoother).
static const float LooseCentreWidth = 0.07f;        // The centre strip's width (at 0.5),
static const float2 LooseCentreGrain = float2(0.3f, 0.7f);  // the grain range over which it fills in (patchy moss),
static const float LooseCentreAmount = 0.8f;        // how strongly,
static const float3 LooseCentreColor = float3(0.75f, 0.95f, 0.6f); // and its tint (moss).
static const float LooseEdgeAmount = 0.7f;          // The edges' strength,
static const float3 LooseEdgeColor = float3(0.85f, 0.75f, 0.65f);  // and tint (dirt and fines).

// 2: hard surfaces (paved, chip seal).
static const float4 HardPaths = float4(0.17f, 0.36f, 0.64f, 0.83f);  // Four wheel paths' centres (two lanes),
static const float HardPathWidth = 0.06f;           // their width,
static const float HardPathBreakup = 0.3f;          // how much the grain breaks them up,
static const float HardPathDarken = 0.88f;          // their color (polished darker),
static const float HardPathRoughness = 0.85f;       // and roughness (polished smoother).
static const float HardEdgeAmount = 0.6f;           // The edges' strength (times the grain),
static const float3 HardEdgeColor = float3(1.25f, 1.2f, 1.12f);    // and tint (lighter fines and grit).

// 3: dirt.
static const float2 DirtRuts = float2(0.3f, 0.7f);  // The two ruts' centres,
static const float DirtRutWidth = 0.09f;            // their width,
static const float3 DirtRutColor = float3(1.1f, 1.05f, 1.0f);      // and tint (bare, lighter).
static const float DirtWeedWidth = 0.1f;            // The weedy centre's width (at 0.5),
static const float2 DirtWeedGrain = float2(0.35f, 0.75f);   // the grain range over which weeds fill in,
static const float3 DirtWeedColor = float3(0.6f, 0.95f, 0.45f);    // and their tint.
static const float DirtEdgeAmount = 0.5f;           // The edges' strength (times the grain),
static const float3 DirtEdgeColor = float3(0.75f, 0.95f, 0.6f);    // and tint (grassy).

// Ragged edges (a terrain's "roadEdges"): within the edge band (the material's opticalParams.w, a fraction of the
// width from each edge) the surface is cut away, more of it nearer the edge, so the ground shows through between
// clumps of surface. What stays is chosen by clumpy noise and the texture's brightness (standing in for height: the
// lighter stones stand proud of darker fines), so stones reach out over the ground rather than fading.
static const float RoadEdgeClumpScale = 2.3f;       // The clumps' noise per meter: higher is smaller clumps.
static const float RoadEdgeFineScale = 9.0f;        // A finer noise per meter that frays the clumps.
static const float RoadEdgeFineWeight = 0.3f;       // How much it frays them.
static const float RoadEdgeTextureWeight = 0.6f;    // How much the texture's brightness decides what stays.
static const float RoadEdgeTextureGain = 3.0f;      // Brightness to height: higher makes more of a dark surface stay.

// 1 within half of width of center, fading to 0 at width.
float RoadBand(float across, float center, float width)
{
    return 1 - smoothstep(width * 0.5f, width, abs(across - center));
}

// Whether a road surface's pixel stays, at a point `across` it (0 to 1), with its base color (the texture's).
bool RoadEdgeKeeps(ShaderMaterial material, float across, float3 positionW, float3 baseColor)
{
    const float width = material.opticalParams.w;
    if (width <= 0)
        return true;
    const float a = saturate(across);
    const float inward = min(a, 1 - a) / width;     // 0 at the edge, 1 where the band ends.
    if (inward >= 1)
        return true;
    const float clumps = lerp(AntiTileNoise(positionW.xz * RoadEdgeClumpScale),
        AntiTileNoise(positionW.xz * RoadEdgeFineScale + 7.3f), RoadEdgeFineWeight);
    const float height = saturate(dot(baseColor, float3(0.3f, 0.59f, 0.11f)) * RoadEdgeTextureGain);
    return lerp(clumps, height, RoadEdgeTextureWeight) > 1 - inward;
}

// Decals (a terrain's "roadDecals", 0 to 1): potholes, patches, cracks, oil stains and puddles scattered over the
// road surfaces by a grid of cells in world x/z, each cell holding at most one, by chance (the density). Each is a
// shape (a noisy disc, or a turned, rough-edged square for a patch) of color and roughness, kept off the road's
// edges. The surface's profile picks the kinds: hard roads get all of them, loose and dirt roads potholes and
// puddles. The material carries the density in normalTextures.w, as 1 + density (any value above 0 marks ground
// cover; see Materials.h).
static const float RoadDecalCell = 5.0f;            // Meters per cell; each holds at most one decal.
static const float RoadDecalChance = 0.8f;          // A cell's chance of a decal at density 1.
static const float RoadDecalEdgeKeep = 0.15f;       // Decals fade out this fraction of the width from each edge.
// Kinds' sizes (radius, or half side for a patch), meters: smallest and largest.
static const float2 PotholeSize = float2(0.2f, 0.45f);
static const float2 PuddleSize = float2(0.4f, 0.9f);
static const float2 PatchSize = float2(0.5f, 1.2f);
static const float2 CrackSize = float2(1.0f, 2.0f);
static const float2 OilSize = float2(0.25f, 0.55f);
// Their looks: color multipliers and roughness factors.
static const float PotholeDarken = 0.5f, PotholeRoughness = 0.85f;
static const float PuddleDarken = 0.45f, PuddleRoughness = 0.45f;   // Wet: darker and smoother, not a mirror of the sky.
static const float PatchDarken = 0.75f, PatchRoughness = 0.95f;     // Newer asphalt: darker, a little smoother.
static const float CrackDarken = 0.45f, CrackWidth = 0.035f;        // Width: of the crack noise's band.
static const float OilDarken = 0.6f, OilRoughness = 0.6f;
// The kinds' shares on hard roads (pothole, puddle, patch, crack; oil the rest), loose roads (pothole; puddle the
// rest) and dirt (pothole; puddle the rest).
static const float4 HardKinds = float4(0.12f, 0.1f, 0.3f, 0.35f);
static const float LooseKinds = 0.45f, DirtKinds = 0.3f;

float RoadDecalSize(float2 range, float h)
{
    return lerp(range.x, range.y, h);
}

// The decals at a point `across` the road: rgb multiplies the base color, a the roughness.
float4 RoadDecals(float profile, float density, float across, float3 positionW)
{
    const float2 p = positionW.xz / RoadDecalCell;
    const float2 cell = floor(p);
    const float keep = smoothstep(RoadDecalEdgeKeep * 0.3f, RoadDecalEdgeKeep, min(saturate(across), 1 - saturate(across)));
    float3 color = 1;
    float roughness = 1;
    [unroll] for (int dz = -1; dz <= 1; ++dz)
        [unroll] for (int dx = -1; dx <= 1; ++dx)
        {
            const float2 c = cell + float2(dx, dz);
            if (AntiTileHash(c * 1.37f + 3.1f) >= density * RoadDecalChance)
                continue;
            const float2 d = (p - c - float2(AntiTileHash(c + 11.7f), AntiTileHash(c + 23.1f))) * RoadDecalCell;  // Meters.
            const float kind = AntiTileHash(c + 41.3f), size = AntiTileHash(c + 57.9f);
            // 0 pothole, 1 puddle, 2 patch, 3 crack, 4 oil.
            int type;
            if (profile < 1.5f)
                type = kind < LooseKinds ? 0 : 1;
            else if (profile < 2.5f)
                type = kind < HardKinds.x ? 0 : kind < HardKinds.x + HardKinds.y ? 1 : kind < HardKinds.x + HardKinds.y + HardKinds.z ? 2
                    : kind < HardKinds.x + HardKinds.y + HardKinds.z + HardKinds.w ? 3 : 4;
            else
                type = kind < DirtKinds ? 0 : 1;
            const float wobble = 0.6f + 0.8f * AntiTileNoise(positionW.xz * 1.3f + c * 5.3f);
            if (type == 2)
            {
                // A patch: a square turned by its cell's hash, its edges a little rough.
                const float turn = AntiTileHash(c + 71.1f) * 3.1416f;
                const float2 q = float2(d.x * cos(turn) - d.y * sin(turn), d.x * sin(turn) + d.y * cos(turn));
                const float halfSide = RoadDecalSize(PatchSize, size) * (0.95f + 0.1f * AntiTileNoise(positionW.xz * 6.0f));
                const float mask = (1 - smoothstep(halfSide * 0.97f, halfSide, max(abs(q.x), abs(q.y) * 1.4f))) * keep;
                color *= lerp(1, PatchDarken, mask);
                roughness *= lerp(1, PatchRoughness, mask);
                continue;
            }
            const float2 range = type == 0 ? PotholeSize : type == 1 ? PuddleSize : type == 3 ? CrackSize : OilSize;
            const float r = length(d) / (RoadDecalSize(range, size) * wobble);
            const float mask = (1 - smoothstep(0.8f, 1.0f, r)) * keep;
            if (mask <= 0)
                continue;
            if (type == 0)
            {
                color *= lerp(1, PotholeDarken, mask);
                roughness *= lerp(1, PotholeRoughness, mask);
            }
            else if (type == 1)
            {
                color *= lerp(1, PuddleDarken, mask);
                roughness *= lerp(1, PuddleRoughness, mask);
            }
            else if (type == 3)
            {
                // Cracks: thin bands of a noise's middle value, branching across the area.
                const float n = AntiTileNoise(positionW.xz * 2.7f + c * 7.1f);
                const float crack = 1 - smoothstep(0, CrackWidth, abs(n - 0.5f));
                color *= lerp(1, CrackDarken, crack * mask);
            }
            else
            {
                color *= lerp(1, OilDarken, mask);
                roughness *= lerp(1, OilRoughness, mask);
            }
        }
    return float4(color, roughness);
}

// The wear at a point `across` the road (0 to 1): rgb multiplies the base color, a the roughness.
float4 RoadWearBands(float profile, float strength, float across, float3 positionW)
{
    const float a = saturate(across) + (AntiTileNoise(positionW.xz * RoadWearWanderScale) - 0.5f) * RoadWearWander;
    const float grain = AntiTileNoise(positionW.xz * RoadWearGrainScale);
    const float edge = 1 - smoothstep(0.0f, RoadWearEdgeWidth, min(a, 1 - a));
    float3 color = 1;
    float roughness = 1;
    if (profile < 1.5f)
    {
        const float rut = saturate(RoadBand(a, LooseRuts.x, LooseRutWidth) + RoadBand(a, LooseRuts.y, LooseRutWidth))
            * (1 - LooseRutBreakup + LooseRutBreakup * grain);
        const float centre = RoadBand(a, 0.5f, LooseCentreWidth) * smoothstep(LooseCentreGrain.x, LooseCentreGrain.y, grain);
        color *= lerp(1, LooseRutDarken, rut);
        roughness *= lerp(1, LooseRutRoughness, rut);
        color = lerp(color, color * LooseCentreColor, centre * LooseCentreAmount);
        color = lerp(color, color * LooseEdgeColor, edge * LooseEdgeAmount);
    }
    else if (profile < 2.5f)
    {
        const float paths = saturate(RoadBand(a, HardPaths.x, HardPathWidth) + RoadBand(a, HardPaths.y, HardPathWidth)
            + RoadBand(a, HardPaths.z, HardPathWidth) + RoadBand(a, HardPaths.w, HardPathWidth))
            * (1 - HardPathBreakup + HardPathBreakup * grain);
        color *= lerp(1, HardPathDarken, paths);
        roughness *= lerp(1, HardPathRoughness, paths);
        color = lerp(color, color * HardEdgeColor, edge * HardEdgeAmount * grain);
    }
    else
    {
        const float rut = saturate(RoadBand(a, DirtRuts.x, DirtRutWidth) + RoadBand(a, DirtRuts.y, DirtRutWidth));
        const float weeds = RoadBand(a, 0.5f, DirtWeedWidth) * smoothstep(DirtWeedGrain.x, DirtWeedGrain.y, grain);
        color = lerp(color, color * DirtRutColor, rut);
        color = lerp(color, color * DirtWeedColor, weeds);
        color = lerp(color, color * DirtEdgeColor, edge * DirtEdgeAmount * grain);
    }
    return float4(lerp(1, color, strength), lerp(1, roughness, strength));
}

// A road surface's wear bands and decals: rgb multiplies the base color, a the roughness.
float4 RoadWear(ShaderMaterial material, float across, float3 positionW)
{
    const float profile = material.metallicRoughnessTextures.z, strength = material.metallicRoughnessTextures.w;
    const float density = material.normalTextures.w - 1;
    if (profile <= 0)
        return 1;
    float4 result = 1;
    if (strength > 0)
        result = RoadWearBands(profile, strength, across, positionW);
    if (density > 0)
        result *= RoadDecals(profile, density, across, positionW);
    return result;
}

// Litter (a terrain's "roadLitter", 0 to 1): fallen needles and bark flakes over the road surfaces, as under a
// conifer canopy, in soft-edged blotches a few meters across: heaviest at the edges and on the centre strip, thinnest
// in the wheel tracks, where the surface shows through. The litter is a material of its own in the terrain layer table
// (see Terrain.hlsli; maps by texture slot, tiling in its UV transform over world x and -z, like a ground layer). A road
// material names it in biplanarParams.w (layer + 1; .z stays 0, so it isn't a terrain material), and the layer
// carries the amount in noise.w, so a change is one layer upload.
static const float RoadLitterScale = 3.0f;          // Meters across the blotches' noise,
static const float RoadLitterDetail = 0.35f;        // and across their ragged edges'.
static const float RoadLitterDetailWeight = 0.25f;
static const float RoadLitterSpeckle = 0.1f;        // Meters across the speckle that breaks up the blotches' edges,
static const float RoadLitterSpeckleWeight = 0.2f;  // and its share of the noise.
static const float RoadLitterSoftness = 0.16f;      // How softly a blotch fades into the surface.
static const float RoadLitterEdge = 0.8f;           // Extra coverage at the edges (times the amount),
static const float RoadLitterEdgeWidth = 0.2f;      //   fading over this fraction of the width;
static const float RoadLitterCentre = 0.3f;         // on the centre strip;
static const float RoadLitterTrack = 0.85f;         // and less in the wheel tracks,
static const float2 RoadLitterTracks = float2(0.27f, 0.73f);   // at these places across,
static const float RoadLitterTrackWidth = 0.1f;                // this wide (a fraction of the width).

bool HasRoadLitter(ShaderMaterial material)
{
    return material.biplanarParams.z <= 0 && material.biplanarParams.w > 0;
}

// How much litter covers a point `across` the road (0 to 1).
float RoadLitterMask(float amount, float across, float3 positionW)
{
    if (amount <= 0)
        return 0;
    const float a = saturate(across);
    const float2 t = (a - RoadLitterTracks) / RoadLitterTrackWidth;
    const float tracks = saturate(exp(-t.x * t.x) + exp(-t.y * t.y));
    const float c = (a - 0.5f) / RoadLitterTrackWidth;
    const float centre = exp(-c * c);
    const float edge = 1 - smoothstep(0.0f, RoadLitterEdgeWidth, min(a, 1 - a));
    const float coverage = amount * (1 + RoadLitterEdge * edge + RoadLitterCentre * centre - RoadLitterTrack * tracks);
    // Noise spread over 0 to 1, so the coverage is about the share of the surface covered.
    const float n = (1 - RoadLitterDetailWeight - RoadLitterSpeckleWeight) * AntiTileNoise(positionW.xz / RoadLitterScale)
        + RoadLitterDetailWeight * AntiTileNoise(positionW.xz / RoadLitterDetail + 31.7f)
        + RoadLitterSpeckleWeight * AntiTileNoise(positionW.xz / RoadLitterSpeckle + 57.3f);
    const float spread = saturate((n - 0.5f) * 2.5f + 0.5f);
    return smoothstep(spread - RoadLitterSoftness, spread + RoadLitterSoftness, coverage);
}

// Mixes the litter into a road surface: as the terrain does its layers, the base color goes into the surface's
// Diffuse and Ambient (the road's factors times its texture color, blended with the litter's), so lighting takes a
// texture color of 1; and its roughness and shading normal. positionDx/Dy are the position's screen derivatives;
// surfaceNormal the geometric normal.
void ApplyRoadLitter(inout ShaderMaterial surface, float across, float3 positionW, float3 positionDx, float3 positionDy,
    float3 surfaceNormal, inout float4 textureColor, inout float3 normal)
{
    const TerrainLayer layer = terrainLayers[(uint)surface.biplanarParams.w - 1];
    const float mask = RoadLitterMask(layer.noise.w, across, positionW);
    if (mask <= 0.001f)
        return;
    const ShaderMaterial litter = layer.material;
    const float2 uv = float2(positionW.x, -positionW.z);
    const float2 dx = float2(positionDx.x, -positionDx.z), dy = float2(positionDy.x, -positionDy.z);
    float3 color = 1;
    if (layer.textures.x >= 0)
        color = SampleTerrainTexture((int)layer.textures.x, layer.textures.y > 0, TransformMaterialUv(litter, uv, BaseColorTextureRole),
            TransformMaterialUvGradient(litter, dx, BaseColorTextureRole), TransformMaterialUvGradient(litter, dy, BaseColorTextureRole)).rgb;
    // Metallic (specularParams.y, the map's blue) and roughness (.z, its green), as TerrainSurface blends its layers'.
    float litterMetallic = litter.specularParams.y, litterRoughness = litter.specularParams.z;
    if (litter.metallicRoughnessTextures.x >= 0)
    {
        const float4 mr = SampleTerrainTexture((int)litter.metallicRoughnessTextures.x, litter.metallicRoughnessTextures.y > 0,
            TransformMaterialUv(litter, uv, MetallicRoughnessTextureRole), TransformMaterialUvGradient(litter, dx, MetallicRoughnessTextureRole),
            TransformMaterialUvGradient(litter, dy, MetallicRoughnessTextureRole));
        litterMetallic *= mr.b;
        litterRoughness *= mr.g;
    }
    surface.Diffuse.rgb = lerp(surface.Diffuse.rgb * textureColor.rgb, litter.Diffuse.rgb * color, mask);
    surface.Ambient.rgb = lerp(surface.Ambient.rgb * textureColor.rgb, litter.Ambient.rgb * color, mask);
    textureColor.rgb = 1;
    surface.specularParams.y = lerp(surface.specularParams.y, litterMetallic, mask);
    surface.specularParams.z = lerp(surface.specularParams.z, litterRoughness, mask);
    // The litter's normal: its map's, or without one the geometric normal (as TerrainSurface does for a layer).
    float3 litterNormal = surfaceNormal;
    if (litter.normalTextures.x >= 0)
    {
        float3 tangentNormal = SampleTerrainTexture((int)litter.normalTextures.x, litter.normalTextures.z > 0,
            TransformMaterialUv(litter, uv, NormalTextureRole), TransformMaterialUvGradient(litter, dx, NormalTextureRole),
            TransformMaterialUvGradient(litter, dy, NormalTextureRole)).xyz * 2 - 1;
        tangentNormal.xy *= litter.normalTextures.y;
        // The world-aligned frame of the litter's UVs: u along x, v along -z.
        float3 tangent = normalize(float3(1, 0, 0) - surfaceNormal * surfaceNormal.x);
        float3 bitangent = normalize(float3(0, 0, -1) + surfaceNormal * surfaceNormal.z);
        TransformNormalBasis(litter, tangent, bitangent);   // A rotated or mirrored normal map's frame turns with it.
        litterNormal = normalize(tangentNormal.x * tangent + tangentNormal.y * bitangent + tangentNormal.z * surfaceNormal);
    }
    normal = normalize(lerp(normal, litterNormal, mask));
}

#endif
