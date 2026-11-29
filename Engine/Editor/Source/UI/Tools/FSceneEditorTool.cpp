#include "TaskSystem/ParallelSort.h"
#include "FSceneEditorTool.h"
#include "World/ECS/Registry.h"
#include <algorithm>


#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "EditorToolContext.h"
#include "EditorKeyRouter.h"
#include "Transactions/EntityTransformCommand.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Components/EditorEntityTags.h"
#include "Config/Config.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Input/InputViewport.h"
#include "Renderer/ViewVolume.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/Scene/RenderScene/SceneRenderTypes.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "Animation/SkeletalMeshUtils.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Tools/ComponentVisualizers/ComponentVisualizer.h"
#include "Tools/Dialogs/Dialogs.h"
#include "Tools/PrimitiveManager/PrimitiveManager.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "imgui_internal.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UI/Properties/PropertyEditContexts.h"
#include "World/Entity/Components/AnimationGraphComponent.h"
#include "Scene/SceneOps.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "UI/Tools/EditorAssetDropHandlers.h"
#include "UI/Tools/EditorEntityUtils.h"
#include "UI/Widgets/EntityScriptPicker.h"
#include "FileSystem/FileSystem.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SceneFolderComponent.h"
#include "World/Entity/Components/SingletonEntityComponent.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/EntityUtils.h"
#include "World/World.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/AudioSourceComponent.h"
#include "World/Entity/Components/CharacterControllerComponent.h"
#include "World/Entity/Components/DecalComponent.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/ParticleSystemComponent.h"
#include "World/Entity/Components/PostProcessComponent.h"
#include "World/Entity/Components/ReflectionProbeComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "World/Entity/TransformUtils.h"

namespace Lumina
{
    // Neither subclass uses the inherited PropertyTable, and FEditorTool's ctor only stores World.
    FSceneEditorTool::FSceneEditorTool(IEditorToolContext* Context, const FString& DisplayName, CObject* InAsset, CWorld* InWorld)
        : FAssetEditorTool(Context, DisplayName)
    {
        PickCtx.Broker = MakeShared<FEntityPickBroker>();
        PropertyContext.Provide(&SocketCtx);
        PropertyContext.Provide(&AnimGraphCtx);
        PropertyContext.Provide(&WorldCtx);
        PropertyContext.Provide(&PickCtx);
        Asset = InAsset;
        World = InWorld;
    }

    FSceneEditorTool::FSceneEditorTool(IEditorToolContext* Context, const FString& DisplayName, CWorld* InWorld)
        : FAssetEditorTool(Context, DisplayName)
    {
        PickCtx.Broker = MakeShared<FEntityPickBroker>();
        PropertyContext.Provide(&SocketCtx);
        PropertyContext.Provide(&AnimGraphCtx);
        PropertyContext.Provide(&WorldCtx);
        PropertyContext.Provide(&PickCtx);

        // The editor owns the world's lifetime, so a second owning ref here would corrupt the refcount.
        World = InWorld;
    }

