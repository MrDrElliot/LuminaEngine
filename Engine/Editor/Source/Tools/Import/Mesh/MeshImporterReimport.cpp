#include "EditorPCH.h"
#include "Tools/Import/MeshImporter.h"
#include "ImportedAssets.h"
#include "SkeletonBinding.h"
#include "SourceImages.h"

#include "Animation/AnimCompression.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Containers/Algorithm.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Progress/SlowTask.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Tools/Import/ImportPaths.h"

namespace Lumina
{
    using namespace Import::Mesh;

    namespace
    {
        // How much of the asset's name comes from the source mesh, since an import names it File_Mesh or File_Mesh_2.
        int32 MatchedNameLength(FStringView AssetName, FStringView MeshName)
        {
            const FString Asset = "_" + Import::SanitizeAssetName(AssetName);
            const FString Mesh  = "_" + Import::SanitizeAssetName(MeshName);

            const FStringView Whole = Asset.View();
            const int32 LastWord = Whole.FindLastOf('_') + 1;
            const bool bNumbered = LastWord < Whole.Len() && Algo::AllOf(Whole.Mid(LastWord), [](char C) { return C >= '0' && C <= '9'; });
            const bool bMatches = Whole.EndsWith(Mesh.View()) || (bNumbered && Whole.Left(LastWord - 1).EndsWith(Mesh.View()));
            return bMatches ? Mesh.Len() : 0;
        }

        // The mesh of the source an asset was imported from. A file with only one of the right kind needs no matching name.
        int32 FindResourceForAsset(const FMeshImportData& Data, const FName& AssetName, bool bWantSkinned)
        {
            int32 Best       = Constants::kIndexNone;
            int32 BestLength = 0;
            int32 Candidates = 0;
            for (int32 i = 0; i < Data.Resources.Num(); ++i)
            {
                const TUniquePtr<FMeshResource>& Resource = Data.Resources[i];
                if (!Resource || Resource->bSkinnedMesh != bWantSkinned || Resource->GeometrySurfaces.IsEmpty())
                {
                    continue;
                }

                const int32 Length = MatchedNameLength(*AssetName, *Resource->Name);
                if (++Candidates == 1 || Length > BestLength)
                {
                    Best       = i;
                    BestLength = Length;
                }
            }
            return Candidates == 1 || BestLength > 0 ? Best : Constants::kIndexNone;
        }
    }

    bool CMeshImporter::CanReimport(const CStruct* AssetClass) const
    {
        return AssetClass != nullptr && AssetClass->IsChildOf(CMesh::StaticClass());
    }

    FString CMeshImporter::GetReimportSourcePath(const CObject* Asset) const
    {
        const CMesh* Mesh = Cast<CMesh>(Asset);
        return Mesh != nullptr ? Mesh->SourcePath : FString();
    }

    bool CMeshImporter::ReimportAsset(CObject* Asset, const FImportRequest& Request, FScopedSlowTask* Progress)
    {
        CMesh* Mesh = Cast<CMesh>(Asset);
        if (Mesh == nullptr)
        {
            return false;
        }
        const CSkeletalMesh* SkeletalMesh = Cast<CSkeletalMesh>(Mesh);
        CSkeleton* Skeleton = SkeletalMesh != nullptr ? SkeletalMesh->Skeleton.Get() : nullptr;

        FString Error;
        // A static mesh stays one when its file has gained blend shapes, which would otherwise turn it into a skeletal mesh.
        const bool bBends = Algo::AnyOf(SourceData.Resources, [](const TUniquePtr<FMeshResource>& Resource) { return Resource && !Resource->Morphs.IsEmpty(); });
        if (bBends && !Mesh->IsSkinned())
        {
            const TGuardValue<bool> WithoutShapes(bImportBlendShapes, false);
            if (!ParseSource(Request, Error, nullptr))
            {
                LOG_ERROR("Reimport: {}", Error);
                return false;
            }
        }
        SettleSourceMaterials();
        RunPostParseMesh(Request, SourceData);

        if (bMergeMeshes && !MergeMeshes(SourceData, Error))
        {
            LOG_ERROR("Reimport: {}", Error);
            return false;
        }

        const int32 ResourceIndex = FindResourceForAsset(SourceData, Mesh->GetName(), Mesh->IsSkinned());
        if (ResourceIndex == Constants::kIndexNone)
        {
            LOG_ERROR("Reimport: none of the {} meshes in '{}' matches the name of '{}', so it was left untouched.",
                      Mesh->IsSkinned() ? "skinned" : "static", Request.SourcePath, Mesh->GetName());
            return false;
        }

        // Only one mesh is replaced, so the heavy passes skip everything else the file holds.
        TUniquePtr<FMeshResource> NewResource = Move(SourceData.Resources[ResourceIndex]);
        SourceData.Resources.Reset();
        SourceData.Resources.Add(Move(NewResource));

        // Never the dialogue's target, since worlds pose this mesh against the skeleton it answers to.
        if (SkeletalMesh != nullptr && (Skeleton == nullptr || !BindSkinning(SourceData, *Skeleton)))
        {
            LOG_ERROR("Reimport: '{}' could not be matched to its skeleton by bone name, so it keeps the file's bone order "
                      "and may skin to the wrong bones.", Mesh->GetName());
        }

        // Taken from the asset, since otherwise a mesh with a distance field loses it on every reimport.
        FMeshImportOptions Options = BuildOptions();
        Options.DistanceField = Mesh->DistanceFieldSettings;
        FinalizeMeshImportData(SourceData, Options, Progress, 0.9f);
        NewResource = Move(SourceData.Resources[0]);

        if (Progress)
        {
            Progress->EnterProgressFrame(0.1f, "Replacing mesh data...");
        }

        // Name follows the asset, so the object keeps its identity through a reimport.
        NewResource->Name = Mesh->GetName();

        // Otherwise a reimport hands the asset its file-global slot numbering and undoes the dense packing.
        const TVector<int16> SlotToSource = DensifyMaterialSlots(*NewResource);

        FSlotMaterials Materials = RemapMaterialSlots(Mesh->GetMeshResource(), Mesh->Materials, *NewResource);
        CPackage* Package = Mesh->GetPackage();
        if (Package != nullptr)
        {
            RefreshImportedMaterials(*Mesh, SlotToSource, Materials);
        }
        Mesh->Materials = Move(Materials);

        SetGeometryKeepingCloth(*Mesh, Move(NewResource));
        Mesh->SourcePath = FString(*Request.SourcePath);

        if (Package != nullptr)
        {
            Package->MarkDirty();
            RefreshImportedClips(Package->GetPackagePath(), Skeleton, Request);
        }
        return true;
    }

