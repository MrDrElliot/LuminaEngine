#include "ModelingEditMode.h"

#include <cmath>

#include "Modeling/ModelPrimitives.h"
#include "Tools/ComponentVisualizers/ComponentVisualizerContext.h"
#include "Tools/UI/ImGui/ImGuiKeyCapture.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/DynamicMeshComponent.h"
#include "World/Entity/Components/TerrainComponent.h"
#include "World/Entity/Components/TransformComponent.h"
#include "World/Entity/Systems/ModelSystem.h"
#include "World/Subsystems/TerrainSculptSystem.h"
#include "World/World.h"

namespace Lumina
{
    namespace
    {
        constexpr float kFallbackPlacementDistance = 10.0f;
        constexpr float kMinimumTraceDistance = 0.01f;

        bool RaycastHorizontalPlane(const FVector3& Origin, const FVector3& Dir, float PlaneY, FVector3& OutHit)
        {
            if (Math::Abs(Dir.y) < 1e-6f)
            {
                return false;
            }
            const float T = (PlaneY - Origin.y) / Dir.y;
            if (T <= 0.0f)
            {
                return false;
            }
            OutHit = Origin + Dir * T;
            return true;
        }

        FInputChord Chord(ImGuiKey Key, bool bCtrl = false, bool bShift = false, bool bAlt = false)
        {
            FInputChord Out;
            Out.Key = Key;
            Out.bCtrl = bCtrl;
            Out.bShift = bShift;
            Out.bAlt = bAlt;
            return Out;
        }
    }

    FModelingEditMode::FModelingEditMode()
    {
        RegisterActions();
    }

