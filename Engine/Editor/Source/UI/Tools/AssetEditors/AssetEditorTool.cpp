#include "Containers/StringFormat.h"
#include "AssetEditorTool.h"
#include "Assets/Asset.h"
#include "Assets/AssetTypes/Material/MaterialInterface.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "UI/Tools/EditorToolContext.h"
#include "Core/CoreEditorDelegates.h"
#include "Assets/AssetEvents.h"
#include "Core/Object/Package/Package.h"
#include "GUID/GUID.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/Transactions/ObjectSnapshotCommand.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include "Core/Object/Cast.h"
#include "World/Scene/RenderScene/MeshResolveCache.h"


namespace Lumina
{
    FAssetEditorTool::FAssetEditorTool(IEditorToolContext* Context, const FString& AssetName, CObject* InAsset, CWorld* InWorld)
        : FEditorTool(Context, AssetName, InWorld)
        , bAssetLoadBroadcasted(false)
        , bOpenedOnAsset(InAsset != nullptr)
    {
        Asset = InAsset;
        if (InAsset != nullptr)
        {
            if (CPackage* Package = InAsset->GetPackage())
            {
                AssetVirtualPath = Package->GetPackagePath();
            }

            PropertyTable.SetObject(InAsset, InAsset->GetClass());
            PropertyTable.MarkDirty();

            // Property edits bypass the setters that invalidate the mesh resolve cache, so this one place covers them all.
            PropertyTable.SetPostEditCallback([this](const FPropertyChangedEvent&) { NotifyAssetDataChanged(); });

            SetupPropertyUndo();
            SetupAutoAssetUndo();
        }

        // Here rather than in OnInitialize, which every asset editor overrides without calling the base.
        SubscribeToAssetDataChanges();
        SetupExtensionsTable();
    }

    FAssetEditorTool::FAssetEditorTool(IEditorToolContext* Context, const FString& DisplayName)
        : FAssetEditorTool(Context, DisplayName, nullptr, nullptr)
    {
    }

    void FAssetEditorTool::OnInitialize()
    {
    }

    void FAssetEditorTool::VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        FEditorTool::VisitObjectReferences(Func);

