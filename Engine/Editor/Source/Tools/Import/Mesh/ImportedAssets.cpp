#include "EditorPCH.h"
#include "ImportedAssets.h"

#include "Assets/AssetEvents.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/Factories/Factory.h"
#include "Core/Object/Package/Package.h"
#include "Core/Progress/SlowTask.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Renderer/SkinnedSurface.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/Import/ImportPaths.h"
#include "Tools/Import/Importer.h"
#include "Tools/Import/SourceScene.h"

namespace Lumina::Import::Mesh
{
    FFixedString PackageFolder(const FFixedString& PackagePath)
    {
        const int32 LastSlash = PackagePath.FindLastOf('/');
        return LastSlash == Constants::kIndexNone ? FFixedString() : PackagePath.Mid(0, LastSlash + 1);
    }

    FFixedString WithoutAssetExtension(const FFixedString& PackagePath)
    {
        constexpr FStringView Extension = ".lasset";
        return VFS::HasExtension(PackagePath, Extension) ? PackagePath.Mid(0, PackagePath.Len() - Extension.Len()) : PackagePath;
    }

    // Clip and skeleton names come from the source file, where a separator would open a folder and a dot reads as the object name, as in a Blender copy named walk.001.
    FFixedString SiblingAssetPath(FStringView Prefix, FStringView Suffix)
    {
        FFixedString Path(Prefix);
        if (!Suffix.IsEmpty())
        {
            Path.Append("_");
            for (char Character : Suffix)
            {
                Path.AppendChar(FStringView("\\/:*?\"<>|.").Find(Character) == Constants::kIndexNone ? Character : '_');
            }
        }
        // The package on disk loses a trailing space or dot, so the export must lose it too or the registry refuses the file.
        return SanitizeObjectName(Path);
    }

    FString ClipSuffix(const FMeshImportData& Data, const FAnimationResource& Clip)
    {
        return Data.Animations.Num() > 1 ? Clip.Name.ToString() : FString("Animation");
    }

