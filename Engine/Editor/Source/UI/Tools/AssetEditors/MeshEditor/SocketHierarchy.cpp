#include "EditorPCH.h"
#include "SocketHierarchy.h"

#include "Assets/AssetTypes/Mesh/MeshSocket.h"
#include "Assets/AssetTypes/Mesh/Skeleton/Skeleton.h"
#include "Assets/AssetTypes/Mesh/SkeletalMesh/SkeletalMesh.h"
#include "Assets/AssetTypes/Mesh/StaticMesh/StaticMesh.h"
#include "Animation/SkeletonDebugDraw.h"
#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "Renderer/SkeletonResource.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Core/Object/Package/Package.h"
#include "UI/Tools/EditorTool.h"
#include "UI/Tools/Transactions/EditorTransaction.h"
#include "UI/Tools/Transactions/ObjectSnapshotCommand.h"
#include "World/World.h"
#include "World/Entity/Components/CameraComponent.h"
#include "World/Entity/Components/SkeletalMeshComponent.h"
#include "World/Entity/Components/StaticMeshComponent.h"

namespace Lumina
{
    // Skeleton sockets match the viewport marker's gold, mesh sockets get their own teal so the two never read alike.
    static constexpr ImVec4 kSkeletonSocketColor     = ImVec4(1.0f, 0.82f, 0.4f, 1.0f);
    static constexpr ImVec4 kSkeletonSocketTextColor = ImVec4(0.96f, 0.91f, 0.80f, 1.0f);
    static constexpr ImVec4 kMeshSocketColor         = ImVec4(0.40f, 0.84f, 0.96f, 1.0f);
    static constexpr ImVec4 kMeshSocketTextColor     = ImVec4(0.82f, 0.94f, 0.98f, 1.0f);
    static constexpr ImVec4 kBoneIconColor           = ImVec4(0.62f, 0.67f, 0.76f, 1.0f);

    static constexpr ImVec4 kSelectedBoneColor       = ImVec4(1.0f, 0.85f, 0.2f, 1.0f);

    static FVector4 ToVector(const ImVec4& Color) { return FVector4(Color.x, Color.y, Color.z, Color.w); }

    static void DrawAxes(FWorldDebugInterface* Draw, const FMatrix4& Matrix, float Length)
    {
        const FVector3 Position = FVector3(Matrix[3]);
        Draw->DrawLine(Position, Position + Math::Normalize(FVector3(Matrix[0])) * Length, FVector4(1.0f, 0.2f, 0.2f, 1.0f), 3.0f, false);
        Draw->DrawLine(Position, Position + Math::Normalize(FVector3(Matrix[1])) * Length, FVector4(0.2f, 1.0f, 0.2f, 1.0f), 3.0f, false);
        Draw->DrawLine(Position, Position + Math::Normalize(FVector3(Matrix[2])) * Length, FVector4(0.2f, 0.4f, 1.0f, 1.0f), 3.0f, false);
    }

    float FSocketHierarchy::MarkerRadiusFor(const CMesh& ForMesh)
    {
        const FVector3 Size = ForMesh.GetAABB().GetSize();
        return Math::Clamp(Math::Max(Math::Max(Size.x, Size.y), Size.z) * 0.012f, 0.004f, 0.5f);
    }

    void FSocketHierarchy::InitializeStatic(CStaticMesh* InMesh, FTransactionManager* InTransactions)
    {
        StaticMesh = InMesh;
        Initialize(nullptr, nullptr, InTransactions);
    }

    void FSocketHierarchy::AddStaticSocket()
    {
        AddSocket(StaticMesh, FName());
    }

    void FSocketHierarchy::AddSocket(CObject* Owner, FName BoneName)
    {
        BeginEdit("Add Socket", Owner);
        SMeshSocket& Socket = SocketsOf(Owner).EmplaceGetRef();
        Socket.SocketName = MakeUniqueSocketName(BoneName);
        Socket.BoneName = BoneName;
        SelectedSocket = FSocketRef{ Owner, Socket.SocketName };
        SelectedBoneIndex = Constants::kIndexNone;
        EndEdit();
    }

