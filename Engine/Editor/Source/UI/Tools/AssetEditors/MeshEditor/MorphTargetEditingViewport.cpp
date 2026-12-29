#include "EditorPCH.h"
#include "MorphTargetEditing.h"

#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Containers/HashTable.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Math/Intersect.h"
#include "Renderer/DebugDrawRenderer.h"
#include "Renderer/MeshData.h"
#include "Renderer/Vertex.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "UI/Tools/Transactions/EditorTransaction.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/World.h"

// What the blend shape tab does in the viewport, which is posing the preview, drawing over it, picking shapes and sculpting.
namespace Lumina
{
    namespace
    {
        constexpr int32 kMaxProbed    = 6;
        constexpr float kSweepSeconds = 2.0f;

        // As a part of the mesh's size.
        constexpr float kArrowSpacing = 0.025f;
        constexpr float kNeedleWidth  = 1.4e-3f;

        // A needle's widest half as a part of its length.
        constexpr float kNeedleShape = 0.06f;
        constexpr float kShortestMove = 1.0e-3f;

        // Fades in over the first tenth, so the map has no hard rim.
        uint32 HeatColor(float Heat) { return PackColor(FVector4(HeatStop(Heat), 0.75f * Math::Saturate(Heat * 10.0f))); }
    }

    void FMorphTargetEditing::Tick(CWorld* World, ECS::FEntity Entity, float DeltaTime)
    {
        const FMeshResource* Resource = GetResource();
        SSkeletalMeshComponent* Component = World->TryGetComponent<SSkeletalMeshComponent>(Entity);
        if (Component == nullptr || Resource == nullptr)
        {
            return;
        }

        AnimatedWeights = Component->AnimatedMorphs;
        const int32 Index = FindSelected();
        if (bSweep && Index != Constants::kIndexNone)
        {
            SweepTime += DeltaTime;
            Preview.Set(Selected, 0.5f - 0.5f * std::cos(SweepTime / kSweepSeconds * Math::TwoPi<float>()));
        }
        if (bSculpt && Index != Constants::kIndexNone)
        {
            // Exactly the shape under the brush, or what it does would not be what is seen.
            Preview.Set(Selected, Resource->Morphs.Targets[Index].Frames[SelectedFrame].Weight);
        }

        Component->MorphWeights = Preview;
        if (bSolo && Index != Constants::kIndexNone)
        {
            Component->ClearMorphWeights();
            for (const FRow& Row : Rows)
            {
                Component->MorphWeights.Entries.EmplaceGetRef().Target = Row.Name;
            }
            Component->SetMorphWeight(Selected, GetWeight(Selected));
        }
        Weights.SetNum(Resource->Morphs.Targets.Num());
        Component->ResolveMorphWeights(Resource->Morphs, Weights);

        const bool bOverlay = Index != Constants::kIndexNone && (bShowHeat || bShowArrows || bShowRest);
        if (IsPanelOpen() && RefreshSurface(*Component, World->GetEntityTransform(Entity).GetMatrix()) && bOverlay)
        {
            DrawOverlays(World);
        }
    }

    bool FMorphTargetEditing::RefreshSurface(const SSkeletalMeshComponent& Component, const FMatrix4& EntityMatrix)
    {
        const FMeshResource* Resource = GetResource();
        if (Resource->Morphs.IsEmpty())
        {
            return false;
        }
        if (!Skin.Build(*Resource))
        {
            return false;
        }

        const FSkinnedSurface& Surface = Skin.GetSurface();
        Offsets.SetNum(static_cast<int32>(Surface.NumVertices()));
        MorphOps::SumOffsets(Resource->Morphs, Weights, Offsets);
        Skin.Pose(Component, EntityMatrix, Offsets);

        const int32 Index = FindSelected();
        if (bHeatStale && Index != Constants::kIndexNone)
        {
            bHeatStale = false;
            const FMorphFrame& Frame = Resource->Morphs.Targets[Index].Frames[SelectedFrame];
            const float Largest = MorphOps::LargestMove(Frame);
            Heat.SetNum(Offsets.Num());
            Algo::Fill(Heat, 0.0f);
            for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
            {
                Heat[Frame.Vertices[i]] = Math::Length(Frame.Unpack(i).Position) / Math::Max(Largest, 1.0e-9f);
            }

            Arrows.Reset();
            THashSet<uint64> Taken;
            const float Spacing = Surface.Size * kArrowSpacing;
            for (int32 i = 0; i < Frame.Vertices.Num(); ++i)
            {
                const FVector3 Cell = Surface.Positions[Frame.Vertices[i]] / Spacing;
                const int32    Key[3] = { Math::RoundToInt(Cell.x), Math::RoundToInt(Cell.y), Math::RoundToInt(Cell.z) };
                if (Heat[Frame.Vertices[i]] * Largest > Surface.Size * kShortestMove && Taken.TryAdd(Hash::GetHash64(Key, sizeof(Key))))
                {
                    Arrows.Add(i);
                }
            }

            HeatTriangles.Reset();
            for (int32 i = 0; i < Surface.Indices.Num(); i += 3)
            {
                if (Heat[Surface.Indices[i]] + Heat[Surface.Indices[i + 1]] + Heat[Surface.Indices[i + 2]] > 0.0f)
                {
                    HeatTriangles.Add(static_cast<uint32>(i));
                }
            }
        }
        return true;
    }

