#pragma once

#include "Tools/Import/Importer.h"
#include "Tools/Import/ImportHelpers.h"
#include "Tools/Import/SourceScene.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "Renderer/MeshDistanceField.h"
#include "MeshImporter.generated.h"

namespace Lumina
{
    class CMesh;
    class CTexture;
    class CSkeleton;
    class CMaterialInterface;
    class CPrefab;

    namespace Import::Mesh
    {
        struct FCurrentMaterials;
    }

    /** How a source file's light intensities are interpreted when they become light components. */
    REFLECT()
    enum class ELightImportUnits : uint8
    {
        /** Convert from what the format authored in: glTF's lux and candela, or FBX's ratios anchored to its own brightest light. */
        Photometric,

        /** Use the source intensity verbatim. Only useful for files authored against engine units. */
        Raw,
    };

    // Collider a scene prefab gives each mesh entity when the node's own extras do not pick one.
    REFLECT()
    enum class ESceneCollision : uint8
    {
        None,
        TriangleMesh,
        ConvexHull,
    };

    // Which materials a source file marks as blended really become see-through.
    REFLECT()
    enum class EImportTransparency : uint8
    {
        AsAuthored,

        // Exporters mark any material whose texture has an alpha channel, so solid and cut-out textures are told apart from glass by their pixels.
        FromTexture,
    };

    REFLECT()
    enum class EImportTextureFilter : uint8
    {
        AsAuthored,
        Smooth,
        Sharp,
    };

    REFLECT()
    struct EDITOR_API SImportMaterialOverride
    {
        GENERATED_BODY()

        // Wildcards over the material names in the source file.
        PROPERTY(Editable)
        FString SourceMaterial;

        PROPERTY(Editable)
        TStrongObjectPtr<CMaterialInterface> Material;
    };

    /**
     * Shared stages of every mesh-format import. A format importer implements ParseMeshSource (parse ->
     * discovery -> dedup) and inherits processing, asset creation and serialization from here, so the
     * per-format code is only ever the part that reads the file.
     */
    REFLECT()
    class EDITOR_API CMeshImporter : public CImporter
    {
        GENERATED_BODY()
    public:

        /** Import static and skeletal mesh geometry. */
        PROPERTY(Editable, Category = "Import")
        bool bImportMeshes = true;

        /** Import skeleton hierarchies and bone data. */
        PROPERTY(Editable, Category = "Import")
        bool bImportSkeleton = true;

        /** Keep skeleton nodes nothing skins to, such as cape joints, twist helpers and attachment nulls. */
        PROPERTY(Editable, Category = "Skeleton")
        bool bImportUnskinnedBones = false;

        // A mesh with blend shapes but no bones becomes a skeletal mesh hanging from one bone, since only those can bend.
        PROPERTY(Editable, Category = "Import", ToolTip = "Import blend shapes, also called morph targets, along with the animation curves that play them.")
        bool bImportBlendShapes = true;

        /** Import skeletal animation clips. */
        PROPERTY(Editable, Category = "Import")
        bool bImportAnimations = true;

        /** Bind imported clips and skinned meshes to an existing skeleton, matching bone names. */
        PROPERTY(Editable, Category = "Skeleton")
        TStrongObjectPtr<CSkeleton> TargetSkeleton;

        /** Import material definitions and generate material assets for them. */
        PROPERTY(Editable, Category = "Import")
        bool bImportMaterials = true;

        /** Import the texture files the source references. Implied by Import Materials. */
        PROPERTY(Editable, Category = "Import")
        bool bImportTextures = true;

        // Fills every slot of every imported mesh with this material instead of generating any.
        PROPERTY(Editable, Category = "Import")
        TStrongObjectPtr<CMaterialInterface> OverrideMaterial;

        // Each source material matching a pattern gets this material in place of a generated one.
        PROPERTY(Editable, Category = "Import", TitleProperty = "SourceMaterial")
        TVector<SImportMaterialOverride> MaterialOverrides;

        PROPERTY(Editable, Category = "Materials", ToolTip = "From Texture makes a blended material solid or cut out where its texture's alpha says so, and keeps real glass see-through.")
        EImportTransparency Transparency = EImportTransparency::AsAuthored;

        PROPERTY(Editable, Category = "Materials", ClampMin = "0.0", ClampMax = "1.0", ToolTip = "The alpha below which a material that From Texture cut out has a hole.")
        float CutoutThreshold = 0.5f;

        PROPERTY(Editable, Category = "Materials", ToolTip = "Whether textures are blended between their pixels or show them as hard squares, whatever the source asks for.")
        EImportTextureFilter TextureFilter = EImportTextureFilter::AsAuthored;

