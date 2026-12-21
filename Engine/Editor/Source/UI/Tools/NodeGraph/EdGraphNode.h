#pragma once

#include "EdNodeGraphPin.h"
#include <imgui.h>
#include "Containers/StaticArray.h"
#include "Containers/Vector.h"
#include "Containers/HashTable.h"
#include "Containers/Name.h"
#include "Core/Math/Math.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectHandleTyped.h"
#include "EdGraphNode.generated.h"

namespace Lumina
{
    enum class EMaterialInputType : uint8;
    class CEdNodeGraph;
    class FEdNodeGraphPin;
    
    enum class ENodePinDirection : uint8
    {
        Input       = 0,
        Output      = 1,

        Count       = 2,
    };
    
    namespace EdNodeGraph
    {
        struct FError
        {
            FString             Name;
            FString             Description;
            CEdGraphNode*       Node = nullptr;
        };
    }

    // A pin's earlier name, kept so links saved under it still find the pin.
    struct FGraphPinRename
    {
        FStringView OldName;
        FStringView NewName;
    };

    // A tagged member of this type is a pin that takes the type of whatever is wired to the node's other wildcard pins.
    REFLECT()
    struct EDITOR_API SGraphWildcard
    {
        GENERATED_BODY()
    };

    // One palette entry of a node class that offers several, such as a formula node per formula.
    struct FGraphNodeVariant
    {
        FName   Name;
        FString DisplayName;
        FString Category;
        FString Tooltip;
    };

    REFLECT()
    class EDITOR_API CEdGraphNode : public CObject
    {
        GENERATED_BODY()
        
    public:
        
        friend class CEdNodeGraph;

        void PostCreateCDO() override;
        
        // A node whose pins are all tagged members needs no override.
        virtual void BuildNode() { BuildMemberPins(); }

        // One pin per member tagged PROPERTY(Pin = Input) or PROPERTY(Pin = Output), in declaration order.
        void BuildMemberPins();

        // Runs BuildNode again and puts each wire back on the pin that kept its name or is listed as its rename.
        void RebuildPins();

        // A node family answers once on its base with its graph class, and null keeps a node out of every palette.
        virtual CClass* GetSupportedGraphClass() const { return nullptr; }

        // Cached per graph class, so a rule that needs the asset belongs in the node's compile step as an error.
        virtual bool IsSupportedInGraph(CClass* GraphClass) const;

        virtual FFixedString GetNodeCategory() const { return "General"; }

        // A class that lists variants is offered once per variant rather than once as itself.
        virtual void GetVariants(TVector<FGraphNodeVariant>& OutVariants) const {}

        // Picks the variant before the node builds its pins, and must be saved by the node to survive a reload.
        virtual void ApplyVariant(FName Variant) {}
        
        FString GetNodeFullName() { return FullName; }

        // FullName drives the emitted variable name, and only the material-function inliner should change it.
        void SetNodeFullName(const FString& In) { FullName = In; }

        virtual bool WantsTitlebar() const { return true; }
        virtual FStringView GetNodeDisplayName() const { return "Node"; }
        virtual FStringView GetNodeTooltip() const { return "No Tooltip"; }
        // Neutral, because a red default would make every unstyled node look like it failed to compile.
        virtual uint32 GetNodeTitleColor() const { return IM_COL32(72, 80, 96, 255); }

        virtual void DrawNodeBody() { }

        virtual bool IsDeletable() const { return true; }

        // A sub-graph descended into on double-click, which may be allocated lazily. Null for leaf nodes.
        virtual CEdNodeGraph* GetEnterableSubGraph() { return nullptr; }

        // A comment box annotates the canvas and compiles to nothing, so graph tools leave it out of their passes.
        virtual bool IsCommentNode() const { return false; }

        // True for wire-passthrough nodes, which graph walks resolve through and the compiler skips.
        virtual bool IsRerouteNode() const { return false; }

        // Split from IsRerouteNode because a named reroute passes through but still needs a titled body.
        virtual bool WantsRerouteDotRendering() const { return IsRerouteNode(); }

        // False for a static switch, whose branch pins are typed inputs the schema still has to police.
        virtual bool IsUntypedPassthrough() const { return IsRerouteNode(); }

        // Defaults to the first input, while a named reroute usage returns its declaration's input so wireless links resolve.
        virtual FEdNodeGraphPin* GetRerouteSourcePin() const;

        // A dependency with no wire, folded into reachability and topological order as a real input edge.
        virtual CEdGraphNode* GetImplicitInputNode() const { return nullptr; }

        // Title-bar text. Separate from GetNodeDisplayName, which pin ids hash and a rename must not move.
        virtual FString GetNodeTitleText() const;

        // A quieter second line under the title, which the header grows to hold.
        virtual FString GetNodeSubtitle() const { return FString(); }

        // F2 rename: fills OutText and returns true for a node with an editable name. Default is no.
        virtual bool GetRenameText(FString& OutText) const { return false; }

        // Commits an F2 rename. Only reached when GetRenameText returned true.
        virtual void SetRenameText(const FString& InText) {}

        // The sub-graph this node owns, or null. Unlike GetEnterableSubGraph this never creates one.
        virtual CEdNodeGraph* GetOwnedSubGraph() const { return nullptr; }

        // Replaces the owned sub-graph with a fresh, un-set-up one for an import to fill. Null for leaf nodes.
        virtual CEdNodeGraph* AllocateOwnedSubGraph() { return nullptr; }

