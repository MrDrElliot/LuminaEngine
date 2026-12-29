#include "EditorPCH.h"
#include "Tools/Import/ImportPaths.h"
#include "EditorAssetActions.h"

#include "EditorToolContext.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Animation/Montage/AnimationMontage.h"
#include "Assets/AssetTypes/GeometryCollection/GeometryCollection.h"
#include "Assets/AssetTypes/Material/Material.h"
#include "Assets/AssetTypes/Material/MaterialInstance.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Assets/Factories/Factory.h"
#include "Assets/Factories/AnimationMontageFactory/AnimationMontageFactory.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/Package/Package.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/AssetEditors/MeshEditor/ClothPaintOps.h"
#include "World/World.h"

namespace Lumina
{
    FAssetActionRegistry& FAssetActionRegistry::Get()
    {
        static FAssetActionRegistry Instance;
        return Instance;
    }

    void FAssetActionRegistry::RegisterAction(CClass* AssetClass, FAssetAction Action)
    {
        if (AssetClass == nullptr || Action.Execute == nullptr)
        {
            return;
        }

        Actions[AssetClass].Add(Move(Action));
    }

    void FAssetActionRegistry::GatherActions(CClass* AssetClass, TVector<const FAssetAction*>& Out) const
    {
        // Accumulates rather than stopping at the first match, since an asset can contribute at several levels.
        for (CClass* Class = AssetClass; Class != nullptr; Class = Class->GetSuperClass())
        {
            const auto Itr = Actions.Find(Class);
            if (Itr == nullptr)
            {
                continue;
            }

            for (const FAssetAction& Action : (*Itr))
            {
                Out.Add(&Action);
            }
        }
    }

    FFixedString MakeSiblingAssetPath(FStringView SourceVirtualPath, const char* Suffix)
    {
        const FStringView NoExt  = VFS::RemoveExtension(SourceVirtualPath);
        const FStringView Parent = VFS::Parent(NoExt);
        const FStringView Base   = VFS::FileName(NoExt);

        FFixedString Name(Base.GetData(), Base.Len());
        Name.Append(Suffix);

        // Free of loaded packages and in-flight imports as well as files, since CreatePackage refuses all three.
        FFixedString Path = Import::PathReservations::FindFree(Paths::Combine(Parent, Name));
        if (!Path.IsEmpty())
        {
            CPackage::AddPackageExt(Path);
        }
        return Path;
    }

    TStrongObjectPtr<CObject> DuplicateAssetPackage(CObject* PrimaryAsset, FStringView DestPath)
    {
        CPackage* SourcePackage = PrimaryAsset != nullptr ? PrimaryAsset->GetPackage() : nullptr;
        if (SourcePackage == nullptr)
        {
            return nullptr;
        }

        // FullyLoad is what the saver uses, since a lazily-loaded sibling export is missed otherwise.
        if (!SourcePackage->FullyLoad())
        {
            return nullptr;
        }

        TVector<CObject*> SourceObjects;
        SourceObjects.Reserve(SourcePackage->ExportTable.Num());
        for (const FObjectExport& Export : SourcePackage->ExportTable)
        {
            if (CObject* Object = Export.Object.Get())
            {
                SourceObjects.Add(Object);
            }
        }

        if (SourceObjects.IsEmpty())
        {
            return nullptr;
        }

        CPackage* DestPackage = CPackage::CreatePackage(DestPath);
        if (DestPackage == nullptr)
        {
            return nullptr;
        }

        // The primary object shares its package's name, while sub-objects are found by name instead.
        const FName DestAssetName(VFS::FileName(DestPath, /*bRemoveExtension*/ true));
        const THashMap<CObject*, CObject*> Remap = CopyObjectsInto(SourceObjects, DestPackage, [&](CObject* Source)
        {
            return Source == PrimaryAsset ? DestAssetName : Source->GetName();
        });
        // Taken before the save, which releases what the package held for it.
        const TStrongObjectPtr<CObject> Copy(Remap.IsEmpty() ? nullptr : Remap.FindChecked(PrimaryAsset));

        // The copy's entities are new entities, so its save writes them under new ids into its own entity files.
        if (CWorld* World = Cast<CWorld>(Copy.Get()))
        {
            World->AssignNewEntityGuids();
        }

        if (Copy == nullptr || !CPackage::SavePackage(DestPackage, DestPath))
        {
            CFactory::DiscardNewPackage(DestPackage);
            return nullptr;
        }

        return Copy;
    }