    void FSocketHierarchy::Initialize(CSkeleton* InSkeleton, CSkeletalMesh* InMesh, FTransactionManager* InTransactions)
    {
        Skeleton = InSkeleton;
        Mesh = InMesh;
        Transactions = InTransactions;

        TreeContext.RebuildTreeFunction = [this](FTreeListView& Tree) { RebuildTree(Tree); };
        TreeContext.ItemContextMenuFunction = [this](FTreeListView& Tree, FTreeNodeID Item) { DrawContextMenu(Tree, Item); };
        TreeContext.ItemSelectedFunction = [this](FTreeListView& Tree, FTreeNodeID Item, bool)
        {
            SelectedBoneIndex = Constants::kIndexNone;
            SelectedSocket = FSocketRef();
            if (Item.IsValid())
            {
                const FRow& Row = Tree.Get<FRow>(Item);
                if (Row.Socket.IsSet())
                {
                    SelectedSocket = Row.Socket;
                }
                else
                {
                    SelectedBoneIndex = Row.BoneIndex;
                }
            }

            if (OnBoneSelected)
            {
                OnBoneSelected(SelectedBoneIndex);
            }
        };

        TreeView.MarkTreeDirty();
    }

    void FSocketHierarchy::DrawTree()
    {
        if (StaticMesh == nullptr && (Skeleton == nullptr || Skeleton->GetSkeletonResource() == nullptr))
        {
            ImGui::TextDisabled("No skeleton.");
            return;
        }

        ImGui::Checkbox("Names in viewport", &bShowNames);
        ImGuiX::TextTooltip("Right click a socket to show a mesh on it while you position it.");

        if (StaticMesh != nullptr && StaticMesh->Sockets.IsEmpty())
        {
            ImGui::TextDisabled("No sockets. Add one from the Sockets menu.");
        }

        if (Mesh != nullptr)
        {
            ImGui::TextColored(kSkeletonSocketColor, LE_ICON_AXIS_ARROW);
            ImGui::SameLine();
            ImGui::TextDisabled("Skeleton socket");
            ImGui::SameLine(0.0f, 16.0f);
            ImGui::TextColored(kMeshSocketColor, LE_ICON_AXIS_ARROW);
            ImGui::SameLine();
            ImGui::TextDisabled("Mesh socket");
            ImGui::Spacing();
        }

        TreeView.Draw(TreeContext);
    }

    void FSocketHierarchy::OnUndoRedo()
    {
        if (Skeleton == nullptr && StaticMesh == nullptr)
        {
            return;
        }

        if (Skeleton != nullptr)
        {
            Skeleton->BumpSocketGeneration();
        }
        if (Mesh != nullptr)
        {
            Mesh->BumpSocketGeneration();
        }
        if (!Find(SelectedSocket))
        {
            SelectedSocket = FSocketRef();
        }
        Refresh();
    }