        PROPERTY(Editable, Category = "Materials", ToolTip = "Whether rain and snow settle on the generated materials. Turn it off for things held in the hands or kept indoors.")
        bool bReceivesWeather = true;

        /** Uniform scale applied to all imported geometry, skeletons and animation translations. */
        PROPERTY(Editable, Category = "Transform", ClampMin = "0.001", ClampMax = "1000.0")
        float Scale = 1.0f;

        /** Flip UVs vertically (1 - V). */
        PROPERTY(Editable, Category = "Transform")
        bool bFlipUVs = false;

        /** Flip UVs horizontally (1 - U); for sources whose UVs are mirrored (backwards text). */
        PROPERTY(Editable, Category = "Transform")
        bool bFlipU = false;

        /** Invert mesh normals, for inside-out geometry. */
        PROPERTY(Editable, Category = "Transform")
        bool bFlipNormals = false;

        /** Optimize vertex cache locality and overdraw before meshlets are built. */
        PROPERTY(Editable, Category = "Geometry")
        bool bOptimize = true;

        /**
         * Flatten every mesh instance in the source into a single asset, baking each node's world transform
         * into its vertices. Off imports one asset per unique mesh in object space, which is what an
         * instanced scene wants: 10,000 nodes sharing a mesh cost one mesh, not 10,000.
         */
        PROPERTY(Editable, Category = "Geometry")
        bool bMergeMeshes = false;

        /**
         * Also create a prefab that reproduces the source scene: one entity per node, parented as the
         * source parents them, carrying the imported meshes and lights. Placing the prefab reproduces the
         * authored scene, while each mesh stays a single shared asset. Ignored when merging.
         *
         * Off by default: it costs one entity per source node, so a scene with a large node count produces
         * a correspondingly large asset (a 187k-node source is a ~190MB prefab), which is worth opting
         * into rather than paying for on every import.
         */
        PROPERTY(Editable, Category = "Scene")
        bool bImportAsPrefab = false;

        /**
         * Also import the source's cameras as entities carrying SCameraComponent. The first one found
         * auto-activates, so instantiating the prefab reproduces the viewpoint the scene was framed from --
         * which is what you want when comparing the import against a DCC render.
         */
        PROPERTY(Editable, Category = "Scene")
        bool bImportCameras = true;

        // Node extras override this per node, and UCX_ or COL_ named nodes become invisible colliders.
        PROPERTY(Editable, Category = "Scene")
        ESceneCollision SceneCollision = ESceneCollision::None;

        /** Also import the source's lights, so a placed prefab lights itself instead of borrowing the host world's lighting. */
        PROPERTY(Editable, Category = "Scene")
        bool bImportLights = true;

        /**
         * Author an environment onto the prefab root: a flat-color sky, a matching skylight and a neutral
         * post-process volume.
         *
         * glTF carries no world/environment of its own, so without this an imported scene is lit by whatever
         * the host world happens to provide -- in a default Lumina world that is a procedural sky, a 3.2
         * directional light and an art-directed grade the source never asked for. Supplying its own makes
         * the prefab reproduce the same look wherever it is placed.
         */
        PROPERTY(Editable, Category = "Scene")
        bool bCreateSceneEnvironment = true;

        /**
         * The world background the source was authored against, which glTF cannot express. Drives both the
         * flat sky color and the skylight ambient when Create Scene Environment is on. The default is
         * Blender's own default world gray.
         */
        PROPERTY(Editable, Color, Category = "Scene")
        FVector3 WorldColor = FVector3(0.05f, 0.05f, 0.05f);

        /** How to interpret the source's light intensities. See ELightImportUnits. */
        PROPERTY(Editable, Category = "Scene|Light Units")
        ELightImportUnits LightUnits = ELightImportUnits::Photometric;

        /**
         * Engine directional intensity produced by one watt per square meter of authored sun strength.
         *
         * Photometric conversion runs in two steps. The first is exact: glTF directional intensity is lux,
         * and dividing by 683 lm/W (luminous efficacy at 555nm, the constant DCC exporters use going the
         * other way) recovers the radiometric value the artist authored. The second is this calibration,
         * because the engine's intensity is an arbitrary multiplier rather than a physical unit. The default
         * is the engine's own SDirectionalLightComponent default, so a Blender sun left at its default
         * strength of 1.0 imports as an engine sun left at its default.
         */
        PROPERTY(Editable, Category = "Scene|Light Units", ClampMin = "0.0")
        float DirectionalLightCalibration = 1.5f;

