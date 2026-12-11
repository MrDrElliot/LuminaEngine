#include "ModelingEditMode.h"

#include "Modeling/ModelMeshBuild.h"
#include "Modeling/ModelPrimitives.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "World/World.h"
#include "World/WorldDebugInterface.h"

namespace Lumina
{
    namespace
    {
        const FVector4 kPreviewColor  (0.35f, 0.85f, 1.00f, 1.0f);
        const FVector4 kDragColor     (1.00f, 0.80f, 0.25f, 1.0f);
        const FVector4 kSurfaceColor  (0.35f, 0.85f, 1.00f, 0.6f);
        const FVector4 kWireColor     (0.05f, 0.05f, 0.06f, 0.85f);
        const FVector4 kHardEdgeColor (0.30f, 0.80f, 1.00f, 1.0f);
        const FVector4 kSelectedColor (1.00f, 0.62f, 0.15f, 1.0f);
        const FVector4 kFaceFillColor (1.00f, 0.55f, 0.10f, 0.28f);
        const FVector4 kCutterColor   (1.00f, 0.25f, 0.20f, 0.30f);

        constexpr ImU32 kVertexColor    = IM_COL32(20, 20, 24, 255);
        constexpr ImU32 kVertexSelected = IM_COL32(255, 160, 40, 255);
        constexpr ImU32 kHoverColor     = IM_COL32(255, 255, 255, 230);
        constexpr ImU32 kHandleColor    = IM_COL32(80, 175, 255, 240);
        constexpr ImU32 kHandleHover    = IM_COL32(255, 200, 64, 255);

        // Above this many vertices the dots skip their occlusion rays, which cost a scan of every triangle each.
        constexpr int32 kOcclusionTestLimit = 3000;

        // Debug draws last exactly one frame, and the overlay is redrawn every frame.
        constexpr float kOneFrame = -1.0f;

        FVector3 TransformPoint(const FMatrix4& M, const FVector3& P)
        {
            const FVector4 R = M * FVector4(P, 1.0f);
            return FVector3(R.x, R.y, R.z);
        }

        void DrawLabel(ImDrawList* Draw, ImVec2 Position, const char* Text)
        {
            const ImVec2 Size = ImGui::CalcTextSize(Text);
            const ImVec2 Pad(8.0f, 4.0f);
            Draw->AddRectFilled(ImVec2(Position.x - Pad.x, Position.y - Pad.y), ImVec2(Position.x + Size.x + Pad.x, Position.y + Size.y + Pad.y), IM_COL32(15, 15, 18, 210), 4.0f);
            Draw->AddText(Position, IM_COL32(235, 235, 240, 255), Text);
        }
    }

    void FModelingEditMode::DrawPlacementPreview() const
    {
        FVector3 Center;
        float SizeX = 0.0f;
        float SizeZ = 0.0f;
        GetPendingFootprint(Center, SizeX, SizeZ);

        SModelPrimitive Preview = Template.Primitive;
        Preview.Size.x = SizeX;
        Preview.Size.z = SizeZ;

        FVector3 LocalMin, LocalMax;
        ModelPrimitives::GetLocalBounds(Preview, LocalMin, LocalMax);

        FWorldDebugInterface* Debug = World->GetDebugInterface();
        Debug->DrawBox(Center + (LocalMin + LocalMax) * 0.5f, (LocalMax - LocalMin) * 0.5f, FQuat::Identity(), bDragging ? kDragColor : kPreviewColor, 2.0f, false, kOneFrame);

        // A flat marker on the surface, so the footprint still reads when the shape is tall.
        const FVector3 Corners[4] =
        {
            FVector3(Center.x - SizeX * 0.5f, Center.y, Center.z - SizeZ * 0.5f),
            FVector3(Center.x + SizeX * 0.5f, Center.y, Center.z - SizeZ * 0.5f),
            FVector3(Center.x + SizeX * 0.5f, Center.y, Center.z + SizeZ * 0.5f),
            FVector3(Center.x - SizeX * 0.5f, Center.y, Center.z + SizeZ * 0.5f),
        };
        Debug->DrawPolyline(Corners, kSurfaceColor, true, 2.0f, false, kOneFrame);
    }

