#include "UIDocumentEditorTool.h"

#include <algorithm>
#include <string>
#include "Core/Object/Class.h"
#include "Core/Object/Object.h"
#include "UI/UIScript.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "UI/UIObjectModel.h"
#include "UI/UIPreview.h"
#include "Core/Reflection/PropertyText.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Containers/StringFormat.h"
#include "Config/Config.h"
#include "FileSystem/FileSystem.h"
#include "Settings/EditorSettings.h"
#include <imgui.h>

namespace Lumina
{
    // Named rather than anonymous, so a unity build merging this with the editor tool cannot collide on helper names.
    namespace RmlDataPanel
    {
        constexpr int32 kMaxPreviewCommands = 12;
        constexpr ImVec4 kDesignInfoColor{0.95f, 0.80f, 0.40f, 1.00f};
        constexpr ImVec4 kDesignDimColor{0.60f, 0.62f, 0.68f, 1.00f};

        const char* DesignTypeLabel(EUIVarType Type)
        {
            switch (Type)
            {
                case EUIVarType::Bool:   return "bool";
                case EUIVarType::Int:    return "int";
                case EUIVarType::Float:  return "float";
                case EUIVarType::Double: return "double";
                default:                 return "string";
            }
        }

        FString DesignMemberKey(const FString& Model, const FString& Member)
        {
            return Model + "." + Member;
        }

        // Grows a list with placeholder rows or trims it, so a data-for can be previewed at any length.
        void ResizeDesignRows(FUIDesignList& List, int32 Count)
        {
            Count = Math::Max(0, Count);
            while (List.Rows.Num() > Count)
            {
                List.Rows.Pop();
            }
            while (List.Rows.Num() < Count)
            {
                TVector<FString>& Cells = List.Rows.EmplaceGetRef();
                for (const FString& Member : List.Members)
                {
                    Cells.Add(Member + " " + std::to_string(List.Rows.Num()).c_str());
                }
                if (List.Members.IsEmpty())
                {
                    Cells.Add(List.Name + " " + std::to_string(List.Rows.Num()).c_str());
                }
            }
        }

        constexpr int32 kPlaceholderRows = 3;

        // Text members read "Name 2" and numbers take the row number, so each repeated item is told apart in the preview.
        void FillPlaceholderItem(const FProperty* Inner, void* Item, int32 Row, const FString& ListName)
        {
            auto Fill = [Row](const FProperty* Field, void* Container, const char* Label)
            {
                const EPropertyTypeFlags Type = Field->GetType();
                const std::string Text = (Type == EPropertyTypeFlags::String || Type == EPropertyTypeFlags::Name)
                    ? std::string(Label) + " " + std::to_string(Row)
                    : std::to_string(Row);
                if (Type != EPropertyTypeFlags::Bool)
                {
                    Reflection::FromText(Field, Container, FStringView(Text.c_str(), IntCastChecked<int32>(Text.size())));
                }
            };

            if (Inner->GetType() == EPropertyTypeFlags::Struct)
            {
                for (const FProperty* Member : static_cast<const FStructProperty*>(Inner)->GetStruct()->GetProperties())
                {
                    Fill(Member, Item, *Member->GetPropertyName());
                }
            }
            else
            {
                Fill(Inner, Item, *ListName);
            }
        }

