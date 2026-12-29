#include "EditorPCH.h"
#include "MeshImporter.h"
#include "Mesh/ImportedAssets.h"
#include "Mesh/SkeletonBinding.h"
#include "Mesh/SourceImages.h"
#include "Mesh/SourceMaterials.h"

#include "Animation/AnimCompression.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/Factories/Factory.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Package/Package.h"
#include "Core/Progress/SlowTask.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Renderer/MeshData.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/Import/ImportPaths.h"
#include "Tools/Import/MaterialImport.h"

namespace Lumina
{
    using namespace Import::Mesh;

    namespace
    {
        // Reserved rather than merely probed, so a concurrent import into the same folder cannot pick the same name.
        class FUniquePathAllocator
        {
        public:

            // The import already reserved its destination, so that one name is this run's to use.
            explicit FUniquePathAllocator(FStringView OwnedDestination)
                : Owned(OwnedDestination.GetData(), OwnedDestination.Len())
            {
            }

            FFixedString Claim(const FFixedString& Desired)
            {
                if (Desired == Owned && !bOwnedClaimed && FindObject<CPackage>(Owned) == nullptr)
                {
                    bOwnedClaimed = true;
                    return Owned;
                }
                return Import::PathReservations::Reserve(Desired);
            }

        private:

            FFixedString Owned;
            bool         bOwnedClaimed = false;
        };

        void AppendCreateFailure(FImportResult& OutResult, FStringView Path)
        {
            OutResult.Error += (OutResult.Error.IsEmpty() ? "Could not create " : ", ") + FString(Path.GetData(), Path.Len());
            Import::PathReservations::Release(Path);
        }

        void ReportStage(FScopedSlowTask* Progress, const char* Message)
        {
            if (Progress)
            {
                Progress->UpdateMessage(Message);
            }
        }

        bool IsSkinned(const TUniquePtr<FMeshResource>& Resource)
        {
            return Resource && Resource->bSkinnedMesh;
        }
    }

    // What the build stages hand to one another.
    struct CMeshImporter::FBuild
    {
        FBuild(const FImportRequest& InRequest, FImportResult& InResult)
            : Request(InRequest)
            , Result(InResult)
            , Paths(InRequest.DestinationPath)
            , Folder(PackageFolder(InRequest.DestinationPath))
            // A reimport names its package file, and any other dot belongs to the name the destination reserved.
            , BaseName(WithoutAssetExtension(InRequest.DestinationPath.Mid(Folder.Len())))
        {
            // A destination naming only a folder would otherwise save every asset as a nameless .lasset.
            if (BaseName.IsEmpty())
            {
                BaseName = VFS::FileName(Request.SourcePath, true);
            }
        }

        FFixedString DesiredPath(FStringView Suffix) const { return SiblingAssetPath(Folder + BaseName, Suffix); }
        FFixedString ClaimPath(FStringView Suffix)         { return Paths.Claim(DesiredPath(Suffix)); }

        // Only a file with several meshes adds their names to its own.
        FFixedString MeshPath(const FMeshImportData& Data, int32 Resource) const
        {
            return Data.Resources.Num() > 1 ? DesiredPath(Data.Resources[Resource]->Name.ToString()) : DesiredPath({});
        }

        CSkeleton* MeshSkeleton() const { return BoundSkeleton.IsValid() ? BoundSkeleton.Get() : Skeleton.Get(); }

        const FImportRequest&         Request;
        FImportResult&                Result;
        FUniquePathAllocator          Paths;
        FFixedString                  Folder;
        FFixedString                  BaseName;

        // The skeleton asset whose bone order the file's skinning was moved to, or else the one made from the file.
        TStrongObjectPtr<CSkeleton>   BoundSkeleton;
        TStrongObjectPtr<CSkeleton>   Skeleton;

        // The meshes being replaced share no bone with this file, so they and their clips move to its skeleton.
        bool                          bReplacesRig = false;

        // By resource index, with the mesh left null where nothing new was made.
        TVector<CMesh*>               Meshes;
        TVector<TVector<int16>>       SlotToSource;

        // By resource index too. Replaced after the materials exist, so their slots can take the regenerated instances.
        TVector<TStrongObjectPtr<CMesh>> Existing;
    };