    TStrongObjectPtr<CObject> DuplicateAsset(FStringView SourcePath, FFixedString& OutPath)
    {
        const FAssetDataPtr Data   = FAssetRegistry::Get().GetAssetByPath(SourcePath);
        CObject*          Source = Data != nullptr ? LoadObject<CObject>(Data->AssetGUID) : nullptr;
        if (Source == nullptr)
        {
            return nullptr;
        }

        // A material keeps its node graph as a second export, so the whole package is copied and rewritten.
        OutPath = MakeSiblingAssetPath(SourcePath, "_Copy");
        TStrongObjectPtr<CObject> Copy = DuplicateAssetPackage(Source, FStringView(*OutPath, OutPath.Len()));
        if (Copy != nullptr)
        {
            FAssetRegistry::Get().AssetCreated(Copy.Get());
        }
        return Copy;
    }

    THashMap<CObject*, CObject*> CopyObjectsInto(TSpan<CObject* const> Sources, CPackage* Dest, const TFunction<FName(CObject*)>& NameFor)
    {
        // Pass 1 constructs every copy first, so pass 2 can resolve a reference to any sibling.
        THashMap<CObject*, CObject*> Remap;
        Remap.Reserve(Sources.Num());

        for (CObject* Source : Sources)
        {
            TStrongObjectPtr<CObject> Copy = NewObject(Source->GetClass(), Dest, NameFor(Source), FGuid::New(), OF_Public);
            if (Copy == nullptr)
            {
                return {};
            }

            // The saver rebuilds ExportTable, so being outered to Dest is what makes a copy an export.
            Dest->HoldUnsaved(Copy.Get());
            Remap.TryAdd(Source, Copy.Get());
        }

        // Copying reflected properties alone loses state a class serializes by hand, such as a mesh resource.
        for (CObject* Source : Sources)
        {
            CObject* Copy = Remap[Source];

            TVector<uint8> Bytes;
            {
                FMemoryWriter Writer(Bytes);
                FObjectProxyArchiver Proxy(Writer, true);
                Source->Serialize(Proxy);
            }
            {
                FMemoryReader Reader(Bytes);
                FObjectRemapArchiver Proxy(Reader, Remap);
                Copy->Serialize(Proxy);
            }
        }

        // A PostLoad that reaches for a sibling needs the whole set present and remapped first.
        for (CObject* Source : Sources)
        {
            Remap[Source]->PostLoad();
        }
        return Remap;
    }

    bool KeepNewAsset(const FAssetActionContext& Context, CObject* Asset, const FFixedString& Path)
    {
        if (!CPackage::SavePackage(Asset->GetPackage(), Path))
        {
            ImGuiX::Notifications::NotifyError("Failed to save '{0}'.", Path);
            CFactory::DiscardNew(Asset);
            return false;
        }

        // Without this the asset exists on disk but not in the registry, so nothing can find it.
        FAssetRegistry::Get().AssetCreated(Asset);
        const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(FStringView(*Path, Path.Len()));
        if (Context.ToolContext != nullptr && Data != nullptr)
        {
            Context.ToolContext->OpenAssetEditor(Data->AssetGUID);
        }
        return true;
    }