    TOptional<SAABB> FMorphTargetEditing::TakeFrameRequest()
    {
        // What the shape barely moves would widen the view for nothing.
        constexpr float kMatters = 0.1f;

        TOptional<SAABB> Part;
        for (int32 v = 0; bFrameSelected && v < Math::Min(Heat.Num(), Skin.GetPosed().Num()); ++v)
        {
            if (Heat[v] > kMatters)
            {
                Part = Part ? SAABB(Math::Min(Part->Min, Skin.GetPosed()[v]), Math::Max(Part->Max, Skin.GetPosed()[v])) : SAABB(Skin.GetPosed()[v], Skin.GetPosed()[v]);
            }
        }
        bFrameSelected = false;
        return Part;
    }

    void FMorphTargetEditing::DrawOverlays(CWorld* World)
    {
        FDebugDrawRenderer* Draw = World->GetDebugDraw(ESceneOverlay::Editor);
        if (Draw == nullptr || HeatTriangles.IsEmpty())
        {
            return;
        }

        const FVector3 Eye = GetPreviewEye(World);
        if (bShowHeat)
        {
            Skin.DrawTriangles(World, HeatTriangles, [this](uint32 Vertex) { return HeatColor(Heat[Vertex]); });
        }

        if (!bShowArrows && !bShowRest)
        {
            return;
        }

        TVector<FVector3> Without(Offsets.Num(), FVector3(0.0f));
        TVector<FVector3> Rest;
        MorphOps::SumOffsets(GetResource()->Morphs, Weights, Without, FindSelected());
        Skin.GetSurface().Pose(Skin.GetSkinToWorld(), Without, Rest);
        if (bShowRest)
        {
            DrawGhost(World, Rest, Eye);
        }
        if (bShowArrows)
        {
            DrawArrows(World, Rest, Eye);
        }
    }

    float FMorphTargetEditing::FacingEye(uint32 Vertex, const FVector3& At, const FVector3& Eye) const
    {
        const FVector3 Normal = Skin.ToWorldAt(Vertex) * UnpackNormal(Skin.GetSurface().Normals[Vertex]);
        return Math::Dot(Math::Normalize(Normal), Math::Normalize(Eye - At));
    }

    void FMorphTargetEditing::DrawArrows(CWorld* World, const TVector<FVector3>& Rest, const FVector3& Eye) const
    {
        // Needles that taper from rest to the shape in full, so they show the way even while the slider is at zero.
        const FMorphFrame& Frame = GetResource()->Morphs.Targets[FindSelected()].Frames[SelectedFrame];
        FDebugDrawRenderer& Draw = *World->GetDebugDraw(ESceneOverlay::Editor);
        for (const int32 i : Arrows)
        {
            const uint32          Vertex = Frame.Vertices[i];
            FSimpleElementVertex* Out    = FacingEye(Vertex, Rest[Vertex], Eye) > 0.0f ? Draw.AllocTriangles(1, EDebugFillMode::XRay) : nullptr;
            if (Out != nullptr)
            {
                const FVector3 Move   = Skin.ToWorldAt(Vertex) * Frame.Unpack(i).Position;
                const FVector3 Across = Math::Cross(Move, Eye - Rest[Vertex]);
                const float    Width  = Math::Min(Skin.GetSurface().Size * kNeedleWidth, Math::Length(Move) * kNeedleShape);
                const FVector3 Side   = Across * (Width / Math::Max(Math::Length(Across), 1.0e-20f));
                const FVector3 Color  = HeatStop(Heat[Vertex]);
                Out[0] = { Rest[Vertex] - Side, PackColor(FVector4(Color * 0.35f, 0.9f)) };
                Out[1] = { Rest[Vertex] + Side, PackColor(FVector4(Color * 0.35f, 0.9f)) };
                Out[2] = { Rest[Vertex] + Move, PackColor(FVector4(Color, 1.0f)) };
            }
        }
    }