    void FModelingEditMode::DrawHandles(const FVisualizerView& View, const FTarget& Target) const
    {
        const SModelComponent& Model = *Target.Model;
        if (Model.bSubtractive)
        {
            DrawModelOverlay(View, Target);
        }
        if (!Model.bParametric)
        {
            return;
        }

        FVector3 LocalMin, LocalMax;
        ModelPrimitives::GetLocalBounds(Model.Primitive, LocalMin, LocalMax);

        ImDrawList* Draw = ImGui::GetWindowDrawList();
        for (int32 Handle = 0; Handle < 6; ++Handle)
        {
            const int32 Axis = Handle / 2;
            FVector3 Local = (LocalMin + LocalMax) * 0.5f;
            Local[Axis] = (Handle % 2 == 0) ? LocalMax[Axis] : LocalMin[Axis];

            ImVec2 Screen;
            if (!View.WorldToScreen(TransformPoint(Target.LocalToWorld, Local), Screen))
            {
                continue;
            }
            const bool bHot = (Handle == HoveredHandle || Handle == ActiveHandle);
            const float Radius = bHot ? 8.0f : 6.0f;
            Draw->AddCircleFilled(Screen, Radius + 1.5f, IM_COL32(10, 10, 12, 200));
            Draw->AddCircleFilled(Screen, Radius, bHot ? kHandleHover : kHandleColor);
        }

        if (ActiveHandle >= 0)
        {
            char Text[64];
            const FVector3& Size = Model.Primitive.Size;
            ImFormatString(Text, sizeof(Text), "%.2f x %.2f x %.2f m", Size.x, Size.y, Size.z);
            const ImVec2 Mouse = ImGui::GetMousePos();
            DrawLabel(Draw, ImVec2(Mouse.x + 18.0f, Mouse.y + 14.0f), Text);
        }
    }

