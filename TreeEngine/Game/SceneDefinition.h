#pragma once

#include <DirectXMath.h>
#include "Lod.h"
#include "Tide.h"
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace SceneData
{
    struct Transform
    {
        DirectX::XMFLOAT3 position = { 0, 0, 0 };
        DirectX::XMFLOAT4 rotation = { 0, 0, 0, 1 };
        DirectX::XMFLOAT3 scale = { 1, 1, 1 };
    };

    struct TextureMapDefinition
    {
        std::string source; // Empty means no map.
        bool wrap = true;
        bool hasTransform = false;
        DirectX::XMFLOAT2 offset = { 0, 0 };
        float rotation = 0; // Radians, as in KHR_texture_transform.
        DirectX::XMFLOAT2 scale = { 1, 1 };
    };

    enum class AlphaMode { Opaque, Mask, Blend };

    // glTF metallic-roughness material with the extensions the renderer supports.
    struct MaterialDefinition
    {
        DirectX::XMFLOAT4 baseColor = { 1, 1, 1, 1 };
        float metallic = 1;
        float roughness = 1;
        float specular = 1;
        DirectX::XMFLOAT3 specularColor = { 1, 1, 1 };
        float ior = 1.5f;
        float transmission = 0;
        AlphaMode alphaMode = AlphaMode::Opaque;
        float alphaCutoff = 0.5f;
        bool unlit = false;
        float normalScale = 1;
        TextureMapDefinition baseColorTexture;
        TextureMapDefinition metallicRoughnessTexture;
        TextureMapDefinition normalTexture;
        TextureMapDefinition specularTexture;
        TextureMapDefinition specularColorTexture;
        DirectX::XMFLOAT2 textureCoordScale = { 1, 1 };
    };

    // One sprite in a texture atlas, in 0-1 UV measured from the image's top-left corner.
    struct AtlasRegionDefinition
    {
        DirectX::XMFLOAT4 rect = { 0, 0, 1, 1 }; // u0, v0, u1, v1
        DirectX::XMFLOAT2 stem = { 0.5f, 1 };    // Where the sprite attaches to its branch.
    };

    // A texture layout shared by every map of the materials that use it.
    struct AtlasDefinition
    {
        float aspect = 1; // Image width / height, so regions keep their shape.
        std::map<std::string, AtlasRegionDefinition> regions;
    };

    struct LeafRegionWeight
    {
        std::string region;
        float weight = 1;
    };

    // Which atlas regions a tree's leaves use. An empty atlas draws the whole leaf texture on every leaf.
    struct LeafAtlasDefinition
    {
        std::string atlas;
        std::vector<LeafRegionWeight> regions; // Empty means every region of the atlas, equally weighted.
        float twistDegrees = 0;  // Each leaf rolls about its own axis by up to this many degrees either way.
        float sizeVariation = 0; // Each leaf's length is scaled by 1 plus or minus up to this fraction.
    };

    enum class Shape { Box, Cylinder, CylinderLD, CylinderHD, SkinnedCylinder, Sprite, Sphere };
    enum class ObjectKind { Primitive, Tree, FixedTree, Graph, Model, Terrain, Water };
    enum class SegmentLengthBehavior { Constant, RandomAddition };

    struct ObjectDefinition
    {
        explicit ObjectDefinition(ObjectKind type) : kind(type) {}
        virtual ~ObjectDefinition() = default;
        ObjectKind kind;
        std::string id;
        Transform transform;
        DirectX::XMFLOAT2 textureCoordScale = { 1, 1 };
        float animationSpeed = 1;
        int depthLOD = 4;
        Lod::Thresholds lod;    // "lod": {"distances": [...], "hysteresis": h} on trees, fixed trees and graphs.

        // Instances: the ID of an earlier object this one copies. The parser fills every other field from that
        // object; an instance only authors its ID, transform, and the materials flagged below.
        std::string instanceOf;
        bool overridesMaterial = false;     // Primitive material, or tree/fixed-tree/graph trunk.
        bool overridesLeafMaterial = false; // Tree/fixed-tree/graph leaf.

        virtual std::unique_ptr<ObjectDefinition> Clone() const = 0;
    };

    struct PrimitiveDefinition : ObjectDefinition
    {
        PrimitiveDefinition() : ObjectDefinition(ObjectKind::Primitive) {}
        Shape shape = Shape::Box;
        bool hasMaterial = false;
        MaterialDefinition material;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<PrimitiveDefinition>(*this); }
    };

    struct RuleDefinition
    {
        std::string input;
        std::string output;
        int iterations = 0;
    };

    struct LSystemDefinition
    {
        std::string axiom;
        std::string constants;
        std::vector<RuleDefinition> rules;
        int iterations = 0;
        float angle = 0;
        float segmentLength = 0.01f;
        float thickness = 0.02f;
        DirectX::XMFLOAT3 initialDirection = { 0, 1, 0 };
        SegmentLengthBehavior segmentLengthBehavior = SegmentLengthBehavior::Constant;
    };

    struct TreeDefinition : ObjectDefinition
    {
        TreeDefinition() : ObjectDefinition(ObjectKind::Tree) {}
        Shape trunkShape = Shape::SkinnedCylinder;
        bool hasMaterials = false;
        MaterialDefinition trunk;
        MaterialDefinition leaf;
        LeafAtlasDefinition leaves;
        LSystemDefinition generator;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<TreeDefinition>(*this); }
    };

    struct FixedTreeDefinition : ObjectDefinition
    {
        FixedTreeDefinition() : ObjectDefinition(ObjectKind::FixedTree) {}
        Shape trunkShape = Shape::SkinnedCylinder;
        bool hasMaterials = false;
        MaterialDefinition trunk;
        MaterialDefinition leaf;
        LeafAtlasDefinition leaves;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<FixedTreeDefinition>(*this); }
    };

    struct GraphDefinition : ObjectDefinition
    {
        GraphDefinition() : ObjectDefinition(ObjectKind::Graph) {}
        std::string dataFile;
        bool hasMaterials = false;
        MaterialDefinition trunk;
        MaterialDefinition leaf;
        LeafAtlasDefinition leaves;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<GraphDefinition>(*this); }
    };

    struct ModelDefinition : ObjectDefinition
    {
        ModelDefinition() : ObjectDefinition(ObjectKind::Model) {}
        std::string source;
        bool forceLit = false;
        std::string animatedNormalMaterial;
        DirectX::XMFLOAT2 normalVelocity1 = { 0, 0 };
        DirectX::XMFLOAT2 normalVelocity2 = { 0, 0 };
        float normalStrength = 1;
        // "materialTint": a linear texture multiplying one glTF material's base color by 2 x its RGB, through the
        // model's UVs scaled and offset (tint UV = uv * tintUvScale + tintUvOffset).
        std::string tintMaterial;
        std::string tintTexture;
        DirectX::XMFLOAT2 tintUvScale = { 1, 1 };
        DirectX::XMFLOAT2 tintUvOffset = { 0, 0 };
        // "biplanar": one glTF material's maps are also projected along object-space X and Z (uvPerUnit UV units per
        // object unit) and blended with its own UVs, the top-down projection, by surface normal. 0 = off.
        std::string biplanarMaterial;
        float biplanarUvPerUnit = 0;
        float biplanarSharpness = 1;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<ModelDefinition>(*this); }
    };

    // One of a terrain's material layers: a material tiled every `tile` meters, covering heights and slopes in bands
    // with soft edges that noise shifts. Later layers paint over earlier ones; the first covers everything.
    struct TerrainLayerDefinition
    {
        MaterialDefinition material;
        float tile = 4;                                 // Meters per texture repeat.
        float biplanar = 0;                             // Above 0: steep faces use side projections, blended this sharply.
        DirectX::XMFLOAT2 height = { -1e9f, 1e9f };     // Meters.
        float heightBlend = 0;
        DirectX::XMFLOAT2 slope = { 0, 90 };            // Degrees from flat.
        float slopeBlend = 0;
        float noiseHeight = 0;                          // Limits shift by up to this many meters,
        float noiseSlope = 0;                           // and degrees,
        float noiseScale = 0;                           // in noise cells this many meters across (0 = no noise).
    };

    // A heightfield from a terrain package (Tools/terrain). Its transform may only move it.
    struct TerrainDefinition : ObjectDefinition
    {
        TerrainDefinition() : ObjectDefinition(ObjectKind::Terrain) {}
        std::string source;         // The package directory, such as "Terrain/Hills.terrain".
        std::string roads;          // Optional roads file (Tools/terrain/import_roads.py), such as "Terrain/Hills.roads.geojson".
        bool hasMaterial = false;   // A single material, or
        MaterialDefinition material;
        std::vector<TerrainLayerDefinition> layers;     // up to four layers.
        float lodRange = 2;         // A node splits within lodRange x its size of the camera.
        int slots = 512;            // Nodes resident at once (each about 215 KB of vertex buffer).
        // Materials in place of the built-in road surfaces, by name: "asphalt" (paved and paved-unmarked), "gravel",
        // "chip-seal", "gravel-patchy", "pad-gravel", "dirt"; trails: "trail" (dirt), "trail-bark-chip",
        // "trail-grass", "trail-overgrown"; and "litter" (see roadLitter; its maps tile over world meters).
        std::map<std::string, MaterialDefinition> roadSurfaces;
        // Anti-tiling ("antiTiling": {"variation": 0.2, "variationSize": 40}) for the ground layers and road surfaces
        // (not the lane markings): their maps are sampled at two offsets blended by noise, so the repeat doesn't show;
        // and over variationSize meters the color and roughness drift by up to variation (0 to 1), so distant ground
        // doesn't repeat either.
        bool antiTiling = false;
        float variation = 0;
        float variationSize = 40;
        // Wear across the road surfaces' width ("roadWear", 0 to 1, 0 off): wheel ruts, a centre strip and dirtier
        // edges by surface (Shaders/RoadWear.hlsli).
        float roadWear = 0;
        // Ragged road edges ("roadEdges", 0 to 0.4, 0 off): within this fraction of the width from each edge the road
        // surfaces are cut away in clumps, more nearer the edge, so the ground (or a driveway under a road) shows
        // through (Shaders/RoadWear.hlsli). Costs any-hit shading on those surfaces in DXR.
        float roadEdges = 0;
        // Decals on the road surfaces ("roadDecals", 0 to 1, 0 off): potholes, patches, cracks, oil stains and
        // puddles, by surface (Shaders/RoadWear.hlsli); the chance of one in each 5 m cell, times 0.8.
        float roadDecals = 0;
        // Needle litter over the road surfaces ("roadLitter", 0 to 1, 0 off; about the share it covers): fallen
        // needles and bark flakes in soft blotches, heaviest at the edges and on the centre strip, thinnest in the wheel
        // tracks (Shaders/RoadWear.hlsli). Its material is the "litter" road surface (built in: the needlelitter maps,
        // tiled every 2 m).
        float roadLitter = 0;
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<TerrainDefinition>(*this); }
    };

    // A water surface: a flat plane centered on the transform's position (its y is the mean height), optionally
    // rising and falling with a tide, with ripples drifting its normal map. The transform may only move it.
    struct WaterDefinition : ObjectDefinition
    {
        WaterDefinition() : ObjectDefinition(ObjectKind::Water) {}
        DirectX::XMFLOAT2 size = { 100, 100 };      // Meters along x and z.
        bool hasMaterial = false;                   // Without one, clear seawater.
        MaterialDefinition material;
        float tile = 4;                             // Meters per texture repeat.
        bool hasRipples = false;
        DirectX::XMFLOAT2 rippleVelocity1 = { 0, 0 };   // Texture repeats per second.
        DirectX::XMFLOAT2 rippleVelocity2 = { 0, 0 };
        float rippleStrength = 1;                   // Multiplies the normal map's scale.
        float tideRange = 0;                        // Meters from low to high water; 0 = still.
        float tidePeriod = 44712;                   // Seconds (12.42 hours).
        float tidePhase = 0;                        // Seconds.
        // A real tide instead (Tools/terrain/noaa_tide.py writes one): a tide station's harmonic constituents, the UTC
        // time at simulation time 0 ("YYYY-MM-DDTHH:MM:SSZ"), how many simulation seconds a day of tide takes, and a
        // note of where they came from.
        std::vector<Tide::Constituent> tideConstituents;
        std::string tideStart;
        std::string tideSource;
        float tideSimulationTicksPerDay = 300;      // Simulation seconds per day of tide (a day every 5 minutes).
        std::unique_ptr<ObjectDefinition> Clone() const override { return std::make_unique<WaterDefinition>(*this); }
    };

    struct DirectionalLightDefinition
    {
        DirectX::XMFLOAT4 ambient = { 0.5f, 0.5f, 0.5f, 1 };
        DirectX::XMFLOAT4 diffuse = { 1, 1, 1, 1 };
        DirectX::XMFLOAT4 specular = { 0.6f, 0.6f, 0.6f, 1 };
        DirectX::XMFLOAT3 direction = { -0.57735f, -0.57735f, 0.57735f };
        float angularDiameterDegrees = 0; // Zero keeps the existing hard shadow.
        int shadowSamples = 8;
    };

    struct CameraAnimationKey
    {
        float time = 0;
        DirectX::XMFLOAT3 position = {};
        DirectX::XMFLOAT3 lookAt = {};
    };

    struct SceneDefinition
    {
        std::string id;
        std::string name;
        int priority = 0;
        Transform camera;
        std::vector<CameraAnimationKey> cameraAnimation;
        bool cameraAnimationLoop = false;
        DirectX::XMFLOAT4 clearColor = { 0.5294118f, 0.8078431f, 0.9215686f, 1 };
        float farClippingPlane = 30.0f;
        bool enablePostProcessing = true;
        float blurAmount = 1.3f; // Gaussian sigma in pixels, 0-2.5.
        std::string environmentDiffuse;
        std::string environmentSpecular;
        float environmentRotationDegrees = 0;
        float environmentIntensity = 1;     // Scales the environment (sky) lighting: diffuse and specular IBL.
        // The growth clock: plants start grown this far (seconds of growth) and grow this many times faster than scene
        // time. Key 0 restarts growth from 0; Shift+0 restarts the scene, growth from startTime.
        double growthStartTime = 0;
        double growthSpeed = 1;
        float ambientOcclusionRadius = 0; // World units; zero disables DXR contact shading.
        float ambientOcclusionStrength = 1;
        std::string skyCubeMap; // DDS cube map drawn behind the scene and used as the ray-miss background.
        float skyRotationDegrees = 0;
        bool useShadowMaps = true;
        bool useAlphaBlendedRenderTarget = true;
        int pointLightCount = 0;
        DirectionalLightDefinition light;
        bool hasShadowLightPosition = false;
        DirectX::XMFLOAT3 shadowLightPosition = { 0, 0, 0 };
        struct PointLightDefinition
        {
            DirectX::XMFLOAT4 ambient = {};
            DirectX::XMFLOAT4 diffuse = {};
            DirectX::XMFLOAT4 specular = {};
            DirectX::XMFLOAT3 position = {};
            float range = 0;
            DirectX::XMFLOAT3 attenuation = {};
        } pointLight;
        std::map<std::string, MaterialDefinition> materials;
        std::map<std::string, AtlasDefinition> atlases;
        std::vector<std::unique_ptr<ObjectDefinition>> objects;
    };

    // Throw std::runtime_error with a filename/property path on invalid data.
    SceneDefinition ParseScene(const std::string& jsonText, const std::string& sourceName);
    SceneDefinition ReadScene(const std::string& filename);
    std::string SerializeScene(const SceneDefinition& scene);
    void WriteScene(const SceneDefinition& scene, const std::string& filename, bool overwrite = false);
    // Writing a file safely in two steps: StageFile writes the text to a new temporary file beside `filename`,
    // flushed and closed, and returns its path (throwing, with nothing left behind, when it can't); PublishFile then
    // moves it over `filename` in one step. Staging every file first lets a caller replace none if any fails.
    std::wstring StageFile(const std::string& filename, const std::string& text);
    void PublishFile(const std::wstring& staged, const std::string& filename, bool overwrite = true);

    std::wstring WidePath(const std::string& path);
    std::string Utf8Path(const std::wstring& path);
    std::string AbsolutePath(const std::string& path);
    std::string ParentPath(const std::string& path);
    // Scene-relative assets take precedence over the shared runtime resource roots.
    std::string ResolveSceneAsset(const std::string& asset, const std::string& sceneFilename);
}