    void FMorphTargetEditing::DrawGhost(CWorld* World, const TVector<FVector3>& Rest, const FVector3& Eye) const
    {
        // Seen edge on it glows and seen head on it all but vanishes, which leaves the old outline over the new shape.
        TVector<FSimpleElementVertex> Corners;
        Corners.SetNum(HeatTriangles.Num() * 3);
        TVector<uint8> Toward;
        Toward.SetNum(HeatTriangles.Num());
        Jobs::ParallelFor(static_cast<uint32>(HeatTriangles.Num()), [&](uint32 i)
        {
            float Most = -1.0f;
            for (uint32 c = 0; c < 3u; ++c)
            {
                const uint32 Vertex = Skin.GetSurface().Indices[HeatTriangles[i] + c];
                const float  Front  = FacingEye(Vertex, Rest[Vertex], Eye);
                const float  Rim    = 1.0f - Math::Saturate(Front);
                Most = Math::Max(Most, Front);
                Corners[i * 3u + c] = { Rest[Vertex], PackColor(FVector4(0.80f, 0.90f, 1.0f, 0.05f + 0.8f * Rim * Rim * Rim)) };
            }
            Toward[i] = Most > 0.0f ? 1u : 0u;
        }, 1024);

        const int32 Visible = static_cast<int32>(Algo::Count(Toward, uint8(1)));
        FSimpleElementVertex* Out = Visible > 0 ? World->GetDebugDraw(ESceneOverlay::Editor)->AllocTriangles(static_cast<uint32>(Visible), EDebugFillMode::XRay) : nullptr;
        for (int32 i = 0; Out != nullptr && i < Toward.Num(); ++i)
        {
            if (Toward[i] != 0u)
            {
                Memory::Memcpy(Out, &Corners[i * 3], 3 * sizeof(FSimpleElementVertex));
                Out += 3;
            }
        }
    }

    void FMorphTargetEditing::TickViewport(CWorld* World, ImVec2 ViewportOrigin, ImVec2 ViewportSize, bool bHovered, bool bSuppressClicks)
    {
        const SCameraComponent* Camera = World->GetCamera()->GetActiveCamera();
        const bool bReady = IsPanelOpen() && Camera != nullptr && Skin.IsPosed();
        if (!bReady || Rows.IsEmpty())
        {
            CloseOpenTransaction();
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(*Camera, ViewportOrigin, ViewportSize);
        if (Active != nullptr)
        {
            TickStroke(View);
            return;
        }

        const bool bCameraMoves = ImGui::IsMouseDown(ImGuiMouseButton_Right) || ImGui::IsMouseDown(ImGuiMouseButton_Middle);
        if (!bHovered || bSuppressClicks || bCameraMoves)
        {
            return;
        }

        FVector3 Origin, Direction;
        FSkinHit Hit;
        View.ScreenToRay(ImGui::GetMousePos(), Origin, Direction);
        const bool bHit     = Skin.Raycast(Origin, Direction, Hit);
        const bool bClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
        if (!bSculpt)
        {
            if (bHit)
            {
                DrawProbe(Hit, bClicked);
            }
            return;
        }

        const float Size = Math::Length(Mesh.Get()->GetAABB().GetSize());
        BrushUI::HandleBrushKeys(Brush.Radius, Size * kMaxBrush, Brush.Strength, Size * kMinBrush);
        if (bHit)
        {
            DrawSkinBrushCursor(View, Hit, Brush.Radius, Brush.Falloff, kBrushes[static_cast<int32>(Brush.Brush)]);
            if (bClicked)
            {
                BeginStroke(Hit, View);
            }
        }
    }

    void FMorphTargetEditing::DrawProbe(const FSkinHit& Hit, bool bPick)
    {
        struct FMover
        {
            int32 Target;
            float Distance;
        };
        const int32  Heaviest = Hit.Weights.x >= Hit.Weights.y && Hit.Weights.x >= Hit.Weights.z ? 0 : (Hit.Weights.y >= Hit.Weights.z ? 1 : 2);
        const uint32 Vertex   = Skin.GetSurface().Indices[Hit.Triangle + static_cast<uint32>(Heaviest)];

        TVector<FMover> Movers;
        const TVector<FMorphTarget>& Targets = GetResource()->Morphs.Targets;
        for (int32 t = 0; t < Targets.Num(); ++t)
        {
            const FMorphFrame& Full  = Targets[t].Frames.Last();
            const uint32*      Found = Algo::LowerBound(Full.Vertices, Vertex);
            if (Found != Full.Vertices.end() && *Found == Vertex)
            {
                Movers.Add({ t, Math::Length(Full.Unpack(static_cast<int32>(Found - Full.Vertices.begin())).Position) });
            }
        }
        if (Movers.IsEmpty())
        {
            return;
        }
        Algo::StableSort(Movers, [](const FMover& A, const FMover& B) { return A.Distance > B.Distance; });

        if (bPick)
        {
            const int32 Current = Algo::IndexOf(Movers, FindSelected(), &FMover::Target);
            Select(Targets[Movers[(Current + 1) % Movers.Num()].Target].Name);
            bScrollToSelected = true;
        }

        ImGui::BeginTooltip();
        ImGui::TextDisabled("Moved here by");
        for (int32 i = 0; i < Math::Min(Movers.Num(), kMaxProbed); ++i)
        {
            const FMorphTarget& Target = Targets[Movers[i].Target];
            const FString Line = FString(Format("{}   {}", Target.Name, FormatLength(Movers[i].Distance)));
            if (Target.Name == Selected)
            {
                ImGui::TextColored(EditorColors::Accent(), "%s", *Line);
            }
            else
            {
                ImGui::TextUnformatted(*Line);
            }
        }
        if (Movers.Num() > kMaxProbed)
        {
            ImGui::TextDisabled("and %d more", Movers.Num() - kMaxProbed);
        }
        ImGui::TextDisabled(Movers.Num() > 1 ? "Click to walk through them" : "Click to select");
        ImGui::EndTooltip();
    }

    void FMorphTargetEditing::BeginStroke(const FSkinHit& Hit, const FVisualizerView& View)
    {
        const FMeshResource* Resource = GetResource();
        const int32 Index = FindSelected();
        if (Index == Constants::kIndexNone)
        {
            return;
        }
        if (NormalSolver == nullptr)
        {
            NormalSolver = MakeUnique<FMorphNormalSolver>(Skin.GetSurface().Positions, Skin.GetSurface().Normals, Skin.GetSurface().Indices);
        }

        const uint32 Corner = Skin.GetSurface().Indices[Hit.Triangle];

        // The brush is sized in the world, and the shape lives in the mesh's own space.
        const FMatrix3 ToWorld = Skin.ToWorldAt(Corner);
        FMorphBrushSettings Local = Brush;
        Local.Radius = Skin.ToMeshLength(Brush.Radius, Corner);

        TVector<FVector3> Rest(Offsets.Num(), FVector3(0.0f));
        MorphOps::SumOffsets(Resource->Morphs, Weights, Rest, Index);
        const FMorphFrame& Frame = Resource->Morphs.Targets[Index].Frames[SelectedFrame];
        BeginTransaction("Sculpt Blend Shape");
        Active = MakeUnique<FActiveStroke>(FMorphStroke(Skin.GetSurface(), Frame, Move(Rest), Local, Skin.ToMesh(Hit, Offsets)), Hit.Position, View.CameraForward, Math::Inverse(ToWorld));
    }

    void FMorphTargetEditing::TickStroke(const FVisualizerView& View)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        {
            Active.reset();
            Transactions->CancelTransaction();
            RebuildRows();
            return;
        }
        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            EndStroke();
            return;
        }