    void FModelingEditMode::DrawModelOverlay(const FVisualizerView& View, const FTarget& Target) const
    {
        const SPolyMesh& Mesh = Target.Model->Mesh;
        FWorldDebugInterface* Debug = World->GetDebugInterface();
        const bool bDepthTest = !bXRay;

        TVector<FVector3> Positions;
        Positions.Reserve(Mesh.NumVertices());
        for (const FVector3& P : Mesh.Positions)
        {
            Positions.Add(TransformPoint(Target.LocalToWorld, P));
        }

        if (Target.Model->bSubtractive)
        {
            TVector<uint32> Triangles;
            ModelMeshBuild::TriangulateFaces(Mesh, Triangles);
            TVector<SDebugDrawVertex> Fill;
            Fill.Reserve(Triangles.Num());
            for (uint32 Corner : Triangles)
            {
                Fill.Add({ Positions[Mesh.Corners[Corner]], kCutterColor });
            }
            Debug->DrawSolidTriangles(Fill, EDebugFillMode::Translucent, kOneFrame);
        }

        TVector<FVector3> Plain, Hard, Selected;
        const TVector<uint64> Edges = PolyOps::AllEdges(Mesh);
        const bool bEdgeMode = ElementMode == EModelingElement::Edge;
        for (const uint64 Key : Edges)
        {
            const uint32 A = SPolyMesh::EdgeLow(Key);
            const uint32 B = SPolyMesh::EdgeHigh(Key);
            TVector<FVector3>& Bucket = (bEdgeMode && Selection.Edges.Contains(Key)) ? Selected
                                      : Mesh.IsHardEdge(A, B) ? Hard : Plain;
            Bucket.Add(Positions[A]);
            Bucket.Add(Positions[B]);
        }
        Debug->DrawLines(Plain, kWireColor, 1.5f, bDepthTest, kOneFrame);
        Debug->DrawLines(Hard, kHardEdgeColor, 2.0f, bDepthTest, kOneFrame);
        Debug->DrawLines(Selected, kSelectedColor, 3.0f, false, kOneFrame);

        if (ElementMode == EModelingElement::Face && !Selection.Faces.IsEmpty())
        {
            TVector<uint32> Triangles;
            TVector<int32> TriangleFaces;
            ModelMeshBuild::TriangulateFaces(Mesh, Triangles, &TriangleFaces);
            TVector<SDebugDrawVertex> Fill;
            TVector<FVector3> Outline;
            for (int32 Tri = 0; Tri < TriangleFaces.Num(); ++Tri)
            {
                if (!Algo::BinarySearch(Selection.Faces, TriangleFaces[Tri]))
                {
                    continue;
                }
                for (int32 K = 0; K < 3; ++K)
                {
                    Fill.Add({ Positions[Mesh.Corners[Triangles[Tri * 3 + K]]], kFaceFillColor });
                }
            }
            for (int32 Face : Selection.Faces)
            {
                const TSpan<const uint32> Loop = Mesh.FaceVertices(Face);
                for (int32 K = 0; K < Loop.Num(); ++K)
                {
                    Outline.Add(Positions[Loop[K]]);
                    Outline.Add(Positions[Loop[(K + 1) % Loop.Num()]]);
                }
            }
            Debug->DrawSolidTriangles(Fill, EDebugFillMode::Translucent, kOneFrame);
            Debug->DrawLines(Outline, kSelectedColor, 2.5f, bDepthTest, kOneFrame);
        }

        ImDrawList* Draw = ImGui::GetWindowDrawList();
        const FModelingPickMesh Pick(Mesh, Target.LocalToWorld);
        const bool bTestOcclusion = !bXRay && Mesh.NumVertices() <= kOcclusionTestLimit;

        if (ElementMode == EModelingElement::Vertex)
        {
            for (int32 Vertex = 0; Vertex < Positions.Num(); ++Vertex)
            {
                ImVec2 Screen;
                if (!View.WorldToScreen(Positions[Vertex], Screen) || (bTestOcclusion && !Pick.IsVisible(View, Positions[Vertex])))
                {
                    continue;
                }
                const bool bSelected = Algo::BinarySearch(Selection.Vertices, (uint32)Vertex);
                Draw->AddCircleFilled(Screen, bSelected ? 5.0f : 3.5f, bSelected ? kVertexSelected : kVertexColor);
            }
        }

        if (Hover.bValid && ActiveTool == EModelingTool::None && !bGizmoActive)
        {
            switch (Hover.Kind)
            {
                case EPolyElement::Vertex:
                {
                    ImVec2 Screen;
                    if (View.WorldToScreen(Positions[Hover.Vertex], Screen))
                    {
                        Draw->AddCircle(Screen, 7.0f, kHoverColor, 0, 2.0f);
                    }
                    break;
                }
                case EPolyElement::Edge:
                {
                    ImVec2 A, B;
                    if (View.WorldToScreen(Positions[SPolyMesh::EdgeLow(Hover.Edge)], A) && View.WorldToScreen(Positions[SPolyMesh::EdgeHigh(Hover.Edge)], B))
                    {
                        Draw->AddLine(A, B, kHoverColor, 3.0f);
                    }
                    break;
                }
                case EPolyElement::Face:
                {
                    TVector<ImVec2> Points;
                    bool bAll = true;
                    for (uint32 V : Mesh.FaceVertices(Hover.Face))
                    {
                        ImVec2 Screen;
                        bAll &= View.WorldToScreen(Positions[V], Screen);
                        Points.Add(Screen);
                    }
                    if (bAll)
                    {
                        Draw->AddPolyline(Points.GetData(), Points.Num(), kHoverColor, 2.0f, ImDrawFlags_Closed);
                    }
                    break;
                }
            }
        }

        if (ActiveTool == EModelingTool::LoopCut && ToolEdge != 0)
        {
            ImVec2 A, B;
            const FModelingPickMesh Source(ToolBackup, Target.LocalToWorld);
            if (View.WorldToScreen(Source.WorldPosition(SPolyMesh::EdgeLow(ToolEdge)), A) && View.WorldToScreen(Source.WorldPosition(SPolyMesh::EdgeHigh(ToolEdge)), B))
            {
                Draw->AddLine(A, B, kHoverColor, 3.0f);
            }
        }

        if (ActiveTool == EModelingTool::Knife && bKnifeStarted)
        {
            Draw->AddLine(KnifeStart, ImGui::GetMousePos(), IM_COL32(255, 230, 80, 255), 2.0f);
            Draw->AddCircleFilled(KnifeStart, 4.0f, IM_COL32(255, 230, 80, 255));
        }

        if (bMarquee)
        {
            const ImVec2 Mouse = ImGui::GetMousePos();
            const ImVec2 Min(Math::Min(Mouse.x, MarqueeStart.x), Math::Min(Mouse.y, MarqueeStart.y));
            const ImVec2 Max(Math::Max(Mouse.x, MarqueeStart.x), Math::Max(Mouse.y, MarqueeStart.y));
            if (Max.x - Min.x > 3.0f || Max.y - Min.y > 3.0f)
            {
                Draw->AddRectFilled(Min, Max, IM_COL32(255, 160, 40, 30));
                Draw->AddRect(Min, Max, IM_COL32(255, 160, 40, 200), 0.0f, 1.5f);
            }
        }
    }

