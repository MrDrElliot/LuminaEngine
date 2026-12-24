#include "EditorTool.h"

#include "EditorToolContext.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Animation/SkeletonDebugDraw.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Mesh/Mesh.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Core/Console/ConsoleVariable.h"
#include "Core/Object/Package/Package.h"
#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Core/UpdateContext.h"
#include "FileSystem/FileSystem.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Tools/UI/DevUI/DevConsole.h"
#include "Log/Log.h"
#include "Renderer/RHI.h"
#include "Renderer/RHICore.h"
#include "Renderer/RenderManager.h"
#include "Settings/EditorSettings.h"
#include "Thumbnails/ThumbnailUtils.h"
#include "Tools/ComponentVisualizers/ComponentVisualizer.h"
#include "Assets/AssetTypes/Mesh/MeshLibrary.h"
#include "Tools/Screenshot/MovieCapture.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "Transactions/EcsRegistrySnapshotCommand.h"
#include "Transactions/EntityComponentSnapshotCommand.h"
#include "Transactions/EntityCreationCommand.h"
#include "Transactions/EntityDestroyCommand.h"
#include "Transactions/EntityRelationshipCommand.h"
#include "Transactions/EntityTransformCommand.h"
#include "Transactions/ObjectSnapshotCommand.h"
#include "UI/InfoTable.h"
#include "UI/RmlUiBridge.h"
#include "UI/Tools/EditorAssetDropHandlers.h"
#include "World/World.h"
#include "World/WorldManager.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/InputComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Systems/DebugDrawSystem.h"
#include "World/Entity/Components/SocketAttachmentComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/EditorGridRequest.h"
#include "World/Subsystems/TerrainSculptSystem.h"

namespace Lumina::EditorToolInternal
{
    TConsoleVar<bool>  CVarDrawSkeletons    ("Editor.Debug.Skeletons",        false, "Draw the bone hierarchy for every skeletal mesh in the editor viewport.");
    TConsoleVar<bool>  CVarSkeletonNames    ("Editor.Debug.SkeletonNames",    false, "Label bones with their names (requires Editor.Debug.Skeletons).");
    TConsoleVar<bool>  CVarSkeletonAxes     ("Editor.Debug.SkeletonAxes",     false, "Draw a per-bone local X/Y/Z axis triad.");
    TConsoleVar<bool>  CVarSkeletonXRay     ("Editor.Debug.SkeletonXRay",     true,  "Draw bones without depth testing so they show through the mesh.");
    TConsoleVar<float> CVarSkeletonNameDist ("Editor.Debug.SkeletonNameDist", 10.0f, "Max camera distance (meters) at which bone names are drawn.");
    TConsoleVar<float> CVarSkeletonJointDist("Editor.Debug.SkeletonJointDist", 20.0f, "Max camera distance (meters) at which joint spheres and axes are drawn.");
    TConsoleVar<float> CVarSkeletonShapeDist("Editor.Debug.SkeletonShapeDist", 75.0f, "Max camera distance (meters) at which bones keep their octahedral shape instead of collapsing to a line.");

    // How far along Normal a mesh's origin sits when its bounds just touch a surface facing Normal.
    float RestingOffset(const SAABB& Bounds, const FVector3& Normal)
    {
        const FVector3 Center = (Bounds.Min + Bounds.Max) * 0.5f;
        const FVector3 Half   = (Bounds.Max - Bounds.Min) * 0.5f;
        return Math::Abs(Normal.x) * Half.x + Math::Abs(Normal.y) * Half.y + Math::Abs(Normal.z) * Half.z - Math::Dot(Center, Normal);
    }

    FVector3 AbsComponents(const FVector3& Value)
    {
        return FVector3(Math::Abs(Value.x), Math::Abs(Value.y), Math::Abs(Value.z));
    }

    // The box about the origin that holds Bounds once turned by Rotation and scaled by Scale.
    SAABB OrientBounds(const SAABB& Bounds, const FQuat& Rotation, float Scale)
    {
        const FVector3 Center = Rotation * ((Bounds.Min + Bounds.Max) * (0.5f * Scale));
        const FVector3 Half   = (Bounds.Max - Bounds.Min) * (0.5f * Scale);
        const FVector3 Extent = AbsComponents(Rotation * FVector3(Half.x, 0.0f, 0.0f))
                              + AbsComponents(Rotation * FVector3(0.0f, Half.y, 0.0f))
                              + AbsComponents(Rotation * FVector3(0.0f, 0.0f, Half.z));
        SAABB Oriented;
        Oriented.Min = Center - Extent;
        Oriented.Max = Center + Extent;
        return Oriented;
    }
}

namespace Lumina
{

    FEditorTool::FEditorTool(IEditorToolContext* Context, const FString& DisplayName, CWorld* InWorld)
        : ToolContext(Context)
        , ToolName(DisplayName)
        , World(InWorld)
        , EditorEntity(ECS::NullEntity)
    {
        // Command-based Undo/Redo routes its post-apply cache rebuild through the tool's existing hook.
        TransactionManager.OnPostApply = [this]() { OnPostUndoRedo(); };
    }

    FEditorTool::~FEditorTool() = default;

