#include "AnimationGraphEditorTool.h"

#include <cfloat>
#include "Animation/AnimGpuClip.h"
#include "Animation/AnimGraphOps.h"
#include "Animation/TaskSystem/AnimTaskExecutor.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Mesh/Animation/Animation.h"
#include "Containers/StringFormat.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_BlendSpace.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_ClipPlayer.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_GetParameter.h"
#include "Assets/AssetTypes/Animation/BlendSpace/BlendSpace.h"
#include "Assets/AssetTypes/Animation/AnimationGraph/AnimationGraph.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Core/Math/Math.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectIteration.h"
#include "Core/Object/Package/Package.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/NodeGraph/EdGraphNode.h"
#include "UI/Tools/NodeGraph/EdNodeGraphPin.h"
#include "UI/Tools/NodeGraph/Animation/AnimGraphPin.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphCompiler.h"
#include "UI/Tools/NodeGraph/Animation/AnimationGraphNodeGraph.h"
#include "UI/Tools/NodeGraph/Animation/AnimStateMachineGraph.h"
#include "UI/Tools/NodeGraph/Animation/AnimStateTransition.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_State.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_StateMachine.h"
#include "UI/Tools/NodeGraph/Animation/Nodes/AnimGraphNode_StateRouting.h"
#include "World/ECS/Registry.h"
#include "World/WorldManager.h"
#include "World/WorldTypes.h"
#include "World/Entity/Components/EnvironmentComponent.h"
#include "World/Entity/Components/SkyLightComponent.h"
#include "World/Entity/Components/LightComponent.h"
#include "World/Entity/Components/AnimationGraphComponent.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "Renderer/SkeletonResource.h"

namespace Lumina::AnimationGraphEditorToolInternal
{
    constexpr const char* AnimationGraphWindowName  = "Animation Graph";
    constexpr const char* GraphPropertiesWindowName = "Graph Properties";
    constexpr const char* GraphParametersWindowName = "Parameters";
    constexpr const char* GraphTasksWindowName      = "Task Graph";
    constexpr const char* GraphClipsWindowName      = "Animation Clips";

    const char* TaskTypeName(EAnimTaskType Type)
    {
        switch (Type)
        {
        case EAnimTaskType::ReferencePose:      return "Reference Pose";
        case EAnimTaskType::SampleClip:         return "Sample Clip";
        case EAnimTaskType::Blend:              return "Blend";
        case EAnimTaskType::BlendMasked:        return "Layered Blend";
        case EAnimTaskType::MakeAdditive:       return "Make Additive";
        case EAnimTaskType::ApplyAdditive:      return "Apply Additive";
        case EAnimTaskType::Inertialize:        return "Inertialize";
        case EAnimTaskType::DeadBlend:          return "Dead Blend";
        case EAnimTaskType::SavePoseSnapshot:   return "Save Snapshot";
        case EAnimTaskType::LoadPoseSnapshot:   return "Pose Snapshot";
        case EAnimTaskType::FABRIK:             return "FABRIK";
        case EAnimTaskType::LookAt:             return "Look At";
        case EAnimTaskType::FootIK:             return "Foot IK";
        case EAnimTaskType::TranslateBone:      return "Translate Bone";
        case EAnimTaskType::SpringChain:        return "Spring Chain";
        case EAnimTaskType::CopyBone:           return "Copy Bone";
        case EAnimTaskType::BoneTransform:      return "Bone Transform";
        case EAnimTaskType::TwoBoneIK:          return "Two Bone IK";
        }
        return "Unknown";
    }

    // Pose sources green, blends blue, additive violet, state machines amber, bone ops teal.
    ImVec4 TaskTypeColor(EAnimTaskType Type)
    {
        switch (Type)
        {
        case EAnimTaskType::ReferencePose:      return ImVec4(0.56f, 0.59f, 0.64f, 1.0f);
        case EAnimTaskType::SampleClip:         return ImVec4(0.38f, 0.76f, 0.47f, 1.0f);
        case EAnimTaskType::Blend:
        case EAnimTaskType::BlendMasked:        return ImVec4(0.36f, 0.62f, 0.92f, 1.0f);
        case EAnimTaskType::MakeAdditive:
        case EAnimTaskType::ApplyAdditive:      return ImVec4(0.70f, 0.52f, 0.90f, 1.0f);
        case EAnimTaskType::Inertialize:
        case EAnimTaskType::DeadBlend:          return ImVec4(0.93f, 0.68f, 0.33f, 1.0f);
        case EAnimTaskType::BoneTransform:
        case EAnimTaskType::TwoBoneIK:
        case EAnimTaskType::FABRIK:
        case EAnimTaskType::LookAt:
        case EAnimTaskType::FootIK:
        case EAnimTaskType::TranslateBone:
        case EAnimTaskType::SpringChain:
        case EAnimTaskType::CopyBone:           return ImVec4(0.40f, 0.80f, 0.80f, 1.0f);

        case EAnimTaskType::SavePoseSnapshot:
        case EAnimTaskType::LoadPoseSnapshot:   return ImVec4(0.56f, 0.72f, 0.50f, 1.0f);
        }
        return ImVec4(0.60f, 0.60f, 0.60f, 1.0f);
    }

    FString BuildTaskDetail(const FAnimTaskDebugEntry& Entry)
    {
        switch (Entry.Type)
        {
        case EAnimTaskType::SampleClip:
            // Time first, since it is the per-frame liveness signal and long clip names get ellipsized.
            return Format("t={:.3f}s   {}", Entry.Time,
                          Entry.ClipName.IsNone() ? "<no clip>" : *Entry.ClipName);

        case EAnimTaskType::BlendMasked:
            return Format("alpha {:.2f}   mask {}/{} bones",
                          Entry.Alpha, Entry.MaskWeightedBones, Entry.MaskTotalBones);

        case EAnimTaskType::Blend:
        case EAnimTaskType::ApplyAdditive:
        case EAnimTaskType::BoneTransform:
        case EAnimTaskType::TwoBoneIK:
        case EAnimTaskType::FABRIK:
        case EAnimTaskType::LookAt:
        case EAnimTaskType::FootIK:
        case EAnimTaskType::TranslateBone:
        case EAnimTaskType::SpringChain:
        case EAnimTaskType::CopyBone:
            return Format("alpha {:.2f}", Entry.Alpha);

        case EAnimTaskType::Inertialize:
            return Format("inertialization t={:.3f}s", Entry.Time);

        case EAnimTaskType::DeadBlend:
            return Format("dead blend t={:.3f}s", Entry.Time);

        case EAnimTaskType::MakeAdditive:
            return FString("relative to bind pose");

        case EAnimTaskType::ReferencePose:
            return FString("skeleton bind pose");

        case EAnimTaskType::SavePoseSnapshot:
        case EAnimTaskType::LoadPoseSnapshot:
            break;
        }
        return FString();
    }

    // Measured with the drawing font, so boxes stay clean at any zoom instead of clipping mid-glyph.
    FString FitText(ImFont* Font, float FontSize, const char* Text, float MaxWidth)
    {
        if (Text == nullptr || Text[0] == '\0')
        {
            return FString();
        }
        if (Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Text).x <= MaxWidth)
        {
            return FString(Text);
        }

        const char* Ellipsis = "...";
        const float Budget = MaxWidth - Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Ellipsis).x;
        if (Budget <= 0.0f)
        {
            return FString(Ellipsis);
        }

        FString Result(Text);
        while (!Result.IsEmpty() &&
               Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, *Result).x > Budget)
        {
            Result.LeftChopInline(1);
        }
        Result += Ellipsis;
        return Result;
    }

    FString BuildDepText(const FAnimTaskDebugEntry& Entry)
    {
        if (Entry.DepA < 0 && Entry.DepB < 0)
        {
            return FString("none (source task)");
        }
        if (Entry.DepB < 0)
        {
            return Format("task {}", (int32)Entry.DepA);
        }
        return Format("task {}, task {}", (int32)Entry.DepA, (int32)Entry.DepB);
    }

    const char* WorldTypeLabel(EWorldType Type)
    {
        switch (Type)
        {
        case EWorldType::Game:       return "Game";
        case EWorldType::Simulation: return "Sim";
        case EWorldType::Editor:     return "Editor";
        default:                     return "World";
        }
    }
}

namespace Lumina
{
    FAnimationGraphEditorTool::FAnimationGraphEditorTool(IEditorToolContext* Context, CObject* InAsset)
        : FAssetEditorTool(Context, *InAsset->GetName(), InAsset, NewObject<CWorld>().Get())
        , NodeGraph(nullptr)
    {
    }

    void FAnimationGraphEditorTool::OnInitialize()
    {
        FAssetEditorTool::OnInitialize();

        PropertyContext.Provide(&SkeletonCtx);
        PropertyContext.Provide(&AnimGraphCtx);
        PropertyContext.Provide(&StateMachineCtx);
        GetPropertyTable()->SetContext(&PropertyContext);

        CreateToolWindow(AnimationGraphEditorToolInternal::AnimationGraphWindowName, [this](bool)
        {
            DrawGraphWindow();
        });

        CreateToolWindow(AnimationGraphEditorToolInternal::GraphPropertiesWindowName, [this](bool)
        {
            DrawPropertiesWindow();
        });

        CreateToolWindow(AnimationGraphEditorToolInternal::GraphParametersWindowName, [this](bool)
        {
            DrawParametersWindow();
        });

        CreateToolWindow(AnimationGraphEditorToolInternal::GraphTasksWindowName, [this](bool)
        {
            DrawTaskGraphWindow();
        });

        CreateToolWindow(AnimationGraphEditorToolInternal::GraphClipsWindowName, [this](bool)
        {
            DrawClipBrowserWindow();
        });

        NodeGraph = AnimGraphOps::FindOrCreateGraph(Cast<CAnimationGraph>(Asset.Get()));

        // Duplicating a state used to hand the copy the original's sub-graph; this splits those apart.
        THashSet<CEdNodeGraph*> VisitedGraphs;
        VisitedGraphs.Add(NodeGraph.Get());
        if (const uint32 Repaired = NodeGraph->UnaliasSubGraphs(VisitedGraphs))
        {
            Asset->GetPackage()->MarkDirty();
            ImGuiX::Notifications::NotifyWarning("Gave {0} duplicated node(s) their own sub-graph. Save to keep the split.", Repaired);
        }

        GetPropertyTable()->SetPostEditCallback([this](const FPropertyChangedEvent&)
        {
            if (Asset.IsValid())
            {
                Asset->GetPackage()->MarkDirty();
            }

            // A clip swap or a transition condition changes the compiled graph as much as rewiring does.
            if (NodeGraph != nullptr)
            {
                NodeGraph->NotifyContentChanged();
            }
        });

        // Any registry change can add, remove or rename a clip, so the browser relists on the next draw.
        RegistryUpdatedHandle = FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddLambda([this]
        {
            bClipCacheStale = true;
        });

        EnterGraph(NodeGraph.Get(), "Animation Graph");

        // Seeds the runtime asset so the preview viewport has something to evaluate on the first frame.
        Compile(false);
    }