    void FModelingEditMode::RegisterActions()
    {
        const auto Add = [this](const char* Name, const char* Description, FInputChord Key, TFunction<void()> Callback, TFunction<bool()> CanExecute)
        {
            FEditorAction Action;
            Action.Name = Name;
            Action.Category = "Modeling";
            Action.Description = Description;
            Action.DefaultChord = Key;
            Action.Callback = Move(Callback);
            Action.CanExecute = Move(CanExecute);
            Actions.Add(Move(Action));
        };

        const auto HasModel = [this] { return ResolveTarget().IsValid(); };
        const auto Editing = [this] { return ElementMode != EModelingElement::Object && ResolveTarget().IsValid(); };
        const auto Selected = [this] { return HasElementSelection() && ActiveTool == EModelingTool::None; };

        Add("Object Mode", "Work on whole models, with push and pull handles on shapes.", Chord(ImGuiKey_1), [this] { SetElementMode(EModelingElement::Object); }, {});
        Add("Vertex Mode", "Select and move the selected model's vertices.", Chord(ImGuiKey_2), [this] { SetElementMode(EModelingElement::Vertex); }, HasModel);
        Add("Edge Mode", "Select and move the selected model's edges.", Chord(ImGuiKey_3), [this] { SetElementMode(EModelingElement::Edge); }, HasModel);
        Add("Face Mode", "Select and move the selected model's faces.", Chord(ImGuiKey_4), [this] { SetElementMode(EModelingElement::Face); }, HasModel);

        Add("Extrude", "Pull the selected faces or edges out, dragging to set the distance.", Chord(ImGuiKey_E, true), [this] { BeginTool(EModelingTool::Extrude); },
            [this, Selected] { return Selected() && (ElementMode == EModelingElement::Face || ElementMode == EModelingElement::Edge); });
        Add("Inset", "Shrink a border into the selected faces, dragging to set its width.", Chord(ImGuiKey_I), [this] { BeginTool(EModelingTool::Inset); },
            [this, Selected] { return Selected() && ElementMode == EModelingElement::Face; });
        Add("Bevel", "Round off the selected edges or vertices; the wheel sets segments.", Chord(ImGuiKey_B, true), [this] { BeginTool(EModelingTool::Bevel); },
            [this, Selected] { return Selected() && (ElementMode == EModelingElement::Edge || ElementMode == EModelingElement::Vertex); });
        Add("Loop Cut", "Hover an edge and click to cut loops across its ring; the wheel sets the count.", Chord(ImGuiKey_R, true), [this] { BeginTool(EModelingTool::LoopCut); }, Editing);
        Add("Knife", "Click two points to slice the selected faces, or every face, along that line.", Chord(ImGuiKey_K), [this] { BeginTool(EModelingTool::Knife); }, Editing);

        Add("Merge", "Merge the selected vertices at their center.", Chord(ImGuiKey_M), [this]
        {
            EditMesh("Merge Vertices", [this](SPolyMesh& Mesh)
            {
                return PolyOps::MergeVertices(Mesh, PolyOps::VerticesOf(Mesh, Selection, ElementKind()));
            });
        }, Selected);
        Add("Fill", "Cap the holes the selected edges border.", Chord(ImGuiKey_F, false, false, true), [this]
        {
            EditMesh("Fill", [this](SPolyMesh& Mesh)
            {
                return PolyOps::FillHoles(Mesh, PolyOps::EdgesOf(Mesh, Selection, ElementKind()));
            });
        }, Selected);
        Add("Bridge", "Join two selected faces, or two open edge loops, with a tube.", Chord(ImGuiKey_B), [this]
        {
            EditMesh("Bridge", [this](SPolyMesh& Mesh)
            {
                if (ElementMode == EModelingElement::Face && Selection.Faces.Num() == 2)
                {
                    return PolyOps::BridgeFaces(Mesh, Selection.Faces[0], Selection.Faces[1]);
                }
                return PolyOps::BridgeEdgeLoops(Mesh, PolyOps::EdgesOf(Mesh, Selection, ElementKind()));
            });
        }, Selected);
        Add("Delete", "Delete the selected elements and the faces that use them.", Chord(ImGuiKey_Delete), [this]
        {
            EditMesh("Delete", [this](SPolyMesh& Mesh)
            {
                switch (ElementMode)
                {
                    case EModelingElement::Vertex: PolyOps::DeleteVertices(Mesh, Selection.Vertices); break;
                    case EModelingElement::Edge:   PolyOps::DeleteEdges(Mesh, Selection.Edges); break;
                    default:                       PolyOps::DeleteFaces(Mesh, Selection.Faces); break;
                }
                return FPolySelection();
            });
        }, Selected);

        Add("Select All", "Select every element of the model.", Chord(ImGuiKey_A, true), [this]
        {
            if (const FTarget Target = ResolveTarget(); Target.IsValid())
            {
                Selection = PolyOps::SelectAll(Target.Model->Mesh, ElementKind());
            }
        }, Editing);
        Add("Invert Selection", "Select what is not selected.", Chord(ImGuiKey_I, true), [this]
        {
            if (const FTarget Target = ResolveTarget(); Target.IsValid())
            {
                Selection = PolyOps::InvertSelection(Target.Model->Mesh, Selection, ElementKind());
            }
        }, Editing);
        Add("Grow Selection", "Add the elements touching the selection.", Chord(ImGuiKey_Equal, true), [this]
        {
            if (const FTarget Target = ResolveTarget(); Target.IsValid())
            {
                Selection = PolyOps::GrowSelection(Target.Model->Mesh, Selection, ElementKind());
            }
        }, Selected);
        Add("Shrink Selection", "Drop the elements on the selection's border.", Chord(ImGuiKey_Minus, true), [this]
        {
            if (const FTarget Target = ResolveTarget(); Target.IsValid())
            {
                Selection = PolyOps::ShrinkSelection(Target.Model->Mesh, Selection, ElementKind());
            }
        }, Selected);
        Add("Toggle X-Ray", "See and select elements through the model.", Chord(ImGuiKey_Z, false, false, true), [this] { bXRay = !bXRay; }, Editing);
    }

    void FModelingEditMode::OnEnter(CWorld* InWorld)
    {
        World = InWorld;
        bDragging = false;
        bHoverValid = false;
        bMarquee = false;
    }

    void FModelingEditMode::OnExit(CWorld* InWorld)
    {
        World = InWorld;
        if (ActiveTool != EModelingTool::None)
        {
            CancelTool();
        }
        if (ElementGizmo.IsDragging() || ActiveHandle >= 0)
        {
            ElementGizmo.Reset();
            ActiveHandle = -1;
            EndMeshEdit("Edit Model");
        }
        if (bPropertyTransactionOpen && Context != nullptr)
        {
            Context->EndModeTransaction("Edit Model");
            bPropertyTransactionOpen = false;
        }
        if (Context != nullptr)
        {
            Context->SetModeGizmoHovered(false);
        }
        bDragging = false;
        bHoverValid = false;
        bMarquee = false;
        BoundShapeData = nullptr;
        World = nullptr;
    }

    void FModelingEditMode::OnPostUndoRedo(CWorld* InWorld)
    {
        World = InWorld;
        if (const FTarget Target = ResolveTarget(); Target.IsValid())
        {
            Selection.Validate(Target.Model->Mesh);
        }
        else
        {
            Selection.Reset();
        }
        BoundShapeData = nullptr;
    }

