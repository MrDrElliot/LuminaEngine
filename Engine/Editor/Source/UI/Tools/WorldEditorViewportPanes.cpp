#include "WorldEditorTool.h"

#include "Config/Config.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "Core/Object/Package/Package.h"
#include "Input/InputContext.h"
#include "Input/InputViewport.h"
#include "Settings/EditorSettings.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/World.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Scene/RenderScene/RenderScene.h"
#include "World/Subsystems/CameraSubsystem.h"
#include <cmath>

namespace Lumina
{
    namespace WorldEditorToolInternal
    {
        ECS::FEntity ResolveSelectionRootForViewportPick(ECS::FRegistry& Registry, ECS::FEntity Entity);
    }

    namespace
    {
        constexpr float kPaneFieldOfView   = 60.0f;
        constexpr float kPaneOrthoDistance = 500.0f;
        constexpr double kPaneResizeSettleSeconds = 0.25;

        // A pane's image keeps its size through a resize drag and is stretched over the pane, so a point in the pane maps to its texel by scale.
        ImVec2 PaneToCaptureTexel(const FUIntVector2& CaptureSize, const ImVec2& Local, const ImVec2& Size)
        {
            return ImVec2(Local.x * float(CaptureSize.x) / Math::Max(Size.x, 1.0f), Local.y * float(CaptureSize.y) / Math::Max(Size.y, 1.0f));
        }
        constexpr float kPaneOrthoFar      = 4000.0f;
        constexpr float kPaneClickSlop     = 4.0f;
        constexpr float kPanePitchLimit    = 1.55f;
        constexpr float kPaneMinOrthoWidth = 0.5f;

        const char* PaneKindName(EViewportPaneKind Kind)
        {
            switch (Kind)
            {
            case EViewportPaneKind::Perspective: return "Perspective";
            case EViewportPaneKind::Top:         return "Top";
            case EViewportPaneKind::Front:       return "Front";
            case EViewportPaneKind::Side:        return "Side";
            case EViewportPaneKind::Game:        return "Game Camera";
            }
            return "View";
        }

        bool IsOrthoPane(EViewportPaneKind Kind)
        {
            return Kind == EViewportPaneKind::Top || Kind == EViewportPaneKind::Front || Kind == EViewportPaneKind::Side;
        }

        // The direction an orthographic pane looks along and the world direction that reads as up on screen.
        void OrthoPaneAxes(EViewportPaneKind Kind, FVector3& OutForward, FVector3& OutUp)
        {
            switch (Kind)
            {
            case EViewportPaneKind::Top:   OutForward = FVector3(0.0f, -1.0f, 0.0f); OutUp = FVector3(0.0f, 0.0f, 1.0f); return;
            case EViewportPaneKind::Front: OutForward = FVector3(0.0f, 0.0f, -1.0f); OutUp = FVector3(0.0f, 1.0f, 0.0f); return;
            default:                       OutForward = FVector3(-1.0f, 0.0f, 0.0f); OutUp = FVector3(0.0f, 1.0f, 0.0f); return;
            }
        }

        FVector3 PaneForward(float Yaw, float Pitch)
        {
            return FVector3(std::sin(Yaw) * std::cos(Pitch), std::sin(Pitch), std::cos(Yaw) * std::cos(Pitch));
        }

        // The world bounds of what an entity draws, or false for one with no mesh.
        bool PaneEntityBounds(CWorld& World, ECS::FEntity Entity, SAABB& OutBounds)
        {
            ECS::FRegistry& Registry = World.GetEntityRegistry();
            const FMatrix4 Matrix = World.GetEntityTransform(Entity).GetMatrix();
            if (const SStaticMeshComponent* Mesh = Registry.TryGet<ECS::Read<SStaticMeshComponent>>(Entity); Mesh != nullptr && Mesh->StaticMesh)
            {
                OutBounds = Mesh->GetAABB().ToWorld(Matrix);
                return true;
            }
            if (const SSkeletalMeshComponent* Mesh = Registry.TryGet<ECS::Read<SSkeletalMeshComponent>>(Entity); Mesh != nullptr)
            {
                OutBounds = Mesh->GetAABB().ToWorld(Matrix);
                return true;
            }
            return false;
        }
    }

    SViewportLayoutSettings* FWorldEditorTool::GetViewportLayout()
    {
        CWorldEditorSettings* Settings = GetMutableDefault<CWorldEditorSettings>();
        return IsViewportPlaying() ? &Settings->PlayLayout : &Settings->EditLayout;
    }

