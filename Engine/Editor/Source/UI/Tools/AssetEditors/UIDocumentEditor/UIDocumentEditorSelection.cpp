#include "UIDocumentEditorTool.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "FileSystem/FileSystem.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Core/UIContext.h"
#include "UI/UIPreview.h"
#include "UI/UIScreen.h"

#include <imgui.h>

namespace Lumina
{
    // Named rather than anonymous, so a unity build merging this with the editor tool cannot collide on helper names.
    namespace RmlSelection
    {
        bool IsWrittenAt(const FUIElement& Element, const FUISource& Source)
        {
            return Element.Written.From == Source.From && Element.Written.Path == Source.Path;
        }

        int32 CountBefore(const FUIElement& Element)
        {
            int32 Before = 0;
            bool bReached = false;
            Element.Document->Root->ForEachBelow([&](const FUIElement& Each)
            {
                bReached |= &Each == &Element;
                Before += !bReached && IsWrittenAt(Each, Element.Written) ? 1 : 0;
            });
            return Before;
        }

        // The next one over in the text, past what loops and scripts added.
        const FUIElement* FindNeighbor(const FUIElement& Element, bool bAfter)
        {
            const FUIElement* At = bAfter ? Element.Next : Element.Prev;
            while (At && (At->Written.From < 0 || At->Written.Path != Element.Written.Path || IsWrittenAt(*At, Element.Written)))
            {
                At = bAfter ? At->Next : At->Prev;
            }
            return At;
        }

        RmlEditing::FSpan SpanOf(const FUIElement& Element)
        {
            return { size_t(Element.Written.From), size_t(Element.Written.To) };
        }
    }

    void FUIDocumentEditorTool::FollowSelection()
    {
        const FUIPageLock Pages;
        FUIScreen* Screen = Pages.FindScreen(PagePreview->GetScreen());
        if (!Screen)
        {
            return;
        }
        const FCodePosition Caret = CodeEditor.GetCursor();
        if (Inspector.Focus.Chosen != SeenElement)
        {
            SeenElement = Inspector.Focus.Chosen;
            Chosen = FPlace();
            if (const FUIElement* Element = Screen->Context.Resolve(SeenElement))
            {
                const FUIElement& Written = Element->FindWritten();
                Chosen = { Written.Written.Path, Written.Written.From, RmlSelection::CountBefore(Written) };
                ShowInCode(Written);
            }
            return;
        }
        if (bIsStylesheet || Caret == SeenCaret || !IsInSync())
        {
            return;
        }
        SeenCaret = Caret;
        const int32 At = int32(CodeEditor.GetDocument().PositionToOffset(Caret));
        const FName File(*VirtualPath);
        const FUIElement* Inner = nullptr;
        for (const TUniquePtr<FUIDocument>& Page : Screen->Context.GetDocuments())
        {
            Page->Root->ForEachBelow([&](const FUIElement& Each)
            {
                const FUISource& Source = Each.Written;
                if (Source.From < 0 || At < Source.From || At >= Source.To || Source.Path != File)
                {
                    return;
                }
                // What a loop is made from is never shown, its rows are.
                const bool bBetterRow = Inner && Source.From == Inner->Written.From && !Inner->IsShown() && Each.IsShown();
                if (!Inner || Source.From > Inner->Written.From || bBetterRow)
                {
                    Inner = &Each;
                }
            });
        }
        if (Inner && (Inner->Written.From != Chosen.From || Chosen.Path != File))
        {
            Inspector.Focus.Choose(Inner->Handle);
            SeenElement = Inner->Handle;
            Chosen = { File, Inner->Written.From, RmlSelection::CountBefore(*Inner) };
        }
    }

    void FUIDocumentEditorTool::ShowInCode(const FUIElement& Element)
    {
        const FUISource& Source = Element.FindWritten().Written;
        if (!bIsStylesheet && Source.From >= 0 && Source.Path == FName(*VirtualPath) && IsInSync())
        {
            CodeEditor.SetCursor(CodeEditor.GetDocument().OffsetToPosition(size_t(Source.From)));
            SeenCaret = CodeEditor.GetCursor();
        }
    }