    CMesh* FindMeshToOverwrite(const FFixedString& Path, bool bSkinned)
    {
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path);
        CMesh* Mesh = Data != nullptr ? Cast<CMesh>(LoadObject<CObject>(Data->AssetGUID)) : nullptr;
        return Mesh != nullptr && Mesh->IsSkinned() == bSkinned ? Mesh : nullptr;
    }

    CAnimation* FindAnimationToOverwrite(const FFixedString& Path)
    {
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path);
        return Data != nullptr ? Cast<CAnimation>(LoadObject<CObject>(Data->AssetGUID)) : nullptr;
    }

    void SetGeometryKeepingCloth(CMesh& Mesh, TUniquePtr<FMeshResource>&& NewResource)
    {
        // Painted before it is handed over, since a mesh that is being drawn takes its new geometry some frames later.
        const FMeshResource* Old = Mesh.TryGetMeshResource();
        if (Old != nullptr && !Old->Cloth.IsEmpty())
        {
            const FSkinnedSurface Before(*Old);
            FClothMap    Moved;
            const uint32 NumLost = Moved.Transfer(Before, Old->Cloth, FSkinnedSurface(*NewResource));
            PaintCloth(*NewResource, Move(Moved));
            if (NumLost != 0u)
            {
                LOG_WARN("{} of the {} cloth points painted on '{}' are not on its new shape, so check its Cloth tab.", NumLost, Before.NumPoints(), Mesh.GetName());
            }
        }
        Mesh.SetMeshResource(Move(NewResource));
    }

    void ReplaceMeshInPlace(CMesh* Existing, TUniquePtr<FMeshResource>&& NewResource, CSkeleton* BoneOrder, bool bMoveSkeleton,
                            CMaterialInterface* OverrideMaterial, FSlotMaterials&& Generated, const FFixedString& MaterialsDir, CImporter* Importer, const FImportRequest& Request)
    {
        MainThread::Enqueue([Existing = TStrongObjectPtr<CMesh>(Existing), NewResource = Move(NewResource),
                             BoneOrder = TStrongObjectPtr<CSkeleton>(BoneOrder), bMoveSkeleton,
                             Override = TStrongObjectPtr<CMaterialInterface>(OverrideMaterial),
                             Owner = TStrongObjectPtr<CImporter>(Importer), Request,
                             Generated = Move(Generated), MaterialsDir]() mutable
        {
            if (!Existing.IsValid())
            {
                return;
            }

            NewResource->Name = Existing->GetName();
            FSlotMaterials Materials;
            if (Override.IsValid())
            {
                Materials.SetNum(CountMaterialSlots(*NewResource), Override);
            }
            else
            {
                Materials = RemapMaterialSlots(Existing->GetMeshResource(), Existing->Materials, *NewResource);
                AdoptGeneratedMaterials(Materials, Generated, MaterialsDir);
            }
            Existing->Materials = Move(Materials);

            SetGeometryKeepingCloth(*Existing, Move(NewResource));
            if (CSkeletalMesh* Skinned = Cast<CSkeletalMesh>(Existing.Get()); Skinned != nullptr && BoneOrder.IsValid())
            {
                if (bMoveSkeleton || !Skinned->Skeleton.IsValid())
                {
                    Skinned->Skeleton = BoneOrder;
                }
                Skinned->SetJointIndicesSkeleton(BoneOrder.Get());
            }
            Existing->SourcePath = FString(*Request.SourcePath);
            Owner->PrepareImportedAsset(Existing.Get(), Request);
            SaveReplacedAsset(Existing.Get());
        });
    }

    void ReplaceAnimationInPlace(CAnimation* Existing, TUniquePtr<FAnimationResource>&& NewClip, CSkeleton* NewSkeleton)
    {
        MainThread::Enqueue([Existing = TStrongObjectPtr<CAnimation>(Existing), NewClip = Move(NewClip),
                             NewSkeleton = TStrongObjectPtr<CSkeleton>(NewSkeleton)]() mutable
        {
            if (!Existing.IsValid())
            {
                return;
            }

            // Notifies, curves and the sync lane are authored in the editor, and no source file carries them.
            if (const FAnimationResource* OldClip = Existing->GetAnimationResource())
            {
                NewClip->Notifies      = OldClip->Notifies;
                NewClip->NotifyStates  = OldClip->NotifyStates;
                NewClip->NotifyTracks  = OldClip->NotifyTracks;
                NewClip->SyncTrackName = OldClip->SyncTrackName;
                if (NewClip->Curves.IsEmpty())
                {
                    NewClip->Curves = OldClip->Curves;
                }
            }

            Existing->SetAnimationResource(Move(NewClip));
            if (NewSkeleton != nullptr)
            {
                Existing->Skeleton = NewSkeleton;
            }
            SaveReplacedAsset(Existing.Get());
        });
    }

    void CreateAnimationAt(const FFixedString& Path, TUniquePtr<FAnimationResource>&& Clip, CSkeleton* Skeleton)
    {
        MainThread::Enqueue([Path, Clip = Move(Clip), Skeleton = TStrongObjectPtr<CSkeleton>(Skeleton)]() mutable
        {
            TStrongObjectPtr<CAnimation> Animation = CFactory::CreateNewOf<CAnimation>(Path);
            if (Animation == nullptr)
            {
                LOG_ERROR("[Import] Could not create the clip '{}'.", *Path);
                return;
            }
            Animation->SetAnimationResource(Move(Clip));
            Animation->Skeleton = Skeleton;
            SaveReplacedAsset(Animation.Get());
        });
    }

    void SaveReplacedAsset(CAsset* Asset)
    {
        CPackage* Package = Asset->GetPackage();
        if (Package == nullptr || !CPackage::SavePackage(Package, Package->GetPackagePath()))
        {
            LOG_ERROR("[Import] Updated '{}' in memory but could not save it.", Asset->GetName());
        }
        else
        {
            FAssetRegistry::Get().AssetSaved(Asset);
        }
        AssetEvents::BroadcastAssetDataChanged(Asset);
    }

    // A recooked texture already has a package and registry entry, so only a created one is released when its save fails.
    void SaveImportedObjects(const TVector<TStrongObjectPtr<CObject>>& Objects, bool bCreated, FImportResult& OutResult,
                             FScopedSlowTask* Progress, float Budget)
    {
        const float SaveStep = Budget / (float)Math::Max<size_t>(1, Objects.Num());
        for (const TStrongObjectPtr<CObject>& Saved : Objects)
        {
            CObject* Object = Saved.Get();
            if (Object == nullptr)
            {
                continue;
            }
            CPackage* Package = Object->GetPackage();
            if (CPackage::SavePackage(Package, Package->GetPackagePath()))
            {
                // A generated material node graph rides in its master's package without being a browsable asset.
                if (Object->IsAsset() && bCreated)
                {
                    FAssetRegistry::Get().AssetCreated(Object);
                }
                else if (Object->IsAsset())
                {
                    FAssetRegistry::Get().AssetSaved(Object);
                    AssetEvents::BroadcastAssetDataChanged(Object);
                }
            }
            else
            {
                OutResult.Error += (OutResult.Error.IsEmpty() ? "Could not save " : ", ") + FString(*Package->GetPackagePath());
                if (bCreated)
                {
                    OutResult.UnsavedPackages.Add(Package);
                }
            }

            // Saved means the file now owns the name, and a failure should free it for the next attempt.
            if (bCreated)
            {
                PathReservations::Release(Package->GetPackagePath());
            }

            if (Progress)
            {
                Progress->EnterProgressFrame(SaveStep);
            }
        }
        if (Objects.IsEmpty() && Progress)
        {
            Progress->EnterProgressFrame(Budget);
        }
    }
}