    void FWorldEditorTool::OnViewportLayoutEdited()
    {
        Global::GConfig->SaveSettings(CWorldEditorSettings::StaticClass());
    }

    void FWorldEditorTool::SyncViewportPanes(int32 NumPanes)
    {
        while (ViewportPanes.Num() > NumPanes)
        {
            ReleaseViewportPane(ViewportPanes.Last());
            ViewportPanes.RemoveAt(ViewportPanes.Num() - 1);
        }
        while (ViewportPanes.Num() < NumPanes)
        {
            ViewportPanes.Emplace();
            FViewportPaneState& Pane = ViewportPanes.Last();
            Pane.Input = MakeUnique<FInputViewport>();
            FInputViewportRegistry::Get().Register(Pane.Input.get());
        }
    }

    IRenderScene* FWorldEditorTool::GetViewportPaneRenderer(const FViewportPaneState& Pane)
    {
        // The renderer the view came from may be gone with its world, so it is only used while it is still the world's.
        CWorld* CaptureWorld = Pane.CaptureWorld.Get();
        IRenderScene* Renderer = CaptureWorld != nullptr ? CaptureWorld->GetRenderer() : nullptr;
        return Pane.CaptureHandle > 0 && Renderer != nullptr && Renderer == Pane.CaptureRenderer ? Renderer : nullptr;
    }

    void FWorldEditorTool::ReleaseViewportPaneCapture(FViewportPaneState& Pane)
    {
        if (IRenderScene* Renderer = GetViewportPaneRenderer(Pane))
        {
            Renderer->ReleaseCaptureView(Pane.CaptureHandle);
        }
        Pane.CaptureHandle   = -1;
        Pane.CaptureRenderer = nullptr;
        Pane.CaptureSize     = FUIntVector2(0u);
    }

    void FWorldEditorTool::TickViewportPanes()
    {
        const SViewportLayoutSettings* Layout = GetViewportLayout();
        SyncViewportPanes(Math::Min(Layout->Panes.Num(), SViewportLayoutSettings::MaxPanes));

        // A pane the editor stopped drawing, such as one in a hidden tab, stops costing a render.
        const int32 Frame = ImGui::GetFrameCount();
        for (FViewportPaneState& Pane : ViewportPanes)
        {
            if (Pane.DrawnFrame < Frame - 1)
            {
                if (Pane.Gizmo.IsDragging())
                {
                    EndGizmoDrag();
                }
                if (IRenderScene* Renderer = GetViewportPaneRenderer(Pane))
                {
                    Renderer->SetCaptureView(Pane.CaptureHandle, FViewVolume(), false);
                }
            }
        }
    }

    void FWorldEditorTool::ReleaseViewportPane(FViewportPaneState& Pane)
    {
        if (Pane.Gizmo.IsDragging())
        {
            EndGizmoDrag();
        }
        if (Pane.bLooking)
        {
            FEditorCamera::CaptureMouse(Pane.Input.get(), false);
            Pane.bLooking = false;
            ViewportPanel.bPaneLooking = false;
        }

        ReleaseViewportPaneCapture(Pane);

        if (Pane.Input)
        {
            FInputViewportRegistry::Get().Unregister(Pane.Input.get());
            Pane.Input.reset();
        }
    }

    void FWorldEditorTool::PlaceViewportPaneCamera(FViewportPaneState& Pane)
    {
        FTransform Camera;
        if (World != nullptr && World->IsValidEntity(EditorEntity))
        {
            Camera = World->GetEntityTransform(EditorEntity);
        }
        else if (Play.SourceWorld != nullptr && Play.SourceWorld->IsValidEntity(Play.SourceEditorEntity))
        {
            Camera = Play.SourceWorld->GetEntityTransform(Play.SourceEditorEntity);
        }

        const FVector3 Forward = Camera.GetForward();
        Pane.Position = Camera.GetLocation();
        Pane.Yaw      = std::atan2(Forward.x, Forward.z);
        Pane.Pitch    = std::asin(Math::Clamp(Forward.y, -1.0f, 1.0f));
        Pane.Speed    = Math::Max(EditorCamera.Speed, 1.0f);
        Pane.bPlaced  = true;
    }