    void CMeshImporter::RefreshImportedMaterials(const CMesh& Mesh, const TVector<int16>& SlotToSource, TVector<TStrongObjectPtr<CMaterialInterface>>& InOutMaterials)
    {
        const FFixedString MeshFolder = PackageFolder(Mesh.GetPackage()->GetPackagePath());
        const FFixedString MaterialsDir = MeshFolder + "Materials/";

        FImportResult Result;
        FImportedImages Images;
        if (bImportMaterials && !SourceData.Materials.IsEmpty())
        {
            Images = ImportSourceImages(SourceData, MeshFolder + "Textures/");
            Result.CreatedObjects = Images.Created;
        }

        FCurrentMaterials Current;
        Current.Entries.SetNum(SourceData.Materials.Num());
        Current.AddMesh(Mesh, InOutMaterials, SlotToSource, MaterialsDir, Provenance.SourceHash);

        const TVector<CMaterialInterface*> Materials = GenerateSourceMaterials(Images.Textures, MaterialsDir, FFixedString(*Mesh.GetName()), Current, Result.CreatedObjects);
        AdoptGeneratedMaterials(InOutMaterials, SourceSlotMaterials(SlotToSource, Materials), MaterialsDir);

        SaveImportedObjects(Result.CreatedObjects, true, Result);
        SaveImportedObjects(Images.Recooked, false, Result);
        if (!Result.Succeeded())
        {
            LOG_ERROR("Reimport: {}", Result.Error);
        }
        Result.Finish(FImportRequest{ FFixedString(), FFixedString(), true });
    }

    void CMeshImporter::RefreshImportedClips(const FFixedString& MeshPackagePath, CSkeleton* Skeleton, const FImportRequest& Request)
    {
        const FFixedString MeshPath = WithoutAssetExtension(MeshPackagePath);
        FFixedString FilePrefix = PackageFolder(MeshPath);
        FilePrefix.Append(VFS::FileName(Request.SourcePath, true));

        // A file holding several meshes names them File_Mesh, so its clips sit under the file's name rather than the mesh's.
        const FFixedString* NewClipPrefix = &MeshPath;
        TVector<TPair<TUniquePtr<FAnimationResource>*, CAnimation*>> Matched;
        for (TUniquePtr<FAnimationResource>& Clip : SourceData.Animations)
        {
            if (!Clip)
            {
                continue;
            }
            const FString Suffix = ClipSuffix(SourceData, *Clip);
            CAnimation* Existing = FindAnimationToOverwrite(SiblingAssetPath(MeshPath, Suffix));
            if (Existing == nullptr)
            {
                Existing = FindAnimationToOverwrite(SiblingAssetPath(FilePrefix, Suffix));
                NewClipPrefix = Existing != nullptr ? &FilePrefix : NewClipPrefix;
            }
            Matched.Emplace(&Clip, Existing);
        }

        int32 Refreshed = 0;
        int32 Created = 0;
        for (auto& [Clip, Existing] : Matched)
        {
            if (Existing != nullptr)
            {
                AnimCompression::Build(**Clip);
                ReplaceAnimationInPlace(Existing, Move(*Clip), nullptr);
                ++Refreshed;
            }
            else if (bImportAnimations && Skeleton != nullptr)
            {
                const FFixedString Path = SiblingAssetPath(*NewClipPrefix, ClipSuffix(SourceData, **Clip));
                AnimCompression::Build(**Clip);
                CreateAnimationAt(Path, Move(*Clip), Skeleton);
                ++Created;
            }
        }
        if (Refreshed + Created > 0)
        {
            LOG_INFO("Reimport: refreshed {} and created {} clip(s) beside '{}'.", Refreshed, Created, *MeshPath);
        }
    }
}