    void FUIDocumentEditorTool::Choose(const FPlace& Place)
    {
        const FUIPageLock Pages;
        const FUIScreen* Screen = Pages.FindScreen(PagePreview->GetScreen());
        const FUIElement* Found = nullptr;
        int32 Before = 0;
        const FUISource Wanted{ .Path = Place.Path, .From = Place.From };
        for (int32 Index = 0; Screen && Place.From >= 0 && Index < Screen->Context.GetDocuments().Num(); ++Index)
        {
            Screen->Context.GetDocuments()[Index]->Root->ForEachBelow([&](const FUIElement& Each)
            {
                // A loop may have fewer rows by now, so the last one stands in for those that are gone.
                if (RmlSelection::IsWrittenAt(Each, Wanted) && Before++ <= Place.Repeat)
                {
                    Found = &Each;
                }
            });
        }
        Chosen = Found ? Place : FPlace();
        SeenElement = Found ? Found->Handle : 0;
        Inspector.Focus.Chosen = SeenElement;
    }

    void FUIDocumentEditorTool::RestoreSelection(const std::string& TextBefore)
    {
        FPlace Place = Chosen;
        if (Place.From >= 0 && Place.Path == FName(GetShownPath()))
        {
            const TOptional<size_t> Now = RmlEditing::Follow(TextBefore, ShownText, size_t(Place.From));
            Place.From = Now ? int32(*Now) : -1;
        }
        Choose(Place);
    }

    void FUIDocumentEditorTool::ApplyChange(const RmlEditing::FChange& Change)
    {
        const FCodeDocument& Document = CodeEditor.GetDocument();
        const FCodeTextEdit Edit{ .Range = { Document.OffsetToPosition(Change.From), Document.OffsetToPosition(Change.To) }, .Text = Change.Text };
        CodeEditor.ApplyEdits(TSpan<const FCodeTextEdit>(&Edit, 1));
        // The caret was moved along with the text, which nobody chose anything by.
        SeenCaret = CodeEditor.GetCursor();
        bBufferDirty = true;
    }

    void FUIDocumentEditorTool::WriteEdits()
    {
        if (ImGui::IsAnyItemActive() || (UnwrittenEdits.IsEmpty() && !NextChange))
        {
            return;
        }
        if (const TOptional<FNextChange> Next = std::exchange(NextChange, {}); Next && IsInSync())
        {
            ApplyChange(Next->Change);
            ReloadDocument();
            Choose({ FName(*VirtualPath), int32(Next->ChosenAfter), 0 });
            return;
        }

        bool bWrote = false;
        for (const FUnwrittenEdit& Waiting : std::exchange(UnwrittenEdits, {}))
        {
            const FUIInspectorEdit& Edit = Waiting.Edit;
            const FString Whole = CodeEditor.GetText();
            const std::string_view Text(*Whole, size_t(Whole.Len()));
            const TOptional<size_t> Tag = RmlEditing::Follow(ShownText, Text, Waiting.Tag);
            if (!Tag)
            {
                ImGuiX::Notifications::NotifyWarning("The code changed around that element in the meantime, so '{}' was not written into it.", Edit.Name);
                continue;
            }
            const TOptional<FStringView> Value = Edit.Value ? TOptional<FStringView>(Edit.Value->View()) : TOptional<FStringView>();
            const TOptional<RmlEditing::FChange> Change = Edit.Kind == FUIInspectorEdit::EKind::Property ? RmlEditing::SetStyle(Text, *Tag, Edit.Name, Value)
                : Edit.Kind == FUIInspectorEdit::EKind::Class ? RmlEditing::SetClass(Text, *Tag, Edit.Name, Value.IsSet())
                : RmlEditing::SetAttribute(Text, *Tag, Edit.Name, Value);
            if (Change)
            {
                ApplyChange(*Change);
                bWrote = true;
            }
            else if (!Value)
            {
                ImGuiX::Notifications::NotifyInfo("'{}' is not written on that element by itself. Data or a shorthand such as margin sets it.", Edit.Name);
            }
        }
        if (bWrote)
        {
            ReloadDocument();
        }
    }