    bool FWorldEditorTool::BuildViewportPaneView(const FViewportPaneState& Pane, EViewportPaneKind Kind, float Aspect, FViewVolume& OutView) const
    {
        if (Kind == EViewportPaneKind::Game)
        {
            // The game's own camera, or while editing the first camera a game would start on.
            const SCameraComponent* GameCamera = nullptr;
            ECS::FRegistry& Registry = World->GetEntityRegistry();
            if (CCameraSubsystem* Cameras = World->GetCamera(); Cameras != nullptr && Cameras->GetActiveCameraEntity() != EditorEntity)
            {
                GameCamera = Cameras->GetActiveCamera();
            }
            if (GameCamera == nullptr)
            {
                Registry.View<ECS::Read<SCameraComponent>>().ForEach([&](ECS::FEntity Entity, const SCameraComponent& Camera)
                {
                    if (GameCamera == nullptr && Entity != EditorEntity && Camera.bAutoActivate)
                    {
                        GameCamera = &Camera;
                    }
                });
            }
            if (GameCamera == nullptr)
            {
                return false;
            }
            OutView = GameCamera->GetViewVolume();
            OutView.SetAspectRatio(Aspect);
            return true;
        }

        if (IsOrthoPane(Kind))
        {
            FVector3 Forward;
            FVector3 Up;
            OrthoPaneAxes(Kind, Forward, Up);
            OutView = FViewVolume(kPaneFieldOfView, Aspect, 0.1f, kPaneOrthoFar);
            OutView.SetOrthographic(Pane.OrthoWidth, Aspect);
            OutView.SetView(Pane.Position - Forward * kPaneOrthoDistance, Forward, Up);
            return true;
        }

        OutView = FViewVolume(kPaneFieldOfView, Aspect);
        OutView.SetView(Pane.Position, PaneForward(Pane.Yaw, Pane.Pitch), FViewVolume::UpAxis);
        return true;
    }