    void FAnimationGraphEditorTool::OnDeinitialize(const FUpdateContext&)
    {
        FAssetRegistry::Get().GetOnAssetRegistryUpdated().Remove(RegistryUpdatedHandle);

        // Never leave the runtime capture pointing at a component this tool no longer watches.
        Anim::DisarmTaskCapture();

        // Covers the top graph plus any nested state machine or blend-tree canvas that was opened.
        for (CEdNodeGraph* Graph : InitializedGraphs)
        {
            if (CAnimationGraphNodeGraph* BlendTree = Cast<CAnimationGraphNodeGraph>(Graph))
            {
                BlendTree->SetDebugView(nullptr);
            }
            if (Graph != nullptr)
            {
                Graph->Shutdown();
            }
        }
        InitializedGraphs.Reset();
        GraphStack.Reset();
        NavForwardStack.Reset();
        NodeGraph = nullptr;
    }

    void FAnimationGraphEditorTool::OnPostUndoRedo()
    {
        FAssetEditorTool::OnPostUndoRedo();

        // An undo can take away the node whose sub-graph is open, which leaves the canvas showing an orphan.
        for (int32 Level = 1; Level < GraphStack.Num(); ++Level)
        {
            const CEdNodeGraph* Parent = GraphStack[Level - 1].Graph;
            const bool bReachable = Parent != nullptr && Algo::AnyOf(Parent->Nodes, [&](const TStrongObjectPtr<CEdGraphNode>& Node)
            {
                return Node.IsValid() && Node->GetEnterableSubGraph() == GraphStack[Level].Graph;
            });

            if (!bReachable)
            {
                GraphStack.SetNum(Level);
                NavForwardStack.Reset();
                break;
            }
        }

        // A restore can resize a transition's conditions under its inline table, so those rebuild on the next draw.
        TransitionTables.Reset();

        // Removed nodes report through the pre-delete callback, but a transition undone away does not.
        const CAnimStateMachineGraph* SMGraph = GraphStack.IsEmpty() ? nullptr : Cast<CAnimStateMachineGraph>(GraphStack.Last().Graph);
        if (SelectedTransition != nullptr && (SMGraph == nullptr || !Algo::AnyOf(SMGraph->GetTransitions(), [this](const TStrongObjectPtr<CAnimStateTransition>& Transition) { return Transition.Get() == SelectedTransition; })))
        {
            ClearGraphSelection();
        }
    }

    void FAnimationGraphEditorTool::WireGraphCallbacks(CEdNodeGraph* Graph)
    {
        Graph->SetNodeSelectedCallback([this](CEdGraphNode* Node)
        {
            if (Node != nullptr)
            {
                if (Node != SelectedNode || SelectedTransition != nullptr)
                {
                    SelectedNode = Node;
                    SelectedTransition = nullptr;
                    GetPropertyTable()->SetObject(Node, Node->GetClass());
                }
            }
            else if (SelectedNode != nullptr)
            {
                SelectedNode = nullptr;
                // A transition may be reselected later this frame by the link callback, so only then fall back.
                if (SelectedTransition == nullptr)
                {
                    GetPropertyTable()->SetObject(Asset.Get(), Asset->GetClass());
                }
            }
        });

        Graph->SetPreNodeDeletedCallback([this](const CEdGraphNode* Node)
        {
            // A deleted node takes its sub-graph with it, which forward history may still point at.
            NavForwardStack.Reset();

            // Deleting a State node drops its transitions, so clear the inspected one rather than dangle.
            if (Node == SelectedNode || SelectedTransition != nullptr)
            {
                SelectedNode = nullptr;
                SelectedTransition = nullptr;
                GetPropertyTable()->SetObject(Asset.Get(), Asset->GetClass());
            }
        });

        Graph->SetNodeDoubleClickedCallback([this](CEdGraphNode* Node)
        {
            if (Node == nullptr)
            {
                return;
            }
            if (CEdNodeGraph* SubGraph = Node->GetEnterableSubGraph())
            {
                EnterGraph(SubGraph, Node->GetNodeTitleText());
            }
        });

        Graph->SetLinkSelectedCallback([this](FEdNodeGraphPin* PinA, FEdNodeGraphPin* PinB)
        {
            // No single link selected -> drop a previously inspected transition.
            if (PinA == nullptr || PinB == nullptr)
            {
                if (SelectedTransition != nullptr)
                {
                    SelectedTransition = nullptr;
                    GetPropertyTable()->SetObject(Asset.Get(), Asset->GetClass());
                }
                return;
            }

            // Links arrive as input pin then connected output pin, but stay order agnostic anyway.
            FEdNodeGraphPin* InPin  = PinA->bInputPin ? PinA : PinB;
            FEdNodeGraphPin* OutPin = PinA->bInputPin ? PinB : PinA;

            CEdGraphNode* ToNode   = InPin->GetOwningNode();
            CEdGraphNode* FromNode = OutPin->GetOwningNode();

            const bool bTransitionTarget = ToNode != nullptr &&
                (ToNode->IsA<CAnimGraphNode_State>() || ToNode->IsA<CAnimGraphNode_StateConduit>());
            const bool bTransitionSource = FromNode != nullptr &&
                (FromNode->IsA<CAnimGraphNode_State>() || FromNode->IsA<CAnimGraphNode_StateAny>() ||
                 FromNode->IsA<CAnimGraphNode_StateAlias>() || FromNode->IsA<CAnimGraphNode_StateConduit>());

            if (!bTransitionTarget || !bTransitionSource)
            {
                // Not a transition wire, such as the Entry link, so leave it as-is.
                return;
            }

            CAnimStateMachineGraph* SMGraph = GraphStack.IsEmpty()
                ? nullptr
                : Cast<CAnimStateMachineGraph>(GraphStack.Last().Graph);
            if (SMGraph == nullptr)
            {
                return;
            }

            CAnimStateTransition* Transition = SMGraph->FindTransition(FromNode->GetNodeID(), ToNode->GetNodeID());
            if (Transition != nullptr && Transition != SelectedTransition)
            {
                SelectedTransition = Transition;
                SelectedNode = nullptr;
                GetPropertyTable()->SetObject(Transition, Transition->GetClass());
            }
        });
    }

    void FAnimationGraphEditorTool::EnsureGraphReady(CEdNodeGraph* Graph)
    {
        if (Graph == nullptr || InitializedGraphs.Contains(Graph))
        {
            return;
        }
        InitializedGraphs.Add(Graph);
        Graph->Initialize();
        Graph->SetTransactionManager(&GetTransactionManager());
        WireGraphCallbacks(Graph);
    }

    void FAnimationGraphEditorTool::EnterGraph(CEdNodeGraph* Graph, const FString& Label)
    {
        if (Graph == nullptr)
        {
            return;
        }

        EnsureGraphReady(Graph);
        GraphStack.Emplace(Graph, Label);

        // Descending somewhere new is what abandons the levels forward was going to retrace.
        NavForwardStack.Reset();

        ClearGraphSelection();
    }

    void FAnimationGraphEditorTool::PopToLevel(int32 Index)
    {
        if (Index < 0 || Index >= GraphStack.Num() - 1)
        {
            return;
        }

        // Deepest first, so the next forward step lands on the level just below Index.
        for (int32 i = GraphStack.Num() - 1; i > Index; --i)
        {
            NavForwardStack.Add(GraphStack[i]);
        }
        GraphStack.SetNum(Index + 1);

        ClearGraphSelection();
    }

    void FAnimationGraphEditorTool::NavigateBack()
    {
        if (GraphStack.Num() < 2)
        {
            return;
        }

        NavForwardStack.Add(GraphStack.Last());
        GraphStack.Pop();

        ClearGraphSelection();
    }

    void FAnimationGraphEditorTool::NavigateForward()
    {
        if (NavForwardStack.IsEmpty())
        {
            return;
        }

        FGraphStackEntry Entry = NavForwardStack.Last();
        NavForwardStack.Pop();

        EnsureGraphReady(Entry.Graph);
        GraphStack.Add(Move(Entry));

        ClearGraphSelection();
    }

    void FAnimationGraphEditorTool::ClearGraphSelection()
    {
        // Cached transition tables are tied to the canvas being left and would dangle.
        SelectedNode = nullptr;
        SelectedTransition = nullptr;
        TransitionTables.Reset();
        GetPropertyTable()->SetObject(Asset.Get(), Asset->GetClass());
    }

    void FAnimationGraphEditorTool::SetupWorldForTool()
    {
        FEditorTool::SetupWorldForTool();
        World->GetRenderSettings().bDrawBillboards = false;

        CreateFloorPlane();

        DirectionalLightEntity = World->ConstructEntity("Directional Light");
        World->EmplaceComponent<SDirectionalLightComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SEnvironmentComponent>(DirectionalLightEntity);
        World->EmplaceComponent<SSkyLightComponent>(DirectionalLightEntity);

        CameraState.Speed = 5.0f;

        // SyncPreviewMesh handles both a configured asset and a fresh graph, and re-runs every frame.
        SyncPreviewMesh();
    }

