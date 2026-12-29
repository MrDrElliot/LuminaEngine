#include "EdNodeGraphPin.h"

#include "EdGraphNode.h"
#include "EdGraphSchema.h"
#include "EdNodeGraph.h"
#include "Containers/StringFormat.h"
#include "Core/Math/Math.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/Properties/EnumProperty.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"

namespace Lumina
{
    const void* FEdNodeGraphPin::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    namespace
    {
        using FWildcardGroup = TPair<const CEdGraphNode*, FName>;

        // Follows wires out of a node's wildcard group until one ends on a typed pin.
        FName ResolveWildcardType(const CEdGraphNode* Node, FName Group, TVector<FWildcardGroup>& Visited)
        {
            if (Visited.Contains(FWildcardGroup(Node, Group)))
            {
                return FName();
            }
            Visited.Emplace(Node, Group);

            for (const auto* Pins : { &Node->GetInputPins(), &Node->GetOutputPins() })
            {
                for (const TUniquePtr<FEdNodeGraphPin>& Pin : *Pins)
                {
                    if (Pin->WildcardGroup != Group || !Pin->SchemaType.IsNone())
                    {
                        continue;
                    }
                    for (const FEdNodeGraphPin* Connected : Pin->Connections)
                    {
                        const FName Type = Connected->SchemaType.IsNone() && !Connected->WildcardGroup.IsNone()
                            ? ResolveWildcardType(Connected->OwningNode, Connected->WildcardGroup, Visited)
                            : Connected->SchemaType;
                        if (!Type.IsNone())
                        {
                            return Type;
                        }
                    }
                }
            }
            return FName();
        }
    }

    FName FEdNodeGraphPin::GetSchemaType() const
    {
        if (!SchemaType.IsNone() || WildcardGroup.IsNone() || OwningNode == nullptr)
        {
            return SchemaType;
        }
        TVector<FWildcardGroup> Visited;
        return ResolveWildcardType(OwningNode, WildcardGroup, Visited);
    }

    const FGraphPinType* FEdNodeGraphPin::FindSchemaType() const
    {
        const CEdNodeGraph* Graph = OwningNode != nullptr ? OwningNode->GetOwningGraph() : nullptr;
        const FName Type = GetSchemaType();
        return Graph != nullptr && !Type.IsNone() ? Graph->GetSchema().FindPinType(Type) : nullptr;
    }

    void* FEdNodeGraphPin::GetDefaultValuePtr() const
    {
        return DefaultProperty != nullptr && OwningNode != nullptr ? DefaultProperty->GetValuePtr<uint8>(OwningNode) : nullptr;
    }

    float FEdNodeGraphPin::ReadFloatDefault() const
    {
        const void* Value = GetDefaultValuePtr();
        return Value != nullptr ? *static_cast<const float*>(Value) : 0.0f;
    }

    int32 FEdNodeGraphPin::ReadIntDefault() const
    {
        const void* Value = GetDefaultValuePtr();
        if (Value == nullptr)
        {
            return 0;
        }

        // An enum member is as wide as its underlying type, so reading it as int32 would take neighbors.
        if (DefaultProperty->GetType() == EPropertyTypeFlags::Enum)
        {
            if (FNumericProperty* Inner = static_cast<FEnumProperty*>(DefaultProperty)->GetInnerProperty())
            {
                return (int32)Inner->GetSignedIntPropertyValue(Value);
            }
        }
        return *static_cast<const int32*>(Value);
    }

    bool FEdNodeGraphPin::ReadBoolDefault() const
    {
        const void* Value = GetDefaultValuePtr();
        return Value != nullptr ? *static_cast<const bool*>(Value) : false;
    }

    CObject* FEdNodeGraphPin::ReadObjectDefault() const
    {
        void* Value = GetDefaultValuePtr();
        return Value != nullptr ? static_cast<TStrongObjectPtr<CObject>*>(Value)->Get() : nullptr;
    }

    bool FEdNodeGraphPin::HasInlineEditor() const
    {
        if (!bInputPin || HasConnection() || DefaultProperty == nullptr)
        {
            return false;
        }
        const EPropertyTypeFlags Kind = DefaultProperty->GetType();
        return Kind == EPropertyTypeFlags::Float || Kind == EPropertyTypeFlags::Int32 || Kind == EPropertyTypeFlags::Bool || Kind == EPropertyTypeFlags::Enum;
    }

    namespace
    {
        // The shared editor width, widened when the number as written would not fit in it.
        float NumberWidth(const FString& Written)
        {
            return Math::Max(FGraphNodeStyle::EditorWidth(1), ImGui::CalcTextSize(*Written).x + ImGui::GetStyle().FramePadding.x * 2.0f);
        }
    }