    void FWorldEditorTool::TickViewportPaneCamera(FViewportPaneState& Pane, EViewportPaneKind Kind, bool bHovered, const ImVec2& Size)
    {
        if (Kind == EViewportPaneKind::Game)
        {
            return;
        }

        const FInputContext& Raw = FInputViewportRegistry::Get().GetRawInput();
        const CViewportCameraSettings& Settings = *GetDefault<CViewportCameraSettings>();
        const ImGuiIO& IO = ImGui::GetIO();
        const bool bOrtho = IsOrthoPane(Kind);

        const ImVec2 Mouse = ImGui::GetMousePos();
        const bool bOverHeader = Mouse.x <= Pane.HeaderMax.x && Mouse.y <= Pane.HeaderMax.y;
        if (bHovered && !bOverHeader && !Pane.bLooking && !Pane.Gizmo.IsDragging() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        {
            ImGui::SetWindowFocus();
            FInputViewportRegistry::Get().UpdateViewportFocus(Pane.Input.get(), true, true);
            FEditorCamera::CaptureMouse(Pane.Input.get(), true);
            Pane.bLooking           = true;
            Pane.LookTravel         = 0.0f;
            Pane.RightPressPosition = Mouse;
        }
        if (Pane.bLooking)
        {
            Pane.LookTravel += Math::Abs(static_cast<float>(Raw.GetMouseDeltaX())) + Math::Abs(static_cast<float>(Raw.GetMouseDeltaY()));
        }
        if (Pane.bLooking && !Raw.IsMouseButtonDown(EMouseKey::ButtonRight))
        {
            FEditorCamera::CaptureMouse(Pane.Input.get(), false);
            Pane.bLooking = false;
            // A right click that never turned the view asks for the entity menu, as it does in the main view.
            Pane.bContextMenuPending = Pane.LookTravel <= kPaneClickSlop;
        }

        Pane.bPanning = bHovered ? ImGui::IsMouseDown(ImGuiMouseButton_Middle) : Pane.bPanning && ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        ViewportPanel.bPaneLooking = ViewportPanel.bPaneLooking || Pane.bLooking;

        const float DeltaX = static_cast<float>(Raw.GetMouseDeltaX());
        const float DeltaY = static_cast<float>(Raw.GetMouseDeltaY());

        if (bOrtho)
        {
            FVector3 Forward;
            FVector3 Up;
            OrthoPaneAxes(Kind, Forward, Up);
            // Matches the perspective pane, whose right is Up cross Forward, so the world follows the drag.
            const FVector3 Right = Math::Normalize(Math::Cross(Up, Forward));
            if (Pane.bLooking || Pane.bPanning)
            {
                const float WorldPerPixel = Pane.OrthoWidth / Math::Max(Size.x, 1.0f);
                Pane.Position -= Right * DeltaX * WorldPerPixel;
                Pane.Position += Up * DeltaY * WorldPerPixel;
            }
            if ((bHovered || Pane.bLooking) && IO.MouseWheel != 0.0f)
            {
                Pane.OrthoWidth = Math::Max(Pane.OrthoWidth * (1.0f - IO.MouseWheel * Settings.ZoomStep), kPaneMinOrthoWidth);
            }
            return;
        }

        const FVector3 Forward = PaneForward(Pane.Yaw, Pane.Pitch);
        const FVector3 Right   = Math::Normalize(Math::Cross(FViewVolume::UpAxis, Forward));
        const FVector3 Up      = Math::Cross(Forward, Right);

        if (Pane.bLooking)
        {
            const float Radians = Math::Radians(Settings.LookSensitivity);
            Pane.Yaw  += DeltaX * Radians;
            Pane.Pitch = Math::Clamp(Pane.Pitch - DeltaY * Radians, -kPanePitchLimit, kPanePitchLimit);

            if (IO.MouseWheel != 0.0f)
            {
                Pane.Speed = Math::Clamp(Pane.Speed * std::pow(1.2f, IO.MouseWheel), 0.1f, 2000.0f);
            }

            const struct { ImGuiKey Key; FVector3 Direction; } FlyKeys[] =
            {
                { ImGuiKey_W, Forward }, { ImGuiKey_S, -Forward },
                { ImGuiKey_D, Right },   { ImGuiKey_A, -Right },
                { ImGuiKey_E, FViewVolume::UpAxis }, { ImGuiKey_Q, -FViewVolume::UpAxis },
            };
            FVector3 Move(0.0f);
            for (const auto& [Key, Direction] : FlyKeys)
            {
                if (ImGui::IsKeyDown(Key))
                {
                    Move += Direction;
                }
            }
            if (Math::Length(Move) > 0.0f)
            {
                const float Boost = IO.KeyShift ? Settings.FastMoveMultiplier : 1.0f;
                Pane.Position += Math::Normalize(Move) * Pane.Speed * Settings.FlySpeedMultiplier * Boost * IO.DeltaTime;
            }
        }
        else if (bHovered && IO.MouseWheel != 0.0f)
        {
            Pane.Position += Forward * IO.MouseWheel * Pane.Speed * 0.25f;
        }

        if (Pane.bPanning)
        {
            const float PanScale = Pane.Speed * Settings.PanSensitivity;
            Pane.Position += Up * DeltaY * PanScale - Right * DeltaX * PanScale;
        }
    }

    ECS::FEntity FWorldEditorTool::PickInViewportPane(const FViewportPaneState& Pane, const ImVec2& Local, const ImVec2& Size) const
    {
        const IRenderScene* Renderer = GetViewportPaneRenderer(Pane);
        if (Renderer == nullptr || Local.x < 0.0f || Local.y < 0.0f)
        {
            return ECS::NullEntity;
        }
        const ImVec2 Texel = PaneToCaptureTexel(Pane.CaptureSize, Local, Size);
        const ECS::FEntity Hit = Renderer->GetEntityAtPixel(static_cast<uint32>(Texel.x), static_cast<uint32>(Texel.y), Pane.CaptureHandle);
        return WorldEditorToolInternal::ResolveSelectionRootForViewportPick(World->GetEntityRegistry(), Hit);
    }

    void FWorldEditorTool::DrawViewportPaneSelection(const FViewVolume& View, const ImVec2& Origin, const ImVec2& Size) const
    {
        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        const ImU32 Color = EditorColors::U32(EditorColors::Accent());
        const FVector2 ViewSize(Size.x, Size.y);

        auto Project = [&](const FVector3& Point, ImVec2& Out)
        {
            FVector2 Screen;
            float Depth = 0.0f;
            if (!View.WorldToScreen(Point, ViewSize, Screen, Depth))
            {
                return false;
            }
            Out = ImVec2(Origin.x + Screen.x, Origin.y + Screen.y);
            return true;
        };

        World->GetEntityRegistry().View<FSelectedInEditorComponent>().ForEach([&](ECS::FEntity Entity)
        {
            SAABB Bounds;
            if (!PaneEntityBounds(*World, Entity, Bounds))
            {
                ImVec2 Center;
                if (Project(World->GetEntityTransform(Entity).GetLocation(), Center))
                {
                    DrawList->AddCircle(Center, 6.0f, Color, 0, 2.0f);
                }
                return;
            }

            ImVec2 Corners[8];
            bool bVisible[8];
            for (int32 Corner = 0; Corner < 8; ++Corner)
            {
                const FVector3 Point((Corner & 1) ? Bounds.Max.x : Bounds.Min.x, (Corner & 2) ? Bounds.Max.y : Bounds.Min.y, (Corner & 4) ? Bounds.Max.z : Bounds.Min.z);
                bVisible[Corner] = Project(Point, Corners[Corner]);
            }
            for (int32 A = 0; A < 8; ++A)
            {
                for (int32 Bit = 1; Bit < 8; Bit <<= 1)
                {
                    const int32 B = A | Bit;
                    if (B != A && bVisible[A] && bVisible[B])
                    {
                        DrawList->AddLine(Corners[A], Corners[B], Color, 1.5f);
                    }
                }
            }
        });
    }

    ImVec2 FWorldEditorTool::DrawViewportPaneHeader(int32 Index, SViewportLayoutSettings& Layout, bool bPlaying)
    {
        const float Scale = ImGuiX::GetUIScale();
        const ImVec2 WindowPos = ImGui::GetWindowPos();
        ImGui::SetCursorScreenPos(ImVec2(WindowPos.x + 6.0f * Scale, WindowPos.y + 6.0f * Scale));
        ImGui::BeginGroup();

        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.05f, 0.05f, 0.06f, 0.75f));
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.05f, 0.05f, 0.06f, 0.75f));

        SViewportPaneSettings& Settings = Layout.Panes[Index];
        ImGui::SetNextItemWidth(ImGui::CalcTextSize("Game Camera").x + ImGui::GetFrameHeight() * 2.0f);
        if (ImGui::BeginCombo("##PaneKind", PaneKindName(Settings.Kind)))
        {
            for (EViewportPaneKind Kind : { EViewportPaneKind::Perspective, EViewportPaneKind::Top, EViewportPaneKind::Front, EViewportPaneKind::Side, EViewportPaneKind::Game })
            {
                if (ImGui::Selectable(PaneKindName(Kind), Settings.Kind == Kind))
                {
                    Settings.Kind = Kind;
                    OnViewportLayoutEdited();
                }
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine();
        bool bClose = false;
        if (ImGui::Button(LE_ICON_CLOSE "##ClosePane"))
        {
            bClose = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Close this view");
        }

        if (bPlaying && Settings.Kind != EViewportPaneKind::Game)
        {
            const bool bKeep = GetDefault<CWorldEditorSettings>()->bKeepPlayEdits;
            ImGui::SameLine();
            ImGui::TextColored(bKeep ? EditorColors::Accent() : EditorColors::TextMuted(), bKeep ? "Edits kept" : "Edits discarded on stop");
        }

        ImGui::PopStyleColor(2);
        ImGui::EndGroup();
        const ImVec2 HeaderMax = ImGui::GetItemRectMax();

        // Removed last, so nothing above reads a pane the list no longer has.
        if (bClose)
        {
            Layout.Panes.RemoveAt(Index);
            OnViewportLayoutEdited();
        }
        return HeaderMax;
    }

    void FWorldEditorTool::DrawViewportPane(const FUpdateContext& UpdateContext, int32 Index)
    {
        SViewportLayoutSettings* Layout = GetViewportLayout();
        if (Layout == nullptr || !Layout->Panes.IsValidIndex(Index) || World == nullptr)
        {
            return;
        }
        SyncViewportPanes(Math::Min(Layout->Panes.Num(), SViewportLayoutSettings::MaxPanes));

        FViewportPaneState& Pane = ViewportPanes[Index];
        Pane.DrawnFrame = ImGui::GetFrameCount();
        const EViewportPaneKind Kind = Layout->Panes[Index].Kind;
        const bool bPlaying = IsViewportPlaying();

        const ImVec2 Origin = ImGui::GetCursorScreenPos();
        const ImVec2 Avail  = ImGui::GetContentRegionAvail();
        const ImVec2 Size(Math::Max(Avail.x, 16.0f), Math::Max(Avail.y, 16.0f));
        const bool bHovered = ImGui::IsWindowHovered();
        ViewportPanel.bPaneHovered = ViewportPanel.bPaneHovered || bHovered;

        if (!Pane.bPlaced)
        {
            PlaceViewportPaneCamera(Pane);
        }

        // The cursor locks to this pane while it flies, so its native window and rect follow it.
        ImGuiViewport* Host = ImGui::GetWindowViewport();
        Pane.Input->SetNativeWindowHandle(Host->PlatformHandle);
        Pane.Input->SetWindowRect(int(Origin.x - Host->Pos.x), int(Origin.y - Host->Pos.y), int(Origin.x - Host->Pos.x + Size.x), int(Origin.y - Host->Pos.y + Size.y));
        FInputViewportRegistry::Get().UpdateViewportFocus(Pane.Input.get(), bHovered, ImGui::IsWindowFocused());

        TickViewportPaneCamera(Pane, Kind, bHovered, Size);

        ImGui::GetWindowDrawList()->AddRectFilled(Origin, ImVec2(Origin.x + Size.x, Origin.y + Size.y), EditorColors::U32(EditorColors::PanelBg()));

        FViewVolume View;
        const bool bHasView = BuildViewportPaneView(Pane, Kind, Size.x / Size.y, View);

        IRenderScene* Renderer = World->GetRenderer();
        const FUIntVector2 CaptureSize(static_cast<uint32>(Size.x), static_cast<uint32>(Size.y));
        if (Renderer != nullptr && bHasView)
        {
            if (CaptureSize != Pane.WantedSize)
            {
                Pane.WantedSize         = CaptureSize;
                Pane.WantedSinceSeconds = ImGui::GetTime();
            }

            // Each new size is a full set of images, so a drag keeps the old ones stretched and reallocates once it settles.
            const bool bSettled = ImGui::GetTime() - Pane.WantedSinceSeconds >= kPaneResizeSettleSeconds && !ImGui::IsMouseDown(ImGuiMouseButton_Left);
            const bool bStale   = Pane.CaptureRenderer != Renderer || Pane.CaptureHandle <= 0 || (Pane.CaptureSize != CaptureSize && bSettled);
            if (bStale)
            {
                ReleaseViewportPaneCapture(Pane);
                Pane.CaptureHandle   = Renderer->RegisterCaptureView(CaptureSize);
                Pane.CaptureRenderer = Renderer;
                Pane.CaptureWorld    = World.Get();
                Pane.CaptureSize     = CaptureSize;
            }
            if (Pane.CaptureHandle > 0 && !Renderer->SetCaptureView(Pane.CaptureHandle, View, true, Kind != EViewportPaneKind::Game))
            {
                Pane.CaptureHandle = -1;
            }

            const int32 ResourceID = Pane.CaptureHandle > 0 ? Renderer->GetCaptureDisplayResourceID(Pane.CaptureHandle) : -1;
            // Drawn rather than submitted as an item, so the header's widgets are the only items a click can land on.
            if (ResourceID >= 0)
            {
                ImGui::GetWindowDrawList()->AddImage(ImGuiX::ToImTextureRef(ResourceID), Origin, ImVec2(Origin.x + Size.x, Origin.y + Size.y));
            }
        }
        else if (!bHasView)
        {
            const char* Message = "No game camera in this world";
            const ImVec2 TextSize = ImGui::CalcTextSize(Message);
            ImGui::GetWindowDrawList()->AddText(ImVec2(Origin.x + (Size.x - TextSize.x) * 0.5f, Origin.y + (Size.y - TextSize.y) * 0.5f),
                EditorColors::U32(EditorColors::TextMuted()), Message);
        }

        // The main view's game view toggle is about that view, and play turns it on, so editor views ignore it.
        const bool bEditable = bHasView && Kind != EViewportPaneKind::Game;
        bool bGizmoOwnsMouse = false;
        if (bEditable)
        {
            DrawViewportPaneSelection(View, Origin, Size);

            const ECS::FEntity Pivot = GetLastSelectedEntity();
            FVisualizerView GizmoView;
            GizmoView.SetFromVolume(View, Origin, Size);
            TickViewGizmo(Pane.Gizmo, GizmoView, !Pane.bLooking && !Pane.bPanning);
            bGizmoOwnsMouse = Pane.Gizmo.OwnsMouse();

            const ImVec2 Mouse = ImGui::GetMousePos();
            const bool bOverHeader = Mouse.x <= Pane.HeaderMax.x && Mouse.y <= Pane.HeaderMax.y;

            // Aims the renderer's picker at this view, after the main view let go of it this frame.
            if (bHovered && !Pane.bLooking && !Pane.bPanning)
            {
                if (IRenderScene* Renderer = GetViewportPaneRenderer(Pane))
                {
                    const ImVec2 Texel = PaneToCaptureTexel(Pane.CaptureSize, ImVec2(Mouse.x - Origin.x, Mouse.y - Origin.y), Size);
                    Renderer->SetPickerCursor(static_cast<uint32>(Texel.x), static_cast<uint32>(Texel.y), true, Pane.CaptureHandle);
                }
            }

            if (bHovered && !bGizmoOwnsMouse && !bOverHeader && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
            {
                ImGui::SetWindowFocus();
                Pane.bClickArmed   = true;
                Pane.PressPosition = Mouse;
            }
            if (Pane.bClickArmed && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            {
                Pane.bClickArmed = false;
                const float Travel = Math::Length(FVector2(Mouse.x - Pane.PressPosition.x, Mouse.y - Pane.PressPosition.y));
                if (Travel <= kPaneClickSlop && !bGizmoOwnsMouse)
                {
                    const ECS::FEntity Picked = PickInViewportPane(Pane, ImVec2(Mouse.x - Origin.x, Mouse.y - Origin.y), Size);
                    if (ImGui::GetIO().KeyCtrl)
                    {
                        if (Picked != ECS::NullEntity)
                        {
                            ToggleSelectedEntity(Picked);
                        }
                    }
                    else
                    {
                        SetSingleSelectedEntity(Picked);
                    }
                    if (Picked != ECS::NullEntity && IsEntitySelected(Picked))
                    {
                        RevealEntityInOutliner(Picked);
                    }
                }
            }

            if (Pane.bContextMenuPending)
            {
                Pane.bContextMenuPending = false;
                const ECS::FEntity Picked = PickInViewportPane(Pane, ImVec2(Pane.RightPressPosition.x - Origin.x, Pane.RightPressPosition.y - Origin.y), Size);
                if (Picked != ECS::NullEntity && !IsEntitySelected(Picked))
                {
                    SetSingleSelectedEntity(Picked);
                    RevealEntityInOutliner(Picked);
                }
                if (World->GetEntityRegistry().IsValid(Picked != ECS::NullEntity ? Picked : GetLastSelectedEntity()))
                {
                    ImGui::OpenPopup("EntityContextMenu");
                }
            }
            DrawEntityContextMenu();

            // Frames the selection in this pane only, leaving the main camera where it is.
            if (bHovered && !Pane.bLooking && ImGui::IsKeyPressed(ImGuiKey_F, false) && !ImGui::GetIO().WantTextInput)
            {
                SAABB Bounds;
                if (World->GetEntityRegistry().IsValid(Pivot) && IsEntitySelected(Pivot))
                {
                    if (!PaneEntityBounds(*World, Pivot, Bounds))
                    {
                        const FVector3 Location = World->GetEntityTransform(Pivot).GetLocation();
                        Bounds = SAABB(Location - FVector3(1.0f), Location + FVector3(1.0f));
                    }
                    const FVector3 Center = (Bounds.Min + Bounds.Max) * 0.5f;
                    const float Radius = Math::Max(Math::Length(Bounds.Max - Bounds.Min) * 0.5f, 0.5f);
                    if (IsOrthoPane(Kind))
                    {
                        Pane.Position   = Center;
                        Pane.OrthoWidth = Radius * 3.0f;
                    }
                    else
                    {
                        const float Distance = Radius / std::tan(Math::Radians(kPaneFieldOfView) * 0.5f) * 1.2f;
                        Pane.Position = Center - PaneForward(Pane.Yaw, Pane.Pitch) * Distance;
                    }
                }
            }
        }

        if (Pane.bLooking)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_None);
        }

        Pane.HeaderMax = DrawViewportPaneHeader(Index, *Layout, bPlaying);
    }

    void FWorldEditorTool::DrawViewportLayoutButton(float ButtonSize)
    {
        const ImVec2 BtnSize(ButtonSize, ButtonSize);
        if (ImGuiX::IconButton(LE_ICON_VIEW_DASHBOARD, "##ViewLayout", 0xFFFFFFFF, BtnSize))
        {
            ImGui::OpenPopup("##ViewLayoutPopup");
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Views beside the viewport");
        }

        if (!ImGui::BeginPopup("##ViewLayoutPopup"))
        {
            return;
        }

        SViewportLayoutSettings* Layout = GetViewportLayout();
        bool bEdited = false;

        ImGui::TextUnformatted(IsViewportPlaying() ? "Views while playing" : "Views while editing");
        ImGui::TextDisabled("Each layout is saved and comes back next time.");
        ImGui::Separator();

        for (int32 Index = 0; Index < Layout->Panes.Num(); ++Index)
        {
            ImGui::PushID(Index);
            SViewportPaneSettings& Pane = Layout->Panes[Index];
            ImGui::SetNextItemWidth(160.0f * ImGuiX::GetUIScale());
            if (ImGui::BeginCombo("##Kind", PaneKindName(Pane.Kind)))
            {
                for (EViewportPaneKind Kind : { EViewportPaneKind::Perspective, EViewportPaneKind::Top, EViewportPaneKind::Front, EViewportPaneKind::Side, EViewportPaneKind::Game })
                {
                    if (ImGui::Selectable(PaneKindName(Kind), Pane.Kind == Kind))
                    {
                        Pane.Kind = Kind;
                        bEdited = true;
                    }
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            const bool bRemove = ImGui::Button(LE_ICON_CLOSE);
            ImGui::PopID();
            if (bRemove)
            {
                Layout->Panes.RemoveAt(Index);
                bEdited = true;
                break;
            }
        }

        ImGui::BeginDisabled(Layout->Panes.Num() >= SViewportLayoutSettings::MaxPanes);
        if (ImGui::Button(LE_ICON_PLUS " Add View"))
        {
            Layout->Panes.Emplace();
            Layout->Panes.Last().Kind = IsViewportPlaying() ? EViewportPaneKind::Perspective : EViewportPaneKind::Top;
            bEdited = true;
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        if (ImGui::RadioButton(LE_ICON_DOCK_RIGHT " Right", Layout->Dock == EViewportPaneDock::Right))
        {
            Layout->Dock = EViewportPaneDock::Right;
            bEdited = true;
        }
        ImGui::SameLine();
        if (ImGui::RadioButton(LE_ICON_DOCK_BOTTOM " Bottom", Layout->Dock == EViewportPaneDock::Bottom))
        {
            Layout->Dock = EViewportPaneDock::Bottom;
            bEdited = true;
        }

        ImGui::Separator();
        CWorldEditorSettings* Settings = GetMutableDefault<CWorldEditorSettings>();
        if (ImGui::Checkbox("Keep edits made while playing", &Settings->bKeepPlayEdits))
        {
            bEdited = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGui::SetTooltip("Moving an entity or changing a component during play also changes it in the level being edited.");
        }

        if (bEdited)
        {
            OnViewportLayoutEdited();
        }
        ImGui::EndPopup();
    }

    void FWorldEditorTool::OnPlayEditBegin(const TVector<ECS::FEntity>& Entities, CStruct* ComponentType)
    {
        // The edits carried back to the level are the ones made to this tool's own play world.
        if (IsInspectingForeignWorld())
        {
            return;
        }

        Play.EditedEntities = Entities;
        Play.EditedType     = ComponentType;
    }

    void FWorldEditorTool::OnPlayEditEnd(bool bKeep)
    {
        CStruct* Type = Play.EditedType;
        TVector<ECS::FEntity> Entities = Move(Play.EditedEntities);
        Play.EditedType = nullptr;

        CWorld* Source = Play.SourceWorld.Get();
        if (!bKeep || Type == nullptr || Entities.IsEmpty() || Source == nullptr || World == nullptr || World.Get() == Source
            || !GetDefault<CWorldEditorSettings>()->bKeepPlayEdits)
        {
            return;
        }

        const FComponentOps* Ops = Type->GetComponentOps();
        if (Ops == nullptr)
        {
            return;
        }

        // A level entity keeps its id in the play copy, while something spawned in play may reuse an editor-only id.
        ECS::FRegistry& PlayRegistry   = World->GetEntityRegistry();
        ECS::FRegistry& SourceRegistry = Source->GetEntityRegistry();
        TVector<ECS::FEntity> Copied;
        TVector<uint8> Bytes;
        for (ECS::FEntity Entity : Entities)
        {
            if (!PlayRegistry.IsValid(Entity) || !SourceRegistry.IsValid(Entity)
                || PlayRegistry.HasAll<FTransientEntityTag>(Entity)
                || SourceRegistry.HasAll<FEditorComponent>(Entity) || SourceRegistry.HasAll<FTransientEntityTag>(Entity))
            {
                continue;
            }

            void* From = Ops->Has(PlayRegistry, Entity) != 0 ? Ops->Get(PlayRegistry, Entity) : nullptr;
            if (From == nullptr)
            {
                continue;
            }

            Bytes.Reset();
            {
                FMemoryWriter Writer(Bytes);
                FObjectProxyArchiver Ar(Writer, false);
                Type->SerializeProperties(Ar, From);
            }

            void* To = Ops->Emplace(SourceRegistry, Entity);
            if (To == nullptr)
            {
                continue;
            }
            FMemoryReader Reader(Bytes);
            FObjectProxyArchiver Ar(Reader, true);
            Type->SerializeProperties(Ar, To);
            Ops->Patch(SourceRegistry, Entity);
            Copied.Add(Entity);
        }

        if (Copied.IsEmpty())
        {
            return;
        }
        if (ExternalEntities::IsEnabled(SourceRegistry))
        {
            ExternalEntities::MarkChanged(Source, TSpan<const ECS::FEntity>(Copied.GetData(), Copied.Num()));
        }
        else if (CPackage* Package = Source->GetPackage())
        {
            Package->MarkDirty();
        }
    }
}
