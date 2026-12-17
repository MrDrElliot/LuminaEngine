#include "EditorPCH.h"
#include "AudioGraphNode.h"

#include "AudioGraphPin.h"
#include "AudioNodeGraph.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "UI/Tools/NodeGraph/EdNodeGraph.h"
#include <imgui.h>

namespace Lumina
{
    const void* FAudioGraphPin::StaticPinKind()
    {
        static constexpr uint8 Tag = 0;
        return &Tag;
    }

    namespace
    {
        /** Property name for a pin, which is its label with the spaces taken out. */
        FName PropertyNameForPin(const char* PinName)
        {
            FString Compact;
            for (const char* Cursor = PinName; *Cursor != '\0'; ++Cursor)
            {
                if (*Cursor != ' ')
                {
                    Compact += *Cursor;
                }
            }
            return FName(Compact);
        }
    }

    CClass* CAudioGraphNode::GetSupportedGraphClass() const
    {
        return CAudioNodeGraph::StaticClass();
    }

    FEdNodeGraphPin* CAudioGraphNode::CreateMemberPin(FProperty* Member, ENodePinDirection Direction)
    {
        FAudioGraphPin* Pin = static_cast<FAudioGraphPin*>(CreatePin<FAudioGraphPin>(FString(Member->GetPropertyDisplayName()), Direction));
        const FStringView Tooltip = Member->GetMetadata("ToolTip");
        Pin->SetPinTooltip(FString(Tooltip));

        const EPropertyTypeFlags Kind = Member->GetType();
        switch (Kind)
        {
        case EPropertyTypeFlags::Float:  Pin->SetPinType(EAudioGraphType::Float); break;
        case EPropertyTypeFlags::Bool:   Pin->SetPinType(EAudioGraphType::Bool); break;
        case EPropertyTypeFlags::Object: Pin->SetPinType(EAudioGraphType::Wave); break;
        case EPropertyTypeFlags::Struct:
            Pin->SetPinType(Member->GetDesc().Type->GetStruct() == SAudioTrigger::StaticStruct() ? EAudioGraphType::Trigger : EAudioGraphType::Audio);
            break;
        default:                         Pin->SetPinType(EAudioGraphType::Int32); break;
        }

        if (Direction == ENodePinDirection::Input)
        {
            Pin->SetShouldDrawEditor(true);
            if (Kind != EPropertyTypeFlags::Struct)
            {
                Pin->BindDefaultProperty(Member);
            }
        }
        return Pin;
    }

    FAudioGraphPin* CAudioGraphNode::CreateInputPin(const char* PinName, EAudioGraphType Type)
    {
        FAudioGraphPin* Pin = static_cast<FAudioGraphPin*>(
            CreatePin<FAudioGraphPin>(FString(PinName), ENodePinDirection::Input));

        Pin->SetPinType(Type);
        Pin->SetShouldDrawEditor(true);

        // The comment on the member a pin edits says what the pin is for, so it serves as the tooltip too.
        FProperty* Default = GetClass()->GetProperty(PropertyNameForPin(PinName));
        Pin->BindDefaultProperty(Default);
        if (Default != nullptr)
        {
            const FStringView Tooltip = Default->GetMetadata("ToolTip");
            Pin->SetPinTooltip(FString(Tooltip));
        }

        return Pin;
    }

    FAudioGraphPin* CAudioGraphNode::CreateOutputPin(const char* PinName, EAudioGraphType Type)
    {
        FAudioGraphPin* Pin = static_cast<FAudioGraphPin*>(
            CreatePin<FAudioGraphPin>(FString(PinName), ENodePinDirection::Output));

        Pin->SetPinType(Type);
        return Pin;
    }

    void CAudioGraphInputNode::BuildNode()
    {
        CreateOutputPin("Value", Type);
        BuiltType = Type;
    }

    void CAudioGraphInputNode::DrawNodeBody()
    {
        if (BuiltType != Type)
        {
            RebuildPins();
        }
    }

    FString CAudioGraphInputNode::GetNodeTitleText() const
    {
        return FString(*ParameterName) + " (" + ToString(Type) + ")";
    }

    bool CAudioGraphInputNode::GetRenameText(FString& OutText) const
    {
        OutText = *ParameterName;
        return true;
    }

    void CAudioGraphInputNode::SetRenameText(const FString& InText)
    {
        ParameterName = FName(InText);
        NotifyValueEdited();
    }

    void CAudioGraphNamedOutputNode::BuildNode()
    {
        CreateInputPin("Value", EAudioGraphType::Float);
    }

    FString CAudioGraphNamedOutputNode::GetNodeTitleText() const
    {
        return FString(*ParameterName) + " (Output)";
    }

    bool CAudioGraphNamedOutputNode::GetRenameText(FString& OutText) const
    {
        OutText = *ParameterName;
        return true;
    }

    void CAudioGraphNamedOutputNode::SetRenameText(const FString& InText)
    {
        ParameterName = FName(InText);
        NotifyValueEdited();
    }

    void CAudioGraphTriggerOutputNode::BuildNode()
    {
        CreateInputPin("Trigger", EAudioGraphType::Trigger);
    }

    FString CAudioGraphTriggerOutputNode::GetNodeTitleText() const
    {
        return FString(*ParameterName) + " (Trigger Out)";
    }

    bool CAudioGraphTriggerOutputNode::GetRenameText(FString& OutText) const
    {
        OutText = *ParameterName;
        return true;
    }

    void CAudioGraphTriggerOutputNode::SetRenameText(const FString& InText)
    {
        ParameterName = FName(InText);
        NotifyValueEdited();
    }

    void CAudioGraphOutputNode::BuildNode()
    {
        CreateInputPin("Out Left", EAudioGraphType::Audio);
        CreateInputPin("Out Right", EAudioGraphType::Audio);
        CreateInputPin("On Finished", EAudioGraphType::Trigger);
    }
}