    void FAnimationGraphEditorTool::SyncPreviewMesh()
    {
        if (!World.IsValid())
        {
            return;
        }

        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        CSkeletalMesh* PreviewMesh = (Graph != nullptr && Graph->Skeleton.IsValid())
            ? PreviewMeshSelection.Resolve(Graph->Skeleton.Get())
            : nullptr;
        const bool bHasPreview = PreviewMesh != nullptr;

        bool bMeshEntityValid = MeshEntity != ECS::NullEntity && World->IsValidEntity(MeshEntity);

        // Skeleton cleared while the tool is open -> tear the preview down.
        if (!bHasPreview)
        {
            if (bMeshEntityValid)
            {
                World->DestroyEntity(MeshEntity);
            }
            MeshEntity = ECS::NullEntity;
            return;
        }

        // The scene claims a primitive's bone range only when it is new, so a swapped mesh needs a fresh entity.
        if (bMeshEntityValid && World->GetComponent<SSkeletalMeshComponent>(MeshEntity).SkeletalMesh.Get() != PreviewMesh)
        {
            World->DestroyEntity(MeshEntity);
            MeshEntity = ECS::NullEntity;
            bMeshEntityValid = false;
        }

        if (!bMeshEntityValid)
        {
            MeshEntity = World->ConstructEntity("Preview Mesh");
            World->EmplaceComponent<SSkeletalMeshComponent>(MeshEntity).SetSkeletalMesh(PreviewMesh);
            World->EmplaceComponent<SAnimationGraphComponent>(MeshEntity).Graph = Graph;

            const STransformComponent& MeshTransform   = World->GetComponent<ECS::Read<STransformComponent>>(MeshEntity);
            STransformComponent& EditorTransform = World->GetComponent<STransformComponent>(EditorEntity);

            FQuat Rotation = Math::FindLookAtRotation(MeshTransform.GetLocation() + FVector3(0.0f, 0.85f, 0.0f), EditorTransform.GetLocation());
            EditorTransform.SetRotation(Rotation);
            return;
        }

        SAnimationGraphComponent& GraphComp = World->GetComponent<SAnimationGraphComponent>(MeshEntity);
        if (GraphComp.Graph.Get() != Graph)
        {
            GraphComp.Graph = Graph;
        }

    }

    void FAnimationGraphEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        FAssetEditorTool::Update(UpdateContext);

        // The skeleton is often assigned after the tool is open, so pick it up here too.
        SyncPreviewMesh();

        // Keeps the runtime bytecode in sync so edits resolve in the viewport without a manual compile.
        if (bAutoCompile && NeedsCompile())
        {
            Compile(false);
        }