    void FSocketHierarchy::RebuildTree(FTreeListView& Tree)
    {
        FSkeletonResource* Resource = Skeleton != nullptr ? Skeleton->GetSkeletonResource() : nullptr;

        TVector<FSocketRef> Sockets;
        CollectVisibleSockets(Sockets);

        // The widget draws IconText over the start of the row, so the label carries spacing for it.
        auto AddRow = [&](FTreeNodeID Parent, const char* Icon, const FString& Text, const FRow& Row) -> FTreeNodeID
        {
            const FString Label = FString(Icon) + "  " + Text;
            FTreeNodeID Node = Tree.CreateNode(Parent, FStringView(*Label));
            Tree.EmplaceUserData<FRow>(Node, Row);
            FTreeNodeState& State = Tree.Get<FTreeNodeState>(Node);
            State.bExpanded = true;
            State.bSelected = Row.Socket.IsSet() ? (Row.Socket == SelectedSocket) : (Row.BoneIndex == SelectedBoneIndex);
            Tree.Get<FTreeNodeDisplay>(Node).IconText = Icon;
            return Node;
        };

        if (Resource == nullptr)
        {
            for (const FSocketRef& Ref : Sockets)
            {
                FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(AddRow(InvalidTreeNode, LE_ICON_AXIS_ARROW, *Ref.Name, FRow{ 0, Ref }));
                Display.IconColor = kSkeletonSocketColor;
                Display.DisplayColor = kSkeletonSocketTextColor;
            }
            return;
        }

        TFunction<void(FTreeNodeID, int32)> AddBone;
        AddBone = [&](FTreeNodeID Parent, int32 BoneIndex)
        {
            const FName BoneName = Resource->GetBone(BoneIndex).Name;
            FTreeNodeID BoneNode = AddRow(Parent, LE_ICON_BONE, *BoneName, FRow{ BoneIndex, FSocketRef() });
            {
                FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(BoneNode);
                Display.IconColor = kBoneIconColor;
                Display.TooltipTitle = *BoneName;
                Display.TooltipSubtitle = FString("Bone ") + *Format("{}", BoneIndex);
            }

            // Sockets lead their bone's children, so they stay next to the bone they hang off.
            for (const FSocketRef& Ref : Sockets)
            {
                const SMeshSocket* Socket = Find(Ref);
                if (BoneOf(*Socket) != BoneIndex)
                {
                    continue;
                }

                const bool bMeshSocket = (Ref.Owner == (CObject*)Mesh);
                const bool bOverrides = bMeshSocket && Skeleton->FindSocket(Ref.Name) != nullptr;

                FString Text(*Ref.Name);
                if (bOverrides)
                {
                    Text += "  (override)";
                }

                FTreeNodeID SocketNode = AddRow(BoneNode, LE_ICON_AXIS_ARROW, Text, FRow{ BoneIndex, Ref });
                FTreeNodeDisplay& Display = Tree.Get<FTreeNodeDisplay>(SocketNode);
                Display.IconColor = bMeshSocket ? kMeshSocketColor : kSkeletonSocketColor;
                Display.DisplayColor = bMeshSocket ? kMeshSocketTextColor : kSkeletonSocketTextColor;
                Display.TooltipTitle = *Ref.Name;
                Display.TooltipSubtitle = FString(bMeshSocket ? "Mesh socket on " : "Skeleton socket on ") + *BoneName;
                if (bOverrides)
                {
                    Display.TooltipSubtitle += ", replacing the skeleton socket of the same name";
                }
                else if (!bMeshSocket && Mesh != nullptr)
                {
                    Display.TooltipSubtitle += ", shared by every mesh on this skeleton";
                }
            }

            for (int32 ChildIndex : Resource->GetChildBones(BoneIndex))
            {
                AddBone(BoneNode, ChildIndex);
            }
        };

        for (int32 RootIndex : Resource->GetRootBones())
        {
            AddBone(InvalidTreeNode, RootIndex);
        }
    }