    void FEdNodeGraphPin::DrawPin()
    {
        void* Value = HasInlineEditor() ? GetDefaultValuePtr() : nullptr;
        if (Value == nullptr)
        {
            return;
        }

        bool bEdited = false;
        switch (DefaultProperty->GetType())
        {
        case EPropertyTypeFlags::Float:
            ImGui::SetNextItemWidth(NumberWidth(Format("{:.3f}", *static_cast<float*>(Value))));
            bEdited = ImGuiX::DragFloat("##V", static_cast<float*>(Value), 0.01f);
            break;

        case EPropertyTypeFlags::Int32:
            ImGui::SetNextItemWidth(NumberWidth(Format("{}", *static_cast<int32*>(Value))));
            bEdited = ImGuiX::DragInt("##V", static_cast<int32*>(Value));
            break;

        case EPropertyTypeFlags::Bool:
            bEdited = ImGui::Checkbox("##V", static_cast<bool*>(Value));
            break;

        default:
            DrawEnumButton(Value);
            break;
        }

        if (bEdited)
        {
            OwningNode->NotifyValueEdited();
        }
    }

    void FEdNodeGraphPin::DrawEnumButton(void* Value)
    {
        FEnumProperty* EnumProperty = static_cast<FEnumProperty*>(DefaultProperty);
        CEnum* Enum = EnumProperty->GetEnum();
        FNumericProperty* Inner = EnumProperty->GetInnerProperty();
        CEdNodeGraph* Graph = OwningNode->GetOwningGraph();
        if (Enum == nullptr || Inner == nullptr || Graph == nullptr)
        {
            return;
        }

        // Sized to the longest choice, so the node keeps its width whichever one is picked.
        TVector<FString> Choices;
        const int64 Current = Inner->GetSignedIntPropertyValue(Value);
        int32 CurrentIndex = 0;
        float Widest = 0.0f;
        for (int32 Index = 0; Index < Enum->Names.Num(); ++Index)
        {
            const FString& Choice = Choices[Choices.Emplace(*Enum->GetNameAtIndex(Index))];
            Widest = Math::Max(Widest, ImGui::CalcTextSize(*Choice).x);
            if ((int64)Enum->GetValueAtIndex(Index) == Current)
            {
                CurrentIndex = Index;
            }
        }

        // Listed by the graph, since a popup window cannot open from inside the zoomed canvas.
        if (ImGui::Button(*Enum->GetNameAtValue((uint64)Current), ImVec2(Widest + ImGui::GetStyle().FramePadding.x * 2.0f, 0.0f)))
        {
            Graph->OpenChoicePopup(OwningNode, Move(Choices), CurrentIndex, [this, Enum, Inner, Value](int32 Chosen)
            {
                Inner->SetIntPropertyValue(Value, (int64)Enum->GetValueAtIndex(Chosen));
                OwningNode->NotifyValueEdited();
            });
        }
    }

    uint32 FEdNodeGraphPin::GetPinColor() const
    {
        const FGraphPinType* Type = FindSchemaType();
        return Type != nullptr ? Type->Color : PinColor;
    }

    bool FEdNodeGraphPin::IsExecutionPin() const
    {
        const FGraphPinType* Type = FindSchemaType();
        return bExecutionPin || (Type != nullptr && Type->bExecution);
    }

    EGraphPinShape FEdNodeGraphPin::GetPinShape() const
    {
        if (IsExecutionPin())
        {
            return EGraphPinShape::Execution;
        }
        const FGraphPinType* Type = FindSchemaType();
        return Type != nullptr ? Type->Shape : EGraphPinShape::Circle;
    }

    FString FEdNodeGraphPin::GetPinTypeName() const
    {
        const FName Type = GetSchemaType();
        return Type.IsNone() ? FString() : Type.ToString();
    }

    void FEdNodeGraphPin::RemoveConnection(FEdNodeGraphPin* Pin)
    {
        Connections.RemoveSingle(Pin);
    }

    void FEdNodeGraphPin::DisconnectFrom(FEdNodeGraphPin* OtherPin)
    {
        if (!OtherPin)
        {
            return;
        }

        Connections.RemoveSingle(OtherPin);
        OtherPin->Connections.RemoveSingle(this);
    }

    void FEdNodeGraphPin::ClearConnections()
    {
        for (FEdNodeGraphPin* ConnectedPin : Connections)
        {
            ConnectedPin->Connections.RemoveSingle(this);
        }

        Connections.Reset();
    }
}