    void FSceneEditorTool::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        Super::OnScriptsReloaded(Reload);
        bDetailsScriptsReloaded = true;
    }

    void FSceneEditorTool::OnSave()
    {
        CommitScene();
        FAssetEditorTool::OnSave();
    }

    void FSceneEditorTool::OnAssetLoadFinished()
    {
        OnSceneLoaded();
    }

    CPackage* FSceneEditorTool::GetScenePackage() const
    {
        return Asset != nullptr ? Asset->GetPackage() : nullptr;
    }

    ECS::FRegistry& FSceneEditorTool::GetSceneRegistry() const
    {
        return GetObservedWorld()->GetEntityRegistry();
    }

    void FSceneEditorTool::MarkSceneDirty()
    {
        if (CPackage* Package = GetScenePackage())
        {
            Package->MarkDirty();
        }
    }

    void FSceneEditorTool::MarkSceneEntitiesDirty(TSpan<const ECS::FEntity> Entities)
    {
        CPackage* Package = GetScenePackage();
        if (Package != nullptr && World != nullptr && Package == World->GetPackage())
        {
            ExternalEntities::MarkChanged(World.Get(), Entities);
        }
        else if (Package != nullptr)
        {
            Package->MarkDirty();
        }
    }

    namespace SceneEditorToolInternal
    {
        // The ops a picked component list entry creates through, resolved by name since the list hands out its reflected struct.
        const FComponentOps* ResolveCreatableComponentOps(const CStruct* Component)
        {
            if (Component == nullptr)
            {
                return nullptr;
            }
            CStruct* ComponentType = SceneOps::ResolveComponentType(FStringView(*Component->GetName()));
            return ComponentType != nullptr ? ComponentType->GetComponentOps() : nullptr;
        }
    }

    namespace SceneEditorToolInternal
    {
        // True for a drag that creates something with no target to act on, which the viewport places as a live preview.
        bool PayloadPlacesEntity(const DragDrop::FPayload& Payload)
        {
            return Payload.Kind == DragDrop::EPayloadKind::NewEntity
                || (Payload.Kind == DragDrop::EPayloadKind::Asset && FEditorAssetDropRegistry::Get().PlacesEntity(Payload.AssetClassName));
        }
    }

    void FSceneEditorTool::AcceptContentBrowserPayload(ECS::FEntity DropTarget, bool bAttachToTarget)
    {
        const DragDrop::FPayload* Peek = DragDrop::PeekPayload();
        if (Peek == nullptr)
        {
            return;
        }

        if (Peek->Kind == DragDrop::EPayloadKind::File)
        {
            FFixedString ScriptPath;
            if (DragDrop::AcceptFile("cs", ScriptPath))
            {
                HandleScriptSourceDrop(FStringView(*ScriptPath, ScriptPath.Len()), DropTarget);
            }
            return;
        }

        if (Peek->Kind == DragDrop::EPayloadKind::NewEntity && DragDrop::IsDelivered())
        {
            HandleNewEntityDrop(*Peek, DropTarget, bAttachToTarget);
            return;
        }

        if (Peek->Kind == DragDrop::EPayloadKind::Asset && DragDrop::IsDelivered())
        {
            HandlePrefabContentDrop(FStringView(*Peek->AssetPath, Peek->AssetPath.Len()), DropTarget, bAttachToTarget);
        }
    }

    bool FSceneEditorTool::DrawViewportDropTarget()
    {
        const DragDrop::FPayload* Peek = DragDrop::PeekPayload();
        const ImRect ViewportRect(ViewportScreenMin, ImVec2(ViewportScreenMin.x + ViewportScreenSize.x, ViewportScreenMin.y + ViewportScreenSize.y));
        if (Peek == nullptr || World == nullptr || !ImGui::BeginDragDropTargetCustom(ViewportRect, ImGui::GetCurrentWindow()->ID))
        {
            // The drag left the viewport or ended elsewhere, so whatever it was showing goes with it.
            DestroyPlacementPreview();
            return false;
        }

        // A drag owns the mouse, so the viewport stops reporting hover and the drop keeps the readback window under the cursor itself.
        uint32 PixelX = 0;
        uint32 PixelY = 0;
        if (ScreenToPickerPixel(ImGui::GetMousePos(), PixelX, PixelY))
        {
            World->GetRenderer()->SetPickerCursor(PixelX, PixelY, true);
        }

        FViewportHit Hit;
        if (!SceneEditorToolInternal::PayloadPlacesEntity(*Peek))
        {
            if (TraceViewportPlacement(ImGui::GetMousePos(), Hit))
            {
                DrawDropPlacementMarker(Hit);
            }
            AcceptContentBrowserPayload(Hit.Entity, /*bAttachToTarget*/ false);
            ImGui::EndDragDropTarget();
            return true;
        }

        // Each drag starts upright at its authored size, keeping only which of the two the wheel was adjusting.
        if (!bPlacementSnapshotRequested)
        {
            bPlacementSnapshotRequested = true;
            PlacementYawDegrees = 0.0f;
            PlacementScale      = 1.0f;
            PlacementWheelCarry = 0.0f;
            World->GetRenderer()->RequestSurfaceSnapshot();
        }

        // The preview waits for the snapshot, which has to be taken before there is anything of its own to cover the scene.
        if (!bPlacementPreviewAttempted && World->GetRenderer()->IsSurfaceSnapshotReady())
        {
            bPlacementPreviewAttempted = true;
            SpawnPlacementPreview(*Peek);
        }

        HandlePlacementInput();
        FTransform Placement = GetCameraSpawnTransform();
        if (TraceViewportPlacement(ImGui::GetMousePos(), Hit, PlacementPreviewEntities))
        {
            Placement = PlaceOnHit(Hit, PlacementPreviewAsset, GetPlacementRotation(), PlacementScale);
            if (World->GetEntityRegistry().IsValid(PlacementPreview))
            {
                World->SetEntityTransform(PlacementPreview, Placement);
            }
            DrawDropPlacementMarker(Hit);
            DrawPlacementAdjustment(Hit);
        }

        // The preview was never transacted, so the release swaps it for the same drop made the undoable way.
        if (DragDrop::IsDelivered())
        {
            const DragDrop::FPayload Payload = *Peek;
            DestroyPlacementPreview();
            if (Payload.Kind == DragDrop::EPayloadKind::NewEntity)
            {
                HandleNewEntityDrop(Payload, ECS::NullEntity, /*bAttachToTarget*/ false, &Placement);
            }
            else
            {
                HandlePrefabContentDrop(FStringView(*Payload.AssetPath, Payload.AssetPath.Len()), ECS::NullEntity, /*bAttachToTarget*/ false, &Placement);
            }
        }

        ImGui::EndDragDropTarget();
        return true;
    }

    void FSceneEditorTool::HandleNewEntityDrop(const DragDrop::FPayload& Payload, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform)
    {
        const FTransform At       = SpawnTransform != nullptr ? *SpawnTransform : GetDropSpawnTransform(Payload.AssetObject);
        ECS::FRegistry&  Registry = World->GetEntityRegistry();

        SpawnEntityTransacted(Payload.EntityName, "Place Entity", [&](ECS::FEntity Created)
        {
            DecorateNewEntity(Payload, Created);
            SceneOps::AddPlacementCollision(Registry, Created);
            if (bAttachToTarget && Registry.IsValid(DropTarget))
            {
                ECS::Utils::ReparentEntity(Registry, Created, DropTarget);
            }
            OnDropSpawnedEntity(Created);
        }, &At);

        OutlinerListView.MarkTreeDirty();
    }

    void FSceneEditorTool::DecorateNewEntity(const DragDrop::FPayload& Payload, ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (const FComponentOps* Ops = SceneEditorToolInternal::ResolveCreatableComponentOps(Payload.ComponentType))
        {
            Ops->EmplaceDefault(Registry, Entity);
        }
        if (CStaticMesh* Mesh = Cast<CStaticMesh>(Payload.AssetObject))
        {
            Registry.Emplace<SStaticMeshComponent>(Entity).SetStaticMesh(Mesh);
        }
    }

    void FSceneEditorTool::SpawnPlacementPreview(const DragDrop::FPayload& Payload)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (Payload.Kind == DragDrop::EPayloadKind::NewEntity)
        {
            PlacementPreview      = World->ConstructEntity(Payload.EntityName, FTransform());
            PlacementPreviewAsset = Payload.AssetObject;
            DecorateNewEntity(Payload, PlacementPreview);
        }
        else if (Payload.Kind == DragDrop::EPayloadKind::Asset && FEditorAssetDropRegistry::Get().PlacesEntity(Payload.AssetClassName))
        {
            PlacementPreviewAsset = LoadDroppedAsset(FStringView(*Payload.AssetPath, Payload.AssetPath.Len()));
            if (PlacementPreviewAsset != nullptr)
            {
                PlacementPreview = FEditorAssetDropRegistry::Get().Drop(World.Get(), PlacementPreviewAsset, FTransform(), ECS::NullEntity, /*bAttachToTarget*/ false);
            }
        }

        if (!Registry.IsValid(PlacementPreview))
        {
            PlacementPreview      = ECS::NullEntity;
            PlacementPreviewAsset = nullptr;
            return;
        }

        // Kept out of the outliner, and read through by the placement trace so it never lands on itself.
        PlacementPreviewEntities.Reset();
        PlacementPreviewEntities.Add(PlacementPreview);
        Registry.GetHierarchy().ForEachDescendant(PlacementPreview, [this](ECS::FEntity Descendant)
        {
            PlacementPreviewEntities.Add(Descendant);
        });
        for (ECS::FEntity Entity : PlacementPreviewEntities)
        {
            Registry.EmplaceOrReplace<FHideInSceneOutliner>(Entity);
        }
        OutlinerListView.MarkTreeDirty();
    }

    FQuat FSceneEditorTool::GetPlacementRotation() const
    {
        return FQuat(Math::Radians(FVector3(0.0f, PlacementYawDegrees, 0.0f)));
    }

    void FSceneEditorTool::HandlePlacementInput()
    {
        const ImGuiIO& IO = ImGui::GetIO();
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            bPlacementScaling   = !bPlacementScaling;
            PlacementWheelCarry = 0.0f;
        }

        PlacementWheelCarry += IO.MouseWheel;
        while (Math::Abs(PlacementWheelCarry) >= 1.0f)
        {
            const float Notch = PlacementWheelCarry > 0.0f ? 1.0f : -1.0f;
            PlacementWheelCarry -= Notch;

            if (bPlacementScaling)
            {
                // Scale steps multiply, so a notch reads the same at a tenth of the size as at ten times it.
                const float Step = IO.KeyCtrl ? 1.25f : 1.05f;
                PlacementScale = Math::Clamp(Notch > 0.0f ? PlacementScale * Step : PlacementScale / Step, 0.01f, 100.0f);
                continue;
            }

            PlacementYawDegrees += Notch * (IO.KeyCtrl ? 15.0f : 1.0f);
            if (PlacementYawDegrees >= 360.0f)
            {
                PlacementYawDegrees -= 360.0f;
            }
            else if (PlacementYawDegrees < 0.0f)
            {
                PlacementYawDegrees += 360.0f;
            }
        }
    }

    void FSceneEditorTool::DrawPlacementAdjustment(const FViewportHit& Hit) const
    {
        IPrimitiveDrawInterface* Draw = World->GetDebugInterface();

        // Sized from the mesh's footprint so the ring sits just outside it, with a floor for things too small to see.
        const CMesh*   Mesh     = Cast<CMesh>(PlacementPreviewAsset);
        const FVector3 Half     = Mesh != nullptr ? (Mesh->GetAABB().Max - Mesh->GetAABB().Min) * 0.5f : FVector3(0.25f);
        const float    Footprint = Math::Max(Math::Sqrt(Half.x * Half.x + Half.z * Half.z) * 1.2f, 0.3f);
        const FVector3 Up(0.0f, 1.0f, 0.0f);
        const FVector3 Center = Hit.Location + Hit.Normal * 0.01f;

        const FVector4 Active = bPlacementScaling ? FVector4(0.45f, 1.0f, 0.55f, 1.0f) : FVector4(1.0f, 0.7f, 0.25f, 1.0f);
        const FVector4 Faint(Active.x, Active.y, Active.z, 0.35f);

        // The same turn the preview takes, so the drawing can never disagree with the mesh.
        auto PointAt = [&](float Degrees, float Distance)
        {
            return Center + FQuat(Math::Radians(FVector3(0.0f, Degrees, 0.0f))) * FVector3(Distance, 0.0f, 0.0f);
        };

        if (bPlacementScaling)
        {
            // The faint ring is the authored size, so the gap to the bright one is the scale.
            const float Scaled = Footprint * PlacementScale;
            Draw->DrawCircle(Center, Up, Footprint, Faint, 48, 1.0f, false);
            Draw->DrawCircle(Center, Up, Scaled, Active, 48, 2.0f, false);
            for (float Degrees = 0.0f; Degrees < 360.0f; Degrees += 90.0f)
            {
                const FVector3 Outward = Math::Normalize(PointAt(PlacementYawDegrees + Degrees, 1.0f) - Center);
                Draw->DrawLine(Center + Outward * Footprint, Center + Outward * Scaled, Active, 2.0f, false);
            }
        }
        else
        {
            Draw->DrawCircle(Center, Up, Footprint, Faint, 48, 1.0f, false);
            Draw->DrawLine(Center, PointAt(0.0f, Footprint), Faint, 1.0f, false);

            const int32 Segments = Math::Max((int32)(PlacementYawDegrees / 5.0f), 1);
            for (int32 Segment = 0; Segment < Segments; ++Segment)
            {
                const float From = PlacementYawDegrees * (float)Segment / (float)Segments;
                const float To   = PlacementYawDegrees * (float)(Segment + 1) / (float)Segments;
                Draw->DrawLine(PointAt(From, Footprint), PointAt(To, Footprint), Active, 3.0f, false);
            }
            Draw->DrawLine(Center, PointAt(PlacementYawDegrees, Footprint * 1.15f), Active, 2.0f, false);
        }

        // Read beside the cursor, above the drag's own label, so the number is where the eye already is.
        const FString Value = bPlacementScaling
            ? Format("{}  {:.2f}x", LE_ICON_ARROW_TOP_RIGHT_BOTTOM_LEFT, PlacementScale)
            : Format("{}  {:.0f}\xc2\xb0", LE_ICON_ROTATE_360, PlacementYawDegrees);
        const char* Hint = bPlacementScaling
            ? "Wheel scales, Ctrl for 25%, Tab to rotate"
            : "Wheel rotates, Ctrl for 15\xc2\xb0, Tab to scale";

        const ImGuiStyle& Style   = ImGui::GetStyle();
        const ImVec2      Mouse   = ImGui::GetMousePos();
        const ImVec2      ValueSize = ImGui::CalcTextSize(*Value);
        const ImVec2      HintSize  = ImGui::CalcTextSize(Hint);
        const ImVec2      Padding   = Style.FramePadding;
        const ImVec2      Min(Mouse.x + 18.0f, Mouse.y - ValueSize.y - HintSize.y - Padding.y * 3.0f - 12.0f);
        const ImVec2      Max(Min.x + Math::Max(ValueSize.x, HintSize.x) + Padding.x * 2.0f, Mouse.y - 12.0f);

        ImDrawList* List = ImGui::GetWindowDrawList();
        List->AddRectFilled(Min, Max, IM_COL32(20, 22, 26, 220), Style.FrameRounding);
        List->AddRect(Min, Max, ImGui::ColorConvertFloat4ToU32(ImVec4(Active.x, Active.y, Active.z, 0.8f)), Style.FrameRounding);
        List->AddText(ImVec2(Min.x + Padding.x, Min.y + Padding.y), ImGui::ColorConvertFloat4ToU32(ImVec4(Active.x, Active.y, Active.z, 1.0f)), *Value);
        List->AddText(ImVec2(Min.x + Padding.x, Min.y + Padding.y * 2.0f + ValueSize.y), ImGui::GetColorU32(ImGuiCol_TextDisabled), Hint);
    }

    void FSceneEditorTool::DestroyPlacementPreview()
    {
        if (bPlacementSnapshotRequested && World != nullptr)
        {
            World->GetRenderer()->ReleaseSurfaceSnapshot();
        }
        bPlacementSnapshotRequested = false;
        bPlacementPreviewAttempted = false;
        PlacementPreviewAsset      = nullptr;
        PlacementPreviewEntities.Reset();
        if (PlacementPreview == ECS::NullEntity)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (Registry.IsValid(PlacementPreview))
        {
            ECS::Utils::DestroyEntityHierarchy(Registry, PlacementPreview);
        }
        PlacementPreview = ECS::NullEntity;
        OutlinerListView.MarkTreeDirty();
    }

    void FSceneEditorTool::HandleScriptSourceDrop(FStringView VirtualPath, ECS::FEntity DropTarget)
    {
        CClass* ScriptClass = EntityScriptPicker::FindScriptClassForSource(VirtualPath);
        if (ScriptClass == nullptr)
        {
            ImGuiX::Notifications::NotifyWarning("\"{}\" declares no entity script to attach.", VFS::FileName(VirtualPath));
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(DropTarget))
        {
            const FString ClassName = ScriptClass->GetName().ToString();
            SpawnEntityTransacted(FName(EntityScriptPicker::ShortTypeName(ClassName)), "Drop Script", [&](ECS::FEntity Created)
            {
                EntityScripts::Attach(Registry, Created, ScriptClass);
                OnDropSpawnedEntity(Created);
            });
            OutlinerListView.MarkTreeDirty();
            return;
        }

        // Attach appends, so a second drop of the same file would stack a duplicate script.
        const SEntityScriptComponent* Scripts = Registry.TryGet<SEntityScriptComponent>(DropTarget);
        const bool bAlreadyAttached = Scripts != nullptr && Algo::AnyOf(Scripts->Scripts, [ScriptClass](const TStrongObjectPtr<CEntityScript>& Script)
        {
            return Script.Get() != nullptr && Script->GetClass() == ScriptClass;
        });
        if (!bAlreadyAttached)
        {
            BeginComponentTransaction({ DropTarget }, SEntityScriptComponent::StaticStruct());
            EntityScripts::Attach(Registry, DropTarget, ScriptClass);
            EndTransaction("Drop Script");
            MarkSceneEntitiesDirty();
        }

        SetSingleSelectedEntity(DropTarget);
        bDetailsDirty = true;
        OutlinerListView.MarkTreeDirty();
    }

    void FSceneEditorTool::SetSingleSelectedEntity(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Entity != ECS::NullEntity && !Registry.IsValid(Entity))
        {
            Entity = ECS::NullEntity;
        }

        // Clicking the already-singularly-selected entity is a no-op.
        if (Entity == LastSelectedEntity && SelectedEntities.Num() == (Entity == ECS::NullEntity ? 0 : 1)
            && (Entity == ECS::NullEntity || SelectedEntities.Contains(Entity)))
        {
            return;
        }

        // Drop tags from entities no longer selected so render highlighting matches the canonical set.
        for (ECS::FEntity Old : SelectedEntities)
        {
            if (Old != Entity && Registry.IsValid(Old))
            {
                Registry.Remove<FSelectedInEditorComponent>(Old);
                SyncOutlinerRowSelection(Old, false);
            }
        }
        SelectedEntities.Reset();

        // Clear last-selected tag unconditionally; re-emplace below if new selection isn't empty.
        Registry.ClearComponent<FLastSelectedTag>();

        if (Entity != ECS::NullEntity)
        {
            SelectedEntities.Add(Entity);
            Registry.EmplaceOrReplace<FSelectedInEditorComponent>(Entity);
            Registry.EmplaceOrReplace<FLastSelectedTag>(Entity);
            SyncOutlinerRowSelection(Entity, true);
        }

        if (LastSelectedEntity != Entity)
        {
            LastSelectedEntity = Entity;
            OnSelectionChanged();
        }
    }

    void FSceneEditorTool::AddSelectedEntity(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
            return;
        }

        const bool bWasAlreadySelected = SelectedEntities.Contains(Entity);
        if (!bWasAlreadySelected)
        {
            SelectedEntities.Add(Entity);
            Registry.EmplaceOrReplace<FSelectedInEditorComponent>(Entity);
            SyncOutlinerRowSelection(Entity, true);
        }

        // Always promote to last-selected so clicking a row in a multi-select focuses details.
        if (LastSelectedEntity != Entity)
        {
            Registry.ClearComponent<FLastSelectedTag>();
            Registry.EmplaceOrReplace<FLastSelectedTag>(Entity);
            LastSelectedEntity = Entity;
            OnSelectionChanged();
        }
    }

    void FSceneEditorTool::RemoveSelectedEntity(ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity)
        {
            return;
        }

        auto SetIt = SelectedEntities.Find(Entity);
        if (SetIt == nullptr)
        {
            return;
        }

        SelectedEntities.Remove(Entity);

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Registry.IsValid(Entity))
        {
            Registry.Remove<FSelectedInEditorComponent>(Entity);
        }

        SyncOutlinerRowSelection(Entity, false);

        // If the deselected entity was the focus, pick a new one so "last" isn't stale.
        if (LastSelectedEntity == Entity)
        {
            Registry.ClearComponent<FLastSelectedTag>();
            ECS::FEntity NewLast = ECS::NullEntity;
            for (ECS::FEntity Candidate : SelectedEntities)
            {
                if (Registry.IsValid(Candidate))
                {
                    NewLast = Candidate;
                    break;
                }
            }
            if (NewLast != ECS::NullEntity)
            {
                Registry.EmplaceOrReplace<FLastSelectedTag>(NewLast);
            }
            LastSelectedEntity = NewLast;
            OnSelectionChanged();
        }
    }

    void FSceneEditorTool::ToggleSelectedEntity(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Entity == ECS::NullEntity || !Registry.IsValid(Entity))
        {
            return;
        }

        if (SelectedEntities.Contains(Entity))
        {
            RemoveSelectedEntity(Entity);
        }
        else
        {
            AddSelectedEntity(Entity);
        }
    }

    void FSceneEditorTool::ResyncSelectionFromRegistry()
    {
        // Clear old outliner row state; re-mark below from the post-resync set.
        for (ECS::FEntity Old : SelectedEntities)
        {
            SyncOutlinerRowSelection(Old, false);
        }
        SelectedEntities.Reset();
        LastSelectedEntity = ECS::NullEntity;

        ECS::FRegistry& Registry = GetSceneRegistry();

        Registry.View<FSelectedInEditorComponent>().ForEach([&](ECS::FEntity Entity)
        {
            SelectedEntities.Add(Entity);
            SyncOutlinerRowSelection(Entity, true);
        });

        // FLastSelectedTag should be serialized; fall back to first selected if it's missing.
        Registry.View<FLastSelectedTag>().ForEach([&](ECS::FEntity Entity)
        {
            LastSelectedEntity = Entity;
        });

        if (LastSelectedEntity == ECS::NullEntity && !SelectedEntities.IsEmpty())
        {
            ECS::FEntity First = *SelectedEntities.begin();
            LastSelectedEntity = First;
            Registry.EmplaceOrReplace<FLastSelectedTag>(First);
        }

        OnSelectionChanged();
    }

    void FSceneEditorTool::ReapplySelectionTags()
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        for (ECS::FEntity Entity : SelectedEntities)
        {
            if (Registry.IsValid(Entity))
            {
                Registry.EmplaceOrReplace<FSelectedInEditorComponent>(Entity);
            }
        }
        if (LastSelectedEntity != ECS::NullEntity && Registry.IsValid(LastSelectedEntity))
        {
            Registry.EmplaceOrReplace<FLastSelectedTag>(LastSelectedEntity);
        }
    }

    void FSceneEditorTool::ClearSelectedEntities()
    {
        ECS::FRegistry& Registry = GetSceneRegistry();

        for (ECS::FEntity Entity : SelectedEntities)
        {
            SyncOutlinerRowSelection(Entity, false);
        }

        SelectedEntities.Reset();

        // Bulk-erase via registry clear<>(); cheaper than walking SelectedEntities.
        Registry.ClearComponent<FSelectedInEditorComponent>();
        Registry.ClearComponent<FLastSelectedTag>();

        if (LastSelectedEntity != ECS::NullEntity)
        {
            LastSelectedEntity = ECS::NullEntity;
            OnSelectionChanged();
        }
    }

    void FSceneEditorTool::ResetSelectionState()
    {
        SelectedEntities.Reset();
        LastSelectedEntity = ECS::NullEntity;

        if (CWorld* Observed = GetObservedWorld())
        {
            ECS::FRegistry& Registry = Observed->GetEntityRegistry();
            Registry.ClearComponent<FSelectedInEditorComponent>();
            Registry.ClearComponent<FLastSelectedTag>();
        }
    }

    bool FSceneEditorTool::IsComponentHiddenInDetails(const CStruct* Type) const
    {
        // HideInComponentList means cannot be hand-added, which is a different question from this.
        return Type != nullptr && Type->HasMeta("HideInDetails");
    }

    void FSceneEditorTool::DrawComponentSearchBar()
    {
        // Each table restores its own collapse state when its filter goes inactive.
        ImGuiX::SearchBar("##DetailsSearch", DetailsFilter, LE_ICON_MAGNIFY " Search components and properties...");

        ImGui::Spacing();
    }

    namespace SceneEditorToolInternal
    {
        // Sections are drawn whole while anything in the window is being edited or a keyboard move is looking for its target.
        bool IsSectionOutsideView(float Height)
        {
            if (FPropertyTable::IsDetailsRemeasureFrame())
            {
                return false;
            }
            const ImGuiContext& Context = *GImGui;
            if (Context.NavMoveScoringItems || (Context.ActiveId != 0 && Context.ActiveIdWindow == Context.CurrentWindow))
            {
                return false;
            }
            const ImRect& Clip = Context.CurrentWindow->ClipRect;
            const float   Top  = ImGui::GetCursorScreenPos().y;
            return Top > Clip.Max.y || Top + Height < Clip.Min.y;
        }
    }

    void FSceneEditorTool::DrawComponentList(ECS::FEntity Entity)
    {
        const bool bFiltering = DetailsFilter.IsActive();
        uint32 VisibleCount = 0;

        for (FComponentTableEntry& Entry : PropertyTables)
        {
            if (bFiltering)
            {
                // Drawing an empty header leaves sections to scroll past, which is what a search removes.
                const FStringView Text(DetailsFilter.InputBuf);
                const bool bVisible = Entry.Table
                    ? Entry.Table->MatchesSearch(Text, *Entry.Title)
                    : ImGuiX::PassSearchFilter(Text, *Entry.Title);
                if (!bVisible)
                {
                    continue;
                }
            }
            else if (Entry.Table)
            {
                Entry.Table->SetSearchText(FStringView());
            }

            ++VisibleCount;

            // A search reshapes every section, so only the unfiltered list reuses heights.
            if (!bFiltering && Entry.LastDrawnHeight > 0.0f && SceneEditorToolInternal::IsSectionOutsideView(Entry.LastDrawnHeight))
            {
                ImGui::Dummy(ImVec2(0.0f, Entry.LastDrawnHeight - ImGui::GetStyle().ItemSpacing.y));
                if (Entry.Table)
                {
                    Entry.Table->UpdateRows();
                }
                continue;
            }

            const float SectionTop = ImGui::GetCursorPosY();
            DrawComponentHeader(Entry, Entity);
            ImGui::Spacing();
            Entry.LastDrawnHeight = ImGui::GetCursorPosY() - SectionTop;
        }

        if (bFiltering && VisibleCount == 0)
        {
            ImGui::Spacing();
            ImGui::TextDisabled("   No components or properties match.");
        }
    }

    namespace SceneEditorToolInternal
    {
        const char* PickerCategoryIcon(const FString& Name);

        // The object picker's button size, so a component header uses the same controls as the rest of the panel.
        constexpr ImVec2 GHeaderButtonSize(42, 0);

        // Whole-component values for Copy and Paste in the header's options menu.
        struct FComponentClipboard
        {
            const CStruct* Type = nullptr;
            TVector<uint8> Bytes;
        };

        FComponentClipboard& GetComponentClipboard()
        {
            static FComponentClipboard Clipboard;
            return Clipboard;
        }

        // "SkyLightComponent" reads as "Sky Light".
        FString FriendlyComponentName(const FString& Title)
        {
            FString Name = Title;
            const FStringView Suffix("Component");
            if (Name.Len() > Suffix.Len() && FStringView(Name).EndsWith(Suffix))
            {
                Name.SetLen(Name.Len() - Suffix.Len());
            }

            FString Spaced;
            Spaced.Reserve(Name.Len() + 4);
            for (int32 Index = 0; Index < Name.Len(); ++Index)
            {
                auto IsUpper = [](char C) { return C >= 'A' && C <= 'Z'; };
                auto IsLower = [](char C) { return C >= 'a' && C <= 'z'; };
                const char Char = Name[Index];
                const bool bAfterLower  = Index > 0 && IsLower(Name[Index - 1]);
                const bool bAcronymEnds = Index > 0 && IsUpper(Name[Index - 1]) && Index + 1 < Name.Len() && IsLower(Name[Index + 1]);
                if (IsUpper(Char) && (bAfterLower || bAcronymEnds))
                {
                    Spaced.AppendChar(' ');
                }
                Spaced.AppendChar(Char);
            }
            return Spaced.IsEmpty() ? Title : Spaced;
        }

        void CaptureComponentValues(const CStruct* Type, void* Data, TVector<uint8>& Out)
        {
            Out.Reset();
            FMemoryWriter Writer(Out);
            FObjectProxyArchiver Ar(Writer, false);
            Type->SerializeProperties(Ar, Data);
        }

        // Reflected fields only, so the runtime state a component keeps beside them survives.
        void ApplyComponentValues(const CStruct* Type, void* Data, const TVector<uint8>& In)
        {
            FMemoryReader Reader(In);
            FObjectProxyArchiver Ar(Reader, true);
            Type->SerializeProperties(Ar, Data);
        }
    }

    void FSceneEditorTool::AddMeshCollisionTransacted(const TVector<ECS::FEntity>& Entities)
    {
        BeginComponentTransaction(Entities, SMeshColliderComponent::StaticStruct());
        RecordComponentSnapshot(Entities, SRigidBodyComponent::StaticStruct());
        RecordPrefabOverrideSnapshot(Entities);
        for (ECS::FEntity Entity : Entities)
        {
            SceneOps::AddMeshCollision(GetSceneRegistry(), Entity);
        }
        EndTransaction("Add Collision");

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    void FSceneEditorTool::DrawAddCollisionMenuItem(ECS::FEntity Entity)
    {
        TVector<ECS::FEntity> Targets = GetComponentEditTargets(Entity);
        const ECS::FRegistry& Registry = GetSceneRegistry();
        Targets.RemoveAll([&Registry](ECS::FEntity Target) { return !SceneOps::CanAddMeshCollision(Registry, Target); });
        if (Targets.IsEmpty())
        {
            return;
        }

        if (ImGui::MenuItem(LE_ICON_CUBE_OUTLINE " Add Collision"))
        {
            AddMeshCollisionTransacted(Targets);
        }
        ImGuiX::TextTooltip("{}", "A static body colliding with the mesh's own collision, or its triangles when it has none.");
    }

    void FSceneEditorTool::DrawStaticMeshCollisionHint(ECS::FEntity Entity, const SStaticMeshComponent& MeshComponent)
    {
        CStaticMesh* Mesh = MeshComponent.StaticMesh.Get();
        if (Mesh == nullptr || SceneOps::HasCollider(GetSceneRegistry(), Entity))
        {
            return;
        }

        ImGui::Spacing();
        ImGui::TextColored(EditorColors::Warning(), LE_ICON_CUBE_OFF_OUTLINE " No collision");
        ImGuiX::TextTooltip("{}", "Nothing collides with this entity in game.");
        ImGui::SameLine();

        if (Mesh->Collision.HasCollision())
        {
            if (ImGui::SmallButton(LE_ICON_PLUS " Add Collision"))
            {
                AddMeshCollisionTransacted({ Entity });
            }
            ImGuiX::TextTooltip("{}", "Use the collision authored on this mesh, as a static body. Set the Rigid Body to Dynamic for a prop that should move.");
            return;
        }

        if (ImGui::SmallButton(LE_ICON_PENCIL " Make Collision"))
        {
            ToolContext->OpenAssetEditor(Mesh->GetGUID());
        }
        ImGuiX::TextTooltip("{}", "This mesh has no collision yet. Opens the mesh, where its Collision tab adds some.");
        ImGui::SameLine();
        if (ImGui::SmallButton(LE_ICON_VECTOR_TRIANGLE " Use Mesh Triangles"))
        {
            AddMeshCollisionTransacted({ Entity });
        }
        ImGuiX::TextTooltip("{}", "Collide against the mesh's exact triangles. Right for static level geometry, but it can never move.");
    }

    void FSceneEditorTool::DrawComponentHeader(FComponentTableEntry& Entry, ECS::FEntity Entity)
    {
        // Existence check via meta; drop this row if the entity no longer holds the component.
        if (IsComponentHiddenInDetails(Entry.ReflectedType))
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!ECS::Utils::HasComponent(Registry, Entity, Entry.ReflectedType))
        {
            return;
        }

        const bool bIsRequired =
            Entry.ReflectedType == STransformComponent::StaticStruct() || Entry.ReflectedType == SNameComponent::StaticStruct();

        CStruct* Type = const_cast<CStruct*>(Entry.ReflectedType);
        const FComponentOps* Ops = FindComponentOps(*Type->GetName());
        // Drawn every frame, so it must not count as a write. Every edit below goes through an edit scope that records it.
        void* Data = Ops != nullptr ? Ops->GetUnmarked(Registry, Entity) : nullptr;

        const FString Category = Type->HasMeta("Category") ? Type->GetMeta("Category") : FString();
        const FString Friendly = SceneEditorToolInternal::FriendlyComponentName(Entry.Title);

        ImGui::PushID(&Entry);

        const float Spacing     = ImGui::GetStyle().ItemSpacing.x;
        const float HeaderRight = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
        const int32 ButtonCount = bIsRequired ? 1 : 2;
        const float ButtonsLeft = HeaderRight - SceneEditorToolInternal::GHeaderButtonSize.x * ButtonCount - Spacing * (ButtonCount - 1);

        // The script header's proportions, so every collapsible section in the panel reads the same.
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ImGui::GetStyle().FramePadding.x, 6.0f));
        ImGui::PushStyleColor(ImGuiCol_Header, EditorColors::ComponentHeader());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, EditorColors::Lighten(EditorColors::ComponentHeader(), 0.05f));
        ImGui::PushStyleColor(ImGuiCol_HeaderActive, EditorColors::Lighten(EditorColors::ComponentHeader(), 0.08f));
        const FString Label = Format("{} {}##ComponentHeader", SceneEditorToolInternal::PickerCategoryIcon(Category), Friendly);
        const bool bIsOpen = ImGui::CollapsingHeader(*Label, ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_AllowOverlap);
        ImGui::PopStyleColor(3);
        ImGui::PopStyleVar();
        ImGuiX::TextTooltip("{}", Entry.Title);

        ImGui::SameLine(ButtonsLeft);
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.10f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.16f));
        if (ImGui::Button(LE_ICON_DOTS_VERTICAL "##ComponentOptions", SceneEditorToolInternal::GHeaderButtonSize))
        {
            ImGui::OpenPopup("ComponentOptions");
        }
        ImGuiX::TextTooltip("{}", "Component options.");

        if (!bIsRequired)
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::WithAlpha(EditorColors::Danger(), 0.22f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::WithAlpha(EditorColors::Danger(), 0.32f));
            if (ImGui::Button(LE_ICON_CLOSE_CIRCLE "##RemoveComponent", SceneEditorToolInternal::GHeaderButtonSize))
            {
                ComponentDestroyRequests.Enqueue(FComponentDestroyRequest{ Entry.ReflectedType, Entity });
            }
            ImGui::PopStyleColor(3);
            ImGuiX::TextTooltip("{}", "Remove this component.");
        }
        ImGui::PopStyleColor(3);

        if (ImGui::BeginPopup("ComponentOptions"))
        {
            SceneEditorToolInternal::FComponentClipboard& Clipboard = SceneEditorToolInternal::GetComponentClipboard();

            // One undo step through the same per-component record a property edit makes.
            auto ApplyTransacted = [&](FName StepLabel, const TVector<uint8>& Values)
            {
                BeginComponentTransaction({ Entity }, Type);
                {
                    SceneOps::FPropertyEditScope Edit(Registry, Entity, Type, Data, nullptr, nullptr);
                    SceneEditorToolInternal::ApplyComponentValues(Type, Data, Values);
                }
                EndTransaction(StepLabel);
                MarkSceneEntitiesDirty();
                bDetailsDirty = true;
            };

            if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Values", nullptr, false, Data != nullptr))
            {
                Clipboard.Type = Type;
                SceneEditorToolInternal::CaptureComponentValues(Type, Data, Clipboard.Bytes);
            }

            const bool bCanPaste = Data != nullptr && Clipboard.Type == Type && !Clipboard.Bytes.IsEmpty();
            if (ImGui::MenuItem(LE_ICON_CONTENT_PASTE " Paste Values", nullptr, false, bCanPaste))
            {
                ApplyTransacted("Paste Component Values", Clipboard.Bytes);
            }

            // A prefab instance resets to its prefab, everything else to the struct's own defaults.
            void* Defaults = Entry.Table != nullptr && Entry.Table->GetDefaultObject() != nullptr
                ? Entry.Table->GetDefaultObject()
                : Type->GetDefaultInstance();
            if (ImGui::MenuItem(LE_ICON_RESTORE " Reset to Defaults", nullptr, false, Data != nullptr && Defaults != nullptr))
            {
                TVector<uint8> DefaultValues;
                SceneEditorToolInternal::CaptureComponentValues(Type, Defaults, DefaultValues);
                ApplyTransacted("Reset Component", DefaultValues);
            }

            ImGui::Separator();

            if (ImGui::MenuItem(LE_ICON_CLOSE_CIRCLE " Remove Component", nullptr, false, !bIsRequired))
            {
                ComponentDestroyRequests.Enqueue(FComponentDestroyRequest{ Entry.ReflectedType, Entity });
            }

            ImGui::EndPopup();
        }

        if (bIsOpen && Entry.Table != nullptr)
        {
            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4.0f, 6.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 1.0f);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, EditorColors::FrameBg());
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, EditorColors::Lighten(EditorColors::FrameBg(), 0.1f));

            ImGui::Indent(8.0f);

            // Makes the world resolvable to an entity picker, and the parent's sockets to a socket picker.
            SocketCtx = FSocketEditContext();
            BuildSocketPickerData(Entity, SocketCtx);
            WorldCtx.World = World.Get();
            WorldCtx.Entity = SelectedEntities.Num() > 1 ? ECS::NullEntity : Entity;

            // Lets a parameter picker on a component list the graph that entity actually runs.
            const SAnimationGraphComponent* AnimGraph = GetSceneRegistry().TryGet<SAnimationGraphComponent>(Entity);
            AnimGraphCtx.Graph = (AnimGraph != nullptr) ? AnimGraph->Graph.Get() : nullptr;

            Entry.Table->SetContext(&PropertyContext);
            Entry.Table->DrawTree();

            if (Type == SStaticMeshComponent::StaticStruct() && Data != nullptr)
            {
                DrawStaticMeshCollisionHint(Entity, *static_cast<const SStaticMeshComponent*>(Data));
            }

            ImGui::Unindent(8.0f);

            ImGui::PopStyleColor(2);
            ImGui::PopStyleVar(3);

            ImGui::Spacing();
        }

        ImGui::PopID();
    }

    void FSceneEditorTool::BuildSocketPickerData(ECS::FEntity Entity, FSocketEditContext& Out)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();

        const ECS::FEntity Parent = Registry.GetHierarchy().GetParent(Entity);
        if (Parent == ECS::NullEntity)
        {
            return;
        }

        if (const SSkeletalMeshComponent* SkeletalMesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Parent))
        {
            if (CSkeleton* Skeleton = SkeletalUtils::GetSkeletonAsset(*SkeletalMesh))
            {
                TVector<const SMeshSocket*> Sockets;
                SkeletalMesh->SkeletalMesh->CollectActiveSockets(Sockets);
                for (const SMeshSocket* Socket : Sockets)
                {
                    Out.Sockets.Add(Socket->SocketName);
                }
                Out.Skeleton = Skeleton->GetSkeletonResource();
            }
        }
        else if (const SStaticMeshComponent* StaticMesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Parent))
        {
            if (StaticMesh->StaticMesh.IsValid())
            {
                for (const SMeshSocket& Socket : StaticMesh->StaticMesh->Sockets)
                {
                    Out.Sockets.Add(Socket.SocketName);
                }
            }
        }
    }

    ECS::FEntity FSceneEditorTool::DuplicateEntityForScene(ECS::FEntity Source)
    {
        ECS::FEntity Copy = ECS::NullEntity;
        if (World != nullptr)
        {
            World->DuplicateEntity(Copy, Source, &EditorEntityUtils::DefaultDuplicateFilter);
        }
        return Copy;
    }

    void FSceneEditorTool::DuplicateAndSelect(TSpan<const ECS::FEntity> Entities, FName Label, bool bCommit)
    {
        BeginCreationTransaction();

        // Filtered before gathering roots, so a selected but unduplicable parent (the prefab root) still lets its children copy.
        TVector<ECS::FEntity> Duplicable;
        for (ECS::FEntity Entity : Entities)
        {
            if (GetSceneRegistry().IsValid(Entity) && CanDuplicateEntity(Entity))
            {
                Duplicable.Add(Entity);
            }
        }

        TInlineVector<ECS::FEntity, 64> Duplicates;
        for (ECS::FEntity Entity : EditorEntityUtils::GatherHierarchyRoots(GetSceneRegistry().GetHierarchy(), Duplicable))
        {
            const ECS::FEntity New = DuplicateEntityForScene(Entity);
            if (New != ECS::NullEntity)
            {
                Duplicates.Add(New);
            }
        }

        if (Duplicates.IsEmpty())
        {
            AbortTransaction();
            return;
        }

        // Selecting the copies is what lets a second Ctrl+D, or an Alt drag, move the new ones.
        ClearSelectedEntities();
        for (ECS::FEntity New : Duplicates)
        {
            AddSelectedEntity(New);
        }
        if (bCommit)
        {
            EndTransaction(Label);
        }
        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
    }

    bool FSceneEditorTool::HandleAltDragCopy(bool bInputTaken)
    {
        // An Alt-click that never became a drag would strand the copy's open transaction, so it commits on its own.
        // Two frames, matching the window BeginGizmoDragTransaction allows for the drag to start.
        if (bAltCopyTransactionOpen && !bImGuizmoUsedOnce && AltCopyFrame < ImGui::GetFrameCount() - 1)
        {
            EndTransaction("Duplicate");
            bAltCopyTransactionOpen = false;
            AltCopyOriginals.Reset();
            AltCopyDuplicates.Reset();
        }

        const bool bAltGrabsGizmo = ImGui::GetIO().KeyAlt && GetCameraState().bGizmoHovered && !bImGuizmoUsedOnce && !bInputTaken;
        if (bAltGrabsGizmo && bViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            const TVector<ECS::FEntity> ToCopy(SelectedEntities.begin(), SelectedEntities.end());

            // Left open, so the drag that follows adds its move to the same undo step.
            DuplicateAndSelect(TSpan<const ECS::FEntity>(ToCopy.GetData(), ToCopy.Num()), "Duplicate", /*bCommit*/ false);

            // DuplicateAndSelect selects the copies, or leaves the selection alone when nothing could be copied.
            bool bCopied = false;
            for (ECS::FEntity Selected : SelectedEntities)
            {
                if (!ToCopy.Contains(Selected))
                {
                    bCopied = true;
                    break;
                }
            }

            if (bCopied)
            {
                AltCopyOriginals        = ToCopy;
                AltCopyDuplicates       = TVector<ECS::FEntity>(SelectedEntities.begin(), SelectedEntities.end());
                AltCopyFrame            = ImGui::GetFrameCount();
                bAltCopyTransactionOpen = TransactionManager.IsRecording();
            }
        }
        GetCameraState().bGizmoHovered = false;
        return bAltGrabsGizmo;
    }

    void FSceneEditorTool::BeginGizmoDragTransaction(const TVector<ECS::FEntity>& Dragged)
    {
        // The copy is made on the click and the drag starts on that same frame, so an older copy is never this drag's.
        bGizmoDragFromAltCopy = !AltCopyDuplicates.IsEmpty() && AltCopyFrame >= ImGui::GetFrameCount() - 1;

        if (bGizmoDragFromAltCopy && bAltCopyTransactionOpen && TransactionManager.IsRecording())
        {
            // Into the copy's open transaction rather than a new one, which would discard it.
            TransactionManager.Record(MakeUnique<FEntityTransformCommand>(World.Get(), Dragged));
        }
        else
        {
            if (bAltCopyTransactionOpen)
            {
                EndTransaction("Duplicate");
                bAltCopyTransactionOpen = false;
            }
            if (!bGizmoDragFromAltCopy)
            {
                AltCopyOriginals.Reset();
                AltCopyDuplicates.Reset();
            }

            // BeginTransaction serializes the whole registry twice per drag, so the transform-only record is used.
            BeginTransformTransaction(Dragged);
        }

        // Kept apart from the undo record, which only an editor world opens, so a drag during Simulate can still be cancelled.
        ECS::FRegistry& Registry = GetSceneRegistry();
        GizmoDragStart.Reset();
        GizmoDragStart.Reserve(Dragged.Num());
        for (ECS::FEntity Entity : Dragged)
        {
            if (const STransformComponent* Transform = Registry.IsValid(Entity) ? Registry.TryGet<STransformComponent>(Entity) : nullptr)
            {
                GizmoDragStart.Add({ Entity, Transform->GetLocation(), Transform->GetRotation(), Transform->GetScale() });
            }
        }
    }

    void FSceneEditorTool::EndGizmoDragTransaction()
    {
        EndTransaction(bGizmoDragFromAltCopy && bAltCopyTransactionOpen ? "Alt-Drag Copy" : "Transform");

        bAltCopyTransactionOpen = false;
        bGizmoDragFromAltCopy   = false;
        AltCopyOriginals.Reset();
        AltCopyDuplicates.Reset();
        GizmoDragStart.Reset();
    }

    void FSceneEditorTool::CancelGizmoDrag()
    {
        ECS::FRegistry& Registry = GetSceneRegistry();

        // Local transforms, as the drag writes them, so parented entities land back exactly.
        for (const FGizmoDragStartTransform& Start : GizmoDragStart)
        {
            if (STransformComponent* Transform = Registry.IsValid(Start.Entity) ? Registry.TryGet<STransformComponent>(Start.Entity) : nullptr)
            {
                Transform->SetLocation(Start.Location);
                Transform->SetRotation(Start.Rotation);
                Transform->SetScale(Start.Scale);
            }
        }
        GizmoDragStart.Reset();

        // ImGuizmo has no cancel, but disabling it clears its using state. It only starts a new drag on a click,
        // so the mouse button still being held after this doesn't grab the gizmo again.
        ImGuizmo::Enable(false);
        ImGuizmo::Enable(true);
        bImGuizmoUsedOnce = false;

        // Nothing was committed: the drag's record, and after an Alt-drag the copy's creation, are still open, so
        // dropping them leaves no undo or redo entry behind. An editor world only; elsewhere there is no history.
        if (TransactionManager.IsRecording())
        {
            AbortTransaction();
        }

        if (bGizmoDragFromAltCopy)
        {
            // Aborting the creation record discards the undo step but not the entities, so the copies go by hand.
            ClearSelectedEntities();
            for (ECS::FEntity Copy : AltCopyDuplicates)
            {
                if (Registry.IsValid(Copy))
                {
                    World->DestroyEntity(Copy);
                }
            }

            for (ECS::FEntity Original : AltCopyOriginals)
            {
                if (Registry.IsValid(Original))
                {
                    AddSelectedEntity(Original);
                }
            }
            MarkSceneEntitiesDirty();
            OutlinerListView.MarkTreeDirty();
        }

        bAltCopyTransactionOpen = false;
        bGizmoDragFromAltCopy   = false;
        AltCopyOriginals.Reset();
        AltCopyDuplicates.Reset();
    }

    void FSceneEditorTool::RemoveComponent(ECS::FEntity Entity, const CStruct* ComponentType)
    {
        bool bWasRemoved = false;

        if (ComponentType == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        ECS::Utils::ForEachComponent(Registry, Entity, [&](void*, ECS::FSparseSet& Set, CStruct* StructType)
        {
            if (StructType == ComponentType)
            {
                // Signaled as FRegistry::Remove does, or the render scene and physics keep the component's primitive.
                Set.Signals.OnDestroy.Broadcast(Registry, Entity);
                Set.RemoveEntity(Entity);
                bWasRemoved = true;
            }
        });


        if (bWasRemoved)
        {
            // The prefab asset is untouched, so the inherited versus added test stays valid.
            CPrefab::NoteComponentRemoved(GetSceneRegistry(), Entity, const_cast<CStruct*>(ComponentType));

            // Mark dirty; next DrawEntityEditor pass rebuilds PropertyTables. Avoids tearing down handles mid-draw.
            if (Entity == DetailsEntity)
            {
                bDetailsDirty = true;
            }
            MarkSceneEntitiesDirty();
        }
        else
        {
            ImGuiX::Notifications::NotifyError("Failed to remove component: {0}", *ComponentType->GetName());
        }
    }

    void FSceneEditorTool::ProcessComponentEditRequests()
    {
        if (ComponentDestroyRequests.IsEmpty())
        {
            return;
        }

        // Drained first, since the commands have to read the components while they are still attached.
        TVector<FComponentDestroyRequest> Requests;
        while (!ComponentDestroyRequests.IsEmpty())
        {
            Requests.Add(ComponentDestroyRequests.Peek());
            ComponentDestroyRequests.Pop();
        }

        TVector<const CStruct*> Types;
        TVector<ECS::FEntity>   AllEntities;
        for (const FComponentDestroyRequest& Request : Requests)
        {
            if (Request.Type != nullptr)
            {
                Types.AddUnique(Request.Type);
            }
            AllEntities.AddUnique(Request.EntityID);
        }

        // One command per distinct type, since each records a different component.
        bool bOpened = false;
        for (const CStruct* Type : Types)
        {
            TVector<ECS::FEntity> Targets;
            for (const FComponentDestroyRequest& Request : Requests)
            {
                if (Request.Type == Type)
                {
                    Targets.AddUnique(Request.EntityID);
                }
            }

            if (bOpened)
            {
                RecordComponentSnapshot(Targets, const_cast<CStruct*>(Type));
            }
            else
            {
                BeginComponentTransaction(Targets, const_cast<CStruct*>(Type));
                bOpened = true;
            }
        }

        if (!bOpened)
        {
            BeginTransaction();
        }

        RecordPrefabOverrideSnapshot(AllEntities);

        for (const FComponentDestroyRequest& Request : Requests)
        {
            RemoveComponent(Request.EntityID, Request.Type);
        }

        EndTransaction("Remove Component");
    }

    void FSceneEditorTool::BeginPropertyEditTransaction(CStruct* ComponentType)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();

        // Exactly the set OnPostPropertyChangeEvent writes, the focus plus the selection it replicates to.
        TVector<ECS::FEntity> Targets;
        if (Registry.IsValid(DetailsEntity))
        {
            Targets.Add(DetailsEntity);
        }

        Registry.View<FSelectedInEditorComponent>().ForEach([&](ECS::FEntity Entity)
        {
            if (Entity != DetailsEntity)
            {
                Targets.Add(Entity);
            }
        });

        BeginComponentTransaction(Targets, ComponentType);
    }

    void FSceneEditorTool::OnPostPropertyChangeEvent(const FPropertyChangedEvent& Event)
    {

        // A reset can fire with no outer component type, so bail before dereferencing it.
        if (Event.OuterType == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        CStruct* WantType = Event.OuterType;
        const FComponentOps* WantOps = WantType->GetComponentOps();
        if (WantOps == nullptr)
        {
            return;
        }

        // Null for script-defined structs, which carry no compile-time struct ops.
        FStructOps* PeerOps = Event.OuterType->GetStructOps();

        // The focus entity is what the bound table edited, so locate its instance to replicate from.
        void* FocusInstance = nullptr;
        if (Event.Property != nullptr && Registry.IsValid(DetailsEntity))
        {
            FocusInstance = WantOps->Get(Registry, DetailsEntity);
        }

        // The table stored into the focus instance directly, on every op and not only the commit, so the renderer sees a live scrub.
        Registry.MarkChangedRaw(WantOps->GetTypeID(), DetailsEntity);

        auto View = Registry.View<FSelectedInEditorComponent>();
        View.ForEach([&](ECS::FEntity Entity)
        {
            if (WantOps->Has(Registry, Entity) == 0)
            {
                return;
            }

            // Copy the edited property from the focus instance onto this one.
            if (FocusInstance != nullptr && Entity != DetailsEntity)
            {
                void* DestInstance = WantOps->Get(Registry, Entity);

                // Offset-addressed, since a nested row's property is offset within its own struct.
                if (DestInstance != nullptr && DestInstance != FocusInstance && Event.ValueOffset >= 0)
                {
                    Event.Property->CopyCompleteValue(static_cast<uint8*>(DestInstance) + Event.ValueOffset,
                                                      static_cast<const uint8*>(FocusInstance) + Event.ValueOffset);

                    // The copy above is a raw store, so the peer needs the commit hook the focus instance got.
                    if (Event.bIsCommit && PeerOps != nullptr && PeerOps->HasPostEdit())
                    {
                        PeerOps->PostEdit(DestInstance, Event);
                    }
                }
            }

            Registry.MarkChangedRaw(WantOps->GetTypeID(), Entity);

            // A back-to-prefab edit leaves zero divergent leaves, which clears the override record.
            CPrefab::RecaptureComponentOverrides(Registry, Entity, Event.OuterType);

            // The edit was a raw store, so listeners such as navigation hear of it through the update signal once it is committed.
            if (Event.bIsCommit)
            {
                WantOps->Patch(Registry, Entity);
            }
        });
    }

    bool FSceneEditorTool::AreDetailsTablesCurrent() const
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        for (const FComponentTableEntry& Entry : PropertyTables)
        {
            const FComponentOps* Ops = Entry.ReflectedType != nullptr ? Entry.ReflectedType->GetComponentOps() : nullptr;
            if (Ops == nullptr)
            {
                continue;
            }
            if (Ops->GetUnmarked(Registry, DetailsEntity) != Entry.Instance)
            {
                return false;
            }
            for (int32 Index = 0; Index < Entry.OtherInstances.Num() && Index < DetailsOtherEntities.Num(); ++Index)
            {
                if (Ops->GetUnmarked(Registry, DetailsOtherEntities[Index]) != Entry.OtherInstances[Index])
                {
                    return false;
                }
            }
        }
        return true;
    }

    void FSceneEditorTool::RebuildPropertyTables(ECS::FEntity Entity)
    {

        PropertyTables.Reset();
        DetailsOtherEntities.Reset();

        // Track owning entity so the details panel can detect staleness; null on invalid input forces a rebuild next time.
        DetailsEntity = (Entity != ECS::NullEntity && GetSceneRegistry().IsValid(Entity)) ? Entity : ECS::NullEntity;
        bDetailsDirty = false;

        if (GetSceneRegistry().IsValid(Entity))
        {
            ECS::FRegistry& Registry = GetSceneRegistry();

            // One intermediate row per reflected component.
            struct FPendingRow
            {
                void*                 Data = nullptr;
                CStruct*              Layout = nullptr;        // reflected CStruct
                const CStruct*        ReflectedType = nullptr;
                FString               Title;
                TVector<void*>        OtherInstances;          // same component on the other selected entities (multi-edit)
            };

            // Shows the intersection of components and compares each value across the whole selection.
            const bool bMultiSelect = SelectedEntities.Num() > 1 && IsEntitySelected(Entity);

            TVector<ECS::FEntity> OtherTargets;
            TVector<THashMap<const CStruct*, void*>> OtherReflected;
            if (bMultiSelect)
            {
                for (ECS::FEntity Selected : SelectedEntities)
                {
                    if (Selected == Entity || !Registry.IsValid(Selected))
                    {
                        continue;
                    }
                    OtherTargets.Add(Selected);
                    DetailsOtherEntities.Add(Selected);

                    THashMap<const CStruct*, void*> ReflectedMap;
                    ECS::Utils::ForEachComponent(Registry, Selected, [&](void* Component, ECS::FSparseSet&, CStruct* Struct)
                    {
                        ReflectedMap[Struct] = Component;
                    });
                    OtherReflected.Add(Move(ReflectedMap));
                }
            }

            TVector<FPendingRow> Pending;

            ECS::Utils::ForEachComponent(Registry, Entity, [&](void* Component, ECS::FSparseSet& Set, CStruct* Struct)
            {
                // Components that never show in the details panel (tags, prefab bookkeeping).
                if (IsComponentHiddenInDetails(Struct))
                {
                    return;
                }

                // Drops components not on every selected entity, gathering pointers for the multi-value compare.
                TVector<void*> Others;
                for (const THashMap<const CStruct*, void*>& Map : OtherReflected)
                {
                    auto It = Map.Find(Struct);
                    if (It == nullptr)
                    {
                        return;
                    }
                    Others.Add(*It);
                }

                Pending.Emplace(Component, Struct, Struct, *Struct->MakeDisplayName(), Move(Others));
            });

            Algo::Sort(Pending, [&](const FPendingRow& LHS, const FPendingRow& RHS)
            {
                // Name first, Transform second, everything else alphabetical.
                auto Priority = [](const FPendingRow& Row) -> uint32
                {
                    if (Row.ReflectedType == SNameComponent::StaticStruct())      { return 0; }
                    if (Row.ReflectedType == STransformComponent::StaticStruct()) { return 1; }
                    return 2;
                };

                const uint32 APriority = Priority(LHS);
                const uint32 BPriority = Priority(RHS);
                if (APriority != BPriority)
                {
                    return APriority < BPriority;
                }
                return LHS.Title < RHS.Title;
            });

            // A prefab instance compares against the prefab baseline rather than the class CDO.
            SPrefabInstanceComponent* FocusPrefabInstance = Registry.TryGet<SPrefabInstanceComponent>(Entity);

            // A source prefab can be a marked-destroy zombie, which a plain null test does not catch.
            CPrefab* FocusSourcePrefab = FocusPrefabInstance != nullptr ? FocusPrefabInstance->SourcePrefab.Get() : nullptr;
            if (FocusSourcePrefab != nullptr && FocusSourcePrefab->HasAnyFlag(OF_MarkedDestroy))
            {
                FocusSourcePrefab = nullptr;
            }

            for (const FPendingRow& Row : Pending)
            {
                FComponentTableEntry Entry;
                Entry.ReflectedType  = Row.ReflectedType;
                Entry.Title          = Row.Title;
                Entry.Instance       = Row.Data;
                Entry.OtherInstances = Row.OtherInstances;

                // Everything that is not a prefab instance falls back to the struct CDO.
                void* PrefabDefault = nullptr;
                if (FocusSourcePrefab != nullptr && Row.Layout != nullptr)
                {
                    PrefabDefault = FocusSourcePrefab->ResolvePrefabComponentPtr(FocusPrefabInstance->StableID, Row.Layout);
                }

                Entry.Table = (PrefabDefault != nullptr)
                    ? MakeUnique<FPropertyTable>(Row.Data, Row.Layout, PrefabDefault)
                    : MakeUnique<FPropertyTable>(Row.Data, Row.Layout);
                // The panel owns ONE search box, or a per-table box would sit above each component header.
                Entry.Table->SetShowSearchBar(false);
                Entry.Table->SetOwnerHeading(FName(*SceneEditorToolInternal::FriendlyComponentName(Row.Title)));
                Entry.Table->SetPostEditCallback([&](const FPropertyChangedEvent& Event)   { OnPostPropertyChangeEvent(Event); MarkSceneEntitiesDirty(); });
                Entry.Table->SetStartEditCallback([this, Layout = Row.Layout](const FPropertyChangedEvent& Event) { BeginPropertyEditTransaction(Layout); });
                Entry.Table->SetFinishEditCallback([&](const FPropertyChangedEvent& Event) { EndTransaction(Event.PropertyName); });

                // Multi-edit value compare; propagation handled in OnPostPropertyChangeEvent.
                if (!Row.OtherInstances.IsEmpty())
                {
                    void* FocusData = Row.Data;
                    TVector<void*> Others = Row.OtherInstances;
                    Entry.Table->SetMultiValueFn([FocusData, Others](FProperty* Property) -> bool
                    {
                        for (void* Other : Others)
                        {
                            if (!Property->Identical_InContainer(FocusData, Other))
                            {
                                return true;
                            }
                        }
                        return false;
                    });
                }
                Entry.Table->MarkDirty();

                PropertyTables.Emplace(Move(Entry));
            }
        }
    }

    bool FSceneEditorTool::IsOutlinerEntityVisible(ECS::FEntity Entity) const
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        return Registry.IsValid(Entity)
            && Registry.HasAll<SNameComponent>(Entity)
            && !Registry.HasAny<FHideInSceneOutliner>(Entity);
    }

    void FSceneEditorTool::SyncOutlinerRowSelection(ECS::FEntity Entity, bool bSelected)
    {
        auto It = EntityToTreeNode.Find(Entity);
        if (It != nullptr && OutlinerListView.IsValid(*It))
        {
            OutlinerListView.Get<FTreeNodeState>(*It).bSelected = bSelected;
        }
    }

    void FSceneEditorTool::RebuildSceneOutliner(FTreeListView& Tree)
    {
        // A rebuild resets the map and re-adds roots, and children fill lazily on expand.
        EntityToTreeNode.Reset();
        PendingOutlinerAdds.Reset();
        PendingExpanderRefresh.Reset();

        BuildFolderNodes(Tree);

        ECS::FRegistry& Registry = GetSceneRegistry();
        auto View = Registry.View<SNameComponent, ECS::Without<FHideInSceneOutliner>>();
        
        TVector<ECS::FEntity> Roots;
        Roots.Reserve(View.Num());
        for (ECS::FEntity Entity : View)
        {
            if (!IsOutlinerEntityVisible(Entity))
            {
                continue;
            }
            if (Registry.GetHierarchy().GetParent(Entity) != ECS::NullEntity)
            {
                continue;
            }

            Roots.Add(Entity);
        }

        Task::ParallelSort(Roots.begin(), Roots.end(), [&](ECS::FEntity LHS, ECS::FEntity RHS)
        {
            const FName& A = View.Get<SNameComponent>(LHS).Name;
            const FName& B = View.Get<SNameComponent>(RHS).Name;

            if (A != B)
            {
                return A < B;
            }
            
            return LHS < RHS;
        });

        for (ECS::FEntity Root : Roots)
        {
            AddEntityToOutliner(Root);
        }
    }

    namespace
    {
        struct FOutlinerIcon
        {
            const char* Glyph;
            ImVec4      Color;
        };

        // The component that says most about what an entity is, checked from the most specific down.
        FOutlinerIcon OutlinerIconFor(const ECS::FRegistry& Registry, ECS::FEntity Entity)
        {
            if (Registry.HasAny<SCameraComponent>(Entity))                                         { return { LE_ICON_CAMERA,           ImVec4(0.45f, 0.75f, 1.00f, 1.0f) }; }
            if (Registry.HasAny<SDirectionalLightComponent>(Entity))                               { return { LE_ICON_WEATHER_SUNNY,    ImVec4(1.00f, 0.80f, 0.35f, 1.0f) }; }
            if (Registry.HasAny<SPointLightComponent, SSpotLightComponent, SAreaLightComponent>(Entity)) { return { LE_ICON_LIGHTBULB, ImVec4(1.00f, 0.88f, 0.45f, 1.0f) }; }
            if (Registry.HasAny<SSkyLightComponent, SEnvironmentComponent>(Entity))                { return { LE_ICON_WEATHER_PARTLY_CLOUDY, ImVec4(0.60f, 0.80f, 0.95f, 1.0f) }; }
            if (Registry.HasAny<SPostProcessComponent>(Entity))                                    { return { LE_ICON_IMAGE_FILTER_HDR, ImVec4(0.75f, 0.60f, 0.95f, 1.0f) }; }
            if (Registry.HasAny<SParticleSystemComponent>(Entity))                                 { return { LE_ICON_FIRE,             ImVec4(1.00f, 0.55f, 0.30f, 1.0f) }; }
            if (Registry.HasAny<SAudioSourceComponent>(Entity))                                    { return { LE_ICON_VOLUME_HIGH,      ImVec4(0.45f, 0.85f, 0.55f, 1.0f) }; }
            if (Registry.HasAny<SCharacterControllerComponent>(Entity))                            { return { LE_ICON_ACCOUNT,          ImVec4(0.40f, 0.85f, 0.80f, 1.0f) }; }
            if (Registry.HasAny<SSkeletalMeshComponent>(Entity))                                   { return { LE_ICON_HUMAN,            ImVec4(0.95f, 0.55f, 0.75f, 1.0f) }; }
            if (Registry.HasAny<STerrainComponent>(Entity))                                        { return { LE_ICON_TERRAIN,          ImVec4(0.55f, 0.80f, 0.40f, 1.0f) }; }
            if (Registry.HasAny<SDecalComponent>(Entity))                                          { return { LE_ICON_STICKER,          ImVec4(0.85f, 0.70f, 0.55f, 1.0f) }; }
            if (Registry.HasAny<SReflectionProbeComponent>(Entity))                                { return { LE_ICON_SPHERE,           ImVec4(0.55f, 0.85f, 0.95f, 1.0f) }; }
            if (Registry.HasAny<SStaticMeshComponent>(Entity))                                     { return { LE_ICON_CUBE,             EditorColors::EntityIcon() }; }
            if (Registry.HasAny<SRigidBodyComponent>(Entity))                                      { return { LE_ICON_ATOM,             ImVec4(0.70f, 0.60f, 0.95f, 1.0f) }; }
            return { LE_ICON_AXIS_ARROW, EditorColors::TextMuted() };
        }
    }

    FTreeNodeID FSceneEditorTool::AddEntityToOutliner(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!IsOutlinerEntityVisible(Entity))
        {
            return InvalidTreeNode;
        }

        auto Existing = EntityToTreeNode.Find(Entity);
        if (Existing != nullptr)
        {
            return (*Existing);
        }

        // Attach under parent if it's already in the tree.
        FTreeNodeID ParentNode = InvalidTreeNode;
        const ECS::FEntity ParentEntity = Registry.GetHierarchy().GetParent(Entity);
        const bool bHasEntityParent = ParentEntity != ECS::NullEntity;
        if (bHasEntityParent)
        {
            auto ParentIt = EntityToTreeNode.Find(ParentEntity);
            if (ParentIt == nullptr)
            {
                return InvalidTreeNode;
            }
            ParentNode = (*ParentIt);
        }

        // Only unparented entities are filed in folders; an attached one lives under its parent's row.
        if (!bHasEntityParent)
        {
            const uint32 FolderID = GetEntityFolderID(Entity);
            ParentNode = FindFolderNode(FolderID);

            if (FolderID != SSceneFolderComponent::NoFolder && !ParentNode.IsValid())
            {
                OutlinerListView.MarkTreeDirty();
            }
        }

        SNameComponent& NameComponent = Registry.Get<SNameComponent>(Entity);
        const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<SPrefabInstanceComponent>(Entity);
        const bool bIsPrefabInstanceRoot = PrefabInstance != nullptr && PrefabInstance->bIsRoot;
        const bool bIsLockedPrefabChild = PrefabInstance != nullptr && !PrefabInstance->bIsRoot;

        const FOutlinerIcon Icon = bIsPrefabInstanceRoot ? FOutlinerIcon{ LE_ICON_PACKAGE_VARIANT_CLOSED, EditorColors::Accent() }
            : bIsLockedPrefabChild ? FOutlinerIcon{ LE_ICON_LOCK, EditorColors::TextMuted() }
            : OutlinerIconFor(Registry, Entity);

        // The glyph in the label only reserves room; the tinted copy is drawn over it.
        FFixedString Name;
        Name.Append(Icon.Glyph).Append(" ").Append(*NameComponent.Name);

        FTreeNodeID ItemEntity = OutlinerListView.CreateNode(ParentNode, FStringView(Name.GetData(), Name.Len()));
        EntityToTreeNode[Entity] = ItemEntity;

        FTreeNodeDisplay& Display = OutlinerListView.Get<FTreeNodeDisplay>(ItemEntity);
        Display.IconText  = Icon.Glyph;
        Display.IconColor = Icon.Color;

        // The component scan dominates the per-row cost, so tooltips build lazily on first hover.

        Display.bShowDisabledIcon = true;
        Display.bAllowRenaming = !bIsLockedPrefabChild;

        // The per-entity script toggle is only shown when the entity carries a script.
        if (Registry.HasAny<SEntityScriptComponent>(Entity))
        {
            Display.bShowSecondaryIcon = true;
            Display.SecondaryIconOn    = LE_ICON_SCRIPT_TEXT;
            Display.SecondaryIconOff   = LE_ICON_SCRIPT_TEXT_OUTLINE;
            Display.SecondaryTooltip   = "Toggle this entity's script on/off (the entity stays active).";
        }

        OutlinerListView.EmplaceUserData<FEntityListViewItemData>(ItemEntity).Entity = Entity;

        if (Registry.HasAny<FSelectedInEditorComponent>(Entity))
        {
            OutlinerListView.Get<FTreeNodeState>(ItemEntity).bSelected = true;
        }

        if (Registry.HasAny<SDisabledTag>(Entity))
        {
            OutlinerListView.Get<FTreeNodeState>(ItemEntity).bDisabled = true;
        }

        if (Registry.HasAny<SScriptDisabledTag>(Entity))
        {
            OutlinerListView.Get<FTreeNodeState>(ItemEntity).bSecondaryToggled = true;
        }

        // Only show an expander if the entity actually has child entities; lazy expansion populates them.
        const bool bHasChildren = Registry.GetHierarchy().GetChildCount(Entity) > 0;
        OutlinerListView.MarkHasLazyChildren(ItemEntity, bHasChildren);

        return ItemEntity;
    }

    void FSceneEditorTool::BuildEntityTooltip(ECS::FEntity Entity, FTreeNodeDisplay& Display)
    {
        if (Display.bTooltipBuilt)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Entity) || !Registry.HasAll<SNameComponent>(Entity))
        {
            return;
        }

        const SNameComponent& NameComponent = Registry.Get<SNameComponent>(Entity);
        const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<SPrefabInstanceComponent>(Entity);
        const bool bIsPrefabInstanceRoot = PrefabInstance != nullptr && PrefabInstance->bIsRoot;
        const bool bIsLockedPrefabChild = PrefabInstance != nullptr && !PrefabInstance->bIsRoot;

        // A styled tooltip of type icon and name, a dim subtitle, then component chips.
        const char* TypeIcon = bIsPrefabInstanceRoot ? LE_ICON_PACKAGE_VARIANT_CLOSED
                             : bIsLockedPrefabChild   ? LE_ICON_LOCK
                                                      : LE_ICON_CUBE;
        Display.TooltipTitle = FString(TypeIcon) + " " + *NameComponent.Name;

        if (bIsLockedPrefabChild)
        {
            Display.TooltipSubtitle = "Prefab child #" + Format("{}", (Entity).Value) + ", hierarchy locked";
        }
        else if (bIsPrefabInstanceRoot)
        {
            Display.TooltipSubtitle = "Prefab instance #" + Format("{}", (Entity).Value);
        }
        else
        {
            Display.TooltipSubtitle = "Entity #" + Format("{}", (Entity).Value);
        }

        Display.TooltipChipHeader = "COMPONENTS";
        Display.TooltipChips.Reset();
        ECS::Utils::ForEachComponent(Registry, Entity, [&](void*, const ECS::FSparseSet&, CStruct* StructType)
        {
            FString Chip = LE_ICON_PUZZLE " ";
            Chip += SceneEditorToolInternal::FriendlyComponentName(*StructType->MakeDisplayName());
            Display.TooltipChips.Emplace(Move(Chip));
        });
        if (Display.TooltipChips.IsEmpty())
        {
            Display.TooltipChips.Emplace("(none)");
        }

        Display.bTooltipBuilt = true;
    }

    void FSceneEditorTool::RemoveEntityFromOutliner(ECS::FEntity Entity)
    {
        auto It = EntityToTreeNode.Find(Entity);
        if (It == nullptr)
        {
            return;
        }

        // RemoveNode tears down the subtree; walk hierarchy first to clear EntityToTreeNode for descendants.
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Registry.IsValid(Entity))
        {
            Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
            {
                RemoveEntityFromOutliner(Child);
            });
        }

        OutlinerListView.RemoveNode(*It);
        EntityToTreeNode.Remove(Entity);
    }

    void FSceneEditorTool::ReparentEntityInOutliner(ECS::FEntity Entity)
    {
        // Remember the old tree parent before the move; it may lose its last child here.
        ECS::FEntity OldParent = ECS::NullEntity;
        if (auto It = EntityToTreeNode.Find(Entity); It != nullptr)
        {
            FTreeNodeID ParentNode = OutlinerListView.GetParentNode(*It);
            if (ParentNode.IsValid())
            {
                OldParent = OutlinerListView.Get<FEntityListViewItemData>(ParentNode).Entity;
            }
        }

        // Drop and re-add the row; new parent's lazy children rebuild on next expand.
        RemoveEntityFromOutliner(Entity);
        AddEntityToOutliner(Entity);

        // The old parent's expander is stale if that was its only child.
        RefreshOutlinerExpander(OldParent);
    }

    void FSceneEditorTool::RefreshOutlinerExpander(ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity)
        {
            return;
        }
        auto It = EntityToTreeNode.Find(Entity);
        if (It == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        const bool bHasChildren = Registry.GetHierarchy().GetChildCount(Entity) > 0;
        OutlinerListView.MarkHasLazyChildren((*It), bHasChildren);
    }

    void FSceneEditorTool::RevealEntityInOutliner(ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Entity) || !IsOutlinerEntityVisible(Entity))
        {
            return;
        }

        // Newly-spawned rows are queued; without this a select-on-spawn would find no node.
        FlushOutlinerPending();

        // Children are lazy, so each level has to be opened top-down before the next has a node.
        TVector<ECS::FEntity> Chain;
        for (ECS::FEntity Cursor = Entity; Cursor != ECS::NullEntity && Chain.Num() < 64; )
        {
            Chain.Add(Cursor);

            Cursor = Registry.GetHierarchy().GetParent(Cursor);
        }

        // Root-down, skipping the entity itself (index 0).
        for (int32 i = Chain.Num() - 1; i >= 1; --i)
        {
            auto It = EntityToTreeNode.Find(Chain[i]);
            if (It != nullptr)
            {
                OutlinerListView.ExpandNode((*It), OutlinerContext);
            }
        }

        auto It = EntityToTreeNode.Find(Entity);
        if (It != nullptr)
        {
            OutlinerListView.RequestScrollToNode(*It);
        }
    }

    void FSceneEditorTool::BuildEntityChildren(FTreeListView& Tree, FTreeNodeID Item)
    {
        FEntityListViewItemData& Data = Tree.Get<FEntityListViewItemData>(Item);
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Data.Entity))
        {
            return;
        }

        // Skips filtered-out children and ones already present from an on_construct race.
        Registry.GetHierarchy().ForEachChild(Data.Entity, [&](ECS::FEntity Child)
        {
            if (!IsOutlinerEntityVisible(Child))
            {
                return;
            }
            if (EntityToTreeNode.Contains(Child))
            {
                return;
            }

            AddEntityToOutliner(Child);
        });
    }

    void FSceneEditorTool::OnOutlinerEntityConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (Registry.HasAny<FHideInSceneOutliner>(Entity))
        {
            return;
        }
        // Defer to next flush, since the parent link may not be set yet.
        PendingOutlinerAdds.Add(Entity);
    }

    void FSceneEditorTool::OnOutlinerEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        (void)Registry;

        // Deleting the last child must drop the parent's twisty, and the parent link is still intact here.
        ECS::FEntity ParentEntity = ECS::NullEntity;
        if (auto It = EntityToTreeNode.Find(Entity); It != nullptr)
        {
            FTreeNodeID ParentNode = OutlinerListView.GetParentNode(*It);
            if (ParentNode.IsValid())
            {
                ParentEntity = OutlinerListView.Get<FEntityListViewItemData>(ParentNode).Entity;
            }
        }
        else
        {
            ParentEntity = GetSceneRegistry().GetHierarchy().GetParent(Entity);
        }

        PendingOutlinerRemovals.Add(Entity);

        // Skipped during a restore, which recreates every entity and reloads the table from the snapshot.
        if (!bRestoringTransaction)
        {
            PendingFolderRemovals.Add(Entity);
        }

        if (ParentEntity != ECS::NullEntity)
        {
            PendingExpanderRefresh.Add(ParentEntity);
        }
    }

    void FSceneEditorTool::FlushOutlinerRemovals()
    {
        if (PendingOutlinerRemovals.IsEmpty())
        {
            return;
        }

        THashSet<ECS::FEntity> Removed;
        Removed.Reserve(PendingOutlinerRemovals.Num());
        TVector<FTreeNodeID> Nodes;
        Nodes.Reserve(PendingOutlinerRemovals.Num());
        for (ECS::FEntity Entity : PendingOutlinerRemovals)
        {
            Removed.Add(Entity);
            if (auto It = EntityToTreeNode.Find(Entity); It != nullptr)
            {
                Nodes.Add(*It);
                EntityToTreeNode.Remove(Entity);
            }
        }
        OutlinerListView.RemoveNodes(Nodes);

        const auto IsRemoved = [&Removed](ECS::FEntity Entity) { return Removed.Contains(Entity); };
        PendingOutlinerAdds.RemoveAll(IsRemoved);

        if (!PendingFolderRemovals.IsEmpty())
        {
            if (SSceneFolderComponent* Folders = GetEditableSceneFolders())
            {
                Folders->RemoveEntitiesIf(IsRemoved);
            }
            for (ECS::FEntity Entity : PendingFolderRemovals)
            {
                EntityFolderCache.Remove(Entity);
            }
        }

        PendingOutlinerRemovals.Reset();
        PendingFolderRemovals.Reset();
    }

    void FSceneEditorTool::FlushOutlinerPending()
    {
        // Before the adds, so an entity destroyed after it was queued never gets a row.
        FlushOutlinerRemovals();

        // Iterate by index; AddEntityToOutliner could grow the queue.
        for (int32 i = 0; i < PendingOutlinerAdds.Num(); ++i)
        {
            AddEntityToOutliner(PendingOutlinerAdds[i]);
        }
        PendingOutlinerAdds.Reset();

        // The destroy has settled by now, and the refresh no-ops for parents that were removed too.
        for (ECS::FEntity Parent : PendingExpanderRefresh)
        {
            RefreshOutlinerExpander(Parent);
        }
        PendingExpanderRefresh.Reset();
    }

    namespace SceneEditorToolInternal
    {
        FString MakeFolderPath(const SSceneFolderComponent& Folders, uint32 FolderID)
        {
            FString Path;
            uint32 Cursor = FolderID;
            for (uint32 Guard = 0; Cursor != SSceneFolderComponent::NoFolder && Guard < 64; ++Guard)
            {
                const SSceneFolder* Folder = Folders.Find(Cursor);
                if (Folder == nullptr)
                {
                    break;
                }

                Path = Path.IsEmpty() ? FString(*Folder->Name) : FString(*Folder->Name) + "/" + Path;
                Cursor = Folder->ParentID;
            }
            return Path;
        }

        int32 GetFolderDepth(const SSceneFolderComponent& Folders, uint32 FolderID)
        {
            int32 Depth = 0;
            const SSceneFolder* Folder = Folders.Find(FolderID);
            while (Folder != nullptr && Folder->ParentID != SSceneFolderComponent::NoFolder && Depth < 64)
            {
                Folder = Folders.Find(Folder->ParentID);
                ++Depth;
            }
            return Depth;
        }
    }

    const SSceneFolderComponent* FSceneEditorTool::GetSceneFolders() const
    {
        if (!SupportsSceneFolders() || GetObservedWorld() == nullptr)
        {
            return nullptr;
        }

        return GetObservedWorld()->FindSceneFolders();
    }

    SSceneFolderComponent* FSceneEditorTool::GetEditableSceneFolders() const
    {
        if (!SupportsSceneFolders() || IsInspectingForeignWorld() || World == nullptr)
        {
            return nullptr;
        }

        return World->FindSceneFolders();
    }

    uint32 FSceneEditorTool::GetEntityFolderID(ECS::FEntity Entity) const
    {
        auto It = EntityFolderCache.Find(Entity);
        if (It != nullptr)
        {
            return (*It);
        }

        const SSceneFolderComponent* Folders = GetSceneFolders();
        return Folders != nullptr ? Folders->FindEntityFolder(Entity) : SSceneFolderComponent::NoFolder;
    }

    FTreeNodeID FSceneEditorTool::FindFolderNode(uint32 FolderID) const
    {
        auto It = FolderToTreeNode.Find(FolderID);
        return It != nullptr ? (*It) : InvalidTreeNode;
    }

    FString FSceneEditorTool::GetFolderPath(uint32 FolderID) const
    {
        const SSceneFolderComponent* Folders = GetSceneFolders();
        return Folders != nullptr ? SceneEditorToolInternal::MakeFolderPath(*Folders, FolderID) : FString();
    }

    FName FSceneEditorTool::MakeUniqueFolderName(uint32 ParentID) const
    {
        const SSceneFolderComponent* Folders = GetSceneFolders();
        return MakeUniqueName("New Folder", [Folders, ParentID](const FName& Name)
        {
            return Folders != nullptr && Algo::AnyOf(Folders->Folders, [&](const SSceneFolder& Folder) { return Folder.ParentID == ParentID && Folder.Name == Name; });
        }, " ", 2);
    }

    void FSceneEditorTool::BuildFolderNodes(FTreeListView& Tree)
    {
        FolderToTreeNode.Reset();
        EntityFolderCache.Reset();

        const SSceneFolderComponent* Folders = GetSceneFolders();
        if (Folders == nullptr || Folders->IsEmpty())
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();

        // Dead handles are dropped here rather than on every read; a foreign world is only inspected.
        if (SSceneFolderComponent* Editable = GetEditableSceneFolders())
        {
            for (SSceneFolder& Folder : Editable->Folders)
            {
                for (int32 i = Folder.Entities.Num() - 1; i >= 0; --i)
                {
                    if (!Registry.IsValid(Folder.Entities[i]))
                    {
                        Folder.Entities.RemoveAt(i);
                    }
                }
            }
        }

        // Shallowest first, so a folder's parent row always exists by the time the folder is created.
        TVector<const SSceneFolder*> Ordered;
        Ordered.Reserve(Folders->Folders.Num());
        for (const SSceneFolder& Folder : Folders->Folders)
        {
            Ordered.Add(&Folder);
        }

        Algo::Sort(Ordered, [Folders](const SSceneFolder* LHS, const SSceneFolder* RHS)
        {
            const int32 LHSDepth = SceneEditorToolInternal::GetFolderDepth(*Folders, LHS->ID);
            const int32 RHSDepth = SceneEditorToolInternal::GetFolderDepth(*Folders, RHS->ID);
            if (LHSDepth != RHSDepth)
            {
                return LHSDepth < RHSDepth;
            }
            if (LHS->Name != RHS->Name)
            {
                return LHS->Name < RHS->Name;
            }
            return LHS->ID < RHS->ID;
        });

        for (const SSceneFolder* Folder : Ordered)
        {
            FFixedString Label;
            Label.Append(LE_ICON_FOLDER).Append(" ").Append(*Folder->Name);

            // Hashed by id so a rebuild restores the folder's expansion state (entity rows carry no hash).
            constexpr uint64 FolderNodeHashSalt = 0xF01DE4ull << 32;

            const FTreeNodeID ParentNode = FindFolderNode(Folder->ParentID);
            const FTreeNodeID Node = Tree.CreateNode(ParentNode, FStringView(Label.GetData(), Label.Len()), FolderNodeHashSalt | Folder->ID);
            FolderToTreeNode[Folder->ID] = Node;

            Tree.EmplaceUserData<FEntityListViewItemData>(Node).FolderID = Folder->ID;

            FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(Node);
            Display.IconText = LE_ICON_FOLDER;
            Display.IconColor = EditorColors::AccentAlt();
            Display.bAllowRenaming = true;
            Display.bShowDisabledIcon = true;
            Display.TooltipTitle = FString(LE_ICON_FOLDER " ") + *Folder->Name;
            Display.TooltipSubtitle = "Outliner folder, organization only";
            Display.bTooltipBuilt = true;

            for (ECS::FEntity Member : Folder->Entities)
            {
                if (Registry.IsValid(Member))
                {
                    EntityFolderCache[Member] = Folder->ID;
                }
            }
        }

        // A folder reads as hidden only when everything inside it is.
        for (const SSceneFolder* Folder : Ordered)
        {
            TVector<ECS::FEntity> Contents;
            CollectFolderEntities(Folder->ID, Contents, true);
            if (Contents.IsEmpty())
            {
                continue;
            }

            bool bAllHidden = true;
            for (ECS::FEntity Member : Contents)
            {
                if (!Registry.HasAny<SDisabledTag>(Member))
                {
                    bAllHidden = false;
                    break;
                }
            }

            Tree.Get<FTreeNodeState>(FindFolderNode(Folder->ID)).bDisabled = bAllHidden;
        }
    }

    void FSceneEditorTool::CollectFolderEntities(uint32 FolderID, TVector<ECS::FEntity>& OutEntities, bool bRecursive) const
    {
        const SSceneFolderComponent* Folders = GetSceneFolders();
        if (Folders == nullptr)
        {
            return;
        }

        TVector<uint32> FolderIDs;
        FolderIDs.Add(FolderID);
        if (bRecursive)
        {
            Folders->CollectDescendants(FolderID, FolderIDs);
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        for (uint32 ID : FolderIDs)
        {
            const SSceneFolder* Folder = Folders->Find(ID);
            if (Folder == nullptr)
            {
                continue;
            }

            for (ECS::FEntity Member : Folder->Entities)
            {
                if (Registry.IsValid(Member))
                {
                    OutEntities.Add(Member);
                }
            }
        }
    }

    ECS::FEntity FSceneEditorTool::GetSceneFolderOwner() const
    {
        if (World == nullptr)
        {
            return ECS::NullEntity;
        }

        // The folder table lives on the world's singleton entity, which has no public accessor.
        for (ECS::FEntity Entity : World->GetEntityRegistry().View<FSingletonEntityTag>())
        {
            return Entity;
        }

        return ECS::NullEntity;
    }

    void FSceneEditorTool::BeginFolderTransaction()
    {
        const ECS::FEntity Owner = GetSceneFolderOwner();
        if (Owner == ECS::NullEntity)
        {
            BeginTransaction();
            return;
        }

        TVector<ECS::FEntity> Targets;
        Targets.Add(Owner);
        BeginComponentTransaction(Targets, SSceneFolderComponent::StaticStruct());
    }

    void FSceneEditorTool::RecordPrefabOverrideSnapshot(const TVector<ECS::FEntity>& Entities)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();

        // The ledger sits on the instance root, an ancestor, so the whole chain up is recorded.
        TVector<ECS::FEntity> Chain;
        for (ECS::FEntity Entity : Entities)
        {
            ECS::FEntity Cursor = Entity;
            for (uint32 Guard = 0; Cursor != ECS::NullEntity && Registry.IsValid(Cursor) && Guard < 64; ++Guard)
            {
                Chain.AddUnique(Cursor);

                Cursor = Registry.GetHierarchy().GetParent(Cursor);
            }
        }

        RecordComponentSnapshot(Chain, SPrefabOverrideComponent::StaticStruct());
    }

    void FSceneEditorTool::RecordSceneFolderSnapshot()
    {
        const ECS::FEntity Owner = GetSceneFolderOwner();
        if (Owner == ECS::NullEntity)
        {
            return;
        }

        TVector<ECS::FEntity> Targets;
        Targets.Add(Owner);
        RecordComponentSnapshot(Targets, SSceneFolderComponent::StaticStruct());
    }

    uint32 FSceneEditorTool::CreateSceneFolder(const FName& Name, uint32 ParentID)
    {
        if (!SupportsSceneFolders() || IsInspectingForeignWorld() || World == nullptr)
        {
            return SSceneFolderComponent::NoFolder;
        }

        BeginFolderTransaction();
        const uint32 NewFolder = World->GetSceneFolders().CreateFolder(Name, ParentID);
        EndTransaction("Create Folder");

        OutlinerListView.MarkTreeDirty();
        MarkSceneDirty();
        return NewFolder;
    }

    void FSceneEditorTool::RenameSceneFolder(uint32 FolderID, FStringView NewName)
    {
        SSceneFolderComponent* Folders = GetEditableSceneFolders();
        if (Folders == nullptr || Folders->Find(FolderID) == nullptr || NewName.IsEmpty())
        {
            return;
        }

        BeginFolderTransaction();
        Folders->RenameFolder(FolderID, FName(*FString(NewName.GetData(), NewName.Len())));
        EndTransaction("Rename Folder");

        MarkSceneDirty();
    }

    void FSceneEditorTool::DeleteSceneFolder(uint32 FolderID, bool bDeleteContents)
    {
        SSceneFolderComponent* Folders = GetEditableSceneFolders();
        if (Folders == nullptr || Folders->Find(FolderID) == nullptr)
        {
            return;
        }

        TVector<ECS::FEntity> Contents;
        if (bDeleteContents)
        {
            CollectFolderEntities(FolderID, Contents, true);
        }

        TVector<uint32> Doomed;
        Doomed.Add(FolderID);
        Folders->CollectDescendants(FolderID, Doomed);

        // The contents die in the folder's own transaction, so one undo brings back both.
        if (Contents.IsEmpty())
        {
            BeginFolderTransaction();
        }
        else
        {
            BeginDestroyTransaction(Contents);
            RecordSceneFolderSnapshot();
        }

        // Deepest first, so each folder's survivors land in a parent that is still there.
        for (int32 i = Doomed.Num() - 1; i >= 0; --i)
        {
            Folders->RemoveFolder(Doomed[i]);
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        for (ECS::FEntity Entity : Contents)
        {
            // A member nested under another member already went with its parent.
            if (Registry.IsValid(Entity))
            {
                World->DestroyEntity(Entity);
            }
        }
        EndTransaction("Delete Folder");

        OutlinerListView.MarkTreeDirty();
        MarkSceneDirty();
    }

    void FSceneEditorTool::MoveFolderIntoFolder(uint32 FolderID, uint32 NewParentID)
    {
        SSceneFolderComponent* Folders = GetEditableSceneFolders();
        if (Folders == nullptr)
        {
            return;
        }

        BeginFolderTransaction();
        if (!Folders->SetFolderParent(FolderID, NewParentID))
        {
            AbortTransaction();
            return;
        }
        EndTransaction("Move Folder");

        OutlinerListView.MarkTreeDirty();
        MarkSceneDirty();
    }

    void FSceneEditorTool::MoveEntitiesToFolder(const TVector<ECS::FEntity>& Entities, uint32 FolderID)
    {
        if (!SupportsSceneFolders() || IsInspectingForeignWorld())
        {
            return;
        }

        // A null table is fine when unfiling, since the move still detaches from the entity parent.
        SSceneFolderComponent* Folders = GetEditableSceneFolders();
        if (FolderID != SSceneFolderComponent::NoFolder && (Folders == nullptr || Folders->Find(FolderID) == nullptr))
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();

        TVector<ECS::FEntity> Moved;
        Moved.Reserve(Entities.Num());

        // Filing a parented entity detaches it, so the links travel with the folder table.
        BeginRelationshipTransaction(Entities);
        RecordSceneFolderSnapshot();

        for (ECS::FEntity Entity : Entities)
        {
            if (!IsOutlinerEntityVisible(Entity))
            {
                continue;
            }

            const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<SPrefabInstanceComponent>(Entity);
            if (PrefabInstance != nullptr && !PrefabInstance->bIsRoot)
            {
                continue;
            }

            // Folders only hold unparented entities, so filing one detaches it from its entity parent.
            if (Registry.GetHierarchy().GetParent(Entity) != ECS::NullEntity)
            {
                ECS::Utils::ReparentEntity(Registry, Entity, ECS::NullEntity);
            }

            if (Folders != nullptr)
            {
                Folders->AssignEntity(Entity, FolderID);
            }

            if (FolderID == SSceneFolderComponent::NoFolder)
            {
                EntityFolderCache.Remove(Entity);
            }
            else
            {
                EntityFolderCache[Entity] = FolderID;
            }

            Moved.Add(Entity);
        }

        if (Moved.IsEmpty())
        {
            AbortTransaction();
            return;
        }
        EndTransaction("Move To Folder");

        for (ECS::FEntity Entity : Moved)
        {
            ReparentEntityInOutliner(Entity);
        }

        MarkSceneDirty();
    }

    void FSceneEditorTool::SelectFolderContents(uint32 FolderID)
    {
        TVector<ECS::FEntity> Contents;
        CollectFolderEntities(FolderID, Contents, true);

        ClearSelectedEntities();
        for (ECS::FEntity Entity : Contents)
        {
            AddSelectedEntity(Entity);
        }
    }

    void FSceneEditorTool::SetFolderContentsHidden(uint32 FolderID, bool bHidden)
    {
        TVector<ECS::FEntity> Contents;
        CollectFolderEntities(FolderID, Contents, true);
        if (Contents.IsEmpty())
        {
            return;
        }

        // A pending rebuild re-derives every row's state from the registry, so stale ids are left alone.
        const bool bRowsCurrent = !OutlinerListView.IsDirty();

        ECS::FRegistry& Registry = GetSceneRegistry();
        for (ECS::FEntity Entity : Contents)
        {
            // Recorded in the prefab ledger, or the next refresh prunes the tag and unhides the instance.
            if (bHidden)
            {
                Registry.EmplaceOrReplace<SDisabledTag>(Entity);
                CPrefab::NoteComponentAdded(Registry, Entity, SDisabledTag::StaticStruct());
            }
            else
            {
                Registry.Remove<SDisabledTag>(Entity);
                CPrefab::NoteComponentRemoved(Registry, Entity, SDisabledTag::StaticStruct());
            }

            auto It = EntityToTreeNode.Find(Entity);
            if (bRowsCurrent && It != nullptr && OutlinerListView.IsValid(*It))
            {
                OutlinerListView.Get<FTreeNodeState>(*It).bDisabled = bHidden;
            }
        }

        if (const SSceneFolderComponent* Folders = GetSceneFolders(); Folders != nullptr && bRowsCurrent)
        {
            TVector<uint32> Subfolders;
            Folders->CollectDescendants(FolderID, Subfolders);
            for (uint32 Subfolder : Subfolders)
            {
                const FTreeNodeID Node = FindFolderNode(Subfolder);
                if (OutlinerListView.IsValid(Node))
                {
                    OutlinerListView.Get<FTreeNodeState>(Node).bDisabled = bHidden;
                }
            }
        }

        MarkSceneEntitiesDirty(Contents);
    }

    void FSceneEditorTool::DrawFolderContextMenu(uint32 FolderID)
    {
        const SSceneFolderComponent* Folders = GetSceneFolders();
        const SSceneFolder* Folder = Folders != nullptr ? Folders->Find(FolderID) : nullptr;
        if (Folder == nullptr)
        {
            return;
        }

        TVector<ECS::FEntity> Contents;
        CollectFolderEntities(FolderID, Contents, true);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(8, 8));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,   ImVec2(8, 4));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,  ImVec2(8, 4));

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::AccentAlt());
        ImGui::TextUnformatted(LE_ICON_FOLDER_OPEN);
        ImGui::PopStyleColor();
        ImGui::SameLine();
        ImGui::TextUnformatted(*Folder->Name);
        ImGui::SameLine();
        ImGui::TextDisabled("(%d)", Contents.Num());

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Subfolder"))
        {
            PendingFolderRename = CreateSceneFolder(MakeUniqueFolderName(FolderID), FolderID);
        }

        if (ImGui::MenuItem(LE_ICON_PENCIL " Rename", "F2"))
        {
            PendingFolderRename = FolderID;
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_SELECT_GROUP " Select Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SelectFolderContents(FolderID);
        }

        if (ImGui::MenuItem(LE_ICON_EYE_OFF " Hide Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SetFolderContentsHidden(FolderID, true);
        }

        if (ImGui::MenuItem(LE_ICON_EYE " Show Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SetFolderContentsHidden(FolderID, false);
        }

        if (ImGui::BeginMenu(LE_ICON_FOLDER_MOVE " Move Folder Into"))
        {
            if (ImGui::MenuItem(LE_ICON_HOME " Root", nullptr, false, Folder->ParentID != SSceneFolderComponent::NoFolder))
            {
                MoveFolderIntoFolder(FolderID, SSceneFolderComponent::NoFolder);
            }

            ImGui::Separator();

            for (const SSceneFolder& Candidate : Folders->Folders)
            {
                if (Candidate.ID == FolderID || Folders->IsDescendantOf(Candidate.ID, FolderID))
                {
                    continue;
                }

                const FString Label = FString(LE_ICON_FOLDER " ") + SceneEditorToolInternal::MakeFolderPath(*Folders, Candidate.ID);
                if (ImGui::MenuItem(*Label, nullptr, false, Candidate.ID != Folder->ParentID))
                {
                    MoveFolderIntoFolder(FolderID, Candidate.ID);
                }
            }

            ImGui::EndMenu();
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_FOLDER_REMOVE " Delete Folder"))
        {
            DeleteSceneFolder(FolderID, false);
        }
        ImGuiX::TextTooltip("{}", "Removes the folder. Its contents move up to the parent folder.");

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
        if (ImGui::MenuItem(LE_ICON_TRASH_CAN " Delete Folder and Contents"))
        {
            DeleteSceneFolder(FolderID, true);
        }
        ImGui::PopStyleColor();
        ImGuiX::TextTooltip("{}", "Deletes the folder and every entity inside it.");

        ImGui::PopStyleVar(3);
    }

    void FSceneEditorTool::DrawMoveToFolderMenuItems(const TVector<ECS::FEntity>& Entities)
    {
        if (!SupportsSceneFolders() || IsInspectingForeignWorld() || Entities.IsEmpty())
        {
            return;
        }

        if (!ImGui::BeginMenu(LE_ICON_FOLDER_MOVE " Move to Folder"))
        {
            return;
        }

        if (ImGui::MenuItem(LE_ICON_HOME " Root"))
        {
            MoveEntitiesToFolder(Entities, SSceneFolderComponent::NoFolder);
        }

        if (const SSceneFolderComponent* Folders = GetSceneFolders())
        {
            if (!Folders->IsEmpty())
            {
                ImGui::Separator();
            }

            for (const SSceneFolder& Folder : Folders->Folders)
            {
                const FString Label = FString(LE_ICON_FOLDER " ") + SceneEditorToolInternal::MakeFolderPath(*Folders, Folder.ID);
                if (ImGui::MenuItem(*Label))
                {
                    MoveEntitiesToFolder(Entities, Folder.ID);
                }
            }
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Folder..."))
        {
            const uint32 NewFolder = CreateSceneFolder(MakeUniqueFolderName(SSceneFolderComponent::NoFolder), SSceneFolderComponent::NoFolder);
            MoveEntitiesToFolder(Entities, NewFolder);
            PendingFolderRename = NewFolder;
        }

        ImGui::EndMenu();
    }

    void FSceneEditorTool::DrawNewFolderButton(float ButtonSize)
    {
        if (!SupportsSceneFolders())
        {
            return;
        }

        ImGui::SameLine();
        ImGui::BeginDisabled(IsInspectingForeignWorld());
        if (ImGuiX::IconButton(LE_ICON_FOLDER_PLUS, "##NewSceneFolder", EditorColors::U32(EditorColors::AccentAlt()), ImVec2(ButtonSize, ButtonSize)))
        {
            PendingFolderRename = CreateSceneFolder(MakeUniqueFolderName(SSceneFolderComponent::NoFolder), SSceneFolderComponent::NoFolder);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("New folder. Folders group entities in the outliner only.");
        }
        ImGui::EndDisabled();
    }

    FTransform FSceneEditorTool::GetNewEntitySpawnTransform() const
    {
        return GetCameraSpawnTransform();
    }

    void FSceneEditorTool::RunTransacted(FName Label, const TFunction<void()>& Mutate, TVector<ECS::FEntity> Edited)
    {
        if (!Mutate)
        {
            return;
        }

        BeginTransaction(Move(Edited));
        Mutate();
        EndTransaction(Label);

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    void FSceneEditorTool::RunCreationTransacted(FName Label, const TFunction<void()>& Mutate)
    {
        if (!Mutate)
        {
            return;
        }

        BeginCreationTransaction();
        Mutate();
        EndTransaction(Label);

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    void FSceneEditorTool::RunDestroyTransacted(FName Label, const TVector<ECS::FEntity>& Doomed,
        const TFunction<void()>& Mutate)
    {
        if (!Mutate)
        {
            return;
        }

        BeginDestroyTransaction(Doomed);
        Mutate();
        EndTransaction(Label);

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    FString FSceneEditorTool::GetReparentRefusal(ECS::FEntity Entity, ECS::FEntity NewParent)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Entity) || (NewParent != ECS::NullEntity && !Registry.IsValid(NewParent)))
        {
            return "That entity no longer exists.";
        }

        if (Entity == NewParent || (NewParent != ECS::NullEntity && Registry.GetHierarchy().IsDescendantOf(NewParent, Entity)))
        {
            return "The new parent is inside the entity's own subtree, which would make a cycle.";
        }

        // Refresh mirrors a moved inherited node back, but a plain entity added beneath one stays and capture records it.
        const SPrefabInstanceComponent* Instance = Registry.TryGet<SPrefabInstanceComponent>(Entity);
        if (Instance != nullptr && !Instance->bIsRoot)
        {
            return "Cannot reparent prefab-instance children. Edit the source prefab instead.";
        }

        return FString();
    }

    bool FSceneEditorTool::ReparentEntityTransacted(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform, FString* OutRefusal)
    {
        const FString Refusal = GetReparentRefusal(Entity, NewParent);
        if (!Refusal.IsEmpty())
        {
            if (OutRefusal != nullptr)
            {
                *OutRefusal = Refusal;
            }
            return false;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();

        BeginRelationshipTransaction({ Entity }, NewParent);
        RecordSceneFolderSnapshot();
        ECS::Utils::ReparentEntity(Registry, Entity, NewParent, bKeepWorldTransform);

        // An attached entity is shown under its parent, so its folder would be a hidden second home.
        if (NewParent != ECS::NullEntity)
        {
            if (SSceneFolderComponent* Folders = GetEditableSceneFolders())
            {
                Folders->RemoveEntity(Entity);
            }
            EntityFolderCache.Remove(Entity);
        }

        EndTransaction("Reparent");

        ReparentEntityInOutliner(Entity);
        MarkSceneEntitiesDirty();
        bDetailsDirty = true;
        return true;
    }

    void FSceneEditorTool::SelectEntities(const TVector<ECS::FEntity>& Entities)
    {
        ClearSelectedEntities();
        for (int32 Index = 0; Index < Entities.Num(); ++Index)
        {
            AddSelectedEntity(Entities[Index]);
        }
    }

    void FSceneEditorTool::RunComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType, const TFunction<void()>& Mutate)
    {
        if (!Mutate)
        {
            return;
        }

        BeginComponentTransaction(TVector<ECS::FEntity>{ Entity }, ComponentType);
        Mutate();
        EndTransaction(Label);

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    void FSceneEditorTool::RemoveComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType)
    {
        BeginComponentTransaction(TVector<ECS::FEntity>{ Entity }, ComponentType);
        RemoveComponent(Entity, ComponentType);
        EndTransaction(Label);

        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    ECS::FEntity FSceneEditorTool::SpawnEntityTransacted(FName Name, FName TransactionLabel,
        const TFunction<void(ECS::FEntity)>& Decorate, const FTransform* SpawnTransform)
    {
        BeginCreationTransaction();

        const ECS::FEntity Created = World->ConstructEntity(Name, SpawnTransform != nullptr ? *SpawnTransform : GetNewEntitySpawnTransform());
        if (Created != ECS::NullEntity)
        {
            if (Decorate)
            {
                Decorate(Created);
            }

            OnEntityCreatedInScene(Created);
        }

        EndTransaction(TransactionLabel);

        if (Created != ECS::NullEntity)
        {
            SetSingleSelectedEntity(Created);
            MarkSceneEntitiesDirty();
        }

        return Created;
    }

    void FSceneEditorTool::CreateEntity()
    {
        SpawnEntityTransacted("Entity", "New Entity", nullptr);
    }

    void FSceneEditorTool::CreateEntityWithComponent(const CStruct* Component)
    {
        const FComponentOps* Ops = SceneEditorToolInternal::ResolveCreatableComponentOps(Component);
        if (Ops == nullptr)
        {
            return;
        }

        // A bare emplace, matching what this path has always done. It records no prefab override note.
        SpawnEntityTransacted(Component->MakeDisplayName(), "New Entity", [this, Ops](ECS::FEntity Created)
        {
            Ops->EmplaceDefault(GetSceneRegistry(), Created);
        });
    }

    void FSceneEditorTool::CreatePrimitiveEntity(CStaticMesh* PrimitiveMesh, const char* DisplayName)
    {
        if (PrimitiveMesh == nullptr)
        {
            return;
        }

        SpawnEntityTransacted(DisplayName, "New Primitive", [this, PrimitiveMesh](ECS::FEntity Created)
        {
            GetSceneRegistry().Emplace<SStaticMeshComponent>(Created).SetStaticMesh(PrimitiveMesh);
            SceneOps::AddPlacementCollision(GetSceneRegistry(), Created);
        });
    }

    TVector<ECS::FEntity> FSceneEditorTool::GetComponentEditTargets(ECS::FEntity Entity)
    {
        TVector<ECS::FEntity> Targets;

        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Entity))
        {
            return Targets;
        }

        // Apply to the whole selection when more than one entity is selected; otherwise just the focus entity.
        if (SelectedEntities.Num() > 1 && IsEntitySelected(Entity))
        {
            Targets.Reserve(SelectedEntities.Num());
            for (ECS::FEntity Selected : SelectedEntities)
            {
                if (Registry.IsValid(Selected))
                {
                    Targets.Add(Selected);
                }
            }
        }
        else
        {
            Targets.Add(Entity);
        }

        return Targets;
    }

    void FSceneEditorTool::ApplyAddComponentToTargets(const TVector<ECS::FEntity>& Targets, CStruct* PickedMetaType)
    {
        if (Targets.IsEmpty())
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();

        // Planned before the transaction, because opening one snapshots the whole registry.
        const SceneOps::FAddComponentPlan Plan = SceneOps::PlanAddComponent(Registry, Targets, PickedMetaType);

        const char* ComponentName = Plan.Component ? *Plan.Component->GetName() : "that component";

        if (!Plan.HasWork())
        {
            // Saying nothing is indistinguishable from the click not registering.
            if (Targets.Num() == 1)
            {
                ImGuiX::Notifications::NotifyWarning("This entity already has {0}.", ComponentName);
            }
            else
            {
                ImGuiX::Notifications::NotifyWarning("All {0} selected entities already have {1}.",
                    (uint32)Targets.Num(), ComponentName);
            }

            return;
        }

        BeginComponentTransaction(Plan.Missing, Plan.Component);
        RecordPrefabOverrideSnapshot(Plan.Missing);
        SceneOps::ApplyAddComponent(Registry, Plan, PickedMetaType);
        EndTransaction("Add Component");

        if (Plan.AlreadyPresent > 0)
        {
            ImGuiX::Notifications::NotifyInfo("Added {0} to {1} entities; {2} already had it.",
                Plan.Component ? *Plan.Component->GetName() : "component",
                (uint32)Plan.Missing.Num(), Plan.AlreadyPresent);
        }

        MarkSceneEntitiesDirty();
        OutlinerListView.MarkTreeDirty();
        bDetailsDirty = true;
    }

    namespace SceneEditorToolInternal
    {
        // Compact and purely vertical, so it scales to large component counts.
        constexpr ImGuiTableFlags GPickerTableFlags =
            ImGuiTableFlags_RowBg | ImGuiTableFlags_NoBordersInBody | ImGuiTableFlags_PadOuterX;

        // Maps a component Category to a representative icon; falls back to a generic component glyph.
        const char* PickerCategoryIcon(const FString& Name)
        {
            if (Name == "Rendering")   return LE_ICON_CUBE_OUTLINE;
            if (Name == "Lights")      return LE_ICON_LIGHTBULB;
            if (Name == "Environment") return LE_ICON_WEATHER_PARTLY_CLOUDY;
            if (Name == "Physics")     return LE_ICON_ATOM;
            if (Name == "Audio")       return LE_ICON_VOLUME_HIGH;
            if (Name == "AI")          return LE_ICON_ROBOT;
            if (Name == "Camera")      return LE_ICON_CAMERA;
            if (Name == "Animation")   return LE_ICON_RUN;
            if (Name == "Gameplay")    return LE_ICON_GAMEPAD_VARIANT;
            if (Name == "Networking")  return LE_ICON_LAN;
            if (Name == "Character")   return LE_ICON_ACCOUNT;
            if (Name == "Movement")    return LE_ICON_WALK;
            if (Name == "Effects")     return LE_ICON_FIRE;
            if (Name == "Foliage")     return LE_ICON_GRASS;
            if (Name == "Terrain")     return LE_ICON_TERRAIN;
            if (Name == "Destruction") return LE_ICON_HAMMER_WRENCH;
            if (Name == "UI")          return LE_ICON_VIEW_DASHBOARD;
            if (Name == "Prefab")      return LE_ICON_PACKAGE_VARIANT_CLOSED;
            return LE_ICON_PUZZLE_OUTLINE;
        }

        // Force-opens while a filter is active, so matches stay visible in a collapsed section.
        bool BeginPickerSection(const char* Icon, const char* Label, int32 Count, bool bForceOpen)
        {
            if (bForceOpen)
            {
                ImGui::SetNextItemOpen(true, ImGuiCond_Always);
            }

            FFixedString Header;
            Header.Append(Icon);
            Header.Append("  ");
            Header.Append(Label);
            Header.Append("  (");
            Header.Append(*Format("{}", Count));
            Header.Append(")");

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
            const bool bOpen = ImGui::CollapsingHeader(*Header,
                ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth);
            ImGui::PopStyleColor();
            return bOpen;
        }

        // Expects to be called between BeginTable and EndTable on a two-column table. SetDragPayload makes the row a drag source.
        bool DrawPickerRow(const void* ID, const char* Icon, const char* Label, const TFunction<void()>& SetDragPayload = {})
        {
            ImGui::PushID(ID);
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);

            const bool bClicked = ImGui::Selectable("##sel", false,
                ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap);

            if (SetDragPayload && ImGui::BeginDragDropSource())
            {
                SetDragPayload();
                ImGui::Text("%s  %s", Icon, Label);
                ImGui::EndDragDropSource();
            }

            ImGui::SameLine();
            // A soft slate tone keeps the icon column a rail rather than an accent stripe down a long list.
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
            ImGui::TextUnformatted(Icon);
            ImGui::PopStyleColor();

            ImGui::TableSetColumnIndex(1);
            ImGui::TextUnformatted(Label);

            ImGui::PopID();
            return bClicked;
        }
    }

    bool FSceneEditorTool::DrawAddableComponentList(const ImGuiTextFilter& Filter, const TVector<ECS::FEntity>& Targets, CStruct*& OutMetaType, CStruct*& OutStruct, bool* OutDragging)
    {
        struct FComponentEntry
        {
            CStruct* MetaType = nullptr;
            CStruct* Struct   = nullptr;   // reflected component
        };

        struct FComponentCategory
        {
            FString                  Name;
            TVector<FComponentEntry> Entries;
        };

        TVector<FComponentCategory> Categories;
        auto FindOrAddCategory = [&Categories](const FString& Name) -> FComponentCategory&
        {
            for (FComponentCategory& Cat : Categories)
            {
                if (Cat.Name == Name)
                {
                    return Cat;
                }
            }
            FComponentCategory& Added = Categories.EmplaceGetRef();
            Added.Name = Name;
            return Added;
        };

        static const FString DefaultCategoryName = "General";

        ForEachComponentStruct([&](CStruct* Struct)
        {
            CStruct* MetaType = Struct;

            if (Struct->HasMeta("HideInComponentList"))
            {
                return;
            }

            FFixedString DisplayName = Struct->MakeDisplayName();
            if (!ImGuiX::PassSearchFilter(Filter, *DisplayName)
                && !ImGuiX::PassSearchFilter(Filter, *SceneEditorToolInternal::FriendlyComponentName(*DisplayName)))
            {
                return;
            }

            FString CategoryName = Struct->HasMeta("Category")
                ? Struct->GetMeta("Category")
                : DefaultCategoryName;

            FComponentEntry NewEntry;
            NewEntry.MetaType = MetaType;
            NewEntry.Struct   = Struct;
            FindOrAddCategory(CategoryName).Entries.Add(NewEntry);
        });

        Algo::Sort(Categories, [](const FComponentCategory& LHS, const FComponentCategory& RHS)
        {
            // Push "General" to the bottom so categorized buckets surface first.
            const bool bLhsGeneral = (LHS.Name == DefaultCategoryName);
            const bool bRhsGeneral = (RHS.Name == DefaultCategoryName);
            if (bLhsGeneral != bRhsGeneral)
            {
                return !bLhsGeneral;
            }
            return LHS.Name < RHS.Name;
        });

        bool bPicked = false;
        const bool bFiltering = Filter.IsActive();

        ECS::FRegistry& Registry = GetSceneRegistry();

        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(6.0f, 3.0f));
        for (FComponentCategory& Category : Categories)
        {
            auto EntryName = [](const FComponentEntry& E) -> FString
            {
                return SceneEditorToolInternal::FriendlyComponentName(*E.Struct->MakeDisplayName());
            };
            Algo::Sort(Category.Entries, [&](const FComponentEntry& LHS, const FComponentEntry& RHS)
            {
                return EntryName(LHS) < EntryName(RHS);
            });

            ImGui::PushID(*Category.Name);

            const char* CategoryIcon = SceneEditorToolInternal::PickerCategoryIcon(Category.Name);
            if (SceneEditorToolInternal::BeginPickerSection(CategoryIcon, *Category.Name, Category.Entries.Num(), bFiltering))
            {
                if (ImGui::BeginTable("##Components", 2, SceneEditorToolInternal::GPickerTableFlags))
                {
                    ImGui::TableSetupColumn("##Icon", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                    ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthStretch);

                    for (const FComponentEntry& Entry : Category.Entries)
                    {
                        // The add skips targets that already hold it, so offering it would be offering a no-op.
                        bool bEveryTargetHasIt = !Targets.IsEmpty();
                        for (ECS::FEntity Target : Targets)
                        {
                            if (!ECS::Utils::HasComponent(Registry, Target, Entry.MetaType))
                            {
                                bEveryTargetHasIt = false;
                                break;
                            }
                        }

                        ImGui::BeginDisabled(bEveryTargetHasIt);

                        // The entry list is rebuilt every frame, and an unstable ID breaks press and release matching.
                        FFixedString DisplayName = Entry.Struct->MakeDisplayName();
                        TFunction<void()> SetDragPayload;
                        if (OutDragging != nullptr)
                        {
                            SetDragPayload = [OutDragging, &DisplayName, &Entry]
                            {
                                DragDrop::SetNewEntityPayload(FName(*DisplayName), Entry.Struct);
                                *OutDragging = true;
                            };
                        }
                        const FString Label = SceneEditorToolInternal::FriendlyComponentName(*DisplayName);
                        if (SceneEditorToolInternal::DrawPickerRow((void*)Entry.Struct, CategoryIcon, *Label, SetDragPayload))
                        {
                            OutMetaType = Entry.MetaType;
                            OutStruct   = Entry.Struct;
                            bPicked = true;
                        }

                        ImGui::EndDisabled();

                        // Outside the disabled scope, since a disabled item does not report hover.
                        if (bEveryTargetHasIt && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
                        {
                            ImGui::SetTooltip(Targets.Num() == 1
                                ? "This entity already has this component."
                                : "Every selected entity already has this component.");
                        }
                    }

                    ImGui::EndTable();
                }
            }

            ImGui::PopID();
        }
        ImGui::PopStyleVar();

        return bPicked;
    }

    void FSceneEditorTool::AddEntityToCopies(ECS::FEntity Entity)
    {
        GetSceneRegistry().EmplaceOrReplace<FCopiedTag>(Entity);
    }

    void FSceneEditorTool::RemoveEntityFromCopies(ECS::FEntity Entity)
    {
        GetSceneRegistry().Remove<FCopiedTag>(Entity);
    }

    void FSceneEditorTool::ClearCopies() const
    {
        GetSceneRegistry().ClearComponent<FCopiedTag>();
    }

    void FSceneEditorTool::CopyEntity(ECS::FEntity& To, ECS::FEntity From)
    {
        World->DuplicateEntity(To, From, &EditorEntityUtils::DefaultDuplicateFilter);
    }

    void FSceneEditorTool::CycleGuizmoOp()
    {
        EditorEntityUtils::CycleGizmoOp(GuizmoOp);
    }

    void FSceneEditorTool::RegisterDeselectAllAction()
    {
        // Steps aside with nothing selected, so a later Escape action (the world editor's stop play) gets the press.
        RegisterAction({
            .Name         = "Deselect All",
            .Category     = "Selection",
            .Description  = "Clear the entity selection, once Escape has nothing more specific to cancel",
            .DefaultChord = FInputChord{ImGuiKey_Escape},
            .Callback     = [this] { ClearSelectedEntities(); },
            .CanExecute   = [this] { return !SelectedEntities.IsEmpty(); },
            .Phase        = EEditorActionPhase::AfterViewport,
        });
    }

    void FSceneEditorTool::DrawViewportToolbar(const FUpdateContext& UpdateContext)
    {
        if (FInputViewportRegistry::Get().IsGameInputFocused())
        {
            return;
        }

        float ButtonSize = 0.0f;
        if (BeginViewportToolbarWindow(ButtonSize))
        {
            ImGui::BeginGroup();

            // Leading play/simulate controls (world only); draws its own trailing separator.
            DrawViewportToolbarPlayControls(ButtonSize);

            // Debug and view controls stay reachable mid-play, since the game-focused case returned earlier.
            DrawCameraControls(ButtonSize);

            ImGui::SameLine();
            ImGui::SeparatorEx(ImGuiSeparatorFlags_Vertical);
            ImGui::SameLine();

            DrawViewportOptions(ButtonSize);

            // Trailing editor-mode selector + active-mode toolbar (world only).
            if (!IsViewportPlaying())
            {
                DrawViewportToolbarModeSelector(ButtonSize);
            }

            ImGui::EndGroup();
        }
        EndViewportToolbarWindow();
    }

    void FSceneEditorTool::DrawCameraControls(float ButtonSize)
    {
        const ImVec2 BtnSize = ImVec2(ButtonSize, ButtonSize);
        float Speed = CameraState.Speed;

        if (ImGuiX::IconButton(LE_ICON_CAMERA, "##Camera", 0xFFFFFFFF, BtnSize))
        {
            ImGui::OpenPopup("CameraSettings");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Camera Speed: %.1fx", Speed);
        }

        if (ImGui::BeginPopup("CameraSettings", ImGuiWindowFlags_NoMove))
        {
            // The editor camera (EditorEntity) lives in the tool's own World, not the observed world.
            STransformComponent& CameraTransform = World->GetComponent<STransformComponent>(EditorEntity);

            ImGui::SeparatorText(LE_ICON_VIDEO " Camera Settings");

            bool bHasCameraLight = World->HasComponent<SPointLightComponent>(EditorEntity);
            ImGui::TextUnformatted("Camera Light");
            if (ImGuiX::IconButton(LE_ICON_LIGHTBULB, "Light"))
            {
                if (bHasCameraLight)
                {
                    World->RemoveComponent<SPointLightComponent>(EditorEntity);
                    bHasCameraLight = false;
                }
                else
                {
                    auto&& PL = World->EmplaceComponent<SPointLightComponent>(EditorEntity);
                    PL.Intensity = 50.0f;
                    PL.Attenuation = 50.0f;
                }
            }
            
            if (bHasCameraLight)
            {
                auto&& PL = World->GetComponent<SPointLightComponent>(EditorEntity);
                ImGuiX::SliderFloat("Intensity", &PL.Intensity, 0.0f, 300.0f);
                ImGuiX::SliderFloat("Attenuation", &PL.Attenuation, 0.0f, 200.0f);
                ImGui::ColorEdit3("Color", &PL.LightColor.x, ImGuiColorEditFlags_Float);
            }
            
            ImGui::Separator();
            
            ImGui::TextUnformatted("Movement Speed");
            if (ImGui::SliderFloat("##Speed", &Speed, 0.1f, 100.0f, "%.1fx"))
            {
                CameraState.Speed = Speed;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset##Speed"))
            {
                Speed = 1.0f;
                CameraState.Speed = 1.0f;
            }

            ImGui::Separator();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Accent());
            ImGui::TextUnformatted(LE_ICON_AXIS_ARROW);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGuiX::TextTooltip("Translation (Location)");
            FVector3 CameraLocation = World->GetEntityTransform(EditorEntity).GetLocation();
            if (ImGui::DragFloat3("T", Math::ValuePtr(CameraLocation), 0.01f))
            {
                CameraTransform.SetLocation(CameraLocation);
            }

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Success());
            ImGui::TextUnformatted(LE_ICON_ROTATE_360);
            ImGui::PopStyleColor();
            ImGuiX::TextTooltip("Rotation (Euler Angles)");
            ImGui::SameLine();
            const FQuat CameraRotation = CameraTransform.GetRotation();
            if (!Math::IsSameRotation(CameraRotation, CameraEulerRotationSource))
            {
                CameraEulerDegrees = CameraTransform.GetRotationAsEuler();
                CameraEulerRotationSource = CameraRotation;
            }

            if (ImGui::DragFloat3("R", Math::ValuePtr(CameraEulerDegrees), 0.01f))
            {
                CameraTransform.SetRotationFromEuler(CameraEulerDegrees);
                CameraEulerRotationSource = CameraTransform.GetRotation();
            }

            ImGui::Separator();
            if (ImGui::Button("Reset Position", ImVec2(-1, 0)))
            {
                World->GetComponent<STransformComponent>(EditorEntity).SetLocation(FVector3(0.0f));
            }
            if (ImGui::Button("Reset Rotation", ImVec2(-1, 0)))
            {
                World->GetComponent<STransformComponent>(EditorEntity).SetRotation(FQuat(1.0f, 0.0f, 0.0f, 0.0f));
            }
            ImGui::Spacing();
            if (ImGui::Button("Close", ImVec2(-1, 0)))
            {
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        if (ImGuiX::IconButton(LE_ICON_CROSSHAIRS, "##FocusSelection", 0xFFFFFFFF, BtnSize))
        {
            FocusViewportToEntity(GetLastSelectedEntity());
        }
        ImGuiX::TextTooltip("Focus on Selection (F)");
    }

    void FSceneEditorTool::DrawSnapSettingsPopup()
    {
        ImGui::Text("Snap Settings");
        ImGuiX::HelpMarker(
            "Constrains gizmo drags to fixed steps. Translate = world units. Rotate = degrees. "
            "Scale = multiplicative factor. Toggle quickly with the Snap button on the toolbar.");
        ImGui::Separator();

        if (ImGui::Checkbox("Enable Snap", &bGuizmoSnapEnabled))
        {
            PersistGizmoSettings();
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Header, EditorColors::WithAlpha(EditorColors::Accent(), 0.3f));
        bool bAnySettingDirty = false;

        if (ImGui::CollapsingHeader("Translation", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PushID("Translate");
            ImGui::Indent();
            ImGui::BeginDisabled(!bGuizmoSnapEnabled);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("0.1")) { GuizmoSnapTranslate = 0.1f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("1.0")) { GuizmoSnapTranslate = 1.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("5.0")) { GuizmoSnapTranslate = 5.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("10"))  { GuizmoSnapTranslate = 10.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("50"))  { GuizmoSnapTranslate = 50.0f; bAnySettingDirty = true; }
            if (ImGui::DragFloat("Value##Translation", &GuizmoSnapTranslate, 0.1f, 0.01f, 1000.0f, "%.2f units")) { bAnySettingDirty = true; }
            ImGui::EndDisabled();
            ImGui::Unindent();
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Rotation", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PushID("Rotate");
            ImGui::Indent();
            ImGui::BeginDisabled(!bGuizmoSnapEnabled);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("1 " LE_ICON_ANGLE_ACUTE))  { GuizmoSnapRotate = 1.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("5 " LE_ICON_ANGLE_ACUTE))  { GuizmoSnapRotate = 5.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("15 " LE_ICON_ANGLE_ACUTE)) { GuizmoSnapRotate = 15.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("45 " LE_ICON_ANGLE_ACUTE)) { GuizmoSnapRotate = 45.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("90 " LE_ICON_ANGLE_ACUTE)) { GuizmoSnapRotate = 90.0f; bAnySettingDirty = true; }
            if (ImGui::DragFloat("Value##Rotation", &GuizmoSnapRotate, 0.5f, 0.1f, 180.0f, "%.1f " LE_ICON_ANGLE_ACUTE)) { bAnySettingDirty = true; }
            ImGui::EndDisabled();
            ImGui::Unindent();
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Scale", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PushID("Scale");
            ImGui::Indent();
            ImGui::BeginDisabled(!bGuizmoSnapEnabled);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("0.1"))  { GuizmoSnapScale = 0.1f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("0.25")) { GuizmoSnapScale = 0.25f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("0.5"))  { GuizmoSnapScale = 0.5f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("1.0"))  { GuizmoSnapScale = 1.0f; bAnySettingDirty = true; }
            if (ImGui::DragFloat("Value##Scale", &GuizmoSnapScale, 0.01f, 0.01f, 10.0f, "%.2f")) { bAnySettingDirty = true; }
            ImGui::EndDisabled();
            ImGui::Unindent();
            ImGui::PopID();
        }

        if (bAnySettingDirty)
        {
            PersistGizmoSettings();
        }

        ImGui::PopStyleColor();
    }

    void FSceneEditorTool::DrawViewportOptions(float ButtonSize)
    {
        const ImVec2 BtnSize = ImVec2(ButtonSize, ButtonSize);

        ImColor IconColor = bWorldGridEnabled ? ImColor(EditorColors::Accent()) : ImColor(EditorColors::TextDim());
        if (ImGuiX::IconButton(LE_ICON_GRID, "##GridToggle", IconColor, BtnSize))
        {
            bWorldGridEnabled = !bWorldGridEnabled;
        }
        ImGuiX::TextTooltip("Toggle Grid");

        if (!IsViewportPlaying())
        {
            ImGui::SameLine();
            const bool bAnimates = World->AnimatesWhilePaused();
            const ImColor AnimColor = bAnimates ? ImColor(EditorColors::Accent()) : ImColor(EditorColors::TextDim());
            if (ImGuiX::IconButton(LE_ICON_ANIMATION_PLAY, "##PreviewAnimation", AnimColor, BtnSize))
            {
                World->SetAnimatesWhilePaused(!bAnimates);
            }
            ImGuiX::TextTooltip("Preview Animation: {}", bAnimates ? "On" : "Off");
        }

        ImGui::SameLine();

        const char* Icon = nullptr;
        switch (GuizmoOp)
        {
        case ImGuizmo::OPERATION::TRANSLATE: Icon = LE_ICON_AXIS_ARROW; break;
        case ImGuizmo::OPERATION::ROTATE:    Icon = LE_ICON_ROTATE_360; break;
        case ImGuizmo::OPERATION::SCALE:     Icon = LE_ICON_ARROW_TOP_RIGHT_BOTTOM_LEFT; break;

        // The editor only ever cycles between the three whole-transform modes.
        default:                             break;
        }

        if (ImGuiX::IconButton(Icon, "##GizmoMode", 0xFFFFFFFF, BtnSize))
        {
            CycleGuizmoOp();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Gizmo: %s (R)", ImGuiX::ImGuizmoOpToString(GuizmoOp).GetData());
        }

        ImGui::SameLine();

        const bool bIsLocalMode = (GuizmoMode == ImGuizmo::LOCAL);
        const char* ModeIcon = bIsLocalMode ? LE_ICON_AXIS_ARROW : LE_ICON_EARTH;
        const ImColor ModeIconColor = bIsLocalMode ? ImColor(EditorColors::Accent()) : ImColor(EditorColors::TextPrimary());
        if (ImGuiX::IconButton(ModeIcon, "##GizmoSpace", ModeIconColor, BtnSize))
        {
            ToggleGuizmoMode();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Gizmo Space: %s (X)", bIsLocalMode ? "Local" : "World");
        }

        if (bGuizmoSnapEnabled)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::WithAlpha(EditorColors::Accent(), 0.6f));
        }
        ImGui::SameLine();
        bool bSnapWasEnabled = bGuizmoSnapEnabled;
        if (ImGuiX::IconButton(LE_ICON_MAGNET, "##SnapToggle", 0xFFFFFFFF, BtnSize))
        {
            bGuizmoSnapEnabled = !bGuizmoSnapEnabled;
            PersistGizmoSettings();
        }
        if (bSnapWasEnabled)
        {
            ImGui::PopStyleColor();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Snap Settings (Click to toggle) (Right click for config)");
        }
        if (ImGui::IsItemClicked(ImGuiMouseButton_Right) || (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Middle)))
        {
            ImGui::OpenPopup("SnapSettingsPopup");
        }
        if (ImGui::BeginPopup("SnapSettingsPopup", ImGuiWindowFlags_NoMove))
        {
            DrawSnapSettingsPopup();
            ImGui::EndPopup();
        }

        ImGui::SameLine();
        // Shared with every world-owning tool; see FEditorTool::DrawViewModeButton.
        DrawViewModeButton(ButtonSize);

        ImGui::SameLine();
        if (ImGuiX::IconButton(LE_ICON_PLUS, "##AddToWorld", 0xFFFFFFFF, BtnSize))
        {
            ImGui::OpenPopup("AddToEntityMenu");
        }
        DrawAddToEntityOrWorldPopup();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Add something to the scene.");
        }

    }

    void FSceneEditorTool::ToggleGuizmoMode()
    {
        EditorEntityUtils::ToggleGizmoMode(GuizmoMode);
    }

    void FSceneEditorTool::UpdateCameraPreview()
    {
        bCameraPreviewActive = false;

        IRenderScene* RenderScene = World ? World->GetRenderer() : nullptr;
        if (RenderScene == nullptr)
        {
            return;
        }

        // A new scene can land at the freed one's address, so SetCaptureView's return is authoritative.
        if (RenderScene != CameraPreviewScene)
        {
            CameraPreviewScene  = RenderScene;
            CameraPreviewHandle = -1;
        }

        // A foreign observed world's selection has nothing to render, and a running game never previews.
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const ECS::FEntity Selected = GetLastSelectedEntity();
        const bool bWantPreview =
            AllowCameraPreview() &&
            !World->IsGameWorld() && !IsInspectingForeignWorld() &&
            Registry.IsValid(Selected) &&
            Registry.HasAll<SCameraComponent, STransformComponent>(Selected);

        if (!bWantPreview)
        {
            if (CameraPreviewHandle >= 0 && !RenderScene->SetCaptureView(CameraPreviewHandle, FViewVolume{}, false))
            {
                CameraPreviewHandle = -1;   // stale handle from a rebuilt scene
            }
            return;
        }

        // A non-active camera has no resolved ViewVolume, so the view is built from its transform.
        const SCameraComponent& Camera = Registry.Get<SCameraComponent>(Selected);
        const FTransform CameraWorld = World->GetEntityTransform(Selected);
        const FVector3 Position = CameraWorld.GetLocation();
        const FVector3 Forward  = CameraWorld.TransformDirection(FVector3(0.0f, 0.0f, 1.0f));
        const FVector3 Up       = CameraWorld.TransformDirection(FVector3(0.0f, 1.0f, 0.0f));

        // ViewVolume only tracks the property for the active camera, so a selected one would be stale.
        FViewVolume View(Camera.FOV, (float)CameraPreviewWidth / (float)CameraPreviewHeight);
        View.SetView(Position, Forward, Up);

        // If the first call rejects the handle, register against the live scene and retry once.
        for (int32 Attempt = 0; Attempt < 2; ++Attempt)
        {
            if (CameraPreviewHandle < 0)
            {
                CameraPreviewHandle = RenderScene->RegisterCaptureView(FUIntVector2(CameraPreviewWidth, CameraPreviewHeight));
                if (CameraPreviewHandle < 0)
                {
                    return;
                }
            }

            if (RenderScene->SetCaptureView(CameraPreviewHandle, View, true))
            {
                bCameraPreviewActive = true;
                return;
            }

            CameraPreviewHandle = -1;
        }
    }

    void FSceneEditorTool::DrawCameraPreviewOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize)
    {
        // Drag the top-left corner grip to resize, and the scale persists per tool.
        bCameraPreviewMouseOver = false;
        const int32 PreviewID = (bCameraPreviewActive && CameraPreviewHandle >= 0 && World->GetRenderer() != nullptr)
            ? World->GetRenderer()->GetCaptureDisplayResourceID(CameraPreviewHandle) : -1;
        if (PreviewID < 0)
        {
            bCameraPreviewResizing = false;
            return;
        }

        const float Margin = 14.0f;
        const ImVec2 Max(ViewportOrigin.x + ViewportSize.x - Margin,
                         ViewportOrigin.y + ViewportSize.y - Margin);

        const ImVec2 Mouse = ImGui::GetMousePos();
        if (bCameraPreviewResizing)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                // Bottom-right corner is the anchor; scale follows the dragged top-left corner.
                const float ScaleX = (Max.x - Mouse.x) / (float)CameraPreviewWidth;
                const float ScaleY = (Max.y - Mouse.y) / (float)CameraPreviewHeight;
                CameraPreviewScale = Math::Clamp(Math::Max(ScaleX, ScaleY), 0.25f, 1.5f);
            }
            else
            {
                bCameraPreviewResizing = false;
                PersistCameraPreviewScale();
            }
        }

        // Fit-clamp keeps the preview inside small viewports regardless of the saved scale.
        const float FitScale = Math::Min((ViewportSize.x * 0.85f) / (float)CameraPreviewWidth,
                                         (ViewportSize.y * 0.85f) / (float)CameraPreviewHeight);
        const float Scale = Math::Min(CameraPreviewScale, Math::Max(FitScale, 0.1f));
        const ImVec2 Size((float)CameraPreviewWidth * Scale, (float)CameraPreviewHeight * Scale);
        const ImVec2 Min(Max.x - Size.x, Max.y - Size.y);

        const float GripExtent = 14.0f;
        const bool bOverGrip = Mouse.x >= Min.x - 6.0f && Mouse.x <= Min.x + GripExtent &&
                               Mouse.y >= Min.y - 6.0f && Mouse.y <= Min.y + GripExtent;
        if (!bCameraPreviewResizing && bOverGrip &&
            ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            bCameraPreviewResizing = true;
        }
        bCameraPreviewMouseOver = bOverGrip || bCameraPreviewResizing;
        if (bCameraPreviewMouseOver)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
        }

        ImDrawList* DL = ImGui::GetWindowDrawList();
        DL->AddRectFilled(ImVec2(Min.x - 3.0f, Min.y - 18.0f), ImVec2(Max.x + 3.0f, Max.y + 3.0f),
            IM_COL32(0, 0, 0, 190), 4.0f);
        DL->AddText(ImVec2(Min.x + 2.0f, Min.y - 16.0f), IM_COL32(235, 235, 235, 220), "Camera Preview");
        DL->AddImage(ImGuiX::ToImTextureRef((uint32)PreviewID), Min, Max);
        DL->AddRect(Min, Max, IM_COL32(255, 255, 255, 110), 2.0f);

        // Diagonal corner ticks, brightened while hovered or dragging.
        const ImU32 GripCol = bCameraPreviewMouseOver ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 140);
        DL->AddLine(ImVec2(Min.x + 2.0f, Min.y + 9.0f),  ImVec2(Min.x + 9.0f,  Min.y + 2.0f), GripCol, 2.0f);
        DL->AddLine(ImVec2(Min.x + 2.0f, Min.y + 14.0f), ImVec2(Min.x + 14.0f, Min.y + 2.0f), GripCol, 2.0f);
    }

    void FSceneEditorTool::GatherVisualizerBindings(TVector<FVisualizerBinding>& OutBindings, bool bInteractiveOnly)
    {
        OutBindings.Reset();

        CComponentVisualizerRegistry& ComponentVisualizerRegistry = CComponentVisualizerRegistry::Get();
        ECS::FRegistry& Registry = GetSceneRegistry();

        // Memoized because a type's visualizer is fixed once registered; a new registration drops the table.
        THashMap<uint32, CComponentVisualizer*>& VisualizerByType = VisualizerCache;

        const int32 RegisteredVisualizers = ComponentVisualizerRegistry.GetVisualizers().Num();
        if (CachedVisualizerCount != static_cast<size_t>(RegisteredVisualizers))
        {
            VisualizerByType.Reset();
            CachedVisualizerCount = RegisteredVisualizers;
        }

        for (ECS::FSparseSet* StoragePtr : Registry.GetActiveStorages())
        {
            const ECS::FComponentTypeID ID = StoragePtr->GetTypeInfo().TypeID;
            const uint32 TypeHash = (uint32)ID;

            CComponentVisualizer* Visualizer = nullptr;
            const auto Cached = VisualizerByType.Find(TypeHash);
            if (Cached != nullptr)
            {
                Visualizer = (*Cached);
            }
            else
            {
                if (CStruct* StructType = FindComponentStructByTypeId(ID))
                {
                    Visualizer = ComponentVisualizerRegistry.GetComponentVisualizer(StructType);
                }
                VisualizerByType[TypeHash] = Visualizer;
            }

            if (Visualizer == nullptr)
            {
                continue;
            }

            if (bInteractiveOnly && !Visualizer->HasVisualization())
            {
                continue;
            }

            CStruct* SupportedType = Visualizer->GetSupportedComponentType();
            if (HiddenVisualizerTypes.Contains(SupportedType))
            {
                continue;
            }

            OutBindings.Emplace(StoragePtr, Visualizer, SupportedType);
        }
    }

    void FSceneEditorTool::GatherVisualizerEntities(TVector<ECS::FEntity>& OutEntities)
    {
        OutEntities.Reset();

        ECS::FRegistry& Registry = GetSceneRegistry();

        auto SelectedView = Registry.View<FSelectedInEditorComponent, ECS::Without<SDisabledTag>>();
        OutEntities.Reserve(SelectedView.Num());
        SelectedView.ForEach([&](ECS::FEntity SelectedEntity)
        {
            OutEntities.Add(SelectedEntity);
        });
    }

    void FSceneEditorTool::ExpandVisualizerEntities(TVector<ECS::FEntity>& InOutEntities)
    {
        const ECS::FHierarchy& Hierarchy = GetSceneRegistry().GetHierarchy();
        const int32 NumSelected = InOutEntities.Num();

        if (!bShowHierarchyVisualizers)
        {
            for (int32 i = 0; i < NumSelected; ++i)
            {
                Hierarchy.ForEachChild(InOutEntities[i], [&](ECS::FEntity Child) { InOutEntities.Add(Child); });
            }
            return;
        }

        // Each tree once, however many of its entities are selected.
        for (ECS::FEntity& Entity : InOutEntities)
        {
            Entity = Hierarchy.GetRoot(Entity);
        }
        Algo::Sort(InOutEntities);
        InOutEntities.SetNum(static_cast<int32>(Algo::Unique(InOutEntities) - InOutEntities.begin()));

        const int32 NumRoots = InOutEntities.Num();
        for (int32 i = 0; i < NumRoots; ++i)
        {
            Hierarchy.ForEachDescendant(InOutEntities[i], [&](ECS::FEntity Descendant) { InOutEntities.Add(Descendant); });
        }
    }

    bool FSceneEditorTool::HasVisualizerSubSelection() const
    {
        if (VisualizerInteraction.SelectedSubElement == Constants::kIndexNone || VisualizerInteraction.SelectedComponentType == nullptr)
        {
            return false;
        }

        const CComponentVisualizer* Visualizer =
            CComponentVisualizerRegistry::Get().GetComponentVisualizer(VisualizerInteraction.SelectedComponentType);

        return Visualizer != nullptr && Visualizer->ClaimsDeleteKey();
    }

    void FSceneEditorTool::BeginVisualizerTransaction(ECS::FEntity Entity, CStruct* ComponentType)
    {
        if (ComponentType == nullptr)
        {
            BeginTransaction();
            return;
        }

        const TVector<ECS::FEntity> Entities = { Entity };
        BeginComponentTransaction(Entities, ComponentType);
    }

    void FSceneEditorTool::EndVisualizerTransaction(FName Label)
    {
        EndTransaction(Label);
    }

    void FSceneEditorTool::MarkVisualizerSceneDirty(ECS::FEntity Entity)
    {
        MarkSceneEntitiesDirty({ Entity });
    }

    void FSceneEditorTool::DrawComponentVisualizerOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
        const SCameraComponent& Camera, bool bAllowInput)
    {
        VisualizerInteraction.BeginPass();

        ECS::FRegistry& Registry = GetSceneRegistry();

        FComponentVisualizerContext Context(VisualizerInteraction, this);
        Context.World = GetObservedWorld();
        Context.Registry = &Registry;
        Context.PDI = GetObservedWorld() != nullptr ? GetObservedWorld()->GetDebugInterface() : nullptr;
        Context.DrawList = ImGui::GetWindowDrawList();
        Context.View.SetFromCamera(Camera, ViewportOrigin, ViewportSize);
        Context.bViewportHovered = bViewportHovered;
        Context.bInputEnabled = bAllowInput && bViewportHovered;

        const bool bEnabled = bShowComponentVisualizers && bVisualizerHandlesEnabled && !IsInspectingForeignWorld();
        if (bEnabled)
        {
            GatherVisualizerBindings(VisualizerBindingScratch, true);

            TVector<ECS::FEntity>& Selected = VisualizerEntityScratch;
            GatherVisualizerEntities(Selected);

            if (Selected.IsEmpty())
            {
                VisualizerInteraction.ClearSelection();
            }
            else if (!VisualizerBindingScratch.IsEmpty())
            {
                ECS::Utils::PropagateTransforms(Registry);

                auto DrawFor = [&](ECS::FEntity Entity)
                {
                    for (const FVisualizerBinding& Binding : VisualizerBindingScratch)
                    {
                        if (!Binding.Storage->Contains(Entity))
                        {
                            continue;
                        }

                        Context.SetTarget(Entity, Binding.ComponentType);
                        Binding.Visualizer->DrawVisualization(Context);
                    }
                };

                // Serial and main-thread, so a huge selection is capped rather than stalling the frame.
                constexpr int32 kMaxInteractiveEntities = 64;
                const int32 Count = Math::Min(Selected.Num(), kMaxInteractiveEntities);

                for (int32 Index = 0; Index < Count; ++Index)
                {
                    const ECS::FEntity SelectedEntity = Selected[Index];
                    DrawFor(SelectedEntity);
                    Registry.GetHierarchy().ForEachChild(SelectedEntity, [&](ECS::FEntity Child)
                    {
                        DrawFor(Child);
                    });
                }

                // Claimed only with a handle picked, or Escape could never reach deselect for an entity with visualizers.
                if (Context.bInputEnabled && HasVisualizerSubSelection() && EditorKeyRouter::Consume(ImGuiKey_Escape))
                {
                    VisualizerInteraction.ClearSelection();
                }
            }
        }
        else
        {
            VisualizerInteraction.ClearSelection();
        }

        Context.FinishPass();
    }

    void FSceneEditorTool::EndFrame()
    {
        if (!bShowComponentVisualizers)
        {
            return;
        }

        GatherVisualizerBindings(VisualizerBindingScratch, false);
        if (VisualizerBindingScratch.IsEmpty())
        {
            return;
        }

        // Worker-visible storage, since a lambda never captures a thread_local and workers index this.
        TVector<ECS::FEntity>& DrawList = VisualizerEntityScratch;
        GatherVisualizerEntities(DrawList);

        if (DrawList.IsEmpty())
        {
            return;
        }
        ExpandVisualizerEntities(DrawList);

        ECS::FRegistry& Registry = GetSceneRegistry();
        ECS::Utils::PropagateTransforms(Registry);

        Jobs::ParallelFor((uint32)DrawList.Num(), [&](uint32 Index)
        {
            const ECS::FEntity Entity = DrawList[Index];
            for (const FVisualizerBinding& Binding : VisualizerBindingScratch)
            {
                if (Binding.Storage->Contains(Entity))
                {
                    Binding.Visualizer->Draw(World->GetDebugInterface(), Registry, Entity);
                }
            }
        }, 32);
    }

    void FSceneEditorTool::DrawDetailsPanel(bool bFocused)
    {
        const ECS::FEntity Entity = GetLastSelectedEntity();

        // PropertyTables hold raw component pointers; rebuild before drawing on focus change, invalidation, or dirty mark.
        const bool bEntityValid = (Entity != ECS::NullEntity) && GetSceneRegistry().IsValid(Entity);
        if (bEntityValid)
        {
            DrawComponentSearchBar();
        }

        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::PanelBg());
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);

        ImGui::BeginChild("Property Editor", ImVec2(0, 0), true);

        // A C# reload or a prefab refresh frees what a built table points at.
        const uint32 PrefabGeneration = CPrefab::GetDataGeneration();
        if (bDetailsScriptsReloaded || PrefabGeneration != DetailsPrefabGeneration)
        {
            bDetailsScriptsReloaded = false;
            DetailsPrefabGeneration = PrefabGeneration;

            // Dropped rather than rebuilt, since the old tables must not be touched again.
            PropertyTables.Reset();
            DetailsEntity = ECS::NullEntity;
            bDetailsDirty = true;
        }

        if (!bEntityValid)
        {
            if (DetailsEntity != ECS::NullEntity || !PropertyTables.IsEmpty())
            {
                PropertyTables.Reset();
                DetailsEntity = ECS::NullEntity;
            }
            bDetailsDirty = false;
        }
        else if (DetailsEntity != Entity || bDetailsDirty || !AreDetailsTablesCurrent())
        {
            RebuildPropertyTables(Entity);
            DetailsEntity = Entity;
            bDetailsDirty = false;
        }

        if (bEntityValid)
        {
            DrawEntityProperties(Entity);
        }
        else
        {
            DrawEmptyState(LE_ICON_INBOX, "Nothing selected", "Select an entity to view properties");
        }

        ImGui::EndChild();

        ImGui::PopStyleColor();
        ImGui::PopStyleVar();
    }

    // On the base, since the prefab editor's preview world is what GetSceneRegistry resolves.
    void FSceneEditorTool::PushRenameEntityModal(ECS::FEntity Entity)
    {
        ToolContext->PushModal("Rename Entity", ImVec2(450.0f, 0.0f), [this, Entity]() -> bool
        {
            ECS::FRegistry& Registry = GetSceneRegistry();
            if (!Registry.IsValid(Entity))
            {
                return true;
            }

            // Per modal rather than process-wide, so two rename dialogs cannot share a buffer.
            FFixedString& InputBuffer = TextModalBuffer;

            if (ImGui::IsWindowAppearing())
            {
                InputBuffer = *Registry.Get<SNameComponent>(Entity).Name;
            }
    
            ImGui::Text("Enter new name:");
            ImGui::Spacing();

            if (ImGui::IsWindowAppearing())
            {
                ImGui::SetKeyboardFocusHere();
            }
            ImGui::SetNextItemWidth(-1.0f);
            bool bShouldClose = ImGuiX::InputText("##Name", InputBuffer, ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll);
    
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            constexpr float ButtonWidth = 100.0f;
            const float AvailWidth = ImGui::GetContentRegionAvail().x;
            ImGui::SetCursorPosX((AvailWidth - ButtonWidth * 2 - ImGui::GetStyle().ItemSpacing.x) * 0.5f);
    
            if (ImGui::Button("OK", ImVec2(ButtonWidth, 0.0f)) || bShouldClose)
            {
                RenameEntityTransacted(Entity, *InputBuffer);
                return true;
            }

            ImGui::SameLine();

            if (ImGui::Button("Cancel", ImVec2(ButtonWidth, 0.0f)))
            {
                return true;
            }

            return false;
        });
    }

    void FSceneEditorTool::RenameEntityTransacted(ECS::FEntity Entity, FStringView NewName)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (!Registry.IsValid(Entity))
        {
            return;
        }

        BeginComponentTransaction({ Entity }, SNameComponent::StaticStruct());
        Registry.Get<SNameComponent>(Entity).Name = NewName;

        // Without this the next prefab refresh would replace the component and revert the rename.
        CPrefab::RecaptureComponentOverrides(Registry, Entity, SNameComponent::StaticStruct());
        EndTransaction("Rename");

        MarkSceneEntitiesDirty();

        // Update just this entity's row label rather than rebuilding the whole tree.
        if (auto* Node = EntityToTreeNode.Find(Entity))
        {
            EditorEntityUtils::RenameOutlinerRow(OutlinerListView.Get<FTreeNodeDisplay>(*Node), NewName);
        }
    }

    void FSceneEditorTool::PushAddTagModal(ECS::FEntity Entity)
    {
        ToolContext->PushModal("Add Tag", ImVec2(450.0f, 0.0f), [this, Entity]() -> bool
        {
            ECS::FRegistry& Registry = GetSceneRegistry();
            if (!Registry.IsValid(Entity))
            {
                return true;
            }

            if (ImGui::IsWindowAppearing())
            {
                TextModalBuffer.Reset();
                ImGui::SetKeyboardFocusHere();
            }

            ImGui::TextUnformatted("Tag name");
            ImGui::Spacing();

            ImGui::SetNextItemWidth(-1.0f);
            const bool bEnter = ImGuiX::InputText("##Tag", TextModalBuffer, ImGuiInputTextFlags_EnterReturnsTrue);

            const FName Tag = TextModalBuffer.IsEmpty() ? FName() : FName(*TextModalBuffer);
            const bool bExists = !Tag.IsNone() && ECS::Utils::EntityHasTag(Registry, Entity, Tag);
            if (bExists)
            {
                ImGui::TextColored(EditorColors::Warning(), "The entity already carries this tag.");
            }

            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();

            constexpr float ButtonWidth = 100.0f;
            const float AvailWidth = ImGui::GetContentRegionAvail().x;
            ImGui::SetCursorPosX((AvailWidth - ButtonWidth * 2 - ImGui::GetStyle().ItemSpacing.x) * 0.5f);

            ImGui::BeginDisabled(Tag.IsNone() || bExists);
            const bool bAdd = ImGui::Button("Add", ImVec2(ButtonWidth, 0.0f)) || (bEnter && !Tag.IsNone() && !bExists);
            ImGui::EndDisabled();
            if (bAdd)
            {
                RunTransacted("Add Tag", [&]()
                {
                    Registry.NamedStorage<STagComponent>(Tag).Emplace(Entity).Tag = Tag;
                }, { Entity });
                return true;
            }

            ImGui::SameLine();
            return ImGui::Button("Cancel", ImVec2(ButtonWidth, 0.0f));
        });
    }

    void FSceneEditorTool::DrawTagSection(ECS::FEntity Entity)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        TVector<FName> Tags;
        ECS::Utils::ForEachEntityTag(Registry, Entity, [&](const FName& Tag) { Tags.Add(Tag); });
        if (Tags.IsEmpty())
        {
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(LE_ICON_TAG " Tags");
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const ImGuiStyle& Style = ImGui::GetStyle();
        const float RightEdge = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
        const float CloseWidth = ImGui::CalcTextSize(LE_ICON_CLOSE).x + Style.FramePadding.x * 2.0f;

        FName Removed;
        ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::FrameBg());
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::FrameBg());
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::FrameBg());
        for (int32 Index = 0; Index < Tags.Num(); ++Index)
        {
            const FName& Tag = Tags[Index];
            ImGui::PushID(*Tag);

            // A chip wraps to the next line rather than running past the panel's edge.
            const float ChipWidth = ImGui::CalcTextSize(*Tag).x + Style.FramePadding.x * 2.0f + CloseWidth;
            if (Index > 0 && ImGui::GetItemRectMax().x + Style.ItemSpacing.x + ChipWidth <= RightEdge)
            {
                ImGui::SameLine();
            }

            ImGui::Button(*Tag);

            ImGui::SameLine(0.0f, 0.0f);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::Danger());
            if (ImGui::Button(LE_ICON_CLOSE))
            {
                Removed = Tag;
            }
            ImGui::PopStyleColor(2);
            ImGuiX::TextTooltip("Remove {}", *Tag);

            ImGui::PopID();
        }
        ImGui::PopStyleColor(3);

        if (!Removed.IsNone())
        {
            RunTransacted("Remove Tag", [&]()
            {
                Registry.NamedStorage<STagComponent>(Removed).RemoveEntity(Entity);
            }, { Entity });
        }

        ImGui::Spacing();
    }

    void FSceneEditorTool::DrawEntityProperties(ECS::FEntity Entity)
    {
        const bool bMultiSelect = SelectedEntities.Num() > 1 && IsEntitySelected(Entity);

        SNameComponent* NameComponent = GetSceneRegistry().TryGet<SNameComponent>(Entity);
        FName EntityName = NameComponent ? NameComponent->Name : Format("{}", (uint32)Entity);

        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 4.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

        constexpr ImGuiTableFlags Flags =
        ImGuiTableFlags_BordersOuter |
        ImGuiTableFlags_NoBordersInBodyUntilResize |
        ImGuiTableFlags_SizingFixedFit;

        if (ImGui::BeginTable("##EntityName", 1, Flags))
        {
            ImGui::TableSetupColumn("##Editor", ImGuiTableColumnFlags_WidthStretch);

            ImGui::TableNextColumn();
            ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, EditorColors::U32(EditorColors::RowBg()));

            ImGui::BeginHorizontal(*EntityName, ImVec2(ImGui::GetContentRegionAvail().x, 0.0f), 0.5f);

            ImGuiX::TextColoredUnformatted(EditorColors::Accent(), LE_ICON_CUBE);

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::LargeBold);
            if (bMultiSelect)
            {
                ImGuiX::Text("{} Entities Selected", (uint32)SelectedEntities.Num());
            }
            else
            {
                ImGuiX::Text("{}", EntityName);
            }
            ImGui::PopFont();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            if (bMultiSelect)
            {
                ImGuiX::Text("Editing {}", EntityName);
            }
            else
            {
                ImGuiX::Text("ID {}", (Entity).Value);
            }
            ImGui::PopStyleColor();

            ImGui::Spring(1.0f);

            const float ActionDim = ImGui::GetFrameHeight();
            const ImVec2 ActionSize(ActionDim, ActionDim);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Success());
            const bool bAddPressed = ImGui::Button(LE_ICON_PLUS, ActionSize);
            ImGui::PopStyleColor();
            if (bAddPressed)
            {
                AddEntityComponentFilter.Clear();
                ImGui::OpenPopup("AddToEntityMenu");
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("Add Component");
            }
            DrawAddToEntityOrWorldPopup(Entity);

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Success());
            const bool bTagPressed = ImGui::Button(LE_ICON_TAG, ActionSize);
            ImGui::PopStyleColor();
            if (bTagPressed)
            {
                PushAddTagModal(Entity);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip("Add Tag");
            }

            // One name, so a multi-selection rename has no meaning and an unnamed entity has no target.
            const bool bCanRename = !bMultiSelect && NameComponent != nullptr;
            ImGui::BeginDisabled(!bCanRename);

            if (ImGui::Button(LE_ICON_RENAME, ActionSize))
            {
                PushRenameEntityModal(Entity);
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip(bMultiSelect ? "Rename is single selection only" : "Rename Entity");
            }

            ImGui::EndDisabled();

            const bool bCanDelete = bMultiSelect || CanDeleteEntity(Entity);
            ImGui::BeginDisabled(!bCanDelete);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::WithAlpha(EditorColors::Danger(), 0.22f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::WithAlpha(EditorColors::Danger(), 0.32f));
            const bool bDeletePressed = ImGui::Button(LE_ICON_TRASH_CAN, ActionSize);
            ImGui::PopStyleColor(3);

            if (bDeletePressed)
            {
                if (bMultiSelect)
                {
                    if (Dialogs::Confirmation("Confirm Deletion",
                        "Are you sure you want to delete {0} selected entities?",
                        (uint32)SelectedEntities.Num()))
                    {
                        for (ECS::FEntity Selected : SelectedEntities)
                        {
                            if (CanDeleteEntity(Selected))
                            {
                                EntityDestroyRequests.Enqueue(Selected);
                            }
                        }
                    }
                }
                else if (Dialogs::Confirmation("Confirm Deletion",
                    "Are you sure you want to delete entity \"{0}\"?",
                    (uint32)Entity))
                {
                    EntityDestroyRequests.Enqueue(Entity);
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip(bMultiSelect ? "Delete Selected" : "Delete Entity");
            }

            ImGui::EndDisabled();
            ImGui::PopStyleVar();

            ImGui::EndHorizontal();
            ImGui::PopStyleVar(3);

            ImGui::EndTable();
        }

        ImGui::Spacing();

        DrawTagSection(Entity);

        DrawComponentList(Entity);
    }

    int32 FSceneEditorTool::CountOutlinerEntities() const
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        const auto NameStorage = Registry.GetStorage<SNameComponent>();
        
        int32 Count = NameStorage.GetDenseSize();
        for (ECS::FEntity Hidden : Registry.View<FHideInSceneOutliner>())
        {
            if (NameStorage.Contains(Hidden))
            {
                --Count;
            }
        }
        return Count;
    }

    void FSceneEditorTool::DrawFilterOptions()
    {

        if (ImGui::Button("Reset Filters", ImVec2(ImGui::GetContentRegionAvail().x, 0.0f)))
        {
            EntityFilterState.ComponentFilters.Reset();
        }

        if (ImGui::BeginTable("ComponentFilters", 1,
            ImGuiTableFlags_Borders |
            ImGuiTableFlags_RowBg |
            ImGuiTableFlags_SizingStretchSame |
            ImGuiTableFlags_ScrollY, ImVec2(0.0f, 400.0f)))
        {
            ImGui::TableSetupColumn("Component Type");
            ImGui::TableHeadersRow();

            for (Lumina::ECS::FSparseSet* StoragePtr : GetSceneRegistry().GetActiveStorages())
            {
                const Lumina::ECS::FComponentTypeID ID = StoragePtr->GetTypeInfo().TypeID;
                if (CStruct* StructType = FindComponentStructByTypeId(ID))
                {
                    {
                        if (StructType->HasMeta("HideInComponentList"))
                        {
                            continue;
                        }

                        ImGui::TableNextRow();
                        ImGui::TableNextColumn();

                        const int32 FilterIndex = EntityFilterState.ComponentFilters.Find(StructType->GetName());

                        bool bIsFiltered = (FilterIndex != Constants::kIndexNone);
                        if (ImGui::Checkbox(*StructType->MakeDisplayName(), &bIsFiltered))
                        {
                            if (bIsFiltered)
                            {
                                EntityFilterState.ComponentFilters.Emplace(StructType->GetName());
                            }
                            else
                            {
                                EntityFilterState.ComponentFilters.RemoveAt(FilterIndex);
                            }
                        }
                    }
                }
            }

            ImGui::EndTable();
        }
    }

    void FSceneEditorTool::DrawOutliner(bool bFocused)
    {
        // Track focus/hover so Delete (and other selection shortcuts) work from here too.
        bOutlinerActive = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
                       || ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows);

        {
            const ImGuiStyle& Style = ImGui::GetStyle();
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            const float ButtonWidth = ImGui::GetFrameHeight(); // square, matches the search field height
            
            const bool bForeign = IsInspectingForeignWorld();
            ImGui::BeginDisabled(bForeign);
            ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::WithAlpha(EditorColors::Success(), 0.8f));
            if (ImGuiX::IconButton(LE_ICON_PLUS, "##AddToSceneGraph", 0xFFFFFFFF, ImVec2(ButtonWidth, ButtonWidth)))
            {
                ImGui::OpenPopup("AddToEntityMenu");
            }
            ImGui::PopStyleColor();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip(bForeign ? "Inspecting another world - switch back to add entities." : "Add a new entity.");
            }
            DrawAddToEntityOrWorldPopup();
            ImGui::EndDisabled();

            DrawNewFolderButton(ButtonWidth);

            ImGui::SameLine();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ButtonWidth - Style.FramePadding.x);
            EntityFilterState.FilterName.Draw("##Search");

            ImGui::PopStyleVar();

            if (!EntityFilterState.FilterName.IsActive())
            {
                ImDrawList* DrawList = ImGui::GetWindowDrawList();
                ImVec2 TextPos = ImGui::GetItemRectMin();
                TextPos.x += Style.FramePadding.x + 2.0f;
                TextPos.y += Style.FramePadding.y;
                DrawList->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()), LE_ICON_FILE_SEARCH " Search entities...");
            }

            ImGui::SameLine();

            const bool bFilterActive = EntityFilterState.FilterName.IsActive() || !EntityFilterState.ComponentFilters.IsEmpty();
            ImGui::PushStyleColor(ImGuiCol_Button,
                bFilterActive ? EditorColors::Accent() : EditorColors::Button());
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                bFilterActive ? EditorColors::Lighten(EditorColors::Accent(), 0.12f) : EditorColors::Lighten(EditorColors::Button(), 0.1f));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

            // A plain square Button insets its text by FramePadding.x, too narrow for a glyph, so it left-aligns.
            if (ImGuiX::IconButton(LE_ICON_FILTER_SETTINGS, "##ComponentFilter", ImGui::GetColorU32(ImGuiCol_Text), ImVec2(ButtonWidth, ButtonWidth)))
            {
                ImGui::OpenPopup("FilterPopup");
            }

            ImGui::PopStyleVar();
            ImGui::PopStyleColor(2);

            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip(bFilterActive ? "Filters active - Click to configure" : "Configure filters");
            }

            if (ImGui::BeginPopup("FilterPopup", ImGuiWindowFlags_NoMove))
            {
                ImGui::SeparatorText("Component Filters");
                DrawFilterOptions();
                ImGui::EndPopup();
            }
        }

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        DrawOutlinerWorldSelector();

        {
            const float RefreshButtonOffset = ImGui::GetContentRegionAvail().x - 24 - ImGui::GetStyle().FramePadding.x;
            const int32 ListedCount = CountOutlinerEntities();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%d %s", ListedCount, ListedCount == 1 ? "entity" : "entities");
            ImGui::SetItemTooltip("%d in the world, counting those hidden from the outliner.", GetSceneRegistry().NumEntities());
            ImGui::SameLine(RefreshButtonOffset);
            if (ImGui::Button(LE_ICON_REFRESH))
            {
                OutlinerListView.MarkTreeDirty();
            }

            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::PanelBg());
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
            if (ImGui::BeginChild("EntityList", ImVec2(0, 0), true, ImGuiWindowFlags_NoScrollbar))
            {
                LUMINA_PROFILE_SECTION("Draw Entity List");
                FlushOutlinerPending();
                OutlinerContext.bFilterActive = EntityFilterState.FilterName.IsActive() || !EntityFilterState.ComponentFilters.IsEmpty();
                OutlinerListView.Draw(OutlinerContext);

                // A folder created this frame only gets its row on the rebuild the Draw above schedules.
                if (PendingFolderRename != SSceneFolderComponent::NoFolder && !OutlinerListView.IsDirty())
                {
                    const FTreeNodeID Node = FindFolderNode(PendingFolderRename);
                    if (Node.IsValid())
                    {
                        OutlinerListView.Get<FTreeNodeState>(Node).bEditingText = true;
                        OutlinerListView.RequestScrollToNode(Node);
                    }
                    PendingFolderRename = SSceneFolderComponent::NoFolder;
                }

                if (ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->Rect(), ImGui::GetCurrentWindow()->ID))
                {
                    HandleOutlinerEmptyAreaDrop();
                    ImGui::EndDragDropTarget();
                }
            }
            ImGui::EndChild();

            ImGui::PopStyleVar();
            ImGui::PopStyleColor();
        }
    }

    void FSceneEditorTool::DrawAddToEntityOrWorldPopup(ECS::FEntity Entity)
    {
        
        ImGui::SetNextWindowViewport(ImGui::GetWindowViewport()->ID);
        ImGui::SetNextWindowSize(ImVec2(450.0f, 550.0f), ImGuiCond_Always);

        if (ImGui::BeginPopup("AddToEntityMenu", ImGuiWindowFlags_NoMove))
        {
            if (Entity == ECS::NullEntity)
            {
                ImGui::TextColored(EditorColors::SectionHeader(), LE_ICON_PLUS " Create New Entity");
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            }
            else if (SelectedEntities.Num() > 1 && IsEntitySelected(Entity))
            {
                ImGui::TextColored(EditorColors::AccentAlt(), LE_ICON_SELECT_GROUP " Add to %llu selected entities",
                    (unsigned long long)SelectedEntities.Num());
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            }

            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);
            ImGui::SetNextItemWidth(-1);
            AddEntityComponentFilter.Draw("##Search");
            if (ImGui::IsWindowAppearing())
            {
                AddEntityComponentFilter.Clear();
                ImGui::SetKeyboardFocusHere(-1);
            }
            if (!AddEntityComponentFilter.IsActive())
            {
                ImGuiStyle& Style = ImGui::GetStyle();
                ImDrawList* DrawList = ImGui::GetWindowDrawList();
                ImVec2 TextPos = ImGui::GetItemRectMin();
                TextPos.x += Style.FramePadding.x + 2.0f;
                TextPos.y += Style.FramePadding.y;
                DrawList->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()), LE_ICON_MAGNIFY " Search components...");
            }
            ImGui::PopStyleVar();

            ImGui::Spacing();

            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(10.0f, 8.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(4.0f, 4.0f));

            // Set by whichever row is being dragged, so the menu can step aside once the drag leaves it.
            bool bDraggingOut = false;

            if (ImGui::BeginChild("TemplateList", ImVec2(0, -35.0f), true))
            {
                const bool bFiltering = AddEntityComponentFilter.IsActive();

                if (Entity == ECS::NullEntity)
                {
                    static const FName PrefabClassName = FName("CPrefab");
                    TVector<FAssetDataPtr> PrefabAssets = FAssetRegistry::Get().FindByPredicate([](const FAssetData& Data)
                    {
                        return Data.AssetClass == PrefabClassName;
                    });

                    if (!PrefabAssets.IsEmpty())
                    {
                        // A prefab editor's own asset would place a stale copy of itself inside itself.
                        const CObject* EditedAsset = Asset.Get();

                        TVector<FAssetDataPtr> FilteredPrefabs;
                        FilteredPrefabs.Reserve(PrefabAssets.Num());
                        for (const FAssetDataPtr& Data : PrefabAssets)
                        {
                            if (EditedAsset != nullptr && Data->AssetGUID == EditedAsset->GetGUID())
                            {
                                continue;
                            }

                            if (ImGuiX::PassSearchFilter(AddEntityComponentFilter, *Data->AssetName))
                            {
                                FilteredPrefabs.Add(Data);
                            }
                        }

                        Algo::Sort(FilteredPrefabs, [](const FAssetDataPtr& LHS, const FAssetDataPtr& RHS)
                        {
                            return LHS->AssetName.ToString() < RHS->AssetName.ToString();
                        });

                        if (!FilteredPrefabs.IsEmpty())
                        {
                            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(6.0f, 3.0f));
                            if (SceneEditorToolInternal::BeginPickerSection(LE_ICON_PACKAGE_VARIANT_CLOSED, "Prefabs", FilteredPrefabs.Num(), bFiltering)
                                && ImGui::BeginTable("##Prefabs", 2, SceneEditorToolInternal::GPickerTableFlags))
                            {
                                ImGui::TableSetupColumn("##Icon", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                                ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthStretch);

                                for (const FAssetDataPtr& Data : FilteredPrefabs)
                                {
                                    const TFunction<void()> SetDragPayload = [Data, &bDraggingOut]
                                    {
                                        DragDrop::SetAssetPayload(*Data);
                                        bDraggingOut = true;
                                    };
                                    if (SceneEditorToolInternal::DrawPickerRow(Data.Get(), LE_ICON_PACKAGE_VARIANT_CLOSED, *Data->AssetName, SetDragPayload))
                                    {
                                        HandlePrefabContentDrop(FStringView(*Data->Path), ECS::NullEntity, /*bAttachToTarget*/ false);
                                        ImGui::CloseCurrentPopup();
                                        AddEntityComponentFilter.Clear();
                                    }
                                }

                                ImGui::EndTable();
                            }
                            ImGui::PopStyleVar();
                        }
                    }
                }

                {
                    struct FPrimitiveEntry
                    {
                        const char* Icon;
                        const char* Name;
                        CStaticMesh* (*GetMesh)();
                    };

                    static const FPrimitiveEntry PrimitiveEntries[] =
                    {
                        { LE_ICON_CUBE,         "Cube",     []() -> CStaticMesh* { return CPrimitiveManager::Get().CubeMesh.Get(); } },
                        { LE_ICON_CIRCLE,       "Sphere",   []() -> CStaticMesh* { return CPrimitiveManager::Get().SphereMesh.Get(); } },
                        { LE_ICON_SQUARE,       "Plane",    []() -> CStaticMesh* { return CPrimitiveManager::Get().PlaneMesh.Get(); } },
                        { LE_ICON_CYLINDER,     "Cylinder", []() -> CStaticMesh* { return CPrimitiveManager::Get().CylinderMesh.Get(); } },
                        { LE_ICON_CONE,         "Cone",     []() -> CStaticMesh* { return CPrimitiveManager::Get().ConeMesh.Get(); } },
                        { LE_ICON_GAS_CYLINDER, "Capsule",  []() -> CStaticMesh* { return CPrimitiveManager::Get().CapsuleMesh.Get(); } },
                    };

                    TVector<const FPrimitiveEntry*> FilteredPrimitives;
                    FilteredPrimitives.Reserve(IM_ARRAYSIZE(PrimitiveEntries));
                    for (const FPrimitiveEntry& Entry : PrimitiveEntries)
                    {
                        if (ImGuiX::PassSearchFilter(AddEntityComponentFilter, Entry.Name))
                        {
                            FilteredPrimitives.Add(&Entry);
                        }
                    }

                    if (!FilteredPrimitives.IsEmpty())
                    {
                        ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(6.0f, 3.0f));
                        if (SceneEditorToolInternal::BeginPickerSection(LE_ICON_SHAPE, "Primitives", FilteredPrimitives.Num(), bFiltering)
                            && ImGui::BeginTable("##Primitives", 2, SceneEditorToolInternal::GPickerTableFlags))
                        {
                            ImGui::TableSetupColumn("##Icon", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
                            ImGui::TableSetupColumn("##Name", ImGuiTableColumnFlags_WidthStretch);

                            for (const FPrimitiveEntry* Entry : FilteredPrimitives)
                            {
                                // Dragging out only makes sense when creating, since adding a mesh to an entity has nowhere to place.
                                TFunction<void()> SetDragPayload;
                                if (Entity == ECS::NullEntity)
                                {
                                    SetDragPayload = [Entry, &bDraggingOut]
                                    {
                                        DragDrop::SetNewEntityPayload(FName(Entry->Name), nullptr, Entry->GetMesh());
                                        bDraggingOut = true;
                                    };
                                }
                                if (SceneEditorToolInternal::DrawPickerRow(Entry, Entry->Icon, Entry->Name, SetDragPayload))
                                {
                                    CStaticMesh* PrimitiveMesh = Entry->GetMesh();
                                    if (GetSceneRegistry().IsValid(Entity))
                                    {
                                        if (PrimitiveMesh != nullptr)
                                        {
                                            BeginComponentTransaction({ Entity }, SStaticMeshComponent::StaticStruct());
                                            SStaticMeshComponent& MeshComp = GetSceneRegistry().EmplaceOrReplace<SStaticMeshComponent>(Entity);
                                            MeshComp.SetStaticMesh(PrimitiveMesh);
                                            EndTransaction("Set Primitive Mesh");

                                            OutlinerListView.MarkTreeDirty();
                                            if (Entity == DetailsEntity)
                                            {
                                                bDetailsDirty = true;
                                            }
                                        }
                                    }
                                    else
                                    {
                                        CreatePrimitiveEntity(PrimitiveMesh, Entry->Name);
                                    }

                                    ImGui::CloseCurrentPopup();
                                    AddEntityComponentFilter.Clear();
                                }
                            }

                            ImGui::EndTable();
                        }
                        ImGui::PopStyleVar();
                    }
                }

                CStruct*              PickedMetaType = nullptr;
                CStruct*              PickedStruct = nullptr;

                // Resolved before the list is drawn so it can gray out what these targets already have.
                TVector<ECS::FEntity> Targets = GetComponentEditTargets(Entity);

                if (DrawAddableComponentList(AddEntityComponentFilter, Targets, PickedMetaType, PickedStruct, Targets.IsEmpty() ? &bDraggingOut : nullptr))
                {
                    if (!Targets.IsEmpty())
                    {
                        ApplyAddComponentToTargets(Targets, PickedMetaType);
                    }
                    else
                    {
                        CreateEntityWithComponent(PickedStruct);
                    }

                    ImGui::CloseCurrentPopup();
                }
            }
            ImGui::EndChild();

            ImGui::PopStyleVar(2);

            ImGui::Separator();

            ImGui::BeginGroup();
            {
                if (ImGui::Button("Cancel", ImVec2(80.0f, 0.0f)))
                {
                    ImGui::CloseCurrentPopup();
                    AddEntityComponentFilter.Clear();
                }

                if (Entity == ECS::NullEntity)
                {
                    ImGui::SameLine();
                    ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::Button());
                    if (ImGui::Button(LE_ICON_CUBE " Empty Entity", ImVec2(-1, 0.0f)))
                    {
                        CreateEntity();
                        ImGui::CloseCurrentPopup();
                        AddEntityComponentFilter.Clear();
                    }
                    ImGui::PopStyleColor();

                    if (ImGui::BeginDragDropSource())
                    {
                        DragDrop::SetNewEntityPayload(FName("Entity"));
                        ImGui::Text("%s", LE_ICON_CUBE " Empty Entity");
                        ImGui::EndDragDropSource();
                        bDraggingOut = true;
                    }

                    if (ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("Create entity without any components, or drag it into the viewport");
                    }
                }
            }
            ImGui::EndGroup();

            // The menu covers the viewport, so a drag that leaves it closes the menu and carries on without it.
            if (bDraggingOut && !ImGui::IsMouseHoveringRect(ImGui::GetWindowPos(),
                ImVec2(ImGui::GetWindowPos().x + ImGui::GetWindowSize().x, ImGui::GetWindowPos().y + ImGui::GetWindowSize().y), false))
            {
                DragDrop::MarkSourceClosed();
                ImGui::CloseCurrentPopup();
                AddEntityComponentFilter.Clear();
            }

            ImGui::EndPopup();
        }
    }
}