    void FSocketHierarchy::DrawContextMenu(FTreeListView& Tree, FTreeNodeID Item)
    {
        if (!Item.IsValid())
        {
            return;
        }

        const FRow Row = Tree.Get<FRow>(Item);

        if (!Row.Socket.IsSet())
        {
            const FName BoneName = Skeleton->GetSkeletonResource()->GetBone(Row.BoneIndex).Name;
            if (Mesh == nullptr)
            {
                if (ImGui::MenuItem(LE_ICON_PLUS " Add Socket"))
                {
                    AddSocket(Skeleton, BoneName);
                }
                return;
            }

            if (ImGui::MenuItem(LE_ICON_PLUS " Add Skeleton Socket"))
            {
                AddSocket(Skeleton, BoneName);
            }
            ImGuiX::TextTooltip("Shared by every mesh that uses this skeleton.");

            if (ImGui::MenuItem(LE_ICON_PLUS " Add Mesh Socket"))
            {
                AddSocket(Mesh, BoneName);
            }
            ImGuiX::TextTooltip("Only on this mesh.");
            return;
        }

        const bool bMeshSocket = (Row.Socket.Owner == (CObject*)Mesh);

        DrawPreviewPicker(Row.Socket.Name);

        if (Mesh != nullptr && !bMeshSocket && ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy to Mesh"))
        {
            BeginEdit("Copy Socket to Mesh", Mesh);
            Mesh->Sockets.Add(*Find(Row.Socket));
            SelectedSocket = FSocketRef{ Mesh, Row.Socket.Name };
            EndEdit();
            return;
        }

        if (bMeshSocket && ImGui::MenuItem(LE_ICON_ARROW_UP " Promote to Skeleton"))
        {
            BeginEdit("Promote Socket to Skeleton", Skeleton, Mesh);
            const SMeshSocket Promoted = *Find(Row.Socket);
            if (SMeshSocket* Existing = Find(FSocketRef{ Skeleton, Row.Socket.Name }))
            {
                *Existing = Promoted;
            }
            else
            {
                Skeleton->Sockets.Add(Promoted);
            }
            Mesh->Sockets.RemoveAll([&](const SMeshSocket& Socket) { return Socket.SocketName == Row.Socket.Name; });
            SelectedSocket = FSocketRef{ Skeleton, Row.Socket.Name };
            EndEdit();
            return;
        }

        if (ImGui::MenuItem(LE_ICON_DELETE " Delete Socket"))
        {
            BeginEdit("Delete Socket", Row.Socket.Owner);
            TVector<SMeshSocket>& Sockets = SocketsOf(Row.Socket.Owner);
            Sockets.RemoveAll([&](const SMeshSocket& Socket) { return Socket.SocketName == Row.Socket.Name; });
            SelectedSocket = FSocketRef();
            EndEdit();
        }
    }

    void FSocketHierarchy::CollectVisibleSockets(TVector<FSocketRef>& Out) const
    {
        Out.Reset();
        if (StaticMesh != nullptr)
        {
            for (const SMeshSocket& Socket : StaticMesh->Sockets)
            {
                Out.Emplace(StaticMesh, Socket.SocketName);
            }
        }
        if (Skeleton == nullptr)
        {
            return;
        }

        if (Mesh != nullptr)
        {
            for (const SMeshSocket& Socket : Mesh->Sockets)
            {
                if (BoneOf(Socket) != Constants::kIndexNone)
                {
                    Out.Emplace(Mesh, Socket.SocketName);
                }
            }
        }

        for (const SMeshSocket& Socket : Skeleton->Sockets)
        {
            const bool bShadowed = Mesh != nullptr && FindSocketByName(Mesh->Sockets, Socket.SocketName) != nullptr;
            if (!bShadowed && BoneOf(Socket) != Constants::kIndexNone)
            {
                Out.Emplace(Skeleton, Socket.SocketName);
            }
        }
    }

    TVector<SMeshSocket>& FSocketHierarchy::SocketsOf(CObject* Owner) const
    {
        if (StaticMesh != nullptr)
        {
            return StaticMesh->Sockets;
        }
        return (Mesh != nullptr && Owner == (CObject*)Mesh) ? Mesh->Sockets : Skeleton->Sockets;
    }

    SMeshSocket* FSocketHierarchy::Find(const FSocketRef& Ref) const
    {
        if (!Ref.IsSet())
        {
            return nullptr;
        }
        for (SMeshSocket& Socket : SocketsOf(Ref.Owner))
        {
            if (Socket.SocketName == Ref.Name)
            {
                return &Socket;
            }
        }
        return nullptr;
    }

    int32 FSocketHierarchy::BoneOf(const SMeshSocket& Socket) const
    {
        if (StaticMesh != nullptr)
        {
            return 0;
        }
        const FSkeletonResource* Resource = Skeleton->GetSkeletonResource();
        return Resource != nullptr ? Resource->FindBoneIndex(Socket.BoneName) : Constants::kIndexNone;
    }

    FMatrix4 FSocketHierarchy::SocketWorldMatrix(const SMeshSocket& Socket) const
    {
        const int32 BoneIndex = BoneOf(Socket);
        if (BoneIndex < 0 || BoneIndex >= BoneWorldTransforms.Num())
        {
            return Socket.RelativeTransform.GetMatrix();
        }
        return BoneWorldTransforms[BoneIndex] * Socket.RelativeTransform.GetMatrix();
    }

    FName FSocketHierarchy::MakeUniqueSocketName(FName BoneName) const
    {
        return MakeUniqueName(StaticMesh != nullptr ? FString("Socket") : FString(*BoneName) + "_Socket", [this](const FName& Name)
        {
            if (StaticMesh != nullptr)
            {
                return StaticMesh->FindSocket(Name) != nullptr;
            }
            return Skeleton->FindSocket(Name) != nullptr || (Mesh != nullptr && FindSocketByName(Mesh->Sockets, Name) != nullptr);
        });
    }

    void FSocketHierarchy::BeginEdit(FName Label, CObject* First, CObject* Second)
    {
        EditOwners[0] = First;
        EditOwners[1] = Second;
        Transactions->BeginTransaction(Label);
        Transactions->Record(MakeUnique<FObjectSnapshotCommand>(First, Label));
        if (Second != nullptr)
        {
            Transactions->Record(MakeUnique<FObjectSnapshotCommand>(Second, Label));
        }
    }

    void FSocketHierarchy::EndEdit()
    {
        Transactions->CommitTransaction();

        // An add, delete, copy or promote can change which bones carry sockets, which bone LOD keys on.
        for (CObject* Owner : EditOwners)
        {
            if (Owner == nullptr)
            {
                continue;
            }
            MarkEdited(Owner);
            if (Owner == (CObject*)Mesh)
            {
                Mesh->BumpSocketGeneration();
            }
            else if (Owner == (CObject*)Skeleton)
            {
                Skeleton->BumpSocketGeneration();
            }
        }
        Refresh();
    }

    void FSocketHierarchy::MarkEdited(CObject* Owner)
    {
        if (CPackage* Package = Owner->GetPackage())
        {
            Package->MarkDirty();
        }
        if (OnSocketsEdited)
        {
            OnSocketsEdited();
        }
    }

    void FSocketHierarchy::SetPreviewMesh(FName Socket, const FGuid& Asset)
    {
        // The old entry stays, cleared, until SyncPreviews has a world to destroy its entity in.
        if (FPreview* Existing = Previews.FindByPredicate([&](const FPreview& Preview) { return Preview.Socket == Socket; }))
        {
            Existing->Asset = FGuid();
        }
        if (Asset.IsValid())
        {
            Previews.Add(FPreview{ Socket, Asset, ECS::NullEntity });
        }
    }

    void FSocketHierarchy::DrawPreviewPicker(FName Socket)
    {
        if (!ImGui::BeginMenu(LE_ICON_CUBE_OUTLINE " Preview Mesh"))
        {
            return;
        }

        const FPreview* Existing = Previews.FindByPredicate([&](const FPreview& Preview) { return Preview.Socket == Socket && Preview.Asset.IsValid(); });
        FGuid Picked = Existing != nullptr ? Existing->Asset : FGuid();

        ImGui::TextDisabled("Shown here only, never saved.");
        ImGui::SetNextItemWidth(280.0f);
        if (ImGuiX::AssetReferenceCombo("##SocketPreviewMesh", CMesh::StaticClass(), Picked, LE_ICON_CUBE_OUTLINE))
        {
            SetPreviewMesh(Socket, Picked);
        }
        if (Existing != nullptr && ImGui::MenuItem(LE_ICON_CLOSE " Clear"))
        {
            SetPreviewMesh(Socket, FGuid());
        }
        ImGui::EndMenu();
    }

    void FSocketHierarchy::SyncPreviews(CWorld* World)
    {
        TVector<FSocketRef> Sockets;
        CollectVisibleSockets(Sockets);

        for (int32 Index = Previews.Num() - 1; Index >= 0; --Index)
        {
            FPreview& Preview = Previews[Index];
            const FSocketRef* Ref = Sockets.FindByPredicate([&](const FSocketRef& Candidate) { return Candidate.Name == Preview.Socket; });
            if (Ref == nullptr || !Preview.Asset.IsValid())
            {
                if (World->IsValidEntity(Preview.Entity))
                {
                    World->DestroyEntity(Preview.Entity);
                }
                Previews.RemoveAt(Index);
                continue;
            }

            if (!World->IsValidEntity(Preview.Entity))
            {
                CObject* Loaded = LoadObject<CObject>(Preview.Asset);
                Preview.Entity = World->ConstructEntity("SocketPreview");
                if (CStaticMesh* Static = Cast<CStaticMesh>(Loaded))
                {
                    World->EmplaceComponent<SStaticMeshComponent>(Preview.Entity).SetStaticMesh(Static);
                }
                else if (CSkeletalMesh* Skeletal = Cast<CSkeletalMesh>(Loaded))
                {
                    SSkeletalMeshComponent& Component = World->EmplaceComponent<SSkeletalMeshComponent>(Preview.Entity);
                    Component.SetSkeletalMesh(Skeletal);
                    if (Skeletal->Skeleton.IsValid())
                    {
                        Skeletal->Skeleton->ComputeBindPoseSkinningMatrices(Component.BoneTransforms);
                        Component.bRenderBonesDirty = true;
                    }
                }
            }

            World->SetEntityTransform(Preview.Entity, FTransform(SocketWorldMatrix(*Find(*Ref))));
        }
    }

    void FSocketHierarchy::DrawBones(CWorld* World, float JointRadius, bool bAllBones)
    {
        const FSkeletonResource* Resource = Skeleton != nullptr ? Skeleton->GetSkeletonResource() : nullptr;
        if (Resource == nullptr || BoneWorldTransforms.Num() != Resource->GetNumBones())
        {
            return;
        }

        FWorldDebugInterface* Draw = World->GetDebugInterface();
        if (bAllBones)
        {
            SkeletonDebugDraw::FOptions Options;
            Options.JointRadius = JointRadius * 0.6f;
            SkeletonDebugDraw::DrawSkeleton(Draw, Resource, BoneWorldTransforms, FMatrix4(1.0f), Options);
        }

        if (SelectedBoneIndex < 0 || SelectedBoneIndex >= BoneWorldTransforms.Num())
        {
            return;
        }

        const FMatrix4& Selected = BoneWorldTransforms[SelectedBoneIndex];
        const FVector3  Position = FVector3(Selected[3]);
        Draw->DrawSphere(Position, JointRadius * 1.8f, ToVector(kSelectedBoneColor), 12, 2.5f, false);
        DrawAxes(Draw, Selected, JointRadius * 6.0f);

        // The links into and out of the selected bone, so its place in the chain reads at a glance.
        if (const int32 Parent = Resource->GetBone(SelectedBoneIndex).ParentIndex; Parent != Constants::kIndexNone)
        {
            Draw->DrawLine(FVector3(BoneWorldTransforms[Parent][3]), Position, ToVector(kSelectedBoneColor), 4.0f, false);
        }
        for (int32 Child : Resource->GetChildBones(SelectedBoneIndex))
        {
            Draw->DrawLine(Position, FVector3(BoneWorldTransforms[Child][3]), ToVector(kSelectedBoneColor), 4.0f, false);
        }
    }

    void FSocketHierarchy::DrawSocketMarkers(CWorld* World, float MarkerRadius)
    {
        PickRadius = MarkerRadius * 1.8f;
        SyncPreviews(World);

        TVector<FSocketRef> Sockets;
        CollectVisibleSockets(Sockets);

        FWorldDebugInterface* Draw = World->GetDebugInterface();
        for (const FSocketRef& Ref : Sockets)
        {
            const SMeshSocket& Socket = *Find(Ref);
            const FMatrix4 Matrix = SocketWorldMatrix(Socket);
            const FVector3 Position = FVector3(Matrix[3]);
            const FVector4 Color = ToVector((Ref.Owner == (CObject*)Mesh) ? kMeshSocketColor : kSkeletonSocketColor);

            // A tether back to the bone the socket hangs off, which an offset socket otherwise hides.
            if (const int32 BoneIndex = BoneOf(Socket); StaticMesh == nullptr && BoneIndex < BoneWorldTransforms.Num())
            {
                Draw->DrawLine(FVector3(BoneWorldTransforms[BoneIndex][3]), Position, Color * FVector4(1.0f, 1.0f, 1.0f, 0.6f), 1.5f, false);
            }

            // The selected socket carries the gizmo, which already shows its axes.
            if (Ref == SelectedSocket)
            {
                Draw->DrawSphere(Position, MarkerRadius * 1.35f, FVector4(1.0f), 12, 2.5f, false);
                continue;
            }

            Draw->DrawSphere(Position, MarkerRadius, Color, 12, 2.5f, false);
            DrawAxes(Draw, Matrix, MarkerRadius * 4.0f);
        }
    }

    void FSocketHierarchy::DrawLabels(const FMatrix4& ViewProjection, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize) const
    {
        TVector<FSocketRef> Sockets;
        CollectVisibleSockets(Sockets);
        for (const FSocketRef& Ref : Sockets)
        {
            const ImVec4& Color = (Ref.Owner == (CObject*)Mesh) ? kMeshSocketColor : kSkeletonSocketColor;
            FEditorTool::DrawViewportLabel(ViewProjection, ViewportOrigin, ViewportSize, FVector3(SocketWorldMatrix(*Find(Ref))[3]), *Ref.Name, ImGui::GetColorU32(Color));
        }

        if (Skeleton != nullptr && SelectedBoneIndex >= 0 && SelectedBoneIndex < BoneWorldTransforms.Num())
        {
            const FName BoneName = Skeleton->GetSkeletonResource()->GetBone(SelectedBoneIndex).Name;
            FEditorTool::DrawViewportLabel(ViewProjection, ViewportOrigin, ViewportSize, FVector3(BoneWorldTransforms[SelectedBoneIndex][3]), *BoneName, ImGui::GetColorU32(kSelectedBoneColor));
        }
    }

    void FSocketHierarchy::TickViewport(CWorld* World, const ImVec2& ViewportOrigin, const ImVec2& ViewportSize, ImGuizmo::OPERATION& GizmoOp,
                                        bool bViewportHovered, bool bSuppressClicks, float MarkerRadius)
    {
        PickRadius = MarkerRadius * 1.8f;
        SCameraComponent* Camera = World != nullptr ? World->GetCamera()->GetActiveCamera() : nullptr;
        if (Camera == nullptr || BoneWorldTransforms.IsEmpty())
        {
            return;
        }

        if (bViewportHovered && ImGui::IsKeyPressed(ImGuiKey_Space))
        {
            GizmoOp = (GizmoOp == ImGuizmo::TRANSLATE) ? ImGuizmo::ROTATE : ImGuizmo::TRANSLATE;
        }

        FMatrix4 Projection = Camera->GetProjectionMatrix();
        Projection[1][1] *= -1.0f;

        if (bShowNames)
        {
            DrawLabels(Projection * Camera->GetViewMatrix(), ViewportOrigin, ViewportSize);
        }

        FShapeHandleFrame Frame;
        Frame.World            = World;
        Frame.ViewMatrix       = Camera->GetViewMatrix();
        Frame.Projection       = Projection;
        Frame.ViewportOrigin   = ViewportOrigin;
        Frame.ViewportSize     = ViewportSize;
        Frame.GizmoOp          = GizmoOp;
        Frame.bViewportHovered = bViewportHovered;
        Frame.bSuppressClicks  = bSuppressClicks;
        Frame.bHasGizmoTarget  = Find(SelectedSocket) != nullptr;

        TickShapeHandles(*this, HandleState, Frame);
    }

    FMatrix4 FSocketHierarchy::GetGizmoMatrix()
    {
        return SocketWorldMatrix(*Find(SelectedSocket));
    }

    void FSocketHierarchy::ApplyGizmoMatrix(const FMatrix4& Matrix)
    {
        SMeshSocket* Socket = Find(SelectedSocket);
        const int32 BoneIndex = Socket != nullptr ? BoneOf(*Socket) : Constants::kIndexNone;
        if (BoneIndex < 0 || BoneIndex >= BoneWorldTransforms.Num())
        {
            return;
        }

        Socket->RelativeTransform = FTransform(Math::Inverse(BoneWorldTransforms[BoneIndex]) * Matrix);
        MarkEdited(SelectedSocket.Owner);
    }

    void FSocketHierarchy::BeginShapeTransaction(FName Name)
    {
        BeginEdit(Name, SelectedSocket.Owner);
    }

    void FSocketHierarchy::CloseOpenDragTransaction()
    {
        ShapeHandles::CloseOpenDragTransaction(*this, HandleState);
    }

    void FSocketHierarchy::EndShapeTransaction()
    {
        // Only the offset moved, so the bones carrying sockets and both generations stay as they were.
        Transactions->CommitTransaction();
    }

    void FSocketHierarchy::PickShapeAtRay(const FVector3& RayOrigin, const FVector3& RayDirection)
    {
        TVector<FSocketRef> Sockets;
        CollectVisibleSockets(Sockets);

        FSocketRef Closest;
        float ClosestT = FLT_MAX;
        for (const FSocketRef& Ref : Sockets)
        {
            const FVector3 Position = FVector3(SocketWorldMatrix(*Find(Ref))[3]);
            const float T = Math::Dot(Position - RayOrigin, RayDirection);
            if (T > 0.0f && T < ClosestT && Math::Distance(RayOrigin + RayDirection * T, Position) <= PickRadius)
            {
                ClosestT = T;
                Closest = Ref;
            }
        }

        if (Closest == SelectedSocket)
        {
            return;
        }

        SelectedSocket = Closest;
        if (Closest.IsSet())
        {
            SelectedBoneIndex = Constants::kIndexNone;
        }
        Refresh();
    }
}