    void FModelingEditMode::DrawToolHint(ImVec2 ViewportOrigin, ImVec2 ViewportSize) const
    {
        char Text[256];
        Text[0] = 0;
        switch (ActiveTool)
        {
            case EModelingTool::Extrude:
                ImFormatString(Text, sizeof(Text), "Extrude %.3f m    Drag to set   Ctrl snaps   Click or Enter applies   Esc or right click cancels", ToolAmount);
                break;
            case EModelingTool::Inset:
                ImFormatString(Text, sizeof(Text), "Inset %.3f m    Drag to set   Ctrl snaps   Click or Enter applies   Esc cancels", ToolAmount);
                break;
            case EModelingTool::Bevel:
                ImFormatString(Text, sizeof(Text), "Bevel %.3f m, %d segments    Drag to set   Wheel changes segments   Click or Enter applies   Esc cancels", ToolAmount, ToolSegments);
                break;
            case EModelingTool::LoopCut:
                ImFormatString(Text, sizeof(Text), "Loop Cut, %d cuts    Hover an edge   Wheel changes the count   Click applies   Esc cancels", ToolSegments);
                break;
            case EModelingTool::Knife:
                ImFormatString(Text, sizeof(Text), "%s", bKnifeStarted ? "Knife    Click the end of the cut   Esc cancels" : "Knife    Click where the cut starts   Esc cancels");
                break;
            case EModelingTool::None:
                switch (ElementMode)
                {
                    case EModelingElement::Vertex:
                    case EModelingElement::Edge:
                    case EModelingElement::Face:
                        ImFormatString(Text, sizeof(Text), "%s    Click selects   Shift adds   Ctrl removes   Drag boxes   Double click %s   Shift and move extrudes",
                                       ElementMode == EModelingElement::Vertex ? "Vertices" : ElementMode == EModelingElement::Edge ? "Edges" : "Faces",
                                       ElementMode == EModelingElement::Edge ? "picks a loop, with Ctrl a ring" : "picks the connected part");
                        break;
                    default:
                        if (bPlacementArmed)
                        {
                            ImFormatString(Text, sizeof(Text), "Place %s    Drag a footprint or click   Shift keeps placing   Esc stops", ModelPrimitives::GetShapeName(Template.Primitive.Shape));
                        }
                        break;
                }
                break;
        }
        if (Text[0] == 0)
        {
            return;
        }

        const ImVec2 Size = ImGui::CalcTextSize(Text);
        const ImVec2 Position(ViewportOrigin.x + (ViewportSize.x - Size.x) * 0.5f, ViewportOrigin.y + ViewportSize.y - Size.y - 18.0f);
        DrawLabel(ImGui::GetWindowDrawList(), Position, Text);
    }
}
