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
    namespace
    {
        constexpr float kCommentHeaderHeight = 34.0f;
        constexpr float kCommentRounding     = 8.0f;
        constexpr float kCommentPadding      = 12.0f;
        constexpr float kCommentMinWidth     = 160.0f;
        constexpr float kCommentMinHeight    = 60.0f;
        constexpr float kCommentWrapMargin   = 32.0f;

        ImU32 ScaleCommentAlpha(ImU32 Color, float Scale)
        {
            const uint32 Alpha = (uint32)Math::Clamp((float)((Color >> IM_COL32_A_SHIFT) & 0xFF) * Scale, 0.0f, 255.0f);
            return (Color & ~IM_COL32_A_MASK) | (Alpha << IM_COL32_A_SHIFT);
        }

        // Breaks at spaces and at the text's own newlines, and splits a word only when it is wider than a whole line.
        void WrapWords(ImFont* Font, float FontSize, const FString& Text, float MaxWidth, TVector<FString>& OutLines)
        {
            OutLines.Reset();
            auto Measure = [Font, FontSize](const FString& Line)
            {
                return Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, *Line, *Line + Line.Len()).x;
            };

            int32 ParagraphStart = 0;
            while (ParagraphStart <= Text.Len())
            {
                int32 ParagraphEnd = Text.Find('\n', ParagraphStart);
                if (ParagraphEnd == Constants::kIndexNone)
                {
                    ParagraphEnd = Text.Len();
                }

                FString Line;
                int32 WordStart = ParagraphStart;
                while (WordStart < ParagraphEnd)
                {
                    int32 WordEnd = Text.Find(' ', WordStart);
                    if (WordEnd == Constants::kIndexNone || WordEnd > ParagraphEnd)
                    {
                        WordEnd = ParagraphEnd;
                    }
                    const FString Word = Text.Mid(WordStart, WordEnd - WordStart);
                    const FString Candidate = Line.IsEmpty() ? Word : Line + " " + Word;
                    if (Line.IsEmpty() || Measure(Candidate) <= MaxWidth)
                    {
                        Line = Candidate;
                    }
                    else
                    {
                        OutLines.Add(Line);
                        Line = Word;
                    }
                    WordStart = WordEnd + 1;
                }
                OutLines.Add(Line);
                ParagraphStart = ParagraphEnd + 1;
            }
        }

        // Cuts a line that does not fit at a whole character and ends it with an ellipsis.
        void AddTextEllipsized(ImDrawList* DrawList, ImFont* Font, float FontSize, ImVec2 Position, ImU32 Color, const FString& Text, float MaxWidth)
        {
            const char* Begin = *Text;
            const char* End   = Begin + Text.Len();
            if (Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Begin, End).x <= MaxWidth)
            {
                DrawList->AddText(Font, FontSize, Position, Color, Begin, End);
                return;
            }

            constexpr const char* Ellipsis = "...";
            const float EllipsisWidth = Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Ellipsis).x;
            while (End > Begin && Font->CalcTextSizeA(FontSize, FLT_MAX, 0.0f, Begin, End).x + EllipsisWidth > MaxWidth)
            {
                do
                {
                    --End;
                }
                while (End > Begin && (*End & 0xC0) == 0x80);
            }

            FString Shown(Begin, IntCastChecked<int32>(End - Begin));
            Shown += Ellipsis;
            DrawList->AddText(Font, FontSize, Position, Color, *Shown, *Shown + Shown.Len());
        }
    }

    namespace
    {
        // Tied wires are stored as output and input pin id pairs, the same halves a link id packs.
        uint64 GetTiedLinkID(const SGraphZipTie& Tie, int32 Pair)
        {
            return ((uint64)Tie.Links[Pair * 2] << 32) | (uint64)Tie.Links[Pair * 2 + 1];
        }

        template<typename TPredicate>
        bool RetainTiedLinks(SGraphZipTie& Tie, TPredicate Keep)
        {
            TVector<uint32> Kept;
            for (int32 Pair = 0; Pair < Tie.Links.Num() / 2; ++Pair)
            {
                if (Keep(GetTiedLinkID(Tie, Pair)))
                {
                    Kept.Add(Tie.Links[Pair * 2]);
                    Kept.Add(Tie.Links[Pair * 2 + 1]);
                }
            }
            const bool bChanged = Kept.Num() != Tie.Links.Num();
            Tie.Links = Move(Kept);
            return bChanged;
        }
    }

    void CEdNodeGraph::SubmitZipTies()
    {
        TVector<uint64> LinkIDs;
        for (SGraphZipTie& Tie : ZipTies)
        {
            LinkIDs.Reset();
            for (int32 Pair = 0; Pair < Tie.Links.Num() / 2; ++Pair)
            {
                LinkIDs.Add(GetTiedLinkID(Tie, Pair));
            }

            ImVec2 Position(Tie.X, Tie.Y);
            Editor.ZipTie(Tie.ID, Position, LinkIDs);
            if (Position.x != Tie.X || Position.y != Tie.Y)
            {
                Tie.X = Position.x;
                Tie.Y = Position.y;
                bLayoutChangedSinceImage = true;
            }
        }
    }

    void CEdNodeGraph::AddZipTie(const TVector<TPair<CEdNodeGraphPin*, CEdNodeGraphPin*>>& Links, ImVec2 CanvasPos)
    {
        if (Links.IsEmpty())
        {
            return;
        }

        SGraphZipTie NewTie;
        NewTie.X = CanvasPos.x;
        NewTie.Y = CanvasPos.y;

        for (const auto& [InputPin, OutputPin] : Links)
        {
            NewTie.Links.Add(OutputPin->GetPinGUID());
            NewTie.Links.Add(InputPin->GetPinGUID());
        }

        // A wire passes through every tie it is in, so the new tie leaves the others as they were.
        for (const SGraphZipTie& Tie : ZipTies)
        {
            NewTie.ID = Math::Max(NewTie.ID, Tie.ID);
        }
        ++NewTie.ID;
        ZipTies.Add(Move(NewTie));
        NotifyCosmeticChange();
    }

    void CEdNodeGraph::PruneZipTies()
    {
        if (ZipTies.IsEmpty())
        {
            return;
        }

        TVector<TPair<CEdNodeGraphPin*, CEdNodeGraphPin*>> Links;
        CollectLinks(Links);
        THashSet<uint64> Live;
        for (const auto& [InputPin, OutputPin] : Links)
        {
            Live.Add(MakeLinkID(InputPin, OutputPin));
        }

        bool bChanged = false;
        for (SGraphZipTie& Tie : ZipTies)
        {
            bChanged |= RetainTiedLinks(Tie, [&Live](uint64 LinkID) { return Live.Contains(LinkID); });
        }

        const int32 TieCount = ZipTies.Num();
        ZipTies.RemoveAll([](const SGraphZipTie& Tie) { return Tie.Links.IsEmpty(); });
        if (bChanged || TieCount != ZipTies.Num())
        {
            NotifyCosmeticChange();
        }
    }

    void CEdNodeGraph::HandleCommentShortcut()
    {
        const ImGuiIO& IO = ImGui::GetIO();
        const bool bCanTakeKey = !ImGui::IsAnyItemActive() && ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows)
            && !IO.KeyCtrl && !IO.KeyShift && !IO.KeyAlt;

        if (bCanTakeKey && ImGui::IsKeyPressed(ImGuiKey_C, false) && Editor.GetSelectedNodeCount() > 0)
        {
            bCommentKeyArmed = true;
        }

        if (bCommentKeyArmed && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            bCommentKeyArmed = false;
        }

        if (bCommentKeyArmed && ImGui::IsKeyReleased(ImGuiKey_C))
        {
            bCommentKeyArmed = false;
            if (bCanTakeKey)
            {
                WrapSelectionInComment();
            }
        }
    }

    CEdNode_Comment* CEdNodeGraph::WrapSelectionInComment()
    {
        ImVec2 BoundsMin(FLT_MAX, FLT_MAX);
        ImVec2 BoundsMax(-FLT_MAX, -FLT_MAX);
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            if (NodeRef.IsValid() && Editor.IsNodeSelected(NodeRef->GetNodeID()))
            {
                const ImRect Bounds = GetNodeBounds(NodeRef.Get());
                BoundsMin = ImMin(BoundsMin, Bounds.Min);
                BoundsMax = ImMax(BoundsMax, Bounds.Max);
            }
        }

        const CEdNode_Comment* Defaults = CEdNode_Comment::StaticClass()->GetDefaultObject<CEdNode_Comment>();
        ImVec2 Position = Editor.ScreenToCanvas(ImGui::GetMousePos());
        ImVec2 Size(Defaults->Width, Defaults->Height);
        if (BoundsMin.x <= BoundsMax.x)
        {
            Position = ImVec2(BoundsMin.x - kCommentWrapMargin, BoundsMin.y - kCommentWrapMargin - kCommentHeaderHeight);
            Size     = BoundsMax - BoundsMin + ImVec2(kCommentWrapMargin * 2.0f, kCommentWrapMargin * 2.0f);
        }

        SetPendingEditLabel("Add Comment");
        CEdNode_Comment* Comment = Cast<CEdNode_Comment>(SpawnNode(CEdNode_Comment::StaticClass(), Position.x, Position.y));
        if (Comment == nullptr)
        {
            return nullptr;
        }

        Comment->Width  = Math::Max(Size.x, kCommentMinWidth);
        Comment->Height = Math::Max(Size.y, kCommentMinHeight);

        // Named straight away, since a comment's whole point is its text.
        BeginRenameNode(Comment);
        return Comment;
    }

    void CEdNodeGraph::DrawCommentNode(CEdNode_Comment* Comment)
    {
        using namespace ImGuiX::Font;

        const int64 ID = Comment->GetNodeID();
        ImVec2 BodySize(Math::Max(Comment->Width, kCommentMinWidth), Math::Max(Comment->Height, kCommentMinHeight));

        // The description lives in the title bar, which grows to fit it, so the nodes inside never cover it.
        TVector<FString> DescriptionLines;
        float DescriptionLineHeight = 0.0f;
        float HeaderHeight = kCommentHeaderHeight;
        if (!Comment->Description.IsEmpty())
        {
            PushFont(EFont::Small);
            DescriptionLineHeight = ImGui::GetTextLineHeight();
            WrapWords(ImGui::GetFont(), ImGui::GetFontSize(), Comment->Description, BodySize.x - kCommentPadding * 2.0f, DescriptionLines);
            PopFont();
            HeaderHeight += DescriptionLineHeight * (float)DescriptionLines.Num() + kCommentPadding * 0.5f;
        }

        ImVec2 Position(Comment->GetNodeX(), Comment->GetNodeY());
        Editor.Comment(ID, Position, BodySize, HeaderHeight, ImVec2(kCommentMinWidth, kCommentMinHeight));
        SyncNodePosition(Comment, Position);
        if (BodySize.x != Comment->Width || BodySize.y != Comment->Height)
        {
            Comment->Width  = BodySize.x;
            Comment->Height = BodySize.y;
            bLayoutChangedSinceImage = true;
        }

        ImDrawList* DrawList = Editor.GetNodeBackgroundDrawList(ID);
        if (DrawList == nullptr)
        {
            return;
        }

        const ImVec2 Min       = Position;
        const ImVec2 Max       = Min + ImVec2(BodySize.x, HeaderHeight + BodySize.y);
        const ImVec2 HeaderMax = ImVec2(Max.x, Min.y + HeaderHeight);
        const bool   bSelected = Editor.IsNodeSelected(ID);
        const bool   bHovered  = Editor.GetHoveredNode() == ID;

        DrawList->AddRectFilled(Min + ImVec2(0.0f, 3.0f), Max + ImVec2(0.0f, 6.0f), IM_COL32(0, 0, 0, 38), kCommentRounding + 2.0f);
        DrawList->AddRectFilled(Min, Max, Comment->GetTint(bSelected ? 0.20f : 0.13f), kCommentRounding);
        DrawList->AddRectFilled(Min, HeaderMax, Comment->GetTint(0.95f), kCommentRounding, ImDrawFlags_RoundCornersTop);
        DrawList->AddRectFilled(Min, ImVec2(HeaderMax.x, Min.y + kCommentHeaderHeight * 0.5f), IM_COL32(255, 255, 255, 22), kCommentRounding, ImDrawFlags_RoundCornersTop);
        DrawList->AddLine(ImVec2(Min.x + 1.0f, HeaderMax.y), ImVec2(HeaderMax.x - 1.0f, HeaderMax.y), IM_COL32(0, 0, 0, 80), 1.0f);
        DrawList->AddRect(Min, Max, Comment->GetTint(bHovered || bSelected ? 1.0f : 0.7f), kCommentRounding, bSelected ? 2.5f : 1.5f);

        const ImU32 TitleColor = Comment->GetTitleTextColor();
        DrawList->PushClipRect(Min, HeaderMax, true);
        {
            PushFont(EFont::MediumBold);
            const float  FontSize = ImGui::GetFontSize();
            const float  TextY    = Min.y + (kCommentHeaderHeight - FontSize) * 0.5f;
            const ImVec2 IconPos(Min.x + kCommentPadding, TextY);
            DrawList->AddText(ImGui::GetFont(), FontSize, IconPos, ScaleCommentAlpha(TitleColor, 0.85f), LE_ICON_COMMENT_TEXT_OUTLINE);
            const float TitleX = IconPos.x + ImGui::CalcTextSize(LE_ICON_COMMENT_TEXT_OUTLINE).x + 8.0f;
            AddTextEllipsized(DrawList, ImGui::GetFont(), FontSize, ImVec2(TitleX, TextY), TitleColor, Comment->Title, Max.x - kCommentPadding - TitleX);
            PopFont();

            if (!DescriptionLines.IsEmpty())
            {
                PushFont(EFont::Small);
                const ImU32 DescriptionColor = ScaleCommentAlpha(TitleColor, 0.78f);
                ImVec2 LinePos(Min.x + kCommentPadding, Min.y + kCommentHeaderHeight - 6.0f);
                for (const FString& Line : DescriptionLines)
                {
                    DrawList->AddText(ImGui::GetFont(), ImGui::GetFontSize(), LinePos, DescriptionColor, *Line, *Line + Line.Len());
                    LinePos.y += DescriptionLineHeight;
                }
                PopFont();
            }
        }
        DrawList->PopClipRect();

        // Three short strokes in the corner say the box resizes from there.
        const ImU32 GripColor = Comment->GetTint(bHovered ? 1.0f : 0.6f);
        for (int32 Stroke = 1; Stroke <= 3; ++Stroke)
        {
            const float Offset = 4.0f * (float)Stroke;
            DrawList->AddLine(ImVec2(Max.x - 4.0f - Offset, Max.y - 4.0f), ImVec2(Max.x - 4.0f, Max.y - 4.0f - Offset), GripColor, 1.5f);
        }
    }

    void CEdNodeGraph::DrawCommentHints()
    {
        using namespace ImGuiX::Font;

        // Once the canvas is too far out to read a comment's own title, it is restated at screen size over the comment.
        const float Fade = Math::Saturate((0.65f - Editor.GetZoom()) / 0.25f);
        if (Fade <= 0.0f)
        {
            return;
        }

        ImDrawList* DrawList = ImGui::GetWindowDrawList();
        PushFont(EFont::LargeBold);
        for (const TStrongObjectPtr<CEdGraphNode>& NodeRef : Nodes)
        {
            if (!NodeRef.IsValid() || !NodeRef->IsCommentNode())
            {
                continue;
            }

            const CEdNode_Comment* Comment = static_cast<const CEdNode_Comment*>(NodeRef.Get());
            const ImRect Bounds = GetNodeBounds(Comment);
            const ImVec2 Min    = Editor.CanvasToScreen(Bounds.Min);
            const ImVec2 Max    = Editor.CanvasToScreen(Bounds.Max);
            DrawList->AddRect(Min, Max, Comment->GetTint(0.9f * Fade), 4.0f, 2.0f);

            const FString& Title    = Comment->Title;
            const ImVec2   TextSize = ImGui::CalcTextSize(*Title, *Title + Title.Len());

            // Laid over the comment's own title bar, so it can never land on a neighboring comment.
            const ImVec2 BarMax(Max.x, Min.y + TextSize.y + 12.0f);
            DrawList->AddRectFilled(Min, BarMax, Comment->GetTint(Fade), 4.0f, ImDrawFlags_RoundCornersTop);
            DrawList->PushClipRect(Min, BarMax, true);
            DrawList->AddText(ImVec2(Min.x + 12.0f, Min.y + 6.0f), ScaleCommentAlpha(Comment->GetTitleTextColor(), Fade), *Title, *Title + Title.Len());
            DrawList->PopClipRect();
        }
        PopFont();
    }
}
