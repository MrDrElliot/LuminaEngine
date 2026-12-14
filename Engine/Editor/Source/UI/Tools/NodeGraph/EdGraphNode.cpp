#include "EdGraphNode.h"

#include "EdNodeGraph.h"
#include "EdNodeGraphPin.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectAllocator.h"
#include "Material/MaterialGraphTypes.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Containers/StringFormat.h"
#include "EdGraphSchema.h"
#include "Core/Reflection/Type/LuminaTypes.h"

namespace Lumina
{

    static uint32 HashPinID(const FString& NodeName, const FString& PinName, ENodePinDirection Direction)
    {
        FString Composite = NodeName + "_" + PinName + "_" + Format("{}", (uint8)Direction);
        return Hash::GetHash32(Composite);
    }
    
    void CEdGraphNode::PostCreateCDO()
    {
        CObject::PostCreateCDO();
    }

    bool CEdGraphNode::IsSupportedInGraph(CClass* GraphClass) const
    {
        CClass* SupportedGraph = GetSupportedGraphClass();

        // IsChildOf is reflexive, which is what puts every material node in a material function graph.
        return SupportedGraph != nullptr && GraphClass != nullptr && GraphClass->IsChildOf(SupportedGraph);
    }

    void CEdGraphNode::RequestBodyPopup()
    {
        if (OwningGraph != nullptr)
        {
            OwningGraph->OpenNodeBodyPopup(this, ImRect(ImGui::GetItemRectMin(), ImGui::GetItemRectMax()));
        }
    }

    void CEdGraphNode::NotifyValueEdited()
    {
        if (OwningGraph == nullptr)
        {
            return;
        }

        // A comment changes nothing the graph compiles, so its edit is recorded without asking for a recompile.
        if (IsCommentNode())
        {
            OwningGraph->NotifyCosmeticChange();
        }
        else
        {
            OwningGraph->NotifyContentChanged();
        }
    }

    void CEdGraphNode::NotifySubGraphCreated()
    {
        if (OwningGraph != nullptr)
        {
            OwningGraph->NotifyContentChanged();
            OwningGraph->CommitEditIntoLastStep();
        }
    }

    FString CEdGraphNode::GetNodeTitleText() const
    {
        return FString(GetNodeDisplayName());
    }