        // An empty list on the preview instance gets placeholder items, so a data-for shows its layout before the game fills it.
        void FillPreviewLists(CObject* Preview, const FString& ModelName, const THashMap<FString, int32>& RowCounts)
        {
            TVector<UIBinding::FBoundValue> Values;
            UIBinding::GetBoundValues(Preview->GetClass(), Values);
            for (const UIBinding::FBoundValue& Bound : Values)
            {
                if (Bound.Property->GetType() != EPropertyTypeFlags::Vector)
                {
                    continue;
                }
                const FArrayProperty* Array = static_cast<const FArrayProperty*>(Bound.Property);
                void* Items = Bound.Property->GetValuePtr<void>(Preview);
                const int32 Existing = Array->Num(Items);
                const int32* Count = RowCounts.Find(DesignMemberKey(ModelName, Bound.Name));
                const int32 Wanted = Count != nullptr ? *Count : (Existing == 0 ? kPlaceholderRows : Existing);
                Array->SetNum(Items, Wanted);
                for (int32 Row = Existing; Row < Wanted; ++Row)
                {
                    FillPlaceholderItem(Array->GetInternalProperty(), Array->GetAt(Items, Row), Row + 1, Bound.Name);
                }
            }
        }

        std::string DesignListSnippet(const FUIDesignList& List)
        {
            std::string Snippet = "<div data-for=\"item : " + std::string(*List.Name) + "\">";
            for (const FString& Member : List.Members)
            {
                Snippet += "{{ item." + std::string(*Member) + " }} ";
            }
            if (!List.Members.IsEmpty())
            {
                Snippet.pop_back();
            }
            Snippet += "</div>";
            return Snippet;
        }

        void DataSectionHeader(const char* Icon, const char* Label)
        {
            ImGui::TextColored(ImVec4(0.60f, 0.85f, 1.00f, 1.00f), "%s  %s", Icon, Label);
        }

        std::string DesignCommandSnippet(const FUIDesignCommand& Command)
        {
            std::string Snippet = "data-event-click=\"" + std::string(*Command.Name) + "(";
            for (int32 Index = 0; Index < Command.Params.Num(); ++Index)
            {
                Snippet += (Index > 0 ? ", " : "") + std::string("'") + *Command.Params[Index] + "'";
            }
            return Snippet + ")\"";
        }
    }


    void FUIDocumentEditorTool::ReleaseDesignObjects()
    {
        if (PagePreview)
        {
            PagePreview->SetModels({});
            for (const TSharedPtr<FUIObjectModel>& Model : DesignObjectModels)
            {
                if (Model)
                {
                    PagePreview->RemoveObject(*Model);
                }
            }
        }
        DesignObjectModels.Reset();
        DesignObjects.Reset();
    }