    FMeshImportOptions CMeshImporter::BuildOptions() const
    {
        FMeshImportOptions Options;
        Options.bOptimize     = bOptimize;
        Options.bFlipNormals  = bFlipNormals;
        Options.bFlipUVs      = bFlipUVs;
        Options.bFlipU        = bFlipU;
        Options.Scale         = Scale;
        Options.DistanceField = DistanceField;
        return Options;
    }

    void CMeshImporter::SettleSourceMaterials()
    {
        if (!bImportMaterials)
        {
            return;
        }
        if (Transparency == EImportTransparency::FromTexture)
        {
            SettleTransparency(SourceData, CutoutThreshold);
        }
        for (FMeshImportMaterial& Material : SourceData.Materials)
        {
            SetTextureFilter(Material, TextureFilter);
            Material.bReceivesWeather = bReceivesWeather;
        }
    }

    bool CMeshImporter::ParseSource(const FImportRequest& Request, FString& OutError, FScopedSlowTask* Progress)
    {
        // User transforms and heavy passes are deferred to BuildAssets; only the skeleton's bone set re-parses.
        ReleaseSourceData();
        ParsedRequest = Request;
        bParsedWithUnskinnedBones = bImportUnskinnedBones;
        bParsedWithBlendShapes    = bImportBlendShapes;

        FString Reason;
        if (!ParseMeshSource(Request, SourceData, Reason, Progress))
        {
            OutError = Format("Could not import '{}', because {}", Request.SourcePath, Reason);
            return false;
        }
        return true;
    }

    void CMeshImporter::ReleaseSourceData()
    {
        SourceData = FMeshImportData();
    }

    void CMeshImporter::BuildAssets(const FImportRequest& Request, FImportResult& OutResult, FScopedSlowTask* Progress)
    {
        constexpr float kFinalizeBudget = 0.72f;
        constexpr float kCreateBudget   = 0.05f;
        constexpr float kTextureBudget  = 0.13f;
        constexpr float kSaveBudget     = 0.10f;

        SettleSourceMaterials();
        RunPostParseMesh(Request, SourceData);
        if (bMergeMeshes)
        {
            ReportStage(Progress, "Merging instances...");
            if (!MergeMeshes(SourceData, OutResult.Error))
            {
                return;
            }
        }

        FBuild Build(Request, OutResult);
        if (bImportMeshes)
        {
            FindReplacedMeshes(Build);
        }

        // Must run before finalization bakes the raw joint arrays into meshlet vertices.
        const bool bAnySkinned = bImportMeshes && Algo::AnyOf(SourceData.Resources, IsSkinned);
        if (bAnySkinned)
        {
            BindToExistingSkeleton(Build);
        }

        FinalizeMeshImportData(SourceData, BuildOptions(), Progress, kFinalizeBudget);

        if (Progress)
        {
            Progress->EnterProgressFrame(kCreateBudget, "Creating assets...");
        }

        // With a target skeleton the file's own only binds skinned meshes, so skip minting a duplicate.
        if (bImportSkeleton && !Build.BoundSkeleton.IsValid() && (!TargetSkeleton.IsValid() || bAnySkinned))
        {
            CreateSkeletons(Build);
        }
        if (bImportMeshes)
        {
            CreateMeshes(Build);
        }
        if (bImportAnimations)
        {
            CreateAnimations(Build);
        }

        FScopedAssetRegistryBatch RegistryBatch;

        FImportedImages Images;
        if (bImportTextures || bImportMaterials)
        {
            ReportStage(Progress, "Importing textures...");
            Images = ImportSourceImages(SourceData, Build.Folder + "Textures/");
            OutResult.CreatedObjects.Append(Images.Created);
        }
        if (Progress)
        {
            Progress->EnterProgressFrame(kTextureBudget, "Generating materials...");
        }
        AssignMaterials(Build, Images.Textures);

        // Built last so everything it points at exists, and merging already flattened what a prefab preserves.
        if (bImportAsPrefab && !bMergeMeshes && !SourceData.SceneNodes.IsEmpty())
        {
            ReportStage(Progress, "Building scene prefab...");
            const FFixedString PrefabPath = Build.ClaimPath("Prefab");
            if (TStrongObjectPtr<CPrefab> Prefab = BuildScenePrefab(PrefabPath, Build.BaseName, Build.Meshes))
            {
                OutResult.CreatedObjects.Add(Prefab);
            }
            else
            {
                Import::PathReservations::Release(PrefabPath);
            }
        }

        ReportStage(Progress, "Saving packages...");
        for (const TVector<TStrongObjectPtr<CObject>>* Objects : { &OutResult.CreatedObjects, &Images.Recooked })
        {
            for (const TStrongObjectPtr<CObject>& Object : *Objects)
            {
                PrepareImportedAsset(Object.Get(), Request);
            }
        }
        SaveImportedObjects(OutResult.CreatedObjects, true, OutResult, Progress, kSaveBudget);
        SaveImportedObjects(Images.Recooked, false, OutResult);

        if (Build.Skeleton.IsValid())
        {
            Build.Skeleton->PreviewMesh = nullptr;
        }
    }

