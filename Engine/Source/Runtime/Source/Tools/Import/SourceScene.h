#pragma once

#include "Assets/AssetTypes/Textures/Texture.h"
#include "Containers/Name.h"
#include "Containers/Span.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Math/Math.h"
#include "Memory/SmartPtr.h"
#include "Renderer/RHITexture.h"

namespace Lumina
{
    struct FAnimationResource;
    struct FMeshResource;
    struct FSkeletonResource;
}

// What a mesh source file holds, whichever format it came from. Format importers fill it and the asset builders read it.
namespace Lumina::Import::Mesh
{
    /** One source image, deduplicated by Key during parse. Embedded payloads are a VIEW into the
     *  parser's own buffer (Bytes) so a GLB's textures are never copied; a parser that cannot keep its
     *  buffer alive fills OwnedBytes instead and points Bytes at it. */
    struct FSourceImage
    {
        FFixedString         Key;             // stable identity: source URI, or "<file>_Image_<n>"
        FFixedString         ResolvedPath;    // on-disk path; empty when the payload is embedded
        TVector<uint8>       OwnedBytes;
        TSpan<const uint8>   Bytes;
        RHI::FManagedTexture Thumbnail;

        /** Semantic role from the mesh importer; Auto defers to the filename heuristic. */
        ETextureColorSpace IntendedColorSpace = ETextureColorSpace::Auto;

        // Set when a masked material reads this image's alpha, to that material's cutoff.
        float AlphaCoverageCutoff = 0.0f;

        NODISCARD bool IsEmbedded() const { return !Bytes.IsEmpty(); }

        void AdoptOwnedBytes() { Bytes = TSpan<const uint8>(OwnedBytes.GetData(), OwnedBytes.Num()); }
    };

    /** Alpha handling parsed from the source material; maps to EBlendMode at material-asset creation. */
    enum class EImportAlphaMode : uint8
    {
        Opaque,
        Mask,
        Blend,
    };

    /**
     * Filtering + address mode for one texture slot. Values mirror EMaterialSampler in the editor's
     * material graph and RHI::EStockSampler; kept as a plain uint8 here so the runtime import types do
     * not depend on the editor node headers.
     */
    enum class EImportSampler : uint8
    {
        LinearWrap   = 0,
        LinearClamp  = 1,
        LinearMirror = 2,
        PointWrap    = 3,
        PointClamp   = 4,
        AnisoWrap    = 5,
        AnisoClamp   = 6,
    };

    /** Per-texture-slot UV handling: which set to sample and the KHR_texture_transform applied to it. */
    struct FTextureUVTransform
    {
        /** TEXCOORD set index the slot samples. */
        uint32   TexCoordSet = 0;

        FVector2 Offset      = FVector2(0.0f, 0.0f);
        FVector2 Scale       = FVector2(1.0f, 1.0f);

        /** Radians, counter-clockwise about the UV origin. */
        float    Rotation    = 0.0f;

        NODISCARD bool IsIdentity() const
        {
            return TexCoordSet == 0
                && Offset == FVector2(0.0f, 0.0f)
                && Scale  == FVector2(1.0f, 1.0f)
                && Rotation == 0.0f;
        }
    };

    /** Texture slots on FMeshImportMaterial, in the order UVTransforms indexes them. */
    enum class EMaterialTextureSlot : uint8
    {
        BaseColor = 0,
        MetallicRoughness,
        Normal,
        Emissive,
        Occlusion,

        /** FBX sources author metalness and roughness as two separate single-channel maps rather than
         *  glTF's packed ORM, so both have their own slot. Used only when MetallicRoughness is unset. */
        Metallic,
        Roughness,

        Count,
    };

    /** One source-file material definition (PBR metallic-roughness). Indexed by the same value that
     *  FGeometrySurface::MaterialIndex references.
     *  Texture slots are indices into FMeshImportData::Images; Constants::kIndexNone means the channel has no texture. */
    struct FMeshImportMaterial
    {
        FString             Name;