    bool FModelingEditMode::ConsumesViewportInput() const
    {
        if (ActiveTool != EModelingTool::None || ElementMode != EModelingElement::Object)
        {
            return true;
        }
        return bPlacementArmed || HoveredHandle >= 0 || ActiveHandle >= 0;
    }

    FModelingEditMode::FTarget FModelingEditMode::ResolveTarget() const
    {
        FTarget Target;
        if (World == nullptr || Context == nullptr)
        {
            return Target;
        }
        const ECS::FEntity Focus = Context->GetModeSelectionFocus();
        if (Focus == ECS::NullEntity || !World->IsValidEntity(Focus))
        {
            return Target;
        }
        Target.Model = World->TryGetComponent<SModelComponent>(Focus);
        if (Target.Model == nullptr)
        {
            return Target;
        }
        Target.Entity = Focus;
        Target.Mesh = World->TryGetComponent<SDynamicMeshComponent>(Focus);
        Target.Collider = World->TryGetComponent<SDynamicMeshColliderComponent>(Focus);
        Target.LocalToWorld = World->GetEntityTransform(Focus).GetMatrix();
        return Target;
    }

    void FModelingEditMode::Rebuild(const FTarget& Target, bool bImmediate) const
    {
        if (!Target.IsValid() || Target.Mesh == nullptr)
        {
            return;
        }
        if (bImmediate)
        {
            CModelSystem::RebuildImmediate(*Target.Model, *Target.Mesh, Target.Collider);
        }
        else
        {
            CModelSystem::Rebuild(*Target.Model, *Target.Mesh, Target.Collider);
        }
    }

    void FModelingEditMode::BeginMeshEdit(const FTarget& Target)
    {
        if (Context != nullptr)
        {
            Context->BeginModeComponentTransaction({ Target.Entity }, SModelComponent::StaticStruct());
        }

        // From here the polygons are the model, so the shape parameters stop regenerating them.
        Target.Model->SyncParametricMesh();
        Target.Model->bParametric = false;
    }

    void FModelingEditMode::EndMeshEdit(const char* Name)
    {
        if (Context != nullptr)
        {
            Context->EndModeTransaction(Name);
        }
    }

    bool FModelingEditMode::EditMesh(const char* Name, const TFunction<FPolySelection(SPolyMesh& Mesh)>& Edit)
    {
        const FTarget Target = ResolveTarget();
        if (!Target.IsValid())
        {
            return false;
        }
        BeginMeshEdit(Target);
        Selection = Edit(Target.Model->Mesh);
        Selection.Validate(Target.Model->Mesh);
        Rebuild(Target, false);
        EndMeshEdit(Name);
        return true;
    }

    EPolyElement FModelingEditMode::ElementKind() const
    {
        switch (ElementMode)
        {
            case EModelingElement::Vertex: return EPolyElement::Vertex;
            case EModelingElement::Edge:   return EPolyElement::Edge;
            default:                       return EPolyElement::Face;
        }
    }

    void FModelingEditMode::SetElementMode(EModelingElement Mode)
    {
        if (Mode == ElementMode)
        {
            return;
        }
        if (ActiveTool != EModelingTool::None)
        {
            CancelTool();
        }

        const FTarget Target = ResolveTarget();
        if (Target.IsValid() && ElementMode != EModelingElement::Object && Mode != EModelingElement::Object)
        {
            const EPolyElement From = ElementKind();
            ElementMode = Mode;
            Selection = PolyOps::ConvertSelection(Target.Model->Mesh, Selection, From, ElementKind());
        }
        else
        {
            ElementMode = Mode;
            Selection.Reset();
        }

        if (Mode != EModelingElement::Object)
        {
            bPlacementArmed = false;
            bDragging = false;
            if (Target.IsValid())
            {
                Target.Model->SyncParametricMesh();
            }
        }
        if (Tab == EModelingTab::Create && Mode != EModelingElement::Object)
        {
            Tab = EModelingTab::Edit;
            bTabRequested = true;
        }
    }

    float FModelingEditMode::SnapAxis(float Value) const
    {
        if (!bSnapEnabled || GridSize <= 0.0f)
        {
            return Value;
        }
        return std::round(Value / GridSize) * GridSize;
    }