    void CMeshImporter::FindReplacedMeshes(FBuild& Build)
    {
        Build.Existing.SetNum(SourceData.Resources.Num());
        if (!Build.Request.bReplaceExisting)
        {
            return;
        }

        for (int32 i = 0; i < SourceData.Resources.Num(); ++i)
        {
            const TUniquePtr<FMeshResource>& Resource = SourceData.Resources[i];
            if (!Resource)
            {
                continue;
            }

            // A file that once held several meshes named this one File_Mesh, so a re-export down to one mesh still finds it.
            CMesh* Existing = FindMeshToOverwrite(Build.MeshPath(SourceData, i), Resource->bSkinnedMesh);
            if (Existing == nullptr && !Resource->Name.IsNone())
            {
                Existing = FindMeshToOverwrite(Build.DesiredPath(Resource->Name.ToString()), Resource->bSkinnedMesh);
            }
            Build.Existing[i] = Existing;
        }
    }

    void CMeshImporter::BindToExistingSkeleton(FBuild& Build)
    {
        TVector<CSkeleton*> Candidates;
        for (const TStrongObjectPtr<CMesh>& Mesh : Build.Existing)
        {
            const CSkeletalMesh* Skinned = Cast<CSkeletalMesh>(Mesh.Get());
            if (Skinned != nullptr && Skinned->Skeleton.IsValid())
            {
                Candidates.AddUnique(Skinned->Skeleton.Get());
            }
        }
        Build.bReplacesRig = !Candidates.IsEmpty();

        if (TargetSkeleton.IsValid())
        {
            Candidates.Insert(TargetSkeleton.Get(), 0);
        }
        const auto Bound = Algo::FindIf(Candidates, [this](const CSkeleton* Candidate) { return BindSkinning(SourceData, *Candidate); });
        if (Bound != Candidates.end())
        {
            Build.BoundSkeleton = *Bound;
            Build.bReplacesRig = false;
        }
    }

    void CMeshImporter::CreateSkeletons(FBuild& Build)
    {
        for (TUniquePtr<FSkeletonResource>& Resource : SourceData.Skeletons)
        {
            if (!Resource || !Resource->bShouldImport)
            {
                continue;
            }

            const FFixedString Path = Build.ClaimPath(SourceData.Skeletons.Num() > 1 ? Resource->Name.ToString() : FString("Skeleton"));
            TStrongObjectPtr<CSkeleton> Skeleton = CFactory::CreateNewOf<CSkeleton>(Path);
            if (Skeleton == nullptr)
            {
                AppendCreateFailure(Build.Result, Path);
                continue;
            }
            Skeleton->SetFlag(OF_NeedsPostLoad);
            Skeleton->SetSkeletonResource(Move(Resource));

            if (!Build.Skeleton.IsValid())
            {
                Build.Skeleton = Skeleton;
            }
            Build.Result.CreatedObjects.Add(Skeleton);
        }
    }