    namespace
    {
        void CreateMaterialInstanceFrom(const FAssetActionContext& Context)
        {
            // The interface, since instancing an instance just parents to it and inherits everything.
            CMaterialInterface* Parent = Cast<CMaterialInterface>(LoadObject<CObject>(Context.Asset->AssetGUID));
            if (Parent == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Could not load '{0}' to instance it.", Context.Asset->Path);
                return;
            }

            const FFixedString NewPath = MakeSiblingAssetPath(
                FStringView(*Context.Asset->Path, Context.Asset->Path.Len()), "_Inst");

            const TStrongObjectPtr<CMaterialInstance> Instance(CFactory::CreateNewOf<CMaterialInstance>(NewPath));
            if (!Instance)
            {
                ImGuiX::Notifications::NotifyError("Failed to create a material instance at '{0}'.", NewPath);
                return;
            }

            // Through the setter so instancing at the depth limit is rejected rather than silently allowed.
            if (!Instance->SetParentMaterial(Parent))
            {
                ImGuiX::Notifications::NotifyError("'{0}' cannot be instanced any deeper.", Context.Asset->AssetName);
                CFactory::DiscardNew(Instance.Get());
                return;
            }

            // Populates Parameters so the instance is editable immediately rather than only after a reload.
            Instance->PostLoad();

            if (KeepNewAsset(Context, Instance.Get(), NewPath))
            {
                ImGuiX::Notifications::NotifySuccess("Created '{0}'.", NewPath);
            }
        }

        void CreateMontageFrom(const FAssetActionContext& Context)
        {
            CAnimation* Clip = Cast<CAnimation>(LoadObject<CObject>(Context.Asset->AssetGUID));
            if (Clip == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Could not load '{0}' to build a montage from it.", Context.Asset->Path);
                return;
            }

            const FFixedString NewPath = MakeSiblingAssetPath(
                FStringView(*Context.Asset->Path, Context.Asset->Path.Len()), "_Montage");

            const TStrongObjectPtr<CAnimationMontage> Montage(CFactory::CreateNewOf<CAnimationMontage>(NewPath));
            if (!Montage)
            {
                ImGuiX::Notifications::NotifyError("Failed to create a montage at '{0}'.", NewPath);
                return;
            }

            CAnimationMontageFactory::InitializeMontage(*Montage, Clip->Skeleton.Get(), Clip);

            if (KeepNewAsset(Context, Montage.Get(), NewPath))
            {
                ImGuiX::Notifications::NotifySuccess("Created '{0}'.", NewPath);
            }
        }

        void CreateGeometryCollectionFrom(const FAssetActionContext& Context)
        {
            CStaticMesh* Mesh = Cast<CStaticMesh>(LoadObject<CObject>(Context.Asset->AssetGUID));
            if (Mesh == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Could not load '{0}' to fracture it.", Context.Asset->Path);
                return;
            }

            const FFixedString NewPath = MakeSiblingAssetPath(
                FStringView(*Context.Asset->Path, Context.Asset->Path.Len()), "_Fractured");

            const TStrongObjectPtr<CGeometryCollection> Collection(CFactory::CreateNewOf<CGeometryCollection>(NewPath));
            if (!Collection)
            {
                ImGuiX::Notifications::NotifyError("Failed to create a geometry collection at '{0}'.", NewPath);
                return;
            }

            Collection->SourceMesh = Mesh;
            Collection->Rebuild();

            if (KeepNewAsset(Context, Collection.Get(), NewPath))
            {
                ImGuiX::Notifications::NotifySuccess("Created '{0}' with {1} pieces.", NewPath, Collection->GetNumPieces());
            }
        }