    void CEdGraphNode::DrawNodeTitleBar()
    {
        const FString Title    = GetNodeTitleText();
        const FString Subtitle = GetNodeSubtitle();

        ImGui::BeginVertical("Title", ImVec2(0.0f, 0.0f), 0.0f);
        if (HasError())
        {
            ImGui::TextColored(ImVec4(1.0f, 0.88f, 0.88f, 1.0f), LE_ICON_EXCLAMATION_THICK " %s", *Title);
        }
        else if (HasWarning())
        {
            ImGui::TextColored(ImVec4(0.14f, 0.11f, 0.03f, 1.0f), LE_ICON_ALERT " %s", *Title);
        }
        else
        {
            ImGui::TextUnformatted(*Title);
        }

        if (!Subtitle.IsEmpty())
        {
            constexpr float kSubtitleAlpha = 0.7f;
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Small);
            ImGui::TextColored(EditorColors::WithAlpha(ImGui::GetStyleColorVec4(ImGuiCol_Text), kSubtitleAlpha), "%s", *Subtitle);
            ImGuiX::Font::PopFont();
        }
        ImGui::EndVertical();
    }

    CEdNodeGraphPin* CEdGraphNode::GetRerouteSourcePin() const
    {
        const TVector<TStrongObjectPtr<CEdNodeGraphPin>>& Inputs = GetInputPins();
        return Inputs.IsEmpty() ? nullptr : Inputs[0].Get();
    }

    CEdNodeGraphPin* CEdGraphNode::GetPin(uint32 ID, ENodePinDirection Direction)
    {
        auto& Pins = NodePins[uint32(Direction)];
        const auto PinItr = Algo::Find(Pins, ID, &CEdNodeGraphPin::PinID);

        return PinItr != Pins.end() ? PinItr->Get() : nullptr;
    }

    CEdNodeGraphPin* CEdGraphNode::GetPinByIndex(uint32 Index, ENodePinDirection Direction)
    {
        return NodePins[uint32(Direction)][Index].Get();
    }

    // Two live pins sharing an id self-link the editor's chain, so the id is salted until unique.
    bool CEdGraphNode::IsPinIDTaken(uint32 ID) const
    {
        for (const TVector<TStrongObjectPtr<CEdNodeGraphPin>>& Pins : NodePins)
        {
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : Pins)
            {
                if (Pin.IsValid() && Pin->PinID == ID)
                {
                    return true;
                }
            }
        }
        return false;
    }

    CEdNodeGraphPin* CEdGraphNode::CreatePin(CClass* InClass, const FString& Name, ENodePinDirection Direction)
    {
        TStrongObjectPtr<CEdNodeGraphPin> NewPin = NewObject<CEdNodeGraphPin>(InClass);
        NewPin->SetPinName(Name);

        uint32 ID = HashPinID(PinHashName, Name, Direction);
        for (uint32 Salt = 1; IsPinIDTaken(ID); ++Salt)
        {
            ID = HashPinID(PinHashName, Name + "#" + Format("{}", Salt), Direction);
        }
        NewPin->PinID = ID;
        NewPin->bInputPin = (Direction == ENodePinDirection::Input);
        NewPin->OwningNode = this;
        
        NodePins[uint32(Direction)].Add(NewPin);

        return NewPin.Get();
    }

    void CEdGraphNode::BuildMemberPins()
    {
        GetClass()->ForEachProperty<FProperty>([this](FProperty* Member)
        {
            const FStringView Tag = Member->GetMetadata("Pin");
            if (!Tag.IsEmpty())
            {
                CreateMemberPin(Member, Tag == "Output" ? ENodePinDirection::Output : ENodePinDirection::Input);
            }
        });
    }

    CEdNodeGraphPin* CEdGraphNode::CreateMemberPin(FProperty* Member, ENodePinDirection Direction)
    {
        const FStringView Tooltip = Member->GetMetadata("ToolTip");
        CEdNodeGraphPin* Pin = CreatePin(CEdNodeGraphPin::StaticClass(), FString(Member->GetPropertyDisplayName()), Direction);
        Pin->SetPinTooltip(FString(Tooltip));

        if (Member->GetType() == EPropertyTypeFlags::Struct && Member->GetDesc().Type->GetStruct() == SGraphWildcard::StaticStruct())
        {
            Pin->SetWildcardGroup("Wildcard");
            return Pin;
        }

        if (OwningGraph != nullptr)
        {
            Pin->SetSchemaType(OwningGraph->GetSchema().FindPinTypeForValue(*Member));
        }
        if (Direction == ENodePinDirection::Input)
        {
            Pin->BindDefaultProperty(Member);
        }
        return Pin;
    }

    void CEdGraphNode::RebuildPins()
    {
        struct FKeptWire
        {
            FString           PinName;
            ENodePinDirection Direction;
            CEdNodeGraphPin*  Other;
        };

        TVector<FKeptWire> Kept;
        for (uint32 Direction = 0; Direction < (uint32)ENodePinDirection::Count; ++Direction)
        {
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : NodePins[Direction])
            {
                for (CEdNodeGraphPin* Other : Pin->GetConnections())
                {
                    Kept.Add({ Pin->GetPinName(), (ENodePinDirection)Direction, Other });
                }
                Pin->ClearConnections();
            }
            NodePins[Direction].Reset();
        }

        BuildNode();

        TVector<FGraphPinRename> Renames;
        GetPinRenames(Renames);
        for (const FKeptWire& Wire : Kept)
        {
            FStringView Name = Wire.PinName;
            if (auto Rename = Algo::FindIf(Renames, [Name](const FGraphPinRename& Candidate) { return Candidate.OldName == Name; }); Rename != Renames.end())
            {
                Name = Rename->NewName;
            }

            // A wire whose pin is gone, or now carries a type the schema refuses, stays off.
            const auto& Pins = NodePins[(uint32)Wire.Direction];
            auto Pin = Algo::FindIf(Pins, [Name](const TStrongObjectPtr<CEdNodeGraphPin>& Candidate) { return Candidate->GetPinName().View() == Name; });
            if (Pin == Pins.end())
            {
                continue;
            }

            CEdNodeGraphPin* Output = Wire.Direction == ENodePinDirection::Output ? Pin->Get() : Wire.Other;
            CEdNodeGraphPin* Input  = Wire.Direction == ENodePinDirection::Output ? Wire.Other : Pin->Get();
            if (OwningGraph == nullptr || OwningGraph->GetSchema().CanCreateConnection(Output, Input))
            {
                Output->AddConnection(Input);
                Input->AddConnection(Output);
            }
        }

        if (OwningGraph != nullptr)
        {
            OwningGraph->ValidateGraph();
            OwningGraph->NotifyContentChanged();
        }
    }

    void CEdGraphNode::AddDiagnostic(TVector<EdNodeGraph::FError>& List, const EdNodeGraph::FError& Diagnostic)
    {
        const bool bListed = Algo::AnyOf(List, [&Diagnostic](const EdNodeGraph::FError& Existing)
        {
            return Existing.Name == Diagnostic.Name && Existing.Description == Diagnostic.Description;
        });
        if (!bListed)
        {
            List.Add(Diagnostic);
        }
    }

    CEdNodeGraphPin* CEdGraphNode::CreateExecutionPin(const FString& Name, ENodePinDirection Direction)
    {
        CEdNodeGraphPin* Pin = CreatePin(CEdNodeGraphPin::StaticClass(), Name, Direction);
        Pin->bExecutionPin = true;
        return Pin;
    }

    CEdNodeGraphPin* CEdGraphNode::CreateTypedPin(const FString& Name, ENodePinDirection Direction, FName SchemaType)
    {
        CEdNodeGraphPin* Pin = CreatePin(CEdNodeGraphPin::StaticClass(), Name, Direction);
        Pin->SetSchemaType(SchemaType);
        return Pin;
    }

    void CEdGraphNode::CollectFormerPinIDs(THashMap<uint32, CEdNodeGraphPin*>& OutPins) const
    {
        TVector<FGraphPinRename> Renames;
        GetPinRenames(Renames);
        TVector<FStringView> FormerNames;
        GetFormerDisplayNames(FormerNames);
        if (Renames.IsEmpty() && FormerNames.IsEmpty())
        {
            return;
        }

        TVector<FString> HashNames;
        HashNames.Add(PinHashName);
        for (FStringView Former : FormerNames)
        {
            HashNames.Add(FString(Former) + "_" + Format("{}", NodeID));
        }

        for (uint32 Direction = 0; Direction < (uint32)ENodePinDirection::Count; ++Direction)
        {
            for (const TStrongObjectPtr<CEdNodeGraphPin>& Pin : NodePins[Direction])
            {
                TVector<FString> PinNames;
                PinNames.Add(Pin->GetPinName());
                for (const FGraphPinRename& Rename : Renames)
                {
                    if (Rename.NewName == Pin->GetPinName().View())
                    {
                        PinNames.Add(FString(Rename.OldName));
                    }
                }

                for (const FString& HashName : HashNames)
                {
                    for (const FString& PinName : PinNames)
                    {
                        const uint32 ID = HashPinID(HashName, PinName, (ENodePinDirection)Direction);
                        if (ID != Pin->PinID)
                        {
                            OutPins.TryAdd(ID, Pin.Get());
                        }
                    }
                }
            }
        }
    }
}