        FVector4            BaseColorFactor   = FVector4(1.0f, 1.0f, 1.0f, 1.0f);
        float               MetallicFactor    = 1.0f;
        float               RoughnessFactor   = 1.0f;
        FVector3            EmissiveColor     = FVector3(0.0f, 0.0f, 0.0f);

        EImportAlphaMode    AlphaMode         = EImportAlphaMode::Opaque;
        float               AlphaCutoff       = 0.5f;
        bool                bTwoSided         = false;
        bool                bUnlit            = false;
        bool                bReceivesWeather  = true;

        int32               BaseColorImage         = Constants::kIndexNone;
        int32               MetallicRoughnessImage = Constants::kIndexNone;   // glTF packing: G = roughness, B = metallic.
        int32               NormalImage            = Constants::kIndexNone;
        int32               EmissiveImage          = Constants::kIndexNone;
        int32               OcclusionImage         = Constants::kIndexNone;

        /** Separate single-channel maps, read from the R channel. Set only by sources that author
         *  metalness and roughness as two textures (FBX); ignored when MetallicRoughnessImage is set. */
        int32               MetallicImage          = Constants::kIndexNone;
        int32               RoughnessImage         = Constants::kIndexNone;

        /**
         * Refractive index (KHR_materials_ior). Drives the dielectric F0, which the engine expresses as
         * its Specular term. 1.5 is the glTF default and matches the engine's Specular = 0.5.
         */
        float               IOR               = 1.5f;

        /** KHR_materials_specular: scales the dielectric reflectance computed from IOR. */
        float               SpecularFactor    = 1.0f;

        /** normal_texture.scale -- multiplies the tangent-space normal's XY. */
        float               NormalScale       = 1.0f;

        /** occlusion_texture.strength -- lerp(1, AO, strength). */
        float               OcclusionStrength = 1.0f;

        /** KHR_materials_clearcoat. Non-zero strength selects the Clearcoat shading model. */
        float               ClearcoatFactor    = 0.0f;
        float               ClearcoatRoughness = 0.0f;

        /** Indexed by EMaterialTextureSlot. Identity unless the source authored a UV set or transform. */
        FTextureUVTransform UVTransforms[(size_t)EMaterialTextureSlot::Count];

        /** Indexed by EMaterialTextureSlot. */
        EImportSampler      Samplers[(size_t)EMaterialTextureSlot::Count] = {};
    };

    /** The resources one deduplicated source mesh produced. A source mesh whose primitives are a mix of
     *  skinned and unskinned yields both. */
    struct FSourceMeshSlot
    {
        int32 StaticResource  = Constants::kIndexNone;
        int32 SkinnedResource = Constants::kIndexNone;
    };

    /** One placement of a source mesh in the scene graph, keyed by FMeshImportData::MeshSlots. Kept flat
     *  and POD so a 200k-node scene costs a single contiguous array rather than an object per node. */
    struct FSourceMeshInstance
    {
        uint32   SlotIndex;
        // Index into SceneNodes, or kIndexNone for a mesh that no node places.
        uint32   NodeIndex;
        FMatrix4 WorldTransform;
    };

    /** What a scene node contributes. A node with none of these is still kept when a descendant needs
     *  its transform. */
    enum class ESourceNodeKind : uint8
    {
        Empty,
        Mesh,
        PointLight,
        SpotLight,
        DirectionalLight,
        Camera,
    };

    /** How a source expresses light intensity, which decides how it converts onto engine units. */
    enum class ESourceLightUnits : uint8
    {
        /** glTF's KHR_lights_punctual units: lux for directional, candela for point and spot. */
        Photometric,

        /** Intensity with no absolute meaning, so it anchors to the strongest light of its kind in the file. */
        Relative,
    };

