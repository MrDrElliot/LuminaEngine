#include "ModelingEditMode.h"

#include <cmath>

#include "Modeling/ModelPrimitives.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr float kClickPixels  = 4.0f;
        constexpr float kHandlePixels = 9.0f;
        constexpr float kMinimumSize  = 0.01f;
        constexpr int32 kMaxToolSegments = 32;

        FVector3 TransformPoint(const FMatrix4& M, const FVector3& P)
        {
            const FVector4 R = M * FVector4(P, 1.0f);
            return FVector3(R.x, R.y, R.z);
        }

        FVector3 TransformVector(const FMatrix4& M, const FVector3& V)
        {
            const FVector4 R = M * FVector4(V, 0.0f);
            return FVector3(R.x, R.y, R.z);
        }

        float ScreenDistance(ImVec2 A, ImVec2 B)
        {
            return std::sqrt((A.x - B.x) * (A.x - B.x) + (A.y - B.y) * (A.y - B.y));
        }

        // Parameter along the line Anchor + Axis * t closest to the ray, or false when they run parallel.
        bool ClosestAlongAxis(const FVector3& RayOrigin, const FVector3& RayDir, const FVector3& Anchor, const FVector3& Axis, float& OutT)
        {
            const FVector3 W = Anchor - RayOrigin;
            const float B = Math::Dot(Axis, RayDir);
            const float Denominator = 1.0f - B * B;
            if (Denominator < 1e-5f)
            {
                return false;
            }
            const float D = Math::Dot(Axis, W);
            const float E = Math::Dot(RayDir, W);
            OutT = (B * E - D) / Denominator;
            return true;
        }

        template<typename T>
        void Toggle(TVector<T>& Items, const T& Item, bool bAdd, bool bRemove)
        {
            const int32 Index = Items.IndexOfByKey(Item);
            if (bRemove)
            {
                if (Index != Constants::kIndexNone)
                {
                    Items.RemoveAt(Index);
                }
                return;
            }
            if (!bAdd)
            {
                Items.Reset();
            }
            if (Index == Constants::kIndexNone || !bAdd)
            {
                Items.AddUnique(Item);
            }
        }
    }

    void FModelingEditMode::ClickSelect(const FModelingPickMesh& Pick, const FVisualizerView& View, ImVec2 Mouse, bool bDouble)
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid())
        {
            return;
        }
        const SPolyMesh& Mesh = Target.Model->Mesh;
        const ImGuiIO& IO = ImGui::GetIO();
        const bool bAdd = IO.KeyShift;
        const bool bRemove = IO.KeyCtrl && !bDouble;
        const FModelingHit Hit = Pick.Pick(View, Mouse, ElementKind(), bXRay);

        if (!Hit.bValid)
        {
            if (!bAdd && !bRemove)
            {
                Selection.Reset();
            }
            return;
        }

        if (bDouble)
        {
            FPolySelection Picked;
            if (ElementMode == EModelingElement::Edge)
            {
                const uint32 A = SPolyMesh::EdgeLow(Hit.Edge);
                const uint32 B = SPolyMesh::EdgeHigh(Hit.Edge);

                // Ctrl turns the loop into a ring, since a double click never means remove.
                Picked = IO.KeyCtrl ? PolyOps::SelectEdgeRing(Mesh, A, B) : PolyOps::SelectEdgeLoop(Mesh, A, B);
            }
            else
            {
                FPolySelection Seed;
                if (ElementMode == EModelingElement::Vertex)
                {
                    Seed.Vertices.Add(Hit.Vertex);
                }
                else
                {
                    Seed.Faces.Add(Hit.Face);
                }
                Picked = PolyOps::SelectConnected(Mesh, Seed, ElementKind());
            }

            if (bAdd)
            {
                Selection.Vertices.Append(Picked.Vertices);
                Selection.Edges.Append(Picked.Edges);
                Selection.Faces.Append(Picked.Faces);
                Selection.Normalize();
            }
            else
            {
                Selection = Move(Picked);
            }
            return;
        }

        switch (ElementMode)
        {
            case EModelingElement::Vertex: Toggle(Selection.Vertices, Hit.Vertex, bAdd, bRemove); break;
            case EModelingElement::Edge:   Toggle(Selection.Edges, Hit.Edge, bAdd, bRemove); break;
            case EModelingElement::Face:   Toggle(Selection.Faces, Hit.Face, bAdd, bRemove); break;
            default: break;
        }
        Selection.Normalize();
    }

    void FModelingEditMode::TickElementInput(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered)
    {
        if (ImGuiX::ConsumeKeyPress(ImGuiKey_Escape))
        {
            if (Selection.Count(ElementKind()) > 0)
            {
                Selection.Reset();
            }
            else
            {
                SetElementMode(EModelingElement::Object);
                return;
            }
        }

        if (TickElementGizmo(View, Target))
        {
            bMarquee = false;
            return;
        }

        const FModelingPickMesh Pick(Target.Model->Mesh, Target.LocalToWorld);
        const ImVec2 Mouse = ImGui::GetMousePos();
        const ImGuiIO& IO = ImGui::GetIO();

        if (bViewportHovered && !bMarquee)
        {
            Hover = Pick.Pick(View, Mouse, ElementKind(), bXRay);
        }

        // Alt and left drag orbits the camera, so a click carrying it is never a selection.
        if (bViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !IO.KeyAlt)
        {
            if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                ClickSelect(Pick, View, Mouse, true);
                bIgnoreRelease = true;
                bMarquee = false;
            }
            else
            {
                bMarquee = true;
                MarqueeStart = Mouse;
            }
        }

        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            if (bMarquee && !bIgnoreRelease)
            {
                if (ScreenDistance(Mouse, MarqueeStart) < kClickPixels)
                {
                    ClickSelect(Pick, View, MarqueeStart, false);
                }
                else
                {
                    const ImVec2 Min(Math::Min(Mouse.x, MarqueeStart.x), Math::Min(Mouse.y, MarqueeStart.y));
                    const ImVec2 Max(Math::Max(Mouse.x, MarqueeStart.x), Math::Max(Mouse.y, MarqueeStart.y));
                    FPolySelection Boxed;
                    Pick.Marquee(View, Min, Max, ElementKind(), bXRay, Boxed);

                    if (IO.KeyCtrl)
                    {
                        Selection.Vertices.RemoveAll([&](uint32 V) { return Boxed.Vertices.Contains(V); });
                        Selection.Edges.RemoveAll([&](uint64 E) { return Boxed.Edges.Contains(E); });
                        Selection.Faces.RemoveAll([&](int32 F) { return Boxed.Faces.Contains(F); });
                    }
                    else if (IO.KeyShift)
                    {
                        Selection.Vertices.Append(Boxed.Vertices);
                        Selection.Edges.Append(Boxed.Edges);
                        Selection.Faces.Append(Boxed.Faces);
                        Selection.Normalize();
                    }
                    else
                    {
                        Selection = Move(Boxed);
                    }
                }
            }
            bMarquee = false;
            bIgnoreRelease = false;
        }
    }

    bool FModelingEditMode::TickElementGizmo(const FVisualizerView& View, const FTarget& Target)
    {
        SPolyMesh& Mesh = Target.Model->Mesh;
        if (!bGizmoActive && !HasElementSelection())
        {
            return false;
        }

        const FModeGizmoSettings Settings = Context != nullptr ? Context->GetModeGizmoSettings() : FModeGizmoSettings();

        if (!bGizmoActive)
        {
            const FVector3 Center = TransformPoint(Target.LocalToWorld, PolyOps::SelectionCenter(Mesh, Selection, ElementKind()));
            GizmoMatrix = Math::Translate(FMatrix4(1.0f), Center);
            if (Settings.Space == ImGuizmo::LOCAL)
            {
                const FTransform Entity = World->GetEntityTransform(Target.Entity);
                GizmoMatrix = GizmoMatrix * Math::ToMatrix4(Entity.GetRotation());
            }
        }

        float Snap[3] = {};
        float* SnapValues = nullptr;
        if (Settings.bSnap)
        {
            const float Step = Settings.Operation == ImGuizmo::ROTATE ? Settings.SnapRotate
                             : Settings.Operation == ImGuizmo::SCALE ? Settings.SnapScale
                             : Settings.SnapTranslate;
            Snap[0] = Snap[1] = Snap[2] = Step;
            SnapValues = Snap;
        }

        const FVector3 NoOffset(0.0f);
        ImGuizmo::SetTranslationOffset(&NoOffset.x);
        ImGuizmo::Enable(true);
        ImGuizmo::PushID("ModelingElementGizmo");
        const FMatrix4 Before = GizmoMatrix;
        ImGuizmo::Manipulate(Math::ValuePtr(View.ViewMatrix), Math::ValuePtr(View.ProjectionMatrix), Settings.Operation, Settings.Space,
                             Math::ValuePtr(GizmoMatrix), nullptr, SnapValues);
        const bool bUsing = ImGuizmo::IsUsing();
        ImGuizmo::PopID();

        if (bUsing && !bGizmoActive)
        {
            bGizmoActive = true;
            GizmoStart = Before;
            BeginMeshEdit(Target);

            // Shift with the move gizmo is the blockout extrude, pulling new geometry out of the selection.
            if (ImGui::GetIO().KeyShift && Settings.Operation == ImGuizmo::TRANSLATE)
            {
                if (ElementMode == EModelingElement::Face)
                {
                    Selection = PolyOps::ExtrudeFaces(Mesh, Selection.Faces, 0.0f);
                }
                else if (ElementMode == EModelingElement::Edge)
                {
                    Selection = PolyOps::ExtrudeEdges(Mesh, Selection.Edges, FVector3(0.0f));
                }
            }
            GizmoVertices = PolyOps::VerticesOf(Mesh, Selection, ElementKind());
            GizmoOriginal = Mesh.Positions;
        }

        if (bGizmoActive && bUsing)
        {
            const FMatrix4 WorldDelta = GizmoMatrix * Math::Inverse(GizmoStart);
            const FMatrix4 LocalDelta = Math::Inverse(Target.LocalToWorld) * WorldDelta * Target.LocalToWorld;
            Mesh.Positions = GizmoOriginal;
            PolyOps::TransformVertices(Mesh, GizmoVertices, LocalDelta, SoftFalloff);
            Rebuild(Target, true);
        }
        else if (bGizmoActive)
        {
            bGizmoActive = false;
            Rebuild(Target, false);
            EndMeshEdit("Move Elements");
            GizmoOriginal.Reset();
            GizmoVertices.Reset();
        }

        return bGizmoActive || ImGuizmo::IsOver();
    }

    bool FModelingEditMode::TickBlockoutHandles(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered)
    {
        SModelComponent& Model = *Target.Model;
        if (!Model.bParametric)
        {
            return false;
        }

        FVector3 LocalMin, LocalMax;
        ModelPrimitives::GetLocalBounds(Model.Primitive, LocalMin, LocalMax);
        const ImVec2 Mouse = ImGui::GetMousePos();

        if (ActiveHandle < 0)
        {
            float Best = kHandlePixels;
            for (int32 Handle = 0; Handle < 6; ++Handle)
            {
                const int32 Axis = Handle / 2;
                FVector3 Local = (LocalMin + LocalMax) * 0.5f;
                Local[Axis] = (Handle % 2 == 0) ? LocalMax[Axis] : LocalMin[Axis];
                ImVec2 Screen;
                if (View.WorldToScreen(TransformPoint(Target.LocalToWorld, Local), Screen) && ScreenDistance(Screen, Mouse) < Best)
                {
                    Best = ScreenDistance(Screen, Mouse);
                    HoveredHandle = Handle;
                }
            }
            if (!bViewportHovered)
            {
                HoveredHandle = -1;
            }

            if (HoveredHandle >= 0 && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyAlt)
            {
                const int32 Axis = HoveredHandle / 2;
                const float Sign = (HoveredHandle % 2 == 0) ? 1.0f : -1.0f;
                FVector3 Local = (LocalMin + LocalMax) * 0.5f;
                Local[Axis] = Sign > 0.0f ? LocalMax[Axis] : LocalMin[Axis];

                FVector3 AxisLocal(0.0f);
                AxisLocal[Axis] = Sign;
                HandleAxis = Math::Normalize(TransformVector(Target.LocalToWorld, AxisLocal));
                HandleAnchor = TransformPoint(Target.LocalToWorld, Local);

                FVector3 RayOrigin, RayDir;
                View.ScreenToRay(Mouse, RayOrigin, RayDir);
                if (ClosestAlongAxis(RayOrigin, RayDir, HandleAnchor, HandleAxis, HandleStartAlong))
                {
                    ActiveHandle = HoveredHandle;
                    HandleStartSize = Model.Primitive.Size;
                    HandleStartLocation = World->GetEntityTransform(Target.Entity).GetLocation();
                    if (Context != nullptr)
                    {
                        Context->BeginModeTransaction();
                    }
                }
            }
            return HoveredHandle >= 0;
        }

        HoveredHandle = ActiveHandle;
        const int32 Axis = ActiveHandle / 2;
        const bool bPositive = (ActiveHandle % 2 == 0);

        FVector3 RayOrigin, RayDir;
        View.ScreenToRay(Mouse, RayOrigin, RayDir);
        float Along = HandleStartAlong;
        if (ClosestAlongAxis(RayOrigin, RayDir, HandleAnchor, HandleAxis, Along))
        {
            FVector3 AxisUnit(0.0f);
            AxisUnit[Axis] = 1.0f;
            const FVector3 AxisWorld = TransformVector(Target.LocalToWorld, AxisUnit);
            const float AxisScale = Math::Max(Math::Length(AxisWorld), 1e-4f);

            SModelPrimitive Start = Model.Primitive;
            Start.Size = HandleStartSize;
            FVector3 StartMin, StartMax;
            ModelPrimitives::GetLocalBounds(Start, StartMin, StartMax);

            const float WorldSize = (HandleStartSize[Axis] + (Along - HandleStartAlong) / AxisScale) * AxisScale;
            Model.Primitive.Size[Axis] = Math::Max(SnapAxis(WorldSize) / AxisScale, kMinimumSize);

            FVector3 NewMin, NewMax;
            ModelPrimitives::GetLocalBounds(Model.Primitive, NewMin, NewMax);

            // The far side stays where it was, so pulling one face reads like pushing a wall.
            const float OldOpposite = bPositive ? StartMin[Axis] : StartMax[Axis];
            const float NewOpposite = bPositive ? NewMin[Axis] : NewMax[Axis];
            World->SetEntityLocation(Target.Entity, HandleStartLocation + AxisWorld * (OldOpposite - NewOpposite));

            if (const FTarget Moved = ResolveTarget(); Moved.IsValid())
            {
                Rebuild(Moved, true);
            }
        }

        if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            ActiveHandle = -1;
            if (const FTarget Moved = ResolveTarget(); Moved.IsValid())
            {
                Rebuild(Moved, false);
            }
            if (Context != nullptr)
            {
                Context->EndModeTransaction("Resize Shape");
            }
        }
        return true;
    }

    void FModelingEditMode::BeginTool(EModelingTool Tool)
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || ActiveTool != EModelingTool::None)
        {
            return;
        }

        ActiveTool = Tool;
        bToolWasParametric = Target.Model->bParametric;
        Target.Model->SyncParametricMesh();
        ToolBackup = Target.Model->Mesh;
        ToolSelection = Selection;
        ToolMouseStart = ImGui::GetMousePos();
        ToolPixelScale = -1.0f;
        ToolAmount = 0.0f;
        ToolEdge = 0;
        bKnifeStarted = false;
        bToolNeedsPreview = true;
        bToolAmountTyped = false;
        switch (Tool)
        {
            case EModelingTool::Bevel:   ToolSegments = BevelSegments; break;
            case EModelingTool::LoopCut: ToolSegments = LoopCuts; break;
            default:                     ToolSegments = 1; break;
        }
        BeginMeshEdit(Target);
    }

    void FModelingEditMode::PreviewTool(const FTarget& Target)
    {
        SPolyMesh& Mesh = Target.Model->Mesh;
        Mesh = ToolBackup;
        Selection = ToolSelection;

        switch (ActiveTool)
        {
            case EModelingTool::Extrude:
                if (ElementMode == EModelingElement::Face)
                {
                    Selection = PolyOps::ExtrudeFaces(Mesh, ToolSelection.Faces, ToolAmount, bToolIndividual);
                }
                else
                {
                    const FVector3 Normal = PolyOps::SelectionNormal(Mesh, ToolSelection, EPolyElement::Edge);
                    Selection = PolyOps::ExtrudeEdges(Mesh, ToolSelection.Edges, Normal * ToolAmount);
                }
                break;
            case EModelingTool::Inset:
                Selection = PolyOps::InsetFaces(Mesh, ToolSelection.Faces, Math::Max(ToolAmount, 0.0f), 0.0f, bToolIndividual);
                break;
            case EModelingTool::Bevel:
                if (ElementMode == EModelingElement::Vertex)
                {
                    Selection = PolyOps::BevelVertices(Mesh, ToolSelection.Vertices, Math::Max(ToolAmount, 0.001f));
                }
                else
                {
                    Selection = PolyOps::BevelEdges(Mesh, ToolSelection.Edges, Math::Max(ToolAmount, 0.001f), ToolSegments, BevelProfile);
                }
                break;
            case EModelingTool::LoopCut:
                if (ToolEdge != 0)
                {
                    Selection = PolyOps::LoopCut(Mesh, SPolyMesh::EdgeLow(ToolEdge), SPolyMesh::EdgeHigh(ToolEdge), ToolSegments);
                    if (ElementMode != EModelingElement::Edge)
                    {
                        Selection = PolyOps::ConvertSelection(Mesh, Selection, EPolyElement::Edge, ElementKind());
                    }
                }
                break;
            default:
                break;
        }
        Selection.Validate(Mesh);
        Rebuild(Target, true);
    }

    void FModelingEditMode::TickTool(const FVisualizerView& View, const FTarget& Target, bool bViewportHovered)
    {
        if (!Target.IsValid())
        {
            ActiveTool = EModelingTool::None;
            return;
        }

        const ImGuiIO& IO = ImGui::GetIO();
        if (ImGuiX::ConsumeKeyPress(ImGuiKey_Escape) || (bViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right)))
        {
            CancelTool();
            return;
        }

        const ImVec2 Mouse = ImGui::GetMousePos();
        const bool bApply = ImGuiX::ConsumeKeyPress(ImGuiKey_Enter) || ImGuiX::ConsumeKeyPress(ImGuiKey_KeypadEnter)
                         || (bViewportHovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !IO.KeyAlt);

        if (bViewportHovered && IO.MouseWheel != 0.0f && (ActiveTool == EModelingTool::Bevel || ActiveTool == EModelingTool::LoopCut))
        {
            ToolSegments = Math::Clamp(ToolSegments + (IO.MouseWheel > 0.0f ? 1 : -1), 1, kMaxToolSegments);
            bToolNeedsPreview = true;
        }

        if (ActiveTool == EModelingTool::Knife)
        {
            if (!bApply)
            {
                return;
            }
            if (!bKnifeStarted)
            {
                bKnifeStarted = true;
                KnifeStart = Mouse;
                return;
            }
            if (ScreenDistance(KnifeStart, Mouse) < kClickPixels)
            {
                return;
            }

            FVector3 OriginA, DirA, OriginB, DirB;
            View.ScreenToRay(KnifeStart, OriginA, DirA);
            View.ScreenToRay(Mouse, OriginB, DirB);
            const FVector3 PointA = OriginA + DirA;
            const FVector3 PointB = OriginB + DirB;
            const FVector3 NormalWorld = Math::Normalize(Math::Cross(PointB - PointA, View.bOrthographic ? View.CameraForward : DirA));

            const FMatrix4 WorldToLocal = Math::Inverse(Target.LocalToWorld);
            const FVector3 PointLocal = TransformPoint(WorldToLocal, PointA);

            // Normals go through the inverse transpose, which keeps the plane true under uneven scale.
            const FVector3 NormalLocal = Math::Normalize(TransformVector(Math::Transpose(Target.LocalToWorld), NormalWorld));

            SPolyMesh& Mesh = Target.Model->Mesh;
            Mesh = ToolBackup;
            TVector<int32> Faces = ElementMode == EModelingElement::Face && !ToolSelection.Faces.IsEmpty()
                                 ? ToolSelection.Faces
                                 : PolyOps::FacesOf(Mesh, PolyOps::SelectAll(Mesh, EPolyElement::Face), EPolyElement::Face);
            Selection = PolyOps::Bisect(Mesh, Faces, PointLocal, NormalLocal);
            Selection = PolyOps::ConvertSelection(Mesh, Selection, EPolyElement::Edge, ElementKind());
            Selection.Validate(Mesh);
            ApplyTool();
            return;
        }

        if (ActiveTool == EModelingTool::LoopCut)
        {
            const FModelingPickMesh Pick(ToolBackup, Target.LocalToWorld);
            const FModelingHit Hit = bViewportHovered ? Pick.Pick(View, Mouse, EPolyElement::Edge, bXRay) : FModelingHit();
            const uint64 Edge = Hit.bValid ? Hit.Edge : 0;
            if (Edge != ToolEdge)
            {
                ToolEdge = Edge;
                bToolNeedsPreview = true;
            }
            if (bToolNeedsPreview)
            {
                bToolNeedsPreview = false;
                PreviewTool(Target);
            }
            if (bApply && ToolEdge != 0)
            {
                ApplyTool();
            }
            return;
        }

        // Pixels map to meters at the selection's depth, so a drag moves about as far as the cursor does.
        if (ToolPixelScale < 0.0f)
        {
            const FVector3 CenterLocal = PolyOps::SelectionCenter(ToolBackup, ToolSelection, ElementKind());
            const FVector3 Center = TransformPoint(Target.LocalToWorld, CenterLocal);
            const float EntityScale = Math::Max(Math::Length(TransformVector(Target.LocalToWorld, FVector3(1.0f, 0.0f, 0.0f))), 1e-4f);
            ToolPixelScale = View.WorldPerPixelAt(Center) / EntityScale;

            ToolScreenAxis = ImVec2(1.0f, -1.0f);
            if (ActiveTool == EModelingTool::Extrude)
            {
                const FVector3 NormalLocal = PolyOps::SelectionNormal(ToolBackup, ToolSelection, ElementKind());
                const FVector3 Tip = TransformPoint(Target.LocalToWorld, CenterLocal + NormalLocal);
                ImVec2 A, B;
                if (View.WorldToScreen(Center, A) && View.WorldToScreen(Tip, B) && ScreenDistance(A, B) > 1.0f)
                {
                    const float Length = ScreenDistance(A, B);
                    ToolScreenAxis = ImVec2((B.x - A.x) / Length, (B.y - A.y) / Length);
                }
            }
        }

        const ImVec2 Delta(Mouse.x - ToolMouseStart.x, Mouse.y - ToolMouseStart.y);
        float Amount = ActiveTool == EModelingTool::Extrude
                     ? (Delta.x * ToolScreenAxis.x + Delta.y * ToolScreenAxis.y) * ToolPixelScale
                     : std::sqrt(Delta.x * Delta.x + Delta.y * Delta.y) * ToolPixelScale;
        if (IO.KeyCtrl && GridSize > 0.0f)
        {
            Amount = std::round(Amount / GridSize) * GridSize;
        }
        if (!bToolAmountTyped && Amount != ToolAmount)
        {
            ToolAmount = Amount;
            bToolNeedsPreview = true;
        }

        if (bToolNeedsPreview)
        {
            bToolNeedsPreview = false;
            PreviewTool(Target);
        }

        if (bApply)
        {
            ApplyTool();
        }
    }

    void FModelingEditMode::ApplyTool()
    {
        const char* Name = "Model Edit";
        switch (ActiveTool)
        {
            case EModelingTool::Extrude: Name = "Extrude"; ExtrudeAmount = ToolAmount; break;
            case EModelingTool::Inset:   Name = "Inset";   InsetAmount = ToolAmount; break;
            case EModelingTool::Bevel:   Name = "Bevel";   BevelWidth = ToolAmount; BevelSegments = ToolSegments; break;
            case EModelingTool::LoopCut: Name = "Loop Cut"; LoopCuts = ToolSegments; break;
            case EModelingTool::Knife:   Name = "Knife"; break;
            default: break;
        }
        ActiveTool = EModelingTool::None;
        ToolBackup.Reset();

        if (const FTarget Target = ResolveTarget(); Target.IsValid())
        {
            Rebuild(Target, false);
        }
        EndMeshEdit(Name);
    }

    void FModelingEditMode::CancelTool()
    {
        if (ActiveTool == EModelingTool::None)
        {
            return;
        }
        ActiveTool = EModelingTool::None;
        Selection = ToolSelection;

        if (const FTarget Target = ResolveTarget(); Target.IsValid())
        {
            Target.Model->Mesh = ToolBackup;
            Target.Model->bParametric = bToolWasParametric;
            Rebuild(Target, false);
        }
        ToolBackup.Reset();
        if (Context != nullptr)
        {
            Context->AbortModeTransaction();
        }
    }
}