        FVector3 Origin, Direction;
        View.ScreenToRay(ImGui::GetMousePos(), Origin, Direction);
        if (Brush.Brush == EMorphBrush::Grab)
        {
            const float Along = Math::Dot(Direction, Active->PlaneNormal);
            if (Math::Abs(Along) > 1.0e-4f && ImGui::GetIO().MouseDelta != ImVec2(0.0f, 0.0f))
            {
                const FVector3 At = Origin + Direction * (Math::Dot(Active->Start - Origin, Active->PlaneNormal) / Along);
                Active->Stroke.Drag(Active->WorldToMesh * (At - Active->Start));
                ApplyStroke();
            }
            return;
        }

        FSkinHit Hit;
        if (!Skin.Raycast(Origin, Direction, Hit))
        {
            return;
        }
        DrawSkinBrushCursor(View, Hit, Brush.Radius, Brush.Falloff, kBrushes[static_cast<int32>(Brush.Brush)]);
        Active->Stroke.Dab(Skin.ToMesh(Hit, Offsets), Math::Min(ImGui::GetIO().DeltaTime, 0.1f), ImGui::GetIO().KeyCtrl);
        ApplyStroke();
    }

    void FMorphTargetEditing::ApplyStroke()
    {
        TVector<FMorphOffset> Moved = Active->Stroke.GetOffsets();
        NormalSolver->Solve(Moved);
        FMorphTargetSet Set = GetResource()->Morphs;
        Set.Targets[FindSelected()].Frames[SelectedFrame].Pack(Move(Moved));
        Mesh.Get()->SetMorphTargets(Move(Set));
        bHeatStale = true;
    }

    void FMorphTargetEditing::EndStroke()
    {
        Active.reset();
        Mesh.Get()->MarkPackageDirty();
        Transactions->CommitTransaction();
        RebuildRows();
    }
}
