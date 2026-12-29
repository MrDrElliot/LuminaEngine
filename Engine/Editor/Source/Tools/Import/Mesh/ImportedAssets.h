#pragma once

#include "MaterialSlots.h"
#include "Memory/SmartPtr.h"

namespace Lumina
{
    class CAnimation;
    class CAsset;
    class CImporter;
    class CMesh;
    class CObject;
    class CSkeleton;
    class FScopedSlowTask;
    struct FAnimationResource;
    struct FImportRequest;
    struct FImportResult;
}

// Naming, replacing and saving the assets a mesh import makes. Whatever swaps a live asset does so on the main thread.
namespace Lumina::Import::Mesh
{
    struct FMeshImportData;

    // Everything up to and including the last slash.
    FFixedString PackageFolder(const FFixedString& PackagePath);
    FFixedString WithoutAssetExtension(const FFixedString& PackagePath);

    // The path of an asset named after the import's own, as Prefix_Suffix.
    FFixedString SiblingAssetPath(FStringView Prefix, FStringView Suffix);
    FString ClipSuffix(const FMeshImportData& Data, const FAnimationResource& Clip);

    // Importing over an existing asset replaces it in place, so its GUID and every reference to it survive.
    CMesh* FindMeshToOverwrite(const FFixedString& Path, bool bSkinned);
    CAnimation* FindAnimationToOverwrite(const FFixedString& Path);

    // No source file carries cloth, so what was painted moves to wherever the new shape is the same.
    void SetGeometryKeepingCloth(CMesh& Mesh, TUniquePtr<FMeshResource>&& NewResource);

    // BoneOrder is whose bones NewResource counts, and without OverrideMaterial the slots keep what was assigned by hand and take Generated elsewhere.
    void ReplaceMeshInPlace(CMesh* Existing, TUniquePtr<FMeshResource>&& NewResource, CSkeleton* BoneOrder, bool bMoveSkeleton,
                            CMaterialInterface* OverrideMaterial, FSlotMaterials&& Generated, const FFixedString& MaterialsDir, CImporter* Importer, const FImportRequest& Request);

    // Keeps the notifies authored on the old clip, and its skeleton unless NewSkeleton names another.
    void ReplaceAnimationInPlace(CAnimation* Existing, TUniquePtr<FAnimationResource>&& NewClip, CSkeleton* NewSkeleton);

    void CreateAnimationAt(const FFixedString& Path, TUniquePtr<FAnimationResource>&& Clip, CSkeleton* Skeleton);

    // Open editors hold pointers into data that was just replaced, so they hear about it last.
    void SaveReplacedAsset(CAsset* Asset);

    void SaveImportedObjects(const TVector<TStrongObjectPtr<CObject>>& Objects, bool bCreated, FImportResult& OutResult,
                             FScopedSlowTask* Progress = nullptr, float Budget = 0.0f);
}