    void FUIDocumentEditorTool::RefreshDesignModels(const std::string& Body)
    {
        RmlBinding::Scan(Body, Bindings);

        ReleaseDesignObjects();
        DesignModels.Reset();
        DesignDescribed.Reset();

        TVector<FUIDesignModel> Inferred;
        for (const FString& Name : Bindings.Models)
        {
            const bool bSeen = Algo::Contains(DesignModels, Name, &FUIDesignModel::Name);
            if (bSeen || Name.IsEmpty())
            {
                continue;
            }

            // A transient instance of the class, bound the way the game binds it, so the preview shows the class's own defaults.
            FUIDesignModel Model;
            TStrongObjectPtr<CObject> Preview;
            if (CClass* Class = UIBinding::FindModelClass(FStringView(*Name, Name.Len())))
            {
                Preview = NewObject(Class, nullptr, NAME_None, FGuid::New(), OF_Transient);
            }

            if (Preview != nullptr)
            {
                for (auto& [Key, Value] : DesignOverrides)
                {
                    const FString Prefix = Name + ".";
                    if (Key.FindLast(Prefix, 0) == 0)
                    {
                        void* Container = nullptr;
                        const FStringView Member(*Key + Prefix.Len(), Key.Len() - Prefix.Len());
                        if (const FProperty* Property = UIBinding::ResolvePath(Preview.Get(), Member, Container))
                        {
                            Reflection::FromText(Property, Container, FStringView(*Value, Value.Len()));
                        }
                    }
                }
                RmlDataPanel::FillPreviewLists(Preview.Get(), Name, DesignRowCounts);
                UIBinding::Describe(Preview.Get(), Model);
                Model.Name = Name;
            }
            else
            {
                Model = RmlBinding::Infer(Name, Bindings);
                for (FUIDesignScalar& Scalar : Model.Scalars)
                {
                    auto Override = DesignOverrides.Find(RmlDataPanel::DesignMemberKey(Model.Name, Scalar.Name));
                    if (Override != nullptr)
                    {
                        Scalar.Value = (*Override);
                    }
                }
                for (FUIDesignList& List : Model.Lists)
                {
                    auto Count = DesignRowCounts.Find(RmlDataPanel::DesignMemberKey(Model.Name, List.Name));
                    if (Count != nullptr)
                    {
                        RmlDataPanel::ResizeDesignRows(List, (*Count));
                    }
                }
                Inferred.Add(Model);
            }

            DesignModels.Add(Move(Model));
            DesignDescribed.Add(Preview != nullptr);
            DesignObjects.Emplace(Preview);
            DesignObjectModels.Add(nullptr);
        }

        TVector<RmlBinding::FProblem> Missing;
        if (!bIsStylesheet)
        {
            RmlBinding::Lint(Bindings, DesignModels, DesignDescribed, Missing);
        }
        for (RmlBinding::FProblem& Problem : Missing)
        {
            NoteProblem({ .bError = Problem.bError, .Message = Move(Problem.Message), .Path = FName(*VirtualPath), .Line = Problem.Line });
        }

        PagePreview->SetModels(Inferred);
        for (int32 Index = 0; Index < DesignObjects.Num(); ++Index)
        {
            if (CObject* Preview = DesignObjects[Index].Get())
            {
                DesignObjectModels[Index] = PagePreview->AddObject(DesignModels[Index].Name, *Preview);
            }
        }
        UIBinding::EnumerateModelClasses(AvailableModels);
        bScriptsReloaded = false;
    }

    void FUIDocumentEditorTool::FillInDesignValues()
    {
        for (const FUIDesignModel& Model : DesignModels)
        {
            for (const FUIDesignScalar& Scalar : Model.Scalars)
            {
                const auto IsReadAs = [&](RmlBinding::ERefUse Use)
                {
                    return Algo::AnyOf(Bindings.Refs, [&](const RmlBinding::FBindingRef& Ref)
                    {
                        return Ref.Use == Use && Ref.Loop < 0 && Ref.Model == Model.Name && (Ref.Member.IsEmpty() ? Ref.Name : Ref.Name + "." + Ref.Member) == Scalar.Name;
                    });
                };
                const bool bSwitch = Scalar.Type == EUIVarType::Bool && IsReadAs(RmlBinding::ERefUse::Condition);
                const bool bEmptyText = Scalar.Type == EUIVarType::String && Scalar.Value.IsEmpty() && IsReadAs(RmlBinding::ERefUse::Text);
                if (bSwitch || bEmptyText)
                {
                    DesignOverrides[RmlDataPanel::DesignMemberKey(Model.Name, Scalar.Name)] = bSwitch ? FString("1") : Scalar.Name;
                }
            }
        }
        bDesignValuesUnsaved = true;
        ReloadDocument();
    }

    void FUIDocumentEditorTool::LoadDesignValues()
    {
        DesignOverrides.Reset();
        DesignRowCounts.Reset();
        for (const SPagePreviewValue& Kept : GetDefault<CEditorSessionSettings>()->PagePreviewValues)
        {
            if (Kept.Page.View() != GetShownPath())
            {
                continue;
            }
            if (Kept.bRows)
            {
                DesignRowCounts[Kept.Name] = std::atoi(*Kept.Value);
            }
            else
            {
                DesignOverrides[Kept.Name] = Kept.Value;
            }
        }
    }