    void FEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);
    }

    void FEditorTool::SplitDockingLayoutLeftRight(ImGuiID InDockspaceID, float InRightFraction, ImGuiID& OutLeftDockID, ImGuiID& OutRightDockID)
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Right, InRightFraction, &OutRightDockID, &OutLeftDockID);
    }

    void FEditorTool::SplitDockingLayoutLeftRight(ImGuiID InDockspaceID, const char* InLeftWindowName, const char* InRightWindowName, float InRightFraction)
    {
        ImGuiID LeftDockID = 0, RightDockID = 0;
        SplitDockingLayoutLeftRight(InDockspaceID, InRightFraction, LeftDockID, RightDockID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName(InLeftWindowName, InDockspaceID), LeftDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(InRightWindowName, InDockspaceID), RightDockID);
    }

    void FEditorTool::DrawEmptyState(const char* Icon, const char* Title, const char* Hint)
    {
        const ImVec2 WindowSize = ImGui::GetWindowSize();
        ImGui::SetCursorPosY(Math::Max(ImGui::GetCursorPosY(), WindowSize.y * 0.5f - 40.0f));

        auto DrawCentered = [&WindowSize](const char* Text)
        {
            ImGui::SetCursorPosX(Math::Max(ImGui::GetStyle().WindowPadding.x, (WindowSize.x - ImGui::CalcTextSize(Text).x) * 0.5f));
            ImGui::TextUnformatted(Text);
        };

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());

        ImGui::PushFont(ImGui::GetIO().Fonts->Fonts[0]);
        DrawCentered(Icon);
        ImGui::PopFont();

        ImGui::Spacing();
        DrawCentered(Title);
        ImGui::Spacing();

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::WithAlpha(EditorColors::TextMuted(), 0.7f));
        DrawCentered(Hint);
        ImGui::PopStyleColor(2);
    }

    void FEditorTool::GenerateThumbnail(CPackage* Package)
    {
        if (!World || !World->GetRenderer())
        {
            return;
        }

        const RHI::FTextureH RenderTarget = World->GetRenderer()->GetDisplayTexture();
        if (!RHI::IsValid(RenderTarget))
        {
            return;
        }

        const RHI::FTextureDesc Desc = RHI::GetTextureDesc(RenderTarget);
        const uint32 SourceWidth  = Desc.Dimension.x;
        const uint32 SourceHeight = Desc.Dimension.y;
        const RHI::FUniqueGPUAllocation Readback = RHI::Malloc((uint64)SourceWidth * SourceHeight * 4u, RHI::kDefaultAlign, RHI::EMemoryType::CPURead);
        RHI::SetDebugName(Readback.Gpu, "Readback.ToolPreview");

        RHI::FCmdListH CL = RHI::OpenCommandList();
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::RasterColorOut | RHI::EStageFlags::PixelShader | RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite | RHI::EAccessFlags::ShaderWrite | RHI::EAccessFlags::ColorWrite,
            RHI::EStageFlags::Transfer,
            RHI::EAccessFlags::TransferRead | RHI::EAccessFlags::TransferWrite);
        RHI::CmdCopyTextureToMemory(CL, RenderTarget, RHI::FTextureSlice{}, Readback, SourceWidth);
        RHI::CmdBarrier(CL,
            RHI::EStageFlags::Transfer, RHI::EAccessFlags::TransferWrite,
            RHI::EStageFlags::Host,
            RHI::EAccessFlags::HostRead);

        // Waits on this copy only, since a device-wide idle would stall unrelated in-flight frame work.
        const uint64 CaptureValue = RHI::Submit(RHI::EQueueType::Graphics, TSpan<const RHI::FCmdListH>{&CL, 1});
        RHI::WaitSemaphore(RHI::GetQueueTimeline(RHI::EQueueType::Graphics), CaptureValue);

        if (const void* MappedMemory = Readback.Cpu)
        {
            FPackageThumbnail& Thumbnail = *Package->GetPackageThumbnail();
            ThumbnailUtils::StoreDownsampledRGBA(Thumbnail,
                static_cast<const uint8*>(MappedMemory), SourceWidth, SourceHeight, (size_t)SourceWidth * 4u);

            // The display image's alpha holds the HDR highlight gain while the editor presents HDR, which a thumbnail must not read as coverage.
            for (int32 Alpha = 3; Alpha < Thumbnail.ImageData.Num(); Alpha += 4)
            {
                Thumbnail.ImageData[Alpha] = 255;
            }
        }
    }

    void FEditorTool::Initialize()
    {
        ToolName = *Format("{0} {1}", GetTitlebarIcon(), *GetToolName());

        if (HasWorld())
        {
            // Use world context as "is initialized", editor worlds don't have a physics scene.
            if (Global::GWorldManager->FindContext(World.Get()) == nullptr)
            {
                Global::GWorldManager->CreateWorldContext(World.Get(), EWorldType::Editor);
            }

            SetupWorldForTool();

            Internal_CreateViewportTool();

            InputViewport = MakeUnique<FInputViewport>();
            InputViewport->SetWorld(World.Get());
            InputViewport->GetContext().SetInputMode(EInputMode::Game);
            FInputViewportRegistry::Get().Register(InputViewport.get());

            RegisterAction({"Draw NavMesh", "View", "Toggle the navmesh debug overlay (View Mode > Navigation)",
                FInputChord{ImGuiKey_P}, []
                {
                    FConsoleRegistry& Console = FConsoleRegistry::Get();
                    Console.SetAs("Nav.DrawDebug", !Console.GetAs<bool>("Nav.DrawDebug"));
                }});
        }

        // Every tool keeps a history, so every tool answers the same chords for it.
        RegisterAction({"Undo", "History", "Revert the last transacted edit",
            FInputChord{ImGuiKey_Z, true}, [this]{ Undo(); }});
        RegisterAction({"Redo", "History", "Re-apply the last undone edit",
            FInputChord{ImGuiKey_Y, true}, [this]{ Redo(); }});

        OnInitialize();
    }

    void FEditorTool::Deinitialize(const FUpdateContext& UpdateContext)
    {
        OnDeinitialize(UpdateContext);

        ToolWindows.Reset();

        // A tool closed mid look would otherwise leave the cursor captured with nothing left to release it.
        EditorCamera.ReleaseMouse(InputViewport.get());

        if (InputViewport)
        {
            FInputViewportRegistry::Get().Unregister(InputViewport.get());
            InputViewport.reset();
        }

        if (HasWorld())
        {
            // Not force destroyed, since this TStrongObjectPtr still holds the world and would then dangle.
            Global::GWorldManager->DestroyWorldContext(World.Get());
            World.Reset();
        }
    }

    void FEditorTool::VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        World = Cast<CWorld>(Func(World.Get()));
        TransactionManager.VisitObjectReferences(Func);
    }

    void FEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        LUMINA_PROFILE_SCOPE();
        LUMINA_PROFILE_TAG(*GetToolName());
        
        EditorCamera.Tick(UpdateContext.GetDeltaTime(),
        {
            .Viewport            = InputViewport.get(),
            .bFocused            = ViewportPanel.bFocused,
            .bHovered            = ViewportPanel.bHovered,
            .bViewGizmoOwnsMouse = ViewGizmo.OwnsMouse(),
        });
        TickEditorActions();

        // Mirrors DrawWorldGrid timing, so every tool calling the base Update gets skeletons free.
        DrawSkeletonDebug();
    }

    void FEditorTool::DrawDrawerContent(bool bFocused)
    {
        LUMINA_PROFILE_SCOPE();

        for (const TUniquePtr<FToolWindow>& Window : ToolWindows)
        {
            if (Window && Window->DrawFunction)
            {
                Window->DrawFunction(bFocused);
            }
        }
    }

    void FEditorTool::DrawSkeletonDebug()
    {
        if (World == nullptr || !EditorToolInternal::CVarDrawSkeletons.GetValue())
        {
            return;
        }

        SkeletonDebugDraw::FOptions Options;
        Options.bAxes          = EditorToolInternal::CVarSkeletonAxes.GetValue();
        Options.bDepthTest     = !EditorToolInternal::CVarSkeletonXRay.GetValue();
        Options.JointDistance  = EditorToolInternal::CVarSkeletonJointDist.GetValue();
        Options.ShapeDistance  = EditorToolInternal::CVarSkeletonShapeDist.GetValue();

        SkeletonDebugDraw::DrawWorldSkeletons(World.Get(), World->GetEditorDebugInterface(), Options);
    }

    void FEditorTool::DrawSkeletonNameLabels(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize)
    {
        if (World == nullptr || !EditorToolInternal::CVarDrawSkeletons.GetValue() || !EditorToolInternal::CVarSkeletonNames.GetValue())
        {
            return;
        }

        SCameraComponent* Camera = World->GetCamera()->GetActiveCamera();
        if (Camera == nullptr)
        {
            return;
        }

        // The same convention the world editor uses, flipping projection Y then mapping to panel pixels.
        FMatrix4 Proj = Camera->GetProjectionMatrix();
        Proj[1][1] *= -1.0f;
        const FMatrix4 ViewProj = Proj * Camera->GetViewMatrix();
        const FVector3 CameraPos = FVector3(Math::Inverse(Camera->GetViewMatrix())[3]);

        const float MaxDist = EditorToolInternal::CVarSkeletonNameDist.GetValue();

        TVector<SkeletonDebugDraw::FBoneLabel> Labels;
        SkeletonDebugDraw::GatherWorldBoneLabels(World.Get(), CameraPos, MaxDist, Labels);
        if (Labels.IsEmpty())
        {
            return;
        }

        for (const SkeletonDebugDraw::FBoneLabel& Label : Labels)
        {
            DrawViewportLabel(ViewProj, ViewportOrigin, ViewportSize, Label.WorldPosition, *Label.Name, IM_COL32(255, 168, 56, 255));
        }
    }

    void FEditorTool::DrawViewportLabel(const FMatrix4& ViewProjection, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize,
                                        const FVector3& WorldPosition, const char* Text, ImU32 AccentColor)
    {
        const FVector4 Clip = ViewProjection * FVector4(WorldPosition, 1.0f);
        if (Clip.w <= 1e-4f)
        {
            return;
        }

        const float ScreenX = (Clip.x / Clip.w * 0.5f + 0.5f) * ViewportSize.x + ViewportOrigin.x;
        const float ScreenY = (1.0f - (Clip.y / Clip.w * 0.5f + 0.5f)) * ViewportSize.y + ViewportOrigin.y;

        const ImVec2 Pad(5.0f, 2.0f);
        const ImVec2 TextSize = ImGui::CalcTextSize(Text);

        // A dark rounded pill keeps names legible against any geometry, with a small marker dot.
        const ImVec2 TextPos(ScreenX + 8.0f, ScreenY - TextSize.y - 4.0f);
        const ImVec2 PillMin(TextPos.x - Pad.x, TextPos.y - Pad.y);
        const ImVec2 PillMax(TextPos.x + TextSize.x + Pad.x, TextPos.y + TextSize.y + Pad.y);

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        DrawList->PushClipRect(ViewportOrigin, ImVec2(ViewportOrigin.x + ViewportSize.x, ViewportOrigin.y + ViewportSize.y), true);
        DrawList->AddRectFilled(PillMin, PillMax, IM_COL32(18, 19, 24, 190), 4.0f);
        DrawList->AddRect(PillMin, PillMax, (AccentColor & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 130), 4.0f);
        DrawList->AddCircleFilled(ImVec2(ScreenX, ScreenY), 2.5f, AccentColor);
        DrawList->AddText(TextPos, IM_COL32(245, 248, 255, 255), Text);
        DrawList->PopClipRect();
    }

    void FEditorTool::DrawSkeletonDebugMenuItems()
    {
        FConsoleRegistry& Console = FConsoleRegistry::Get();

        auto ToggleBool = [&](const char* Name, const char* Label, const char* Tooltip)
        {
            if (const bool* Value = Console.TryGetAs<bool>(Name))
            {
                bool Proxy = *Value;
                if (ImGui::MenuItem(Label, nullptr, &Proxy))
                {
                    Console.SetAs(Name, Proxy);
                }
                if (Tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("%s", Tooltip);
                }
            }
        };

        ToggleBool("Editor.Debug.Skeletons",     LE_ICON_BONE " Show Skeleton", "Draw the bone hierarchy for skeletal meshes.");
        ImGui::Separator();

        const bool bMaster = Console.TryGetAs<bool>("Editor.Debug.Skeletons") && Console.GetAs<bool>("Editor.Debug.Skeletons");
        ImGui::BeginDisabled(!bMaster);
        ToggleBool("Editor.Debug.SkeletonNames", "Bone Names", "Label each bone with its name.");
        ToggleBool("Editor.Debug.SkeletonAxes",  "Bone Axes",  "Draw a per-bone local axis triad.");
        ToggleBool("Editor.Debug.SkeletonXRay",  "X-Ray",      "Draw bones through the mesh (no depth test).");

        auto DragDistance = [&](const char* Name, const char* Label, float MaxValue, const char* Tooltip)
        {
            if (const float* Value = Console.TryGetAs<float>(Name))
            {
                ImGui::SetNextItemWidth(120.0f);
                float Proxy = *Value;
                if (ImGui::DragFloat(Label, &Proxy, 0.25f, 1.0f, MaxValue, "%.0f m"))
                {
                    Console.SetAs(Name, Proxy);
                }
                if (Tooltip && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("%s", Tooltip);
                }
            }
        };

        DragDistance("Editor.Debug.SkeletonNameDist",  "Name Distance",  100.0f,  nullptr);
        DragDistance("Editor.Debug.SkeletonJointDist", "Joint Distance", 500.0f,  "Past this, joint spheres and axes are dropped.");
        DragDistance("Editor.Debug.SkeletonShapeDist", "Shape Distance", 2000.0f, "Past this, every bone collapses to a single line.");
        ImGui::EndDisabled();
    }

    void FEditorTool::DrawActionMenu(const char* MenuLabel, const char* Category)
    {
        bool bAny = false;
        for (const FEditorAction& Action : EditorActions)
        {
            if (Action.Category == Category)
            {
                bAny = true;
                break;
            }
        }

        if (!bAny || !ImGui::BeginMenu(MenuLabel))
        {
            return;
        }

        for (const FEditorAction& Action : EditorActions)
        {
            if (Action.Category != Category)
            {
                continue;
            }

            const FString Shortcut = Action.DefaultChord.ToDisplayString();

            // CanExecute is skipped, since its viewport-hovered gate is false while the pointer is in here.
            const bool bInvocable = (bool)Action.Callback;

            ImGui::BeginDisabled(!bInvocable);
            if (ImGui::MenuItem(*Action.Name, Shortcut.IsEmpty() ? nullptr : *Shortcut))
            {
                Action.Callback();
            }
            ImGui::EndDisabled();

            if (!Action.Description.IsEmpty())
            {
                ImGuiX::WrappedTooltip("{}", *Action.Description);
            }
        }

        ImGui::EndMenu();
    }

    void FEditorTool::TickEditorActions()
    {
        // Every open tool ticks its actions, so without this an unfocused tool's chords fire too.
        if (!bIsActiveTool)
        {
            return;
        }

        // Don't fire shortcuts while a text input field is active.
        const ImGuiIO& IO = ImGui::GetIO();
        if (IO.WantTextInput)
        {
            return;
        }

        const auto TryFire = [&IO](const FEditorAction& Action)
        {
            const FInputChord& Chord = Action.DefaultChord;
            if (!Chord.IsValid() || !Action.Callback)
            {
                return;
            }
            if (Chord.bCtrl != IO.KeyCtrl || Chord.bShift != IO.KeyShift || Chord.bAlt != IO.KeyAlt)
            {
                return;
            }
            if (!ImGui::IsKeyPressed(Chord.Key, Action.bRepeatOnHold) || (Action.CanExecute && !Action.CanExecute()))
            {
                return;
            }

            // Locked once used, so a viewport overlay or edit mode reading the same key later this frame stays quiet.
            ImGuiX::LockKeyThisFrame(Chord.Key);
            Action.Callback();
        };

        // Fired first, and a fired key is locked for the frame, so the tool's own binding on it stays quiet.
        if (ViewportPanel.bHovered && !EditorCamera.HasMouse())
        {
            if (const TVector<FEditorAction>* ModeActions = GetModeActions())
            {
                for (const FEditorAction& Action : *ModeActions)
                {
                    TryFire(Action);
                }
            }
        }

        for (const FEditorAction& Action : EditorActions)
        {
            TryFire(Action);
        }
    }

    FString FInputChord::ToDisplayString() const
    {
        if (!IsValid())
        {
            return FString();
        }
        FString Out;
        if (bCtrl)  Out += "Ctrl+";
        if (bShift) Out += "Shift+";
        if (bAlt)   Out += "Alt+";
        Out += ImGui::GetKeyName(Key);
        return Out;
    }

    FFixedString FEditorTool::GetToolWindowName(char const* ToolWindowName, ImGuiID InDockspaceID)
    {
        DEBUG_ASSERT(ToolWindowName != nullptr);
        return FormatAs<FFixedString>("{}##{:08X}", ToolWindowName, InDockspaceID);
    }

    ImGuiID FEditorTool::CalculateDockspaceID() const
    {
        uint32 DockspaceID = Docking.LocationID;
        char const* const EditorToolTypeName = GetUniqueTypeName();
        DockspaceID = ImHashData(EditorToolTypeName, strlen(EditorToolTypeName), DockspaceID);
        return DockspaceID;
    }

    void FEditorTool::SetWorld(CWorld* InWorld)
    {
        if (World == InWorld)
        {
            return;
        }

        // The old world's level streaming may hold the only reference to the new one, and its teardown releases it.
        TStrongObjectPtr<CWorld> Incoming(InWorld);

        if (World.IsValid())
        {
            // Released after the teardown rather than force-freed while still held, which would dangle.
            Global::GWorldManager->DestroyWorldContext(World.Get());
            World.Reset();
        }

        World = Move(Incoming);

        // Keyed on the world context, since editor worlds intentionally have no physics scene.
        if (Global::GWorldManager->FindContext(World.Get()) == nullptr)
        {
            Global::GWorldManager->CreateWorldContext(World.Get(), EWorldType::Editor);
        }

        if (InputViewport)
        {
            InputViewport->SetWorld(World.Get());
        }

        SetupWorldForTool();
    }

    void FEditorTool::RebindToWorld(CWorld* InWorld)
    {
        World = InWorld;
        if (InputViewport)
        {
            InputViewport->SetWorld(InWorld);
        }
    }

    void FEditorTool::SetupWorldForTool()
    {
        EditorEntity = World->ConstructEntity("Editor Entity");
        World->EmplaceComponent<FHideInSceneOutliner>(EditorEntity);
        World->EmplaceComponent<SCameraComponent>(EditorEntity);
        World->EmplaceComponent<SInputComponent>(EditorEntity);
        World->EmplaceComponent<FEditorComponent>(EditorEntity);
        FVector3 CameraLocation;
        FVector3 CameraTarget;
        GetDefaultCameraPose(CameraLocation, CameraTarget);

        STransformComponent& CameraTransform = World->GetComponent<STransformComponent>(EditorEntity);
        CameraTransform.SetLocation(CameraLocation);
        CameraTransform.SetRotation(Math::FindLookAtRotation(CameraTarget, CameraLocation));

        World->GetCamera()->SetActiveCamera(EditorEntity);
    }

    void FEditorTool::GetDefaultCameraPose(FVector3& OutLocation, FVector3& OutTarget) const
    {
        OutLocation = FVector3(0.0f, 1.25f, 3.25f);
        // Straight ahead down -Z, which is the orientation this pose has always had.
        OutTarget = OutLocation - FVector3(0.0f, 0.0f, 1.0f);
    }

    ECS::FEntity FEditorTool::CreateFloorPlane(float YOffset, float ScaleX, float ScaleY)
    {
        FTransform Transform;
        Transform.Rotate({-90.0f, 0.0f, 0.0f});
        Transform.SetScale(FVector3(ScaleX, ScaleY, 1.0f));
        Transform.Translate(FVector3(0.0f, YOffset, 0.0f));
        
        ECS::FEntity FloorEntity = World->ConstructEntity("FloorPlane", Transform);
        World->EmplaceComponent<FHideInSceneOutliner>(FloorEntity);
        SStaticMeshComponent& MeshComponent = World->EmplaceComponent<SStaticMeshComponent>(FloorEntity);
        MeshComponent.SetStaticMesh(Meshes::GetPrimitiveMesh(EPrimitiveShape::Plane));
        
        return FloorEntity;
    }

    void FEditorTool::DrawMainToolbar(const FUpdateContext& UpdateContext)
    {
        if (IsAssetEditorTool())
        {
            const bool bUnsaved = IsUnsavedDocument();
            ImGui::PushStyleColor(ImGuiCol_Text, bUnsaved ? EditorColors::Warning() : EditorColors::TextDim());
            if (ImGui::MenuItem(bUnsaved ? LE_ICON_CONTENT_SAVE_EDIT "##Save" : LE_ICON_CONTENT_SAVE "##Save"))
            {
                OnSave();
            }
            ImGui::PopStyleColor();
            ImGuiX::TextTooltip("{}", bUnsaved ? "Save (this asset has unsaved changes)" : "Save (no changes)");
        }

        const FFixedString AssetVirtualPath = GetAssetVirtualPath();
        if (!AssetVirtualPath.IsEmpty())
        {
            if (ImGui::MenuItem(LE_ICON_MAGNIFY"##BrowseToAsset"))
            {
                ToolContext->BrowseToAsset(FStringView(*AssetVirtualPath, AssetVirtualPath.Len()));
            }

            ImGuiX::TextTooltip("Browse to asset in Content Browser");

            // Polled, since another program can flip the flag without touching the file.
            if (ImGui::GetFrameCount() % 30 == 0)
            {
                bAssetReadOnlyOnDisk = VFS::IsReadOnlyOnDisk(FStringView(*AssetVirtualPath, AssetVirtualPath.Len()));
            }
            if (bAssetReadOnlyOnDisk)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::Warning());
                if (ImGui::MenuItem(LE_ICON_LOCK " Read-only##ReadOnly"))
                {
                    ToolContext->ConfirmWritable({ FString(*AssetVirtualPath) }, {}, false);
                }
                ImGui::PopStyleColor();
                ImGuiX::TextTooltip("{}", "Read-only on disk, so saving will fail. Click to make it writable.");
            }
        }

        ImGui::BeginDisabled(!CanApplyHistory() || !CanUndo());

        if (ImGui::MenuItem(LE_ICON_UNDO_VARIANT"##Undo"))
        {
            Undo();
        }
        ImGui::EndDisabled();
        
        if (CanUndo())
        {
            ImGuiX::TextTooltip("Undo {} (Ctrl+Z)", *PeekUndoLabel());
        }
        else
        {
            ImGuiX::TextTooltip("Nothing to undo");
        }

        ImGui::BeginDisabled(!CanApplyHistory() || !CanRedo());

        if (ImGui::MenuItem(LE_ICON_REDO_VARIANT"##Redo"))
        {
            Redo();
        }
        ImGui::EndDisabled();
        
        if (CanRedo())
        {
            ImGuiX::TextTooltip("Redo {} (Ctrl+Y)", *PeekRedoLabel());
        }
        else
        {
            ImGuiX::TextTooltip("Nothing to redo");
        }

        // In a menu bar this draws upright, parting the document actions from the menus.
        ImGui::Separator();


        if (ImGui::BeginMenu(LE_ICON_HELP_CIRCLE_OUTLINE" Help"))
        {
            DrawKeybindsMenu();

            if (ImGui::BeginTable("HelpTable", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg))
            {
                DrawHelpMenu();
                ImGui::EndTable();
            }
            ImGui::EndMenu();
        }

        DrawViewModeMenu();
        DrawToolMenu(UpdateContext);
    }

    void FEditorTool::DrawViewModeMenu()
    {
        // Scene tools carry this in their viewport toolbar, so adding it here would give them two menus.
        if (!HasWorld() || DrawsViewModeInViewportToolbar())
        {
            return;
        }

        if (ImGui::BeginMenu(LE_ICON_EYE " Visualize"))
        {
            DrawViewModePopupContents();
            ImGui::EndMenu();
        }
    }

    void FEditorTool::DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize)
    {
        ImGui::Dummy(ImVec2(0, 0));
    }

    bool FEditorTool::ShowsCameraControls() const
    {
        return ShouldDrawViewGizmo() && HasEditorCameraControl() && World->IsValidEntity(EditorEntity)
            && World->HasComponent<STransformComponent>(EditorEntity);
    }

    void FEditorTool::DrawViewGizmo(const ImVec2& ViewportOrigin, const ImVec2& ViewportSize)
    {
        const SCameraComponent* Lens = ShowsCameraControls() ? FindViewCamera() : nullptr;

        const float Margin = FViewGizmo::kMargin * ImGuiX::GetUIScale();
        const ImVec2 Needed = FViewGizmo::GetSize() + ImVec2(Margin, Margin) * 2.0f;
        if (Lens == nullptr || ViewportSize.x < Needed.x || ViewportSize.y < Needed.y)
        {
            ViewGizmo.Reset();
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(*Lens, ViewportOrigin, ViewportSize);
        EditorCamera.UpdateViewGizmo(ViewGizmo, ImVec2(ViewportOrigin.x + ViewportSize.x - Margin, ViewportOrigin.y + Margin), View);
    }

    void FEditorTool::GetViewportImageRect(ImVec2& OutMin, ImVec2& OutSize)
    {
        const ImVec2 ContentRegion = ImGui::GetContentRegionAvail();
        OutMin = ImGui::GetCursorScreenPos();
        OutSize = ImVec2(Math::Max(ContentRegion.x, 64.0f), Math::Max(ContentRegion.y, 64.0f));

        const float MovieAspect = MovieCapture::GetRecordingAspect();
        if (MovieAspect <= 0.0f)
        {
            return;
        }

        const ImVec2 Fitted = (OutSize.x / OutSize.y > MovieAspect)
                            ? ImVec2(std::floor(OutSize.y * MovieAspect), OutSize.y)
                            : ImVec2(OutSize.x, std::floor(OutSize.x / MovieAspect));
        OutMin = ImVec2(std::floor(OutMin.x + (OutSize.x - Fitted.x) * 0.5f), std::floor(OutMin.y + (OutSize.y - Fitted.y) * 0.5f));
        OutSize = Fitted;
    }

    void FEditorTool::UpdateViewportInput(const FUpdateContext& UpdateContext)
    {
        if ((ViewportPanel.bFocused || ViewportPanel.bHovered) && ImGui::IsKeyPressed(ImGuiKey_F11, false))
        {
            ToggleViewportFullscreen();
        }

        ImVec2 CursorScreenPos;
        ImVec2 ViewportSize;
        GetViewportImageRect(CursorScreenPos, ViewportSize);
        ViewportPanel.Min  = CursorScreenPos;
        ViewportPanel.Size = ViewportSize;

        const float AspectRatio = (ViewportSize.x / ViewportSize.y);
        float t = (ViewportSize.x - 500) / (1200 - 500);
        t = Math::Clamp(t, 0.0f, 1.0f);
        const float NewFOV = Math::Mix(120.0f, 50.0f, t);

        if (SCameraComponent* CameraComponent = World->GetCamera()->GetActiveCamera())
        {
            CameraComponent->SetAspectRatio(AspectRatio);

            // Only the editor's own camera takes the width-derived FOV, since a game or cinematic camera authors its own lens.
            if (World->GetCamera()->GetActiveCameraEntity() == EditorEntity)
            {
                CameraComponent->SetFOV(NewFOV);
            }

            if (EditorCamera.IsOrthographic() && HasEditorCameraControl())
            {
                // Match the world-space span perspective covered at the pivot, so toggling holds framing.
                const float Span = 2.0f * EditorCamera.GetViewDistance() * std::tan(Math::Radians(NewFOV) * 0.5f);
                CameraComponent->SetOrthographic(Span * AspectRatio);
            }
            else if (HasEditorCameraControl() && CameraComponent->IsOrthographic())
            {
                CameraComponent->SetPerspectiveProjection();
            }
        }

        // A captured cursor hovers nothing, so a left click mid-gesture would drop focus unless a popup or modal took it.
        if (EditorCamera.HasMouse() && !ViewportPanel.bFocused && !ImGui::IsWindowFocused(ImGuiFocusedFlags_AnyWindow))
        {
            ImGui::SetWindowFocus();
            ViewportPanel.bFocused = true;
        }

        if (ViewportPanel.bHovered)
        {
            if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGui::IsMouseClicked(ImGuiMouseButton_Right) || ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
            {
                ImGui::SetWindowFocus();
                ViewportPanel.bFocused = true;
            }
        }

        if (InputViewport == nullptr)
        {
            return;
        }

        ImGuiViewport* HostViewport = ImGui::GetWindowViewport();
        const ImVec2 WindowOrigin = HostViewport->Pos;
        InputViewport->SetNativeWindowHandle(HostViewport->PlatformHandle);

        const ImVec2 PanelMin(CursorScreenPos.x - WindowOrigin.x, CursorScreenPos.y - WindowOrigin.y);
        const ImVec2 PanelMax(PanelMin.x + ViewportSize.x, PanelMin.y + ViewportSize.y);
        InputViewport->SetWindowRect(int(PanelMin.x), int(PanelMin.y), int(PanelMax.x), int(PanelMax.y));

        uint32 RTW = uint32(Math::Max(ViewportSize.x, 1.0f));
        uint32 RTH = uint32(Math::Max(ViewportSize.y, 1.0f));
        if (World != nullptr)
        {
            if (IRenderScene* Scene = World->GetRenderer())
            {
                const FUIntVector2 Extent = Scene->GetRenderExtent();
                if (Extent.x > 0 && Extent.y > 0)
                {
                    RTW = Extent.x;
                    RTH = Extent.y;
                }
            }
        }
        InputViewport->SetRenderTargetSize(RTW, RTH);

        if (World != nullptr)
        {
            uint32 RecordingWidth = 0;
            uint32 RecordingHeight = 0;
            const bool bRecording = MovieCapture::GetRecordingSize(World->GetRenderer(), RecordingWidth, RecordingHeight);
            RmlUi::SetWorldDisplaySize(World.Get(), bRecording
                ? FUIntVector2(RecordingWidth, RecordingHeight)
                : FUIntVector2(uint32(Math::Max(ViewportSize.x, 1.0f)), uint32(Math::Max(ViewportSize.y, 1.0f))));
        }

        FInputViewportRegistry::Get().UpdateViewportFocus(InputViewport.get(), ViewportPanel.bHovered, ViewportPanel.bFocused);
    }

    void FEditorTool::DrawMainView(const FUpdateContext& UpdateContext)
    {
        // Null once ReclaimIdleRenderer has freed it out from under a still-drawn tool.
        IRenderScene* SceneRenderer = GetWorld()->GetRenderer();

        ImTextureRef ViewportTexture = ImGuiX::ToImTextureRef(RHI::kInvalidHeapSlot);
        if (SceneRenderer != nullptr)
        {
            // ImGui works in physical pixels here, so the content region is already the right unit.
            ImVec2 ViewportMin;
            ImVec2 ViewportAvail;
            GetViewportImageRect(ViewportMin, ViewportAvail);
            uint32 RecordingWidth = 0;
            uint32 RecordingHeight = 0;
            const bool bRecording = MovieCapture::GetRecordingSize(SceneRenderer, RecordingWidth, RecordingHeight);
            const FUIntVector2 Wanted = bRecording ? FUIntVector2(RecordingWidth, RecordingHeight) : FUIntVector2((uint32)ViewportAvail.x, (uint32)ViewportAvail.y);

            // Each new size is a full set of images, so a drag keeps the old ones stretched and asks once the button comes up.
            if (bRecording || ViewportPanel.RenderSize == FUIntVector2(0u) || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                ViewportPanel.RenderSize = Wanted;
            }
            SceneRenderer->SetPrimaryViewSize(ViewportPanel.RenderSize);

            ViewportTexture = ImGuiX::ToImTextureRef(SceneRenderer->GetDisplayResourceID());
        }

        ViewportPanel.bFocused = ImGui::IsWindowFocused();
        ViewportPanel.bHovered = ImGui::IsWindowHovered();
        UpdateViewportInput(UpdateContext);
        DrawViewport(UpdateContext, ViewportTexture);
    }

    void FEditorTool::DrawViewportPanel(const FUpdateContext& UpdateContext)
    {
        ViewportPanel.bPaneHovered = false;
        ViewportPanel.bPaneLooking = false;

        SViewportLayoutSettings* Layout = GetViewportLayout();
        const int32 NumPanes = Layout != nullptr ? Math::Min(Layout->Panes.Num(), SViewportLayoutSettings::MaxPanes) : 0;
        if (NumPanes == 0)
        {
            DrawMainView(UpdateContext);
            return;
        }

        // The panes are child windows, which carry no dock node of their own to hide the tab bar on.
        if (ImGuiDockNode* DockNode = ImGui::GetWindowDockNode())
        {
            DockNode->LocalFlags = ImGuiDockNodeFlags_NoDockingOverMe | ImGuiDockNodeFlags_NoTabBar;
        }

        constexpr ImGuiWindowFlags PaneFlags = ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoNavInputs;

        const ImVec2 Origin = ImGui::GetCursorScreenPos();
        const ImVec2 Avail  = ImGui::GetContentRegionAvail();
        const bool   bRight = Layout->Dock == EViewportPaneDock::Right;
        const float  Gap    = std::round(4.0f * ImGuiX::GetUIScale());
        const float  Span   = Math::Max((bRight ? Avail.x : Avail.y) - Gap, 64.0f);
        const float  Main   = std::floor(Math::Clamp(Layout->MainShare, 0.2f, 0.85f) * Span);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

        ImGui::SetCursorScreenPos(Origin);
        if (ImGui::BeginChild("##MainView", bRight ? ImVec2(Main, Avail.y) : ImVec2(Avail.x, Main), ImGuiChildFlags_None, PaneFlags))
        {
            DrawMainView(UpdateContext);
        }
        ImGui::EndChild();

        const ImVec2 SplitMin = bRight ? ImVec2(Origin.x + Main, Origin.y) : ImVec2(Origin.x, Origin.y + Main);
        const ImVec2 SplitSize = bRight ? ImVec2(Gap, Avail.y) : ImVec2(Avail.x, Gap);
        ImGui::SetCursorScreenPos(SplitMin);
        ImGui::InvisibleButton("##ViewSplit", SplitSize);
        const bool bSplitHot = ImGui::IsItemHovered() || ImGui::IsItemActive();
        if (bSplitHot)
        {
            ImGui::SetMouseCursor(bRight ? ImGuiMouseCursor_ResizeEW : ImGuiMouseCursor_ResizeNS);
        }
        if (ImGui::IsItemActive())
        {
            const float Along = bRight ? ImGui::GetMousePos().x - Origin.x : ImGui::GetMousePos().y - Origin.y;
            Layout->MainShare = Math::Clamp(Along / Span, 0.2f, 0.85f);
        }
        if (ImGui::IsItemDeactivated())
        {
            OnViewportLayoutEdited();
        }
        ImGui::GetWindowDrawList()->AddRectFilled(SplitMin, ImVec2(SplitMin.x + SplitSize.x, SplitMin.y + SplitSize.y),
            EditorColors::U32(bSplitHot ? EditorColors::Accent() : EditorColors::PanelBg()));

        const ImVec2 PanesMin = bRight ? ImVec2(SplitMin.x + Gap, Origin.y) : ImVec2(Origin.x, SplitMin.y + Gap);
        const ImVec2 PanesSize = bRight ? ImVec2(Avail.x - Main - Gap, Avail.y) : ImVec2(Avail.x, Avail.y - Main - Gap);
        const float  Each = std::floor(((bRight ? PanesSize.y : PanesSize.x) - Gap * (float)(NumPanes - 1)) / (float)NumPanes);

        for (int32 Index = 0; Index < NumPanes; ++Index)
        {
            const float Offset = (Each + Gap) * Index;
            ImGui::SetCursorScreenPos(bRight ? ImVec2(PanesMin.x, PanesMin.y + Offset) : ImVec2(PanesMin.x + Offset, PanesMin.y));
            ImGui::PushID(Index);
            if (ImGui::BeginChild("##ViewPane", bRight ? ImVec2(PanesSize.x, Each) : ImVec2(Each, PanesSize.y), ImGuiChildFlags_None, PaneFlags))
            {
                DrawViewportPane(UpdateContext, Index);
            }
            ImGui::EndChild();
            ImGui::PopID();
        }

        ImGui::PopStyleVar();
    }

    void FEditorTool::DrawViewport(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture)
    {
        const ImVec2 ContentRegion = ImGui::GetContentRegionAvail();
        const ImVec2 PanelMin = ImGui::GetCursorScreenPos();
        const ImVec2 PanelMax(PanelMin.x + Math::Max(ContentRegion.x, 64.0f), PanelMin.y + Math::Max(ContentRegion.y, 64.0f));

        ImVec2 WindowPosition;
        ImVec2 ViewportSize;
        GetViewportImageRect(WindowPosition, ViewportSize);
        const ImVec2 WindowBottomRight = { WindowPosition.x + ViewportSize.x, WindowPosition.y + ViewportSize.y };

        // Shows through until a frame composites, since only that makes the viewport target opaque.
        ImGui::GetWindowDrawList()->AddRectFilled(PanelMin, PanelMax, EditorColors::U32(EditorColors::PanelBg()));

        // A target nobody has composited into holds whatever memory it was given, so it is not drawn.
        IRenderScene* Scene = HasWorld() ? GetWorld()->GetRenderer() : nullptr;
        const bool bHasSceneImage = Scene != nullptr && Scene->HasCompositedFrame();

        if (Scene != nullptr)
        {
            // Only the main window can present HDR10, and a torn-off tool window always presents SDR.
            const FRenderManager* Manager = TryRender();
            const bool bMainWindow = ImGui::GetWindowViewport() == ImGui::GetMainViewport();
            Scene->SetDisplayHeadroom(Manager != nullptr && bMainWindow ? Manager->GetHDROutput().GetHeadroomStops() : 0.0f);
        }

        if (bHasSceneImage)
        {
            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            ImGuiX::BeginSceneDisplay(DrawList);
            DrawList->AddImage(
                ViewportTexture,
                WindowPosition,
                WindowBottomRight,
                ImVec2(0, 0), ImVec2(1, 1),
                IM_COL32_WHITE
            );
            ImGuiX::EndSceneDisplay(DrawList);
        }

        else
        {
            const char* Message = Scene == nullptr ? "No renderer for this world" : "Waiting for the first rendered frame";
            const ImVec2 TextSize = ImGui::CalcTextSize(Message);
            const ImVec2 TextPos(WindowPosition.x + (ViewportSize.x - TextSize.x) * 0.5f,
                                 WindowPosition.y + (ViewportSize.y - TextSize.y) * 0.5f);
            ImGui::GetWindowDrawList()->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()), Message);
        }

        const ImGuiStyle& ImStyle = ImGui::GetStyle();

        // Before the overlay, since its picking code reads ShouldSuppressViewportClickInput.
        DrawViewGizmo(WindowPosition, ViewportSize);

        ImVec2 Origin = ImGui::GetCursorStartPos();

        ImGui::Dummy(ImStyle.ItemSpacing);
        ImGui::SetCursorPos(Origin + ImStyle.ItemSpacing);
        DrawViewportOverlayElements(UpdateContext, ViewportTexture, ViewportSize);

        // Drawn after the overlay so labels sit on top, anchored at the viewport image's top-left.
        DrawSkeletonNameLabels(WindowPosition, ViewportSize);

        Origin = ImGui::GetCursorStartPos();

        ImGui::Dummy(ImStyle.ItemSpacing);
        ImGui::SetCursorPos(Origin + ImStyle.ItemSpacing);
        ViewportPanel.ToolbarMin = WindowPosition;
        ViewportPanel.ToolbarMax = WindowPosition;
        DrawViewportToolbar(UpdateContext);

        // After the toolbar, so it can line up with the row the toolbar just measured.
        if (ShowsCameraControls() && !EditorCamera.IsOrbiting())
        {
            SpeedScaleOverlay.Draw(EditorCamera, ViewportPanel);
        }

        // The scene measures its corner text in its own pixels rather than the panel's.
        if (Scene != nullptr && ViewportSize.y > 0.0f)
        {
            const float ToolbarBottom = Math::Max(ViewportPanel.ToolbarMax.y - WindowPosition.y, 0.0f);
            Scene->SetDebugTextTopInset(ToolbarBottom * (float)Scene->GetRenderExtent().y / ViewportSize.y);
        }

        if (World != nullptr && World->IsGameWorld() && FInputViewportRegistry::Get().GetActiveViewport() == InputViewport.get())
        {
            if (FDevConsole* Console = ToolContext->GetPlayConsole())
            {
                Console->Draw(FVector2(WindowPosition.x, WindowPosition.y), FVector2(ViewportSize.x, ViewportSize.y), World.Get());
            }
        }

        // Not while ejected, since the editor owns the camera and a click is a selection.
        if (World != nullptr && World->IsGameWorld() && !HasEditorCameraControl() && ViewportPanel.bHovered
            && ImGui::IsMouseClicked(ImGuiMouseButton_Left)
            && !ImGui::IsAnyItemHovered())
        {
            if (!FInputViewportRegistry::Get().IsGameInputFocused())
            {
                FInputViewportRegistry::Get().TakeGameFocus(InputViewport.get());
            }
        }

        if (ImGuiDockNode* DockNode = ImGui::GetWindowDockNode())
        {
            DockNode->LocalFlags = ImGuiDockNodeFlags_NoDockingOverMe | ImGuiDockNodeFlags_NoTabBar;
        }
    }

    bool FEditorTool::BeginViewportToolbarWindow(float& OutButtonSize)
    {
        const float Scale = ImGuiX::GetUIScale();
        const float Padding = 8.0f * Scale;
        const float ItemSpacing = 6.0f * Scale;
        constexpr float CornerRounding = 8.0f;

        OutButtonSize = 24.0f * Scale;

        const ImVec2 Pos = ImGui::GetWindowPos();
        ImGui::SetNextWindowPos(Pos + ImVec2(Padding, Padding));
        ImGui::SetNextWindowBgAlpha(0.85f);

        constexpr ImGuiWindowFlags WindowFlags =
            ImGuiWindowFlags_NoDecoration |
            ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoSavedSettings |
            ImGuiWindowFlags_NoFocusOnAppearing |
            ImGuiWindowFlags_NoNav |
            ImGuiWindowFlags_AlwaysAutoResize;

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(Padding, Padding));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, CornerRounding);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ItemSpacing, ItemSpacing));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f);

        // ImGui keys windows globally by name, so a shared literal made every tool share one bar.
        const FFixedString WindowName = GetToolWindowName("##ViewportToolbar", Docking.DockspaceID);
        return ImGui::Begin(*WindowName, nullptr, WindowFlags);
    }

    void FEditorTool::EndViewportToolbarWindow()
    {
        ViewportPanel.ToolbarMin = ImGui::GetWindowPos();
        ViewportPanel.ToolbarMax = ImGui::GetWindowPos() + ImGui::GetWindowSize();
        ImGui::End();
        ImGui::PopStyleVar(4);
    }

    void FEditorTool::DrawViewModeButton(float ButtonSize)
    {
        if (ImGuiX::IconButton(LE_ICON_EYE, "##ViewMode", 0xFFFFFFFF, ImVec2(ButtonSize, ButtonSize)))
        {
            ImGui::OpenPopup("ViewModePopup");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("View Mode Options");
        }

        if (ImGui::BeginPopup("ViewModePopup", ImGuiWindowFlags_NoMove))
        {
            DrawViewModePopupContents();
            ImGui::EndPopup();
        }
    }

    void FEditorTool::DrawViewModePopupContents()
    {
        IRenderScene* RenderScene = HasWorld() ? World->GetRenderer() : nullptr;

        ImGui::Text("Visualizations");
        ImGui::Separator();

        if (ImGui::BeginMenu("Components"))
        {
            ImGui::Checkbox("Show All", &Visualizers.bVisible);
            ImGui::BeginDisabled(!Visualizers.bVisible);

            ImGui::Checkbox("Interactive Handles", &Visualizers.bHandles);
            ImGui::SetItemTooltip("Face, radius and cone handles you can drag in the viewport.");

            ImGui::Checkbox("Show All in Hierarchy", &Visualizers.bWholeHierarchy);
            ImGui::SetItemTooltip("Draws every visualizer in the selected entity's tree, from its root down, not only the selection.");
            ImGui::Separator();

            for (CComponentVisualizer* Visualizer : CComponentVisualizer::GetVisualizers())
            {
                CStruct* Struct = Visualizer->GetSupportedComponentType();
                bool bVisible = !Visualizers.HiddenTypes.Contains(Struct);
                if (ImGui::Checkbox(*Struct->MakeDisplayName(), &bVisible))
                {
                    if (bVisible)
                    {
                        Visualizers.HiddenTypes.Remove(Struct);
                    }
                    else
                    {
                        Visualizers.HiddenTypes.Add(Struct);
                    }
                }
            }

            ImGui::EndDisabled();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Physics"))
        {
            // This viewport's world only, so a prefab preview's toggle never shows up in the level or in Play.
            Physics::IPhysicsScene* PhysicsScene = HasWorld() ? World->GetPhysicsScene() : nullptr;
            bool bDrawCollision = PhysicsScene != nullptr && PhysicsScene->IsDebugDrawEnabled();
            ImGui::BeginDisabled(PhysicsScene == nullptr);
            if (ImGui::MenuItem("Toggle Collision", nullptr, &bDrawCollision))
            {
                PhysicsScene->SetDebugDrawEnabled(bDrawCollision);
            }
            ImGui::EndDisabled();
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu("Navigation"))
        {
            if (const bool* bValue = FConsoleRegistry::Get().TryGetAs<bool>("Nav.DrawDebug"))
            {
                bool bProxy = *bValue;
                if (ImGui::MenuItem("Draw NavMesh", "P", &bProxy))
                {
                    FConsoleRegistry::Get().SetAs("Nav.DrawDebug", bProxy);
                }
            }
            ImGui::EndMenu();
        }

        if (FDebugDrawState* DrawState = World->GetEntityRegistry().Ctx().Find<FDebugDrawState>(); DrawState != nullptr && ImGui::BeginMenu("Networking"))
        {
            for (const FDebugDrawNetworkingView& View : kDebugDrawNetworkingViews)
            {
                bool bOn = EnumHasAnyFlags(DrawState->Networking, View.View);
                if (ImGui::MenuItem(View.Label, nullptr, &bOn))
                {
                    DrawState->Networking ^= View.View;
                }
            }
            ImGui::EndMenu();
        }

        if (ImGui::BeginMenu(LE_ICON_BONE " Skeleton"))
        {
            DrawSkeletonDebugMenuItems();
            ImGui::EndMenu();
        }

        // A tool whose world has no renderer keeps the debug-draw menus, which are CVar-backed.
        if (RenderScene == nullptr)
        {
            DrawViewModeExtraItems();
            return;
        }

        if (ImGui::BeginMenu("Rendering"))
        {
            SWorldRenderSettings& Settings = World->GetRenderSettings();

            // The toggles save with the world, so a change dirties its package. The debug views do not.
            bool bSavedSettingChanged = false;

            if (ImGui::BeginMenu("View Mode"))
            {
                struct FViewModeEntry { ERenderSceneDebugFlags Mode; const char* Label; };

                static const FViewModeEntry Shading[] =
                {
                    { ERenderSceneDebugFlags::None,  "Lit"   },
                    { ERenderSceneDebugFlags::Unlit, "Unlit" },
                };
                static const FViewModeEntry Buffers[] =
                {
                    { ERenderSceneDebugFlags::BaseColor,         "Base Color"        },
                    { ERenderSceneDebugFlags::WorldNormal,       "World Normal"      },
                    { ERenderSceneDebugFlags::ShadingNormal,     "Shading Normal"    },
                    { ERenderSceneDebugFlags::Roughness,         "Roughness"         },
                    { ERenderSceneDebugFlags::Metallic,          "Metallic"          },
                    { ERenderSceneDebugFlags::AmbientOcclusion,  "Ambient Occlusion" },
                    { ERenderSceneDebugFlags::Emissive,          "Emissive"          },
                    { ERenderSceneDebugFlags::Specular,          "Specular"          },
                    { ERenderSceneDebugFlags::SelfShadow,        "Self Shadow"       },
                    { ERenderSceneDebugFlags::UV,                "UV"                },
                    { ERenderSceneDebugFlags::Velocity,          "Velocity"          },
                };
                // Clearcoat borrows SelfShadow and Specular, so each view marks pixels with no stored value.
                static const FViewModeEntry ShadingModels[] =
                {
                    { ERenderSceneDebugFlags::ShadingModel,       "Shading Model"       },
                    { ERenderSceneDebugFlags::Clearcoat,          "Clearcoat"           },
                    { ERenderSceneDebugFlags::ClearcoatRoughness, "Clearcoat Roughness" },
                };
                static const FViewModeEntry Geometry[] =
                {
                    { ERenderSceneDebugFlags::Meshlets,         "Meshlets"          },
                    { ERenderSceneDebugFlags::MaterialID,       "Material ID"       },
                    { ERenderSceneDebugFlags::TriangleID,       "Triangle ID"       },
                    // Deferred opaque only, since the wire comes from the VisBuffer triangle terrain never enters.
                    { ERenderSceneDebugFlags::WireframeOverlay, "Wireframe Overlay" },
                    // Green is one triangle per 2x2 quad, red is one live lane in four.
                    { ERenderSceneDebugFlags::QuadEfficiency,   "Quad Efficiency"   },
                };
                static const FViewModeEntry Lighting[] =
                {
                    { ERenderSceneDebugFlags::LightComplexity, "Light Complexity" },
                    { ERenderSceneDebugFlags::ClusterGrid,     "Light Clusters"   },
                    { ERenderSceneDebugFlags::ShadowLevels,    "Shadow Levels"    },
                    { ERenderSceneDebugFlags::SunFarShadow,    "Sun Far Shadow"   },
                    // Redraws every cached page while open, so each caster shows how it rasterizes rather than only the ones that moved.
                    { ERenderSceneDebugFlags::ShadowRaster,    "Shadow Raster"    },
                    { ERenderSceneDebugFlags::GTAO,            "GTAO"             },
                    { ERenderSceneDebugFlags::BentNormal,      "Bent Normal"      },
                    { ERenderSceneDebugFlags::DistanceFieldAO, "Distance Field AO" },
                    { ERenderSceneDebugFlags::WorldDistanceField, "World Distance Field" },
                    { ERenderSceneDebugFlags::ScreenSpaceGI,   "Screen Space GI"  },
                    // The two failure modes look identical in a lit view, hence two separate inspectors.
                    { ERenderSceneDebugFlags::ProbeInfluence,  "Probe Influence"  },
                    { ERenderSceneDebugFlags::ProbeRadiance,   "Probe Radiance"   },
                };
                // Raw OIT target inspectors, for chasing translucency artifacts.
                static const FViewModeEntry Translucency[] =
                {
                    { ERenderSceneDebugFlags::OITAccumColor,   "OIT Accum Color"   },
                    { ERenderSceneDebugFlags::OITTransmittance,"OIT Transmittance" },
                    { ERenderSceneDebugFlags::OITLayerCount,   "OIT Layer Count"   },
                };

                auto DrawGroup = [&](const char* Header, const FViewModeEntry* Entries, size_t Count)
                {
                    ImGui::TextDisabled("%s", Header);
                    ImGui::Separator();
                    for (size_t i = 0; i < Count; ++i)
                    {
                        bool bSelected = Settings.Flags == Entries[i].Mode;
                        if (ImGui::MenuItem(Entries[i].Label, nullptr, bSelected))
                        {
                            Settings.Flags = Entries[i].Mode;
                        }
                    }
                };

                DrawGroup("Shading", Shading, std::size(Shading));
                ImGui::Spacing();
                DrawGroup("Buffers", Buffers, std::size(Buffers));
                ImGui::Spacing();
                DrawGroup("Shading Models", ShadingModels, std::size(ShadingModels));
                ImGui::Spacing();
                DrawGroup("Geometry", Geometry, std::size(Geometry));
                ImGui::Spacing();
                DrawGroup("Lighting", Lighting, std::size(Lighting));
                ImGui::Spacing();
                DrawGroup("Translucency", Translucency, std::size(Translucency));

                ImGui::EndMenu();
            }

            // Each entry says what it costs to disable, so nobody leaves one off and reports a frame-rate bug.
            if (ImGui::BeginMenu("Culling"))
            {
                static const char* const kNames[] =
                {
                    "Frustum Cull",
                    "Cone Cull",
                    "Occlusion Cull (Instances)",
                    "Occlusion Cull (Meshlets, 2-phase)",
                    "CPU Instance Cull",
                    "Level of Detail",
                };
                static const char* const kTooltips[] =
                {
                    "Rejects instances and meshlets outside a view's frustum.\nOff: everything is submitted from every angle.",
                    "Rejects meshlets whose normal cone faces away from the view.\nOff: backfacing clusters are submitted. The only cull besides occlusion that removes PARTS of a mesh.",
                    "Whole instances hidden by last frame's depth pyramid are rejected outright. Single-phase and\nexact enough at this granularity: an object is hidden or it is not.\nOff: no instance-level occlusion culling.",
                    "Per-meshlet Hi-Z, resolved across two VisBuffer phases: the early pass defers what last frame's\npyramid hid, the pyramid is rebuilt from this frame's own depth, and the late pass re-tests exactly\nthose. No frame latency -- disoccluded meshlets still draw the same frame.\nOff: the frame collapses to a single geometry phase and meshlets are frustum-culled only.",
                    "Pre-upload reject of instances outside every contributing view, on the CPU.\nOff: the whole retained set is uploaded each frame.",
                    "Distance-based LOD selection.\nOff: always LOD 0, full detail.",
                };

                bool* const Toggles[] =
                {
                    &Settings.bFrustumCull,
                    &Settings.bConeCull,
                    &Settings.bOcclusionCull,
                    &Settings.bMeshletOcclusionCull,
                    &Settings.bCPUInstanceCull,
                    &Settings.bUseLODs,
                };
                static_assert(std::size(kNames) == std::size(kTooltips) && std::size(kNames) == std::size(Toggles), "Cull toggle names, tooltips and fields must pair up.");

                for (size_t i = 0; i < std::size(kNames); ++i)
                {
                    bSavedSettingChanged |= ImGui::MenuItem(kNames[i], nullptr, Toggles[i]);
                    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    {
                        ImGui::SetTooltip("%s", kTooltips[i]);
                    }
                }

                ImGui::Separator();

                // Whatever is still missing with all of these off was not culled, which beats any single toggle.
                const bool bAllOff = Algo::NoneOf(Toggles, [](const bool* Toggle) { return *Toggle; });
                if (ImGui::MenuItem("Disable All Culling", nullptr, bAllOff))
                {
                    for (bool* Toggle : Toggles)
                    {
                        *Toggle = bAllOff;
                    }
                    bSavedSettingChanged = true;
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("Turns every stage above off (and back on). Expensive -- for isolating "
                                      "missing geometry, not for working in.");
                }

                ImGui::Separator();

                // This pins every stage's inputs rather than turning one off, so you can fly out and look.
                ImGui::MenuItem("Freeze Culling", nullptr, &Settings.bFreezeCulling);
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                {
                    ImGui::SetTooltip("Pins the cull to the camera, frustums and depth pyramid as they are now, "
                                      "then lets you fly out and see what it selected.\n"
                                      "The frozen volume is drawn in orange. Rendering keeps following the real "
                                      "camera; only culling is frozen.");
                }

                ImGui::EndMenu();
            }

            ImGui::Separator();

            ImGui::MenuItem("Wireframe", nullptr, &Settings.bWireframe);

            bSavedSettingChanged |= ImGui::MenuItem("Draw Billboards", nullptr, &Settings.bDrawBillboards);

            if (bSavedSettingChanged && World->GetPackage() != nullptr)
            {
                World->GetPackage()->MarkDirty();
            }

            // Tool-specific view-mode items, such as the world's Entity Debug Info and Game View.
            DrawViewModeExtraItems();

            ImGui::EndMenu();
        }
    }

    void FEditorTool::DrawViewportToolbar(const FUpdateContext& UpdateContext)
    {
        // Asset tools put it on the menu bar next to Help, and scene tools override to keep it in-viewport.
        ImGui::Dummy(ImVec2(0, 0));
    }

    void FEditorTool::DrawGameFocusIndicator(ImVec2 ViewportSize)
    {
        // Input focus is global, so every visible game viewport shows how to hand input back.
        FInputViewportRegistry& Reg = FInputViewportRegistry::Get();
        if (InputViewport == nullptr || World == nullptr || !World->IsGameWorld() || !Reg.IsGameInputFocused())
        {
            return;
        }

        ImDrawList* DL = ImGui::GetWindowDrawList();

        // Back out ItemSpacing to land the outline exactly on the image rect.
        const ImVec2 Spacing = ImGui::GetStyle().ItemSpacing;
        const ImVec2 Cursor  = ImGui::GetCursorScreenPos();
        const ImVec2 Min(Cursor.x - Spacing.x, Cursor.y - Spacing.y);
        const ImVec2 Max(Min.x + ViewportSize.x, Min.y + ViewportSize.y);

        // An accent border marks only the viewport actually receiving input.
        if (InputViewport.get() == Reg.GetActiveViewport())
        {
            const ImU32 Accent = IM_COL32(255, 176, 64, 200);
            // Drawn 1px inside the edge so the full 2px stroke stays within the image.
            DL->AddRect(ImVec2(Min.x + 1.0f, Min.y + 1.0f), ImVec2(Max.x - 1.0f, Max.y - 1.0f),
                Accent, 0.0f, 2.0f, 0);
        }

        // Faint, translucent hint in the top-right (clear of the toolbar at top-left).
        const char*  Hint     = "Shift+F1: Editor focus";
        const ImVec2 TextSize = ImGui::CalcTextSize(Hint);
        const float  Pad = 6.0f, Margin = 8.0f;
        const ImVec2 BgMin(Max.x - TextSize.x - Pad * 2.0f - Margin, Min.y + Margin);
        const ImVec2 BgMax(BgMin.x + TextSize.x + Pad * 2.0f, BgMin.y + TextSize.y + Pad * 1.5f);
        DL->AddRectFilled(BgMin, BgMax, IM_COL32(0, 0, 0, 70), 4.0f);
        DL->AddText(ImVec2(BgMin.x + Pad, BgMin.y + Pad * 0.75f), IM_COL32(235, 235, 235, 120), Hint);
    }

    void FEditorTool::FocusViewportToEntity(ECS::FEntity Entity)
    {
        if (HasEditorCameraControl() && World->IsValidEntity(Entity) && World->HasComponent<STransformComponent>(Entity))
        {
            // Resolved to world space, since a local one would mis-frame any entity parented under another.
            EditorCamera.FocusOn(World->GetEntityTransform(Entity).GetLocation());
        }
    }

    bool FEditorTool::HasEditorCameraControl() const
    {
        return HasWorld() && !World->IsGameWorld();
    }

    bool FEditorTool::CanTransact() const
    {
        return World != nullptr && World->GetWorldType() == EWorldType::Editor;
    }

    bool FEditorTool::ShouldSuppressViewportClickInput() const
    {
        // The view gizmo draws before the overlay, so this is current-frame hover state.
        if (EditorCamera.IsLeftDragging() || ViewGizmo.OwnsMouse())
        {
            return true;
        }

        // Suppressing on the modifier alone covers the press frame, which ImGui has already latched.
        return (ViewportPanel.bFocused || ViewportPanel.bHovered) && ImGui::GetIO().KeyAlt;
    }

    void SyncImGuiInputFlags()
    {
        const FInputViewportRegistry& Reg = FInputViewportRegistry::Get();
        const bool bGameOwnsInput = Reg.IsGameOwningInput();

        // A hidden or captured cursor belongs to the viewport, so ImGui must neither hover under it nor warp it.
        const bool bViewportOwnsCursor = bGameOwnsInput || Reg.GetActiveEffectiveMouseMode() != EMouseMode::Normal;

        ImGuiIO& IO = ImGui::GetIO();
        IO.ConfigFlags &= ~(ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoKeyboard | ImGuiConfigFlags_NoMouseCursorChange);
        if (bViewportOwnsCursor)
        {
            IO.ConfigFlags |= ImGuiConfigFlags_NoMouse | ImGuiConfigFlags_NoMouseCursorChange;
        }
        if (bGameOwnsInput)
        {
            IO.ConfigFlags |= ImGuiConfigFlags_NoKeyboard;
        }
    }

    void FEditorTool::DrawWorldGrid()
    {
        CWorld* GridWorld = World.Get();
        if (GridWorld == nullptr)
        {
            return;
        }

        FEditorGridRequest& Grid = GridWorld->GetEntityRegistry().Ctx().GetOrEmplace<FEditorGridRequest>();
        Grid.bEnabled    = bWorldGridEnabled;
        Grid.bInMainView = HasEditorCameraControl();
        if (!Grid.bEnabled)
        {
            return;
        }

        const CViewportGridSettings* Settings = GetDefault<CViewportGridSettings>();
        Grid.Spacing      = Math::Max(Settings->Spacing, 0.01f);
        Grid.FadeDistance = Math::Max(Settings->Extent, Grid.Spacing);
        Grid.LineWidth    = Settings->LineThickness;
        Grid.AxisWidth    = Settings->AxisThickness;
        Grid.MinorColor   = Settings->MinorLineColor;
        Grid.MajorColor   = Settings->MajorLineColor;

        if (Settings->bShowVerticalAxis && Grid.bInMainView)
        {
            GridWorld->GetEditorDebugInterface()->DrawLine(FVector3(0.0f, 0.0f, 0.0f), FVector3(0.0f, Grid.FadeDistance, 0.0f),
                                                     FVector4(0.0f, 1.0f, 0.0f, 1.0f), Settings->VerticalAxisThickness);
        }
    }

    void FEditorTool::Internal_CreateViewportTool()
    {
        FToolWindow* Tool = CreateToolWindow(ViewportWindowName, nullptr);
        Tool->bViewport = true;
    }

    FEditorTool::FToolWindow* FEditorTool::CreateToolWindow(FName InName, const TFunction<void(bool)>& DrawFunction, const FToolWindowOptions& Options)
    {
        DEBUG_ASSERT(Algo::NoneOf(ToolWindows, [&](const TUniquePtr<FToolWindow>& W) { return W->Name == InName; }));

        return ToolWindows.EmplaceGetRef(MakeUnique<FToolWindow>(FToolWindow{ .Name = InName, .DrawFunction = DrawFunction, .Options = Options })).get();
    }

    void FEditorTool::DrawKeybindsMenu()
    {
        const TVector<FEditorAction>* ModeActions = GetModeActions();
        const bool bDisabled = EditorActions.IsEmpty() && (ModeActions == nullptr || ModeActions->IsEmpty());
        ImGui::BeginDisabled(bDisabled);
        const bool bOpen = ImGui::BeginMenu(LE_ICON_KEYBOARD" Keybinds");

        // BeginMenu already pushed the submenu window, so popping here trips ImGui's error recovery.
        if (!bOpen)
        {
            ImGui::EndDisabled();
            return;
        }

        // Group by category, preserve registration order within each.
        TVector<FString> CategoryOrder;
        THashMap<FString, TVector<const FEditorAction*>> ByCategory;
        const auto Gather = [&](const TVector<FEditorAction>& Actions)
        {
            for (const FEditorAction& A : Actions)
            {
                if (!ByCategory.Contains(A.Category))
                {
                    CategoryOrder.Add(A.Category);
                }
                ByCategory.FindOrAdd(A.Category).Add(&A);
            }
        };
        if (ModeActions != nullptr)
        {
            Gather(*ModeActions);
        }
        Gather(EditorActions);

        if (ImGui::BeginTable("KeybindsTable", 2,
            ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Action",   ImGuiTableColumnFlags_WidthStretch, 0.6f);
            ImGui::TableSetupColumn("Shortcut", ImGuiTableColumnFlags_WidthStretch, 0.4f);

            for (const FString& Category : CategoryOrder)
            {
                ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
                ImGui::TableNextColumn();
                ImGui::TextDisabled("%s", Category.IsEmpty() ? "General" : *Category);
                ImGui::TableNextColumn();

                for (const FEditorAction* A : ByCategory[Category])
                {
                    ImGui::TableNextRow();

                    ImGui::TableNextColumn();
                    ImGui::TextUnformatted(*A->Name);
                    if (!A->Description.IsEmpty() && ImGui::IsItemHovered())
                    {
                        ImGui::SetTooltip("%s", *A->Description);
                    }

                    ImGui::TableNextColumn();
                    const FString Chord = A->DefaultChord.ToDisplayString();
                    ImGui::TextUnformatted(Chord.IsEmpty() ? "-" : *Chord);
                }
            }
            ImGui::EndTable();
        }

        ImGui::EndMenu();
        ImGui::EndDisabled();
    }

    void FEditorTool::DrawHelpTextRow(const char* Label, const char* Text) const
    {
        InfoTable::Row(Label, Text);
    }

    void FEditorTool::BeginTransaction(TVector<ECS::FEntity> Edited)
    {
        if (!CanTransact())
        {
            return;
        }

        TransactionManager.BeginTransaction(FName());
        TransactionManager.Record(MakeUnique<FEcsRegistrySnapshotCommand>(World.Get(), Move(Edited)));
    }

    void FEditorTool::BeginTransformTransaction(const TVector<ECS::FEntity>& Entities)
    {
        if (!CanTransact())
        {
            OnPlayEditBegin(Entities, STransformComponent::StaticStruct());
            return;
        }

        TransactionManager.BeginTransaction(FName());
        TransactionManager.Record(MakeUnique<FEntityTransformCommand>(World.Get(), Entities));
    }

    void FEditorTool::BeginCreationTransaction()
    {
        if (!CanTransact())
        {
            return;
        }

        TransactionManager.BeginTransaction(FName());
        TransactionManager.Record(MakeUnique<FEntityCreationCommand>(World.Get()));
    }

    void FEditorTool::BeginComponentTransaction(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType)
    {
        if (!CanTransact())
        {
            OnPlayEditBegin(Entities, ComponentType);
            return;
        }

        if (!FEntityComponentSnapshotCommand::CanSnapshotComponent(ComponentType))
        {
            BeginTransaction(Entities);
            return;
        }

        TransactionManager.BeginTransaction(FName());
        TransactionManager.Record(MakeUnique<FEntityComponentSnapshotCommand>(World.Get(), Entities, ComponentType));
    }

    void FEditorTool::RecordComponentSnapshot(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType)
    {
        if (!CanTransact() || !TransactionManager.IsRecording())
        {
            return;
        }

        if (!FEntityComponentSnapshotCommand::CanSnapshotComponent(ComponentType))
        {
            return;
        }

        TransactionManager.Record(MakeUnique<FEntityComponentSnapshotCommand>(World.Get(), Entities, ComponentType));
    }

    void FEditorTool::BeginRelationshipTransaction(const TVector<ECS::FEntity>& Seeds, ECS::FEntity NewParent)
    {
        if (!CanTransact())
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        TVector<ECS::FEntity> Affected;
        FEntityRelationshipCommand::CollectAffected(Registry, Seeds, NewParent, Affected);

        TransactionManager.BeginTransaction(FName());

        // Order between these is free, since each only writes and re-tags; the resolve runs after both.
        TransactionManager.Record(MakeUnique<FEntityRelationshipCommand>(World.Get(), Affected));
        TransactionManager.Record(MakeUnique<FEntityTransformCommand>(World.Get(), Affected));

        // Reparenting under a disabled entity propagates the tag, which is a presence change.
        TransactionManager.Record(MakeUnique<FEntityComponentSnapshotCommand>(World.Get(), Affected, SDisabledTag::StaticStruct()));
        TransactionManager.Record(MakeUnique<FEntityComponentSnapshotCommand>(World.Get(), Affected, SSocketAttachmentComponent::StaticStruct()));
    }

    void FEditorTool::BeginDestroyTransaction(const TVector<ECS::FEntity>& Doomed)
    {
        if (!CanTransact())
        {
            return;
        }

        ECS::FRegistry& Registry = World->GetEntityRegistry();

        TVector<ECS::FEntity> Candidates;
        FEntityDestroyCommand::CollectCandidates(Registry, Doomed, Candidates);

        // A surviving parent keeps a child list the dead entities were threaded through.
        TVector<ECS::FEntity> Neighbors;
        FEntityRelationshipCommand::CollectAffected(Registry, Candidates, ECS::NullEntity, Neighbors);

        TransactionManager.BeginTransaction(FName());

        // Deleting an inherited instance node writes its root's ledger, which undo has to roll back with it.
        TVector<ECS::FEntity> InstanceRoots;
        CPrefab::CollectRemovedNodeRoots(Registry, Candidates, InstanceRoots);
        if (!InstanceRoots.IsEmpty())
        {
            TransactionManager.Record(MakeUnique<FEntityComponentSnapshotCommand>(World.Get(), InstanceRoots, SPrefabOverrideComponent::StaticStruct()));
            CPrefab::NoteEntitiesRemoved(Registry, Candidates);
        }

        // Recorded before the destroy so undo runs it after, once the entities are back to link to.
        TransactionManager.Record(MakeUnique<FEntityRelationshipCommand>(World.Get(), Neighbors));
        TransactionManager.Record(MakeUnique<FEntityDestroyCommand>(World.Get(), Candidates));
    }

    void FEditorTool::EndTransaction(FName Name)
    {
        if (!CanTransact())
        {
            OnPlayEditEnd(true);
            return;
        }

        TransactionManager.SetOpenTransactionName(Name);
        TransactionManager.CommitTransaction();

        // An external-entity world's commands mark only the entities they touched, so only an inline world dirties its package here.
        if (World != nullptr && World->GetPackage() && !ExternalEntities::IsEnabled(World->GetEntityRegistry()))
        {
            World->GetPackage()->MarkDirty();
        }
    }

    void FEditorTool::AbortTransaction()
    {
        TransactionManager.AbortTransaction();
        if (!CanTransact())
        {
            OnPlayEditEnd(false);
        }
    }

    void FEditorTool::RunObjectTransacted(FName Label, CObject* Object, const TFunction<void()>& Mutate, const FObjectSnapshotCommand::FSerializer& Serializer)
    {
        if (!Mutate)
        {
            return;
        }

        // Joined to an edit already open rather than starting its own, which would discard that edit's before-image.
        const bool bJoinOpenEdit = TransactionManager.IsRecording();
        if (!bJoinOpenEdit)
        {
            TransactionManager.BeginTransaction(Label);
        }
        TransactionManager.Record(MakeUnique<FObjectSnapshotCommand>(Object, Label, Serializer));
        Mutate();
        if (!bJoinOpenEdit)
        {
            TransactionManager.CommitTransaction();
        }
    }

    bool FEditorTool::CanApplyHistory() const
    {
        // An edit still open holds a before-image an undo underneath it would make stale, so history waits for it to close.
        return AllowsUndoRedo() && !TransactionManager.IsRecording();
    }

    bool FEditorTool::Undo()
    {
        if (!CanApplyHistory() || !TransactionManager.CanUndo())
        {
            return false;
        }

        const FName Name = TransactionManager.PeekUndoName();
        OnPreUndoRedo();
        bRestoringTransaction = true;
        TransactionManager.Undo();
        bRestoringTransaction = false;
        ImGuiX::Notifications::NotifyInfo("Undid {}", Name);
        return true;
    }

    bool FEditorTool::Redo()
    {
        if (!CanApplyHistory() || !TransactionManager.CanRedo())
        {
            return false;
        }

        const FName Name = TransactionManager.PeekRedoName();
        OnPreUndoRedo();
        bRestoringTransaction = true;
        TransactionManager.Redo();
        bRestoringTransaction = false;
        ImGuiX::Notifications::NotifyInfo("Redid {}", Name);
        return true;
    }

    void FEditorTool::ClearTransactionHistory()
    {
        TransactionManager.Clear();
    }

    const SCameraComponent* FEditorTool::FindViewCamera() const
    {
        if (World == nullptr)
        {
            return nullptr;
        }

        // Falls back to the EditorEntity, since asset editors often own the camera there directly.
        const SCameraComponent* Camera = World->GetCamera()->GetActiveCamera();
        if (Camera == nullptr && EditorEntity != ECS::NullEntity && World->IsValidEntity(EditorEntity))
        {
            Camera = World->TryGetComponent<SCameraComponent>(EditorEntity);
        }
        return Camera;
    }

    FTransform FEditorTool::GetCameraSpawnTransform(float DistanceForward) const
    {
        FTransform Result;
        if (World == nullptr)
        {
            return Result;
        }

        const SCameraComponent* Camera = FindViewCamera();
        if (Camera == nullptr)
        {
            return Result;
        }

        const FVector3 Position = Camera->GetPosition() + Camera->GetForwardVector() * DistanceForward;
        Result.SetLocation(Position);
        return Result;
    }

    FTransform FEditorTool::GetDropSpawnTransform(CObject* Placed) const
    {
        // A drop outside the viewport, such as on the outliner, has no surface under it and lands in front of the camera.
        FViewportHit Hit;
        return TraceViewportPlacement(ImGui::GetMousePos(), Hit) ? PlaceOnHit(Hit, Placed) : GetCameraSpawnTransform();
    }

    FTransform FEditorTool::PlaceOnHit(const FViewportHit& Hit, CObject* Placed, const FQuat& Rotation, float Scale) const
    {
        FTransform Placement = GetCameraSpawnTransform();
        FVector3   Location  = Hit.Location;
        if (const CMesh* Mesh = Cast<CMesh>(Placed))
        {
            Location += Hit.Normal * EditorToolInternal::RestingOffset(EditorToolInternal::OrientBounds(Mesh->GetAABB(), Rotation, Scale), Hit.Normal);
        }
        Placement.SetLocation(Location);
        Placement.SetRotation(Rotation);
        Placement.SetScale(FVector3(Scale));
        return Placement;
    }

    void FEditorTool::DrawDropPlacementMarker(const FViewportHit& Hit) const
    {
        if (World == nullptr)
        {
            return;
        }

        const FVector4 Color(0.35f, 0.85f, 1.0f, 1.0f);
        FWorldDebugInterface* Draw = World->GetEditorDebugInterface();
        Draw->DrawCircle(Hit.Location, Hit.Normal, 0.25f, Color, 2.0f, false);
        Draw->DrawArrow(Hit.Location, Hit.Normal, 0.4f, Color, 2.0f, false, 0.0f, 0.08f);
    }

    bool FEditorTool::BuildViewportRay(ImVec2 ScreenPos, FVector3& OutOrigin, FVector3& OutDirection) const
    {
        if (World == nullptr)
        {
            return false;
        }

        const SCameraComponent* Camera = FindViewCamera();
        if (Camera == nullptr)
        {
            return false;
        }

        FVisualizerView View;
        View.SetFromCamera(*Camera, ViewportPanel.Min, ViewportPanel.Size);
        View.ScreenToRay(ScreenPos, OutOrigin, OutDirection);
        return true;
    }

    bool FEditorTool::ScreenToPickerPixel(ImVec2 ScreenPos, uint32& OutX, uint32& OutY) const
    {
        IRenderScene* Renderer = World != nullptr ? World->GetRenderer() : nullptr;
        if (Renderer == nullptr || ViewportPanel.Size.x < 1.0f || ViewportPanel.Size.y < 1.0f)
        {
            return false;
        }

        const float LocalX = ScreenPos.x - ViewportPanel.Min.x;
        const float LocalY = ScreenPos.y - ViewportPanel.Min.y;
        if (LocalX < 0.0f || LocalY < 0.0f || LocalX >= ViewportPanel.Size.x || LocalY >= ViewportPanel.Size.y)
        {
            return false;
        }

        // The same scale the viewport click uses, so a drop reads the window its cursor published.
        const FUIntVector2 Extent = Renderer->GetRenderExtent();
        OutX = (uint32)(LocalX * (float)Extent.x / ViewportPanel.Size.x);
        OutY = (uint32)(LocalY * (float)Extent.y / ViewportPanel.Size.y);
        return true;
    }

    bool FEditorTool::TraceViewportPlacement(ImVec2 ScreenPos, FViewportHit& OutHit, TSpan<const ECS::FEntity> Ignored) const
    {
        OutHit = FViewportHit{};
        ECS::FEntity* OutHitEntity = &OutHit.Entity;
        FVector3      OutLocation(0.0f);
        FVector3      HitNormal(0.0f, 1.0f, 0.0f);
        auto Land = [&](const FVector3& Location)
        {
            OutHit.Location = Location;
            OutHit.Normal   = HitNormal;
            return true;
        };

        uint32 PixelX = 0;
        uint32 PixelY = 0;
        if (World == nullptr || !ScreenToPickerPixel(ScreenPos, PixelX, PixelY))
        {
            return false;
        }

        // The rendered depth is the real surface, skinned meshes included, where the fallbacks below see only bounds.
        IRenderScene* Renderer = World->GetRenderer();
        FVector3 SurfaceLocation;
        if (Renderer->GetSurfaceAtPixel(PixelX, PixelY, Ignored, SurfaceLocation, HitNormal))
        {
            const ECS::FEntity Picked = Renderer->GetEntityAtPixel(PixelX, PixelY);
            *OutHitEntity = World->IsValidEntity(Picked) && !Algo::Contains(Ignored, Picked) ? Picked : ECS::NullEntity;
            return Land(SurfaceLocation);
        }

        // The surface probe may have written a partial normal, so every fallback starts from straight up.
        HitNormal = FVector3(0.0f, 1.0f, 0.0f);

        FVector3 RayOrigin, RayDir;
        if (!BuildViewportRay(ScreenPos, RayOrigin, RayDir))
        {
            return false;
        }

        constexpr float FallbackDistance = 5.0f;
        float BestDistance = FLT_MAX;
        bool  bHit         = false;

        // The case that matters most, since a landscape has no collision for anything else to hit.
        ECS::FRegistry& Registry = World->GetEntityRegistry();
        for (auto&& [Entity, Terrain] : Registry.View<STerrainComponent>().Each())
        {
            FVector3 TerrainOrigin(0.0f);
            if (const STransformComponent* TerrainTransform = Registry.TryGet<ECS::Read<STransformComponent>>(Entity))
            {
                TerrainOrigin = TerrainTransform->GetLocation();
            }

            FVector3 TerrainHit;
            if (FTerrainSculptSystem::Raycast(Terrain, TerrainOrigin, RayOrigin, RayDir, TerrainHit))
            {
                const float Distance = Math::Distance(RayOrigin, TerrainHit);
                if (Distance < BestDistance)
                {
                    BestDistance = Distance;
                    OutLocation  = TerrainHit;
                    bHit         = true;
                }
            }
        }

        // Static and skeletal both, since an animation drop has to hit a character to mean anything.
        auto TraceMeshView = [&](auto View)
        {
            for (auto&& [Entity, Mesh, Global] : View.Each())
            {
                if (Mesh.CachedLocalRadius <= 0.0f || Algo::Contains(Ignored, Entity))
                {
                    continue;
                }

                const FTransform& WorldXform = Global.Transform;
                const FVector3    Scale      = WorldXform.GetScale();
                const FVector3    Center     = WorldXform.TransformPosition(Mesh.CachedLocalCenter);
                const float    Radius = Mesh.CachedLocalRadius * Math::Max(Scale.x, Math::Max(Scale.y, Scale.z));

                // Solves the ray-sphere quadratic for the nearer positive root.
                const FVector3 ToCenter = Center - RayOrigin;
                const float    Along    = Math::Dot(ToCenter, RayDir);
                const float    DistSq   = Math::Dot(ToCenter, ToCenter) - Along * Along;
                const float    RadiusSq = Radius * Radius;
                if (DistSq > RadiusSq)
                {
                    continue;
                }

                const float Back = std::sqrt(RadiusSq - DistSq);
                const float T    = Along - Back;
                if (T <= 0.0f || T >= BestDistance)
                {
                    continue;
                }

                BestDistance = T;
                OutLocation  = RayOrigin + RayDir * T;
                HitNormal    = Math::Normalize(OutLocation - Center);
                bHit         = true;
                *OutHitEntity = Entity;
            }
        };

        TraceMeshView(Registry.View<ECS::Read<SStaticMeshComponent>, ECS::Read<SGlobalTransformComponent>>());
        TraceMeshView(Registry.View<ECS::Read<SSkeletalMeshComponent>, ECS::Read<SGlobalTransformComponent>>());

        if (bHit)
        {
            return Land(OutLocation);
        }

        // Only when the ray descends, or a camera tilted up would place the asset behind the viewer.
        if (RayDir.y < -1e-4f)
        {
            const float T = -RayOrigin.y / RayDir.y;
            if (T > 0.0f && T < 1000.0f)
            {
                return Land(RayOrigin + RayDir * T);
            }
        }

        // Along the CURSOR ray rather than straight ahead, so the asset still lands where they pointed.
        HitNormal = -RayDir;
        return Land(RayOrigin + RayDir * FallbackDistance);
    }

    CObject* FEditorTool::LoadDroppedAsset(FStringView VirtualPath) const
    {
        FAssetDataPtr AssetData = FAssetRegistry::Get().GetAssetByPath(VirtualPath);
        if (AssetData == nullptr)
        {
            LOG_WARN("Asset drop: no registry entry for '{}'", *FString(VirtualPath.GetData(), VirtualPath.Len()));
            return nullptr;
        }

        // A dropped prefab pulls in its whole closure, which the inline path resolves depth-first here.
        CObject* Loaded = LoadObject<CObject>(AssetData->AssetGUID);
        if (Loaded == nullptr)
        {
            LOG_WARN("Asset drop: failed to load '{}'", *FString(VirtualPath.GetData(), VirtualPath.Len()));
        }
        return Loaded;
    }

    ECS::FEntity FEditorTool::HandleContentBrowserAssetDrop(FStringView VirtualPath, ECS::FEntity DropTarget, bool bAttachToTarget, const FTransform* SpawnTransform)
    {
        if (World == nullptr || VirtualPath.IsEmpty())
        {
            return ECS::NullEntity;
        }

        CObject* Loaded = LoadDroppedAsset(VirtualPath);
        if (Loaded == nullptr)
        {
            return ECS::NullEntity;
        }

        const FTransform Placement = SpawnTransform != nullptr ? *SpawnTransform : GetDropSpawnTransform(Loaded);
        return FEditorAssetDropRegistry::Get().Drop(World.Get(), Loaded, Placement, DropTarget, bAttachToTarget);
    }
}