    void FUIDocumentEditorTool::DrawElementMenu(const FUIElement& Element)
    {
        if (ImGui::MenuItem(LE_ICON_CODE_TAGS " Go to the code"))
        {
            ShowInCode(Element);
            CodeEditor.Focus();
        }
        ImGui::Separator();
        const bool bCanChange = IsInSync() && Element.Parent != nullptr;
        const RmlEditing::FSpan Own = RmlSelection::SpanOf(Element);
        const std::string_view Text = ShownText;
        if (ImGui::MenuItem(LE_ICON_CONTENT_DUPLICATE " Duplicate", nullptr, false, bCanChange))
        {
            RmlEditing::FChange Change = RmlEditing::Duplicate(Text, Own);
            const size_t CopyAt = Own.To + size_t(Change.Text.Len()) - (Own.To - Own.From);
            NextChange = FNextChange{ Move(Change), CopyAt };
        }
        const auto MoveItem = [&](const char* Label, bool bAfter)
        {
            const FUIElement* Neighbor = bCanChange ? RmlSelection::FindNeighbor(Element, bAfter) : nullptr;
            if (ImGui::MenuItem(Label, nullptr, false, Neighbor != nullptr))
            {
                const RmlEditing::FSpan Other = RmlSelection::SpanOf(*Neighbor);
                NextChange = bAfter ? FNextChange{ RmlEditing::Swap(Text, Own, Other), Own.From + Other.To - Own.To } : FNextChange{ RmlEditing::Swap(Text, Other, Own), Other.From };
            }
        };
        MoveItem(LE_ICON_ARROW_UP " Move up", false);
        MoveItem(LE_ICON_ARROW_DOWN " Move down", true);
        if (ImGui::MenuItem(LE_ICON_DELETE " Delete from the code", nullptr, false, bCanChange))
        {
            const FUISource& Around = Element.Parent->FindWritten().Written;
            NextChange = FNextChange{ RmlEditing::Remove(Text, Own), size_t(Math::Max(Around.From, 0)) };
        }
    }

    void FUIDocumentEditorTool::MarkProblems()
    {
        TVector<FCodeDiagnostic> Marks;
        for (const FUIDiagnostic& Problem : Problems)
        {
            if (Problem.Line > 0 && Problem.Path == FName(*VirtualPath))
            {
                Marks.Add({ { { Problem.Line - 1, 0 }, { Problem.Line, 0 } }, Problem.Message, Problem.bError ? ECodeSeverity::Error : ECodeSeverity::Warning });
            }
        }
        CodeEditor.SetExternalDiagnostics(Move(Marks));
    }

    void FUIDocumentEditorTool::DrawProblemsPanel()
    {
        if (Problems.IsEmpty())
        {
            ImGui::TextDisabled(LE_ICON_CHECK_CIRCLE_OUTLINE " No problems.");
            return;
        }
        if (!ImGui::BeginTable("##Problems", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit))
        {
            return;
        }
        ImGui::TableSetupColumn("Kind", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Where", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("What", ImGuiTableColumnFlags_WidthStretch);
        for (int32 Index = 0; Index < Problems.Num(); ++Index)
        {
            const FUIDiagnostic& Problem = Problems[Index];
            ImGui::PushID(Index);
            ImGui::TableNextColumn();
            ImGui::TextColored(Problem.bError ? EditorColors::Danger() : EditorColors::Warning(), "%s", Problem.bError ? LE_ICON_CLOSE_CIRCLE_OUTLINE : LE_ICON_ALERT_OUTLINE);
            ImGui::TableNextColumn();
            const bool bHere = Problem.Path.IsNone() || Problem.Path == FName(*VirtualPath);
            const FString Where = Problem.Line == 0 ? FString(bHere ? FStringView() : VFS::FileName(*Problem.Path)) : bHere ? Format("line {}", Problem.Line) : Format("{}:{}", VFS::FileName(*Problem.Path), Problem.Line);
            if (ImGui::Selectable(*Format("{}##Row", Where), false, ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap) && Problem.Line > 0)
            {
                Inspector.Focus.OpenSource(*Problem.Path, Problem.Line);
            }
            ImGui::TableNextColumn();
            ImGui::TextWrapped("%s", *Problem.Message);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
}