        void CreateClothMeshFrom(const FAssetActionContext& Context)
        {
            const FStringView  SourcePath(*Context.Asset->Path, Context.Asset->Path.Len());
            const FFixedString SkeletonPath = MakeSiblingAssetPath(SourcePath, "_ClothSkeleton");
            const FFixedString NewPath      = MakeSiblingAssetPath(SourcePath, "_Cloth");

            const CStaticMesh* Source = Cast<CStaticMesh>(LoadObject<CObject>(Context.Asset->AssetGUID));
            const TStrongObjectPtr<CSkeleton>     Skeleton(CFactory::CreateNewOf<CSkeleton>(SkeletonPath));
            const TStrongObjectPtr<CSkeletalMesh> Cloth(CFactory::CreateNewOf<CSkeletalMesh>(NewPath));
            if (Source == nullptr || !Skeleton || !Cloth || !ClothOps::BuildClothMesh(*Source, *Cloth, *Skeleton))
            {
                ImGuiX::Notifications::NotifyError("Could not make cloth of '{0}'.", Context.Asset->Path);
                for (CObject* Made : { static_cast<CObject*>(Cloth.Get()), static_cast<CObject*>(Skeleton.Get()) })
                {
                    if (Made != nullptr)
                    {
                        CFactory::DiscardNew(Made);
                    }
                }
                return;
            }

            const FAssetActionContext Unopened{ .Asset = Context.Asset };
            if (KeepNewAsset(Unopened, Skeleton.Get(), SkeletonPath) && KeepNewAsset(Context, Cloth.Get(), NewPath))
            {
                ImGuiX::Notifications::NotifySuccess("Created '{0}'. Its Cloth tab sets what it hangs from.", NewPath);
            }
        }

        void BrowseToParentMaterial(const FAssetActionContext& Context)
        {
            CMaterialInstance* Instance = Cast<CMaterialInstance>(LoadObject<CObject>(Context.Asset->AssetGUID));
            if (Instance == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Could not load '{0}'.", Context.Asset->Path);
                return;
            }

            // Held as the interface, so instance-of-instance would follow the chain without changing this.
            CMaterialInterface* Parent = Instance->Material.Get();
            if (Parent == nullptr || Parent->GetPackage() == nullptr)
            {
                // Not an error, since an instance with no parent yet is a legitimate if useless state.
                ImGuiX::Notifications::NotifyWarning("'{0}' has no parent material.", Context.Asset->AssetName);
                return;
            }

            if (Context.ToolContext != nullptr)
            {
                const FString PackageName = Parent->GetPackage()->GetName().ToString();
                Context.ToolContext->BrowseToAsset(FStringView(*PackageName, PackageName.Len()));
            }
        }
    }

    void RegisterBuiltinAssetActions()
    {
        FAssetActionRegistry& Registry = FAssetActionRegistry::Get();

        // On the interface, so an instance can be instanced too and the child simply inherits its values.
        Registry.RegisterAction(CMaterialInterface::StaticClass(), FAssetAction
        {
            .Label   = LE_ICON_CONTENT_DUPLICATE " Create Material Instance",
            .Execute = &CreateMaterialInstanceFrom,
        });

        Registry.RegisterAction(CAnimation::StaticClass(), FAssetAction
        {
            .Label   = LE_ICON_ANIMATION " Create Animation Montage",
            .Execute = &CreateMontageFrom,
        });

        Registry.RegisterAction(CStaticMesh::StaticClass(), FAssetAction
        {
            .Label   = LE_ICON_HAMMER " Create Geometry Collection",
            .Execute = &CreateGeometryCollectionFrom,
        });

        Registry.RegisterAction(CStaticMesh::StaticClass(), FAssetAction
        {
            .Label   = LE_ICON_HANGER " Create Cloth Mesh",
            .Execute = &CreateClothMeshFrom,
        });

        // Answering whether it has a parent means loading it, and the menu redraws every frame.
        Registry.RegisterAction(CMaterialInstance::StaticClass(), FAssetAction
        {
            .Label   = LE_ICON_ARROW_UP_BOLD_BOX " Browse to Parent Material",
            .Execute = &BrowseToParentMaterial,
        });
    }
}
