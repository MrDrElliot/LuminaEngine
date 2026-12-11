#include "ModelingEditMode.h"

#include "Modeling/ModelAssetBridge.h"
#include "Modeling/ModelMeshBuild.h"
#include "Modeling/ModelPrimitives.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/BrushModeUI.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/PhysicsComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/ModelSystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr float kPanelWidth = 460.0f;
        constexpr ImU32 kActiveButton = IM_COL32(60, 110, 160, 255);
        constexpr ImU32 kAccent = IM_COL32(255, 160, 40, 255);

        const char* GetShapeIcon(EModelShape Shape)
        {
            switch (Shape)
            {
                case EModelShape::Box:      return LE_ICON_CUBE_OUTLINE;
                case EModelShape::Plane:    return LE_ICON_SQUARE_OUTLINE;
                case EModelShape::Ramp:     return LE_ICON_SET_SQUARE;
                case EModelShape::Stairs:   return LE_ICON_STAIRS;
                case EModelShape::Cylinder: return LE_ICON_CYLINDER;
                case EModelShape::Cone:     return LE_ICON_CONE;
                case EModelShape::Sphere:   return LE_ICON_SPHERE;
                case EModelShape::Capsule:  return LE_ICON_PILL;
                case EModelShape::Torus:    return LE_ICON_CIRCLE_DOUBLE;
                case EModelShape::Arch:     return LE_ICON_TUNNEL;
                case EModelShape::Pipe:     return LE_ICON_PIPE;
            }
            return LE_ICON_SHAPE;
        }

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

        // World box around a model, from its eight transformed local corners.
        bool WorldBounds(const SPolyMesh& Mesh, const FMatrix4& LocalToWorld, FVector3& OutMin, FVector3& OutMax)
        {
            FVector3 Min, Max;
            if (!Mesh.ComputeBounds(Min, Max))
            {
                return false;
            }
            OutMin = FVector3(FLT_MAX);
            OutMax = FVector3(-FLT_MAX);
            for (int32 Corner = 0; Corner < 8; ++Corner)
            {
                const FVector3 Local((Corner & 1) ? Max.x : Min.x, (Corner & 2) ? Max.y : Min.y, (Corner & 4) ? Max.z : Min.z);
                const FVector3 P = TransformPoint(LocalToWorld, Local);
                OutMin = Math::Min(OutMin, P);
                OutMax = Math::Max(OutMax, P);
            }
            return true;
        }

        bool BoxesOverlap(const FVector3& AMin, const FVector3& AMax, const FVector3& BMin, const FVector3& BMax)
        {
            return AMin.x <= BMax.x && BMin.x <= AMax.x && AMin.y <= BMax.y && BMin.y <= AMax.y && AMin.z <= BMax.z && BMin.z <= AMax.z;
        }

        // A full-width button that can be grayed out, with the hotkey or reason in its tooltip.
        bool ActionButton(const char* Icon, const char* Label, const char* Tip, bool bEnabled, float Width = -FLT_MIN)
        {
            char Text[96];
            ImFormatString(Text, sizeof(Text), "%s %s", Icon, Label);
            ImGui::BeginDisabled(!bEnabled);
            const bool bPressed = ImGui::Button(Text, ImVec2(Width, 0.0f));
            ImGui::EndDisabled();
            if (Tip != nullptr && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s", Tip);
            }
            return bPressed;
        }

        // Splits the row into Count equal buttons, so tool groups line up as a grid.
        float ColumnWidth(int32 Count)
        {
            const float Spacing = ImGui::GetStyle().ItemSpacing.x;
            return (ImGui::GetContentRegionAvail().x - Spacing * float(Count - 1)) / float(Count);
        }

        bool ToggleButton(const char* Label, bool bActive, ImVec2 Size)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, bActive ? kActiveButton : ImGui::GetColorU32(ImGuiCol_Button));
            const bool bPressed = ImGui::Button(Label, Size);
            ImGui::PopStyleColor();
            return bPressed;
        }
    }

    void FModelingEditMode::SetStatus(FStringView Text, bool bError)
    {
        StatusText = FString(Text);
        bStatusError = bError;
    }

    TVector<int32> FModelingEditMode::TargetFaces(const SPolyMesh& Mesh) const
    {
        // Nothing selected, or Object mode, means the whole model, which is what a designer expects from a surface button.
        if (ElementMode == EModelingElement::Object || Selection.Count(ElementKind()) == 0)
        {
            return PolyOps::FacesOf(Mesh, PolyOps::SelectAll(Mesh, EPolyElement::Face), EPolyElement::Face);
        }
        return PolyOps::FacesOf(Mesh, Selection, ElementKind());
    }

    TVector<uint64> FModelingEditMode::TargetEdges(const SPolyMesh& Mesh) const
    {
        if (ElementMode == EModelingElement::Object || Selection.Count(ElementKind()) == 0)
        {
            return PolyOps::AllEdges(Mesh);
        }
        return PolyOps::EdgesOf(Mesh, Selection, ElementKind());
    }

    void FModelingEditMode::RebindShapeSettings()
    {
        const FTarget Target = ResolveTarget();
        void* Desired = Target.IsValid() ? (void*)Target.Model : (void*)&Template;

        // The component lives in ECS storage, which moves it on a swap-remove, so compare the address.
        if (Desired == BoundShapeData)
        {
            return;
        }

        BoundShapeData = Desired;
        ShapeSettings.SetObject(Desired, SModelComponent::StaticStruct());
        ShapeSettings.SetShowSearchBar(false);

        ShapeSettings.SetStartEditCallback([this](const FPropertyChangedEvent&)
        {
            // The template is mode state rather than world state, so editing it is not an undo step.
            if (Context == nullptr || BoundShapeData == &Template || bPropertyTransactionOpen)
            {
                return;
            }
            Context->BeginModeTransaction();
            bPropertyTransactionOpen = true;
        });

        ShapeSettings.SetFinishEditCallback([this](const FPropertyChangedEvent&)
        {
            if (Context == nullptr || !bPropertyTransactionOpen)
            {
                return;
            }
            Context->EndModeTransaction("Edit Model");
            bPropertyTransactionOpen = false;
        });
    }

    void FModelingEditMode::DrawToolbar(CWorld* InWorld, float ButtonSize)
    {
        World = InWorld;
        if (World == nullptr)
        {
            return;
        }

        const bool bHasModel = ResolveTarget().IsValid();
        struct FModeButton { EModelingElement Mode; const char* Icon; const char* Tip; };
        constexpr FModeButton Modes[] =
        {
            { EModelingElement::Object, LE_ICON_CUBE_OUTLINE,  "Object (1). Place shapes and push or pull their sides." },
            { EModelingElement::Vertex, LE_ICON_VECTOR_POINT,  "Vertices (2). Select and move the selected model's vertices." },
            { EModelingElement::Edge,   LE_ICON_VECTOR_LINE,   "Edges (3). Select and move the selected model's edges." },
            { EModelingElement::Face,   LE_ICON_VECTOR_SQUARE, "Faces (4). Select and move the selected model's faces." },
        };
        for (const FModeButton& Button : Modes)
        {
            ImGui::SameLine(0.0f, Button.Mode == EModelingElement::Object ? -1.0f : 1.0f);
            ImGui::BeginDisabled(Button.Mode != EModelingElement::Object && !bHasModel);
            if (ToggleButton(Button.Icon, ElementMode == Button.Mode, ImVec2(ButtonSize, ButtonSize)))
            {
                SetElementMode(Button.Mode);
            }
            ImGui::EndDisabled();
            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            {
                ImGui::SetTooltip("%s%s", Button.Tip, (Button.Mode != EModelingElement::Object && !bHasModel) ? "\nSelect a model first." : "");
            }
        }

        ImGui::SameLine();
        if (ToggleButton(bPlacementArmed ? LE_ICON_SHAPE_PLUS " Placing" : LE_ICON_SHAPE_PLUS " Place", bPlacementArmed, ImVec2(0, ButtonSize)))
        {
            SetElementMode(EModelingElement::Object);
            bPlacementArmed = !bPlacementArmed;
            bDragging = false;
        }
        ImGuiX::TextTooltip("{}", "Arm placement, then drag a footprint in the viewport. Escape stops.");

        ImGui::SameLine();
        if (ToggleButton(LE_ICON_EYE_OUTLINE " X-Ray", bXRay, ImVec2(0, ButtonSize)))
        {
            bXRay = !bXRay;
        }
        ImGuiX::TextTooltip("{}", "See and select elements through the model (Alt+Z).");

        ImGui::SameLine();
        char SnapLabel[48];
        ImFormatString(SnapLabel, sizeof(SnapLabel), "%s %.2fm", LE_ICON_MAGNET, GridSize);
        if (ToggleButton(SnapLabel, bSnapEnabled, ImVec2(0, ButtonSize)))
        {
            bSnapEnabled = !bSnapEnabled;
        }
        ImGuiX::TextTooltip("{}", "Snaps placement and push or pull handles to the grid. Ctrl snaps interactive tool amounts.");

        ImGui::SameLine();
        if (ToggleButton(LE_ICON_TUNE " Panel", bShowPanel, ImVec2(0, ButtonSize)))
        {
            bShowPanel = !bShowPanel;
        }

        if (bShowPanel)
        {
            DrawPanel();
        }
    }

    void FModelingEditMode::DrawPanel()
    {
        BrushUI::BeginPanel("##ModelingPanel", kPanelWidth);

        if (ImGui::BeginTabBar("##ModelingTabs"))
        {
            struct FTabInfo { EModelingTab Id; const char* Label; };
            constexpr FTabInfo Tabs[] =
            {
                { EModelingTab::Create,  LE_ICON_SHAPE_PLUS " Create" },
                { EModelingTab::Edit,    LE_ICON_VECTOR_SQUARE " Edit" },
                { EModelingTab::Surface, LE_ICON_TEXTURE_BOX " Surface" },
                { EModelingTab::Model,   LE_ICON_CUBE_OUTLINE " Model" },
            };
            for (const FTabInfo& Info : Tabs)
            {
                const ImGuiTabItemFlags Flags = (bTabRequested && Tab == Info.Id) ? ImGuiTabItemFlags_SetSelected : 0;
                if (ImGui::BeginTabItem(Info.Label, nullptr, Flags))
                {
                    if (!bTabRequested)
                    {
                        Tab = Info.Id;
                    }
                    switch (Info.Id)
                    {
                        case EModelingTab::Create:  DrawCreateTab(); break;
                        case EModelingTab::Edit:    DrawEditTab(); break;
                        case EModelingTab::Surface: DrawSurfaceTab(); break;
                        case EModelingTab::Model:   DrawModelTab(); break;
                    }
                    ImGui::EndTabItem();
                }
            }
            bTabRequested = false;
            ImGui::EndTabBar();
        }

        if (!StatusText.IsEmpty())
        {
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, bStatusError ? IM_COL32(255, 110, 90, 255) : IM_COL32(150, 220, 150, 255));
            ImGui::TextWrapped("%s", *StatusText);
            ImGui::PopStyleColor();
        }
        ImGui::End();
    }

    void FModelingEditMode::DrawCreateTab()
    {
        ImGui::SeparatorText("Shape");
        constexpr int32 ButtonsPerRow = 4;
        const float ButtonWidth = ColumnWidth(ButtonsPerRow);
        for (int32 Index = 0; Index < ModelPrimitives::ShapeCount; ++Index)
        {
            const EModelShape Shape = (EModelShape)Index;
            if (Index % ButtonsPerRow != 0)
            {
                ImGui::SameLine();
            }
            ImGui::PushID(Index);
            char Label[64];
            ImFormatString(Label, sizeof(Label), "%s %s", GetShapeIcon(Shape), ModelPrimitives::GetShapeName(Shape));
            if (ToggleButton(Label, Template.Primitive.Shape == Shape, ImVec2(ButtonWidth, 0.0f)))
            {
                Template.Primitive.Shape = Shape;
                SetElementMode(EModelingElement::Object);
                bPlacementArmed = true;
            }
            ImGui::PopID();
        }

        ImGui::SeparatorText("Placement");
        ImGui::Checkbox("Snap to grid", &bSnapEnabled);
        ImGui::SameLine();
        ImGui::Checkbox("Collision", &bCreateCollision);
        ImGuiX::TextTooltip("{}", "Gives each new shape a mesh collider, so it blocks the player while you test the layout.");
        ImGui::SameLine();
        ImGui::Checkbox("Cutter", &Template.bSubtractive);
        ImGuiX::TextTooltip("{}", "New shapes carve the models they overlap once you press Apply Cutters on the Model tab. Cutters draw only in the editor.");

        constexpr float GridPresets[] = { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };
        BrushUI::RowLabel("Grid");
        for (int32 Index = 0; Index < (int32)std::size(GridPresets); ++Index)
        {
            if (Index > 0)
            {
                ImGui::SameLine();
            }
            char Label[16];
            ImFormatString(Label, sizeof(Label), "%g", GridPresets[Index]);
            if (ToggleButton(Label, GridSize == GridPresets[Index], ImVec2(0.0f, 0.0f)))
            {
                GridSize = GridPresets[Index];
            }
        }

        RebindShapeSettings();
        const bool bEditingSelection = (BoundShapeData != &Template);
        ImGui::SeparatorText(bEditingSelection ? "Selected Model" : "New Shape Defaults");
        ShapeSettings.DrawTree();
        const char* Hint = "Drag a footprint in the viewport, or click to place at the default size. Shift keeps placing.";
        if (bEditingSelection)
        {
            Hint = static_cast<const SModelComponent*>(BoundShapeData)->bParametric
                ? "Drag the blue dots on the shape to push or pull its sides. Press 2, 3 or 4 to edit its vertices, edges or faces."
                : "This model is edited as polygons now, so its shape settings no longer apply. Press 2, 3 or 4 to edit its vertices, edges or faces.";
        }
        BrushUI::Hint(Hint);
    }

    void FModelingEditMode::DrawEditTab()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid())
        {
            BrushUI::Hint("Select a model, or place one from the Create tab, to edit it.");
            return;
        }
        const SPolyMesh& Mesh = Target.Model->Mesh;
        const bool bIdle = ActiveTool == EModelingTool::None;

        if (!bIdle)
        {
            ImGui::SeparatorText("Active Tool");
            ImGui::PushStyleColor(ImGuiCol_Text, kAccent);
            ImGui::TextUnformatted(ActiveTool == EModelingTool::Extrude ? "Extrude" : ActiveTool == EModelingTool::Inset ? "Inset"
                                 : ActiveTool == EModelingTool::Bevel ? "Bevel" : ActiveTool == EModelingTool::LoopCut ? "Loop Cut" : "Knife");
            ImGui::PopStyleColor();
            if (ActiveTool == EModelingTool::Extrude || ActiveTool == EModelingTool::Inset || ActiveTool == EModelingTool::Bevel)
            {
                if (BrushUI::Slider("Amount", &ToolAmount, ActiveTool == EModelingTool::Extrude ? -4.0f : 0.0f, 4.0f, "%.3f m", kAccent))
                {
                    bToolAmountTyped = true;
                    bToolNeedsPreview = true;
                }
            }
            if (ActiveTool == EModelingTool::Bevel || ActiveTool == EModelingTool::LoopCut)
            {
                if (BrushUI::SliderInt(ActiveTool == EModelingTool::Bevel ? "Segments" : "Cuts", &ToolSegments, 1, 32, "%d", kAccent))
                {
                    bToolNeedsPreview = true;
                }
            }
            if (ActiveTool == EModelingTool::Extrude || ActiveTool == EModelingTool::Inset)
            {
                if (ImGui::Checkbox("Each face on its own", &bToolIndividual))
                {
                    bToolNeedsPreview = true;
                }
            }
            const float Half = ColumnWidth(2);
            if (ActionButton(LE_ICON_CHECK, "Apply", "Enter, or click in the viewport.", true, Half))
            {
                ApplyTool();
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_CLOSE, "Cancel", "Escape, or right click in the viewport.", true, Half))
            {
                CancelTool();
            }
            return;
        }

        if (ElementMode == EModelingElement::Object)
        {
            BrushUI::Hint("Press 2, 3 or 4, or use the toolbar, to pick vertices, edges or faces.");
            return;
        }

        const int32 SelectedCount = Selection.Count(ElementKind());
        const bool bSel = SelectedCount > 0;
        ImGui::SeparatorText("Selection");
        ImGui::TextDisabled("%d selected", SelectedCount);
        {
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_SELECTION_DRAG, "All", "Ctrl+A", true, W)) { Selection = PolyOps::SelectAll(Mesh, ElementKind()); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_SWAP_HORIZONTAL, "Invert", "Ctrl+I", true, W)) { Selection = PolyOps::InvertSelection(Mesh, Selection, ElementKind()); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_CLOSE, "None", "Escape", bSel, W)) { Selection.Reset(); }
            if (ActionButton(LE_ICON_PLUS, "Grow", "Ctrl+=", bSel, W)) { Selection = PolyOps::GrowSelection(Mesh, Selection, ElementKind()); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_MINUS, "Shrink", "Ctrl+-", bSel, W)) { Selection = PolyOps::ShrinkSelection(Mesh, Selection, ElementKind()); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_VECTOR_UNION, "Connected", "Double click an element", bSel, W)) { Selection = PolyOps::SelectConnected(Mesh, Selection, ElementKind()); }
        }
        BrushUI::Slider("Soft falloff", &SoftFalloff, 0.0f, 10.0f, "%.2f m", kAccent);

        const auto Edit = [this](const char* Name, auto&& Operation)
        {
            EditMesh(Name, [&](SPolyMesh& Mesh) { return Operation(Mesh); });
        };

        if (ElementMode == EModelingElement::Face)
        {
            ImGui::SeparatorText("Faces");
            BrushUI::Slider("Distance", &ExtrudeAmount, -4.0f, 4.0f, "%.3f m", kAccent);
            BrushUI::Slider("Inset", &InsetAmount, 0.0f, 2.0f, "%.3f m", kAccent);
            ImGui::Checkbox("Each face on its own", &bToolIndividual);
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_ARROW_EXPAND_UP, "Extrude", "Ctrl+E drags it in the viewport. Shift and the move gizmo also extrudes.", bSel, W))
            {
                Edit("Extrude", [&](SPolyMesh& M) { return PolyOps::ExtrudeFaces(M, Selection.Faces, ExtrudeAmount, bToolIndividual); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_SQUARE_OUTLINE, "Inset", "I drags it in the viewport.", bSel, W))
            {
                Edit("Inset", [&](SPolyMesh& M) { return PolyOps::InsetFaces(M, Selection.Faces, InsetAmount, 0.0f, bToolIndividual); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_TUNNEL, "Bridge", "B. Joins two faces with a tube and opens both.", Selection.Faces.Num() == 2, W))
            {
                Edit("Bridge", [&](SPolyMesh& M) { return PolyOps::BridgeFaces(M, Selection.Faces[0], Selection.Faces[1]); });
            }

            BrushUI::SliderInt("Levels", &SubdivideLevels, 1, 4, "%d", kAccent);
            ImGui::Checkbox("Smooth (Catmull-Clark)", &bSmoothSubdivide);
            if (ActionButton(LE_ICON_GRID, "Subdivide", "Splits each face into quads. Smooth rounds the shape, keeping hard edges as creases.", bSel, W))
            {
                Edit("Subdivide", [&](SPolyMesh& M) { return PolyOps::Subdivide(M, Selection.Faces, SubdivideLevels, bSmoothSubdivide); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_TRIANGLE_OUTLINE, "Triangulate", nullptr, bSel, W))
            {
                Edit("Triangulate", [&](SPolyMesh& M) { return PolyOps::Triangulate(M, Selection.Faces); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_SQUARE_OUTLINE, "Quads", "Merges flat triangle pairs back into quads.", bSel, W))
            {
                Edit("Quadrangulate", [&](SPolyMesh& M) { return PolyOps::Quadrangulate(M, Selection.Faces); });
            }
            if (ActionButton(LE_ICON_VECTOR_SQUARE, "Merge Flat", "Joins neighboring faces that lie in one plane and share a material into single faces.", Selection.Faces.Num() >= 2, W))
            {
                Edit("Merge Flat Faces", [&](SPolyMesh& M) { return PolyOps::MergeCoplanarFaces(M, Selection.Faces); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_FLIP_HORIZONTAL, "Flip", "Turns the faces inside out.", bSel, W))
            {
                Edit("Flip Faces", [&](SPolyMesh& M) { PolyOps::FlipFaces(M, Selection.Faces); return Selection; });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_CONTENT_CUT, "Detach", "Moves the faces into a new model of their own.", bSel, W))
            {
                DetachSelection();
            }
            if (ActionButton(LE_ICON_DELETE_OUTLINE, "Delete", "Delete", bSel, W))
            {
                Edit("Delete Faces", [&](SPolyMesh& M) { PolyOps::DeleteFaces(M, Selection.Faces); return FPolySelection(); });
            }
        }
        else if (ElementMode == EModelingElement::Edge)
        {
            ImGui::SeparatorText("Edges");
            BrushUI::Slider("Bevel width", &BevelWidth, 0.001f, 1.0f, "%.3f m", kAccent, true);
            BrushUI::SliderInt("Segments", &BevelSegments, 1, 16, "%d", kAccent);
            BrushUI::Slider("Profile", &BevelProfile, 0.0f, 1.0f, "%.2f", kAccent);
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_ANGLE_ACUTE, "Bevel", "Ctrl+B drags it in the viewport, and the wheel sets segments.", bSel, W))
            {
                Edit("Bevel", [&](SPolyMesh& M) { return PolyOps::BevelEdges(M, Selection.Edges, BevelWidth, BevelSegments, BevelProfile); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_ARROW_EXPAND_UP, "Extrude", "Ctrl+E drags it in the viewport.", bSel, W))
            {
                Edit("Extrude Edges", [&](SPolyMesh& M)
                {
                    return PolyOps::ExtrudeEdges(M, Selection.Edges, PolyOps::SelectionNormal(M, Selection, EPolyElement::Edge) * ExtrudeAmount);
                });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_TUNNEL, "Bridge", "B. Joins two open edge loops.", bSel, W))
            {
                Edit("Bridge", [&](SPolyMesh& M) { return PolyOps::BridgeEdgeLoops(M, Selection.Edges); });
            }
            if (ActionButton(LE_ICON_FORMAT_COLOR_FILL, "Fill", "Alt+F. Caps the hole these edges border.", bSel, W))
            {
                Edit("Fill", [&](SPolyMesh& M) { return PolyOps::FillHoles(M, Selection.Edges); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_ERASER, "Dissolve", "Removes the edges and merges the faces beside them.", bSel, W))
            {
                Edit("Dissolve Edges", [&](SPolyMesh& M) { return PolyOps::DissolveEdges(M, Selection.Edges); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_ARROW_COLLAPSE, "Collapse", "Shrinks each edge to a point.", bSel, W))
            {
                Edit("Collapse Edges", [&](SPolyMesh& M) { return PolyOps::CollapseEdges(M, Selection.Edges); });
            }
            if (ActionButton(LE_ICON_SELECTION_DRAG, "Loop", "Double click an edge.", Selection.Edges.Num() == 1, W))
            {
                Selection = PolyOps::SelectEdgeLoop(Mesh, SPolyMesh::EdgeLow(Selection.Edges[0]), SPolyMesh::EdgeHigh(Selection.Edges[0]));
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_SELECTION_DRAG, "Ring", "Ctrl and double click an edge.", Selection.Edges.Num() == 1, W))
            {
                Selection = PolyOps::SelectEdgeRing(Mesh, SPolyMesh::EdgeLow(Selection.Edges[0]), SPolyMesh::EdgeHigh(Selection.Edges[0]));
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_DELETE_OUTLINE, "Delete", "Delete", bSel, W))
            {
                Edit("Delete Edges", [&](SPolyMesh& M) { PolyOps::DeleteEdges(M, Selection.Edges); return FPolySelection(); });
            }
        }
        else
        {
            ImGui::SeparatorText("Vertices");
            BrushUI::Slider("Weld distance", &WeldDistance, 0.0001f, 1.0f, "%.4f m", kAccent, true);
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_CALL_MERGE, "Merge", "M. Joins the vertices at their center.", Selection.Vertices.Num() > 1, W))
            {
                Edit("Merge Vertices", [&](SPolyMesh& M) { return PolyOps::MergeVertices(M, Selection.Vertices); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_MAGNET, "Weld", "Joins vertices closer than the weld distance.", bSel, W))
            {
                Edit("Weld", [&](SPolyMesh& M)
                {
                    const int32 Merged = PolyOps::WeldByDistance(M, Selection.Vertices, WeldDistance);
                    SetStatus(Format("Welded {} vertices.", Merged), false);
                    return FPolySelection();
                });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_VECTOR_LINE, "Connect", "Cuts an edge between two vertices of one face.", Selection.Vertices.Num() == 2, W))
            {
                Edit("Connect", [&](SPolyMesh& M) { return PolyOps::ConnectVertices(M, Selection.Vertices[0], Selection.Vertices[1]); });
            }
            BrushUI::Slider("Bevel width", &BevelWidth, 0.001f, 1.0f, "%.3f m", kAccent, true);
            if (ActionButton(LE_ICON_ANGLE_ACUTE, "Bevel", "Ctrl+B drags it in the viewport.", bSel, W))
            {
                Edit("Bevel Vertices", [&](SPolyMesh& M) { return PolyOps::BevelVertices(M, Selection.Vertices, BevelWidth); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_ERASER, "Dissolve", "Removes the vertices and merges the faces around them.", bSel, W))
            {
                Edit("Dissolve Vertices", [&](SPolyMesh& M) { return PolyOps::DissolveVertices(M, Selection.Vertices); });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_DELETE_OUTLINE, "Delete", "Delete", bSel, W))
            {
                Edit("Delete Vertices", [&](SPolyMesh& M) { PolyOps::DeleteVertices(M, Selection.Vertices); return FPolySelection(); });
            }
        }

        ImGui::SeparatorText("Cut");
        {
            BrushUI::SliderInt("Cuts", &LoopCuts, 1, 16, "%d", kAccent);
            const float W = ColumnWidth(2);
            if (ActionButton(LE_ICON_SCISSORS_CUTTING, "Loop Cut", "Ctrl+R, then hover an edge and click.", true, W))
            {
                BeginTool(EModelingTool::LoopCut);
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_KNIFE, "Knife", "K, then click two points across the model.", true, W))
            {
                BeginTool(EModelingTool::Knife);
            }
        }
    }

    void FModelingEditMode::DrawSurfaceTab()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid())
        {
            BrushUI::Hint("Select a model to edit its materials and UVs.");
            return;
        }
        SModelComponent& Model = *Target.Model;
        const SPolyMesh& Mesh = Model.Mesh;
        const bool bFaceSelection = ElementMode != EModelingElement::Object && Selection.Count(ElementKind()) > 0;
        BrushUI::Hint(bFaceSelection ? "Applies to the selected faces." : "Applies to the whole model. Select faces to narrow it.");

        ImGui::SeparatorText("Materials");
        TVector<int32> SlotCounts;
        SlotCounts.SetNum(Math::Max(Model.Materials.Num(), 1), 0);
        for (uint32 Slot : Mesh.FaceMaterials)
        {
            if ((int32)Slot >= SlotCounts.Num())
            {
                SlotCounts.SetNum((int32)Slot + 1, 0);
            }
            ++SlotCounts[Slot];
        }
        for (int32 Slot = 0; Slot < SlotCounts.Num(); ++Slot)
        {
            ImGui::PushID(Slot);
            const CMaterialInterface* Material = Slot < Model.Materials.Num() ? Model.Materials[Slot].Get() : nullptr;
            ImGui::Text("%d  %s", Slot, Material != nullptr ? *Material->GetName().ToString() : "Default");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.55f);
            ImGui::TextDisabled("%d faces", SlotCounts[Slot]);
            ImGui::SameLine();
            if (ImGui::SmallButton("Assign"))
            {
                EditMesh("Assign Material", [&](SPolyMesh& M) { PolyOps::SetFaceMaterial(M, TargetFaces(M), (uint32)Slot); return Selection; });
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Select"))
            {
                const EPolyElement From = EPolyElement::Face;
                if (ElementMode == EModelingElement::Object)
                {
                    SetElementMode(EModelingElement::Face);
                }
                Selection = PolyOps::ConvertSelection(Mesh, PolyOps::SelectByMaterial(Mesh, (uint32)Slot), From, ElementKind());
            }
            ImGui::PopID();
        }
        if (ActionButton(LE_ICON_PLUS, "New Slot", "Adds a material slot and assigns it to the selected faces.", true))
        {
            const uint32 NewSlot = (uint32)SlotCounts.Num();
            if (Context != nullptr)
            {
                Context->BeginModeComponentTransaction({ Target.Entity }, SModelComponent::StaticStruct());
            }
            Model.SyncParametricMesh();
            while (Model.Materials.Num() <= (int32)NewSlot)
            {
                Model.Materials.AddDefaulted();
            }
            if (bFaceSelection)
            {
                Model.bParametric = false;
                PolyOps::SetFaceMaterial(Model.Mesh, TargetFaces(Model.Mesh), NewSlot);
            }
            Rebuild(Target, false);
            if (Context != nullptr)
            {
                Context->EndModeTransaction("Add Material Slot");
            }
        }
        BrushUI::Hint("Pick each slot's material in the Create tab under Selected Model.");

        ImGui::SeparatorText("UVs");
        static constexpr const char* Projections[] = { "Box", "Planar", "Cylindrical" };
        BrushUI::Combo("Projection", &UVProjection, Projections, 3);
        BrushUI::Slider("Tile size", &UVTileSize, 0.05f, 16.0f, "%.2f m", kAccent, true);
        {
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_TEXTURE_BOX, "Project", "Projects UVs at Tile size meters per repeat.", true, W))
            {
                EditMesh("Project UVs", [&](SPolyMesh& M)
                {
                    PolyOps::ProjectUVs(M, TargetFaces(M), (EPolyUVProjection)UVProjection, UVTileSize);
                    return Selection;
                });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_FIT_TO_PAGE_OUTLINE, "Fit", "Stretches each face's UVs to fill one tile.", true, W))
            {
                EditMesh("Fit UVs", [&](SPolyMesh& M) { PolyOps::FitUVs(M, TargetFaces(M)); return Selection; });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_RESTORE, "Reset", "Back to automatic world-scale UVs.", true, W))
            {
                EditMesh("Reset UVs", [&](SPolyMesh& M) { PolyOps::ResetUVs(M, TargetFaces(M)); return Selection; });
            }
        }
        BrushUI::RowLabel("Offset");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::DragFloat2("##UVOffset", &UVOffset.x, 0.01f);
        BrushUI::RowLabel("Scale");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::DragFloat2("##UVScale", &UVScaleStep.x, 0.01f, 0.01f, 100.0f);
        BrushUI::Slider("Rotation", &UVRotation, -180.0f, 180.0f, "%.0f deg", kAccent);
        if (ActionButton(LE_ICON_AXIS_ARROW, "Apply UV Transform", "Moves, scales and turns the current UVs.", true))
        {
            EditMesh("Transform UVs", [&](SPolyMesh& M)
            {
                PolyOps::TransformUVs(M, TargetFaces(M), UVOffset, UVScaleStep, UVRotation);
                return Selection;
            });
        }

        ImGui::SeparatorText("Shading");
        {
            const float W = ColumnWidth(2);
            if (ActionButton(LE_ICON_VECTOR_LINE, "Mark Hard", "Shades these edges as creases.", true, W))
            {
                EditMesh("Mark Hard", [&](SPolyMesh& M) { PolyOps::SetEdgesHard(M, TargetEdges(M), true); return Selection; });
            }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_VECTOR_CURVE, "Mark Smooth", "Blends shading across these edges.", true, W))
            {
                EditMesh("Mark Smooth", [&](SPolyMesh& M) { PolyOps::SetEdgesHard(M, TargetEdges(M), false); return Selection; });
            }
            BrushUI::Slider("Angle", &HardAngle, 0.0f, 180.0f, "%.0f deg", kAccent);
            if (ActionButton(LE_ICON_ANGLE_ACUTE, "Harden by Angle", "Marks every edge sharper than Angle as hard, and the rest smooth.", true))
            {
                EditMesh("Harden by Angle", [&](SPolyMesh& M) { PolyOps::SetHardEdgesByAngle(M, HardAngle); return Selection; });
            }
        }
    }

    void FModelingEditMode::DrawModelTab()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid())
        {
            const ECS::FEntity Focus = Context != nullptr ? Context->GetModeSelectionFocus() : ECS::NullEntity;
            const SStaticMeshComponent* StaticMesh = (Focus != ECS::NullEntity && World->IsValidEntity(Focus)) ? World->TryGetComponent<SStaticMeshComponent>(Focus) : nullptr;
            if (StaticMesh != nullptr && StaticMesh->StaticMesh != nullptr)
            {
                ImGui::SeparatorText("Static Mesh");
                BrushUI::Hint("Turn this static mesh into an editable model. The asset itself is left untouched.");
                if (ActionButton(LE_ICON_PENCIL, "Edit as Model", "Reads the mesh back into polygons on this entity, as one undo step.", true))
                {
                    ConvertStaticMesh(Focus);
                }
                return;
            }
            BrushUI::Hint("Select a model, or a static mesh to convert, to see its tools.");
            return;
        }
        const SModelComponent& Model = *Target.Model;
        const SPolyMesh& Mesh = Model.Mesh;

        ImGui::SeparatorText("Statistics");
        TVector<uint32> Triangles;
        ModelMeshBuild::TriangulateFaces(Mesh, Triangles);
        ImGui::Text("%d vertices   %d faces   %d triangles", Mesh.NumVertices(), Mesh.NumFaces(), Triangles.Num() / 3);
        ImGui::TextDisabled("%s%s", Model.bParametric ? "Parametric shape" : "Edited polygons", PolyOps::IsClosed(Mesh) ? ", closed" : ", open");

        if (Model.bParametric)
        {
            if (ActionButton(LE_ICON_PENCIL, "Make Editable", "Freezes the shape into polygons. Any vertex, edge or face edit also does this.", true))
            {
                EditMesh("Make Editable", [this](SPolyMesh&) { return Selection; });
            }
        }

        ImGui::SeparatorText("Pivot");
        {
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_FORMAT_VERTICAL_ALIGN_CENTER, "Center", "Puts the origin in the middle of the model.", true, W)) { SetPivot(0); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_FORMAT_VERTICAL_ALIGN_BOTTOM, "Base", "Puts the origin at the bottom center, so the model rests on what it is placed against.", true, W)) { SetPivot(1); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_CROSSHAIRS_GPS, "Selection", "Puts the origin at the selected elements.", HasElementSelection(), W)) { SetPivot(2); }
        }

        ImGui::SeparatorText("Booleans");
        BrushUI::Hint("Combine with every other selected model, or carve with the cutters overlapping this one.");
        {
            const float W = ColumnWidth(3);
            if (ActionButton(LE_ICON_VECTOR_UNION, "Union", "Merges the other selected models into this one.", true, W)) { ApplyBoolean(EPolyBooleanOp::Union); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_VECTOR_DIFFERENCE, "Subtract", "Carves the other selected models out of this one.", true, W)) { ApplyBoolean(EPolyBooleanOp::Subtract); }
            ImGui::SameLine();
            if (ActionButton(LE_ICON_VECTOR_INTERSECTION, "Intersect", "Keeps only what this model shares with the others.", true, W)) { ApplyBoolean(EPolyBooleanOp::Intersect); }
            if (ActionButton(LE_ICON_BOX_CUTTER, "Apply Cutters", "Carves every cutter shape that overlaps this model, then removes the cutters.", true)) { ApplyCutters(); }
        }

        ImGui::SeparatorText("Static Mesh");
        BrushUI::RowLabel("Path");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##SavePath", SavePath, sizeof(SavePath));
        ImGui::Checkbox("Replace this model with the mesh", &bReplaceOnSave);
        if (ActionButton(LE_ICON_CONTENT_SAVE, "Save as Static Mesh", "Saves a static mesh asset with the model's materials and its triangles as collision.", !Model.bSubtractive))
        {
            SaveAsStaticMesh();
        }

        ImGui::SeparatorText("Mirror");
        {
            static constexpr const char* Axes[] = { "X", "Y", "Z" };
            BrushUI::Combo("Axis", &MirrorAxis, Axes, 3);
            if (ActionButton(LE_ICON_FLIP_HORIZONTAL, "Mirror", "Copies the model across the plane through its origin and welds the seam.", true))
            {
                EditMesh("Mirror", [this](SPolyMesh& M)
                {
                    FVector3 Normal(0.0f);
                    Normal[MirrorAxis] = 1.0f;
                    PolyOps::Mirror(M, FVector3(0.0f), Normal);
                    return FPolySelection();
                });
            }
        }
    }

    void FModelingEditMode::SetPivot(int32 Where)
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || Context == nullptr)
        {
            return;
        }
        SModelComponent& Model = *Target.Model;
        Model.SyncParametricMesh();

        FVector3 Min, Max;
        if (!Model.Mesh.ComputeBounds(Min, Max))
        {
            return;
        }

        FVector3 Pivot = (Min + Max) * 0.5f;
        if (Where == 1)
        {
            Pivot.y = Min.y;
        }
        else if (Where == 2)
        {
            Pivot = PolyOps::SelectionCenter(Model.Mesh, Selection, ElementKind());
        }

        Context->BeginModeTransaction();
        if (Model.bParametric && Where < 2)
        {
            // A parametric shape keeps its parameters, so its pivot moves through the shape setting instead.
            Model.Primitive.Pivot = Where == 1 ? EModelPivot::Base : EModelPivot::Center;
            FVector3 NewMin, NewMax;
            ModelPrimitives::GetLocalBounds(Model.Primitive, NewMin, NewMax);
            Pivot = Min - NewMin;
        }
        else
        {
            Model.bParametric = false;
            for (FVector3& P : Model.Mesh.Positions)
            {
                P -= Pivot;
            }
        }
        const FVector3 Location = World->GetEntityTransform(Target.Entity).GetLocation();
        World->SetEntityLocation(Target.Entity, Location + TransformVector(Target.LocalToWorld, Pivot));
        if (const FTarget Moved = ResolveTarget(); Moved.IsValid())
        {
            Rebuild(Moved, false);
        }
        Context->EndModeTransaction("Set Pivot");
    }

    void FModelingEditMode::ApplyBoolean(EPolyBooleanOp Op)
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || Context == nullptr)
        {
            return;
        }

        TVector<ECS::FEntity> Others;
        for (auto&& [Entity, Model] : World->GetEntityRegistry().View<FSelectedInEditorComponent, ECS::Read<SModelComponent>>().Each())
        {
            if (Entity != Target.Entity)
            {
                Others.Add(Entity);
            }
        }
        if (Others.IsEmpty())
        {
            SetStatus("Select the other models too (Ctrl and click in the outliner or viewport), keeping this one as the last selected.", true);
            return;
        }

        Context->BeginModeTransaction();
        SModelComponent& Model = *Target.Model;
        Model.SyncParametricMesh();
        int32 Applied = 0;
        for (ECS::FEntity Other : Others)
        {
            SModelComponent* OtherModel = World->TryGetComponent<SModelComponent>(Other);
            if (OtherModel == nullptr)
            {
                continue;
            }
            OtherModel->SyncParametricMesh();
            const FMatrix4 OtherToMesh = Math::Inverse(Target.LocalToWorld) * World->GetEntityTransform(Other).GetMatrix();

            SPolyMesh Result;
            const EPolyBooleanResult Outcome = PolyBoolean::Apply(Model.Mesh, OtherModel->Mesh, OtherToMesh, Op, Result);
            if (Outcome == EPolyBooleanResult::OpenInput)
            {
                SetStatus("A boolean needs closed models. Fill the holes first (Edge mode, Fill).", true);
                continue;
            }
            Model.Mesh = Move(Result);
            Model.bParametric = false;
            ++Applied;
            World->DestroyEntity(Other);
        }

        if (const FTarget Kept = ResolveTarget(); Kept.IsValid())
        {
            Selection.Validate(Kept.Model->Mesh);
            Rebuild(Kept, false);
        }
        Context->EndModeTransaction("Boolean");
        if (Applied > 0)
        {
            SetStatus(Format("Combined {} model{}.", Applied, Applied == 1 ? "" : "s"), false);
        }
    }

    void FModelingEditMode::ApplyCutters()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || Context == nullptr)
        {
            return;
        }
        Target.Model->SyncParametricMesh();

        FVector3 TargetMin, TargetMax;
        if (!WorldBounds(Target.Model->Mesh, Target.LocalToWorld, TargetMin, TargetMax))
        {
            return;
        }

        TVector<ECS::FEntity> Cutters;
        for (auto&& [Entity, Model, Global] : World->GetEntityRegistry().View<ECS::Read<SModelComponent>, ECS::Read<SGlobalTransformComponent>>().Each())
        {
            FVector3 Min, Max;
            if (Entity != Target.Entity && Model.bSubtractive && WorldBounds(Model.Mesh, Global.GetMatrix(), Min, Max) && BoxesOverlap(Min, Max, TargetMin, TargetMax))
            {
                Cutters.Add(Entity);
            }
        }
        if (Cutters.IsEmpty())
        {
            SetStatus("No cutter overlaps this model. Place one from the Create tab with Cutter ticked.", true);
            return;
        }

        Context->BeginModeTransaction();
        SModelComponent& Model = *Target.Model;
        int32 Applied = 0;
        for (ECS::FEntity Cutter : Cutters)
        {
            SModelComponent* CutterModel = World->TryGetComponent<SModelComponent>(Cutter);
            CutterModel->SyncParametricMesh();
            const FMatrix4 CutterToMesh = Math::Inverse(Target.LocalToWorld) * World->GetEntityTransform(Cutter).GetMatrix();
            SPolyMesh Result;
            if (PolyBoolean::Apply(Model.Mesh, CutterModel->Mesh, CutterToMesh, EPolyBooleanOp::Subtract, Result) == EPolyBooleanResult::OpenInput)
            {
                SetStatus("A boolean needs closed models. Fill the holes first (Edge mode, Fill).", true);
                continue;
            }
            Model.Mesh = Move(Result);
            Model.bParametric = false;
            ++Applied;
            World->DestroyEntity(Cutter);
        }
        if (const FTarget Kept = ResolveTarget(); Kept.IsValid())
        {
            Selection.Validate(Kept.Model->Mesh);
            Rebuild(Kept, false);
        }
        Context->EndModeTransaction("Apply Cutters");
        if (Applied > 0)
        {
            SetStatus(Format("Applied {} cutter{}.", Applied, Applied == 1 ? "" : "s"), false);
        }
    }

    void FModelingEditMode::DetachSelection()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || Context == nullptr || Selection.Faces.IsEmpty())
        {
            return;
        }

        Context->BeginModeTransaction();
        SModelComponent Copy = *Target.Model;
        SPolyMesh Detached;
        Target.Model->SyncParametricMesh();
        Target.Model->bParametric = false;
        PolyOps::Detach(Target.Model->Mesh, Selection.Faces, Detached);
        Rebuild(Target, false);

        const FTransform Transform = World->GetEntityTransform(Target.Entity);
        const ECS::FEntity Entity = World->ConstructEntity(FName("Detached"), Transform);
        SModelComponent& NewModel = World->EmplaceComponent<SModelComponent>(Entity);
        NewModel = Move(Copy);
        NewModel.bParametric = false;
        NewModel.Mesh = Move(Detached);
        NewModel.bBuilt = false;
        SDynamicMeshComponent& Mesh = World->EmplaceComponent<SDynamicMeshComponent>(Entity);
        SDynamicMeshColliderComponent* Collider = World->TryGetComponent<SDynamicMeshColliderComponent>(Target.Entity) != nullptr
                                                ? &World->EmplaceComponent<SDynamicMeshColliderComponent>(Entity) : nullptr;
        CModelSystem::Rebuild(NewModel, Mesh, Collider);
        Context->EndModeTransaction("Detach");

        Selection.Reset();
        SetStatus("Detached the faces into a new model.", false);
    }

    void FModelingEditMode::SaveAsStaticMesh()
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid() || Context == nullptr)
        {
            return;
        }

        FString Error;
        TStrongObjectPtr<CStaticMesh> Asset = ModelAssetBridge::SaveAsStaticMesh(*Target.Model, SavePath, Error);
        if (Asset == nullptr)
        {
            SetStatus(Error, true);
            return;
        }
        if (!bReplaceOnSave)
        {
            SetStatus(Format("Saved {}.", SavePath), false);
            return;
        }

        const bool bHadCollider = World->TryGetComponent<SDynamicMeshColliderComponent>(Target.Entity) != nullptr;
        Context->BeginModeTransaction();
        World->RemoveComponent<SModelComponent>(Target.Entity);
        World->RemoveComponent<SDynamicMeshComponent>(Target.Entity);
        if (bHadCollider)
        {
            World->RemoveComponent<SDynamicMeshColliderComponent>(Target.Entity);
            World->EmplaceComponent<SMeshColliderComponent>(Target.Entity);
        }
        SStaticMeshComponent& Mesh = World->EmplaceComponent<SStaticMeshComponent>(Target.Entity);
        Mesh.StaticMesh = Asset;
        Context->EndModeTransaction("Replace with Static Mesh");

        Selection.Reset();
        SetElementMode(EModelingElement::Object);
        SetStatus(Format("Saved {} and placed it here.", SavePath), false);
    }

    void FModelingEditMode::ConvertStaticMesh(ECS::FEntity Entity)
    {
        const SStaticMeshComponent* Source = World->TryGetComponent<SStaticMeshComponent>(Entity);
        if (Source == nullptr || Context == nullptr)
        {
            return;
        }

        SModelComponent Model;
        Model.bParametric = false;
        if (!ModelAssetBridge::ReadStaticMesh(Source->StaticMesh.Get(), Model.Mesh))
        {
            SetStatus("This mesh has no readable triangles.", true);
            return;
        }
        Model.Materials = Source->StaticMesh->Materials;
        for (int32 Slot = 0; Slot < Model.Materials.Num(); ++Slot)
        {
            Model.Materials[Slot] = Source->GetMaterialForSlot((uint32)Slot);
        }

        const bool bHadCollider = World->TryGetComponent<SMeshColliderComponent>(Entity) != nullptr;
        Context->BeginModeTransaction();
        World->RemoveComponent<SStaticMeshComponent>(Entity);
        if (bHadCollider)
        {
            World->RemoveComponent<SMeshColliderComponent>(Entity);
        }
        SModelComponent& NewModel = World->EmplaceComponent<SModelComponent>(Entity);
        NewModel = Move(Model);
        SDynamicMeshComponent& Mesh = World->EmplaceComponent<SDynamicMeshComponent>(Entity);
        SDynamicMeshColliderComponent* Collider = bHadCollider ? &World->EmplaceComponent<SDynamicMeshColliderComponent>(Entity) : nullptr;
        CModelSystem::Rebuild(NewModel, Mesh, Collider);
        Context->EndModeTransaction("Edit Static Mesh as Model");
        SetStatus(Format("Converted to an editable model with {} faces.", NewModel.Mesh.NumFaces()), false);
    }
}