    void CMeshImporter::CreateMeshes(FBuild& Build)
    {
        Build.Meshes.SetNum(SourceData.Resources.Num(), nullptr);
        Build.SlotToSource.SetNum(SourceData.Resources.Num());

        for (int32 i = 0; i < SourceData.Resources.Num(); ++i)
        {
            TUniquePtr<FMeshResource>& Resource = SourceData.Resources[i];
            if (!Resource)
            {
                continue;
            }
            Build.SlotToSource[i] = DensifyMaterialSlots(*Resource);
            if (Build.Existing[i].IsValid())
            {
                continue;
            }

            const FFixedString Path = Build.Paths.Claim(Build.MeshPath(SourceData, i));
            TStrongObjectPtr<CMesh> Mesh = CreateMesh(Build, Path, Resource->bSkinnedMesh);
            if (Mesh == nullptr)
            {
                AppendCreateFailure(Build.Result, Path);
                continue;
            }
            Mesh->SetFlag(OF_NeedsPostLoad);
            Mesh->SourcePath            = FString(*Build.Request.SourcePath);
            Mesh->DistanceFieldSettings = DistanceField;
            Resource->Name              = Mesh->GetName();
            Mesh->MeshResources         = Move(Resource);

            // Bake the exact box now, while the raw float positions are still around to measure.
            Mesh->GenerateBoundingBox();

            Build.Result.CreatedObjects.Add(Mesh);
            Build.Meshes[i] = Mesh.Get();
        }
    }

    TStrongObjectPtr<CMesh> CMeshImporter::CreateMesh(FBuild& Build, const FFixedString& Path, bool bSkinned)
    {
        if (!bSkinned)
        {
            return CFactory::CreateNewOf<CStaticMesh>(Path);
        }

        TStrongObjectPtr<CSkeletalMesh> Mesh = CFactory::CreateNewOf<CSkeletalMesh>(Path);
        CSkeleton* Skeleton = Build.MeshSkeleton();
        if (Mesh != nullptr && Skeleton != nullptr)
        {
            Mesh->Skeleton = Skeleton;
            Mesh->SetJointIndicesSkeleton(Skeleton);

            // Only ever on a skeleton this import owns; the target belongs to another asset.
            if (Skeleton == Build.Skeleton.Get() && !Skeleton->PreviewMesh)
            {
                Skeleton->PreviewMesh = Mesh;
            }
        }
        return Mesh;
    }

    void CMeshImporter::CreateAnimations(FBuild& Build)
    {
        for (TUniquePtr<FAnimationResource>& Clip : SourceData.Animations)
        {
            if (!Clip)
            {
                continue;
            }
            AnimCompression::Build(*Clip);

            const FString Suffix = ClipSuffix(SourceData, *Clip);
            if (CAnimation* Existing = FindAnimationToOverwrite(Build.DesiredPath(Suffix)))
            {
                CSkeleton* FileSkeleton = Build.bReplacesRig ? Build.Skeleton.Get() : nullptr;
                ReplaceAnimationInPlace(Existing, Move(Clip), TargetSkeleton.IsValid() ? TargetSkeleton.Get() : FileSkeleton);
                continue;
            }

            const FFixedString Path = Build.ClaimPath(Suffix);
            TStrongObjectPtr<CAnimation> Animation = CFactory::CreateNewOf<CAnimation>(Path);
            if (Animation == nullptr)
            {
                AppendCreateFailure(Build.Result, Path);
                continue;
            }
            Animation->SetFlag(OF_NeedsPostLoad);
            Animation->SetAnimationResource(Move(Clip));
            Animation->Skeleton = TargetSkeleton.IsValid() ? TargetSkeleton.Get() : Build.MeshSkeleton();
            Build.Result.CreatedObjects.Add(Animation);
        }
    }

