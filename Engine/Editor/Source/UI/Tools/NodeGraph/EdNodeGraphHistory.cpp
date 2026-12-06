#include "EdNodeGraph.h"

#include "EdGraphNode.h"
#include "EdNode_Comment.h"
#include "EdNode_Reroute.h"
#include "GraphAlgorithms.h"
#include "GraphNodeRegistry.h"
#include "Settings/EditorSettings.h"
#include "Core/Object/Class.h"
#include <Core/Reflection/Type/LuminaTypes.h>
#include "GraphNodeBuilder.h"
#include "imgui_internal.h"
#include "Core/Math/Math.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Package/Package.h"
#include "Core/Profiler/Profile.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Containers/StringFormat.h"
#include "Core/Templates/IntegerCompare.h"

namespace Lumina
{
    void CEdNodeGraph::SetTransactionManager(FTransactionManager* InManager)
    {
        TransactionManager = InManager;
        UndoImage = FNodeGraphImage();
        RebaseUndoImage();
    }

    void CEdNodeGraph::RebaseUndoImage()
    {
        PendingEditLabel = FName();
        bLayoutChangedSinceImage = false;
        UndoImageContentVersion = ContentVersion;

        if (TransactionManager != nullptr)
        {
            UndoImage = FNodeGraphImage::Capture(this);
        }
    }

    void CEdNodeGraph::CommitEdit(FName Label)
    {
        if (TransactionManager == nullptr)
        {
            return;
        }

        // A change made while a step is being applied belongs to that step, so it only moves the baseline.
        if (!UndoImage.IsValid() || TransactionManager->IsApplying())
        {
            RebaseUndoImage();
            return;
        }

        FNodeGraphImage Current = FNodeGraphImage::Capture(this);
        if (Current.Bytes == UndoImage.Bytes)
        {
            UndoImageContentVersion = ContentVersion;
            bLayoutChangedSinceImage = false;
            PendingEditLabel = FName();
            return;
        }

        const FName Name = !Label.IsNone() ? Label : !PendingEditLabel.IsNone() ? PendingEditLabel : FName("Edit Graph");
        TUniquePtr<IUndoableCommand> Command = MakeUnique<FNodeGraphSnapshotCommand>(this, Move(UndoImage), Current);

        // Joins an edit already being recorded, such as a property change spanning the graph and its asset.
        if (TransactionManager->IsRecording())
        {
            TransactionManager->Record(Move(Command));
        }
        else
        {
            TransactionManager->BeginTransaction(Name);
            TransactionManager->Record(Move(Command));
            TransactionManager->CommitTransaction();
        }

        UndoImage = Move(Current);
        UndoImageContentVersion = ContentVersion;
        bLayoutChangedSinceImage = false;
        PendingEditLabel = FName();
    }

    void CEdNodeGraph::CommitEditIntoLastStep()
    {
        if (TransactionManager == nullptr || TransactionManager->IsApplying() || !UndoImage.IsValid())
        {
            RebaseUndoImage();
            return;
        }

        FNodeGraphImage Current = FNodeGraphImage::Capture(this);
        if (Current.Bytes != UndoImage.Bytes)
        {
            TransactionManager->AppendToLast(MakeUnique<FNodeGraphSnapshotCommand>(this, Move(UndoImage), Current));
        }

        UndoImage = Move(Current);
        UndoImageContentVersion = ContentVersion;
        bLayoutChangedSinceImage = false;
    }

    void CEdNodeGraph::LeaveEditScope(FName Label)
    {
        if (EditScopeDepth > 0 && --EditScopeDepth == 0)
        {
            CommitEdit(Label);
        }
    }

    void CEdNodeGraph::BeginLongEdit()
    {
        ++LongEditDepth;
    }

    void CEdNodeGraph::EndLongEdit(FName Label)
    {
        if (LongEditDepth > 0 && --LongEditDepth == 0)
        {
            CommitEdit(Label);
        }
    }

    void CEdNodeGraph::CommitFrameEdits()
    {
        if (TransactionManager == nullptr || EditScopeDepth > 0 || LongEditDepth > 0)
        {
            return;
        }

        const bool bContentChanged = ContentVersion != UndoImageContentVersion;
        if (!bContentChanged && !bLayoutChangedSinceImage)
        {
            return;
        }

        // A drag, a wire being pulled or an inline value being scrubbed is one step, taken when it ends.
        if (ImGui::IsAnyMouseDown() || ImGui::IsAnyItemActive())
        {
            return;
        }

        if (!bContentChanged && PendingEditLabel.IsNone())
        {
            PendingEditLabel = "Move Nodes";
        }
        CommitEdit(FName());
    }

    void CEdNodeGraph::CommitExternalNodeEdit(FName Label)
    {
        NotifyContentChanged();
        ValidateGraph();
        CommitEdit(Label);
    }

    void CEdNodeGraph::FixupAfterRestore(const TVector<CEdGraphNode*>& PreviousNodes)
    {
        for (CEdGraphNode* Node : PreviousNodes)
        {
            const bool bStillPresent = Algo::FindIf(Nodes, [Node](const TStrongObjectPtr<CEdGraphNode>& N) { return N.Get() == Node; }) != Nodes.end();
            if (Node != nullptr && !bStillPresent)
            {
                if (PreNodeDeletedCallback)
                {
                    PreNodeDeletedCallback(Node);
                }
            }
        }

        // Links live on pins as raw pointers, so they are dropped everywhere and rebuilt from Connections.
        auto ClearPins = [](CEdGraphNode* Node)
        {
            if (Node == nullptr)
            {
                return;
            }
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : Node->GetInputPins())
            {
                Pin->ClearConnections();
            }
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : Node->GetOutputPins())
            {
                Pin->ClearConnections();
            }
        };
        for (CEdGraphNode* Node : PreviousNodes)
        {
            ClearPins(Node);
        }
        for (const TStrongObjectPtr<CEdGraphNode>& Node : Nodes)
        {
            ClearPins(Node.Get());
            if (Node.IsValid())
            {
                Node->OwningGraph = this;
            }
        }

        RelinkFromConnections();

        NotifyContentChanged();
        ValidateGraph();
    }
}