    bool FModelingEditMode::TraceSurface(const FVector3& RayOrigin, const FVector3& RayDir, FVector3& OutHit) const
    {
        float BestDistance = FLT_MAX;
        bool  bHit = false;
        ECS::FRegistry& Registry = World->GetEntityRegistry();

        for (auto&& [Entity, Terrain] : Registry.View<STerrainComponent>().Each())
        {
            const FVector3 TerrainOrigin = World->GetEntityTransform(Entity).GetLocation();
            FVector3 Hit;
            if (FTerrainSculptSystem::Raycast(Terrain, TerrainOrigin, RayOrigin, RayDir, Hit))
            {
                const float Distance = Math::Distance(RayOrigin, Hit);
                if (Distance < BestDistance)
                {
                    BestDistance = Distance;
                    OutHit = Hit;
                    bHit = true;
                }
            }
        }

        // Models are traced against their real faces, so a shape stacks flush on a slope or a ledge.
        for (auto&& [Entity, Model, Global] : Registry.View<ECS::Read<SModelComponent>, ECS::Read<SGlobalTransformComponent>>().Each())
        {
            if (Model.Mesh.IsEmpty())
            {
                continue;
            }
            const FModelingPickMesh Pick(Model.Mesh, Global.GetMatrix());
            float Distance = 0.0f;
            int32 Face = -1;

            // A camera sitting inside a shape reports distance zero, which would win every trace.
            if (Pick.Raycast(RayOrigin, RayDir, Distance, Face) && Distance > kMinimumTraceDistance && Distance < BestDistance)
            {
                BestDistance = Distance;
                OutHit = RayOrigin + RayDir * Distance;
                bHit = true;
            }
        }

        if (bHit)
        {
            return true;
        }
        if (RaycastHorizontalPlane(RayOrigin, RayDir, 0.0f, OutHit))
        {
            return true;
        }
        OutHit = RayOrigin + RayDir * kFallbackPlacementDistance;
        return true;
    }

    void FModelingEditMode::GetPendingFootprint(FVector3& OutCenter, float& OutSizeX, float& OutSizeZ) const
    {
        OutCenter = bDragging ? DragAnchor : HoverPoint;
        OutSizeX = Template.Primitive.Size.x;
        OutSizeZ = Template.Primitive.Size.z;
        if (!bDragging)
        {
            return;
        }

        const float MinX = Math::Min(DragAnchor.x, DragCurrent.x);
        const float MaxX = Math::Max(DragAnchor.x, DragCurrent.x);
        const float MinZ = Math::Min(DragAnchor.z, DragCurrent.z);
        const float MaxZ = Math::Max(DragAnchor.z, DragCurrent.z);

        // A drag too small to read as a rectangle is a click, and a click places the template footprint.
        const float MinimumDrag = Math::Max(GridSize, 0.05f);
        if (MaxX - MinX < MinimumDrag || MaxZ - MinZ < MinimumDrag)
        {
            return;
        }
        OutCenter = FVector3((MinX + MaxX) * 0.5f, DragAnchor.y, (MinZ + MaxZ) * 0.5f);
        OutSizeX = MaxX - MinX;
        OutSizeZ = MaxZ - MinZ;
    }

    void FModelingEditMode::CreateShape(const FVector3& Center, float SizeX, float SizeZ)
    {
        if (Context != nullptr)
        {
            Context->BeginModeCreationTransaction();
        }

        const char* ShapeName = ModelPrimitives::GetShapeName(Template.Primitive.Shape);
        const ECS::FEntity Entity = World->ConstructEntity(FName(ShapeName), FTransform(Center, FVector3(0.0f), FVector3(1.0f)));

        SModelComponent& Model = World->EmplaceComponent<SModelComponent>(Entity);
        Model = Template;
        Model.Primitive.Size.x = SizeX;
        Model.Primitive.Size.z = SizeZ;
        Model.bBuilt = false;

        SDynamicMeshComponent& Mesh = World->EmplaceComponent<SDynamicMeshComponent>(Entity);
        SDynamicMeshColliderComponent* Collider = (bCreateCollision && !Model.bSubtractive) ? &World->EmplaceComponent<SDynamicMeshColliderComponent>(Entity) : nullptr;

        // Built now rather than on the next system tick so the shape is visible under the cursor immediately.
        CModelSystem::Rebuild(Model, Mesh, Collider);

        if (Context != nullptr)
        {
            Context->EndModeTransaction("Create Shape");
            Context->SetModeSelection(Entity);
        }
    }