        FVector3 Target;
        bool bEditable = false;
        if (ReadViewportTarget(Target, bEditable))
        {
            const FVector4 Color = bEditable ? FVector4(0.30f, 0.92f, 0.70f, 1.0f) : FVector4(0.6f, 0.6f, 0.6f, 1.0f);
            World->GetDebugInterface()->DrawSphere(Target, 0.03f, Color, 2.5f, false);
        }
    }

    bool FAnimationGraphEditorTool::ReadViewportTarget(FVector3& OutWorldPoint, bool& bOutEditable) const
    {
        const CAnimGraphNode* Node = Cast<CAnimGraphNode>(SelectedNode);
        FAnimGraphPin* X = nullptr;
        FAnimGraphPin* Y = nullptr;
        FAnimGraphPin* Z = nullptr;
        if (Node == nullptr || !World.IsValid() || !World->IsValidEntity(MeshEntity) || !Node->GetViewportTargetPins(X, Y, Z))
        {
            return false;
        }

        const FAnimGraphDebugView* View = DebugView.bLive ? &DebugView : nullptr;
        const FVector3 Local(Node->ReadValueInput(X, View), Node->ReadValueInput(Y, View), Node->ReadValueInput(Z, View));
        OutWorldPoint = FVector3(World->GetEntityTransform(MeshEntity).GetMatrix() * FVector4(Local, 1.0f));
        bOutEditable  = !X->HasConnection() && !Y->HasConnection() && !Z->HasConnection();
        return true;
    }

    void FAnimationGraphEditorTool::DrawViewportOverlayElements(const FUpdateContext& UpdateContext, ImTextureRef ViewportTexture, ImVec2 ViewportSize)
    {
        FAssetEditorTool::DrawViewportOverlayElements(UpdateContext, ViewportTexture, ViewportSize);

        FVector3 Target;
        bool bEditable = false;
        SCameraComponent* Camera = World.IsValid() ? World->GetCamera()->GetActiveCamera() : nullptr;
        if (Camera == nullptr || !ReadViewportTarget(Target, bEditable))
        {
            ShapeHandles::CloseOpenDragTransaction(*this, TargetHandleState);
            return;
        }

        FMatrix4 Projection = Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;

        DrawViewportLabel(Projection * Camera->GetViewMatrix(), ViewportScreenMin, ViewportSize, Target,
                          bEditable ? "IK Target" : "IK Target (driven)", IM_COL32(76, 235, 178, 255));

        FShapeHandleFrame Frame;
        Frame.World            = World.Get();
        Frame.ViewMatrix       = Camera->GetViewMatrix();
        Frame.Projection       = Projection;
        Frame.ViewportOrigin   = ViewportScreenMin;
        Frame.ViewportSize     = ViewportSize;
        Frame.GizmoOp          = ImGuizmo::TRANSLATE;
        Frame.bViewportHovered = bViewportHovered;
        Frame.bSuppressClicks  = ShouldSuppressViewportClickInput();
        Frame.bHasGizmoTarget  = bEditable;
        TickShapeHandles(*this, TargetHandleState, Frame);
    }

    FMatrix4 FAnimationGraphEditorTool::GetGizmoMatrix()
    {
        FVector3 Target(0.0f);
        bool bEditable = false;
        ReadViewportTarget(Target, bEditable);
        return Math::Translate(FMatrix4(1.0f), Target);
    }

    void FAnimationGraphEditorTool::ApplyGizmoMatrix(const FMatrix4& Matrix)
    {
        CAnimGraphNode* Node = Cast<CAnimGraphNode>(SelectedNode);
        FAnimGraphPin* X = nullptr;
        FAnimGraphPin* Y = nullptr;
        FAnimGraphPin* Z = nullptr;
        if (Node == nullptr || !World->IsValidEntity(MeshEntity) || !Node->GetViewportTargetPins(X, Y, Z))
        {
            return;
        }

        const FVector3 Local = FVector3(Math::Inverse(World->GetEntityTransform(MeshEntity).GetMatrix()) * Matrix[3]);
        Node->SetValuePinDefault(X, Local.x);
        Node->SetValuePinDefault(Y, Local.y);
        Node->SetValuePinDefault(Z, Local.z);

        // The content version is what auto-compile and the canvas undo step both key on.
        if (CEdNodeGraph* Graph = Node->GetOwningGraph())
        {
            Graph->NotifyContentChanged();
        }
    }

    void FAnimationGraphEditorTool::EndShapeTransaction()
    {
        if (CPackage* Package = Asset->GetPackage())
        {
            Package->MarkDirty();
        }
    }

    void FAnimationGraphEditorTool::DrawToolMenu(const FUpdateContext&)
    {
        if (ImGui::MenuItem(LE_ICON_COG " Compile"))
        {
            Compile();
        }

        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        PreviewMeshSelection.DrawMenu(Graph != nullptr ? Graph->Skeleton.Get() : nullptr);
    }

    void FAnimationGraphEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2&) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);

        ImGuiID leftDockID = 0, rightDockID = 0, bottomDockID = 0;

        // Properties on the right, with the preview viewport above the node canvas on the left.
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Right, 0.25f, &rightDockID, &leftDockID);
        ImGui::DockBuilderSplitNode(leftDockID, ImGuiDir_Up, 0.45f, &leftDockID, &bottomDockID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName(ViewportWindowName),            leftDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AnimationGraphEditorToolInternal::AnimationGraphWindowName),      bottomDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AnimationGraphEditorToolInternal::GraphPropertiesWindowName),     rightDockID);
        // Parameters share the right pane, tabbed behind Properties.
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AnimationGraphEditorToolInternal::GraphParametersWindowName),     rightDockID);
        // Task Graph tabs sit behind the node canvas, in the same what-is-this-graph-doing workspace.
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AnimationGraphEditorToolInternal::GraphTasksWindowName),          bottomDockID);
        // Clips sit with the other pickers on the right so they can be dragged onto the canvas.
        ImGui::DockBuilderDockWindow(*GetToolWindowName(AnimationGraphEditorToolInternal::GraphClipsWindowName),          rightDockID);
    }

    void FAnimationGraphEditorTool::DrawBreadcrumbBar()
    {
        for (int32 i = 0; i < GraphStack.Num(); ++i)
        {
            if (i > 0)
            {
                ImGui::SameLine(0.0f, 4.0f);
                ImGui::TextUnformatted(">");
                ImGui::SameLine(0.0f, 4.0f);
            }

            const bool bIsCurrent = (i == GraphStack.Num() - 1);

            // Nesting repeats labels, and a button IDs off its label.
            ImGui::PushID(i);
            ImGui::BeginDisabled(bIsCurrent);
            if (ImGui::Button(*GraphStack[i].Label))
            {
                PopToLevel(i);
            }
            ImGui::EndDisabled();
            ImGui::PopID();
        }

        ImGui::Separator();
    }

    void FAnimationGraphEditorTool::DrawGraphWindow()
    {
        DrawBreadcrumbBar();

        UpdateDebugOverlay();

        // Thumb buttons, which GLFW reports as 3 and 4. Hovered, not focused, so no click-in first.
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
        {
            if (ImGui::IsMouseClicked(3))
            {
                NavigateBack();
            }
            else if (ImGui::IsMouseClicked(4))
            {
                NavigateForward();
            }
        }

        if (!GraphStack.IsEmpty() && GraphStack.Last().Graph != nullptr)
        {
            const ImVec2 CanvasMin = ImGui::GetCursorScreenPos();
            const ImVec2 CanvasSize = ImGui::GetContentRegionAvail();
            GraphCanvasCenter = ImVec2(CanvasMin.x + CanvasSize.x * 0.5f, CanvasMin.y + CanvasSize.y * 0.5f);

            GraphStack.Last().Graph->DrawGraph();

            // The node editor consumes the region, so the target covers the whole window rect instead.
            if (ImGui::BeginDragDropTargetCustom(ImGui::GetCurrentWindow()->Rect(), ImGui::GetCurrentWindow()->ID))
            {
                if (CAnimation* DroppedClip = DragDrop::AcceptAsset<CAnimation>())
                {
                    SpawnClipPlayerNode(DroppedClip, ImGui::GetMousePos());
                }
                else if (CBlendSpace* DroppedBlendSpace = DragDrop::AcceptAsset<CBlendSpace>())
                {
                    SpawnBlendSpaceNode(DroppedBlendSpace, ImGui::GetMousePos());
                }
                ImGui::EndDragDropTarget();
            }
        }
    }

    void FAnimationGraphEditorTool::DrawPreviewControls()
    {
        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        if (Graph == nullptr)
        {
            return;
        }

        if (!Graph->Skeleton.IsValid())
        {
            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.35f, 1.0f),
                "No skeleton assigned -- set one on the graph asset to see a preview mesh.");
        }
        else if (PreviewMeshSelection.Resolve(Graph->Skeleton.Get()) == nullptr)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.65f, 0.35f, 1.0f),
                "No preview mesh. Pick one from the Preview Mesh menu.");
        }
    }

    void FAnimationGraphEditorTool::DrawPropertiesWindow()
    {
        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());

        SkeletonCtx.Skeleton = (Graph != nullptr && Graph->Skeleton.IsValid()) ? Graph->Skeleton->GetSkeletonResource() : nullptr;
        AnimGraphCtx.Graph = Graph;

        // The canvas in view, so a State Alias lists the states it can name.
        StateMachineCtx.Graph = GraphStack.IsEmpty() ? nullptr : Cast<CAnimStateMachineGraph>(GraphStack.Last().Graph);

        if (ImGui::Button(LE_ICON_COG " Compile"))
        {
            Compile();
        }

        ImGui::SameLine();
        ImGui::Checkbox("Auto Compile", &bAutoCompile);

        ImGui::SameLine();
        ImGui::Checkbox("Debug", &bDebugEnabled);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::TextTooltip_Internal("Animate flow, show live pin values, and highlight the active state from the selected target");
        }

        if (bDebugEnabled)
        {
            DrawDebugTargetCombo();
        }

        ImGui::SameLine();
        ImGui::Checkbox("Crowd View", &DebugView.Crowd.bShow);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::TextTooltip_Internal("Mark the nodes distant crowd characters skip. Beyond the world's GPU Crowd Min Distance they run this graph's crowd plan, posed on the GPU.");
        }

        ImGui::SameLine();
        if (bHasCompilationErrors)
        {
            ImGui::TextColored(ImVec4(0.95f, 0.35f, 0.35f, 1.0f), "Compile failed");
        }
        else if (!CompilationLog.IsEmpty())
        {
            ImGui::TextColored(ImVec4(0.40f, 0.85f, 0.45f, 1.0f), "Compiled");
        }

        if (DebugView.Crowd.bShow && Graph != nullptr)
        {
            DrawCrowdStatus(*Graph);
        }

        ImGui::Separator();

        DrawPreviewControls();

        ImGui::Separator();

        // On the state machine canvas a transition is edited by selecting its arrow, which needs a nudge.
        if (SelectedNode == nullptr && SelectedTransition == nullptr &&
            !GraphStack.IsEmpty() && Cast<CAnimStateMachineGraph>(GraphStack.Last().Graph) != nullptr)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextWrapped("Click a transition's condition badge to edit it here. Drag from a State's right band "
                "onto another State's left band to add one. Click a State to rename it, double-click to edit its "
                "blend tree, and right-click the canvas to add a State or an Any State source.");
            ImGui::PopStyleColor();
            ImGui::Separator();
        }

        GetPropertyTable()->DrawTree();

        // Inline-listing the outgoing transitions saves clicking each wire to edit its condition.
        if (CAnimGraphNode_State* StateNode = Cast<CAnimGraphNode_State>(SelectedNode))
        {
            DrawOutgoingTransitionsForState(StateNode);
        }

        if (SelectedTransition != nullptr)
        {
            DrawTransitionBlend(SelectedTransition);
        }

        if (!CompilationLog.IsEmpty())
        {
            ImGui::Separator();
            ImGui::TextUnformatted(*CompilationLog);
        }
    }

    void FAnimationGraphEditorTool::DrawOutgoingTransitionsForState(CAnimGraphNode_State* State)
    {
        if (State == nullptr || GraphStack.IsEmpty())
        {
            return;
        }

        CAnimStateMachineGraph* SMGraph = Cast<CAnimStateMachineGraph>(GraphStack.Last().Graph);
        if (SMGraph == nullptr)
        {
            return;
        }

        TVector<CAnimStateTransition*> Outgoing;
        SMGraph->GetOutgoingTransitions(State->GetNodeID(), Outgoing);

        // Only evict entries for transitions gone from the whole graph, not just this state's outgoing set, since the map is shared across all states.
        const TVector<TStrongObjectPtr<CAnimStateTransition>>& AllTransitions = SMGraph->GetTransitions();
        for (auto It = TransitionTables.begin(); It != TransitionTables.end(); )
        {
            const bool bAlive = Algo::Contains(AllTransitions, It->Key, [](const TStrongObjectPtr<CAnimStateTransition>& Transition) { return Transition.Get(); });
            if (!bAlive)
            {
                It = TransitionTables.Remove(It);
            }
            else
            {
                ++It;
            }
        }

        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
        ImGui::SeparatorText(LE_ICON_ARROW_RIGHT_BOLD " Outgoing Transitions");
        ImGui::PopStyleColor();

        if (Outgoing.IsEmpty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextWrapped("None. Drag from this State's right edge onto another State to add one.");
            ImGui::PopStyleColor();
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
        ImGui::TextWrapped("Tested top to bottom while this state is active; the first passing condition wins. "
                           "Reorder with Priority.");
        ImGui::PopStyleColor();

        for (int32 Index = 0; Index < Outgoing.Num(); ++Index)
        {
            CAnimStateTransition* Transition = Outgoing[Index];
            ImGui::PushID(Transition);

            const FString ToLabel = SMGraph->GetEndpointLabel(Transition->ToStateNodeID);
            const FString Header = FString(LE_ICON_ARROW_RIGHT_BOLD " ") + ToLabel;

            ImGui::SetNextItemOpen(true, ImGuiCond_Once);
            const bool bOpen = ImGui::CollapsingHeader(*Header);

            // Condition and blend length are the two things worth scanning without expanding every entry.
            ImGui::SameLine();
            ImGui::TextColored(Transition->Conditions.IsEmpty() ? EditorColors::Warning() : EditorColors::TextDim(),
                               "   %s", *Transition->GetConditionText());
            ImGui::SameLine();
            ImGui::TextColored(EditorColors::TextMuted(), "   %.2fs", Transition->BlendDuration);

            if (bOpen)
            {
                auto It = TransitionTables.Find(Transition);
                if (It == nullptr)
                {
                    TUniquePtr<FPropertyTable> NewTable = MakeUnique<FPropertyTable>(Transition);
                    NewTable->SetContext(&PropertyContext);

                    // A transition edit changes what the machine compiles to, like any other edit on this canvas.
                    NewTable->SetPostEditCallback([this](const FPropertyChangedEvent&)
                    {
                        NotifyAssetDataChanged();
                        if (!GraphStack.IsEmpty() && GraphStack.Last().Graph != nullptr)
                        {
                            GraphStack.Last().Graph->NotifyContentChanged();
                        }
                    });
                    WirePropertyTableUndo(*NewTable);
                    It = &TransitionTables.FindOrAdd(Transition, Move(NewTable));
                }
                (*It)->DrawTree();
            }

            ImGui::PopID();
        }
    }

    void FAnimationGraphEditorTool::DrawParametersWindow()
    {
        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        if (Graph == nullptr)
        {
            return;
        }

        DrawParameters(Graph);
        DrawLiveCurveValues(Graph);
    }

    void FAnimationGraphEditorTool::DrawLiveCurveValues(CAnimationGraph* Graph)
    {
        if (Graph->CurveNames.IsEmpty())
        {
            return;
        }

        ImGui::Spacing();
        if (!ImGui::CollapsingHeader(LE_ICON_CHART_BELL_CURVE " Curves", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        for (const FName& Name : Graph->CurveNames)
        {
            auto It = CurveHistories.Find(Name);
            if (It == nullptr || It->IsEmpty())
            {
                ImGui::TextDisabled("%s", *Name);
                continue;
            }

            ImGui::TextUnformatted(*Name);
            AnimDebugDraw::Plot((*It), ImVec2(ImGui::GetContentRegionAvail().x, 46.0f), EditorColors::U32(EditorColors::Accent()));
            ImGui::Spacing();
        }
    }

    bool FAnimationGraphEditorTool::NeedsCompile() const
    {
        return NodeGraph != nullptr && NodeGraph->NeedsCompile();
    }

    void FAnimationGraphEditorTool::Compile(bool bMarkPackageDirty)
    {
        CompilationLog.Reset();
        bHasCompilationErrors = false;

        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        if (Graph == nullptr || NodeGraph == nullptr)
        {
            return;
        }

        // Stamped before the early-outs below so a failing compile does not re-run every frame.
        NodeGraph->MarkCompiled();

        FAnimationGraphCompiler Compiler;
        AnimGraphOps::Compile(Graph, NodeGraph.Get(), Compiler);

        // Non-fatal diagnostics first, so they show whether or not the compile also produced errors.
        for (const EdNodeGraph::FError& Warning : Compiler.GetWarnings())
        {
            CompilationLog += "WARNING - [" + Warning.Name + "]: " + Warning.Description + "\n";
        }

        if (Compiler.HasErrors())
        {
            bHasCompilationErrors = true;
            for (const EdNodeGraph::FError& Error : Compiler.GetErrors())
            {
                CompilationLog += "ERROR - [" + Error.Name + "]: " + Error.Description + "\n";
            }
            return;
        }

        // Lets the debug overlay read live VM values back onto the graph, re-run every frame.
        DebugView.PinRegisters = Compiler.GetPinRegisters();
        DebugView.Playheads    = Compiler.GetDebugPlayheads();
        DebugStateNodes        = Compiler.GetDebugStateNodes();
        AnimGraphOps::BuildCrowdView(*Graph, Compiler, DebugView.Crowd);
        AnimGraphOps::CompileDependents(Graph);

        if (bMarkPackageDirty)
        {
            Asset->GetPackage()->MarkDirty();
        }

        CompilationLog += "Animation graph compiled successfully.\n";
    }

    void FAnimationGraphEditorTool::DrawCrowdStatus(const CAnimationGraph& Graph)
    {
        const FAnimGraphCrowdView& Crowd = DebugView.Crowd;
        const FSkeletonResource* Skeleton = Graph.Skeleton.IsValid() ? Graph.Skeleton->GetSkeletonResource() : nullptr;

        const auto Line = [](const ImVec4& Color, const char* Text)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, Color);
            ImGui::TextWrapped("%s", Text);
            ImGui::PopStyleColor();
        };

        if (!Graph.bGpuCrowd)
        {
            Line(EditorColors::TextMuted(), "GPU Crowd is off for this graph, so every character runs the full graph on the CPU. Turn it on under Crowd in the graph's details.");
            return;
        }
        if (Skeleton != nullptr && Skeleton->GetNumBones() > Anim::kMaxGpuPoseBones)
        {
            const FString Text = Format("The skeleton has {} bones and the GPU crowd tier takes at most {}, so characters stay on the CPU.", Skeleton->GetNumBones(), Anim::kMaxGpuPoseBones);
            Line(EditorColors::Warning(), *Text);
            return;
        }

        const FString Summary = Crowd.Skipped.IsEmpty()
            ? Format("Distant characters run every one of the {} nodes.", Crowd.NumNodes)
            : Format("Distant characters skip {} of {} nodes, marked on the canvas.", Crowd.Skipped.Num(), Crowd.NumNodes);
        Line(EditorColors::Success(), *Summary);
        if (!Crowd.Skipped.IsEmpty() && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort) && ImGui::BeginTooltip())
        {
            for (const auto& [Node, Fate] : Crowd.Skipped)
            {
                ImGui::Text("%s", *Node->GetNodeTitleText());
                ImGui::SameLine();
                ImGui::TextColored(EditorColors::TextMuted(), "%s", Fate == EAnimCrowdNodeFate::Bypassed ? "passes its input through" : "feeds only skipped nodes");
            }
            ImGui::EndTooltip();
        }

        for (const CAnimation* Clip : Crowd.CpuClips)
        {
            const FString Text = Format("{} is additive or scales bones, so a distant character playing it runs on the CPU until it stops.", Clip->GetName().ToString());
            Line(EditorColors::Warning(), *Text);
        }
    }

    void FAnimationGraphEditorTool::UpdateDebugOverlay()
    {
        DebugPinValues.Reset();
        DebugActiveNodes.Reset();
        DebugTransition = nullptr;

        CEdNodeGraph* Graph = GraphStack.IsEmpty() ? nullptr : GraphStack.Last().Graph;
        if (Graph == nullptr)
        {
            return;
        }

        CAnimStateMachineGraph* SMGraph = Cast<CAnimStateMachineGraph>(Graph);
        if (SMGraph != nullptr)
        {
            SMGraph->SetDebugTransition(nullptr, 0.0f);
        }

        CWorld* TargetWorld = nullptr;
        ECS::FEntity TargetEntity = ECS::NullEntity;

        const FAnimGraphVMState* VMState = nullptr;
        if (ResolveDebugTarget(TargetWorld, TargetEntity))
        {
            if (SAnimationGraphComponent* Comp = TargetWorld->TryGetComponent<SAnimationGraphComponent>(TargetEntity))
            {
                VMState = &Comp->VMState;
            }
        }

        if (VMState != nullptr)
        {
            const TVector<float>& Slots = VMState->StateSlots;
            for (const FAnimGraphDebugStateNode& Entry : DebugStateNodes)
            {
                if (Entry.CurrentStateSlot < Slots.Num() &&
                    (int32)(Slots[Entry.CurrentStateSlot] + 0.5f) == Entry.StateIndex)
                {
                    DebugActiveNodes.Add(Entry.Node);
                }
            }

            if (SMGraph != nullptr)
            {
                UpdateDebugTransition(SMGraph, *VMState);
            }
        }

        // Node previews and the transition plot read live values whether or not the overlay is on.
        UpdateDebugView(VMState);
        CAnimationGraphNodeGraph* BlendTree = Cast<CAnimationGraphNodeGraph>(Graph);
        if (BlendTree != nullptr)
        {
            BlendTree->SetDebugView(&DebugView);
        }

        if (!bDebugEnabled)
        {
            Graph->ClearDebugContext();
            return;
        }

        if (VMState != nullptr)
        {
            // An input shows its value in its own editor, so only outputs get one beside the pin.
            for (const auto& [Pin, Reg] : DebugView.PinRegisters)
            {
                const FAnimGraphPin* AnimPin = PinCast<FAnimGraphPin>(Pin);
                if (AnimPin != nullptr && !AnimPin->bInputPin && AnimPin->GetPinType() == EAnimPinType::Value && Reg < DebugView.Scalars.Num())
                {
                    DebugPinValues[const_cast<FEdNodeGraphPin*>(Pin)] = Format("{:.2f}", DebugView.Scalars[Reg]);
                }
            }

            if (SMGraph != nullptr && DebugTransition != nullptr)
            {
                SMGraph->SetDebugTransition(DebugTransition, DebugTransitionWeight);
            }

            if (BlendTree != nullptr)
            {
                BlendTree->ComputePoseWeights(DebugView, ResolveDisplayedRootWeight());
            }
        }

        CEdNodeGraph::FGraphDebugContext Context;
        Context.bEnabled    = true;
        Context.PinValues   = &DebugPinValues;
        Context.ActiveNodes = &DebugActiveNodes;
        Graph->SetDebugContext(Context);
    }

    void FAnimationGraphEditorTool::UpdateDebugView(const FAnimGraphVMState* VMState)
    {
        DebugView.bLive = VMState != nullptr;
        DebugView.bShowWeights = bDebugEnabled && VMState != nullptr;
        DebugView.NodeWeights.Reset();
        DebugView.Machines.Reset();
        if (VMState == nullptr)
        {
            return;
        }

        DebugView.Scalars = VMState->ScalarRegisters;

        DebugView.Histories.RemoveAll([this](const auto& Pair) { return !DebugView.PinRegisters.Contains(Pair.Key); });
        for (const auto& [Pin, Reg] : DebugView.PinRegisters)
        {
            const FAnimGraphPin* AnimPin = PinCast<FAnimGraphPin>(Pin);
            if (AnimPin == nullptr || AnimPin->bInputPin || AnimPin->GetPinType() != EAnimPinType::Value || Reg >= DebugView.Scalars.Num())
            {
                continue;
            }

            FAnimValueHistory& History = DebugView.Histories[Pin];
            History.SetCapacity(kAnimValueHistoryLength);
            History.Add(DebugView.Scalars[Reg]);
        }

        if (const CAnimationGraph* AssetGraph = Cast<CAnimationGraph>(Asset.Get()))
        {
            for (int32 Index = 0; Index < AssetGraph->CurveNames.Num() && Index < VMState->CurveValues.Num(); ++Index)
            {
                FAnimValueHistory& History = CurveHistories[AssetGraph->CurveNames[Index]];
                History.SetCapacity(kAnimValueHistoryLength);
                History.Add(VMState->CurveValues[Index]);
            }
        }

        if (!GraphStack.IsEmpty())
        {
            UpdateMachineStatuses(GraphStack.Last().Graph, *VMState);
        }
    }

    void FAnimationGraphEditorTool::UpdateMachineStatuses(CEdNodeGraph* Graph, const FAnimGraphVMState& VMState)
    {
        const TVector<float>& Slots = VMState.StateSlots;
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Graph->Nodes)
        {
            CAnimGraphNode_StateMachine* Machine = Cast<CAnimGraphNode_StateMachine>(NodeRef.Get());
            if (Machine == nullptr)
            {
                continue;
            }

            const CEdNodeGraph* MachineGraph = Machine->GetEnterableSubGraph();
            FAnimMachineStatus Status;
            bool bFound = false;
            for (const FAnimGraphDebugStateNode& Entry : DebugStateNodes)
            {
                const CAnimGraphNode_State* State = Cast<CAnimGraphNode_State>(Entry.Node);
                if (State == nullptr || Entry.Node->GetOwningGraph() != MachineGraph || Entry.CurrentStateSlot >= Slots.Num() || Entry.FromStateSlot >= Slots.Num())
                {
                    continue;
                }

                if ((int32)(Slots[Entry.CurrentStateSlot] + 0.5f) == Entry.StateIndex)
                {
                    Status.Current = State->GetStateLabel();
                    bFound = true;
                }

                // Negative means settled on one state, so nothing is blending.
                if (Slots[Entry.FromStateSlot] >= 0.0f && (int32)(Slots[Entry.FromStateSlot] + 0.5f) == Entry.StateIndex)
                {
                    Status.From = State->GetStateLabel();
                }

                if (Entry.MachineIndex < VMState.Inertializers.Num())
                {
                    const FAnimInertializer& Inert = VMState.Inertializers[Entry.MachineIndex];
                    Status.Blend = Inert.bActive && Inert.Duration > 1e-5f ? Math::Clamp(Inert.Elapsed / Inert.Duration, 0.0f, 1.0f) : 1.0f;
                }
            }

            if (bFound)
            {
                DebugView.Machines[Machine] = Status;
            }
        }
    }

    float FAnimationGraphEditorTool::ResolveDisplayedRootWeight() const
    {
        for (int32 Level = 1; Level < GraphStack.Num(); ++Level)
        {
            for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : GraphStack[Level - 1].Graph->Nodes)
            {
                const CAnimGraphNode_State* State = Cast<CAnimGraphNode_State>(NodeRef.Get());
                if (State != nullptr && State->BlendTree.Get() == GraphStack[Level].Graph && !DebugActiveNodes.Contains(State))
                {
                    return 0.0f;
                }
            }
        }
        return 1.0f;
    }

    void FAnimationGraphEditorTool::DrawTransitionBlend(CAnimStateTransition* Transition)
    {
        ImGui::Spacing();
        ImGui::SeparatorText("Blend");
        const TOptional<float> Elapsed = DebugTransition == Transition ? TOptional<float>(DebugTransitionWeight * Transition->BlendDuration) : TOptional<float>();
        AnimDebugDraw::SeamDecay(Transition->BlendDuration, Elapsed, ImGui::GetContentRegionAvail().x);
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
        ImGui::TextWrapped("The new state plays at full weight from the switch. What eases out is the offset between the two poses, over Blend Duration.");
        ImGui::PopStyleColor();
    }

    void FAnimationGraphEditorTool::UpdateDebugTransition(CAnimStateMachineGraph* SMGraph, const FAnimGraphVMState& VMState)
    {
        // Every entry on this canvas describes the same machine, so the last one seen carries its slots.
        THashMap<int32, CEdGraphNode*> StateNodesByIndex;
        uint16 CurrentSlot  = 0;
        uint16 FromSlot     = 0;
        uint16 MachineIndex = 0;
        bool bFoundMachine  = false;

        for (const FAnimGraphDebugStateNode& Entry : DebugStateNodes)
        {
            if (Entry.Node == nullptr || Entry.Node->GetOwningGraph() != SMGraph)
            {
                continue;
            }

            StateNodesByIndex[Entry.StateIndex] = Entry.Node;
            CurrentSlot   = Entry.CurrentStateSlot;
            FromSlot      = Entry.FromStateSlot;
            MachineIndex  = Entry.MachineIndex;
            bFoundMachine = true;
        }

        const TVector<float>& Slots = VMState.StateSlots;
        if (!bFoundMachine || CurrentSlot >= Slots.Num() || FromSlot >= Slots.Num())
        {
            return;
        }

        // Negative means settled on one state, so nothing is blending.
        if (Slots[FromSlot] < 0.0f)
        {
            return;
        }

        auto FromItr = StateNodesByIndex.Find((int32)(Slots[FromSlot] + 0.5f));
        auto ToItr = StateNodesByIndex.Find((int32)(Slots[CurrentSlot] + 0.5f));
        if (FromItr == nullptr || ToItr == nullptr)
        {
            return;
        }

        const int64 ToNodeID = (*ToItr)->GetNodeID();
        CAnimStateTransition* Active = SMGraph->FindTransition((*FromItr)->GetNodeID(), ToNodeID);
        if (Active == nullptr)
        {
            Active = SMGraph->FindAnyStateTransitionTo(ToNodeID);
        }

        if (Active == nullptr || MachineIndex >= VMState.Inertializers.Num())
        {
            return;
        }

        // An instant transition has no blend to report, so it reads as fully arrived.
        const FAnimInertializer& Inert = VMState.Inertializers[MachineIndex];
        const float Weight = Inert.Duration > 1e-5f ? Inert.Elapsed / Inert.Duration : 1.0f;

        DebugTransition       = Active;
        DebugTransitionWeight = Weight;
    }

    void FAnimationGraphEditorTool::DrawDebugTargetCombo()
    {
        CAnimationGraph* AssetGraph = Cast<CAnimationGraph>(Asset.Get());

        // Resolve the current selection's label; revert to preview if it's gone.
        FString CurrentLabel = "Preview";
        if (CWorld* CurWorld = DebugTargetWorld.Get())
        {
            if (CurWorld->IsValidEntity(DebugTargetEntity))
            {
                const SNameComponent* Name = CurWorld->TryGetComponent<SNameComponent>(DebugTargetEntity);
                CurrentLabel = Name ? Name->Name.ToString() : FString("Entity");
            }
            else
            {
                DebugTargetWorld  = nullptr;
                DebugTargetEntity = ECS::NullEntity;
            }
        }

        // Flattened into one indexable list so the searchable picker can select by index.
        TVector<FString> Labels;
        TVector<TPair<CWorld*, ECS::FEntity>> Targets;
        Labels.Add("Preview");
        Targets.Add({ nullptr, static_cast<ECS::FEntity>(ECS::NullEntity) });

        int32 CurrentIndex = DebugTargetWorld.IsValid() ? Constants::kIndexNone : 0;

        // Walking every world's graph components is only worth it while the list is showing.
        if (Global::GWorldManager != nullptr && AssetGraph != nullptr && ImGuiX::IsSearchableComboOpen("##DebugTarget"))
        {
            for (const TUniquePtr<FWorldContext>& Ctx : Global::GWorldManager->GetContexts())
            {
                CWorld* CandidateWorld = Ctx->World.Get();
                if (CandidateWorld == nullptr || CandidateWorld == World.Get())
                {
                    continue;
                }

                for (ECS::FEntity Entity : CandidateWorld->View<SAnimationGraphComponent>())
                {
                    if (CandidateWorld->GetComponent<SAnimationGraphComponent>(Entity).Graph.Get() != AssetGraph)
                    {
                        continue;
                    }

                    const SNameComponent* Name = CandidateWorld->TryGetComponent<SNameComponent>(Entity);
                    Labels.Add((Name ? Name->Name.ToString() : FString("Entity"))
                        + "  (" + AnimationGraphEditorToolInternal::WorldTypeLabel(Ctx->Type) + ")");
                    Targets.Add({ CandidateWorld, Entity });

                    if (DebugTargetWorld.Get() == CandidateWorld && DebugTargetEntity == Entity)
                    {
                        CurrentIndex = Targets.Num() - 1;
                    }
                }
            }
        }

        ImGui::SameLine();
        ImGui::SetNextItemWidth(220.0f);
        const int32 Picked = ImGuiX::SearchableCombo("##DebugTarget", *CurrentLabel, Labels.Num(), CurrentIndex,
            [&Labels](int32 Index) { return FFixedString(*Labels[Index]); });

        if (Picked != Constants::kIndexNone)
        {
            DebugTargetWorld  = Targets[Picked].Key;
            DebugTargetEntity = Targets[Picked].Value;
        }
    }

    void FAnimationGraphEditorTool::SpawnClipPlayerNode(CAnimation* Clip, ImVec2 ScreenPos)
    {
        if (Clip == nullptr || GraphStack.IsEmpty())
        {
            return;
        }

        CEdNodeGraph* Canvas = GraphStack.Last().Graph;
        if (Canvas == nullptr)
        {
            return;
        }

        CEdGraphNode* Node = Canvas->CreateNode(CAnimGraphNode_ClipPlayer::StaticClass());
        if (CAnimGraphNode_ClipPlayer* ClipNode = Cast<CAnimGraphNode_ClipPlayer>(Node))
        {
            ClipNode->Clip = Clip;
        }

        FinishSpawnedNode(Node, ScreenPos);
    }

    void FAnimationGraphEditorTool::SpawnBlendSpaceNode(CBlendSpace* BlendSpace, ImVec2 ScreenPos)
    {
        if (BlendSpace == nullptr || GraphStack.IsEmpty() || GraphStack.Last().Graph == nullptr)
        {
            return;
        }

        CEdNodeGraph* Canvas = GraphStack.Last().Graph;
        CAnimGraphNode_BlendSpace* Node = Cast<CAnimGraphNode_BlendSpace>(Canvas->CreateNode(CAnimGraphNode_BlendSpace::StaticClass()));
        if (Node == nullptr)
        {
            return;
        }

        Node->BlendSpace = BlendSpace;

        constexpr float kParameterNodeOffsetX = 260.0f;
        constexpr float kParameterNodeSpacingY = 70.0f;
        WireAxisParameter(BlendSpace->AxisX.Name, Node->XPin, ImVec2(ScreenPos.x - kParameterNodeOffsetX, ScreenPos.y));
        if (BlendSpace->AxisCount == EBlendSpaceAxes::Two)
        {
            WireAxisParameter(BlendSpace->AxisY.Name, Node->YPin,
                              ImVec2(ScreenPos.x - kParameterNodeOffsetX, ScreenPos.y + kParameterNodeSpacingY));
        }

        FinishSpawnedNode(Node, ScreenPos);
    }

    // An axis named like a scalar on the parameter struct is almost always meant to be driven by it.
    void FAnimationGraphEditorTool::WireAxisParameter(FName AxisName, FEdNodeGraphPin* AxisPin, ImVec2 ScreenPos)
    {
        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        CStruct* ParameterStruct = Graph != nullptr ? Graph->GetParameterStruct() : nullptr;
        if (ParameterStruct == nullptr || AxisPin == nullptr || AxisName.IsNone())
        {
            return;
        }

        const FString AxisNameString = AxisName.ToString();
        FName MatchedParameter;
        ParameterStruct->ForEachProperty<FProperty>([&](FProperty* Property)
        {
            const EAnimParamValueType Type = AnimParamValueTypeFromProperty(Property);
            if (!MatchedParameter.IsNone() || Type == EAnimParamValueType::Unresolved || Type == EAnimParamValueType::Object
                || Property->HasSetterOrGetter())
            {
                return;
            }

            const FString PropertyName = Property->Name.ToString();
            if (EqualsIgnoreCase(FStringView(*PropertyName, PropertyName.Len()),
                                 FStringView(*AxisNameString, AxisNameString.Len())))
            {
                MatchedParameter = Property->Name;
            }
        });

        if (MatchedParameter.IsNone())
        {
            return;
        }

        CEdNodeGraph* Canvas = GraphStack.Last().Graph;
        CAnimGraphNode_GetParameter* GetNode = Cast<CAnimGraphNode_GetParameter>(Canvas->CreateNode(CAnimGraphNode_GetParameter::StaticClass()));
        if (GetNode == nullptr)
        {
            return;
        }

        GetNode->ParameterName = MatchedParameter;
        Canvas->ConnectPins(GetNode->ValuePin, AxisPin);
        Canvas->PlaceNodeAtScreen(GetNode, ScreenPos);
    }

    void FAnimationGraphEditorTool::FinishSpawnedNode(CEdGraphNode* Node, ImVec2 ScreenPos)
    {
        CEdNodeGraph* Canvas = GraphStack.Last().Graph;

        Canvas->PlaceNodeAtScreen(Node, ScreenPos);
        Canvas->ValidateGraph();

        if (Asset.IsValid() && Asset->GetPackage() != nullptr)
        {
            Asset->GetPackage()->MarkDirty();
        }
    }

    void FAnimationGraphEditorTool::DrawClipBrowserWindow()
    {
        CAnimationGraph* Graph = Cast<CAnimationGraph>(Asset.Get());
        CSkeleton* Skeleton = (Graph != nullptr && Graph->Skeleton.IsValid()) ? Graph->Skeleton.Get() : nullptr;

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Clips");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 140.0f);
        ClipFilter.Draw("##ClipFilter");

        ImGui::SameLine();
        if (ImGui::Checkbox("Any skeleton", &bClipBrowserAnySkeleton))
        {
            bClipCacheStale = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::TextTooltip_Internal("List every animation clip, not just the ones whose bones match this graph's skeleton");
        }

        if (Skeleton == nullptr && !bClipBrowserAnySkeleton)
        {
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextWrapped("Assign a skeleton to this graph to list its clips, or tick \"Any skeleton\".");
            ImGui::PopStyleColor();
            return;
        }

        // Matching runs off the registry dependency table, so clips filter without loading a single one.
        if (bClipCacheStale || ClipCacheSkeleton != Skeleton)
        {
            bClipCacheStale   = false;
            ClipCacheSkeleton = Skeleton;
            ClipEntries.Reset();

            const FName AnimationClassName = CAnimation::StaticClass()->GetName();
            const TVector<FAssetDataPtr> Clips = FAssetRegistry::Get().FindByPredicate([&](const FAssetData& Data) { return Data.AssetClass == AnimationClassName; });
            THashMap<FGuid, bool> SkeletonVerdicts;

            for (const FAssetDataPtr& Data : Clips)
            {
                if (!bClipBrowserAnySkeleton && Skeleton != nullptr
                    && !AnimPreview::IsAssetCompatible(*Data, *Skeleton, SkeletonVerdicts))
                {
                    continue;
                }

                FClipEntry Entry;
                Entry.Path        = *Data->Path;
                Entry.DisplayName = Data->AssetName.ToString();
                ClipEntries.Add(Move(Entry));
            }

            Algo::Sort(ClipEntries,
                        [](const FClipEntry& A, const FClipEntry& B) { return A.DisplayName < B.DisplayName; });
        }

        ImGui::Separator();

        if (ClipEntries.IsEmpty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextWrapped(bClipBrowserAnySkeleton
                ? "No animation clips found in the project."
                : "No clips match this skeleton's bones. Import an animation against it, or tick \"Any skeleton\".");
            ImGui::PopStyleColor();
            return;
        }

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
        ImGui::TextWrapped("Drag a clip onto the graph canvas to add a Play Animation Clip node, or double-click to drop one in the middle.");
        ImGui::PopStyleColor();
        ImGui::Separator();

        if (ImGui::BeginChild("##ClipList", ImVec2(0.0f, 0.0f)))
        {
            for (const FClipEntry& Entry : ClipEntries)
            {
                if (!ImGuiX::PassSearchFilter(ClipFilter, *Entry.DisplayName) && !ImGuiX::PassSearchFilter(ClipFilter, *Entry.Path))
                {
                    continue;
                }

                ImGui::PushID(*Entry.Path);

                FFixedString Label = LE_ICON_RUN_FAST "  ";
                Label += *Entry.DisplayName;
                ImGui::Selectable(*Label);

                // Uses the shared asset drag channel, so this row also drops onto any CAnimation property slot.
                if (ImGui::BeginDragDropSource())
                {
                    const FStringView Path(*Entry.Path, Entry.Path.Len());
                    if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
                    {
                        DragDrop::SetAssetPayload(*Data);
                    }
                    ImGui::TextUnformatted(*Entry.DisplayName);
                    ImGui::EndDragDropSource();
                }

                if (ImGui::IsItemHovered())
                {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        const FStringView Path(*Entry.Path, Entry.Path.Len());
                        if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
                        {
                            SpawnClipPlayerNode(LoadObject<CAnimation>(Data->AssetGUID), GraphCanvasCenter);
                        }
                    }
                    else if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
                    {
                        ImGuiX::TextTooltip_Internal(*Entry.Path);
                    }
                }

                ImGui::PopID();
            }
        }
        ImGui::EndChild();
    }

    bool FAnimationGraphEditorTool::ResolveDebugTarget(CWorld*& OutWorld, ECS::FEntity& OutEntity) const
    {
        // A null world means the editor preview, and a stale selection falls back to it too.
        OutWorld  = DebugTargetWorld.Get();
        OutEntity = DebugTargetEntity;

        if (OutWorld == nullptr || !OutWorld->IsValidEntity(OutEntity))
        {
            OutWorld  = World.Get();
            OutEntity = MeshEntity;
        }

        return OutWorld != nullptr && OutEntity != ECS::NullEntity && OutWorld->IsValidEntity(OutEntity);
    }

    void FAnimationGraphEditorTool::DrawTaskGraphWindow()
    {
        CWorld* TargetWorld = nullptr;
        ECS::FEntity TargetEntity = ECS::NullEntity;
        SSkeletalMeshComponent* MeshComp = nullptr;
        if (ResolveDebugTarget(TargetWorld, TargetEntity))
        {
            MeshComp = TargetWorld->TryGetComponent<SSkeletalMeshComponent>(TargetEntity);
        }

        // Disarmed everywhere else, so a populated world pays one null compare per mesh.
        Anim::ArmTaskCapture(MeshComp);
        if (MeshComp != nullptr)
        {
            Anim::GetTaskCapture(TaskSnapshot);
        }
        else
        {
            TaskSnapshot.Reset();
        }

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Target");
        DrawDebugTargetCombo();

        ImGui::SameLine(0.0f, 16.0f);
        ImGui::SetNextItemWidth(120.0f);
        ImGui::SliderFloat("##TaskZoom", &TaskGraphZoom, 0.6f, 1.6f, "zoom %.2fx");

        ImGui::SameLine(0.0f, 16.0f);
        ImGui::Checkbox("Show skipped", &bTaskGraphShowSkipped);
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort))
        {
            ImGuiX::TextTooltip_Internal("Include tasks the executor skipped this frame (branches not reachable from the output)");
        }

        const FAnimTaskSnapshot& Snap = TaskSnapshot;

        if (!Snap.bValid || Snap.Entries.IsEmpty())
        {
            ImGui::Separator();
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
            ImGui::TextWrapped(
                MeshComp == nullptr
                    ? "No debug target. Assign a skeleton so the preview mesh spawns, or pick a live entity above."
                    : "No task list captured yet.\n\n"
                      "The target only records tasks on frames it actually evaluates: the graph must be compiled, "
                      "and the mesh must be visible (off-screen meshes freeze their pose, and distant ones "
                      "evaluate every 2-4 frames).");
            ImGui::PopStyleColor();
            return;
        }

        // A summary of what the recipe cost and how much of it was live.
        const int32 SkippedCount = Snap.Entries.Num() - Snap.ReachableCount;

        ImGui::Separator();
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(EditorColors::TextPrimary(), "%d tasks", Snap.Entries.Num());
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::Success(), "%d ran", Snap.ReachableCount);
        if (SkippedCount > 0)
        {
            ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
            ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::Warning(), "%d skipped", SkippedCount);
        }
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextDim(), "%d levels", Snap.NumLevels);
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextDim(), "peak %d pose buffers", Snap.PeakLiveBuffers);
        ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
        ImGui::SameLine(0.0f, 6.0f);
        if (Snap.ActiveBoneCount > 0 && Snap.ActiveBoneCount < Snap.NumBones)
        {
            ImGui::TextColored(EditorColors::Warning(), "%d/%d bones (LOD cut)", Snap.ActiveBoneCount, Snap.NumBones);
        }
        else
        {
            ImGui::TextColored(EditorColors::TextDim(), "%d bones", Snap.NumBones);
        }
        if (Snap.bLockRoot)
        {
            ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextMuted(), "|");
            ImGui::SameLine(0.0f, 6.0f); ImGui::TextColored(EditorColors::TextDim(), "root pinned");
        }

        // The threading reality stated where it cannot be misread, one list is one thread.
        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextMuted());
        ImGui::TextWrapped("This whole list runs start-to-finish on a single worker thread; the animation system's "
                           "parallelism is across meshes, not within one graph. Columns are dependency levels: tasks "
                           "in the same column have no dependency between them.");
        ImGui::PopStyleColor();
        ImGui::Separator();

        const float Scale = TaskGraphZoom;

        // The editor's DPI scale changes font size independently of zoom, so a fixed height clipped.
        ImFont*     Font      = ImGui::GetFont();
        const float FontSize  = ImGui::GetFontSize() * Scale;
        const float SmallFont = FontSize * 0.86f;

        const float InnerPad = 10.0f * Scale;
        const float PadY     = 8.0f * Scale;
        const float LineGap  = 5.0f * Scale;

        // Title row + detail row + buffer row, and wide enough that typical labels don't truncate.
        const float NodeH   = PadY * 2.0f + FontSize + LineGap + SmallFont + LineGap + SmallFont;
        const float NodeW   = Math::Max(190.0f * Scale, FontSize * 11.5f);
        const float ColGap  = 56.0f * Scale;
        const float RowGap  = 16.0f * Scale;
        const float HeaderH = SmallFont + 10.0f * Scale;
        const float Pad     = 14.0f * Scale;

        const int32 NumEntries = Snap.Entries.Num();
        const int32 NumLevels  = Math::Max(Snap.NumLevels, 1);

        TVector<TVector<int32>> Columns;
        Columns.SetNum(NumLevels);
        for (int32 i = 0; i < NumEntries; ++i)
        {
            const FAnimTaskDebugEntry& Entry = Snap.Entries[i];
            if (!Entry.bReachable && !bTaskGraphShowSkipped)
            {
                continue;
            }
            const int32 Level = Math::Clamp((int32)Entry.Level, 0, NumLevels - 1);
            Columns[Level].Add(i);
        }

        float MaxColumnHeight = 0.0f;
        for (const TVector<int32>& Column : Columns)
        {
            const float Height = Column.IsEmpty()
                ? 0.0f
                : (float)Column.Num() * NodeH + (float)(Column.Num() - 1) * RowGap;
            MaxColumnHeight = Math::Max(MaxColumnHeight, Height);
        }

        TVector<ImVec2> Positions;
        Positions.SetNum(NumEntries, ImVec2(0.0f, 0.0f));
        for (int32 L = 0; L < NumLevels; ++L)
        {
            const TVector<int32>& Column = Columns[L];
            if (Column.IsEmpty())
            {
                continue;
            }
            const float Height = (float)Column.Num() * NodeH + (float)(Column.Num() - 1) * RowGap;
            float Y = (MaxColumnHeight - Height) * 0.5f;
            for (int32 Index : Column)
            {
                Positions[Index] = ImVec2((float)L * (NodeW + ColGap), Y);
                Y += NodeH + RowGap;
            }
        }

        const float TotalW = (float)NumLevels * NodeW + (float)(NumLevels - 1) * ColGap;
        const float TotalH = MaxColumnHeight;

        ImGui::BeginChild("##TaskCanvas", ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_HorizontalScrollbar);

        const ImVec2 CanvasCursor = ImGui::GetCursorScreenPos();
        const ImVec2 Origin(CanvasCursor.x + Pad, CanvasCursor.y + Pad + HeaderH);
        ImDrawList* DL = ImGui::GetWindowDrawList();
        const bool bWindowHovered = ImGui::IsWindowHovered();

        // Column bands and level headers, the visual answer to what is grouped with what.
        for (int32 L = 0; L < NumLevels; ++L)
        {
            const float BandX = Origin.x + (float)L * (NodeW + ColGap);
            const ImVec2 BandMin(BandX - RowGap * 0.5f, Origin.y - HeaderH);
            const ImVec2 BandMax(BandX + NodeW + RowGap * 0.5f, Origin.y + TotalH + Pad * 0.5f);

            DL->AddRectFilled(BandMin, BandMax,
                              EditorColors::U32(EditorColors::WithAlpha(EditorColors::PanelBg(), (L % 2) ? 0.55f : 0.28f)),
                              6.0f * Scale);

            const int32 Count = Columns[L].Num();
            const FString Header = Format("Level {}  ({} task{})", L, Count, Count == 1 ? "" : "s");
            DL->AddText(Font, SmallFont, ImVec2(BandMin.x + 8.0f * Scale, Origin.y - HeaderH + 4.0f * Scale),
                        EditorColors::U32(EditorColors::TextMuted()), *Header);
        }

        // Curves flow producer to consumer, matching the node canvas's reading direction.
        for (int32 i = 0; i < NumEntries; ++i)
        {
            const FAnimTaskDebugEntry& Entry = Snap.Entries[i];
            if (!Entry.bReachable && !bTaskGraphShowSkipped)
            {
                continue;
            }

            const int16 Deps[2] = { Entry.DepA, Entry.DepB };
            for (int32 D = 0; D < 2; ++D)
            {
                const int16 Dep = Deps[D];
                if (Dep < 0 || Dep >= NumEntries)
                {
                    continue;
                }
                const FAnimTaskDebugEntry& DepEntry = Snap.Entries[Dep];
                if (!DepEntry.bReachable && !bTaskGraphShowSkipped)
                {
                    continue;
                }

                const ImVec2 From(Origin.x + Positions[Dep].x + NodeW, Origin.y + Positions[Dep].y + NodeH * 0.5f);
                const ImVec2 To(Origin.x + Positions[i].x, Origin.y + Positions[i].y + NodeH * 0.5f);
                const float Curve = (To.x - From.x) * 0.5f;

                // A stolen buffer means the consumer writes in place, which is where the zero-copy path happens.
                const bool bLive  = Entry.bReachable && DepEntry.bReachable;
                const bool bSteal = bLive && Entry.bStoleBuffer && D == 0;

                ImVec4 LinkColor = bSteal ? EditorColors::AccentAlt() : EditorColors::TextDim();
                LinkColor = EditorColors::WithAlpha(LinkColor, bLive ? (bSteal ? 0.95f : 0.55f) : 0.18f);

                DL->AddBezierCubic(From, ImVec2(From.x + Curve, From.y), ImVec2(To.x - Curve, To.y), To,
                                   EditorColors::U32(LinkColor), (bSteal ? 2.6f : 1.8f) * Scale);
            }
        }

        for (int32 i = 0; i < NumEntries; ++i)
        {
            const FAnimTaskDebugEntry& Entry = Snap.Entries[i];
            if (!Entry.bReachable && !bTaskGraphShowSkipped)
            {
                continue;
            }

            const ImVec2 Min(Origin.x + Positions[i].x, Origin.y + Positions[i].y);
            const ImVec2 Max(Min.x + NodeW, Min.y + NodeH);
            const bool bIsOutput = i == (int32)Snap.OutputTask;
            const float Alpha    = Entry.bReachable ? 1.0f : 0.34f;
            const float Rounding = 6.0f * Scale;

            const ImVec4 Category = AnimationGraphEditorToolInternal::TaskTypeColor(Entry.Type);

            DL->AddRectFilled(Min, Max,
                              EditorColors::U32(EditorColors::WithAlpha(EditorColors::FrameBg(), Alpha)), Rounding);
            DL->AddRect(Min, Max,
                        EditorColors::U32(EditorColors::WithAlpha(bIsOutput ? EditorColors::Success() : Category, Alpha)),
                        Rounding, (bIsOutput ? 2.4f : 1.4f) * Scale, 0);

            // Clip is a safety net only; every string below is measured and ellipsized to fit.
            DL->PushClipRect(Min, Max, true);

            const float TextX     = Min.x + InnerPad;
            const float DotOffset = 13.0f * Scale;
            const float BodyMaxW  = NodeW - InnerPad * 2.0f;
            float TextY = Min.y + PadY;

            // Measured first so the title can reserve room instead of running underneath it.
            const FString Order = Entry.bReachable ? Format("#{}", (int32)Entry.ExecOrder) : FString("skipped");
            const ImVec2 OrderSize = Font->CalcTextSizeA(SmallFont, FLT_MAX, 0.0f, *Order);

            DL->AddCircleFilled(ImVec2(TextX + 3.0f * Scale, TextY + FontSize * 0.5f), 3.5f * Scale,
                                EditorColors::U32(EditorColors::WithAlpha(Category, Alpha)));

            const float TitleMaxW = BodyMaxW - DotOffset - OrderSize.x - 6.0f * Scale;
            const FString Title = AnimationGraphEditorToolInternal::FitText(Font, FontSize, AnimationGraphEditorToolInternal::TaskTypeName(Entry.Type), TitleMaxW);
            DL->AddText(Font, FontSize, ImVec2(TextX + DotOffset, TextY),
                        EditorColors::U32(EditorColors::WithAlpha(EditorColors::TextPrimary(), Alpha)), *Title);

            DL->AddText(Font, SmallFont, ImVec2(Max.x - InnerPad - OrderSize.x, TextY + 1.0f * Scale),
                        EditorColors::U32(EditorColors::WithAlpha(
                            Entry.bReachable ? EditorColors::TextMuted() : EditorColors::Warning(), Alpha)), *Order);

            TextY += FontSize + LineGap;

            const FString DetailText = AnimationGraphEditorToolInternal::FitText(Font, SmallFont, *AnimationGraphEditorToolInternal::BuildTaskDetail(Entry), BodyMaxW);
            DL->AddText(Font, SmallFont, ImVec2(TextX, TextY),
                        EditorColors::U32(EditorColors::WithAlpha(EditorColors::TextDim(), Alpha)), *DetailText);

            TextY += SmallFont + LineGap;

            // Shows where this task's pose lives and whether it reused its input's buffer.
            if (Entry.bReachable && Entry.BufferIndex >= 0)
            {
                const FString Where = Format("buffer {}  ({})", (int32)Entry.BufferIndex,
                                             Entry.bStoleBuffer ? "in place" : "new");
                const FString Chip = AnimationGraphEditorToolInternal::FitText(Font, SmallFont, *Where, BodyMaxW);
                DL->AddText(Font, SmallFont, ImVec2(TextX, TextY),
                            EditorColors::U32(EditorColors::WithAlpha(
                                Entry.bStoleBuffer ? EditorColors::AccentAlt() : EditorColors::TextMuted(), Alpha)),
                            *Chip);
            }

            DL->PopClipRect();

            if (bWindowHovered && ImGui::IsMouseHoveringRect(Min, Max))
            {
                ImGui::BeginTooltip();
                ImGui::TextColored(Category, "%s", AnimationGraphEditorToolInternal::TaskTypeName(Entry.Type));
                ImGui::Separator();
                ImGui::Text("Task index    %d%s", i, bIsOutput ? "   (graph output)" : "");
                ImGui::Text("Level         %d", (int32)Entry.Level);
                ImGui::Text("Dependencies  %s", *AnimationGraphEditorToolInternal::BuildDepText(Entry));
                ImGui::Separator();
                if (Entry.bReachable)
                {
                    ImGui::Text("Executed      yes, position %d", (int32)Entry.ExecOrder);
                    ImGui::Text("Pose buffer   %d %s", (int32)Entry.BufferIndex,
                                Entry.bStoleBuffer ? "(reused its input's, zero copy)" : "(fresh from the pool)");
                    ImGui::Text("Buffers live  %d", (int32)Entry.LiveBuffers);
                }
                else
                {
                    ImGui::TextColored(EditorColors::Warning(), "Skipped: not reachable from the output task.");
                    ImGui::TextColored(EditorColors::TextMuted(), "Inactive branches cost nothing to evaluate.");
                }
                const FString DetailLine = AnimationGraphEditorToolInternal::BuildTaskDetail(Entry);
                if (!DetailLine.IsEmpty())
                {
                    ImGui::Separator();
                    ImGui::TextColored(EditorColors::TextDim(), "%s", *DetailLine);
                }
                ImGui::EndTooltip();
            }
        }

        ImGui::Dummy(ImVec2(TotalW + Pad * 2.0f, TotalH + HeaderH + Pad * 2.0f));
        ImGui::EndChild();
    }

    void FAnimationGraphEditorTool::OnSave()
    {
        Compile();
        FAssetEditorTool::OnSave();
    }

    CEdNodeGraph* FAnimationGraphEditorTool::GetActiveNodeGraph()
    {
        return GraphStack.IsEmpty() ? nullptr : GraphStack.Last().Graph;
    }

    bool FAnimationGraphEditorTool::CompileNodeGraph(bool& bOutSucceeded, FString& OutLog)
    {
        Compile();
        bOutSucceeded = !bHasCompilationErrors;
        OutLog = CompilationLog;
        return true;
    }
}