        // Cached before the visit can null the asset, so a lost asset still names its path.
        (void)GetAssetVirtualPath();
        Asset = Func(Asset.Get());
    }

    bool FAssetEditorTool::IsUnsavedDocument()
    {
        return Asset.IsValid() && Asset->GetPackage() != nullptr && Asset->GetPackage()->IsDirty();
    }

    void FAssetEditorTool::DiscardUnsavedEdits()
    {
        // A clean package lets go of the exports it kept for the save, so once this tab releases the asset it reloads from the file.
        if (Asset.IsValid() && Asset->GetPackage() != nullptr)
        {
            Asset->GetPackage()->ClearDirty();
        }
    }

    void FAssetEditorTool::NotifyAssetDataChanged()
    {
        if (!Asset.IsValid())
        {
            return;
        }

        if (CPackage* Package = Asset->GetPackage())
        {
            Package->MarkDirty();
        }

        // Meshes and materials are interned into the resolve cache by pointer, so an in-place edit needs the epoch bumped to show.
        if (Asset->IsA<CMesh>() || Asset->IsA<CMaterialInterface>())
        {
            FMeshResolveCache::BumpEpoch();
        }
    }

    void FAssetEditorTool::SubscribeToAssetDataChanges()
    {
        // Every open tool hears every change, which is the point, but the base only acts on its own.
        AssetDataChangedHandle = AssetEvents::OnAssetDataChanged().AddLambda([this](CObject* Changed)
        {
            if (Changed != nullptr && Changed == Asset.Get())
            {
                OnAssetDataChangedExternally();
            }
        });
    }

    void FAssetEditorTool::UnsubscribeFromAssetDataChanges()
    {
        if (AssetDataChangedHandle.IsValid())
        {
            AssetEvents::OnAssetDataChanged().Remove(AssetDataChangedHandle);
            AssetDataChangedHandle = {};
        }
    }

    void FAssetEditorTool::OnAssetDataChangedExternally()
    {
        if (!Asset.IsValid())
        {
            return;
        }

        // A reimport can change the reflected shape, so SetObject rebuilds rows and handles both.
        PropertyTable.SetObject(Asset.Get(), Asset->GetClass());
        PropertyTable.MarkDirty();
        ExtensionsTable.MarkDirty();
        bAssetUndoImageStale = true;
    }

    void FAssetEditorTool::DrawGizmoOperationCombo(EGizmoOperation& InOutOperation)
    {
        if (!ImGui::BeginCombo("##GizmoOp", ToString(InOutOperation)))
        {
            return;
        }
        for (EGizmoOperation Operation : { EGizmoOperation::Translate, EGizmoOperation::Rotate, EGizmoOperation::Scale })
        {
            if (ImGui::Selectable(ToString(Operation), Operation == InOutOperation))
            {
                InOutOperation = Operation;
            }
        }
        ImGui::EndCombo();
    }

    void FAssetEditorTool::SetupPropertyUndo()
    {
        WirePropertyTableUndo(PropertyTable);
    }

    void FAssetEditorTool::BeginAssetTransaction(FName Name)
    {
        FTransactionManager& Manager = GetTransactionManager();
        Manager.BeginTransaction(Name);
        Manager.Record(MakeUnique<FObjectSnapshotCommand>(Asset.Get(), Name));
    }

    void FAssetEditorTool::EndAssetTransaction()
    {
        // The command captures its after-image here and drops itself if nothing changed.
        GetTransactionManager().CommitTransaction();
    }

    void FAssetEditorTool::WirePropertyTableUndo(FPropertyTable& Table)
    {
        // The table often shows a graph node or another sub-object, so the snapshot follows what it shows.
        Table.SetStartEditCallback([this, &Table](const FPropertyChangedEvent& Event)
        {
            const CStruct* Type = Table.GetType();
            CObject* Edited = Type != nullptr && Type->IsA<CClass>() ? static_cast<CObject*>(Table.GetObject()) : Asset.Get();
            if (Edited == nullptr)
            {
                return;
            }

            // A node's graph records it, so the canvas and the panel never make two steps of one change.
            CEdGraphNode* Node = Cast<CEdGraphNode>(Edited);
            CEdNodeGraph* Graph = Node != nullptr ? Node->GetOwningGraph() : nullptr;
            if (Graph != nullptr && Graph->GetTransactionManager() == &GetTransactionManager())
            {
                PropertyEditGraph = Graph;
                Graph->BeginLongEdit();
                return;
            }

            FTransactionManager& Manager = GetTransactionManager();
            Manager.BeginTransaction(Event.PropertyName);
            Manager.Record(MakeUnique<FObjectSnapshotCommand>(Edited, Event.PropertyName));
        });

        // On edit end, commit, and the command self-drops if nothing actually changed.
        Table.SetFinishEditCallback([this](const FPropertyChangedEvent& Event)
        {
            if (CEdNodeGraph* Graph = PropertyEditGraph.Get())
            {
                PropertyEditGraph = nullptr;
                Graph->NotifyContentChanged();
                Graph->EndLongEdit(Event.PropertyName);
            }
            else
            {
                GetTransactionManager().CommitTransaction();
            }

            // After the commit, so a tool's response is its own transaction rather than joining the edit's.
            OnPropertyEditFinished(Event);
        });
    }

    void FAssetEditorTool::OnExternalPropertyEdit(CObject* Object, FProperty* Property)
    {
        if (Object == nullptr || Object != Asset.Get() || Property == nullptr)
        {
            return;
        }

        FPropertyChangedEvent Event{ Object->GetClass(), Property, Property->GetPropertyName() };
        Event.bIsCommit = true;
        OnPropertyEditFinished(Event);
    }

    void FAssetEditorTool::SerializeAssetForUndo(FArchive& Ar, CObject* InAsset)
    {
        InAsset->GetClass()->SerializeProperties(Ar, InAsset);
    }

    void FAssetEditorTool::SetupExtensionsTable()
    {
        ExtensionsTable.SetShowSearchBar(false);

        // Only the extensions are snapshot, so an edit on a world never images its whole entity registry.
        ExtensionsTable.SetStartEditCallback([this](const FPropertyChangedEvent& Event)
        {
            CObject* Target = static_cast<CObject*>(ExtensionsTable.GetObject());
            FTransactionManager& Manager = GetTransactionManager();
            Manager.BeginTransaction(Event.PropertyName);
            Manager.Record(MakeUnique<FObjectSnapshotCommand>(Target, Event.PropertyName, [](FArchive& Ar, CObject* Object)
            {
                CAsset::StaticClass()->SerializeProperties(Ar, Object);
            }));
        });
        ExtensionsTable.SetFinishEditCallback([this](const FPropertyChangedEvent&) { GetTransactionManager().CommitTransaction(); });
        ExtensionsTable.SetPostEditCallback([this](const FPropertyChangedEvent&)
        {
            if (CPackage* Package = static_cast<CObject*>(ExtensionsTable.GetObject())->GetPackage())
            {
                Package->MarkDirty();
            }
        });
    }

    void FAssetEditorTool::DrawAssetExtensions(CObject* Target)
    {
        CAsset* Extended = Cast<CAsset>(Target);
        if (Extended == nullptr)
        {
            return;
        }
        if (ExtensionsTable.GetObject() != Extended)
        {
            ExtensionsTable.SetObject(Extended, CAsset::StaticClass());
        }
        ExtensionsTable.DrawTree();
    }

    void FAssetEditorTool::CreateAssetExtensionsWindow()
    {
        CreateToolWindow(AssetExtensionsWindowName, [this](bool /*bFocused*/) { DrawAssetExtensions(Asset.Get()); });
    }

    FObjectSnapshotCommand::FSerializer FAssetEditorTool::MakeAssetUndoSerializer()
    {
        return [this](FArchive& Ar, CObject* InAsset) { SerializeAssetForUndo(Ar, InAsset); };
    }

    void FAssetEditorTool::SetupAutoAssetUndo()
    {
        FTransactionManager& Manager = GetTransactionManager();
        Manager.OnCommitted = [this]() { bAssetUndoImageStale = true; };
        Manager.OnPostApply = [this]()
        {
            bAssetUndoImageStale = true;
            OnPostUndoRedo();
        };
    }

    void FAssetEditorTool::CommitUntrackedAssetEdits()
    {
        if (bAutoAssetUndoOff || !Asset.IsValid() || Asset->GetPackage() == nullptr)
        {
            return;
        }

        if (!WantsAutomaticAssetUndo())
        {
            bAutoAssetUndoOff = true;
            return;
        }

        FTransactionManager& Manager = GetTransactionManager();
        const uint32 Generation = Asset->GetPackage()->GetEditGeneration();

        if (bAssetUndoImageStale)
        {
            if (Manager.IsRecording())
            {
                return;
            }
            FObjectSnapshotCommand::Capture(Asset.Get(), AssetUndoImage, MakeAssetUndoSerializer());
            AssetUndoReferenced.Reset();
            FObjectSnapshotCommand::CollectReferenced(Asset.Get(), AssetUndoReferenced);
            AssetUndoGeneration = Generation;
            bAssetUndoImageStale = false;
            return;
        }

        if (Generation == AssetUndoGeneration)
        {
            return;
        }

        // A drag or a field being typed into is one step, taken when it ends.
        if (Manager.IsRecording() || ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive())
        {
            return;
        }

        TVector<uint8> Current;
        FObjectSnapshotCommand::Capture(Asset.Get(), Current, MakeAssetUndoSerializer());
        AssetUndoGeneration = Generation;
        if (Current == AssetUndoImage)
        {
            return;
        }

        // Two images per step of an asset this size would make the history cost more than the asset.
        constexpr SIZE_T MaxAutomaticUndoBytes = 16ull * 1024 * 1024;
        if (static_cast<size_t>(Current.Num()) > MaxAutomaticUndoBytes)
        {
            LOG_WARN("'{}' is too large to snapshot for undo, so edits made outside its details panel are not undoable.", *Asset->GetName());
            bAutoAssetUndoOff = true;
            AssetUndoImage.Reset();
            return;
        }

        const FName Label(*Format("Edit {}", *Asset->GetName()));
        Manager.BeginTransaction(Label);
        Manager.Record(MakeUnique<FObjectSnapshotCommand>(Asset.Get(), Label, Move(AssetUndoImage), Current, MakeAssetUndoSerializer(), Move(AssetUndoReferenced)));
        Manager.CommitTransaction();

        AssetUndoImage = Move(Current);
        AssetUndoReferenced.Reset();
        FObjectSnapshotCommand::CollectReferenced(Asset.Get(), AssetUndoReferenced);
        bAssetUndoImageStale = false;
    }

    CObject* FAssetEditorTool::GetPropertyTableObject() const
    {
        const CStruct* Type = PropertyTable.GetType();
        return Type != nullptr && Type->IsA<CClass>() ? static_cast<CObject*>(PropertyTable.GetObject()) : nullptr;
    }

    void FAssetEditorTool::OnPostUndoRedo()
    {
        // A restore can resize containers the rows were built from, so the table rebuilds rather than trusts them.
        PropertyTable.MarkDirty();
        ExtensionsTable.MarkDirty();

        if (Asset.IsValid() && (Asset->IsA<CMesh>() || Asset->IsA<CMaterialInterface>()))
        {
            FMeshResolveCache::BumpEpoch();
        }
    }

    FAssetEditorTool::~FAssetEditorTool()
    {
        // The handle holds this, so leaving it subscribed means the next broadcast hits freed memory.
        UnsubscribeFromAssetDataChanges();
    }

    void FAssetEditorTool::Deinitialize(const FUpdateContext& UpdateContext)
    {
        UnsubscribeFromAssetDataChanges();

        FEditorTool::Deinitialize(UpdateContext);
    }

    FName FAssetEditorTool::GetToolName() const
    {
        if (Asset != nullptr)
        {
            // ImGui shows the label but hashes the stable GUID, so same-named assets do not merge.
            const FName Name = Asset->GetName();
            if (CachedWindowNameSource != Name)
            {
                CachedWindowNameSource = Name;
                CachedWindowName = *Format("{0} {1}###{2}",
                    GetTitlebarIcon(), *Name, *Asset->GetGUID().ToShortString());
            }
            return CachedWindowName;
        }
        return ToolName;
    }

    void FAssetEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FEditorTool::Update(UpdateContext);

        CommitUntrackedAssetEdits();

        DrawWorldGrid();

        if (!bAssetLoadBroadcasted && Asset != nullptr)
        {
            OnAssetLoadFinished();
            bAssetLoadBroadcasted = true;
        }

        // FEditorUI dispatches Ctrl+S to the focused tool, so handling it here would fire for all of them.
    }

    void FAssetEditorTool::OnSave()
    {
        // A tool editing a raw file such as .rml overrides this to write through the VFS instead.
        if (Asset == nullptr)
        {
            return;
        }

        CPackage* Package = Asset->GetPackage();
        if (Package == nullptr || !Package->IsDirty())
        {
            return;
        }

        if (!ToolContext->ConfirmWritable({ FString(*Package->GetPackagePath()) }, [this] { OnSave(); }))
        {
            return;
        }

        if (ShouldGenerateThumbnailOnSave())
        {
            if (!FThumbnailManager::Get().GenerateThumbnail(Asset.Get(), Package))
            {
                GenerateThumbnail(Package);
            }
        }

        FCoreEditorDelegates::OnAssetPreSave.Broadcast(Asset.Get());

        if (CPackage::SavePackage(Package, Package->GetPackagePath()))
        {
            FAssetRegistry::Get().AssetSaved(Asset.Get());
            FCoreEditorDelegates::OnAssetSaved.Broadcast(Asset.Get());
            ImGuiX::Notifications::NotifySuccess("Successfully saved package: \"{0}\"", *Asset->GetName());
        }
        else
        {
            ImGuiX::Notifications::NotifyError("Failed to save package: \"{0}\"", *Asset->GetName());
        }
    }

    bool FAssetEditorTool::IsAssetEditorTool() const
    {
        return true;
    }

    FFixedString FAssetEditorTool::GetAssetVirtualPath() const
    {
        if (Asset.IsValid())
        {
            if (CPackage* Package = Asset->GetPackage())
            {
                AssetVirtualPath = Package->GetPackagePath();
            }
        }

        return AssetVirtualPath;
    }
}
