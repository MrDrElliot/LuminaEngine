#include "AssetSearchDialog.h"

#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/Algorithm.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Scripting/DotNet/DotNetHost.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "UI/Tools/EditorToolContext.h"

namespace Lumina
{
    void ShowAssetSearch(IEditorToolContext& Context)
    {
        // A package has a thumbnail and its own editor, while a loose file opens by path.
        enum class EOpenAs : uint8
        {
            Package,
            FileEditor,
            ScriptEditor,
        };

        // The list cannot change while a modal is up, and re-walking the registry per keystroke is waste.
        struct FEntry
        {
            FGuid        GUID;
            FFixedString Name;
            FFixedString Path;
            // Precomputed, since the alternative is interning the path on every visible row every frame.
            FName        PathName;
            EOpenAs      OpenAs = EOpenAs::Package;
            // A script opens in the external editor, which needs its disk path rather than the virtual one shown.
            FString      DiskPath;
        };

        TVector<FEntry> Entries;
        for (const FAssetDataPtr& Asset : FAssetRegistry::Get().FindByPredicate([](const FAssetData&) { return true; }))
        {
            Entries.Emplace(Asset->AssetGUID, FFixedString(*Asset->AssetName), Asset->Path,
                            FName(*Asset->Path));
        }

        for (const FTextAssetDataPtr& Text : FAssetRegistry::Get().GetTextAssetsOfKind(ETextAssetKind::None))
        {
            const FStringView FileName = VFS::FileName(FStringView(*Text->Path, Text->Path.Len()));
            Entries.Emplace(Text->Guid, FFixedString(FileName.GetData(), FileName.Len()), Text->Path, FName(), EOpenAs::FileEditor);
        }

        TVector<FString> ScriptFiles;
        DotNet::GatherScriptSourceFiles(ScriptFiles);
        for (FString& Script : ScriptFiles)
        {
            const FStringView   DiskPath(*Script, Script.Len());
            const FStringView   FileName    = VFS::FileName(DiskPath);
            const FStringView   Parent      = VFS::Parent(DiskPath, true);
            if (FileName.EndsWith(".generated.cs") ||
                (VFS::FileName(Parent) == "Generated" && VFS::FileName(VFS::Parent(Parent, true)) == "Scripts"))
            {
                continue;
            }
            const FFixedString  VirtualPath = VFS::ResolveToVirtualPath(DiskPath);
            Entries.Emplace(FGuid(), FFixedString(FileName.GetData(), FileName.Len()),
                            VirtualPath.IsEmpty() ? FFixedString(*Script) : VirtualPath, FName(),
                            EOpenAs::ScriptEditor, Move(Script));
        }

        if (Entries.IsEmpty())
        {
            ImGuiX::Notifications::NotifyWarning("No assets to open.");
            return;
        }

        Algo::Sort(Entries, [](const FEntry& A, const FEntry& B)
        {
            return strcmp(*A.Name, *B.Name) < 0;
        });

        Context.PushModal("Open Asset", ImVec2(720.0f, 520.0f),
            [&Context, Entries = Move(Entries), Filter = ImGuiTextFilter(), Selected = 0, bFocusPending = true]() mutable -> bool
        {
            // Focus the box on the first frame so the modal is type-to-search with no click.
            if (bFocusPending)
            {
                ImGui::SetKeyboardFocusHere();
                bFocusPending = false;
            }

            ImGui::SetNextItemWidth(-1.0f);
            Filter.Draw("##AssetSearch");
            if (!Filter.IsActive())
            {
                const ImVec2 TextPos = ImGui::GetItemRectMin() + ImGui::GetStyle().FramePadding + ImVec2(2.0f, 0.0f);
                ImGui::GetWindowDrawList()->AddText(TextPos, EditorColors::U32(EditorColors::TextMuted()),
                    LE_ICON_FILE_SEARCH " Search assets...");
            }

            // Rebuilt each frame, since the filter changes per keystroke over a few thousand short strings.
            TVector<const FEntry*> Matches;
            Matches.Reserve(Entries.Num());
            for (const FEntry& Entry : Entries)
            {
                if (ImGuiX::PassSearchFilter(Filter, *Entry.Name) || ImGuiX::PassSearchFilter(Filter, *Entry.Path))
                {
                    Matches.Add(&Entry);
                }
            }

            if (Matches.IsEmpty())
            {
                Selected = 0;
            }
            else
            {
                Selected = Math::Clamp(Selected, 0, Matches.Num() - 1);
            }

            // Arrows move the selection while focus stays in the text box, so the flow stays keyboard-only.
            bool bScrollToSelected = false;
            if (!Matches.IsEmpty())
            {
                if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, true))
                {
                    Selected = (Selected + 1) % Matches.Num();
                    bScrollToSelected = true;
                }
                if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, true))
                {
                    Selected = (Selected + Matches.Num() - 1) % Matches.Num();
                    bScrollToSelected = true;
                }
            }

            bool bChosen = !Matches.IsEmpty() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);

            ImGui::Separator();

            const float Scale     = ImGuiX::GetUIScale();
            const float ThumbSize = 32.0f * Scale;
            const float RowPad    = 6.0f * Scale;
            const float RowHeight = ThumbSize + RowPad * 2.0f;

            const FString GenericAssetIcon = Paths::GetEngineResourceDirectory() + "/Textures/Asset.png";

            const float FooterHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y;
            if (ImGui::BeginChild("##Results", ImVec2(0.0f, -FooterHeight)))
            {
                // Asking for a thumbnail QUEUES it, so walking every match would hand over the whole project.
                ImGuiListClipper Clipper;
                Clipper.Begin(Matches.Num(), RowHeight);
                if (!Matches.IsEmpty())
                {
                    // The selection can sit outside the visible range, and SetScrollHereY needs a submitted item.
                    Clipper.IncludeItemByIndex(Selected);
                }

                while (Clipper.Step())
                {
                    for (int32 i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                    {
                        const FEntry& Entry = *Matches[i];
                        ImGui::PushID(i);

                        const ImVec2 RowMin = ImGui::GetCursorScreenPos();

                        if (ImGui::Selectable("##Row", i == Selected, ImGuiSelectableFlags_AllowDoubleClick,
                                              ImVec2(0.0f, RowHeight)))
                        {
                            Selected = i;
                            bChosen  = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                        }

                        if (i == Selected && bScrollToSelected)
                        {
                            ImGui::SetScrollHereY(0.5f);
                        }

                        // The row is one full-height Selectable, so real widgets on top would steal the hover.
                        ImDrawList* DrawList = ImGui::GetWindowDrawList();

                        // A miss starts the async resolve and draws the generic icon, same as the content browser tiles.
                        ImTextureRef Thumbnail = ImGuiX::ToImTextureRef(GenericAssetIcon);
                        FPackageThumbnail* Ready = Entry.OpenAs == EOpenAs::Package
                            ? FThumbnailManager::Get().GetThumbnailForPackage(Entry.PathName) : nullptr;
                        if (Ready != nullptr)
                        {
                            Thumbnail = ImGuiX::ToImTextureRef(Ready->LoadedImage);
                        }

                        const ImVec2 ThumbMin(RowMin.x + RowPad, RowMin.y + RowPad);
                        DrawList->AddImage(Thumbnail, ThumbMin, ImVec2(ThumbMin.x + ThumbSize, ThumbMin.y + ThumbSize));

                        const float LineHeight = ImGui::GetTextLineHeight();
                        const float TextX      = ThumbMin.x + ThumbSize + RowPad * 2.0f;
                        const float TextTop    = RowMin.y + (RowHeight - LineHeight * 2.0f) * 0.5f;

                        DrawList->AddText(ImVec2(TextX, TextTop),
                                          EditorColors::U32(EditorColors::TextPrimary()), *Entry.Name);
                        FStringView PathText(*Entry.Path, Entry.Path.Len());
                        if (PathText.EndsWith(".lasset"))
                        {
                            PathText.RemoveSuffix(7);
                        }
                        DrawList->AddText(ImVec2(TextX, TextTop + LineHeight),
                                          EditorColors::U32(EditorColors::TextMuted()), PathText.GetData(), PathText.GetData() + PathText.Len());

                        ImGui::PopID();
                    }
                }
            }
            ImGui::EndChild();

            ImGuiX::Text("{} asset(s)", (uint32)Matches.Num());
            ImGui::SameLine();
            ImGui::TextColored(EditorColors::TextMuted(), "  Enter or double-click to open, Esc to cancel");

            if (bChosen)
            {
                const FEntry& Chosen = *Matches[Selected];
                switch (Chosen.OpenAs)
                {
                case EOpenAs::Package:
                    Context.OpenAssetEditor(Chosen.GUID);
                    break;
                case EOpenAs::FileEditor:
                    Context.OpenFileEditor(FStringView(*Chosen.Path, Chosen.Path.Len()));
                    break;
                case EOpenAs::ScriptEditor:
                    Context.OpenScriptEditor(FStringView(*Chosen.DiskPath, Chosen.DiskPath.Len()));
                    break;
                }
                return true;
            }

            return ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        });
    }
}