    void FUIDocumentEditorTool::SaveDesignValues()
    {
        if (!std::exchange(bDesignValuesUnsaved, false))
        {
            return;
        }
        const FString Page(GetShownPath());
        TVector<SPagePreviewValue>& Kept = GetMutableDefault<CEditorSessionSettings>()->PagePreviewValues;
        Kept.RemoveAll([&](const SPagePreviewValue& Each) { return Each.Page == Page; });
        const auto Keep = [&](const FString& Name, FString Value, bool bRows)
        {
            SPagePreviewValue& Added = Kept.AddDefaultedGetRef();
            Added.Page = Page;
            Added.Name = Name;
            Added.Value = Move(Value);
            Added.bRows = bRows;
        };
        for (const auto& [Name, Value] : DesignOverrides)
        {
            Keep(Name, Value, false);
        }
        for (const auto& [Name, Rows] : DesignRowCounts)
        {
            Keep(Name, Format("{}", Rows), true);
        }
        Global::GConfig->SaveSettings(CEditorSessionSettings::StaticClass());
    }

    void FUIDocumentEditorTool::PollDesignActivity()
    {
        TVector<FString> Fired;
        PagePreview->TakeFired(Fired);
        for (FString& Call : Fired)
        {
            ImGuiX::Notifications::NotifyInfo("Preview ran {}", *Call);
            FiredCommands.Add(Move(Call));
        }
        if (FiredCommands.Num() > RmlDataPanel::kMaxPreviewCommands)
        {
            FiredCommands.RemoveAt(0, FiredCommands.Num() - RmlDataPanel::kMaxPreviewCommands);
        }

        if (bScriptsReloaded)
        {
            ReloadDocument();
        }
    }

    void FUIDocumentEditorTool::JumpToLine(int32 Line)
    {
        CodeEditor.SetCursor({ Math::Clamp(Line, 1, CodeEditor.GetLineCount()) - 1, 0 });
        CodeEditor.Focus();
    }

    void FUIDocumentEditorTool::ConfigureAutoComplete()
    {
        Language.SetStylesheetResolver([this](FStringView Href, FString& OutText)
        {
            const FString Path = Href.StartsWith("/") ? FString(Href) : ParentDir + "/" + FString(Href);
            return VFS::ReadFile(OutText, Path.View());
        });
        if (bIsStylesheet)
        {
            return;
        }

        // The language completes data-* attribute names itself, so the model only answers inside binding expressions.
        FCodeCompletionSource Source;
        Source.IsTrigger = [](char Typed, const FCodeCompletionRequest& Request)
        {
            const FStringView Prefix = Request.LinePrefix.Mid(0, Request.WordStart.Column);
            const RmlBinding::ECompletion Kind = RmlBinding::ClassifyCompletion(std::string_view(Prefix.GetData(), Prefix.Len())).Kind;
            return Kind != RmlBinding::ECompletion::None && Kind != RmlBinding::ECompletion::Attribute;
        };
        Source.Gather = [this](const FCodeCompletionRequest& Request, TVector<FCodeCompletionItem>& Out)
        {
            GatherBindingCompletions(Request, Out);
        };
        CodeEditor.SetCompletionSource(Move(Source));
    }