        void SetDebugExecutionOrder(uint32 Order) { DebugExecutionOrder = Order; }
        uint32 GetDebugExecutionOrder() const { return DebugExecutionOrder; }

        virtual void DrawContextMenu() { }

        // A canvas popup lands in canvas units, so a body widget asks the graph to open this one in screen space instead.
        virtual void DrawBodyPopup() { }
        void RequestBodyPopup();
        virtual void DrawNodeTitleBar();

        // A compile reports every problem it finds on a node, and the canvas lists them all under it.
        void AddError(const EdNodeGraph::FError& InError) { AddDiagnostic(Errors, InError); }
        void AddWarning(const EdNodeGraph::FError& InWarning) { AddDiagnostic(Warnings, InWarning); }
        const TVector<EdNodeGraph::FError>& GetErrors() const { return Errors; }
        const TVector<EdNodeGraph::FError>& GetWarnings() const { return Warnings; }
        bool HasError() const { return !Errors.IsEmpty(); }
        bool HasWarning() const { return !Warnings.IsEmpty(); }
        void ClearDiagnostics() { Errors.Reset(); Warnings.Reset(); }
        
        FEdNodeGraphPin* GetPin(uint32 ID, ENodePinDirection Direction);
        
        int64 GetNodeID() const { return NodeID; }

        // Stable for a graph built the same way, unlike the node ID, so emitted identifiers use this.
        uint32 GetCodegenIndex() const { return CodegenIndex; }

        void SetGridPos(float X, float Y) { GridX = X; GridY = Y; }
        float GetNodeX() const { return GridX; }
        float GetNodeY() const { return GridY; }

        const TVector<TUniquePtr<FEdNodeGraphPin>>& GetInputPins() const { return NodePins[static_cast<uint32>(ENodePinDirection::Input)]; }
        const TVector<TUniquePtr<FEdNodeGraphPin>>& GetOutputPins() const { return NodePins[static_cast<uint32>(ENodePinDirection::Output)]; }

        template<typename TPin = FEdNodeGraphPin>
        requires(std::is_base_of_v<FEdNodeGraphPin, TPin>)
        TPin* CreatePin(const FString& Name, ENodePinDirection Direction)
        {
            return static_cast<TPin*>(AddPin(MakeUnique<TPin>(), Name, Direction));
        }

        // Names and ids the pin and gives it to this node.
        FEdNodeGraphPin* AddPin(TUniquePtr<FEdNodeGraphPin> Pin, const FString& Name, ENodePinDirection Direction);
        FEdNodeGraphPin* CreateExecutionPin(const FString& Name, ENodePinDirection Direction);

        // A pin of a type the graph's schema declares, which is all a graph with no pin data of its own needs.
        FEdNodeGraphPin* CreateTypedPin(const FString& Name, ENodePinDirection Direction, FName SchemaType);

        // Pins this class renamed since assets were saved with it. Without an entry a renamed pin loses its links on load.
        virtual void GetPinRenames(TVector<FGraphPinRename>& OutRenames) const {}

        // Display names this class once had, which pin ids were hashed from just as they are from the current one.
        virtual void GetFormerDisplayNames(TVector<FStringView>& OutNames) const {}

        // Every id a saved link may know one of this node's pins by, other than the id the pin has now.
        void CollectFormerPinIDs(THashMap<uint32, FEdNodeGraphPin*>& OutPins) const;

        // True when a pin on this node already uses this id, in either direction.
        bool IsPinIDTaken(uint32 ID) const;

        // Populated by CEdNodeGraph::AddNode so nodes can reach graph-wide context.
        CEdNodeGraph* GetOwningGraph() const { return OwningGraph; }

        // Call when an inline widget commits a value, since those bypass the property table and nothing else bumps GetContentVersion.
        void NotifyValueEdited();

        // A node that creates its sub-graph lazily calls this, so the new canvas rides along with the newest undo step.
        void NotifySubGraphCreated();

        /** Horizontal position of the node in the graph canvas. */
        PROPERTY(Hidden, DuplicateTransient)
        float GridX;

        /** Vertical position of the node in the graph canvas. */
        PROPERTY(Hidden, DuplicateTransient)
        float GridY;

        /** Unique identifier for this node within the graph. */
        PROPERTY(Hidden, DuplicateTransient)
        int64 NodeID = 0;

        // Whether the preview under the node's pins is open, for a graph whose nodes have one.
        PROPERTY(Hidden)
        bool bShowPreview = false;
        
        
    protected:

        // A node family overrides this to make its own pin class from a tagged member.
        virtual FEdNodeGraphPin* CreateMemberPin(FProperty* Member, ENodePinDirection Direction);

        TArray<TVector<TUniquePtr<FEdNodeGraphPin>>, static_cast<uint32>(ENodePinDirection::Count)> NodePins;

        uint32 DebugExecutionOrder;


        FString                             FullName;
        uint32                              CodegenIndex = 0;

        // Pin IDs hash this rather than FullName so sanitizing the emitted identifier never drops serialized links.
        FString                             PinHashName;

        // A compile that reports again without clearing first must not stack the same line twice.
        static void AddDiagnostic(TVector<EdNodeGraph::FError>& List, const EdNodeGraph::FError& Diagnostic);

        TVector<EdNodeGraph::FError>        Errors;
        TVector<EdNodeGraph::FError>        Warnings;
        bool                                bWasBuild = false;

        // Set by CEdNodeGraph::AddNode and non-owning.
        CEdNodeGraph*                       OwningGraph = nullptr;
    };
    
}