    void FModelingEditMode::TickPlacement(const FVisualizerView& View, bool bViewportHovered)
    {
        if (ImGuiX::ConsumeKeyPress(ImGuiKey_Escape))
        {
            if (bDragging)
            {
                bDragging = false;
            }
            else
            {
                bPlacementArmed = false;
            }
            return;
        }

        FVector3 RayOrigin, RayDir;
        View.ScreenToRay(ImGui::GetMousePos(), RayOrigin, RayDir);

        // Before the hover gate, or releasing off the viewport strands the drag and it finishes stale later.
        if (bDragging)
        {
            FVector3 PlaneHit;
            if (RaycastHorizontalPlane(RayOrigin, RayDir, DragAnchor.y, PlaneHit))
            {
                DragCurrent = FVector3(SnapAxis(PlaneHit.x), DragAnchor.y, SnapAxis(PlaneHit.z));
            }
            HoverPoint = DragCurrent;
            bHoverValid = true;

            if (!ImGui::IsMouseDown(ImGuiMouseButton_Left))
            {
                FVector3 Center;
                float SizeX = 0.0f;
                float SizeZ = 0.0f;
                GetPendingFootprint(Center, SizeX, SizeZ);
                bDragging = false;
                CreateShape(Center, SizeX, SizeZ);

                // Shift keeps placing, otherwise the new shape is ready for its handles.
                bPlacementArmed = ImGui::GetIO().KeyShift;
            }
            return;
        }

        if (!bViewportHovered)
        {
            return;
        }

        FVector3 Hit;
        if (!TraceSurface(RayOrigin, RayDir, Hit))
        {
            return;
        }
        HoverPoint = FVector3(SnapAxis(Hit.x), Hit.y, SnapAxis(Hit.z));
        bHoverValid = true;

        // Alt and left drag is the editor's orbit gesture, so a click carrying it is camera intent.
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyAlt)
        {
            bDragging = true;
            DragAnchor = HoverPoint;
            DragCurrent = HoverPoint;
        }
    }

    void FModelingEditMode::Tick(CWorld* InWorld, const SCameraComponent& Camera, bool bViewportHovered, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize)
    {
        World = InWorld;
        bHoverValid = false;
        HoveredHandle = -1;
        Hover = FModelingHit();
        if (World == nullptr)
        {
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(Camera, ViewportScreenOrigin, ViewportSize);

        const FTarget Target = ResolveTarget();
        if (Target.Entity != SelectionOwner)
        {
            if (ActiveTool != EModelingTool::None)
            {
                CancelTool();
            }
            Selection.Reset();
            SelectionOwner = Target.Entity;
            if (!Target.IsValid() && ElementMode != EModelingElement::Object)
            {
                ElementMode = EModelingElement::Object;
            }
        }

        bool bGizmoHovered = false;
        if (ActiveTool != EModelingTool::None)
        {
            TickTool(View, Target, bViewportHovered);
        }
        else if (ElementMode == EModelingElement::Object)
        {
            if (bPlacementArmed)
            {
                TickPlacement(View, bViewportHovered);
            }
            else if (Target.IsValid())
            {
                bGizmoHovered = TickBlockoutHandles(View, Target, bViewportHovered);
            }
        }
        else if (Target.IsValid())
        {
            TickElementInput(View, Target, bViewportHovered);
            bGizmoHovered = ElementGizmo.OwnsMouse();
        }

        if (Context != nullptr && (ElementMode != EModelingElement::Object || ActiveTool != EModelingTool::None || bGizmoHovered))
        {
            Context->SetModeGizmoHovered(bGizmoHovered);
        }
    }

    void FModelingEditMode::DrawOverlay(CWorld* InWorld, ImVec2 ViewportScreenOrigin, ImVec2 ViewportSize, const SCameraComponent& Camera)
    {
        World = InWorld;
        if (World == nullptr)
        {
            return;
        }

        FVisualizerView View;
        View.SetFromCamera(Camera, ViewportScreenOrigin, ViewportSize);

        if (bPlacementArmed && bHoverValid && ElementMode == EModelingElement::Object && ActiveTool == EModelingTool::None)
        {
            DrawPlacementPreview();
        }

        if (const FTarget Target = ResolveTarget(); Target.IsValid())
        {
            if (ElementMode == EModelingElement::Object && ActiveTool == EModelingTool::None)
            {
                DrawHandles(View, Target);
            }
            else
            {
                DrawModelOverlay(View, Target);
            }
        }
        DrawToolHint(ViewportScreenOrigin, ViewportSize);
    }
}