    void FUIDocumentEditorTool::GatherBindingCompletions(const FCodeCompletionRequest& Request, TVector<FCodeCompletionItem>& Out)
    {
        const FStringView Prefix = Request.LinePrefix.Mid(0, Request.WordStart.Column);
        const RmlBinding::FCompletionContext Context = RmlBinding::ClassifyCompletion(std::string_view(Prefix.GetData(), Prefix.Len()));

        auto Add = [&Out](const FString& Name, ECodeCompletionKind Kind, FString Detail, FString Insert, int32 Boost)
        {
            FCodeCompletionItem& Item = Out.EmplaceGetRef();
            Item.Label = Name;
            Item.Kind = Kind;
            Item.Detail = Move(Detail);
            Item.InsertText = Move(Insert);
            Item.SortBoost = Boost;
        };

        switch (Context.Kind)
        {
            case RmlBinding::ECompletion::Model:
            {
                for (const FUIModelInfo& Info : AvailableModels)
                {
                    Add(Info.Name, ECodeCompletionKind::Module, Format("{} {}", Info.bScript ? "UIScript" : "ViewModel", *Info.TypeName), {}, 20);
                }
                break;
            }
            case RmlBinding::ECompletion::AliasMember:
            {
                const FString Whole = CodeEditor.GetText();
                const size_t At = CodeEditor.GetDocument().PositionToOffset(Request.WordStart);
                const RmlBinding::FEnclosing Around = RmlBinding::Enclosing(std::string_view(*Whole, size_t(Whole.Len())), At);
                const int32 Loop = Around.Loops.FindLastByPredicate([&](const RmlBinding::FForScope& Each) { return Each.Alias == Context.Alias; });
                if (Loop >= 0)
                {
                    const RmlBinding::FForScope& Scope = Around.Loops[Loop];
                    for (const FUIDesignModel& Model : DesignModels)
                    {
                        for (const FUIDesignList& List : Model.Lists)
                        {
                            if (List.Name != Scope.List)
                            {
                                continue;
                            }
                            for (const FString& Member : List.Members)
                            {
                                Add(Member, ECodeCompletionKind::Field, Format("item of {}", *List.Name), {}, 20);
                            }
                        }
                    }
                }
                break;
            }
            case RmlBinding::ECompletion::ListSource:
            case RmlBinding::ECompletion::Value:
            case RmlBinding::ECompletion::Command:
            {
                const bool bCommands = Context.Kind == RmlBinding::ECompletion::Command;
                for (const FUIDesignModel& Model : DesignModels)
                {
                    if (bCommands)
                    {
                        for (const FUIDesignCommand& Command : Model.Commands)
                        {
                            FString Params;
                            for (int32 Index = 0; Index < Command.Params.Num(); ++Index)
                            {
                                Params += Index > 0 ? ", " : "";
                                Params += Command.Params[Index];
                            }
                            Add(Command.Name, ECodeCompletionKind::Function, "(" + Params + ")", Command.Params.IsEmpty() ? Command.Name + "()" : Command.Name + "($0)", 20);
                        }
                    }
                    for (const FUIDesignList& List : Model.Lists)
                    {
                        Add(List.Name, ECodeCompletionKind::Field, Format("list of {} members", List.Members.Num()), {}, 10);
                    }
                    if (Context.Kind == RmlBinding::ECompletion::ListSource)
                    {
                        continue;
                    }
                    for (const FUIDesignScalar& Scalar : Model.Scalars)
                    {
                        Add(Scalar.Name, ECodeCompletionKind::Variable, Format("{} = {}", RmlDataPanel::DesignTypeLabel(Scalar.Type), *Scalar.Value), {}, 15);
                    }
                }
                for (const RmlBinding::FForScope& Scope : Bindings.ForScopes)
                {
                    Add(Scope.Alias, ECodeCompletionKind::Variable, Format("each item of {}", *Scope.List), {}, 15);
                }
                break;
            }
            default:
                break;
        }
    }