    /** Source light parameters. Angles are radians from the cone axis, ranges are meters. */
    struct FSourceLight
    {
        FVector3          Color          = FVector3(1.0f);
        float             Intensity      = 1.0f;
        float             Range          = 0.0f;
        float             InnerConeAngle = 0.0f;
        float             OuterConeAngle = 0.0f;

        /** The direction the light emits in its own node's local space. glTF is -Z, FBX is usually -Y. */
        FVector3          LocalDirection = FVector3(0.0f, 0.0f, -1.0f);

        ESourceLightUnits Units          = ESourceLightUnits::Photometric;
    };

    /** Source camera parameters, in glTF units (radians, meters). */
    struct FSourceCamera
    {
        bool  bOrthographic = false;

        /** Vertical FOV. Default is 50 degrees, which is Blender's own default lens. */
        float YFov          = 0.872664626f;
        float ZNear         = 0.1f;

        /** 0 when the source left the far plane infinite. */
        float ZFar          = 0.0f;

        /** Orthographic mode only: the world-space width the viewport spans. */
        float OrthoWidth    = 0.0f;
    };

    /** One node of the source scene graph, flattened parents-before-children so a consumer can build a
     *  hierarchy in a single forward pass. Transforms stay local: the parent chain reproduces the world
     *  placement, which is what an entity hierarchy wants. */
    struct FSourceSceneNode
    {
        FName           Name;
        int32           ParentIndex = Constants::kIndexNone;

        FVector3        Translation = FVector3(0.0f);
        FQuat           Rotation    = FQuat(1.0f, 0.0f, 0.0f, 0.0f);
        FVector3        Scale       = FVector3(1.0f);

        ESourceNodeKind Kind      = ESourceNodeKind::Empty;

        /** Index into FMeshImportData::MeshSlots when Kind is Mesh. */
        int32           MeshSlot  = Constants::kIndexNone;

        FSourceLight    Light;
        FSourceCamera   Camera;

        // The node's user properties as a JSON object (glTF extras), empty when it has none.
        FString         Extras;
    };

    struct FMeshImportData
    {
        /** Deduplicated source images. Materials reference these by index. */
        TVector<FSourceImage>                       Images;

        TVector<TUniquePtr<FMeshResource>>          Resources;
        TVector<TUniquePtr<FAnimationResource>>     Animations;
        TVector<TUniquePtr<FSkeletonResource>>      Skeletons;

        /** Parsed source materials, indexed the same way FGeometrySurface::MaterialIndex references them. */
        TVector<FMeshImportMaterial>                Materials;

        /** Every scene-graph placement of a mesh, in discovery order. Resources are the deduplicated
         *  geometry those placements share. Empty for sources with no scene graph. */
        TVector<FSourceMeshInstance>                MeshInstances;

        /** Deduplicated source meshes, in the order MeshInstances::SlotIndex references them. */
        TVector<FSourceMeshSlot>                    MeshSlots;

        /** The source scene graph, parents before children. Empty for formats with no hierarchy. */
        TVector<FSourceSceneNode>                   SceneNodes;

        /** Source-node count before dedup, for the import report. */
        uint32                                      SourceNodeCount = 0;

        /**
         * True when at least one primitive in the source carried a vertex-color attribute.
         *
         * Drives whether generated materials sample vertex color at all. It has to be an ALL-OR-NOTHING
         * property of the import rather than of a material, because a material is shared across meshes
         * and cannot know which of them are colored -- but every importer fills opaque white where the
         * source has no attribute, so the multiply is a no-op on the meshes that lack one.
         *
         * Left false by sources that cannot carry the attribute, which keeps their masters node-for-node
         * what they were.
         */
        bool                                        bHasVertexColors = false;

        // Out-of-line because the member TUniquePtrs need complete types.
        RUNTIME_API FMeshImportData();
        RUNTIME_API FMeshImportData(FMeshImportData&&) noexcept;
        RUNTIME_API FMeshImportData& operator=(FMeshImportData&&) noexcept;
        RUNTIME_API ~FMeshImportData();
    };
}
