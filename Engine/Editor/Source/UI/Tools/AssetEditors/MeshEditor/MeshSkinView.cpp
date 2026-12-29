#include "EditorPCH.h"
#include "MeshSkinView.h"

#include "Core/Math/Intersect.h"
#include "Renderer/DebugDrawRenderer.h"
#include "Renderer/MeshData.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        // As a part of the mesh's size.
        constexpr float kOverlayLift = 1.0e-3f;
    }

    FVector3 GetPreviewEye(CWorld* World)
    {
        const SCameraComponent* Camera = World->GetCamera()->GetActiveCamera();
        return Camera != nullptr ? Camera->GetPosition() : FVector3(0.0f);
    }

    FVector3 HeatStop(float Heat)
    {
        constexpr FVector3 kStops[] = { { 0.10f, 0.25f, 0.95f }, { 0.05f, 0.75f, 0.85f }, { 0.25f, 0.85f, 0.30f }, { 1.00f, 0.85f, 0.15f }, { 1.00f, 0.22f, 0.12f } };
        constexpr int32    kLast    = IM_ARRAYSIZE(kStops) - 1;
        const float    At    = Math::Saturate(Heat) * kLast;
        const int32    First = Math::Min(static_cast<int32>(At), kLast - 1);
        return Math::Mix(kStops[First], kStops[First + 1], At - First);
    }

    void DrawSkinBrushCursor(const FVisualizerView& View, const FSkinHit& Hit, float Radius, float Falloff, const BrushUI::FTool& Tool)
    {
        const FVector3 Side   = Math::Normalize(Math::Cross(Hit.Normal, Math::Abs(Hit.Normal.y) < 0.9f ? FVector3(0.0f, 1.0f, 0.0f) : FVector3(1.0f, 0.0f, 0.0f)));
        const FVector3 Across = Math::Cross(Side, Hit.Normal);
        ImDrawList*    Draw   = ImGui::GetWindowDrawList();
        const auto Lay = [&](FVector3& P)
        {
            const FVector3 Flat = P - Hit.Position;
            P = Hit.Position + Side * Flat.x + Across * Flat.z;
        };
        BrushUI::DrawRing(Draw, View, Hit.Position, Radius, Tool.Color, 2.0f, Lay);
        BrushUI::DrawRing(Draw, View, Hit.Position, Radius * Math::Max(1.0f - Falloff, 0.02f), BrushUI::ScaleColor(Tool.Color, 1.0f, 0.45f), 1.0f, Lay);
        BrushUI::CursorLabel(Draw, ImGui::GetMousePos(), Tool.Label, Tool.Color);
    }

    bool ToolToggle(const char* Icon, bool& bOn, const char* Tooltip)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, bOn ? EditorColors::WithAlpha(EditorColors::Accent(), 0.55f) : EditorColors::WithAlpha(EditorColors::Button(), 0.0f));
        const bool bClicked = ImGui::Button(Icon, ImVec2(ImGui::GetFrameHeight() * 1.25f, 0.0f));
        ImGui::PopStyleColor();
        ImGui::SetItemTooltip("%s", Tooltip);
        bOn ^= bClicked;
        return bClicked;
    }

    void FMeshSkinView::Reset()
    {
        Surface.reset();
        Posed.Reset();
    }

    bool FMeshSkinView::Build(const FMeshResource& Resource)
    {
        if (Surface == nullptr)
        {
            Surface = MakeUnique<FSkinnedSurface>(Resource);
            Surface->FindMirrorPoints();
        }
        return !Surface->IsEmpty();
    }

    void FMeshSkinView::Pose(const SSkeletalMeshComponent& Component, const FMatrix4& EntityMatrix, TSpan<const FVector3> Offsets)
    {
        SkinToWorld.Reset();
        for (const FMatrix4& Bone : Component.BoneTransforms)
        {
            SkinToWorld.Add(EntityMatrix * Bone);
        }
        Surface->Pose(SkinToWorld, Offsets, Posed);
    }

    bool FMeshSkinView::IsPosed() const
    {
        return Surface != nullptr && !Surface->IsEmpty() && static_cast<uint32>(Posed.Num()) == Surface->NumVertices();
    }

    float FMeshSkinView::ToMeshLength(float Length, uint32 Vertex) const
    {
        return Length / std::cbrt(Math::Abs(Math::Determinant(ToWorldAt(Vertex))));
    }

    bool FMeshSkinView::Raycast(const FVector3& Origin, const FVector3& Direction, FSkinHit& OutHit) const
    {
        float Nearest = FLT_MAX;
        for (int32 i = 0; i < Surface->Indices.Num(); i += 3)
        {
            const FVector3& A = Posed[Surface->Indices[i]];
            const FVector3& B = Posed[Surface->Indices[i + 1]];
            const FVector3& C = Posed[Surface->Indices[i + 2]];
            Math::FTriangleHit Hit;
            if (Math::RayTriangle(Origin, Direction, A, B, C, Hit) && Hit.Distance < Nearest)
            {
                Nearest = Hit.Distance;
                OutHit.Triangle = static_cast<uint32>(i);
                OutHit.Weights  = FVector3(1.0f - Hit.U - Hit.V, Hit.U, Hit.V);
                OutHit.Position = Origin + Direction * Hit.Distance;
                OutHit.Normal   = Math::Cross(B - A, C - A);
            }
        }
        if (Nearest == FLT_MAX)
        {
            return false;
        }
        OutHit.Normal = Math::Normalize(OutHit.Normal) * (Math::Dot(OutHit.Normal, Direction) > 0.0f ? -1.0f : 1.0f);
        return true;
    }

    FVector3 FMeshSkinView::ToMesh(const FSkinHit& Hit, TSpan<const FVector3> Offsets) const
    {
        FVector3 At(0.0f);
        for (int32 c = 0; c < 3; ++c)
        {
            const uint32 Vertex = Surface->Indices[Hit.Triangle + static_cast<uint32>(c)];
            At += (Surface->Positions[Vertex] + (Offsets.IsEmpty() ? FVector3(0.0f) : Offsets[Vertex])) * Hit.Weights[c];
        }
        return At;
    }

    FVector3 FMeshSkinView::Lifted(uint32 Vertex, const FVector3& Eye) const
    {
        const float    Lift  = Surface->Size * kOverlayLift;
        const FVector3 ToEye = Eye - Posed[Vertex];
        return Posed[Vertex] + ToEye * (Lift / Math::Max(Math::Length(ToEye), Lift));
    }

    FSimpleElementVertex* FMeshSkinView::AllocTriangles(CWorld* World, uint32 Count)
    {
        FDebugDrawRenderer* Draw = World->GetDebugDraw(ESceneOverlay::Editor);
        return Draw != nullptr ? Draw->AllocTriangles(Count, EDebugFillMode::Translucent) : nullptr;
    }

    void FMeshSkinView::SetCorner(FSimpleElementVertex& Out, const FVector3& At, uint32 Color)
    {
        Out = { At, Color };
    }
}
