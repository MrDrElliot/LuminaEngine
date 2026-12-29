#include "TaskSystem/ParallelSort.h"
#include "FSceneEditorTool.h"
#include "World/ECS/Registry.h"
#include <algorithm>


#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "EditorToolContext.h"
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
#include "Assets/AssetTypes/Mesh/MeshLibrary.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "imgui_internal.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UI/Widgets/SectionHeader.h"
#include "UI/Properties/Customizations/ValueFields.h"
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
#include "World/Entity/Components/LevelInstanceComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SceneFolderComponent.h"
#include "World/Entity/Components/SingletonEntityComponent.h"
#include "Scripting/EntityScript.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Components/Component.h"
#include "UI/Properties/PropertyKeyer.h"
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
        ProvidePropertyContexts();
        Asset = InAsset;
        World = InWorld;
        SetupOutliner();
    }

    FSceneEditorTool::FSceneEditorTool(IEditorToolContext* Context, const FString& DisplayName, CWorld* InWorld)
        : FAssetEditorTool(Context, DisplayName)
    {
        ProvidePropertyContexts();

        // The editor owns the world's lifetime, so a second owning ref here would corrupt the refcount.
        World = InWorld;
        SetupOutliner();
    }

    void FSceneEditorTool::ProvidePropertyContexts()
    {
        PickCtx.Broker = MakeShared<FEntityPickBroker>();
        PropertyContext.Provide(&SocketCtx);
        PropertyContext.Provide(&AnimGraphCtx);
        PropertyContext.Provide(&WorldCtx);
        PropertyContext.Provide(&PickCtx);
        WorldCtx.PressScriptButton = [this](CEntityScript& Script, const FFunction& Button)
        {
            ScriptButtonRequests.Add(FScriptButtonRequest{ WorldCtx.FocusEntity, TStrongObjectPtr<CEntityScript>(&Script), Button.GetFunctionName() });
        };
    }

    void FSceneEditorTool::OnScriptsReloaded(const Scripting::FScriptReload& Reload)
    {
        Super::OnScriptsReloaded(Reload);
        MarkDetailsDirty();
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
        const ImRect ViewportRect(ViewportPanel.Min, ImVec2(ViewportPanel.Min.x + ViewportPanel.Size.x, ViewportPanel.Min.y + ViewportPanel.Size.y));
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
        if (!Placement.bSnapshotRequested)
        {
            Placement.bSnapshotRequested = true;
            Placement.YawDegrees = 0.0f;
            Placement.Scale      = 1.0f;
            Placement.WheelCarry = 0.0f;
            World->GetRenderer()->RequestSurfaceSnapshot();
        }

        // The preview waits for the snapshot, which has to be taken before there is anything of its own to cover the scene.
        if (!Placement.bAttempted && World->GetRenderer()->IsSurfaceSnapshotReady())
        {
            Placement.bAttempted = true;
            SpawnPlacementPreview(*Peek);
        }

        HandlePlacementInput();
        FTransform DropTransform = GetCameraSpawnTransform();
        if (TraceViewportPlacement(ImGui::GetMousePos(), Hit, Placement.Entities))
        {
            DropTransform = PlaceOnHit(Hit, Placement.Asset, GetPlacementRotation(), Placement.Scale);
            if (World->GetEntityRegistry().IsValid(Placement.Root))
            {
                World->SetEntityTransform(Placement.Root, DropTransform);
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
                HandleNewEntityDrop(Payload, ECS::NullEntity, /*bAttachToTarget*/ false, &DropTransform);
            }
            else
            {
                HandlePrefabContentDrop(FStringView(*Payload.AssetPath, Payload.AssetPath.Len()), ECS::NullEntity, /*bAttachToTarget*/ false, &DropTransform);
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

        Outliner.List.MarkTreeDirty();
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
            Placement.Root      = World->ConstructEntity(Payload.EntityName, FTransform());
            Placement.Asset = Payload.AssetObject;
            DecorateNewEntity(Payload, Placement.Root);
        }
        else if (Payload.Kind == DragDrop::EPayloadKind::Asset && FEditorAssetDropRegistry::Get().PlacesEntity(Payload.AssetClassName))
        {
            Placement.Asset = LoadDroppedAsset(FStringView(*Payload.AssetPath, Payload.AssetPath.Len()));
            if (Placement.Asset != nullptr)
            {
                Placement.Root = FEditorAssetDropRegistry::Get().Drop(World.Get(), Placement.Asset, FTransform(), ECS::NullEntity, /*bAttachToTarget*/ false);
            }
        }

        if (!Registry.IsValid(Placement.Root))
        {
            Placement.Root      = ECS::NullEntity;
            Placement.Asset = nullptr;
            return;
        }

        // Kept out of the outliner, and read through by the placement trace so it never lands on itself.
        Placement.Entities.Reset();
        Placement.Entities.Add(Placement.Root);
        Registry.GetHierarchy().ForEachDescendant(Placement.Root, [this](ECS::FEntity Descendant)
        {
            Placement.Entities.Add(Descendant);
        });
        for (ECS::FEntity Entity : Placement.Entities)
        {
            Registry.EmplaceOrReplace<FHideInSceneOutliner>(Entity);
        }
        Outliner.List.MarkTreeDirty();
    }

    FQuat FSceneEditorTool::GetPlacementRotation() const
    {
        return FQuat(Math::Radians(FVector3(0.0f, Placement.YawDegrees, 0.0f)));
    }

    void FSceneEditorTool::HandlePlacementInput()
    {
        const ImGuiIO& IO = ImGui::GetIO();
        if (ImGui::IsKeyPressed(ImGuiKey_Tab, false))
        {
            Placement.bScaling   = !Placement.bScaling;
            Placement.WheelCarry = 0.0f;
        }

        Placement.WheelCarry += IO.MouseWheel;
        while (Math::Abs(Placement.WheelCarry) >= 1.0f)
        {
            const float Notch = Placement.WheelCarry > 0.0f ? 1.0f : -1.0f;
            Placement.WheelCarry -= Notch;

            if (Placement.bScaling)
            {
                // Scale steps multiply, so a notch reads the same at a tenth of the size as at ten times it.
                const float Step = IO.KeyCtrl ? 1.25f : 1.05f;
                Placement.Scale = Math::Clamp(Notch > 0.0f ? Placement.Scale * Step : Placement.Scale / Step, 0.01f, 100.0f);
                continue;
            }

            Placement.YawDegrees += Notch * (IO.KeyCtrl ? 15.0f : 1.0f);
            if (Placement.YawDegrees >= 360.0f)
            {
                Placement.YawDegrees -= 360.0f;
            }
            else if (Placement.YawDegrees < 0.0f)
            {
                Placement.YawDegrees += 360.0f;
            }
        }
    }

    void FSceneEditorTool::DrawPlacementAdjustment(const FViewportHit& Hit) const
    {
        FWorldDebugInterface* Draw = World->GetDebugInterface(ESceneOverlay::Editor);

        // Sized from the mesh's footprint so the ring sits just outside it, with a floor for things too small to see.
        const CMesh*   Mesh     = Cast<CMesh>(Placement.Asset);
        const FVector3 Half     = Mesh != nullptr ? (Mesh->GetAABB().Max - Mesh->GetAABB().Min) * 0.5f : FVector3(0.25f);
        const float    Footprint = Math::Max(Math::Sqrt(Half.x * Half.x + Half.z * Half.z) * 1.2f, 0.3f);
        const FVector3 Up(0.0f, 1.0f, 0.0f);
        const FVector3 Center = Hit.Location + Hit.Normal * 0.01f;

        const FVector4 Active = Placement.bScaling ? FVector4(0.45f, 1.0f, 0.55f, 1.0f) : FVector4(1.0f, 0.7f, 0.25f, 1.0f);
        const FVector4 Faint(Active.x, Active.y, Active.z, 0.35f);

        // The same turn the preview takes, so the drawing can never disagree with the mesh.
        auto PointAt = [&](float Degrees, float Distance)
        {
            return Center + FQuat(Math::Radians(FVector3(0.0f, Degrees, 0.0f))) * FVector3(Distance, 0.0f, 0.0f);
        };

        if (Placement.bScaling)
        {
            // The faint ring is the authored size, so the gap to the bright one is the scale.
            const float Scaled = Footprint * Placement.Scale;
            Draw->DrawCircle(Center, Up, Footprint, Faint, 1.0f, false);
            Draw->DrawCircle(Center, Up, Scaled, Active, 2.0f, false);
            for (float Degrees = 0.0f; Degrees < 360.0f; Degrees += 90.0f)
            {
                const FVector3 Outward = Math::Normalize(PointAt(Placement.YawDegrees + Degrees, 1.0f) - Center);
                Draw->DrawLine(Center + Outward * Footprint, Center + Outward * Scaled, Active, 2.0f, false);
            }
        }
        else
        {
            Draw->DrawCircle(Center, Up, Footprint, Faint, 1.0f, false);
            Draw->DrawLine(Center, PointAt(0.0f, Footprint), Faint, 1.0f, false);

            const int32 Segments = Math::Max((int32)(Placement.YawDegrees / 5.0f), 1);
            for (int32 Segment = 0; Segment < Segments; ++Segment)
            {
                const float From = Placement.YawDegrees * (float)Segment / (float)Segments;
                const float To   = Placement.YawDegrees * (float)(Segment + 1) / (float)Segments;
                Draw->DrawLine(PointAt(From, Footprint), PointAt(To, Footprint), Active, 3.0f, false);
            }
            Draw->DrawLine(Center, PointAt(Placement.YawDegrees, Footprint * 1.15f), Active, 2.0f, false);
        }

        // Read beside the cursor, above the drag's own label, so the number is where the eye already is.
        const FString Value = Placement.bScaling
            ? Format("{}  {:.2f}x", LE_ICON_ARROW_TOP_RIGHT_BOTTOM_LEFT, Placement.Scale)
            : Format("{}  {:.0f}\xc2\xb0", LE_ICON_ROTATE_360, Placement.YawDegrees);
        const char* Hint = Placement.bScaling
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
        if (Placement.bSnapshotRequested && World != nullptr)
        {
            World->GetRenderer()->ReleaseSurfaceSnapshot();
        }
        Placement.bSnapshotRequested = false;
        Placement.bAttempted = false;
        Placement.Asset      = nullptr;
        Placement.Entities.Reset();
        if (Placement.Root == ECS::NullEntity)
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();
        if (Registry.IsValid(Placement.Root))
        {
            ECS::Utils::DestroyEntityHierarchy(Registry, Placement.Root);
        }
        Placement.Root = ECS::NullEntity;
        Outliner.List.MarkTreeDirty();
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
            Outliner.List.MarkTreeDirty();
            return;
        }

        // Attach appends, so a second drop of the same file would stack a duplicate script.
        const SEntityScriptComponent* Scripts = Registry.TryGet<ECS::Read<SEntityScriptComponent>>(DropTarget);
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
        MarkDetailsDirty();
        Outliner.List.MarkTreeDirty();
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

    void FSceneEditorTool::DrawComponentSearchBar(FDetails& Panel)
    {
        const float ButtonWidth = ImGui::GetFrameHeight();
        const bool bHasLock = Panel.Window == nullptr;
        const float TrailingWidth = bHasLock ? 2.0f * (ButtonWidth + ImGui::GetStyle().ItemSpacing.x) : 0.0f;

        // Each table restores its own collapse state when its filter goes inactive.
        DrawPropertySearchBar("##DetailsSearch", LE_ICON_MAGNIFY " Search components and properties...", Panel.Filter, Panel.bOnlyChanged, TrailingWidth);
        if (bHasLock)
        {
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, Panel.bLocked ? EditorColors::Accent() : EditorColors::TextMuted());
            if (ValueFields::RowButton(Panel.bLocked ? LE_ICON_LOCK "###Lock" : LE_ICON_LOCK_OPEN_OUTLINE "###Lock", ButtonWidth))
            {
                Panel.bLocked = !Panel.bLocked;
                Panel.bDirty = true;
            }
            ImGui::PopStyleColor();
            ImGuiX::TextTooltip("{}", Panel.bLocked ? "Locked to this entity. Click to follow the selection again." : "Stay on this entity while you select others.");

            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            if (ValueFields::RowButton(LE_ICON_OPEN_IN_NEW "##OwnWindow", ButtonWidth))
            {
                RequestDetailsWindow({ Panel.Entity, ImGui::GetCurrentWindow()->Rect() });
            }
            ImGui::PopStyleColor();
            ImGuiX::TextTooltip("{}", "Open this entity in a window of its own, to compare it with another.");
        }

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

    void FSceneEditorTool::DrawComponentList(FDetails& Panel)
    {
        SyncKeyControls(Panel);

        const FPropertySearch Search{ FStringView(Panel.Filter.InputBuf), Panel.bOnlyChanged };
        const bool bFiltering = Search.IsActive();
        uint32 VisibleCount = 0;

        for (FComponentTableEntry& Entry : Panel.Tables)
        {
            if (bFiltering)
            {
                // Drawing an empty header leaves sections to scroll past, which is what a search removes.
                const bool bVisible = Entry.Table
                    ? Entry.Table->MatchesSearch(Search, *Entry.Title)
                    : !Search.bOnlyChanged && ImGuiX::PassSearchFilter(Search.Text, *Entry.Title);
                if (!bVisible)
                {
                    continue;
                }
            }
            else if (Entry.Table)
            {
                Entry.Table->SetSearch({});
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
            DrawComponentHeader(Panel, Entry);
            ImGui::Spacing();
            Entry.LastDrawnHeight = ImGui::GetCursorPosY() - SectionTop;
        }

        if (bFiltering && VisibleCount == 0)
        {
            ImGui::Spacing();
            ImGui::TextDisabled("   %s", Search.Text.IsEmpty() ? "Everything here is at its default." : "No components or properties match.");
        }
    }

    namespace SceneEditorToolInternal
    {
        const char* PickerCategoryIcon(const FString& Name);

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
        void ApplyComponentValues(ECS::FRegistry& Registry, ECS::FEntity Entity, CStruct* Type, const TVector<uint8>& In)
        {
            // Loading over the live list drops its scripts, so they detach first.
            if (Type == SEntityScriptComponent::StaticStruct())
            {
                EntityScripts::DetachAll(Registry, Entity);
            }

            // A detaching script may destroy its own entity.
            const FComponentOps* Ops = Type->GetComponentOps();
            void* Data = Ops != nullptr && Registry.IsValid(Entity) ? Ops->GetUnmarked(Registry, Entity) : nullptr;
            if (Data == nullptr)
            {
                return;
            }

            {
                SceneOps::FPropertyEditScope Edit(Registry, Entity, Type, Data, nullptr, nullptr);
                FMemoryReader Reader(In);
                FObjectProxyArchiver Ar(Reader, true);
                Type->SerializeProperties(Ar, Data);
            }
            Ops->Patch(Registry, Entity);
        }
    }

    const FComponentClipboard* FSceneEditorTool::GetPasteableComponent(const TVector<ECS::FEntity>& Targets) const
    {
        const FComponentClipboard* Clipboard = ToolContext != nullptr ? &ToolContext->GetComponentClipboard() : nullptr;
        if (Clipboard == nullptr || Clipboard->Type == nullptr || Targets.IsEmpty())
        {
            return nullptr;
        }

        const bool bCanAdd = !Clipboard->Type->HasMeta("HideInComponentList");
        ECS::FRegistry& Registry = GetSceneRegistry();
        return Algo::AllOf(Targets, [&](ECS::FEntity Target)
        {
            return Registry.IsValid(Target) && (bCanAdd || ECS::Utils::HasComponent(Registry, Target, Clipboard->Type));
        }) ? Clipboard : nullptr;
    }

    void FSceneEditorTool::PasteComponent(const FComponentClipboard& Clipboard, const TVector<ECS::FEntity>& Targets)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        BeginComponentTransaction(Targets, Clipboard.Type);
        RecordPrefabOverrideSnapshot(Targets);
        SceneOps::ApplyAddComponent(Registry, SceneOps::PlanAddComponent(Registry, Targets, Clipboard.Type), Clipboard.Type);
        for (ECS::FEntity Target : Targets)
        {
            SceneEditorToolInternal::ApplyComponentValues(Registry, Target, Clipboard.Type, Clipboard.Bytes);
        }
        EndTransaction("Paste Component");

        MarkSceneEntitiesDirty();
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
    }

    void FSceneEditorTool::DrawPasteComponentMenuItem(ECS::FEntity Entity)
    {
        const TVector<ECS::FEntity> Targets = GetComponentEditTargets(Entity);
        const FComponentClipboard* Clipboard = GetPasteableComponent(Targets);
        if (Clipboard == nullptr)
        {
            return;
        }

        const FString Name = SceneEditorToolInternal::FriendlyComponentName(*Clipboard->Type->MakeDisplayName());
        if (ImGui::MenuItem(*Format(LE_ICON_CONTENT_PASTE " Paste {}", Name)))
        {
            PasteComponent(*Clipboard, Targets);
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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
        if (Mesh == nullptr || Physics::HasCollider(GetSceneRegistry(), Entity))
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

    void FSceneEditorTool::DrawComponentWarnings(const CStruct* Component, ECS::FEntity Entity)
    {
        for (const FEntityWarning& Warning : GetEntityWarnings(Entity))
        {
            if (Warning.Component == Component)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Warning());
                ImGui::TextWrapped(LE_ICON_ALERT " %s", *Warning.Text);
                ImGui::PopStyleColor();
            }
        }
    }

    void FSceneEditorTool::DrawComponentHeader(FDetails& Panel, FComponentTableEntry& Entry)
    {
        const ECS::FEntity Entity = Panel.Entity;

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

        const FString Label = Format("{} {}##ComponentHeader", SceneEditorToolInternal::PickerCategoryIcon(Category), Friendly);
        const bool bHasBody = Entry.Table != nullptr && !Entry.Table->IsEmpty();
        const bool bIsOpen = EditorWidgets::SectionHeader(*Label, bHasBody ? ImGuiTreeNodeFlags_DefaultOpen : ImGuiTreeNodeFlags_Leaf);
        ImGuiX::TextTooltip("{}", Entry.Title);

        switch (EditorWidgets::SectionActions(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), bIsRequired ? nullptr : "Remove this component."))
        {
        case EditorWidgets::ESectionAction::Options:
            ImGui::OpenPopup("ComponentOptions");
            break;
        case EditorWidgets::ESectionAction::Remove:
            ComponentDestroyRequests.Enqueue(FComponentDestroyRequest{ Entry.ReflectedType, Entity });
            break;
        case EditorWidgets::ESectionAction::None:
            break;
        }

        if (ImGui::BeginPopup("ComponentOptions"))
        {
            FComponentClipboard& Clipboard = ToolContext->GetComponentClipboard();

            // One undo step through the same per-component record a property edit makes.
            auto ApplyTransacted = [&](FName StepLabel, const TVector<uint8>& Values)
            {
                BeginComponentTransaction({ Entity }, Type);
                SceneEditorToolInternal::ApplyComponentValues(Registry, Entity, Type, Values);
                EndTransaction(StepLabel);
                MarkSceneEntitiesDirty();
                MarkDetailsDirty();
            };

            if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Component", nullptr, false, Data != nullptr))
            {
                Clipboard.Type = Type;
                SceneEditorToolInternal::CaptureComponentValues(Type, Data, Clipboard.Bytes);
            }

            const bool bCanPaste = Data != nullptr && Clipboard.Type == Type;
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

        DrawComponentWarnings(Type, Entity);

        if (bIsOpen && bHasBody)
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
            WorldCtx.Entity = Panel.OtherEntities.IsEmpty() ? Entity : ECS::NullEntity;
            WorldCtx.FocusEntity = Entity;

            // Lets a parameter picker on a component list the graph that entity actually runs.
            const SAnimationGraphComponent* AnimGraph = GetSceneRegistry().TryGet<ECS::Read<SAnimationGraphComponent>>(Entity);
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

    TVector<ECS::FEntity> FSceneEditorTool::DuplicateAndSelect(TSpan<const ECS::FEntity> Entities, FName Label)
    {
        if (RefuseForeignEdit())
        {
            return {};
        }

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

        TVector<ECS::FEntity> Duplicates;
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
            return Duplicates;
        }

        // Selecting the copies is what lets a second Ctrl+D, or an Alt drag, move the new ones.
        ClearSelectedEntities();
        for (ECS::FEntity New : Duplicates)
        {
            AddSelectedEntity(New);
        }
        EndTransaction(Label);
        MarkSceneEntitiesDirty();
        Outliner.List.MarkTreeDirty();
        return Duplicates;
    }

    EGizmoPhase FSceneEditorTool::TickSelectionGizmo(FTransformGizmo& ViewGizmo, const FVisualizerView& View, bool bEnabled,
                                                     const FVector3& CameraRide, const TFunction<void(FGizmoDelta&)>& Adjust)
    {
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        const ECS::FEntity Pivot = GetLastSelectedEntity();
        if (!Registry.IsValid(Pivot) || !Registry.HasAll<STransformComponent>(Pivot) || !IsEntitySelected(Pivot))
        {
            EndGizmoDrag();
            return EGizmoPhase::Idle;
        }

        const EGizmoPhase Phase = ViewGizmo.Update(View, World->GetEntityTransform(Pivot), GizmoSettings, bEnabled, CameraRide);
        switch (Phase)
        {
        case EGizmoPhase::Began:
            {
                TVector<ECS::FEntity> Dragged(SelectedEntities.begin(), SelectedEntities.end());
                Dragged.RemoveAll([&](ECS::FEntity Entity) { return !Registry.IsValid(Entity) || !Registry.HasAll<STransformComponent>(Entity); });

                // Only the dragged transforms, since a whole-registry record serializes the level twice per drag.
                BeginTransformTransaction(Dragged);
                GizmoDrag.Begin(Registry, Dragged);
            }
            break;

        case EGizmoPhase::Dragged:
            {
                FGizmoDelta Delta = ViewGizmo.GetDelta();
                if (Adjust)
                {
                    Adjust(Delta);
                }
                GizmoDrag.Apply(Registry, Delta);
            }
            break;

        case EGizmoPhase::Canceled:
            GizmoDrag.Apply(Registry, ViewGizmo.GetDelta());
            EndGizmoDrag();
            break;

        case EGizmoPhase::Ended:
            EndGizmoDrag();
            break;

        case EGizmoPhase::Idle:
            break;
        }

        ViewGizmo.Draw(*ImGui::GetWindowDrawList(), View, World->GetEntityTransform(Pivot));
        return Phase;
    }

    void FSceneEditorTool::EndGizmoDrag()
    {
        if (!GizmoDrag.IsOpen())
        {
            return;
        }
        const bool bMoved = GizmoDrag.HasMoved();
        GizmoDrag.Reset();

        // Nothing to keep after a cancel or a plain click, which would otherwise mark the level unsaved.
        if (bMoved)
        {
            EndTransaction("Transform");
        }
        else
        {
            AbortTransaction();
        }

        if (Gizmo.IsDragging())
        {
            Gizmo.Reset();
        }
    }

    bool FSceneEditorTool::HandleAltDragCopy(bool bInputTaken)
    {
        const bool bAltGrabsGizmo = ImGui::GetIO().KeyAlt && EditorCamera.IsGizmoHovered() && !GizmoDrag.IsOpen() && !bInputTaken;
        if (bAltGrabsGizmo && ViewportPanel.bHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            const TVector<ECS::FEntity> ToCopy(SelectedEntities.begin(), SelectedEntities.end());
            DuplicateAndSelect(TSpan<const ECS::FEntity>(ToCopy.GetData(), ToCopy.Num()));
        }
        EditorCamera.SetGizmoHovered(false);
        return bAltGrabsGizmo;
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

            MarkDetailsDirty();
            MarkSceneEntitiesDirty();
        }
        else
        {
            ImGuiX::Notifications::NotifyError("Failed to remove component: {0}", *ComponentType->GetName());
        }
    }

    void FSceneEditorTool::ProcessScriptButtonRequests()
    {
        const TVector<FScriptButtonRequest> Requests = Move(ScriptButtonRequests);
        ScriptButtonRequests.Reset();
        for (const FScriptButtonRequest& Request : Requests)
        {
            // Looked up again, since a script reload may have replaced the function in the meantime.
            const FFunction* Button = Request.Script->GetClass()->FindFunction(Request.Button);
            if (Button != nullptr)
            {
                RunTransacted(Request.Button, [&] { EntityScripts::CallInEditor(GetSceneRegistry(), Request.Entity, Request.Script.Get(), *Button); });
            }
        }
    }

    void FSceneEditorTool::SyncKeyControls(FDetails& Panel)
    {
        // One entity at a time, since a track drives one.
        const bool bShowKeys = Panel.OtherEntities.IsEmpty() && GetPropertyKeyer() != nullptr;
        for (FComponentTableEntry& Entry : Panel.Tables)
        {
            if (Entry.Table != nullptr && Entry.bShowsKeys != bShowKeys)
            {
                Entry.bShowsKeys = bShowKeys;
                const auto DrawControl = [this, Entity = Panel.Entity, Component = Entry.ReflectedType](FProperty*, FStringView Path) { DrawKeyControl(Entity, Component, Path); };
                Entry.Table->SetTrailingControl(bShowKeys ? FPropertyTrailingControlFn(DrawControl) : nullptr, ImGui::GetFrameHeight(), true);
            }
        }
    }

    void FSceneEditorTool::DrawKeyControl(ECS::FEntity Entity, const CStruct* Component, FStringView Path)
    {
        struct FLook
        {
            const char* Icon;
            ImVec4      Color;
            const char* Tooltip;
        };

        const IPropertyKeyer* Keyer = GetPropertyKeyer();
        const EPropertyKeyState State = Keyer != nullptr ? Keyer->GetKeyState(World.Get(), Entity, Component, Path) : EPropertyKeyState::NotKeyable;
        FLook Look;
        switch (State)
        {
        case EPropertyKeyState::NotAnimated: Look = { LE_ICON_RHOMBUS_OUTLINE "##Key", EditorColors::TextDim(), "Animate this with a key at the playhead" }; break;
        case EPropertyKeyState::Animated:    Look = { LE_ICON_RHOMBUS_OUTLINE "##Key", EditorColors::Accent(),  "Add a key at the playhead" }; break;
        case EPropertyKeyState::Keyed:       Look = { LE_ICON_RHOMBUS "##Key",         EditorColors::Accent(),  "Remove the key at the playhead" }; break;
        case EPropertyKeyState::Changed:     Look = { LE_ICON_RHOMBUS "##Key",         EditorColors::Warning(), "Edited since it was keyed. Click to update the key at the playhead" }; break;
        default: return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, Look.Color);
        if (ImGuiX::FlatButton(Look.Icon, ImVec2(0.0f, ImGui::GetFrameHeight())))
        {
            PropertyKeyRequests.Add({ Entity, Component, FString(Path) });
        }
        ImGui::PopStyleColor();
        ImGuiX::TextTooltip("{}", Look.Tooltip);
    }

    void FSceneEditorTool::ProcessPropertyKeyRequests()
    {
        const TVector<FPropertyKeyRequest> Requests = Move(PropertyKeyRequests);
        PropertyKeyRequests.Reset();
        for (const FPropertyKeyRequest& Request : Requests)
        {
            if (IPropertyKeyer* Keyer = GetPropertyKeyer())
            {
                Keyer->ToggleKey(World.Get(), Request.Entity, Request.Component, Request.Path);
            }
        }
    }

    void FSceneEditorTool::ProcessComponentEditRequests()
    {
        ProcessDetailsWindows();
        ProcessScriptButtonRequests();
        ProcessPropertyKeyRequests();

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

    void FSceneEditorTool::OnPostPropertyChangeEvent(const FDetails& Panel, const FPropertyChangedEvent& Event)
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        CStruct* const Type = Event.OuterType;
        // A reset can fire with no outer component type.
        const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
        if (Ops == nullptr || !Registry.IsValid(Panel.Entity))
        {
            return;
        }

        // The table stored into this instance directly, on every op and not only the commit, so the renderer sees a live scrub.
        const auto Settle = [&](ECS::FEntity Entity)
        {
            Registry.MarkChangedRaw(Ops->GetTypeID(), Entity);

            // A back-to-prefab edit leaves zero divergent leaves, which clears the override record.
            CPrefab::RecaptureComponentOverrides(Registry, Entity, Type);

            // The edit was a raw store, so listeners such as navigation hear of it through the update signal once it is committed.
            if (Event.bIsCommit)
            {
                Ops->Patch(Registry, Entity);
            }
        };

        // Null for script-defined structs, which carry no compile-time struct ops.
        FStructOps* PeerOps = Type->GetStructOps();
        const uint8* Focus = static_cast<const uint8*>(Ops->Get(Registry, Panel.Entity));
        for (ECS::FEntity Entity : Panel.OtherEntities)
        {
            uint8* Peer = Registry.IsValid(Entity) ? static_cast<uint8*>(Ops->Get(Registry, Entity)) : nullptr;
            if (Peer == nullptr)
            {
                continue;
            }

            // Offset-addressed, since a nested row's property is offset within its own struct.
            if (Focus != nullptr && Event.Property != nullptr && Event.ValueOffset >= 0)
            {
                Event.Property->CopyCompleteValue(Peer + Event.ValueOffset, Focus + Event.ValueOffset);

                // The copy above is a raw store, so the peer needs the commit hook the focus instance got.
                if (Event.bIsCommit && PeerOps != nullptr && PeerOps->HasPostEdit())
                {
                    PeerOps->PostEdit(Peer, Event);
                }
            }
            Settle(Entity);
        }
        Settle(Panel.Entity);
    }

    bool FSceneEditorTool::AreDetailsTablesCurrent(const FDetails& Panel) const
    {
        ECS::FRegistry& Registry = GetSceneRegistry();
        for (const FComponentTableEntry& Entry : Panel.Tables)
        {
            const FComponentOps* Ops = Entry.ReflectedType != nullptr ? Entry.ReflectedType->GetComponentOps() : nullptr;
            if (Ops == nullptr)
            {
                continue;
            }
            if (Ops->GetUnmarked(Registry, Panel.Entity) != Entry.Instance)
            {
                return false;
            }
            for (int32 Index = 0; Index < Entry.OtherInstances.Num() && Index < Panel.OtherEntities.Num(); ++Index)
            {
                if (Ops->GetUnmarked(Registry, Panel.OtherEntities[Index]) != Entry.OtherInstances[Index])
                {
                    return false;
                }
            }
        }
        return true;
    }

    void FSceneEditorTool::RebuildPropertyTables(FDetails& Panel, ECS::FEntity Entity)
    {
        Panel.Tables.Reset();
        Panel.OtherEntities.Reset();
        Panel.Entity = Entity;
        Panel.PrefabGeneration = CPrefab::GetDataGeneration();
        Panel.bDirty = false;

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
            const bool bMultiSelect = !Panel.bLocked && SelectedEntities.Num() > 1 && IsEntitySelected(Entity);

            TVector<THashMap<const CStruct*, void*>> OtherReflected;
            if (bMultiSelect)
            {
                for (ECS::FEntity Selected : SelectedEntities)
                {
                    if (Selected == Entity || !Registry.IsValid(Selected))
                    {
                        continue;
                    }
                    Panel.OtherEntities.Add(Selected);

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
                Entry.Table->SetHeading(FName(*SceneEditorToolInternal::FriendlyComponentName(Row.Title)));
                Entry.Table->SetPostEditCallback([this, &Panel](const FPropertyChangedEvent& Event) { OnPostPropertyChangeEvent(Panel, Event); MarkSceneEntitiesDirty(); });
                Entry.Table->SetStartEditCallback([this, &Panel, Layout = Row.Layout](const FPropertyChangedEvent&) { BeginComponentTransaction(GetDetailsTargets(Panel), Layout); });
                Entry.Table->SetFinishEditCallback([this](const FPropertyChangedEvent& Event) { EndTransaction(Event.PropertyName); });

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

                Panel.Tables.Emplace(Move(Entry));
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
        auto It = Outliner.EntityRows.Find(Entity);
        if (It != nullptr && Outliner.List.IsValid(*It))
        {
            Outliner.List.Get<FTreeNodeState>(*It).bSelected = bSelected;
        }
    }

    void FSceneEditorTool::RebuildSceneOutliner(FTreeListView& Tree)
    {
        // A rebuild resets the map and re-adds roots, and children fill lazily on expand.
        Outliner.EntityRows.Reset();
        Outliner.PendingAdds.Reset();
        Outliner.PendingExpanders.Reset();
        Outliner.Filter.NumWithRows = 0;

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

        Task::ParallelSort(Roots.begin(), Roots.end(), [this](ECS::FEntity LHS, ECS::FEntity RHS) { return IsEntityListedBefore(LHS, RHS); });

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

        auto Existing = Outliner.EntityRows.Find(Entity);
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
            auto ParentIt = Outliner.EntityRows.Find(ParentEntity);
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
                Outliner.List.MarkTreeDirty();
            }
        }

        SNameComponent& NameComponent = Registry.Get<SNameComponent>(Entity);
        const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
        const bool bIsPrefabInstanceRoot = PrefabInstance != nullptr && PrefabInstance->bIsRoot;
        const bool bIsLockedPrefabChild = PrefabInstance != nullptr && !PrefabInstance->bIsRoot;

        const FOutlinerIcon Icon = bIsPrefabInstanceRoot ? FOutlinerIcon{ LE_ICON_PACKAGE_VARIANT_CLOSED, EditorColors::Accent() }
            : bIsLockedPrefabChild ? FOutlinerIcon{ LE_ICON_LOCK, EditorColors::TextMuted() }
            : OutlinerIconFor(Registry, Entity);

        // The glyph in the label only reserves room; the tinted copy is drawn over it.
        FFixedString Name;
        Name.Append(Icon.Glyph).Append(" ").Append(*NameComponent.Name);

        FTreeNodeID ItemEntity = Outliner.List.CreateNode(ParentNode, FStringView(Name.GetData(), Name.Len()), GetOutlinerRowHash(Entity));
        Outliner.EntityRows[Entity] = ItemEntity;

        FTreeNodeDisplay& Display = Outliner.List.Get<FTreeNodeDisplay>(ItemEntity);
        Display.IconText  = Icon.Glyph;
        Display.IconColor = Icon.Color;

        // The component scan dominates the per-row cost, so tooltips build lazily on first hover.

        Display.bAllowRenaming = !bIsLockedPrefabChild && !IsInspectingForeignWorld();

        Outliner.List.EmplaceUserData<FEntityListViewItemData>(ItemEntity).Entity = Entity;

        if (Registry.HasAny<FSelectedInEditorComponent>(Entity))
        {
            Outliner.List.Get<FTreeNodeState>(ItemEntity).bSelected = true;
        }

        // Only show an expander if the entity actually has child entities; lazy expansion populates them.
        const bool bHasChildren = Registry.GetHierarchy().GetChildCount(Entity) > 0;
        Outliner.List.MarkHasLazyChildren(ItemEntity, bHasChildren);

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

        const SNameComponent& NameComponent = Registry.Get<ECS::Read<SNameComponent>>(Entity);
        const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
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
        auto It = Outliner.EntityRows.Find(Entity);
        if (It == nullptr)
        {
            return;
        }

        // RemoveNode tears down the subtree; walk hierarchy first to clear Outliner.EntityRows for descendants.
        ECS::FRegistry& Registry = GetSceneRegistry();
        if (Registry.IsValid(Entity))
        {
            Registry.GetHierarchy().ForEachChild(Entity, [&](ECS::FEntity Child)
            {
                RemoveEntityFromOutliner(Child);
            });
        }

        Outliner.List.RemoveNode(*It);
        Outliner.EntityRows.Remove(Entity);
    }

    void FSceneEditorTool::ReparentEntityInOutliner(ECS::FEntity Entity)
    {
        // Remember the old tree parent before the move; it may lose its last child here.
        ECS::FEntity OldParent = ECS::NullEntity;
        if (auto It = Outliner.EntityRows.Find(Entity); It != nullptr)
        {
            FTreeNodeID ParentNode = Outliner.List.GetParentNode(*It);
            if (ParentNode.IsValid())
            {
                OldParent = Outliner.List.Get<FEntityListViewItemData>(ParentNode).Entity;
            }
        }

        // Drop and re-add the row; new parent's lazy children rebuild on next expand.
        RemoveEntityFromOutliner(Entity);
        PlaceOutlinerRows({ AddEntityToOutliner(Entity) });

        // The old parent's expander is stale if that was its only child.
        RefreshOutlinerExpander(OldParent);
    }

    void FSceneEditorTool::RefreshOutlinerExpander(ECS::FEntity Entity)
    {
        if (Entity == ECS::NullEntity)
        {
            return;
        }
        auto It = Outliner.EntityRows.Find(Entity);
        if (It == nullptr)
        {
            return;
        }

        ECS::FRegistry& Registry = GetSceneRegistry();
        const bool bHasChildren = Registry.GetHierarchy().GetChildCount(Entity) > 0;
        Outliner.List.MarkHasLazyChildren((*It), bHasChildren);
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
        Outliner.List.RebuildIfDirty(Outliner.Context);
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
            auto It = Outliner.EntityRows.Find(Chain[i]);
            if (It != nullptr)
            {
                Outliner.List.ExpandNode((*It), Outliner.Context);
            }
        }

        auto It = Outliner.EntityRows.Find(Entity);
        if (It != nullptr)
        {
            Outliner.List.RequestScrollToNode(*It);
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
        TVector<FTreeNodeID> Added;
        Registry.GetHierarchy().ForEachChild(Data.Entity, [&](ECS::FEntity Child)
        {
            if (IsOutlinerEntityVisible(Child) && !Outliner.EntityRows.Contains(Child))
            {
                Added.Add(AddEntityToOutliner(Child));
            }
        });
        PlaceOutlinerRows(Added);
    }

    void FSceneEditorTool::OnOutlinerEntityConstructed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (Registry.HasAny<FHideInSceneOutliner>(Entity))
        {
            return;
        }
        // Defer to next flush, since the parent link may not be set yet.
        Outliner.PendingAdds.Add(Entity);
    }

    void FSceneEditorTool::OnOutlinerEntityDestroyed(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        (void)Registry;

        // Deleting the last child must drop the parent's twisty, and the parent link is still intact here.
        ECS::FEntity ParentEntity = ECS::NullEntity;
        if (auto It = Outliner.EntityRows.Find(Entity); It != nullptr)
        {
            FTreeNodeID ParentNode = Outliner.List.GetParentNode(*It);
            if (ParentNode.IsValid())
            {
                ParentEntity = Outliner.List.Get<FEntityListViewItemData>(ParentNode).Entity;
            }
        }
        else
        {
            ParentEntity = GetSceneRegistry().GetHierarchy().GetParent(Entity);
        }

        Outliner.PendingRemovals.Add(Entity);

        // Skipped during a restore, which recreates every entity and reloads the table from the snapshot.
        if (!bRestoringTransaction)
        {
            Outliner.PendingFolderRemovals.Add(Entity);
        }

        if (ParentEntity != ECS::NullEntity)
        {
            Outliner.PendingExpanders.Add(ParentEntity);
        }
    }

    void FSceneEditorTool::FlushOutlinerRemovals()
    {
        if (Outliner.PendingRemovals.IsEmpty())
        {
            return;
        }

        THashSet<ECS::FEntity> Removed;
        Removed.Reserve(Outliner.PendingRemovals.Num());
        TVector<FTreeNodeID> Nodes;
        Nodes.Reserve(Outliner.PendingRemovals.Num());
        for (ECS::FEntity Entity : Outliner.PendingRemovals)
        {
            Removed.Add(Entity);
            if (auto It = Outliner.EntityRows.Find(Entity); It != nullptr)
            {
                Nodes.Add(*It);
                Outliner.EntityRows.Remove(Entity);
            }
        }
        Outliner.List.RemoveNodes(Nodes);

        const auto IsRemoved = [&Removed](ECS::FEntity Entity) { return Removed.Contains(Entity); };
        Outliner.PendingAdds.RemoveAll(IsRemoved);

        PrunePendingFolderRemovals();
        Outliner.PendingRemovals.Reset();
    }

    void FSceneEditorTool::PrunePendingFolderRemovals()
    {
        if (Outliner.PendingFolderRemovals.IsEmpty())
        {
            return;
        }

        if (SSceneFolderComponent* Folders = GetEditableSceneFolders())
        {
            THashSet<ECS::FEntity> Removed;
            Removed.Reserve(Outliner.PendingFolderRemovals.Num());
            for (ECS::FEntity Entity : Outliner.PendingFolderRemovals)
            {
                Removed.Add(Entity);
            }
            Folders->RemoveEntitiesIf([&Removed](ECS::FEntity Entity) { return Removed.Contains(Entity); });
        }
        for (ECS::FEntity Entity : Outliner.PendingFolderRemovals)
        {
            Outliner.EntityFolders.Remove(Entity);
        }
        Outliner.PendingFolderRemovals.Reset();
    }

    void FSceneEditorTool::BeginDestroyTransaction(const TVector<ECS::FEntity>& Doomed)
    {
        FEditorTool::BeginDestroyTransaction(Doomed);

        // A deleted entity leaves its folder, so undo has to bring the membership back with it.
        if (SupportsSceneFolders())
        {
            RecordSceneFolderSnapshot();
        }
    }

    void FSceneEditorTool::EndTransaction(FName Name)
    {
        // Before the commit, so the step's after-image never files an entity the step destroyed.
        PrunePendingFolderRemovals();
        FEditorTool::EndTransaction(Name);
    }

    void FSceneEditorTool::FlushOutlinerPending()
    {
        // Before the adds, so an entity destroyed after it was queued never gets a row.
        FlushOutlinerRemovals();

        // Iterate by index; AddEntityToOutliner could grow the queue.
        TVector<FTreeNodeID> Added;
        for (int32 i = 0; i < Outliner.PendingAdds.Num(); ++i)
        {
            Added.Add(AddEntityToOutliner(Outliner.PendingAdds[i]));
        }
        Outliner.PendingAdds.Reset();
        PlaceOutlinerRows(Added);

        // The destroy has settled by now, and the refresh no-ops for parents that were removed too.
        for (ECS::FEntity Parent : Outliner.PendingExpanders)
        {
            RefreshOutlinerExpander(Parent);
        }
        Outliner.PendingExpanders.Reset();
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
        auto It = Outliner.EntityFolders.Find(Entity);
        if (It != nullptr)
        {
            return (*It);
        }

        const SSceneFolderComponent* Folders = GetSceneFolders();
        return Folders != nullptr ? Folders->FindEntityFolder(Entity) : SSceneFolderComponent::NoFolder;
    }

    FTreeNodeID FSceneEditorTool::FindFolderNode(uint32 FolderID) const
    {
        auto It = Outliner.FolderRows.Find(FolderID);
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
        Outliner.FolderRows.Reset();
        Outliner.EntityFolders.Reset();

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
        TVector<FTreeNodeID> Added;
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
            return LHSDepth != RHSDepth ? LHSDepth < RHSDepth : LHS->ID < RHS->ID;
        });

        for (const SSceneFolder* Folder : Ordered)
        {
            FFixedString Label;
            Label.Append(LE_ICON_FOLDER).Append(" ").Append(*Folder->Name);

            const FTreeNodeID ParentNode = FindFolderNode(Folder->ParentID);
            const FTreeNodeID Node = Tree.CreateNode(ParentNode, FStringView(Label.GetData(), Label.Len()), GetFolderRowHash(Folder->ID));
            Outliner.FolderRows[Folder->ID] = Node;
            Added.Add(Node);

            Tree.EmplaceUserData<FEntityListViewItemData>(Node).FolderID = Folder->ID;

            FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(Node);
            Display.IconText = LE_ICON_FOLDER;
            Display.IconColor = EditorColors::AccentAlt();
            Display.bAllowRenaming = !IsInspectingForeignWorld();
            Display.TooltipTitle = FString(LE_ICON_FOLDER " ") + *Folder->Name;
            Display.TooltipSubtitle = "Outliner folder, organization only";
            Display.bTooltipBuilt = true;

            for (ECS::FEntity Member : Folder->Entities)
            {
                if (Registry.IsValid(Member))
                {
                    Outliner.EntityFolders[Member] = Folder->ID;
                }
            }
        }

        PlaceOutlinerRows(Added);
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

        Outliner.List.MarkTreeDirty();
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

        if (const FTreeNodeID Node = FindFolderNode(FolderID); Outliner.List.IsValid(Node))
        {
            FTreeNodeDisplay& Display = Outliner.List.Get<FTreeNodeDisplay>(Node);
            Display.DisplayName = FString(LE_ICON_FOLDER " ") + FString(NewName);
            Display.TooltipTitle = Display.DisplayName;
            PlaceOutlinerRows({ Node });
        }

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

        Outliner.List.MarkTreeDirty();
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

        Outliner.List.MarkTreeDirty();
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

            const SPrefabInstanceComponent* PrefabInstance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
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
                Outliner.EntityFolders.Remove(Entity);
            }
            else
            {
                Outliner.EntityFolders[Entity] = FolderID;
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

        const bool bEditable = !IsInspectingForeignWorld();
        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Subfolder", nullptr, false, bEditable))
        {
            Outliner.PendingFolderRename = CreateSceneFolder(MakeUniqueFolderName(FolderID), FolderID);
        }

        if (ImGui::MenuItem(LE_ICON_PENCIL " Rename", "F2", false, bEditable))
        {
            Outliner.PendingFolderRename = FolderID;
        }

        ImGui::Separator();

        if (ImGui::MenuItem(LE_ICON_SELECT_GROUP " Select Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SelectFolderContents(FolderID);
        }

        if (ImGui::MenuItem(LE_ICON_EYE_OFF " Hide Contents in Editor", nullptr, false, !Contents.IsEmpty()))
        {
            SetEntitiesHiddenInEditor(Contents, true);
        }

        if (ImGui::MenuItem(LE_ICON_EYE " Show Contents in Editor", nullptr, false, !Contents.IsEmpty()))
        {
            SetEntitiesHiddenInEditor(Contents, false);
        }

        if (ImGui::MenuItem(LE_ICON_POWER " Disable Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SetEntitiesDisabled(Contents, true);
        }
        ImGuiX::TextTooltip("{}", "Disabled entities do nothing in the game. Saved with the scene.");

        if (ImGui::MenuItem(LE_ICON_POWER " Enable Contents", nullptr, false, !Contents.IsEmpty()))
        {
            SetEntitiesDisabled(Contents, false);
        }

        if (ImGui::BeginMenu(LE_ICON_FOLDER_MOVE " Move Folder Into", bEditable))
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

        if (ImGui::MenuItem(LE_ICON_FOLDER_REMOVE " Delete Folder", nullptr, false, bEditable))
        {
            DeleteSceneFolder(FolderID, false);
        }
        ImGuiX::TextTooltip("{}", "Removes the folder. Its contents move up to the parent folder.");

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Danger());
        if (ImGui::MenuItem(LE_ICON_TRASH_CAN " Delete Folder and Contents", nullptr, false, bEditable))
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
            Outliner.PendingFolderRename = NewFolder;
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
            Outliner.PendingFolderRename = CreateSceneFolder(MakeUniqueFolderName(SSceneFolderComponent::NoFolder), SSceneFolderComponent::NoFolder);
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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
        const SPrefabInstanceComponent* Instance = Registry.TryGet<ECS::Read<SPrefabInstanceComponent>>(Entity);
        if (Instance != nullptr && !Instance->bIsRoot)
        {
            return "Cannot reparent prefab-instance children. Edit the source prefab instead.";
        }

        if (Registry.HasAll<SStreamedEntityComponent>(Entity))
        {
            return "Cannot reparent an entity a level instance streamed in. Open the level to edit it.";
        }

        return FString();
    }

    bool FSceneEditorTool::ReparentEntityTransacted(ECS::FEntity Entity, ECS::FEntity NewParent, bool bKeepWorldTransform, FString* OutRefusal)
    {
        return ReparentEntitiesTransacted({ Entity }, NewParent, bKeepWorldTransform, OutRefusal);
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
    }

    void FSceneEditorTool::RemoveComponentTransacted(FName Label, ECS::FEntity Entity, CStruct* ComponentType)
    {
        BeginComponentTransaction(TVector<ECS::FEntity>{ Entity }, ComponentType);
        RemoveComponent(Entity, ComponentType);
        EndTransaction(Label);

        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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
        Outliner.List.MarkTreeDirty();
        MarkDetailsDirty();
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

    void FSceneEditorTool::ClearCopies() const
    {
        GetSceneRegistry().ClearComponent<FCopiedTag>();
    }

    void FSceneEditorTool::CopyEntity(ECS::FEntity& To, ECS::FEntity From)
    {
        World->DuplicateEntity(To, From, &EditorEntityUtils::DefaultDuplicateFilter);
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
        float Speed = EditorCamera.Speed;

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
            if (ImGuiX::SliderFloat("##Speed", &Speed, 0.1f, 100.0f, "%.1fx"))
            {
                EditorCamera.Speed = Speed;
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Reset##Speed"))
            {
                Speed = 1.0f;
                EditorCamera.Speed = 1.0f;
            }

            ImGui::Separator();

            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Accent());
            ImGui::TextUnformatted(LE_ICON_AXIS_ARROW);
            ImGui::PopStyleColor();
            ImGui::SameLine();
            ImGuiX::TextTooltip("Translation (Location)");
            FVector3 CameraLocation = World->GetEntityTransform(EditorEntity).GetLocation();
            if (ImGuiX::DragFloat3("T", Math::ValuePtr(CameraLocation), 0.01f))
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

            if (ImGuiX::DragFloat3("R", Math::ValuePtr(CameraEulerDegrees), 0.01f))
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

        if (ImGui::Checkbox("Enable Snap", &GizmoSettings.bSnap))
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
            ImGui::BeginDisabled(!GizmoSettings.bSnap);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("0.1")) { GizmoSettings.TranslateStep = 0.1f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("1.0")) { GizmoSettings.TranslateStep = 1.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("5.0")) { GizmoSettings.TranslateStep = 5.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("10"))  { GizmoSettings.TranslateStep = 10.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("50"))  { GizmoSettings.TranslateStep = 50.0f; bAnySettingDirty = true; }
            if (ImGuiX::DragFloat("Value##Translation", &GizmoSettings.TranslateStep, 0.1f, 0.01f, 1000.0f, "%.2f units")) { bAnySettingDirty = true; }
            ImGui::EndDisabled();
            ImGui::Unindent();
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Rotation", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PushID("Rotate");
            ImGui::Indent();
            ImGui::BeginDisabled(!GizmoSettings.bSnap);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("1 " LE_ICON_ANGLE_ACUTE))  { GizmoSettings.RotateStepDegrees = 1.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("5 " LE_ICON_ANGLE_ACUTE))  { GizmoSettings.RotateStepDegrees = 5.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("15 " LE_ICON_ANGLE_ACUTE)) { GizmoSettings.RotateStepDegrees = 15.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("45 " LE_ICON_ANGLE_ACUTE)) { GizmoSettings.RotateStepDegrees = 45.0f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("90 " LE_ICON_ANGLE_ACUTE)) { GizmoSettings.RotateStepDegrees = 90.0f; bAnySettingDirty = true; }
            if (ImGuiX::DragFloat("Value##Rotation", &GizmoSettings.RotateStepDegrees, 0.5f, 0.1f, 180.0f, "%.1f " LE_ICON_ANGLE_ACUTE)) { bAnySettingDirty = true; }
            ImGui::EndDisabled();
            ImGui::Unindent();
            ImGui::PopID();
        }

        if (ImGui::CollapsingHeader("Scale", ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PushID("Scale");
            ImGui::Indent();
            ImGui::BeginDisabled(!GizmoSettings.bSnap);
            ImGui::Text("Presets:"); ImGui::SameLine();
            if (ImGui::Button("0.1"))  { GizmoSettings.ScaleStep = 0.1f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("0.25")) { GizmoSettings.ScaleStep = 0.25f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("0.5"))  { GizmoSettings.ScaleStep = 0.5f; bAnySettingDirty = true; } ImGui::SameLine();
            if (ImGui::Button("1.0"))  { GizmoSettings.ScaleStep = 1.0f; bAnySettingDirty = true; }
            if (ImGuiX::DragFloat("Value##Scale", &GizmoSettings.ScaleStep, 0.01f, 0.01f, 10.0f, "%.2f")) { bAnySettingDirty = true; }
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
        switch (GizmoSettings.Operation)
        {
        case EGizmoOperation::Translate: Icon = LE_ICON_AXIS_ARROW; break;
        case EGizmoOperation::Rotate:    Icon = LE_ICON_ROTATE_360; break;
        case EGizmoOperation::Scale:     Icon = LE_ICON_ARROW_TOP_RIGHT_BOTTOM_LEFT; break;
        }

        if (ImGuiX::IconButton(Icon, "##GizmoMode", 0xFFFFFFFF, BtnSize))
        {
            GizmoSettings.Operation = NextGizmoOperation(GizmoSettings.Operation);
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Gizmo: %s (Space)", ToString(GizmoSettings.Operation));
        }

        ImGui::SameLine();

        const bool bIsLocalMode = GizmoSettings.Space == EGizmoSpace::Local;
        const char* ModeIcon = bIsLocalMode ? LE_ICON_AXIS_ARROW : LE_ICON_EARTH;
        const ImColor ModeIconColor = bIsLocalMode ? ImColor(EditorColors::Accent()) : ImColor(EditorColors::TextPrimary());
        if (ImGuiX::IconButton(ModeIcon, "##GizmoSpace", ModeIconColor, BtnSize))
        {
            GizmoSettings.ToggleSpace();
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Gizmo Space: %s (X)", bIsLocalMode ? "Local" : "World");
        }

        if (GizmoSettings.bSnap)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::WithAlpha(EditorColors::Accent(), 0.6f));
        }
        ImGui::SameLine();
        bool bSnapWasEnabled = GizmoSettings.bSnap;
        if (ImGuiX::IconButton(LE_ICON_MAGNET, "##SnapToggle", 0xFFFFFFFF, BtnSize))
        {
            GizmoSettings.bSnap = !GizmoSettings.bSnap;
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

    void FSceneEditorTool::RegisterSceneEditorActions()
    {
        // Hotkeys are suppressed while right-mouse flying so W/E/R/Q act as fly keys, not mode switches.
        auto Hovered = [this] { return ViewportPanel.IsAnyViewHovered() && !EditorCamera.HasMouse() && !ViewportPanel.bPaneLooking; };
        auto SelectionEditable = [this] { return ViewportPanel.IsAnyViewHovered() || Outliner.bActive; };

        RegisterAction({"Translate Mode", "Gizmo", "Switch the gizmo to translate (move) mode",
            FInputChord{ImGuiKey_W}, [this] { GizmoSettings.Operation = EGizmoOperation::Translate; }, Hovered});

        RegisterAction({"Rotate Mode", "Gizmo", "Switch the gizmo to rotate mode",
            FInputChord{ImGuiKey_E}, [this] { GizmoSettings.Operation = EGizmoOperation::Rotate; }, Hovered});

        RegisterAction({"Scale Mode", "Gizmo", "Switch the gizmo to scale mode",
            FInputChord{ImGuiKey_R}, [this] { GizmoSettings.Operation = EGizmoOperation::Scale; }, Hovered});

        RegisterAction({"Toggle Local/World", "Gizmo", "Switch the gizmo between world-space and entity-local space",
            FInputChord{ImGuiKey_X}, [this] { GizmoSettings.ToggleSpace(); }, Hovered});

        RegisterAction({"Cycle Gizmo", "Gizmo", "Cycle the gizmo through translate, rotate and scale",
            FInputChord{ImGuiKey_Space}, [this] { GizmoSettings.Operation = NextGizmoOperation(GizmoSettings.Operation); }, Hovered});

        RegisterAction({"Focus Selection", "View", "Frame the camera on the last-selected entity",
            FInputChord{ImGuiKey_F}, [this] { FocusViewportToEntity(GetLastSelectedEntity()); }});

        RegisterAction({"Copy Entities", "Selection", "Copy the selection to the entity clipboard",
            FInputChord{ImGuiKey_C, true}, [this] { CopySelection(); }, SelectionEditable});

        RegisterAction({"Duplicate Entities", "Selection", "Duplicate the selection in place",
            FInputChord{ImGuiKey_D, true}, [this] { DuplicateSelection(); }, SelectionEditable});

        RegisterAction({"Paste Entities", "Selection", "Paste the entities last copied",
            FInputChord{ImGuiKey_V, true}, [this] { PasteCopies(); }, SelectionEditable});

        // A picked visualizer handle takes Delete for itself.
        RegisterAction({"Delete Selection", "Selection", "Delete every selected entity",
            FInputChord{ImGuiKey_Delete}, [this] { DeleteSelection(); },
            [this, SelectionEditable] { return SelectionEditable() && !HasVisualizerSubSelection(); }});
    }

    void FSceneEditorTool::CopySelection()
    {
        if (RefuseForeignEdit())
        {
            return;
        }

        ClearCopies();
        for (ECS::FEntity Selected : SelectedEntities)
        {
            if (GetSceneRegistry().IsValid(Selected))
            {
                AddEntityToCopies(Selected);
            }
        }
    }

    void FSceneEditorTool::DuplicateSelection()
    {
        const TVector<ECS::FEntity> Selection(SelectedEntities.begin(), SelectedEntities.end());
        DuplicateAndSelect(TSpan<const ECS::FEntity>(Selection.GetData(), Selection.Num()), "Duplicate");
    }

    void FSceneEditorTool::PasteCopies()
    {
        TVector<ECS::FEntity> Sources;
        GetSceneRegistry().View<FCopiedTag>().ForEach([&](ECS::FEntity Tagged) { Sources.Add(Tagged); });
        if (!Sources.IsEmpty())
        {
            DuplicateAndSelect(TSpan<const ECS::FEntity>(Sources.GetData(), Sources.Num()), "Paste");
        }
    }

    void FSceneEditorTool::DeleteSelection()
    {
        RequestDeleteEntities(TVector<ECS::FEntity>(SelectedEntities.begin(), SelectedEntities.end()));
    }

    void FSceneEditorTool::UpdateCameraPreview()
    {
        CameraPreview.bActive = false;

        IRenderScene* RenderScene = World ? World->GetRenderer() : nullptr;
        if (RenderScene == nullptr)
        {
            return;
        }

        // A new scene can land at the freed one's address, so SetCaptureView's return is authoritative.
        if (RenderScene != CameraPreview.Scene)
        {
            CameraPreview.Scene  = RenderScene;
            CameraPreview.Handle = -1;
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
            if (CameraPreview.Handle >= 0 && !RenderScene->SetCaptureView(CameraPreview.Handle, FViewVolume{}, false))
            {
                CameraPreview.Handle = -1;   // stale handle from a rebuilt scene
            }
            return;
        }

        // A non-active camera has no resolved ViewVolume, so the view is built from its transform.
        const SCameraComponent& Camera = Registry.Get<ECS::Read<SCameraComponent>>(Selected);
        const FTransform CameraWorld = World->GetEntityTransform(Selected);
        const FVector3 Position = CameraWorld.GetLocation();
        const FVector3 Forward  = CameraWorld.TransformDirection(FVector3(0.0f, 0.0f, 1.0f));
        const FVector3 Up       = CameraWorld.TransformDirection(FVector3(0.0f, 1.0f, 0.0f));

        // ViewVolume only tracks the property for the active camera, so a selected one would be stale.
        FViewVolume View(Camera.FOV, (float)FCameraPreview::kWidth / (float)FCameraPreview::kHeight);
        View.SetView(Position, Forward, Up);

        // If the first call rejects the handle, register against the live scene and retry once.
        for (int32 Attempt = 0; Attempt < 2; ++Attempt)
        {
            if (CameraPreview.Handle < 0)
            {
                CameraPreview.Handle = RenderScene->RegisterCaptureView(FUIntVector2(FCameraPreview::kWidth, FCameraPreview::kHeight));
                if (CameraPreview.Handle < 0)
                {
                    return;
                }
            }

            if (RenderScene->SetCaptureView(CameraPreview.Handle, View, true))
            {
                CameraPreview.bActive = true;
                return;
            }

            CameraPreview.Handle = -1;
        }
    }

    void FSceneEditorTool::DrawCameraPreviewOverlay(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize)
    {
        // Drag the top-left corner grip to resize, and the scale persists per tool.
        CameraPreview.bMouseOver = false;
        const int32 PreviewID = (CameraPreview.bActive && CameraPreview.Handle >= 0 && World->GetRenderer() != nullptr)
            ? World->GetRenderer()->GetCaptureDisplayResourceID(CameraPreview.Handle) : -1;
        if (PreviewID < 0)
        {
            CameraPreview.bResizing = false;
            return;
        }

        const float Margin = 14.0f;
        const ImVec2 Max(ViewportOrigin.x + ViewportSize.x - Margin,
                         ViewportOrigin.y + ViewportSize.y - Margin);

        const ImVec2 Mouse = ImGui::GetMousePos();
        if (CameraPreview.bResizing)
        {
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                // Bottom-right corner is the anchor; scale follows the dragged top-left corner.
                const float ScaleX = (Max.x - Mouse.x) / (float)FCameraPreview::kWidth;
                const float ScaleY = (Max.y - Mouse.y) / (float)FCameraPreview::kHeight;
                CameraPreview.Scale = Math::Clamp(Math::Max(ScaleX, ScaleY), 0.25f, 1.5f);
            }
            else
            {
                CameraPreview.bResizing = false;
                PersistCameraPreviewScale();
            }
        }

        // Fit-clamp keeps the preview inside small viewports regardless of the saved scale.
        const float FitScale = Math::Min((ViewportSize.x * 0.85f) / (float)FCameraPreview::kWidth,
                                         (ViewportSize.y * 0.85f) / (float)FCameraPreview::kHeight);
        const float Scale = Math::Min(CameraPreview.Scale, Math::Max(FitScale, 0.1f));
        const ImVec2 Size((float)FCameraPreview::kWidth * Scale, (float)FCameraPreview::kHeight * Scale);
        const ImVec2 Min(Max.x - Size.x, Max.y - Size.y);

        const float GripExtent = 14.0f;
        const bool bOverGrip = Mouse.x >= Min.x - 6.0f && Mouse.x <= Min.x + GripExtent &&
                               Mouse.y >= Min.y - 6.0f && Mouse.y <= Min.y + GripExtent;
        if (!CameraPreview.bResizing && bOverGrip &&
            ImGui::IsWindowHovered(ImGuiHoveredFlags_RootAndChildWindows) &&
            ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            CameraPreview.bResizing = true;
        }
        CameraPreview.bMouseOver = bOverGrip || CameraPreview.bResizing;
        if (CameraPreview.bMouseOver)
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
        const ImU32 GripCol = CameraPreview.bMouseOver ? IM_COL32(255, 255, 255, 255) : IM_COL32(255, 255, 255, 140);
        DL->AddLine(ImVec2(Min.x + 2.0f, Min.y + 9.0f),  ImVec2(Min.x + 9.0f,  Min.y + 2.0f), GripCol, 2.0f);
        DL->AddLine(ImVec2(Min.x + 2.0f, Min.y + 14.0f), ImVec2(Min.x + 14.0f, Min.y + 2.0f), GripCol, 2.0f);
    }

    void FSceneEditorTool::GatherVisualizerBindings(TVector<FVisualizerBinding>& OutBindings, bool bInteractiveOnly)
    {
        OutBindings.Reset();

        ECS::FRegistry& Registry = GetSceneRegistry();

        // Memoized because a type's visualizer is fixed once registered; a new registration drops the table.
        THashMap<uint32, CComponentVisualizer*>& VisualizerByType = VisualizerCache;

        const int32 RegisteredVisualizers = CComponentVisualizer::GetVisualizers().Num();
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
                    Visualizer = CComponentVisualizer::FindVisualizer(StructType);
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
            if (Visualizers.HiddenTypes.Contains(SupportedType))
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

        auto SelectedView = Registry.View<FSelectedInEditorComponent, ECS::Without<SInheritedDisabledTag>>();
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

        if (!Visualizers.bWholeHierarchy)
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
            CComponentVisualizer::FindVisualizer(VisualizerInteraction.SelectedComponentType);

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
        Context.PDI = GetObservedWorld() != nullptr ? GetObservedWorld()->GetDebugInterface(ESceneOverlay::Editor) : nullptr;
        Context.DrawList = ImGui::GetWindowDrawList();
        Context.View.SetFromCamera(Camera, ViewportOrigin, ViewportSize);
        Context.bViewportHovered = ViewportPanel.bHovered;
        Context.bInputEnabled = bAllowInput && ViewportPanel.bHovered;

        const bool bEnabled = Visualizers.bVisible && Visualizers.bHandles && !IsInspectingForeignWorld();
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

                // Claimed only with a handle picked, so Escape stays free for anything else while there is nothing to clear.
                if (Context.bInputEnabled && HasVisualizerSubSelection() && ImGuiX::ConsumeKeyPress(ImGuiKey_Escape))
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
        if (!Visualizers.bVisible)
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
                    Binding.Visualizer->Draw(World->GetDebugInterface(ESceneOverlay::Editor), Registry, Entity);
                }
            }
        }, 32);
    }

    ECS::FEntity FSceneEditorTool::GetDetailsEntity(const FDetails& Panel) const
    {
        const ECS::FEntity Entity = Panel.bLocked ? Panel.Entity : GetLastSelectedEntity();
        return GetSceneRegistry().IsValid(Entity) ? Entity : ECS::NullEntity;
    }

    TVector<ECS::FEntity> FSceneEditorTool::GetDetailsTargets(const FDetails& Panel)
    {
        TVector<ECS::FEntity> Targets = Panel.OtherEntities;
        Targets.Insert(Panel.Entity, 0);
        return Targets;
    }

    void FSceneEditorTool::MarkDetailsDirty()
    {
        Details.bDirty = true;
        for (const TUniquePtr<FDetails>& Panel : DetailsWindows)
        {
            Panel->bDirty = true;
        }
    }

    void FSceneEditorTool::DropDetails()
    {
        const auto Drop = [](FDetails& Panel)
        {
            Panel.Tables.Reset();
            Panel.OtherEntities.Reset();
            Panel.Entity = ECS::NullEntity;
            Panel.bLocked = false;
            Panel.bDirty = true;
        };
        Drop(Details);
        for (const TUniquePtr<FDetails>& Panel : DetailsWindows)
        {
            Drop(*Panel);
        }
    }

    FName FSceneEditorTool::MakeDetailsWindowName(const FDetails& Panel) const
    {
        const SNameComponent* Name = GetSceneRegistry().TryGet<ECS::Read<SNameComponent>>(Panel.Entity);
        // What follows the marks is the window's identity, so its place survives a change of entity.
        return FName(*Format("{}###Details{}", Name != nullptr ? Name->Name : FName("Entity"), Panel.WindowNumber));
    }

    void FSceneEditorTool::ProcessDetailsWindows()
    {
        DetailsWindows.RemoveAll([this](const TUniquePtr<FDetails>& Panel)
        {
            if (!Panel->Window->bOpen || !Panel->bLocked || GetDetailsEntity(*Panel) == ECS::NullEntity)
            {
                CloseToolWindow(Panel->Window);
                return true;
            }
            Panel->Window->Name = MakeDetailsWindowName(*Panel);
            return false;
        });

        const FDetailsWindowRequest Request = DetailsWindowRequest;
        DetailsWindowRequest = {};
        if (!GetSceneRegistry().IsValid(Request.Entity))
        {
            return;
        }

        int32 Number = 2;
        while (Algo::AnyOf(DetailsWindows, [Number](const TUniquePtr<FDetails>& Panel) { return Panel->WindowNumber == Number; }))
        {
            ++Number;
        }

        FDetails& Panel = *DetailsWindows.EmplaceGetRef(MakeUnique<FDetails>());
        Panel.Entity = Request.Entity;
        Panel.WindowNumber = Number;
        Panel.bLocked = true;
        Panel.bDirty = true;
        Panel.Window = CreateToolWindow(MakeDetailsWindowName(Panel), [this, &Panel](bool) { DrawDetailsPanel(Panel); }, { .FloatBeside = Request.Beside });
    }

    void FSceneEditorTool::DrawDetailsPanel(FDetails& Panel)
    {
        Panel.bLocked = Panel.bLocked && GetSceneRegistry().IsValid(Panel.Entity);
        const ECS::FEntity Entity = GetDetailsEntity(Panel);
        const bool bEntityValid = Entity != ECS::NullEntity;
        if (bEntityValid)
        {
            DrawComponentSearchBar(Panel);
        }

        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::PanelBg());
        ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);

        ImGui::BeginChild("Property Editor", ImVec2(0, 0), true);

        // Last, since a script reload or a prefab refresh frees what a built table points at.
        if (Panel.bDirty || Panel.Entity != Entity || Panel.PrefabGeneration != CPrefab::GetDataGeneration() || !AreDetailsTablesCurrent(Panel))
        {
            RebuildPropertyTables(Panel, Entity);
        }

        if (bEntityValid)
        {
            DrawEntityProperties(Panel);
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
        if (!Registry.IsValid(Entity) || RefuseForeignEdit())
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
        if (auto* Node = Outliner.EntityRows.Find(Entity))
        {
            EditorEntityUtils::RenameOutlinerRow(Outliner.List.Get<FTreeNodeDisplay>(*Node), NewName);
            PlaceOutlinerRows({ *Node });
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

    void FSceneEditorTool::DrawEntityProperties(FDetails& Panel)
    {
        const ECS::FEntity Entity = Panel.Entity;
        const TVector<ECS::FEntity> Targets = GetDetailsTargets(Panel);
        const bool bMultiSelect = Targets.Num() > 1;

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
                ImGuiX::Text("{} Entities Selected", Targets.Num());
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
            DrawAddToEntityOrWorldPopup(Targets);

            if (const FComponentClipboard* Clipboard = GetPasteableComponent(Targets))
            {
                if (ImGui::Button(LE_ICON_CONTENT_PASTE, ActionSize))
                {
                    PasteComponent(*Clipboard, Targets);
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("Paste %s", *SceneEditorToolInternal::FriendlyComponentName(*Clipboard->Type->MakeDisplayName()));
                }
            }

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
                        DeleteSelection();
                    }
                }
                else if (Dialogs::Confirmation("Confirm Deletion",
                    "Are you sure you want to delete entity \"{0}\"?",
                    EntityName))
                {
                    RequestDeleteEntities({ Entity });
                }
            }
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
            {
                ImGui::SetTooltip(bMultiSelect ? "Delete Selected" : "Delete Entity");
            }

            ImGui::EndDisabled();
            ImGui::PopStyleVar();

            ImGui::EndHorizontal();

            ImGui::EndTable();
        }
        ImGui::PopStyleVar(3);

        ImGui::Spacing();

        DrawTagSection(Entity);

        DrawComponentList(Panel);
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
            Outliner.Filter.ComponentFilters.Reset();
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

                        const int32 FilterIndex = Outliner.Filter.ComponentFilters.Find(StructType->GetName());

                        bool bIsFiltered = (FilterIndex != Constants::kIndexNone);
                        if (ImGui::Checkbox(*StructType->MakeDisplayName(), &bIsFiltered))
                        {
                            if (bIsFiltered)
                            {
                                Outliner.Filter.ComponentFilters.Emplace(StructType->GetName());
                            }
                            else
                            {
                                Outliner.Filter.ComponentFilters.RemoveAt(FilterIndex);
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
        Outliner.bActive = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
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
            Outliner.Filter.FilterName.Draw("##Search");

            ImGui::PopStyleVar();

            if (!Outliner.Filter.FilterName.IsActive())
            {
                ImDrawList* DrawList = ImGui::GetWindowDrawList();
                ImVec2 TextPos = ImGui::GetItemRectMin();
                TextPos.x += Style.FramePadding.x + 2.0f;
                TextPos.y += Style.FramePadding.y;
                DrawList->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()), LE_ICON_FILE_SEARCH " Search entities...");
            }
            ImGui::SetItemTooltip("Finds names holding every word, in the whole scene.\n"
                "c:Light  has a component\ntag:Enemy  has a tag\nis:disabled  also hidden, prefab, script, selected or warning\n"
                "-c:Light  leaves out what matches\ncrate | c:Light  finds either, as OR does");

            ImGui::SameLine();

            const bool bFilterActive = Outliner.Filter.FilterName.IsActive() || !Outliner.Filter.ComponentFilters.IsEmpty();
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
            DrawOutlinerStatusRow();

            ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::PanelBg());
            ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f);
            if (ImGui::BeginChild("EntityList", ImVec2(0, 0), true, ImGuiWindowFlags_NoScrollbar))
            {
                LUMINA_PROFILE_SECTION("Draw Entity List");
                Outliner.List.RebuildIfDirty(Outliner.Context);
                FlushOutlinerPending();
                UpdateOutlinerSearch();
                Outliner.List.Draw(Outliner.Context);

                // A folder created this frame only gets its row on the rebuild the Draw above schedules.
                if (Outliner.PendingFolderRename != SSceneFolderComponent::NoFolder && !Outliner.List.IsDirty())
                {
                    const FTreeNodeID Node = FindFolderNode(Outliner.PendingFolderRename);
                    if (Node.IsValid())
                    {
                        Outliner.List.RequestScrollToNode(Node);
                        Outliner.List.BeginRename(Node);
                    }
                    Outliner.PendingFolderRename = SSceneFolderComponent::NoFolder;
                }

                if (!IsInspectingForeignWorld() && ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->Rect(), ImGui::GetCurrentWindow()->ID))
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

    void FSceneEditorTool::DrawAddToEntityOrWorldPopup(const TVector<ECS::FEntity>& Targets)
    {
        const ECS::FEntity Entity = Targets.IsEmpty() ? ECS::NullEntity : Targets[0];

        ImGui::SetNextWindowViewport(ImGui::GetWindowViewport()->ID);
        ImGui::SetNextWindowSize(ImVec2(450.0f, 550.0f), ImGuiCond_Always);

        if (ImGui::BeginPopup("AddToEntityMenu", ImGuiWindowFlags_NoMove))
        {
            if (Entity == ECS::NullEntity)
            {
                ImGui::TextColored(EditorColors::SectionHeader(), LE_ICON_PLUS " Create New Entity");
                ImGui::Spacing(); ImGui::Separator(); ImGui::Spacing();
            }
            else if (Targets.Num() > 1)
            {
                ImGui::TextColored(EditorColors::AccentAlt(), LE_ICON_SELECT_GROUP " Add to %d selected entities", Targets.Num());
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
                        { LE_ICON_CUBE,         "Cube",     []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Cube); } },
                        { LE_ICON_CIRCLE,       "Sphere",   []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Sphere); } },
                        { LE_ICON_SQUARE,       "Plane",    []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Plane); } },
                        { LE_ICON_CYLINDER,     "Cylinder", []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Cylinder); } },
                        { LE_ICON_CONE,         "Cone",     []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Cone); } },
                        { LE_ICON_GAS_CYLINDER, "Capsule",  []() -> CStaticMesh* { return Meshes::GetPrimitiveMesh(EPrimitiveShape::Capsule); } },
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

                                            Outliner.List.MarkTreeDirty();
                                            MarkDetailsDirty();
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