        /**
         * Engine point/spot intensity produced by one watt of authored lamp power.
         *
         * Same two steps as the directional case: glTF point/spot intensity is candela, so multiplying by
         * 4pi steradians and dividing by 683 lm/W recovers the authored wattage. The default calibration
         * maps Blender's default 1000W lamp onto the engine's default point intensity of 10.
         */
        PROPERTY(Editable, Category = "Scene|Light Units", ClampMin = "0.0")
        float PunctualLightCalibration = 0.01f;

        /** Trim applied on top of the converted intensity of every imported light. */
        PROPERTY(Editable, Category = "Scene|Light Units", ClampMin = "0.0")
        float LightIntensityScale = 1.0f;

        // On by default, since DF AO, far sun shadows and the world distance field only see meshes that carry one.
        PROPERTY(Editable, Category = "Distance Field")
        SDistanceFieldBuildSettings DistanceField{ .bEnabled = true };

        bool HasSettingsDialogue() const override { return true; }

        bool ParseSource(const FImportRequest& Request, FString& OutError, FScopedSlowTask* Progress) override;
        void PrepareSettingsPreview() override;
        void DrawSourcePreview() override;
        void ReleaseSourceData() override;

        // What ParseSource read, until BuildAssets moves it on.
        const Import::Mesh::FMeshImportData& GetSourceData() const { return SourceData; }

        // Lays the material settings over the parsed materials, ahead of the processors so those have the last word.
        void SettleSourceMaterials();

        bool CanReimport(const CStruct* AssetClass) const override;
        FString GetReimportSourcePath(const CObject* Asset) const override;

    protected:

        void BuildAssets(const FImportRequest& Request, FImportResult& OutResult, FScopedSlowTask* Progress) override;
        bool ReimportAsset(CObject* Asset, const FImportRequest& Request, FScopedSlowTask* Progress) override;

        // The one stage a format importer supplies, reading the source file into OutData as authored. OutError completes "because".
        virtual bool ParseMeshSource(const FImportRequest& Request, Import::Mesh::FMeshImportData& OutData, FString& OutError, FScopedSlowTask* Progress) { return false; }

        Import::Mesh::FMeshImportOptions BuildOptions() const;

        // The stages of BuildAssets, which share what they make through FBuild.
        struct FBuild;
        void FindReplacedMeshes(FBuild& Build);
        void BindToExistingSkeleton(FBuild& Build);
        void CreateSkeletons(FBuild& Build);
        void CreateMeshes(FBuild& Build);
        TStrongObjectPtr<CMesh> CreateMesh(FBuild& Build, const FFixedString& Path, bool bSkinned);
        void CreateAnimations(FBuild& Build);
        void AssignMaterials(FBuild& Build, const TVector<CTexture*>& Textures);

        // The material each source material lands as, an override where one matches and the generated instance otherwise.
        TVector<CMaterialInterface*> GenerateSourceMaterials(const TVector<CTexture*>& Textures, const FFixedString& MaterialsDir,
                                                             const FFixedString& BaseName, const Import::Mesh::FCurrentMaterials& Current,
                                                             TVector<TStrongObjectPtr<CObject>>& OutCreated) const;

        // Swaps the parsed clips into the animations beside the mesh, and creates the ones the source gained when animations are imported.
        void RefreshImportedClips(const FFixedString& MeshPackagePath, CSkeleton* Skeleton, const FImportRequest& Request);

        // Brings the materials beside the mesh up to date with the source, and gives each slot still holding an imported one what it has now.
        void RefreshImportedMaterials(const CMesh& Mesh, const TVector<int16>& SlotToSource, TVector<TStrongObjectPtr<CMaterialInterface>>& InOutMaterials);

        /**
         * Builds the scene prefab from SourceData.SceneNodes and the meshes just created. ResourceToMesh is
         * indexed by FMeshImportData::Resources index. Returns null when the source has no usable hierarchy.
         */
        TStrongObjectPtr<CPrefab> BuildScenePrefab(const FFixedString& PackagePath, FStringView PrefabName,
                                  const TVector<CMesh*>& ResourceToMesh) const;

        /** Source directional intensity -> engine directional intensity, including the LightIntensityScale trim. */
        float ConvertDirectionalIntensity(const Import::Mesh::FSourceLight& Light, float BrightestOfKind) const;

        /** Source point/spot intensity -> engine intensity, trim included. */
        float ConvertPunctualIntensity(const Import::Mesh::FSourceLight& Light, float BrightestOfKind) const;

        Import::Mesh::FMeshImportData SourceData;
        FImportRequest ParsedRequest;
        bool bParsedWithUnskinnedBones = false;
        bool bParsedWithBlendShapes = false;
    };
}