    void FUIDocumentEditorTool::DrawDataPanel()
    {
        if (bIsStylesheet && ShownPage.IsEmpty())
        {
            ImGui::TextWrapped(LE_ICON_INFORMATION_OUTLINE " A sample binds no data. Choose a page that uses this sheet above the preview.");
            return;
        }

        ImGui::BeginDisabled(DesignModels.IsEmpty());
        if (ImGui::SmallButton(LE_ICON_AUTO_FIX " Fill in"))
        {
            FillInDesignValues();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Switches on every part of the page that waits for a value and names the empty texts, so that all of it can be seen.");
        ImGui::SameLine();
        if (ImGui::SmallButton(LE_ICON_REFRESH " Refresh"))
        {
            ReloadDocument(/*bAlwaysReport*/ true);
        }
        ImGuiX::TextTooltip("Describe the models again, after editing their C# without a script reload.");
        ImGui::SameLine();
        ImGui::BeginDisabled(DesignOverrides.IsEmpty() && DesignRowCounts.IsEmpty());
        if (ImGui::SmallButton(LE_ICON_RESTORE " Defaults"))
        {
            DesignOverrides.Reset();
            DesignRowCounts.Reset();
            bDesignValuesUnsaved = true;
            ReloadDocument();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Forget the preview values typed here and go back to what the class starts with.");
        ImGui::SetNextItemWidth(-1.0f);
        ImGui::InputTextWithHint("##DesignFilter", LE_ICON_MAGNIFY " Filter", DesignFilter, sizeof(DesignFilter));
        ImGui::Separator();

        if (DesignModels.IsEmpty())
        {
            RmlDataPanel::DataSectionHeader(LE_ICON_DATABASE_OUTLINE, "No data model");
            ImGui::TextWrapped("This document binds no data. Put data-model=\"Name\" on its body, where Name is a class with Bind members, "
                "a UIScript or CUIScript for instance, or the name its DataModel gives. Then use {{ Member }} and the data-* attributes inside it.");
            if (!AvailableModels.IsEmpty())
            {
                ImGui::Spacing();
                ImGui::TextDisabled("Models in your scripts");
                for (int32 Index = 0; Index < AvailableModels.Num(); ++Index)
                {
                    const FUIModelInfo& Info = AvailableModels[Index];
                    ImGui::PushID((int)Index);
                    if (ImGui::SmallButton(LE_ICON_CONTENT_COPY))
                    {
                        const std::string Attribute = "data-model=\"" + std::string(*Info.Name) + "\"";
                        ImGui::SetClipboardText(Attribute.c_str());
                    }
                    ImGuiX::TextTooltip("Copy data-model=\"{}\"", *Info.Name);
                    ImGui::SameLine();
                    ImGui::Text("%s", *Info.Name);
                    ImGui::SameLine();
                    ImGui::TextColored(RmlDataPanel::kDesignDimColor, "%s %s", Info.bScript ? "UI script" : "Bound class", *Info.TypeName);
                    ImGui::PopID();
                }
            }
        }

        for (int32 Index = 0; Index < DesignModels.Num(); ++Index)
        {
            DrawModelSection(Index);
        }
        if (bDesignReloadPending)
        {
            bDesignReloadPending = false;
            ReloadDocument();
        }

        if (!FiredCommands.IsEmpty())
        {
            ImGui::Spacing();
            RmlDataPanel::DataSectionHeader(LE_ICON_GESTURE_TAP, "Commands the preview ran");
            for (int32 Index = FiredCommands.Num(); Index > 0; --Index)
            {
                ImGui::TextColored(Index == FiredCommands.Num() ? ImVec4(0.55f, 0.90f, 0.60f, 1.0f) : RmlDataPanel::kDesignDimColor, "%s", *FiredCommands[Index - 1]);
            }
            if (ImGui::SmallButton("Clear"))
            {
                FiredCommands.Reset();
            }
        }
    }

    void FUIDocumentEditorTool::DrawModelSection(int32 ModelIndex)
    {
        FUIDesignModel& Model = DesignModels[ModelIndex];
        const bool bDescribed = ModelIndex < DesignDescribed.Num() && DesignDescribed[ModelIndex];

        ImGui::PushID(ModelIndex);
        char Header[160];
        std::snprintf(Header, sizeof(Header), LE_ICON_DATABASE " %s", *Model.Name);
        if (!ImGui::CollapsingHeader(Header, ImGuiTreeNodeFlags_DefaultOpen))
        {
            ImGui::PopID();
            return;
        }

        if (bDescribed)
        {
            ImGui::TextColored(RmlDataPanel::kDesignDimColor, "%s %s", Model.bFromScript ? "UI script" : "Bound class", *Model.SourceType);
        }
        else
        {
            ImGui::TextColored(RmlDataPanel::kDesignInfoColor, "Inferred from this document. No class registers '%s' yet.", *Model.Name);
        }
        ImGui::TextColored(RmlDataPanel::kDesignDimColor, "Values here only feed the preview. Insert puts the binding at the code cursor.");

        const FStringView ModelName(*Model.Name, Model.Name.Len());
        if (!Model.Scalars.IsEmpty() && ImGui::BeginTable("##scalars", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
        {
            ImGui::TableSetupColumn("Member", ImGuiTableColumnFlags_WidthStretch, 0.9f);
            ImGui::TableSetupColumn("Preview", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("##insert", ImGuiTableColumnFlags_WidthFixed, ImGui::GetFrameHeight());
            for (int32 Index = 0; Index < Model.Scalars.Num(); ++Index)
            {
                FUIDesignScalar& Scalar = Model.Scalars[Index];
                if (DesignFilter[0] != 0 && !ContainsIgnoreCase(Scalar.Name.View(), DesignFilter))
                {
                    continue;
                }
                ImGui::PushID((int)Index);
                ImGui::TableNextRow();

                ImGui::TableNextColumn();
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(*Scalar.Name);
                ImGuiX::TextTooltip("{} {}{}", RmlDataPanel::DesignTypeLabel(Scalar.Type), *Scalar.Name, Scalar.bWritable ? ", two-way" : ", display only");

                // Read back each frame, since a two-way control in the preview can change it.
                const FStringView Member(*Scalar.Name, Scalar.Name.Len());
                FUIObjectModel* ObjectModel = ModelIndex < DesignObjectModels.Num() ? DesignObjectModels[ModelIndex].Get() : nullptr;
                FString Current = ObjectModel != nullptr ? ObjectModel->GetText(Member) : PagePreview->GetValue(ModelName, Member);
                if (ObjectModel != nullptr && !Scalar.bWritable)
                {
                    Current = Scalar.Value;
                }
                bool bChanged = false;

                ImGui::TableNextColumn();
                ImGui::SetNextItemWidth(-1.0f);
                switch (Scalar.Type)
                {
                    case EUIVarType::Bool:
                    {
                        bool bValue = Current == "1" || Current == "true";
                        if (ImGui::Checkbox("##v", &bValue))
                        {
                            Current = bValue ? "1" : "0";
                            bChanged = true;
                        }
                        break;
                    }
                    case EUIVarType::Int:
                    {
                        int Value = std::atoi(*Current);
                        if (ImGuiX::DragInt("##v", &Value))
                        {
                            Current = std::to_string(Value).c_str();
                            bChanged = true;
                        }
                        break;
                    }
                    case EUIVarType::Float:
                    case EUIVarType::Double:
                    {
                        float Value = (float)std::atof(*Current);
                        if (ImGuiX::DragFloat("##v", &Value, 0.1f))
                        {
                            Current = std::to_string(Value).c_str();
                            bChanged = true;
                        }
                        break;
                    }
                    default:
                    {
                        char Buffer[256];
                        std::snprintf(Buffer, sizeof(Buffer), "%s", *Current);
                        if (ImGui::InputText("##v", Buffer, sizeof(Buffer)))
                        {
                            Current = Buffer;
                            bChanged = true;
                        }
                        break;
                    }
                }
                if (bChanged)
                {
                    Scalar.Value = Current;
                    DesignOverrides[RmlDataPanel::DesignMemberKey(Model.Name, Scalar.Name)] = Current;
                    bDesignValuesUnsaved = true;
                    if (ObjectModel != nullptr)
                    {
                        ObjectModel->SetText(Member, Current);
                    }
                    else
                    {
                        PagePreview->SetValue(ModelName, Member, Current);
                    }
                }

                ImGui::TableNextColumn();
                if (ImGui::SmallButton(LE_ICON_ARROW_LEFT_BOTTOM))
                {
                    const std::string Snippet = "{{ " + std::string(*Scalar.Name) + " }}";
                    InsertSnippet(Snippet.c_str());
                }
                ImGuiX::TextTooltip("Insert {{ {} }} at the code cursor", *Scalar.Name);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }

        for (int32 Index = 0; Index < Model.Lists.Num(); ++Index)
        {
            FUIDesignList& List = Model.Lists[Index];
            if (DesignFilter[0] != 0 && !ContainsIgnoreCase(List.Name.View(), DesignFilter))
            {
                continue;
            }
            ImGui::PushID(1000 + (int)Index);
            ImGui::AlignTextToFramePadding();
            ImGui::Text(LE_ICON_FORMAT_LIST_BULLETED " %s", *List.Name);
            ImGui::SameLine();
            int Rows = List.Rows.Num();
            ImGui::SetNextItemWidth(90.0f);
            const bool bClassBacked = ModelIndex < DesignObjectModels.Num() && DesignObjectModels[ModelIndex] != nullptr;
            if (ImGuiX::InputInt("rows", &Rows))
            {
                Rows = std::clamp(Rows, 0, 64);
                DesignRowCounts[RmlDataPanel::DesignMemberKey(Model.Name, List.Name)] = Rows;
                bDesignValuesUnsaved = true;
                if (bClassBacked)
                {
                    // The instance's own array is what the preview repeats, so it is rebuilt once the panel is drawn.
                    bDesignReloadPending = true;
                }
                else
                {
                    RmlDataPanel::ResizeDesignRows(List, Rows);
                    PagePreview->SetRows(ModelName, List.Name, List.Rows);
                }
            }
            ImGuiX::TextTooltip("How many items the preview repeats the data-for element for.");
            ImGui::SameLine();
            if (ImGui::SmallButton(LE_ICON_ARROW_LEFT_BOTTOM))
            {
                InsertSnippet(RmlDataPanel::DesignListSnippet(List).c_str());
            }
            ImGuiX::TextTooltip("Insert a data-for element showing every member at the code cursor");

            std::string Members;
            for (const FString& Member : List.Members)
            {
                Members += (Members.empty() ? "" : ", ") + std::string(*Member);
            }
            if (Members.empty())
            {
                ImGui::TextColored(RmlDataPanel::kDesignDimColor, "    each item is the value itself");
            }
            else
            {
                ImGui::TextColored(RmlDataPanel::kDesignDimColor, "    item.%s", Members.c_str());
            }
            ImGui::PopID();
        }

        for (int32 Index = 0; Index < Model.Commands.Num(); ++Index)
        {
            const FUIDesignCommand& Command = Model.Commands[Index];
            if (DesignFilter[0] != 0 && !ContainsIgnoreCase(Command.Name.View(), DesignFilter))
            {
                continue;
            }
            ImGui::PushID(2000 + (int)Index);
            const bool bJustRan = !FiredCommands.IsEmpty() && FiredCommands.Last().FindLast(Command.Name + "(", 0) == 0;
            std::string Params;
            for (int32 Param = 0; Param < Command.Params.Num(); ++Param)
            {
                Params += (Param > 0 ? ", " : "") + std::string(*Command.Params[Param]);
            }
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(bJustRan ? ImVec4(0.55f, 0.90f, 0.60f, 1.0f) : ImGui::GetStyleColorVec4(ImGuiCol_Text),
                LE_ICON_FUNCTION " %s(%s)", *Command.Name, Params.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton(LE_ICON_ARROW_LEFT_BOTTOM))
            {
                InsertSnippet(RmlDataPanel::DesignCommandSnippet(Command).c_str());
            }
            ImGuiX::TextTooltip("Insert data-event-click=\"{}(...)\" at the code cursor", *Command.Name);
            ImGui::PopID();
        }

        ImGui::PopID();
    }
}