    void CMeshImporter::AssignMaterials(FBuild& Build, const TVector<CTexture*>& Textures)
    {
        const FFixedString MaterialsDir = Build.Folder + "Materials/";

        TVector<CMaterialInterface*> Materials;
        if (!OverrideMaterial.IsValid() || !bImportMeshes)
        {
            FCurrentMaterials Current;
            if (Algo::AnyOf(Build.Existing, [](const TStrongObjectPtr<CMesh>& Mesh) { return Mesh.IsValid(); }))
            {
                Current.Entries.SetNum(SourceData.Materials.Num());
                for (int32 i = 0; i < Build.Existing.Num(); ++i)
                {
                    if (const CMesh* Existing = Build.Existing[i].Get())
                    {
                        const FSlotMaterials Slots = RemapMaterialSlots(Existing->GetMeshResource(), Existing->Materials, *SourceData.Resources[i]);
                        Current.AddMesh(*Existing, Slots, Build.SlotToSource[i], MaterialsDir, Provenance.SourceHash);
                    }
                    else
                    {
                        Current.AddNewMesh(Build.SlotToSource[i]);
                    }
                }
            }
            Materials = GenerateSourceMaterials(Textures, MaterialsDir, Build.BaseName, Current, Build.Result.CreatedObjects);
        }

        int32 SlotCount    = 0;
        int32 Unassigned   = 0;
        int32 NotGenerated = 0;
        for (int32 i = 0; i < Build.Meshes.Num(); ++i)
        {
            CMesh* Mesh = Build.Meshes[i];
            if (Mesh == nullptr)
            {
                continue;
            }

            const TVector<int16>& SlotToSource = Build.SlotToSource[i];
            Mesh->Materials = SourceSlotMaterials(SlotToSource, Materials);
            for (int32 Slot = 0; Slot < SlotToSource.Num(); ++Slot)
            {
                if (OverrideMaterial.IsValid())
                {
                    Mesh->Materials[Slot] = OverrideMaterial;
                }
                ++SlotCount;
                Unassigned   += !Mesh->Materials[Slot].IsValid() && SlotToSource[Slot] < 0;
                NotGenerated += !Mesh->Materials[Slot].IsValid() && SlotToSource[Slot] >= 0;
            }
        }

        if (NotGenerated > 0)
        {
            LOG_WARN("[Import] {} of {} material slots are empty because their material was not generated. Import Materials is {} and the source lists {}.",
                     NotGenerated, SlotCount, bImportMaterials ? "on" : "off", SourceData.Materials.Num());
        }
        if (Unassigned > 0)
        {
            LOG_INFO("[Import] {} of {} material slots are empty because the source assigns them none.", Unassigned, SlotCount);
        }

        // A mesh bound through another one's skeleton keeps its own, since worlds pose it against that.
        const bool bMoveSkeleton = !Build.BoundSkeleton.IsValid() || Build.BoundSkeleton == TargetSkeleton;
        for (int32 i = 0; i < Build.Existing.Num(); ++i)
        {
            if (Build.Existing[i].IsValid())
            {
                ReplaceMeshInPlace(Build.Existing[i].Get(), Move(SourceData.Resources[i]), Build.MeshSkeleton(), bMoveSkeleton, OverrideMaterial.Get(),
                                   SourceSlotMaterials(Build.SlotToSource[i], Materials), MaterialsDir, this, Build.Request);
            }
        }
    }

    TVector<CMaterialInterface*> CMeshImporter::GenerateSourceMaterials(const TVector<CTexture*>& Textures, const FFixedString& MaterialsDir,
                                                                        const FFixedString& BaseName, const FCurrentMaterials& Current,
                                                                        TVector<TStrongObjectPtr<CObject>>& OutCreated) const
    {
        TVector<CMaterialInstance*> Generated;
        if (bImportMaterials && !SourceData.Materials.IsEmpty())
        {
            Generated = Import::Materials::GenerateMaterials(SourceData.Materials, Textures, MaterialsDir, BaseName, Current, OutCreated, SourceData.bHasVertexColors);
        }

        TVector<CMaterialInterface*> Resolved(SourceData.Materials.Num(), nullptr);
        for (int32 Index = 0; Index < Resolved.Num(); ++Index)
        {
            const FStringView Name = SourceData.Materials[Index].Name.View();
            const auto Override = Algo::FindIf(MaterialOverrides, [Name](const SImportMaterialOverride& Candidate)
            {
                return Candidate.Material.IsValid() && MatchesWildcard(Name, Candidate.SourceMaterial.View());
            });
            if (Override != MaterialOverrides.end())
            {
                Resolved[Index] = Override->Material.Get();
            }
            else if (Index < Generated.Num())
            {
                Resolved[Index] = Generated[Index];
            }
        }
        return Resolved;
    }
}
