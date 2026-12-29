#include "ContentBrowserEditorTool.h"
#include "Core/CoreEditorDelegates.h"

#include "Asset/AssetOps.h"
#include "BulkRename.h"
#include "EditorAssetActions.h"
#include "EditorToolContext.h"
#include "ReplaceReferencesModal.h"
#include "Assets/AssetManager/AssetManager.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetRegistry/TextAssetTypes.h"
#include "Assets/AssetRegistry/TextAssetSidecar.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Assets/Factories/Factory.h"
#include "Assets/AssetTypes/Prefabs/Prefab.h"
#include "Core/Object/Package/Package.h"
#include "Tools/Import/ImportPaths.h"
#include "Core/Object/ObjectIterator.h"
#include "Core/Progress/SlowTask.h"
#include "Tools/Import/Importer.h"
#include "UI/Properties/PropertyTable.h"
#include "FileSystem/FileSystem.h"
#include "Paths/Paths.h"
#include "Platform/Process/PlatformProcess.h"
#include "TaskSystem/ParallelSort.h"
#include "TaskSystem/TaskSystem.h"
#include "TaskSystem/ThreadedCallback.h"
#include "Tools/Dialogs/Dialogs.h"
#include "Tools/UI/ImGui/ImGuiFonts.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Tools/UI/ImGui/ImGuiXNumeric.h"
#include "Tools/Export/AssetExport.h"
#include "World/WorldManager.h"
#include "World/ExternalEntities/ExternalEntities.h"
#include <string.h>
#include <cstdarg>
#include "Platform/Filesystem/PlatformFilesystem.h"
#include <fstream>
#include <iterator>
#include <string>
#include <Assets/AssetRegistry/AssetData.h>
#include "Containers/Vector.h"
#include <Containers/Function.h>
#include <Containers/String.h>
#include <Core/Math/Hash/Hash.h>
#include <Core/Object/Class.h>
#include <Core/Object/Object.h>
#include <Core/Object/ObjectCore.h>
#include <Core/Templates/LuminaTemplate.h>
#include <Events/Event.h>
#include <FileSystem/FileInfo.h>
#include <Memory/SmartPtr.h>
#include <Core/Plugin/MountRoots.h>
#include <Core/Plugin/Plugin.h>
#include <Core/Plugin/PluginManager.h>
#include <Memory/SmartPtr.h>
#include <Platform/Filesystem/DirectoryWatcher.h>
#include <Platform/GenericPlatform.h>
#include <Platform/Platform.h>
#include <Tools/UI/ImGui/ImGuiDesignIcons.h>
#include <Tools/UI/ImGui/Widgets/TileViewWidget.h>
#include <Tools/UI/ImGui/Widgets/TreeListView.h>
#include <imgui.h>
#include <imgui_internal.h>
#include "Core/Object/Package/Thumbnail/PackageThumbnail.h"
#include "Thumbnails/ThumbnailManager.h"
#include "Assets/AssetEvents.h"
#include <LuminaEditor.h>
#include "Scripting/DotNet/DotNetHost.h"
#include <atomic>

#include "Config/Config.h"
#include "Core/Object/ObjectCore.h"
#include "Settings/EditorFavorites.h"
#include "Settings/EditorSettings.h"
#include "Containers/StringFormat.h"
#include "UI/CodeEditor/Languages/CSharpScriptLanguage.h"

namespace Lumina
{
    namespace ContentBrowserEditorToolInternal
    {
        struct FPendingOSDrop
        {
            FFixedString Path;
            ImVec2 MousePos;
        };

        struct FPendingRename
        {
            FFixedString OldName;
            FFixedString NewName;
        };

        struct FPendingDestroy
        {
            FFixedString PendingDestroy;
        };

        struct FContentBrowserListViewItemData
        {
            FFixedString Path;
        };

        static FStringView GetDeliveredDragDropSourcePath()
        {
            const DragDrop::FPayload* Peek = DragDrop::PeekPayload();
            if (Peek == nullptr || !DragDrop::IsDelivered())
            {
                return FStringView();
            }

            if (Peek->Kind == DragDrop::EPayloadKind::Asset)
            {
                return FStringView(*Peek->AssetPath, Peek->AssetPath.Len());
            }

            if (Peek->Kind == DragDrop::EPayloadKind::File)
            {
                return FStringView(*Peek->FilePath, Peek->FilePath.Len());
            }

            return FStringView();
        }

        // Resolved once at construction, so the draw loop never reparses or reclassifies the file.
        enum class EIconKind : uint8
        {
            Directory,
            Asset,
            CSharpScript,
            Markup,
            Stylesheet,
            Audio,
            Generic,
        };

        class FContentBrowserTileViewItem : public FTileViewItem
        {
        public:

            // Refers into the browser's folder listing, which is only rebuilt after every tile is gone.
            FContentBrowserTileViewItem(FTileViewItem* InParent, const VFS::FFileInfo& InInfo, bool bInProtected, FName InTypeLabel, bool bInMissingType, FHoverTooltipCache& InTooltipCache)
                : FTileViewItem(InParent)
                , bProtected(bInProtected)
                , bMissingType(bInMissingType)
                , TypeLabel(InTypeLabel)
                , FileInfo(&InInfo)
                , TooltipCache(&InTooltipCache)
                , IconKind(ClassifyIcon(InInfo))
            {
            }

            void SetDragDropPayloadData() const override
            {
                if (FileInfo->IsLAsset())
                {
                    FStringView Path(*FileInfo->VirtualPath, FileInfo->VirtualPath.Len());
                    if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
                    {
                        DragDrop::SetAssetPayload(*Data);
                        return;
                    }
                }
                DragDrop::SetFilePayload(FStringView(*FileInfo->VirtualPath, FileInfo->VirtualPath.Len()));
            }

            void DrawTooltip() const override;
            
            NODISCARD bool HasContextMenu() override { return true; }

            NODISCARD FStringView GetName() const override
            {
                return FileInfo->IsLAsset() ? VFS::AssetName(FileInfo->PathSource) : VFS::FileName(FileInfo->PathSource, true);
            }
            
            NODISCARD const VFS::FFileInfo& GetFileInfo() const { return *FileInfo; }
            NODISCARD FStringView GetPathSource() const { return FileInfo->PathSource; }
            NODISCARD FStringView GetVirtualPath() const { return FileInfo->VirtualPath; }
            NODISCARD bool IsAsset() const { return FileInfo->IsLAsset(); }
            NODISCARD bool IsDirectory() const { return FileInfo->IsDirectory(); }
            NODISCARD FString GetExtension() const { return FileInfo->GetExt(); }
            NODISCARD bool IsProtected() const { return bProtected; }
            NODISCARD bool IsMissingType() const { return bMissingType; }
            NODISCARD EIconKind GetIconKind() const { return IconKind; }

            NODISCARD FStringView GetTypeLabel() const override
            {
                const char* Label = TypeLabel.IsNone() ? nullptr : *TypeLabel;
                return Label != nullptr ? FStringView(Label) : FStringView();
            }

        private:

            static EIconKind ClassifyIcon(const VFS::FFileInfo& Info)
            {
                if (Info.IsDirectory()) { return EIconKind::Directory; }
                if (Info.IsLAsset())    { return EIconKind::Asset; }

                const int32 Dot = Info.Name.FindLastOf('.');
                const FStringView Ext = Dot == Constants::kIndexNone ? FStringView() : FStringView(*Info.Name + Dot, Info.Name.Len() - Dot);
                if (Ext == ".rml")  { return EIconKind::Markup; }
                if (Ext == ".rcss") { return EIconKind::Stylesheet; }
                if (Ext == ".wav")  { return EIconKind::Audio; }
                if (Ext == ".cs")   { return EIconKind::CSharpScript; }
                return EIconKind::Generic;
            }

            bool                    bProtected = false;
            bool                    bMissingType = false;
            // Interned rather than inline, since an FFixedString member pushed a block-allocated item past a whole block.
            FName                   TypeLabel;
            const VFS::FFileInfo*   FileInfo;
            FHoverTooltipCache*     TooltipCache;
            EIconKind               IconKind = EIconKind::Generic;
        };


        constexpr ImVec4 kMenuAccent        = ImVec4(0.36f, 0.66f, 1.00f, 1.00f);
        constexpr ImVec4 kMenuAccentScript  = ImVec4(0.52f, 0.85f, 0.55f, 1.00f);
        constexpr ImVec4 kMenuDangerHover   = ImVec4(0.85f, 0.22f, 0.24f, 0.45f);
        constexpr ImVec4 kMenuHeaderBg      = ImVec4(0.16f, 0.17f, 0.20f, 1.00f);

        void DrawMenuSection(const char* Label)
        {
            ImGui::Spacing();
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::TinyBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::SectionHeader());
            const float OldX = ImGui::GetCursorPosX();
            ImGui::SetCursorPosX(OldX + 4.0f);
            ImGui::TextUnformatted(Label);
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
        }

        void DrawMenuHeader(const char* Icon, const char* TitleStr, const char* SubtitleStr, const ImVec4& IconColor)
        {
            const bool bHasSubtitle = SubtitleStr && *SubtitleStr;

            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::SmallBold);
            const float TitleH = ImGui::GetTextLineHeight();
            ImGuiX::Font::PopFont();

            float SubH = 0.0f;
            if (bHasSubtitle)
            {
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
                SubH = ImGui::GetTextLineHeight();
                ImGuiX::Font::PopFont();
            }

            constexpr float TopPad   = 3.0f;
            constexpr float BotPad   = 3.0f;
            constexpr float Gap      = 0.0f;
            const     float HeaderH  = TopPad + TitleH + Gap + SubH + BotPad;

            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            const float  Avail = ImGui::GetContentRegionAvail().x;
            const ImVec2 P0    = ImGui::GetCursorScreenPos();
            const ImVec2 P1    = ImVec2(P0.x + Avail, P0.y + HeaderH);

            DrawList->AddRectFilled(P0, P1, ImGui::ColorConvertFloat4ToU32(kMenuHeaderBg), 4.0f);
            DrawList->AddRectFilled(P0, ImVec2(P0.x + 3.0f, P1.y), ImGui::ColorConvertFloat4ToU32(IconColor), 4.0f);

            ImGui::SetCursorScreenPos(ImVec2(P0.x + 9.0f, P0.y + TopPad));
            ImGui::PushStyleColor(ImGuiCol_Text, IconColor);
            ImGui::TextUnformatted(Icon);
            ImGui::PopStyleColor();

            ImGui::SameLine(0, 6.0f);
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::SmallBold);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextPrimary());
            ImGui::TextUnformatted(TitleStr);
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();

            if (bHasSubtitle)
            {
                ImGui::SetCursorScreenPos(ImVec2(P0.x + 9.0f, P0.y + TopPad + TitleH));
                ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
                ImGui::TextUnformatted(SubtitleStr);
                ImGui::PopStyleColor();
                ImGuiX::Font::PopFont();
            }

            ImGui::SetCursorScreenPos(ImVec2(P0.x, P1.y));
            ImGui::Dummy(ImVec2(Avail, 1.0f));
        }

        // Case-insensitive compare of a view against a NUL-terminated literal.
        bool IEquals(FStringView A, const char* B)
        {
            int32 i = 0;
            for (; i < A.Len() && B[i] != '\0'; ++i)
            {
                char a = A[i]; if (a >= 'A' && a <= 'Z')
                {
                    a += 32;
                }
                char b = B[i]; if (b >= 'A' && b <= 'Z')
                {
                    b += 32;
                }
                if (a != b)
                {
                    return false;
                }
            }
            return i == A.Len() && B[i] == '\0';
        }

        // Anything outside this set is hidden, so the grid shows only engine content.
        bool IsBrowsableFileExtension(FStringView Ext)
        {
            static constexpr const char* kSupported[] =
            {
                ".lasset", ".cs", ".rml", ".rcss",
            };
            for (const char* S : kSupported)
            {
                if (IEquals(Ext, S)) { return true; }
            }
            return false;
        }

        // Drops the reflection prefix and splits camel case, so the menu reads as asset types.
        FFixedString FriendlyClassName(const FName& ClassName)
        {
            const char* Raw = *ClassName;
            if (Raw == nullptr || Raw[0] == '\0')
            {
                return FFixedString("Unknown");
            }

            // Only a leading 'C' followed by another capital is the reflection prefix; "Curve" keeps its C.
            size_t Start = 0;
            if (Raw[0] == 'C' && Raw[1] >= 'A' && Raw[1] <= 'Z')
            {
                Start = 1;
            }

            FFixedString Out;
            for (size_t i = Start; Raw[i] != '\0'; ++i)
            {
                const char C = Raw[i];
                const bool bBoundary = (i > Start) && (C >= 'A' && C <= 'Z')
                                    && !(Raw[i - 1] >= 'A' && Raw[i - 1] <= 'Z');
                if (bBoundary)
                {
                    Out.AppendChar(' ');
                }
                Out.AppendChar(C);
            }
            return Out.IsEmpty() ? FFixedString(Raw) : Out;
        }

        // Uppercased, prefix-stripped class name for the tile's type line ("CStaticMesh" -> "STATICMESH").
        FFixedString UpperTypeTag(const FName& ClassName)
        {
            const char* Raw = *ClassName;
            if (Raw == nullptr || Raw[0] == '\0')
            {
                return FFixedString();
            }

            size_t Start = (Raw[0] == 'C' && Raw[1] >= 'A' && Raw[1] <= 'Z') ? 1 : 0;

            auto IsUpper = [](char C) { return C >= 'A' && C <= 'Z'; };
            auto IsLower = [](char C) { return C >= 'a' && C <= 'z'; };

            FFixedString Out;
            for (size_t i = Start; Raw[i] != '\0'; ++i)
            {
                const char C = Raw[i];
                const bool bWordStart = i > Start && IsUpper(C) && (IsLower(Raw[i - 1]) || (IsUpper(Raw[i - 1]) && IsLower(Raw[i + 1])));
                if (bWordStart)
                {
                    Out.AppendChar(' ');
                }
                Out.AppendChar(IsLower(C) ? (char)(C - ('a' - 'A')) : C);
            }
            return Out;
        }

        // Keyed on the uppercased type tag, so a type with no factory or loaded CDO still gets an identity.
        struct FTypeStyle
        {
            const char* Glyph;
            ImU32       Accent;
        };

        constexpr const char* kMissingTypeTag = "MISSING TYPE";

        FTypeStyle StyleForType(FStringView TypeTag)
        {
            struct FEntry { const char* Tag; const char* Glyph; ImU32 Accent; };
            static const FEntry kEntries[] =
            {
                { "STATICMESH",       LE_ICON_CUBE_OUTLINE,        IM_COL32(102, 187, 255, 255) },
                { "SKELETALMESH",     LE_ICON_HUMAN,               IM_COL32(129, 199, 255, 255) },
                { "SKELETON",         LE_ICON_BONE,                IM_COL32(190, 210, 235, 255) },
                { "ANIMATION",        LE_ICON_RUN,                 IM_COL32(140, 220, 190, 255) },
                { "ANIMATIONMONTAGE", LE_ICON_ANIMATION_PLAY,      IM_COL32(120, 200, 235, 255) },
                { "TEXTURE",          LE_ICON_IMAGE,               IM_COL32(240, 170, 120, 255) },
                { "TEXTUREARRAY",     LE_ICON_IMAGE_MULTIPLE,      IM_COL32(240, 190, 140, 255) },
                { "MATERIAL",         LE_ICON_SPHERE,              IM_COL32(200, 150, 255, 255) },
                { "MATERIALINSTANCE", LE_ICON_SPHERE,              IM_COL32(180, 140, 235, 255) },
                { "PREFAB",           LE_ICON_CUBE_SCAN,           IM_COL32(255, 205, 110, 255) },
                { "WORLD",            LE_ICON_EARTH,               IM_COL32(120, 210, 150, 255) },
                { "AUDIOSTREAM",      LE_ICON_VOLUME_HIGH,         IM_COL32(255, 150, 170, 255) },
                { "FONT",             LE_ICON_FORMAT_FONT,         IM_COL32(215, 215, 225, 255) },
                { "DATATABLE",        LE_ICON_TABLE,               IM_COL32(150, 200, 220, 255) },
                { "FOLDER",           LE_ICON_FOLDER,              IM_COL32(255, 205, 120, 255) },
                { "CS",               LE_ICON_LANGUAGE_CSHARP,     IM_COL32(160, 200, 130, 255) },
                { "RML",              LE_ICON_XML,                 IM_COL32(200, 180, 140, 255) },
                { "RCSS",             LE_ICON_LANGUAGE_CSS3,       IM_COL32(150, 190, 230, 255) },
                { "MISSINGTYPE",      LE_ICON_FILE_ALERT_OUTLINE,  IM_COL32(235, 95, 90, 255) },
            };

            FFixedString Compact;
            for (const char C : TypeTag)
            {
                if (C != ' ')
                {
                    Compact.AppendChar(C);
                }
            }

            for (const FEntry& Entry : kEntries)
            {
                if (IEquals(FStringView(*Compact, Compact.Len()), Entry.Tag))
                {
                    return { Entry.Glyph, Entry.Accent };
                }
            }
            return { LE_ICON_FILE_DOCUMENT_OUTLINE, IM_COL32(170, 175, 190, 255) };
        }

        // Drawn rather than blitted, so it stays sharp at any tile size and needs no atlas.
        void DrawTypeCard(ImDrawList& DrawList, const ImVec2& Min, const ImVec2& Max, FStringView TypeTag)
        {
            const FTypeStyle Style = StyleForType(TypeTag);

            const float Width  = Max.x - Min.x;
            const float Inset  = Math::Max(Width * 0.16f, 4.0f);

            const ImVec2 PageMin(Min.x + Inset, Min.y + Inset * 0.7f);
            const ImVec2 PageMax(Max.x - Inset, Max.y - Inset * 0.7f);
            const float  Fold    = Math::Max((PageMax.x - PageMin.x) * 0.28f, 6.0f);
            const float  Thick   = Math::Max(Width * 0.018f, 1.25f);

            // Page outline with the top-right corner cut away, then the fold drawn over the notch.
            const ImVec2 Outline[] =
            {
                ImVec2(PageMin.x, PageMin.y),
                ImVec2(PageMax.x - Fold, PageMin.y),
                ImVec2(PageMax.x, PageMin.y + Fold),
                ImVec2(PageMax.x, PageMax.y),
                ImVec2(PageMin.x, PageMax.y),
            };

            DrawList.AddConvexPolyFilled(Outline, IM_ARRAYSIZE(Outline), IM_COL32(28, 30, 36, 235));
            DrawList.AddPolyline(Outline, IM_ARRAYSIZE(Outline), Style.Accent, Thick, ImDrawFlags_Closed);

            DrawList.AddLine(ImVec2(PageMax.x - Fold, PageMin.y), ImVec2(PageMax.x - Fold, PageMin.y + Fold), Style.Accent, Thick);
            DrawList.AddLine(ImVec2(PageMax.x - Fold, PageMin.y + Fold), ImVec2(PageMax.x, PageMin.y + Fold), Style.Accent, Thick);

            // Glyph sized off the page, so it tracks the zoom slider instead of snapping between fonts.
            const float GlyphSize = (PageMax.y - PageMin.y) * 0.42f;
            if (GlyphSize >= 8.0f)
            {
                ImFont* Font = ImGui::GetFont();
                const ImVec2 GlyphExtent = Font->CalcTextSizeA(GlyphSize, FLT_MAX, 0.0f, Style.Glyph);
                const ImVec2 GlyphPos((PageMin.x + PageMax.x - GlyphExtent.x) * 0.5f,
                                      PageMin.y + (PageMax.y - PageMin.y) * 0.20f);
                DrawList.AddText(Font, GlyphSize, GlyphPos, Style.Accent, Style.Glyph);
            }
        }

        constexpr const char* kTileActionId = "##TileAction";

        // Restores the tile as the last item, so the tile view's tooltip, context menu and drag source still see it.
        bool DrawTileActionButton(ImDrawList& DrawList, const ImVec2& Min, const ImVec2& Max, const char* Icon)
        {
            const float  Radius = Math::Max((Max.x - Min.x) * 0.2f, 10.0f);
            const ImVec2 Center((Min.x + Max.x) * 0.5f, (Min.y + Max.y) * 0.5f);
            const ImRect Bounds(Center.x - Radius, Center.y - Radius, Center.x + Radius, Center.y + Radius);

            const ImGuiLastItemData TileItem = GImGui->LastItemData;
            const ImGuiID Id = ImGui::GetID(kTileActionId);
            bool bHovered = false;
            bool bHeld    = false;
            const bool bPressed = ImGui::ItemAdd(Bounds, Id) && ImGui::ButtonBehavior(Bounds, Id, &bHovered, &bHeld);
            GImGui->LastItemData = TileItem;

            DrawList.AddCircleFilled(Center, Radius, bHovered ? EditorColors::U32(EditorColors::Accent()) : IM_COL32(0, 0, 0, 170));

            ImFont* Font = ImGui::GetFont();
            const float  IconSize = Radius * 1.2f;
            const ImVec2 IconExtent = Font->CalcTextSizeA(IconSize, FLT_MAX, 0.0f, Icon);
            DrawList.AddText(Font, IconSize, ImVec2(Center.x - IconExtent.x * 0.5f, Center.y - IconExtent.y * 0.5f), IM_COL32_WHITE, Icon);
            return bPressed;
        }

        // Build / IDE directories that never belong in the browser (regenerated on demand).
        bool IsHiddenBrowserDirectory(FStringView Name)
        {
            static constexpr const char* kHidden[] = { "bin", "obj", ".vs", ".vscode", ".idea", ".git", ExternalEntities::kFolderName };
            for (const char* S : kHidden)
            {
                if (IEquals(Name, S)) { return true; }
            }
            return false;
        }

        bool ShouldHideDirectory(const VFS::FFileInfo& Info)
        {
            if (Info.IsHidden()) { return true; }
            const FStringView Name(*Info.Name, Info.Name.Len());
            if (!Name.IsEmpty() && Name[0] == '.') { return true; }
            if (IsHiddenBrowserDirectory(Name)) { return true; }

            const FStringView Parent = VFS::Parent(FStringView(*Info.VirtualPath, Info.VirtualPath.Len()), true);

            // Reflector-emitted C# bindings, rewritten by every build and never authored by hand.
            if (IEquals(Name, "Generated") && IEquals(VFS::FileName(Parent), "Scripts")) { return true; }

            // The engine's mount holds its tools and a plugin's its Source and Binaries, so only their project folders are browsed.
            const bool bUnderRoot = !Parent.IsEmpty() && MountRoots::RootOf(Parent).Len() == Parent.Len();
            if (bUnderRoot && !EqualsIgnoreCase(Parent, MountRoots::kGameAlias))
            {
                const FStringView Path(*Info.VirtualPath, Info.VirtualPath.Len());
                const bool bShaders = EqualsIgnoreCase(Name, MountRoots::kShaders) && !EqualsIgnoreCase(Parent, MountRoots::kEngineAlias);
                return !MountRoots::IsInFolder(Path, MountRoots::kContent) && !MountRoots::IsInFolder(Path, MountRoots::kScripts) && !bShaders;
            }
            return false;
        }

        // The Plugins folder is a grouping this browser draws and not a mount, so nothing can be made or dropped in it.
        constexpr FStringView kPluginsFolder = "/Plugins";

        bool IsUnderPluginRoot(FStringView Path)
        {
            const FStringView Root = MountRoots::RootOf(Path);
            return !Root.IsEmpty() && !EqualsIgnoreCase(Root, MountRoots::kGameAlias) && !EqualsIgnoreCase(Root, MountRoots::kEngineAlias);
        }

        void IterateFolder(FStringView Folder, const TFunction<void(VFS::FFileInfo&)>& Callback)
        {
            if (Folder != kPluginsFolder)
            {
                VFS::DirectoryIterator(Folder, Callback);
                return;
            }
            for (const MountRoots::FRoot& Root : MountRoots::Gather())
            {
                if (Root.Kind == MountRoots::EKind::Plugin)
                {
                    const FPathString Directory = VFS::ResolvePath(Root.Alias);
                    VFS::FFileInfo Info{ .Name = Root.Label, .VirtualPath = Root.Alias, .PathSource = FString(*Directory, Directory.Len()), .Flags = VFS::EFileFlags::Directory };
                    Callback(Info);
                }
            }
        }

        // Strips C# access/storage modifiers off a field/property declaration, leaving "Type Name [= default]".
        FString CleanScriptDeclaration(const char* Begin, const char* End)
        {
            static const char* const Modifiers[] =
            {
                "public", "private", "protected", "internal", "static", "readonly",
                "const", "sealed", "virtual", "override", "new", "required", "volatile", "partial",
            };
            FString Out;
            const char* P = Begin;
            while (P < End)
            {
                while (P < End && (*P == ' ' || *P == '\t' || *P == '\r' || *P == '\n')) { ++P; }
                const char* TokStart = P;
                while (P < End && !(*P == ' ' || *P == '\t' || *P == '\r' || *P == '\n')) { ++P; }
                const size_t Len = (size_t)(P - TokStart);
                if (Len == 0)
                {
                    break;
                }
                bool bIsModifier = false;
                for (const char* Mod : Modifiers)
                {
                    if (Len == strlen(Mod) && memcmp(TokStart, Mod, Len) == 0) { bIsModifier = true; break; }
                }
                if (bIsModifier)
                {
                    continue;
                }
                if (!Out.IsEmpty())
                {
                    Out += ' ';
                }
                Out.Append(TokStart, IntCastChecked<int32>(Len));
            }
            return Out;
        }

        FScriptHoverInfo ParseScriptHoverInfo(FStringView VirtualPath)
        {
            FScriptHoverInfo Info;
            FString Text;
            if (!VFS::ReadFile(Text, VirtualPath) || Text.IsEmpty())
            {
                return Info;
            }
            Info.bValid = true;
            const int32 N = Text.Len();

            // namespace X
            {
                const int32 Pos = Text.Find("namespace ");
                if (Pos != Constants::kIndexNone)
                {
                    int32 P = Pos + 10;
                    while (P < N && (Text[P] == ' ' || Text[P] == '\t')) { ++P; }
                    const int32 Start = P;
                    while (P < N && (StringUtils::IsIdentifierChar(Text[P]) || Text[P] == '.')) { ++P; }
                    Info.Namespace = FStringView(Text.GetData() + Start, P - Start);
                }
            }

            // primary class declaration + base type
            int32 ClassPos = Constants::kIndexNone;
            {
                int32 Search = 0;
                while (true)
                {
                    const int32 C = Text.Find("class ", Search);
                    if (C == Constants::kIndexNone) { break; }
                    if (C == 0 || !StringUtils::IsIdentifierChar(Text[C - 1])) { ClassPos = C; break; }
                    Search = C + 6;
                }
                if (ClassPos != Constants::kIndexNone)
                {
                    int32 P = ClassPos + 6;
                    while (P < N && (Text[P] == ' ' || Text[P] == '\t')) { ++P; }
                    const int32 Start = P;
                    while (P < N && StringUtils::IsIdentifierChar(Text[P])) { ++P; }
                    Info.ClassName = FStringView(Text.GetData() + Start, P - Start);
                    while (P < N && (Text[P] == ' ' || Text[P] == '\t')) { ++P; }
                    if (P < N && Text[P] == ':')
                    {
                        ++P;
                        while (P < N && (Text[P] == ' ' || Text[P] == '\t')) { ++P; }
                        const int32 BStart = P;
                        while (P < N && (StringUtils::IsIdentifierChar(Text[P]) || Text[P] == '.')) { ++P; }
                        Info.BaseClass = FStringView(Text.GetData() + BStart, P - BStart);
                    }
                }
            }

            // /// <summary> doc comment
            {
                const int32 S = Text.Find("<summary>");
                const int32 E = Text.Find("</summary>");
                if (S != Constants::kIndexNone && E != Constants::kIndexNone && E > S && (ClassPos == Constants::kIndexNone || S < ClassPos))
                {
                    FString Clean;
                    bool bPrevSpace = true;
                    for (int32 i = S + 9; i < E; ++i)
                    {
                        const char Ch = Text[i];
                        if (Ch == '/' || Ch == '\r') { continue; }
                        if (Ch == '\n' || Ch == '\t' || Ch == ' ')
                        {
                            if (!bPrevSpace) { Clean += ' '; bPrevSpace = true; }
                            continue;
                        }
                        Clean += Ch;
                        bPrevSpace = false;
                    }
                    while (!Clean.IsEmpty() && Clean.Last() == ' ') { Clean.LeftChopInline(1); }
                    Info.Summary = Clean;
                }
            }

            // overridden lifecycle hooks such as OnReady, OnUpdate and OnDetach
            {
                int32 P = 0;
                while (Info.Lifecycle.Num() < 16)
                {
                    const int32 O = Text.Find("override", P);
                    if (O == Constants::kIndexNone) { break; }
                    P = O + 8;
                    if ((O > 0 && StringUtils::IsIdentifierChar(Text[O - 1])) || (P < N && StringUtils::IsIdentifierChar(Text[P]))) { continue; }
                    FString Method;
                    int32 Q = P;
                    while (Q < N && Text[Q] != '\n' && Text[Q] != '{' && Text[Q] != ';')
                    {
                        while (Q < N && !StringUtils::IsIdentifierChar(Text[Q]) && Text[Q] != '\n' && Text[Q] != '{' && Text[Q] != ';') { ++Q; }
                        const int32 Start = Q;
                        while (Q < N && StringUtils::IsIdentifierChar(Text[Q])) { ++Q; }
                        if (Q > Start)
                        {
                            int32 R = Q;
                            while (R < N && (Text[R] == ' ' || Text[R] == '\t')) { ++R; }
                            if (R < N && Text[R] == '(') { Method = FStringView(Text.GetData() + Start, Q - Start); break; }
                        }
                        else
                        {
                            ++Q;
                        }
                    }
                    if (!Method.IsEmpty())
                    {
                        bool bDup = false;
                        for (const FString& M : Info.Lifecycle) { if (M == Method) { bDup = true; break; } }
                        if (!bDup) { Info.Lifecycle.Add(Method); }
                    }
                }
            }

            // [Property] exported fields (+ Tooltip="...")
            {
                int32 P = 0;
                while (Info.Properties.Num() < 24)
                {
                    const int32 A = Text.Find("[Property", P);
                    if (A == Constants::kIndexNone) { break; }
                    const int32 Brk = Text.Find(']', A);
                    if (Brk == Constants::kIndexNone) { break; }
                    P = Brk + 1;

                    FString Tip;
                    {
                        const int32 T = Text.Find("Tooltip", A);
                        if (T != Constants::kIndexNone && T < Brk)
                        {
                            const int32 Q1 = Text.Find('"', T);
                            if (Q1 != Constants::kIndexNone && Q1 < Brk)
                            {
                                const int32 Q2 = Text.Find('"', Q1 + 1);
                                if (Q2 != Constants::kIndexNone) { Tip = FStringView(Text.GetData() + Q1 + 1, Q2 - Q1 - 1); }
                            }
                        }
                    }

                    // Skip past any further attribute lines to the actual declaration.
                    int32 D = Brk + 1;
                    for (;;)
                    {
                        while (D < N && (Text[D] == ' ' || Text[D] == '\t' || Text[D] == '\r' || Text[D] == '\n')) { ++D; }
                        if (D < N && Text[D] == '[')
                        {
                            const int32 E = Text.Find(']', D);
                            if (E == Constants::kIndexNone) { D = N; break; }
                            D = E + 1;
                            continue;
                        }
                        break;
                    }
                    int32 End = D;
                    while (End < N && Text[End] != ';' && Text[End] != '{' && Text[End] != '\n') { ++End; }
                    FString Decl = CleanScriptDeclaration(Text.GetData() + D, Text.GetData() + End);
                    if (!Decl.IsEmpty())
                    {
                        Info.Properties.Add(Decl);
                        Info.PropertyTips.Add(Tip);
                    }
                }
            }

            return Info;
        }

        void UpdateScriptHoverCache(FHoverTooltipCache& Cache, FStringView VirtualPath, FStringView DiskPath)
        {
            const int64 MTime = Filesystem::LastWriteTime(DiskPath);
            if (Cache.Path.View() == VirtualPath && Cache.MTime == MTime)
            {
                return;
            }
            Cache.Path = VirtualPath;
            Cache.MTime = MTime;
            Cache.Script = ParseScriptHoverInfo(VirtualPath);
        }

        void UpdateFolderHoverCache(FHoverTooltipCache& Cache, FStringView VirtualPath)
        {
            if (Cache.Path.View() == VirtualPath)
            {
                return;
            }
            Cache.Path = VirtualPath;
            Cache.FolderItemCount = 0;
            IterateFolder(VirtualPath, [&Cache](const VFS::FFileInfo&) { ++Cache.FolderItemCount; });
        }

        void DrawScriptHoverContent(const FScriptHoverInfo& Info)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, kMenuAccentScript);
            ImGui::TextUnformatted(Info.ClassName.IsEmpty() ? "C# Script" : *Info.ClassName);
            ImGui::PopStyleColor();
            if (!Info.BaseClass.IsEmpty())
            {
                ImGui::SameLine(0.0f, 6.0f);
                ImGui::TextColored(EditorColors::TextDim(), ": %s", *Info.BaseClass);
            }
            if (!Info.Namespace.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextDim(), "namespace %s", *Info.Namespace);
            }

            if (!Info.Summary.IsEmpty())
            {
                ImGui::Spacing();
                ImGui::TextUnformatted(*Info.Summary);
            }

            if (!Info.Lifecycle.IsEmpty())
            {
                ImGui::Spacing();
                ImGui::TextColored(EditorColors::SectionHeader(), "Lifecycle");
                FString Line;
                for (int32 i = 0; i < Info.Lifecycle.Num(); ++i)
                {
                    if (i != 0) { Line += ", "; }
                    Line += Info.Lifecycle[i];
                }
                ImGui::TextUnformatted(*Line);
            }

            if (!Info.Properties.IsEmpty())
            {
                ImGui::Spacing();
                ImGui::TextColored(EditorColors::SectionHeader(), "Properties");
                const int32 Max = 12;
                for (int32 i = 0; i < Info.Properties.Num() && i < Max; ++i)
                {
                    ImGui::BulletText("%s", *Info.Properties[i]);
                    if (i < Info.PropertyTips.Num() && !Info.PropertyTips[i].IsEmpty())
                    {
                        ImGui::Indent(14.0f);
                        ImGui::TextColored(EditorColors::TextDim(), "%s", *Info.PropertyTips[i]);
                        ImGui::Unindent(14.0f);
                    }
                }
                if (Info.Properties.Num() > Max)
                {
                    ImGui::TextColored(EditorColors::TextDim(), "(+%d more)", Info.Properties.Num() - Max);
                }
            }

            if (Info.Summary.IsEmpty() && Info.Lifecycle.IsEmpty() && Info.Properties.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextDim(), "C# script source");
            }
        }

        // File size line (from the on-disk source) shared by the non-script tooltip kinds.
        void DrawItemSizeLine(const VFS::FFileInfo& Info)
        {
            const Filesystem::FFileStat Stat = Filesystem::Stat(Info.PathSource);
            if (!Stat.IsFile()) { return; }
            const uint64 Bytes = Stat.Size;
            const double B = (double)Bytes;
            if (Bytes < Constants::kKiB)            { ImGui::TextColored(EditorColors::TextDim(), "Size: %llu B", (unsigned long long)Bytes); }
            else if (Bytes < Constants::kMiB)       { ImGui::TextColored(EditorColors::TextDim(), "Size: %.1f KB", B / double(Constants::kKiB)); }
            else if (Bytes < Constants::kGiB)       { ImGui::TextColored(EditorColors::TextDim(), "Size: %.1f MB", B / double(Constants::kMiB)); }
            else                                    { ImGui::TextColored(EditorColors::TextDim(), "Size: %.2f GB", B / double(Constants::kGiB)); }
        }

        // The rich tooltip body for a .lasset, covering type, plugin, refs, flags, size and GUID.
        void DrawAssetTooltipContent(const VFS::FFileInfo& Info)
        {
            const FStringView VPath(*Info.VirtualPath, Info.VirtualPath.Len());
            const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(VPath);
            if (Data == nullptr)
            {
                ImGui::TextColored(EditorColors::TextDim(), "Asset (not yet indexed)");
                DrawItemSizeLine(Info);
                return;
            }

            ImGui::PushStyleColor(ImGuiCol_Text, kMenuAccentScript);
            ImGui::TextUnformatted(Data->AssetClass.IsNone() ? "Asset" : *Data->AssetClass);
            ImGui::PopStyleColor();

            if (Data->IsClassMissing())
            {
                ImGui::TextColored(EditorColors::Danger(), LE_ICON_FILE_ALERT_OUTLINE " The type '%s' no longer exists.", *Data->AssetClass);
                ImGui::TextColored(EditorColors::TextDim(), "This asset cannot be loaded or opened. Delete it, or restore the type or the plugin that defines it.");
            }

            if (!Data->OwningPlugin.IsNone())
            {
                ImGui::TextColored(EditorColors::TextDim(), "Plugin: %s", *Data->OwningPlugin);
            }
            if (!Data->Dependencies.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextDim(), "References: %d", Data->Dependencies.Num());
            }

            FString Flags;
            const auto AddFlag = [&Flags](const char* Name)
            {
                if (!Flags.IsEmpty()) { Flags += ", "; }
                Flags += Name;
            };
            if (HasFlag(Data->Flags, EAssetFlags::EditorOnly))  { AddFlag("Editor-Only"); }
            if (HasFlag(Data->Flags, EAssetFlags::RuntimeOnly)) { AddFlag("Runtime-Only"); }
            if (HasFlag(Data->Flags, EAssetFlags::AlwaysCook))  { AddFlag("Always Cook"); }
            if (HasFlag(Data->Flags, EAssetFlags::NeverCook))   { AddFlag("Never Cook"); }
            if (!Flags.IsEmpty())
            {
                ImGui::TextColored(EditorColors::TextDim(), "Flags: %s", *Flags);
            }
            if (const FName Group = FAssetManager::Get().GetGroupOfClass(Data->AssetClass); !Group.IsNone())
            {
                ImGui::TextColored(EditorColors::TextDim(), "Group: %s", *Group);
            }

            DrawItemSizeLine(Info);
            ImGui::TextColored(EditorColors::TextDim(), "GUID: %s", *Data->AssetGUID.ToString(false, true));
        }

    }

    // Scripts show lifecycle, assets show refs and GUID, files show size, folders show item counts.
    void ContentBrowserEditorToolInternal::FContentBrowserTileViewItem::DrawTooltip() const
    {
        ImGui::PushTextWrapPos(ImGui::GetFontSize() * 26.0f);

        ImGui::PushStyleColor(ImGuiCol_Text, ContentBrowserEditorToolInternal::kMenuAccent);
        ImGui::TextUnformatted(*FileInfo->Name);
        ImGui::PopStyleColor();
        const FStringView Folder = VFS::Parent(FStringView(*FileInfo->VirtualPath, FileInfo->VirtualPath.Len()), true);
        ImGui::TextColored(EditorColors::TextDim(), LE_ICON_FOLDER " %.*s", Folder.Len(), Folder.GetData());
        if (FileInfo->IsReadOnly())
        {
            ImGui::TextColored(EditorColors::Warning(), LE_ICON_LOCK " Read-only on disk, so it cannot be saved, renamed, moved or deleted until it is made writable.");
        }
        ImGui::Separator();

        switch (IconKind)
        {
        case ContentBrowserEditorToolInternal::EIconKind::CSharpScript:
            {
                const FStringView VPath(*FileInfo->VirtualPath, FileInfo->VirtualPath.Len());
                const FStringView DPath(*FileInfo->PathSource, FileInfo->PathSource.Len());
                ContentBrowserEditorToolInternal::UpdateScriptHoverCache(*TooltipCache, VPath, DPath);
                ContentBrowserEditorToolInternal::DrawScriptHoverContent(TooltipCache->Script);
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Asset:
            {
                ContentBrowserEditorToolInternal::DrawAssetTooltipContent(*FileInfo);
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Directory:
            {
                ContentBrowserEditorToolInternal::UpdateFolderHoverCache(*TooltipCache, FStringView(*FileInfo->VirtualPath, FileInfo->VirtualPath.Len()));
                const int32 Count = TooltipCache->FolderItemCount;
                ImGui::TextColored(EditorColors::TextDim(), "Folder - %d item%s", Count, Count == 1 ? "" : "s");
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Markup:
            {
                ImGui::TextColored(EditorColors::TextDim(), "UI Document (.rml)");
                ContentBrowserEditorToolInternal::DrawItemSizeLine(*FileInfo);
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Stylesheet:
            {
                ImGui::TextColored(EditorColors::TextDim(), "UI Stylesheet (.rcss)");
                ContentBrowserEditorToolInternal::DrawItemSizeLine(*FileInfo);
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Audio:
            {
                ImGui::TextColored(EditorColors::TextDim(), "Audio Clip (%s)", *FileInfo->GetExt());
                ContentBrowserEditorToolInternal::DrawItemSizeLine(*FileInfo);
                break;
            }
        case ContentBrowserEditorToolInternal::EIconKind::Generic:
            {
                const FString Ext = FileInfo->GetExt();
                if (!Ext.IsEmpty())
                {
                    ImGui::TextColored(EditorColors::TextDim(), "%s file", *Ext);
                }
                ContentBrowserEditorToolInternal::DrawItemSizeLine(*FileInfo);
                break;
            }
        }

        ImGui::Spacing();
        ImGui::TextColored(EditorColors::TextDim(), "%s", *FileInfo->VirtualPath);

        ImGui::PopTextWrapPos();
    }

    bool FContentBrowserEditorTool::OnEvent(FEvent& Event)
    {
        if (Event.IsA<FFileDropEvent>())
        {
            FFileDropEvent& FileEvent = Event.As<FFileDropEvent>();

            // The OS reports the drop relative to the main window, while ImGui rects are in viewport space.
            const ImVec2 WindowOrigin = ImGui::GetMainViewport()->Pos;
            const ImVec2 DropCursor = ImVec2(FileEvent.GetMouseX() + WindowOrigin.x, FileEvent.GetMouseY() + WindowOrigin.y);

            for (const FFixedString& Path : FileEvent.GetPaths())
            {
                ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingOSDrop>(ContentBrowserEditorToolInternal::FPendingOSDrop{ Path, DropCursor });
            }

            return true;
        }

        return false;
    }

    void FContentBrowserEditorTool::RefreshContentBrowser()
    {
        bListingStale = true;
        bFavoritesStale = true;
        ContentBrowserTileView.MarkTreeDirty();
        DirectoryListView.MarkTreeDirty();
    }

    void FContentBrowserEditorTool::NavigateTo(FStringView Path)
    {
        if (Path.IsEmpty() || FStringView(*SelectedPath, SelectedPath.Len()) == Path)
        {
            return;
        }

        NavBackStack.Add(SelectedPath);
        NavForwardStack.Reset();

        SelectedPath = FStringView(Path.GetData(), Path.Len());
        PendingDirectoryReveal = SelectedPath;
        RefreshContentBrowser();
    }

    void FContentBrowserEditorTool::NavigateBack()
    {
        if (NavBackStack.IsEmpty())
        {
            return;
        }

        NavForwardStack.Add(SelectedPath);
        SelectedPath = NavBackStack.Last();
        NavBackStack.Pop();

        PendingDirectoryReveal = SelectedPath;
        RefreshContentBrowser();
    }

    void FContentBrowserEditorTool::NavigateForward()
    {
        if (NavForwardStack.IsEmpty())
        {
            return;
        }

        NavBackStack.Add(SelectedPath);
        SelectedPath = NavForwardStack.Last();
        NavForwardStack.Pop();

        PendingDirectoryReveal = SelectedPath;
        RefreshContentBrowser();
    }

    void FContentBrowserEditorTool::BrowseToAsset(FStringView VirtualPath)
    {
        if (VirtualPath.IsEmpty())
        {
            return;
        }

        const FStringView ParentPath = VFS::Parent(VirtualPath, true);
        if (ParentPath.IsEmpty())
        {
            return;
        }

        NavigateTo(ParentPath);
        PendingBrowseToPath = FStringView(VirtualPath.GetData(), VirtualPath.Len());

        // Force a rebuild even when the folder is already the selected one, the tile still has to be found.
        RefreshContentBrowser();
    }

    void FContentBrowserEditorTool::SortListing(TVector<FListingEntry>& Entries, EContentBrowserSortMode Mode, bool bAscending)
    {
        Task::ParallelSort(Entries.begin(), Entries.end(), [Mode, bAscending](const FListingEntry& LHS, const FListingEntry& RHS)
        {
            if (LHS.Info.IsDirectory() != RHS.Info.IsDirectory())
            {
                return LHS.Info.IsDirectory();
            }

            std::strong_ordering Order = std::strong_ordering::equal;
            switch (Mode)
            {
            case EContentBrowserSortMode::Type:         Order = FStringView(*LHS.TypeLabel) <=> FStringView(*RHS.TypeLabel); break;
            case EContentBrowserSortMode::Size:         Order = LHS.Info.Size <=> RHS.Info.Size; break;
            case EContentBrowserSortMode::DateModified: Order = LHS.Info.LastModifyTime <=> RHS.Info.LastModifyTime; break;
            case EContentBrowserSortMode::Name:         break;
            }
            if (Order == 0)
            {
                Order = LHS.Info.Name <=> RHS.Info.Name;
            }
            return bAscending ? Order < 0 : Order > 0;
        });
    }

    void FContentBrowserEditorTool::ReadFolderListing(FStringView Folder, bool bRecursive, TVector<FListingEntry>& OutEntries)
    {
        static const FName FolderLabel("FOLDER");

        ContentBrowserEditorToolInternal::IterateFolder(Folder, [&](VFS::FFileInfo& FileInfo)
        {
            FName TypeLabel;
            if (FileInfo.IsDirectory())
            {
                // Hide dot-entries (e.g. the .lmeta sidecar tree) and build/IDE folders.
                if (ContentBrowserEditorToolInternal::ShouldHideDirectory(FileInfo))
                {
                    return;
                }
                if (bRecursive)
                {
                    ReadFolderListing(FStringView(*FileInfo.VirtualPath, FileInfo.VirtualPath.Len()), true, OutEntries);
                }
                TypeLabel = FolderLabel;
            }
            else
            {
                const int32 Dot = FileInfo.Name.FindLastOf('.');
                const FStringView Ext = Dot == Constants::kIndexNone ? FStringView() : FStringView(*FileInfo.Name + Dot, FileInfo.Name.Len() - Dot);

                // Only extensions the engine authors or consumes are surfaced, and the rest stay hidden.
                if (!ContentBrowserEditorToolInternal::IsBrowsableFileExtension(Ext))
                {
                    return;
                }

                // An asset's label comes from its class, which the registry pass fills in.
                if (!FileInfo.IsLAsset())
                {
                    const FFixedString Label = MakeTypeLabel(FileInfo);
                    TypeLabel = Label.IsEmpty() ? NAME_None : FName(*Label);
                }
            }

            OutEntries.Emplace(Move(FileInfo), TypeLabel, NAME_None);
        });
    }

    void FContentBrowserEditorTool::RefilterContentBrowser()
    {
        ContentBrowserTileView.MarkTreeDirty();
    }

    void FContentBrowserEditorTool::BrowseToFolder(FStringView Folder, FStringView Search)
    {
        SearchText = FStringView(Search.GetData(), Search.Len());
        if (Folder == FStringView(*SelectedPath, SelectedPath.Len()))
        {
            RefilterContentBrowser();
            return;
        }
        NavigateTo(Folder);
    }

    void FContentBrowserEditorTool::QueueRenameAfterCreate(FStringView VirtualPath)
    {
        if (VirtualPath.IsEmpty())
        {
            return;
        }

        PendingRenamePath = FStringView(VirtualPath.GetData(), VirtualPath.Len());

        // A factory can run from another path, and a rename box on an unseen tile would eat keystrokes.
        const FStringView ParentPath = VFS::Parent(VirtualPath, true);
        if (!ParentPath.IsEmpty())
        {
            SelectedPath = FStringView(ParentPath.GetData(), ParentPath.Len());
            PendingDirectoryReveal = SelectedPath;
        }

        RefreshContentBrowser();
    }

    void FContentBrowserEditorTool::OnInitialize()
    {
        (void)FAssetRegistry::Get().GetOnAssetRegistryUpdated().AddMember(this, &FContentBrowserEditorTool::RefreshContentBrowser);
        (void)Global::GEditorEngine->GetProjectLoadedDelegate().AddMember(this, &FContentBrowserEditorTool::OnProjectLoaded);
        
        ContentBrowserTileSize = GetDefault<CContentBrowserSettings>()->TileSize;
        ContentBrowserTileView.SetTileSize(ContentBrowserTileSize);

        RefreshFilterClasses();

        // A --Project launch loads the project before this tool exists, so its broadcast was already missed.
        if (Global::GEditorEngine->HasLoadedProject())
        {
            OnProjectLoaded();
        }

        ContentBrowserTileViewContext.bShowTypeLabels = true;

        CreateToolWindow("Content", [&] (bool bIsFocused)
        {
            TilePreview.MarkShown();

            // A starting width only, since the pane is resizable and keeps wherever it was last dragged.
            constexpr float DefaultDirectoryWidth = 225.0f;

            DrawDirectoryBrowser(bIsFocused, ImVec2(DefaultDirectoryWidth, 0));

            ImGui::SameLine();

            // Measured rather than derived, since a constant would ignore however far the splitter moved.
            DrawContentBrowser(bIsFocused, ImVec2(ImGui::GetContentRegionAvail().x, 0));
        });
        
        ContentBrowserTileViewContext.DragDropFunction = [this] (FTileViewItem* DropItem, const TVector<FTileViewItem*>&)
        {
            auto* TypedDroppedItem = static_cast<FTileItem*>(DropItem);
            if (!TypedDroppedItem->IsDirectory())
            {
                return;
            }

            FStringView SourcePath = ContentBrowserEditorToolInternal::GetDeliveredDragDropSourcePath();
            if (SourcePath.IsEmpty())
            {
                return;
            }

            if (SourcePath != TypedDroppedItem->GetVirtualPath())
            {
                HandleContentBrowserDragDrop(TypedDroppedItem->GetVirtualPath(), SourcePath);
            }

            MoveSelectedTilesInto(TypedDroppedItem->GetVirtualPath(), SourcePath);
        };

        ContentBrowserTileViewContext.DrawItemOverrideFunction = [this] (FTileViewItem* Item)
        {
            FTileItem* ContentItem = static_cast<FTileItem*>(Item);
            
            ImVec4 TintColor = ImVec4(1.0f, 1.0f, 1.0f, 1.0f);

            // The button still draws its frame and owns every interaction, and only the image is replaced.
            FAssetTilePainterFn* TilePainter = nullptr;
            CObject*             PainterAsset = nullptr;
            FAssetDataPtr        TileAsset;

            // Set when nothing else supplies a picture, so the tile draws a type card instead of an image.
            bool bDrawTypeCard = true;

            ImTextureRef ImTexture;
            switch (ContentItem->GetIconKind())
            {
            case ContentBrowserEditorToolInternal::EIconKind::Directory:
                {
                    // Folders keep the folder image, since navigation should not read as a document.
                    ImTexture = ImGuiX::ToImTextureRef(Paths::GetEngineResourceDirectory() + "/Textures/Folder.png");
                    TintColor = ImVec4(1.0f, 0.82f, 0.45f, 1.0f);
                    bDrawTypeCard = false;
                    break;
                }
            case ContentBrowserEditorToolInternal::EIconKind::Asset:
                {
                    if (ContentItem->IsMissingType())
                    {
                        break;
                    }

                    // RESIDENT ONLY, since loading here would race the editor's loader on a non-atomic object.
                    FStringView AssetPath = ContentItem->GetVirtualPath();
                    TileAsset = FAssetRegistry::Get().GetAssetByPath(AssetPath);
                    if (TileAsset != nullptr)
                    {
                        if (CObject* Resident = FindObject<CObject>(TileAsset->AssetGUID))
                        {
                            TilePainter = FThumbnailManager::Get().FindTilePainter(Resident->GetClass());
                            if (TilePainter != nullptr)
                            {
                                PainterAsset = Resident;
                            }
                        }
                    }

                    // A rendered thumbnail is the asset's own likeness and always beats a generic card.
                    if (FPackageThumbnail* MaybeThumbnail = FThumbnailManager::Get().GetThumbnailForPackage(ContentItem->GetVirtualPath()))
                    {
                        ImTexture = ImGuiX::ToImTextureRef(MaybeThumbnail->LoadedImage);
                        bDrawTypeCard = false;
                    }
                    break;
                }
            default:
                break;
            }

            // A painter owns the whole body; the card would draw underneath it.
            if (TilePainter != nullptr)
            {
                bDrawTypeCard = false;
            }

            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.16f, 0.17f, 1.0f)); 
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.22f, 0.22f, 0.24f, 1.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.26f, 0.26f, 0.28f, 1.0f));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 4));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f);
        
            ImDrawList* DrawList = ImGui::GetWindowDrawList();
            ImVec2 Pos = ImGui::GetCursorScreenPos();
            ImVec2 Size = ImVec2(ContentBrowserTileView.GetTileSize(), ContentBrowserTileView.GetTileSize());
            
            DrawList->AddRectFilled(
                ImVec2(Pos.x + 3, Pos.y + 3),
                ImVec2(Pos.x + Size.x + 11, Pos.y + Size.y + 11),
                ImGui::ColorConvertFloat4ToU32(ImVec4(0.0f, 0.0f, 0.0f, 0.3f)),
                8.0f
            );
            
            // The button supplies frame, styling, sizing and clicks, so a painted body draws the image clear.
            const bool bHideImage = (TilePainter != nullptr) || bDrawTypeCard;
            ImGui::SetNextItemAllowOverlap();
            ImGui::ImageButton("##", ImTexture, Size, ImVec2(0, 0), ImVec2(1, 1), ImVec4(0, 0, 0, 0),
                bHideImage ? ImVec4(TintColor.x, TintColor.y, TintColor.z, 0.0f) : TintColor);

            // The item rect already accounts for the pushed frame padding, so the body cannot drift.
            const ImVec2 BodyMin = ImGui::GetItemRectMin();
            const ImVec2 BodyMax = ImGui::GetItemRectMax();

            // A tile action button over the body takes the hover, so the tile itself only counts as hovered off it.
            const bool bTileHovered  = ImGui::IsItemHovered();
            const bool bMouseOverTile = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenOverlappedByItem);

            if (TilePainter != nullptr)
            {
                (*TilePainter)(PainterAsset, *DrawList, BodyMin, BodyMax);
            }
            else if (bDrawTypeCard)
            {
                ContentBrowserEditorToolInternal::DrawTypeCard(*DrawList, BodyMin, BodyMax, ContentItem->GetTypeLabel());
            }

            if (ContentItem->GetFileInfo().IsReadOnly())
            {
                constexpr float LockInset = 8.0f;
                constexpr float LockPad   = 4.0f;
                const float LockSize = ImGui::GetFontSize();
                const ImVec2 LockPos(BodyMax.x - LockInset - LockPad - LockSize, BodyMin.y + LockInset + LockPad);
                DrawList->AddRectFilled(ImVec2(LockPos.x - LockPad, LockPos.y - LockPad), ImVec2(LockPos.x + LockSize + LockPad, LockPos.y + LockSize + LockPad),
                    IM_COL32(0, 0, 0, 140), 4.0f);
                DrawList->AddText(ImGui::GetFont(), LockSize, LockPos, ImGui::ColorConvertFloat4ToU32(EditorColors::Warning()), LE_ICON_LOCK);
            }

            if (ContentItem->IsMissingType())
            {
                DrawList->AddRect(Pos, ImVec2(Pos.x + Size.x + 8, Pos.y + Size.y + 8),
                    ImGui::ColorConvertFloat4ToU32(EditorColors::Danger()), 8.0f, 1.5f);
            }

            if (bMouseOverTile)
            {
                DrawList->AddRect(
                    Pos, 
                    ImVec2(Pos.x + Size.x + 8, Pos.y + Size.y + 8), 
                    ImGui::ColorConvertFloat4ToU32(ImVec4(0.4f, 0.6f, 0.9f, 0.7f)), 
                    8.0f, 
                    2.0f, 
                    0);
            }
            
            if (Item->IsSelected())
            {
                DrawList->AddRect(
                    Pos, 
                    ImVec2(Pos.x + Size.x + 8, Pos.y + Size.y + 8), 
                    ImGui::ColorConvertFloat4ToU32(ImVec4(0.6f, 0.6f, 0.1f, 0.9f)), 
                    8.0f, 
                    2.5f, 
                    0); 
            }
        
            ImGui::PopStyleVar(2);
            ImGui::PopStyleColor(3);

            // A pressed button is the active item, which stops the tile reading as hovered, so it must stay drawn until the release.
            const bool bActionHeld = ImGui::GetActiveID() == ImGui::GetID(ContentBrowserEditorToolInternal::kTileActionId);
            if (TileAsset != nullptr && (bMouseOverTile || bActionHeld || TilePreview.IsActiveFor(TileAsset->AssetGUID)))
            {
                if (const FAssetTileAction* Action = FThumbnailManager::Get().FindTileAction(FindObject<CClass>(TileAsset->AssetClass)))
                {
                    const bool bActive = TilePreview.IsActiveFor(TileAsset->AssetGUID);
                    if (ContentBrowserEditorToolInternal::DrawTileActionButton(*DrawList, BodyMin, BodyMax, bActive ? Action->ActiveIcon : Action->Icon))
                    {
                        if (bActive)
                        {
                            TilePreview.Stop();
                        }
                        else
                        {
                            TilePreview.Request(*Action, *TileAsset);
                        }
                        return FTileViewItem::EClickState::None;
                    }
                }
            }

            if (bTileHovered && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            {
                // Shift beats Ctrl when both are held, matching every file manager.
                if (ImGui::GetIO().KeyShift)
                {
                    return FTileViewItem::EClickState::SingleWithShift;
                }

                if (ImGui::GetIO().KeyCtrl)
                {
                    return FTileViewItem::EClickState::SingleWithCtrl;
                }

                return FTileViewItem::EClickState::Single;
            }
            
            if (bTileHovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
            {
                return FTileViewItem::EClickState::Double;
            }
        
            return FTileViewItem::EClickState::None;
        };
        
        ContentBrowserTileViewContext.ItemDoubleClickedFunction = [this] (FTileViewItem* Item)
        {
            FTileItem* ContentItem = static_cast<FTileItem*>(Item);
            FFixedString Path {ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len()};
            
            if (ContentItem->IsDirectory())
            {
                NavigateTo(FStringView(*Path, Path.Len()));
            }
            else if (ContentItem->IsAsset())
            {
                if (const FAssetDataPtr Asset = FAssetRegistry::Get().GetAssetByPath(Path))
                {
                    ToolContext->OpenAssetEditor(Asset->AssetGUID);
                }
            }
            else if (ContentItem->GetIconKind() == ContentBrowserEditorToolInternal::EIconKind::Markup || ContentItem->GetIconKind() == ContentBrowserEditorToolInternal::EIconKind::Stylesheet)
            {
                // Files with an in-engine editor (.rml/.rcss) open as editor tabs.
                ToolContext->OpenFileEditor(ContentItem->GetVirtualPath());
            }
            else if (ContentItem->GetPathSource().EndsWith(".cs"))
            {
                // Scripts honor the editor choice in CScriptEditorSettings.
                ToolContext->OpenScriptEditor(ContentItem->GetPathSource());
            }
            else
            {
                // With no in-engine editor, hand the native file to the OS association.
                Platform::LaunchURL(UTF8_TO_TCHAR(ContentItem->GetPathSource().GetData()));
            }
        };

        ContentBrowserTileViewContext.ItemSelectedFunction = [this] (FTileViewItem* Item)
        {
            
        };
        
        ContentBrowserTileViewContext.DrawItemContextMenuFunction = [this] (const TVector<FTileViewItem*>& Items)
        {
            if (Items.IsEmpty())
            {
                return;
            }

            if (Items.Num() == 1)
            {
                DrawAssetContextMenu(static_cast<FTileItem*>(Items[0]));
                return;
            }

            DrawMultiSelectionContextMenu(Items);
        };

        ContentBrowserTileViewContext.RebuildTreeFunction = [this] (FTileViewWidget* Tree)
        {
            // A filter change or refined search reuses the folder as read, so only navigation, file changes and starting or clearing a search walk it again.
            if (bListingStale || bListingRecursive == SearchText.IsEmpty() || FStringView(*ListingFolder, ListingFolder.Len()) != FStringView(*SelectedPath, SelectedPath.Len()))
            {
                LUMINA_PROFILE_SECTION("ContentBrowser Listing Read");

                // Thousands of paths take a while to free, and nothing waits on that, so a worker does it.
                if (!Listing.IsEmpty())
                {
                    Jobs::Spawn(Jobs::EJobPriority::Low, [](TVector<FListingEntry> Retired) -> Jobs::TTask<void>
                    {
                        Retired.Reset();
                        co_return;
                    }, Move(Listing));
                    Listing = {};
                }
                ListingFolder = SelectedPath;
                bListingStale = false;

                static const FName UnregisteredLabel("ASSET");

                // A search looks through the whole subtree, so a match in a subfolder is found without browsing into it.
                bListingRecursive = !SearchText.IsEmpty();
                ReadFolderListing(FStringView(*SelectedPath, SelectedPath.Len()), bListingRecursive, Listing);

                // Looked up as one batch, since thousands of threads or calls on the registry lock cost more than the lookups.
                TVector<FStringView> AssetPaths;
                TVector<uint32>      AssetEntries;
                for (int32 Index = 0; Index < Listing.Num(); ++Index)
                {
                    const VFS::FFileInfo& Info = Listing[Index].Info;
                    if (Info.IsLAsset())
                    {
                        AssetPaths.Emplace(*Info.VirtualPath, Info.VirtualPath.Len());
                        AssetEntries.Add(Index);
                    }
                }
                TVector<FAssetDataPtr> AssetData(AssetPaths.Num(), nullptr);
                FAssetRegistry::Get().GetAssetsByPath(AssetPaths, AssetData);
                for (int32 Found = 0; Found < AssetData.Num(); ++Found)
                {
                    Listing[AssetEntries[Found]].AssetClass = AssetData[Found] != nullptr ? AssetData[Found]->AssetClass : NAME_None;
                }

                // A folder repeats a handful of classes thousands of times, so each label is built and interned once.
                const FName MissingTypeLabel(ContentBrowserEditorToolInternal::kMissingTypeTag);
                THashMap<FName, FName> ClassLabels;
                for (FListingEntry& Entry : Listing)
                {
                    if (!Entry.Info.IsLAsset())
                    {
                        continue;
                    }
                    if (Entry.AssetClass.IsNone())
                    {
                        Entry.TypeLabel = UnregisteredLabel;
                        continue;
                    }

                    auto Cached = ClassLabels.Find(Entry.AssetClass);
                    if (Cached == nullptr)
                    {
                        FName ClassLabel = MissingTypeLabel;
                        if (FindObject<CClass>(Entry.AssetClass) != nullptr)
                        {
                            const FFixedString Label = ContentBrowserEditorToolInternal::UpperTypeTag(Entry.AssetClass);
                            ClassLabel = Label.IsEmpty() ? NAME_None : FName(*Label);
                        }
                        Cached = &ClassLabels.FindOrAdd(Entry.AssetClass, ClassLabel);
                    }
                    Entry.TypeLabel = (*Cached);
                    Entry.bMissingType = (*Cached) == MissingTypeLabel;
                }

                const CContentBrowserSettings* Settings = GetDefault<CContentBrowserSettings>();
                SortListing(Listing, Settings->SortMode, Settings->bSortAscending);
            }

            LUMINA_PROFILE_SECTION("ContentBrowser Tiles Filter+Add");
            const FStringView Search(*SearchText, SearchText.Len());

            // Extension-insensitive, so a package path still matches however the VFS spelled the entry.
            const FStringView BrowseTarget = VFS::RemoveExtension(FStringView(*PendingBrowseToPath, PendingBrowseToPath.Len()));
            const FStringView RenameTarget = VFS::RemoveExtension(FStringView(*PendingRenamePath, PendingRenamePath.Len()));
            FTileViewItem*               BrowseItem = nullptr;
            FTileItem* RenameItem = nullptr;

            for (const FListingEntry& Entry : Listing)
            {
                if (!Entry.AssetClass.IsNone())
                {
                    auto Filter = FilterState.Find(Entry.AssetClass);
                    if (Filter != nullptr && !(*Filter))
                    {
                        continue;
                    }
                }

                // Folders are navigation, so only a name search hides them, and type is searchable for everything else.
                if (!Search.IsEmpty())
                {
                    const FStringView Name = VFS::FileName(Entry.Info.PathSource, true);
                    const bool bTypeMatches = !Entry.Info.IsDirectory() && !Entry.TypeLabel.IsNone() && ImGuiX::PassSearchFilter(Search, FStringView(*Entry.TypeLabel));
                    if (!ImGuiX::PassSearchFilter(Search, Name) && !bTypeMatches)
                    {
                        continue;
                    }
                }

                const bool bProtected = MountRoots::IsProtected(FStringView(*Entry.Info.VirtualPath, Entry.Info.VirtualPath.Len()));
                FTileItem* NewItem = ContentBrowserTileView.AddItemToTree<FTileItem>(nullptr, Entry.Info, bProtected, Entry.TypeLabel, Entry.bMissingType, HoverTooltipCache);

                const FStringView ItemPath = VFS::RemoveExtension(NewItem->GetVirtualPath());
                if (!BrowseTarget.IsEmpty() && ItemPath == BrowseTarget)
                {
                    BrowseItem = NewItem;
                }
                if (!RenameTarget.IsEmpty() && ItemPath == RenameTarget)
                {
                    RenameItem = NewItem;
                }
            }

            PendingBrowseToPath.Reset();

            if (BrowseItem != nullptr)
            {
                Tree->SelectAndScrollTo(BrowseItem);
            }

            // Held across rebuilds, since a dialogue factory finishes on a task thread after the first rebuild.
            if (RenameItem != nullptr)
            {
                PendingRenamePath.Reset();
                Tree->SelectAndScrollTo(RenameItem);
                ContentBrowserTileView.BeginInlineRename(RenameItem);
            }
        };

        ContentBrowserTileViewContext.KeyPressedFunction = [this] (FTileViewItem& Item, ImGuiKey Key) -> bool
        {
            if (Key == ImGuiKey_F2)
            {
                if (const TVector<FTileViewItem*>& Selections = ContentBrowserTileView.GetSelections(); Selections.Num() > 1)
                {
                    BulkRenameItems(Selections);
                    return true;
                }

                FTileItem* ContentItem = static_cast<FTileItem*>(&Item);
                if (ContentItem->IsProtected())
                {
                    ImGuiX::Notifications::NotifyError("Cannot rename a core directory");
                    return true;
                }

                ContentBrowserTileView.BeginInlineRename(ContentItem);
                return true;
            }

            if (Key == ImGuiKey_Delete)
            {
                // Delete has to take the whole set, or a marquee over fifty assets removes exactly one.
                const TVector<FTileViewItem*>& Selections = ContentBrowserTileView.GetSelections();
                if (Selections.Num() > 1)
                {
                    DeleteSelectedItems(Selections);
                    return true;
                }

                FTileItem* ContentItem = static_cast<FTileItem*>(&Item);
                if (ContentItem->IsProtected())
                {
                    ImGuiX::Notifications::NotifyError("Cannot delete a core directory");
                    return true;
                }

                OpenDeletionWarningPopup(ContentItem);
                return true;
            }

            return false;
        };

        ContentBrowserTileViewContext.ItemRenamedFunction = [this] (FTileViewItem* Item, const char* NewName)
        {
            FTileItem* ContentItem = static_cast<FTileItem*>(Item);

            // Empty or unchanged, so drop the edit rather than spam an error.
            if (NewName == nullptr || NewName[0] == 0)
            {
                return;
            }

            if (ContentItem->GetName() == FStringView(NewName))
            {
                return;
            }

            // A separator here would silently turn the rename into a move into some other folder.
            FString Reason;
            if (!AssetOps::IsValidLeafName(FStringView(NewName), &Reason))
            {
                ImGuiX::Notifications::NotifyError("Rename Failed: {0}", Reason);
                return;
            }

            FStringView PathNoExt = VFS::RemoveExtension(ContentItem->GetVirtualPath());
            FFixedString TestPath = Paths::Combine(VFS::Parent(PathNoExt), NewName);
            TestPath.Append(ContentItem->GetExtension());

            if (VFS::Exists(TestPath))
            {
                ImGuiX::Notifications::NotifyError("Rename Failed, path already exists: {0}", TestPath);
                return;
            }

            ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingRename>(ContentBrowserEditorToolInternal::FPendingRename{ FFixedString(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len()), TestPath });
        };

        // The tree selects on right-click first, so SelectedPath already names the folder under the cursor.
        DirectoryContext.ItemContextMenuFunction = [this](FTreeListView&, FTreeNodeID)
        {
            ImGuiX::PushMenuItemStyle();
            DrawContentDirectoryContextMenu();
            ImGuiX::PopMenuItemStyle();
        };

        DirectoryContext.DragDropFunction = [this](FTreeListView& Tree, FTreeNodeID Item, ETreeDropZone)
        {
            ContentBrowserEditorToolInternal::FContentBrowserListViewItemData& Data = Tree.Get<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(Item);

            FStringView SourcePath = ContentBrowserEditorToolInternal::GetDeliveredDragDropSourcePath();
            if (SourcePath.IsEmpty())
            {
                return;
            }

            HandleContentBrowserDragDrop(Data.Path, SourcePath);

            MoveSelectedTilesInto(Data.Path, SourcePath);
        };
        
        // Adds one folder node, flagged for lazy children when it actually has subdirectories.
        auto AddFolderNode = [this](FTreeListView& Tree, FTreeNodeID Parent, const VFS::FFileInfo& Info)
        {
            FFixedString DisplayName;
            DisplayName.Append(LE_ICON_FOLDER).Append(" ").Append(Info.Name.begin(), Info.Name.end());

            FTreeNodeID ItemEntity = Tree.CreateNode(Parent, FStringView(DisplayName.GetData(), DisplayName.Len()), Hash::GetHash64(Info.PathSource));
            Tree.EmplaceUserData<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(ItemEntity).Path = Info.VirtualPath.View();

            FTreeNodeDisplay& FolderDisplay = Tree.Get<FTreeNodeDisplay>(ItemEntity);
            FolderDisplay.IconText = LE_ICON_FOLDER;
            FolderDisplay.IconColor = ImVec4(0.93f, 0.79f, 0.36f, 1.0f);

            if (FStringView(*Info.VirtualPath, Info.VirtualPath.Len()) == FStringView(*SelectedPath, SelectedPath.Len()))
            {
                FTreeNodeState& State = Tree.Get<FTreeNodeState>(ItemEntity);
                State.bSelected = true;
            }

            // Probe for at least one visible subdirectory; if any exists, mark lazy so the arrow appears.
            LUMINA_PROFILE_SECTION("ContentBrowser Folder Probe");
            bool bHasSubdirs = false;
            ContentBrowserEditorToolInternal::IterateFolder(Info.VirtualPath, [&](const VFS::FFileInfo& Child)
            {
                if (Child.IsDirectory() && !ContentBrowserEditorToolInternal::ShouldHideDirectory(Child))
                {
                    bHasSubdirs = true;
                }
            });
            if (bHasSubdirs)
            {
                Tree.MarkHasLazyChildren(ItemEntity);
            }
            return ItemEntity;
        };

        DirectoryContext.RebuildTreeFunction = [this, AddFolderNode](FTreeListView& Tree)
        {
            LUMINA_PROFILE_SECTION("ContentBrowser Folder Tree Rebuild");
            // Roots are always built; their immediate children are loaded on first expand.
            auto AddRoot = [&](const char* Path, const char* Label)
            {
                FFixedString Name;
                Name = LE_ICON_FOLDER;
                Name.Append(" ").Append(Label);
                FTreeNodeID RootItem = Tree.CreateNode(InvalidTreeNode, FStringView(Name.GetData(), Name.Len()), Hash::GetHash64(FStringView(Path).GetData(), FStringView(Path).Len()));
                Tree.EmplaceUserData<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(RootItem).Path = Path;

                FTreeNodeDisplay& RootDisplay = Tree.Get<FTreeNodeDisplay>(RootItem);
                RootDisplay.IconText = LE_ICON_FOLDER;
                RootDisplay.IconColor = ImVec4(0.93f, 0.79f, 0.36f, 1.0f);

                Tree.MarkHasLazyChildren(RootItem);
                return RootItem;
            };
            // Expanding a project root reveals its real on-disk subdirs, Content for assets and Scripts for C#.
            AddRoot("/Game", "Game");
            AddRoot("/Engine/Resources", "Engine");
            if (Algo::AnyOf(MountRoots::Gather(), [](const MountRoots::FRoot& Root) { return Root.Kind == MountRoots::EKind::Plugin; }))
            {
                AddRoot(ContentBrowserEditorToolInternal::kPluginsFolder.GetData(), "Plugins");
            }
        };

        DirectoryContext.BuildChildrenFunction = [this, AddFolderNode](FTreeListView& Tree, FTreeNodeID Parent)
        {
            ContentBrowserEditorToolInternal::FContentBrowserListViewItemData& Data = Tree.Get<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(Parent);
            ContentBrowserEditorToolInternal::IterateFolder(FStringView(Data.Path.GetData(), Data.Path.Len()), [&](const VFS::FFileInfo& Info)
            {
                if (!Info.IsDirectory() || ContentBrowserEditorToolInternal::ShouldHideDirectory(Info))
                {
                    return;
                }
                AddFolderNode(Tree, Parent, Info);
            });
        };

        DirectoryContext.ItemSelectedFunction = [this] (FTreeListView& Tree, FTreeNodeID Item, bool)
        {
            if (!Item.IsValid())
            {
                return;
            }

            ContentBrowserEditorToolInternal::FContentBrowserListViewItemData& Data = Tree.Get<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(Item);

            // A no-op when the tree is only catching up, which keeps RevealPendingDirectory out of history.
            NavigateTo(FStringView(*Data.Path, Data.Path.Len()));
        };

        DirectoryContext.KeyPressedFunction = [this] (FTreeListView& Tree, FTreeNodeID Item, ImGuiKey Key) -> bool
        {
            return false;
        };
        
        DirectoryListView.MarkTreeDirty();
        ContentBrowserTileView.MarkTreeDirty();
    }

    void FContentBrowserEditorTool::Update(const FUpdateContext& UpdateContext)
    {
        // The watcher runs on its own thread, so its change is only applied to the listing here.
        if (bDiskListingChanged.exchange(false, std::memory_order_acquire))
        {
            RefreshContentBrowser();
        }

        TilePreview.Tick();
    }
    
    // Shared with the agent endpoint, so both refuse the same deletions for the same reasons.
    static bool IsAnyWorldPlayingOrSimulating()
    {
        return AssetOps::IsAnyWorldPlayingOrSimulating();
    }

    static bool IsLoadedWorldAsset(FStringView AssetPath)
    {
        return AssetOps::IsLoadedWorldAsset(AssetPath);
    }

    // Loaded packages under Directory, including any created but never saved, which a file walk misses.
    static void CollectLoadedPackagePaths(FStringView Directory, TVector<FFixedString>& OutPaths)
    {
        FFixedString Prefix(Directory.GetData(), Directory.Len());
        if (!Prefix.IsEmpty() && Prefix.Last() != '/')
        {
            Prefix.AppendChar('/');
        }

        for (TObjectIterator<CPackage> Itr; Itr; ++Itr)
        {
            CPackage* Package = *Itr;
            if (Package->HasAnyFlag(OF_MarkedDestroy) || Package->IsTransientPackage())
            {
                continue;
            }

            FFixedString PackagePath = Package->GetPackagePath();
            if (PackagePath.StartsWith(Prefix))
            {
                OutPaths.Add(Move(PackagePath));
            }
        }
    }

    bool FContentBrowserEditorTool::DestroyAssetAtPath(FStringView AssetPath)
    {
        return AssetOps::DeleteAsset(AssetPath, ToolContext).bDeleted;
    }

    void FContentBrowserEditorTool::EndFrame()
    {
        bool bWroteSomething = false;

        // Delete requests are dropped rather than queued while playing, and one notification covers them.
        const bool bWorldActive = IsAnyWorldPlayingOrSimulating();
        bool bBlockNotified = false;

        ActionRegistry.ProcessAllOf<ContentBrowserEditorToolInternal::FPendingDestroy>([&] (const ContentBrowserEditorToolInternal::FPendingDestroy& Destroy)
        {
            if (bWorldActive)
            {
                if (!bBlockNotified)
                {
                    ImGuiX::Notifications::NotifyError("Cannot delete assets while playing or simulating. Stop play first.");
                    bBlockNotified = true;
                }
                return;
            }

            // Read-only files stay as they are until made writable, and then the same delete runs again.
            if (TVector<FString> ReadOnly = AssetOps::FindReadOnlyFiles(Destroy.PendingDestroy); !ReadOnly.IsEmpty())
            {
                ToolContext->ConfirmWritable(Move(ReadOnly), [this, Path = Destroy.PendingDestroy]
                {
                    ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingDestroy>(ContentBrowserEditorToolInternal::FPendingDestroy{ Path });
                }, false);
                return;
            }

            if (VFS::IsDirectory(Destroy.PendingDestroy))
            {
                TVector<FFixedString> LoadedPaths;
                CollectLoadedPackagePaths(Destroy.PendingDestroy, LoadedPaths);

                for (const FFixedString& LoadedPath : LoadedPaths)
                {
                    if (IsLoadedWorldAsset(LoadedPath))
                    {
                        ImGuiX::Notifications::NotifyError("Cannot destroy a folder holding an open world {0}", LoadedPath);
                        return;
                    }
                }

                // Destroyed first, which also removes their files, so the walk below sees only the rest.
                for (const FFixedString& LoadedPath : LoadedPaths)
                {
                    DestroyAssetAtPath(LoadedPath);
                }

                // Sidecars live in the hidden .lmeta tree, so drop their identities after the bulk remove.
                TVector<FFixedString> TextPaths;
                TVector<FFixedString> UnloadedAssetPaths;
                VFS::RecursiveDirectoryIterator(Destroy.PendingDestroy, [&](const VFS::FFileInfo& FileInfo)
                {
                    if (FileInfo.IsDirectory()) return;
                    const FStringView Vp(*FileInfo.VirtualPath, FileInfo.VirtualPath.Len());
                    if (TextAsset::IsTextAssetPath(Vp))
                    {
                        TextPaths.Emplace(*FileInfo.VirtualPath, FileInfo.VirtualPath.Len());
                    }
                    else if (VFS::HasExtension(Vp, ".lasset"))
                    {
                        UnloadedAssetPaths.Emplace(*FileInfo.VirtualPath, FileInfo.VirtualPath.Len());
                    }
                });

                // Never loaded, so this drops the registry identity a plain file remove would strand.
                for (const FFixedString& AssetPath : UnloadedAssetPaths)
                {
                    DestroyAssetAtPath(AssetPath);
                }

                VFS::RemoveAll(Destroy.PendingDestroy);

                for (const FFixedString& Tp : TextPaths)
                {
                    FAssetRegistry::Get().TextAssetDeleted(FStringView(*Tp, Tp.Len()));
                    FCoreEditorDelegates::OnAssetDeleted.Broadcast(FStringView(*Tp, Tp.Len()));
                }

                ImGuiX::Notifications::NotifySuccess("Deleted Directory {0}", Destroy.PendingDestroy);
                bWroteSomething = true;
                return;
            }

            if (VFS::HasExtension(Destroy.PendingDestroy, ".lasset"))
            {
                if (IsLoadedWorldAsset(Destroy.PendingDestroy))
                {
                    ImGuiX::Notifications::NotifyError("Cannot destroy a world that's open {0}", Destroy.PendingDestroy);
                    return;
                }

                if (DestroyAssetAtPath(Destroy.PendingDestroy))
                {
                    ImGuiX::Notifications::NotifySuccess("Deleted Asset {0}", Destroy.PendingDestroy);
                    bWroteSomething = true;
                }
                return;
            }

            // Plain file (script, widget, audio, etc.), disk-level remove only.
            if (VFS::Remove(Destroy.PendingDestroy))
            {
                // Drop the text-asset identity + its sidecar.
                if (TextAsset::IsTextAssetPath(Destroy.PendingDestroy))
                {
                    FAssetRegistry::Get().TextAssetDeleted(Destroy.PendingDestroy);
                    FCoreEditorDelegates::OnAssetDeleted.Broadcast(Destroy.PendingDestroy);
                }
                ImGuiX::Notifications::NotifySuccess("Deleted {0}", Destroy.PendingDestroy);
                bWroteSomething = true;
            }
            else
            {
                ImGuiX::Notifications::NotifyError("Failed to delete {0}", Destroy.PendingDestroy);
            }
		});
        
        ActionRegistry.ProcessAllOf<ContentBrowserEditorToolInternal::FPendingRename>([&](ContentBrowserEditorToolInternal::FPendingRename& Rename)
        {
            if (TVector<FString> ReadOnly = AssetOps::FindReadOnlyFiles(Rename.OldName); !ReadOnly.IsEmpty())
            {
                ToolContext->ConfirmWritable(Move(ReadOnly), [this, Retry = Rename]
                {
                    ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingRename>(ContentBrowserEditorToolInternal::FPendingRename(Retry));
                }, false);
                return;
            }

            const AssetOps::FPathOpResult Result = AssetOps::MovePath(Rename.OldName, Rename.NewName);

            if (!Result.bSucceeded)
            {
                ImGuiX::Notifications::NotifyError("Rename Failed: {0}", Result.Error);
                return;
            }

            ImGuiX::Notifications::NotifySuccess("Rename Success");
            bWroteSomething = true;
        });


        if (bWroteSomething)
        {
            RefreshContentBrowser();
        }
    }
    
    void FContentBrowserEditorTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGuiID topDockID = 0, bottomLeftDockID = 0, bottomCenterDockID = 0, bottomRightDockID = 0;
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Down, 0.5f, &bottomCenterDockID, &topDockID);
        ImGui::DockBuilderSplitNode(bottomCenterDockID, ImGuiDir_Right, 0.66f, &bottomCenterDockID, &bottomLeftDockID);
        ImGui::DockBuilderSplitNode(bottomCenterDockID, ImGuiDir_Right, 0.5f, &bottomRightDockID, &bottomCenterDockID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName("Content"), bottomCenterDockID);
    }

    void FContentBrowserEditorTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Browse",
            "Left panel is the directory tree, right is the tile grid for the selected folder. "
            "Double-click a folder to enter, double-click an asset to open its editor.");
        DrawHelpTextRow("Create",
            "Right-click empty space in the tile grid for the New menu (Material, Prefab, C# script, etc). "
            "Right-click a folder for create-in-place.");
        DrawHelpTextRow("Import",
            "Drag external files (FBX, PNG, WAV, ...) onto the tile grid to import. "
            "Each importer maps to a CObject asset class.");
        DrawHelpTextRow("Drag & Drop",
            "Drag an asset tile into the world viewport, outliner, or a property field that accepts its type. "
            "Filtering happens at drop-time based on the asset class.");
        DrawHelpTextRow("Filter",
            "Filter menu hides asset classes you don't want to see. View Options changes tile size.");
        DrawHelpTextRow("Rename / Delete",
            "F2 renames the tile in place, or opens Bulk Rename when several are selected; Delete removes. References follow a rename by asset GUID, "
            "so inbound references stay intact without redirectors.");
    }

    FFixedString FContentBrowserEditorTool::MakeTypeLabel(const VFS::FFileInfo& FileInfo)
    {
        if (FileInfo.IsDirectory())
        {
            return FFixedString("FOLDER");
        }

        if (FileInfo.IsLAsset())
        {
            const FStringView Path(*FileInfo.VirtualPath, FileInfo.VirtualPath.Len());
            if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
            {
                return ContentBrowserEditorToolInternal::UpperTypeTag(Data->AssetClass);
            }
            // Discovered on disk but not registered yet; the tile still needs a stable line.
            return FFixedString("ASSET");
        }

        // A loose file shows its extension, minus the dot.
        const FString Ext = FileInfo.GetExt();
        FFixedString Out(FStringView(Ext).Mid(Ext.StartsWith(".") ? 1 : 0));
        Out.ToUpper();
        return Out;
    }

    void FContentBrowserEditorTool::RefreshFilterClasses()
    {
        // Seeding from factories omitted types that have none, and a missing entry defaulted to shown.
        for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([](const FAssetData& Asset) { return !Asset.AssetClass.IsNone(); }))
        {
            if (!FilterState.Contains(Data->AssetClass))
            {
                // Existing choices win; only genuinely new types default to visible.
                FilterState.TryAdd(Data->AssetClass, true);
            }
        }
    }

    void FContentBrowserEditorTool::DrawToolMenu(const FUpdateContext& UpdateContext)
    {
        // Search first, since it is reached for most often and reads as part of the path bar.
        ImGui::SetNextItemWidth(200.0f);
        if (ImGuiX::InputText("##ContentSearch", SearchText, ImGuiInputTextFlags_None, LE_ICON_MAGNIFY " Search..."))
        {
            RefilterContentBrowser();
        }

        if (!SearchText.IsEmpty())
        {
            ImGui::SameLine();
            if (ImGui::SmallButton(LE_ICON_CLOSE "##ClearSearch"))
            {
                SearchText.Reset();
                RefilterContentBrowser();
            }
        }

        // A filter left on is visible from the menu bar rather than discovered as vanished assets.
        uint32 HiddenTypes = 0;
        for (const auto& [Name, State] : FilterState)
        {
            HiddenTypes += State ? 0u : 1u;
        }

        const FFixedString FilterLabel = HiddenTypes > 0
            ? FormatAs<FFixedString>(LE_ICON_FILTER " Filter ({} hidden)###Filter", HiddenTypes)
            : FFixedString(LE_ICON_FILTER " Filter###Filter");

        if (HiddenTypes > 0)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::AccentAlt());
        }
        const bool bFilterOpen = ImGui::BeginMenu(*FilterLabel);
        if (HiddenTypes > 0)
        {
            ImGui::PopStyleColor();
        }

        if (bFilterOpen)
        {
            // A missing entry means shown, so the map has to be complete when DRAWN, not on every refresh.
            RefreshFilterClasses();

            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(2, 2));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8, 2));

            if (ImGui::SmallButton("Show All"))
            {
                for (auto& [Name, State] : FilterState) { State = true; }
                RefilterContentBrowser();
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Hide All"))
            {
                for (auto& [Name, State] : FilterState) { State = false; }
                RefilterContentBrowser();
            }

            ImGui::Separator();

            if (FilterState.IsEmpty())
            {
                ImGui::TextDisabled("No assets discovered yet.");
            }

            // Alphabetical, since bucket order is arbitrary and would reshuffle whenever a type is discovered.
            TVector<FName> Names;
            Names.Reserve(FilterState.Num());
            for (const auto& [Name, State] : FilterState)
            {
                Names.Add(Name);
            }
            Algo::Sort(Names, [](const FName& A, const FName& B)
            {
                return strcmp(*A, *B) < 0;
            });

            for (const FName& Name : Names)
            {
                bool& State = FilterState[Name];
                if (ImGui::Checkbox(*ContentBrowserEditorToolInternal::FriendlyClassName(Name), &State))
                {
                    RefilterContentBrowser();
                }
            }

            ImGui::PopStyleVar(2);
            ImGui::EndMenu();
        }

		if (ImGui::BeginMenu(LE_ICON_COGS " View Options"))
        {
            ImGui::SetNextItemWidth(128.0f);
            if (ImGuiX::SliderFloat("##Zoom", &ContentBrowserTileSize, 46.0f, 256.0f, "Tile: %.1fx"))
            {
                GetMutableDefault<CContentBrowserSettings>()->TileSize = ContentBrowserTileSize;
                Global::GConfig->SaveSettings(CContentBrowserSettings::StaticClass());
                ContentBrowserTileView.SetTileSize(ContentBrowserTileSize);
            }

            ImGui::SeparatorText("Sort By");
            CContentBrowserSettings* Settings = GetMutableDefault<CContentBrowserSettings>();
            bool bSortChanged = false;
            constexpr const char* SortModeLabels[] = { "Name", "Type", "Size", "Date Modified" };
            for (uint8 Index = 0; Index < std::size(SortModeLabels); ++Index)
            {
                const EContentBrowserSortMode Mode = static_cast<EContentBrowserSortMode>(Index);
                if (ImGui::MenuItem(SortModeLabels[Index], nullptr, Settings->SortMode == Mode))
                {
                    Settings->SortMode = Mode;
                    bSortChanged = true;
                }
            }
            ImGui::Separator();
            bSortChanged |= ImGui::MenuItem("Ascending", nullptr, &Settings->bSortAscending);
            if (bSortChanged)
            {
                Global::GConfig->SaveSettings(CContentBrowserSettings::StaticClass());
                RefreshContentBrowser();
            }

            ImGui::EndMenu();
        }
    }

    void FContentBrowserEditorTool::HandleContentBrowserDragDrop(FStringView DropPath, FStringView PayloadPath)
    {
        if (DropPath == ContentBrowserEditorToolInternal::kPluginsFolder)
        {
            return;
        }

        int32 Pos = PayloadPath.FindLastOf('/');
        FStringView DirName = (Pos != Constants::kIndexNone) ? PayloadPath.Mid(Pos + 1) : PayloadPath;
        
        FFixedString OldName(PayloadPath.GetData(), PayloadPath.Len());
        FFixedString NewName = Paths::Combine(DropPath, DirName);

        ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingRename>(ContentBrowserEditorToolInternal::FPendingRename{ OldName, NewName });
    }

    void FContentBrowserEditorTool::MoveSelectedTilesInto(FStringView DropPath, FStringView SourcePath)
    {
        for (FTileViewItem* Item : ContentBrowserTileView.GetSelections())
        {
            const FStringView ItemPath = static_cast<FTileItem*>(Item)->GetVirtualPath();
            if (ItemPath != SourcePath && ItemPath != DropPath)
            {
                HandleContentBrowserDragDrop(DropPath, ItemPath);
            }
        }
    }

    void FContentBrowserEditorTool::OpenDeletionWarningPopup(const FTileItem* Item)
    {
        TVector<FFixedString> Paths;
        Paths.Emplace(Item->GetVirtualPath().GetData(), Item->GetVirtualPath().Len());

        RequestDeletion(Move(Paths), 0);
    }

    FFixedString FContentBrowserEditorTool::FindBlockingPrefabs(const TVector<FFixedString>& Paths) const
    {
        FFixedString Dependents;

        for (const FFixedString& Path : Paths)
        {
            const FString Found = AssetOps::FindDependentPrefabs(FStringView(*Path, Path.Len()));
            if (Found.IsEmpty())
            {
                continue;
            }
            if (!Dependents.IsEmpty())
            {
                Dependents += ", ";
            }
            Dependents += *Found;
        }

        return Dependents;
    }

    void FContentBrowserEditorTool::OpenReplaceReferencesModal(const FTileItem* Item)
    {
        TVector<FFixedString> Paths;
        Paths.Emplace(Item->GetVirtualPath().GetData(), Item->GetVirtualPath().Len());

        TVector<FAssetReferenceFixup> Plan = ReplaceReferences::BuildPlan(Paths);
        if (Plan.IsEmpty())
        {
            ImGuiX::Notifications::NotifyInfo("Nothing references '{0}'", Item->GetName());
            return;
        }

        ReplaceReferences::OpenModal(ToolContext, Move(Plan), EReferenceFixupMode::Standalone, 1, nullptr);
    }

    void FContentBrowserEditorTool::RequestDeletion(TVector<FFixedString> Paths, int32 ProtectedCount)
    {
        if (Paths.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("Nothing to delete, every selected entry is protected");
            return;
        }

        if (IsAnyWorldPlayingOrSimulating())
        {
            ImGuiX::Notifications::NotifyError("Stop play before deleting content");
            return;
        }

        // Refused rather than cascaded, since a variant is defined by its parent and a nested copy by its prefab.
        const FFixedString Dependents = FindBlockingPrefabs(Paths);
        if (!Dependents.IsEmpty())
        {
            ImGuiX::Notifications::NotifyError("A selected prefab is the parent of, or placed inside, {0}. Change or delete those first.",
                Dependents);
            return;
        }

        auto Commit = [this, Paths, ProtectedCount]()
        {
            for (const FFixedString& Path : Paths)
            {
                ActionRegistry.EnqueueAction<ContentBrowserEditorToolInternal::FPendingDestroy>(ContentBrowserEditorToolInternal::FPendingDestroy{ Path });
            }

            if (ProtectedCount > 0)
            {
                ImGuiX::Notifications::NotifyWarning("Skipped {0} protected entries", ProtectedCount);
            }

            // Queued destruction kills the tiles, so a held selection pointer is a crash on the next draw.
            ContentBrowserTileView.ClearSelections();
        };

        TVector<FAssetReferenceFixup> Plan = ReplaceReferences::BuildPlan(Paths);
        if (!Plan.IsEmpty())
        {
            ReplaceReferences::OpenModal(ToolContext, Move(Plan), EReferenceFixupMode::BeforeDelete, (uint32)Paths.Num(),
                [Commit = Move(Commit)](bool bProceed)
                {
                    if (bProceed)
                    {
                        Commit();
                    }
                });
            return;
        }

        // Nothing points at these, so the plain confirmation is the whole safety story.
        if (Paths.Num() == 1)
        {
            const FStringView Name = VFS::FileName(FStringView(*Paths[0], Paths[0].Len()), true);

            if (!VFS::IsEmpty(Paths[0]) &&
                !Dialogs::Confirmation("Confirm Deletion", "Are you sure you want to delete \"{0}\"?\n""\nThis action cannot be undone.", Name))
            {
                return;
            }
        }
        else if (!Dialogs::Confirmation("Confirm Deletion",
            "Are you sure you want to delete {0} selected item(s)?\n""\nThis action cannot be undone.", Paths.Num()))
        {
            return;
        }

        Commit();
    }

    void FContentBrowserEditorTool::OnProjectLoaded()
    {
        // Clearing is safe, since FDirectoryWatcher's destructor stops its worker thread.
        for (FContentWatcher& W : Watchers)
        {
            if (W.Watcher)
            {
                W.Watcher->Stop();
            }
        }
        Watchers.Reset();

        auto SpawnWatcher = [this](FFixedString DiskRoot, FStringView VirtualPrefix)
        {
            Paths::Normalize(DiskRoot);
            DiskRoot.SetLen(Paths::TrimTrailingSeparators(DiskRoot).Len());
            if (DiskRoot.IsEmpty())
            {
                return;
            }

            FContentWatcher Entry;
            Entry.VirtualPrefix = FStringView(VirtualPrefix.GetData(), VirtualPrefix.Len());
            Entry.WatchRootLen = DiskRoot.Len();
            Entry.Watcher      = MakeUnique<FDirectoryWatcher>();

            // Captured by value so the callback is self-contained even if Watchers reallocates.
            const FFixedString Prefix = Entry.VirtualPrefix;
            const int32       RootLen = Entry.WatchRootLen;

            auto MakeVirtualPath = [Prefix, RootLen](FStringView AbsPath) -> FFixedString
            {
                FFixedString Out;
                Out.Append(*Prefix, Prefix.Len());
                if (AbsPath.Len() > RootLen)
                {
                    FStringView Tail = AbsPath.Mid(RootLen);
                    if (!Tail.IsEmpty() && Tail[0] != '/')
                    {
                        Out.Append("/");
                    }
                    Out.Append(Tail.GetData(), Tail.Len());
                }
                return Out;
            };

            Entry.Watcher->Watch(DiskRoot, [this, MakeVirtualPath](const FFileEvent& Event)
            {
                const FFixedString RelativePath = MakeVirtualPath(Event.Path);
                const FStringView  RelView(*RelativePath, RelativePath.Len());

                // Our own hidden identity sidecars, ignored so writing one does not churn the browser.
                if (TextAssetSidecar::IsSidecarPath(RelView))
                {
                    return;
                }
                
                FCoreDelegates::OnContentFileModified.Broadcast(RelView);
                
                if (TextAsset::IsTextAssetPath(RelView))
                {
                    const EFileAction Action  = Event.Action;
                    const FFixedString NewPath = RelativePath;
                    const FFixedString OldPath = (Action == EFileAction::Renamed) ? MakeVirtualPath(Event.OldPath) : FFixedString();

                    MainThread::Enqueue([Action, NewPath, OldPath]
                    {
                        FAssetRegistry& Reg = FAssetRegistry::Get();
                        const FStringView New(*NewPath, NewPath.Len());
                        switch (Action)
                        {
                        case EFileAction::Added:   Reg.TextAssetCreated(New); break;
                        case EFileAction::Removed: Reg.TextAssetDeleted(New); break;
                        case EFileAction::Renamed: Reg.TextAssetRenamed(FStringView(*OldPath, OldPath.Len()), New); break;
                        default: break;
                        }
                    });
                }

                const bool bPackageLeftPath = Event.Action == EFileAction::Removed || Event.Action == EFileAction::Renamed;
                const FFixedString LeftPath = Event.Action == EFileAction::Renamed ? MakeVirtualPath(Event.OldPath) : RelativePath;
                if (bPackageLeftPath && VFS::HasExtension(LeftPath, ".lasset"))
                {
                    MainThread::Enqueue([LeftPath]
                    {
                        // Saves replace the file by rename, so only a path still missing now was really deleted or moved.
                        const FStringView Path(*LeftPath, LeftPath.Len());
                        if (VFS::Exists(Path))
                        {
                            return;
                        }

                        FAssetRegistry& Reg = FAssetRegistry::Get();
                        if (const FAssetDataPtr Stale = Reg.GetAssetByPath(Path))
                        {
                            const FGuid StaleGUID = Stale->AssetGUID;
                            Reg.AssetDeleted(StaleGUID);
                        }
                    });
                }

                // A file any path wrote, an import or a creation task included, reaches the listing through here.
                const bool bListed = TextAsset::IsTextAssetPath(RelView) || VFS::HasExtension(Event.Path, ".cs") || VFS::HasExtension(RelativePath, ".lasset");
                if (bListed && Event.Action != EFileAction::Modified)
                {
                    bDiskListingChanged.store(true, std::memory_order_release);
                }

                // The scripting layer decides what is a script source and how long a burst settles, so the browser only reports.
                if (Event.Action != EFileAction::Modified)
                {
                    DotNet::NotifyScriptSourceChanged(Event.Path);
                }
            });

            Watchers.Emplace(Move(Entry));
        };

        // Project's Content (assets), under the /Game mount. Always present.
        SpawnWatcher(Global::GEditorEngine->GetProjectContentDirectory(), FStringView("/Game/Content"));

        // The project's C# sources, sibling to Content under /Game.
        SpawnWatcher(Global::GEditorEngine->GetProjectScriptsDirectory(), FStringView("/Game/Scripts"));

        // A plugin's assets and C# sources, watched apart so its Binaries and Intermediates churn reaches nothing.
        for (const FPlugin* Plugin : FPluginManager::Get().GetEnabledPlugins())
        {
            if (!Plugin->IsMounted())
            {
                continue;
            }
            for (const FStringView Folder : { MountRoots::kContent, MountRoots::kScripts })
            {
                const FString Disk = FString(Plugin->GetDirectory()) + "/" + FString(Folder);
                if (Filesystem::IsDirectory(Disk))
                {
                    SpawnWatcher(FFixedString(*Disk, Disk.Len()), Plugin->GetMountAlias() + "/" + FString(Folder));
                }
            }
        }

        // Lands on /Game so the browser shows content immediately rather than a stale path.
        SelectedPath = "/Game";
        NavBackStack.Reset();
        NavForwardStack.Reset();
        RefreshContentBrowser();
    }

    bool FContentBrowserEditorTool::DrawImportWindow(
        CImporter* Importer,
        const FImportRequest& Request,
        int32 RemainingCount,
        bool& bShouldClose,
        bool& bOutApplyToAll)
    {
        ImGuiX::Font::PushFont(ImGuiX::Font::EFont::LargeBold);
        ImGuiX::TextColoredUnformatted(EditorColors::Accent(), LE_ICON_IMPORT);
        ImGui::SameLine();
        ImGui::TextUnformatted(VFS::FileName(Request.SourcePath).GetData());
        ImGui::PopFont();

        ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
        ImGui::TextUnformatted(*Request.DestinationPath);
        ImGui::PopStyleColor();

        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        // Settings scroll; the footer stays pinned so the buttons never walk off a long options list.
        const float FooterHeight = ImGui::GetFrameHeightWithSpacing() + ImGui::GetStyle().ItemSpacing.y * 2.0f;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f, 12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8.0f, 6.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(8.0f, 5.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 4.0f);

        if (ImGui::BeginChild("##ImportSettings", ImVec2(0.0f, -FooterHeight), ImGuiChildFlags_AlwaysUseWindowPadding))
        {
            DrawImportPresetBar(Importer, Request);
            ImportDialogSettings = ImportPipeline::SaveSettings(Importer);

            // Options come from the importer's reflected properties, so a new importer gets its UI free.
            if (ImportSettingsTable)
            {
                ImportSettingsTable->DrawTree();
            }

            ImGui::Spacing();
            Importer->DrawSourcePreview();
        }
        ImGui::EndChild();

        ImGui::PopStyleVar(4);

        ImGui::Separator();
        ImGui::Spacing();

        constexpr float ButtonWidth = 110.0f;
        const bool bHasMore = RemainingCount > 0;

        if (bHasMore)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::Text("%d more queued", RemainingCount);
            ImGui::PopStyleColor();
            ImGui::SameLine();
        }

        const float ButtonCount = bHasMore ? 3.0f : 2.0f;
        const float ButtonsWidth = ButtonWidth * ButtonCount + ImGui::GetStyle().ItemSpacing.x * (ButtonCount - 1.0f);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ButtonsWidth);

        bool bConfirmed = false;
        if (ImGui::Button("Import", ImVec2(ButtonWidth, 0.0f)))
        {
            bConfirmed = true;
            bShouldClose = true;
        }

        if (bHasMore)
        {
            ImGui::SameLine();

            // These become the answer for everything still queued, so the rest import without asking.
            if (ImGui::Button("Import All", ImVec2(ButtonWidth, 0.0f)))
            {
                BatchImportSetups[Importer->GetClass()] = ImportPipeline::FImportSetup{
                    TStrongObjectPtr<CImportPreset>(ImportPipeline::FindProvenancePreset(Importer)),
                    FJsonValue::MakeMergePatch(Importer->Provenance.Base, ImportPipeline::SaveSettings(Importer)) };
                bConfirmed = true;
                bShouldClose = true;
                bOutApplyToAll = true;
            }
        }

        ImGui::SameLine();

        ImGui::PushStyleColor(ImGuiCol_Button, EditorColors::Danger());
        if (ImGui::Button("Cancel", ImVec2(ButtonWidth, 0.0f)))
        {
            bShouldClose = true;
        }
        ImGui::PopStyleColor();

        return bConfirmed;
    }

    void FContentBrowserEditorTool::DrawImportPresetBar(CImporter* Importer, const FImportRequest& Request)
    {
        CImportPreset* Current = ImportPipeline::FindProvenancePreset(Importer);

        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("Preset");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(280.0f);
        if (ImGui::BeginCombo("##ImportPreset", Current != nullptr ? *Current->GetName() : "None"))
        {
            // Picking a preset resolves the settings afresh, so changes made by hand in this window are dropped.
            auto Apply = [&](CImportPreset* Preset)
            {
                FString Error;
                if (!ImportPipeline::ResolveSettings(Importer, Request, ImportPipeline::FImportSetup{ TStrongObjectPtr<CImportPreset>(Preset), FJsonValue() }, Error))
                {
                    ImGuiX::Notifications::NotifyError("Could not apply the preset: {0}", Error);
                }
            };
            if (ImGui::Selectable("None", Current == nullptr))
            {
                Apply(nullptr);
            }
            for (CImportPreset* Preset : ImportPipeline::FindPresetsFor(Importer->GetClass()))
            {
                ImGui::PushID(Preset);
                if (ImGui::Selectable(*Preset->GetName(), Preset == Current))
                {
                    Apply(Preset);
                }
                ImGui::PopID();
            }
            ImGui::EndCombo();
        }

        ImGui::SameLine();
        if (ImGui::Button(LE_ICON_CONTENT_SAVE " Save as Preset..."))
        {
            const FStringView ImporterName = Importer->GetImporterDisplayName();
            PresetSavePath = SelectedPath;
            PresetSavePath.Append("/IP_").Append(ImporterName.GetData(), ImporterName.Len());
            ImGui::OpenPopup("##SaveImportPreset");
        }
        if (ImGui::BeginPopup("##SaveImportPreset"))
        {
            ImGui::SetNextItemWidth(420.0f);
            ImGuiX::InputText("##PresetPath", PresetSavePath);
            if (ImGui::Button("Save"))
            {
                FString Error;
                if (TStrongObjectPtr<CImportPreset> Preset = ImportPipeline::CreatePreset(Importer, FStringView(*PresetSavePath, PresetSavePath.Len()), Error))
                {
                    Importer->Provenance.Preset = Preset->GetGUID().ToString();
                    Importer->Provenance.Base   = ImportPipeline::SaveSettings(Importer);
                    ImGuiX::Notifications::NotifySuccess("Saved preset \"{0}\"", PresetSavePath);
                    RefreshContentBrowser();
                }
                else
                {
                    ImGuiX::Notifications::NotifyError("Could not save the preset: {0}", Error);
                }
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }

        if (!Importer->Provenance.Rules.IsEmpty())
        {
            FString Rules;
            for (const FString& Rule : Importer->Provenance.Rules)
            {
                Rules += (Rules.IsEmpty() ? "" : ", ") + Rule;
            }
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::Text("Rules applied: %s", *Rules);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
    }

    void FContentBrowserEditorTool::OpenImportSettingsTable(CImporter* Importer)
    {
        ImportSettingsTable = MakeUnique<FPropertyTable>(Importer);
        ImportSettingsTable->SetShowSearchBar(false);
        ImportDialogDefaults = ImportPipeline::SaveSettings(Importer->GetClass()->GetDefaultObject<CImporter>());
        ImportDialogSettings = ImportPipeline::SaveSettings(Importer);

        const float TagWidth = ImGui::CalcTextSize("edited").x + ImGui::GetStyle().ItemSpacing.x;
        ImportSettingsTable->SetTrailingControl([this, Importer](FProperty* Property, FStringView)
        {
            // Nested rows have no entry of their own in the settings, so only top-level ones are tagged.
            if (Importer->GetClass()->GetProperty(Property->GetPropertyName()) != Property)
            {
                return;
            }
            const FStringView Key(*Property->GetPropertyName());
            auto Same = [](const FJsonValue* A, const FJsonValue* B) { return A != nullptr && B != nullptr ? *A == *B : A == B; };
            const FJsonValue* Settings = ImportDialogSettings.Find(Key);
            const FJsonValue* Base     = Importer->Provenance.Base.Find(Key);
            const FJsonValue* Ruled    = Importer->Provenance.Ruled.Find(Key);

            const char* Tag = nullptr;
            if (!Same(Settings, Base))
            {
                Tag = "edited";
            }
            else if (!Same(Base, Ruled))
            {
                Tag = "preset";
            }
            else if (!Same(Ruled, ImportDialogDefaults.Find(Key)))
            {
                Tag = "rule";
            }
            if (Tag != nullptr)
            {
                ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
                ImGui::TextUnformatted(Tag);
                ImGui::PopStyleColor();
            }
        }, TagWidth);
    }

    FFixedString FContentBrowserEditorTool::MakeUniqueImportDestination(FStringView SourcePath)
    {
        // A package name strips any extension, so Foo.png and Foo.jpg both want to be Foo.
        const FFixedString Base = Paths::Combine(SelectedPath, VFS::FileName(SourcePath, true));

        // Testing only the source path tests a name that can never exist, since the asset lands as .lasset.
        return Import::PathReservations::Reserve(Base);
    }

    void FContentBrowserEditorTool::StartImport(CImporter* Importer, const FImportRequest& Request)
    {
        Jobs::Spawn(Jobs::EJobPriority::Normal, [](FContentBrowserEditorTool* Self, CImporter* InImporter, FImportRequest InRequest) -> Jobs::TTask<void>
        {
            const FStringView SourceName = VFS::FileName(InRequest.SourcePath, true);
            const FFixedString Title = FormatAs<FFixedString>("Importing {}", FStringView(SourceName.GetData(), SourceName.Len()));
            FScopedSlowTask SlowTask(1.0f, Title, "Processing...");

            FImportResult Result;
            InImporter->Build(InRequest, Result, &SlowTask);
            Result.Finish(InRequest);

            const bool bSucceeded = Result.Succeeded();
            const FString Error   = Result.Error;

            MainThread::Enqueue([Self, InImporter, InRequest, bSucceeded, Error]()
            {
                CImporter::DestroyImporter(InImporter);

                // Released only now, since on success the package is registered and on failure the name frees up.
                Import::PathReservations::Release(InRequest.DestinationPath);

                Self->RefreshContentBrowser();
                if (bSucceeded)
                {
                    ImGuiX::Notifications::NotifySuccess("Successfully Imported: \"{0}\"", InRequest.SourcePath);
                }
                else
                {
                    ImGuiX::Notifications::NotifyError("Failed to import \"{0}\": {1}", InRequest.SourcePath, Error);
                }
            });
            co_return;
        }, this, Importer, Request);
    }

    void FContentBrowserEditorTool::TryImport(const FFixedString& Path)
    {
        TVector<FFixedString> Single;
        Single.Add(Path);
        TryImport(Single);
    }

    void FContentBrowserEditorTool::TryImport(const TVector<FFixedString>& Paths)
    {
        if (!MountRoots::IsInFolder(FStringView(*SelectedPath, SelectedPath.Len()), MountRoots::kContent))
        {
            ImGuiX::Notifications::NotifyWarning("Cannot import into \"{0}\". Assets have to live under a Content folder.", SelectedPath);
            return;
        }

        // Only importers that ask something are queued, so forty PNGs and one FBX is a single prompt.
        for (const FFixedString& Path : Paths)
        {
            CImporter* ImporterCDO = CImporter::FindImporterForExtension(VFS::Extension(Path));
            if (ImporterCDO == nullptr)
            {
                ImGuiX::Notifications::NotifyWarning("No importer for \"{0}\"", VFS::FileName(Path).GetData());
                continue;
            }

            if (!ImporterCDO->HasSettingsDialogue())
            {
                const FFixedString Destination = MakeUniqueImportDestination(Path);
                if (Destination.IsEmpty())
                {
                    ImGuiX::Notifications::NotifyError("No free asset name for \"{0}\"", VFS::FileName(Path).GetData());
                    continue;
                }

                const FImportRequest Request{ Path, Destination };
                FString Error;
                CImporter* Importer = ImportPipeline::CreateImporter(ImporterCDO->GetClass(), Request, ImportPipeline::FImportSetup(), Error);
                if (Importer == nullptr)
                {
                    ImGuiX::Notifications::NotifyError("Failed to import \"{0}\": {1}", Path, Error);
                    Import::PathReservations::Release(Destination);
                    continue;
                }
                StartImport(Importer, Request);
                continue;
            }

            // Destinations are taken at the front of the queue, or reserving forty names makes every later one a copy.
            PendingImports.Enqueue(Path);
        }

        // A queue already running will pick these up when it advances.
        if (!bImportWindowOpen)
        {
            ProcessNextImport();
        }
    }

    struct FContentBrowserEditorTool::FImportDialogState
    {
        FContentBrowserEditorTool* Browser;
        CImporter*                 Importer;
        FImportRequest             Request;

        // A queued import reserved its name and moves the queue on, where a reimport writes over its own asset.
        bool                       bQueued;
        bool                       bShouldClose = false;
        bool                       bStarted     = false;

        FImportDialogState(FContentBrowserEditorTool* InBrowser, CImporter* InImporter, const FImportRequest& InRequest, bool bInQueued)
            : Browser(InBrowser), Importer(InImporter), Request(InRequest), bQueued(bInQueued)
        {
        }

        FImportDialogState(const FImportDialogState&) = delete;
        FImportDialogState& operator=(const FImportDialogState&) = delete;

        ~FImportDialogState()
        {
            Browser->ImportSettingsTable.reset();

            // Canceled means the build never ran, so nothing else releases the name or the importer.
            if (!bStarted)
            {
                CImporter::DestroyImporter(Importer);
                if (bQueued)
                {
                    Import::PathReservations::Release(Request.DestinationPath);
                }
            }

            Browser->bImportWindowOpen = false;
            if (bQueued)
            {
                // Advanced here, not from the confirm branch, so canceling one file skips only it.
                MainThread::Enqueue([Browser = Browser]() { Browser->ProcessNextImport(); });
            }
        }
    };

    void FContentBrowserEditorTool::ProcessNextImport()
    {
        FFixedString Path;
        CImporter* ImporterCDO = nullptr;
        FFixedString DestinationPath;

        for (;;)
        {
            if (!PendingImports.Dequeue(Path))
            {
                // The batch is over, so the next one starts by asking again.
                bApplyImportSettingsToAll = false;
                BatchImportSetups.Reset();
                return;
            }

            ImporterCDO = CImporter::FindImporterForExtension(VFS::Extension(Path));
            if (ImporterCDO == nullptr)
            {
                continue;
            }

            DestinationPath = MakeUniqueImportDestination(Path);
            if (DestinationPath.IsEmpty())
            {
                ImGuiX::Notifications::NotifyError("No free asset name for \"{0}\"", VFS::FileName(Path).GetData());
                continue;
            }

            break;
        }

        const FImportRequest Request{ Path, DestinationPath };
        const ImportPipeline::FImportSetup* Batch = BatchImportSetups.Find(ImporterCDO->GetClass());
        FString CreateError;
        CImporter* Importer = ImportPipeline::CreateImporter(ImporterCDO->GetClass(), Request, Batch != nullptr ? *Batch : ImportPipeline::FImportSetup(), CreateError);
        if (Importer == nullptr)
        {
            ImGuiX::Notifications::NotifyError("Failed to import \"{0}\": {1}", Path, CreateError);
            Import::PathReservations::Release(DestinationPath);
            MainThread::Enqueue([this]() { ProcessNextImport(); });
            return;
        }

        bImportWindowOpen = true;

        // Import All reuses the chosen OPTIONS, not the previous file's parse, so each file still parses.
        Jobs::Spawn(Jobs::EJobPriority::Normal, [](FContentBrowserEditorTool* Self, CImporter* InImporter, FImportRequest InRequest) -> Jobs::TTask<void>
        {
            const FStringView SourceName = VFS::FileName(InRequest.SourcePath, true);
            const FFixedString Title = FormatAs<FFixedString>("Reading {}", FStringView(SourceName.GetData(), SourceName.Len()));
            FScopedSlowTask SlowTask(1.0f, Title, "Parsing source file...");

            FString Error;
            const bool bParsed = InImporter->ParseSource(InRequest, Error, &SlowTask);

            MainThread::Enqueue([Self, InImporter, InRequest, bParsed, Error]() mutable
            {
                if (!bParsed)
                {
                    ImGuiX::Notifications::NotifyError("Failed to import \"{0}\": {1}", InRequest.SourcePath, Error);
                    CImporter::DestroyImporter(InImporter);
                    // Nothing will be created at the reserved name, so hand it back.
                    Import::PathReservations::Release(InRequest.DestinationPath);
                    Self->bImportWindowOpen = false;
                    Self->ProcessNextImport();
                    return;
                }

                if (Self->bApplyImportSettingsToAll)
                {
                    Self->StartImport(InImporter, InRequest);
                    Self->bImportWindowOpen = false;
                    Self->ProcessNextImport();
                    return;
                }

                // The preview mints a GPU texture per source image, wasted on an import that never asks.
                InImporter->PrepareSettingsPreview();
                Self->OpenImportSettingsTable(InImporter);

                constexpr bool bQueued = true;
                auto SharedState = MakeShared<FImportDialogState>(Self, InImporter, InRequest, bQueued);

                Self->ToolContext->PushModal("Import", {940, 900},
                    [Self, InImporter, InRequest, SharedState]() mutable
                    {
                        bool bApplyToAll = false;

                        if (Self->DrawImportWindow(InImporter, InRequest, Self->PendingImports.Num(),
                                             SharedState->bShouldClose, bApplyToAll))
                        {
                            Self->bApplyImportSettingsToAll = bApplyToAll;
                            SharedState->bStarted = true;
                            Self->StartImport(InImporter, InRequest);
                        }

                        return SharedState->bShouldClose;
                    });
            });
            co_return;
        }, this, Importer, Request);
    }

    void FContentBrowserEditorTool::DrawDirectoryBrowser(bool bIsFocused, ImVec2 Size)
    {
        ImGui::PushStyleColor(ImGuiCol_ChildBg, EditorColors::PanelBg());
        
        // ResizeX turns the size argument into a first-use default and persists the user's width.
        ImGui::BeginChild("Directories", Size, ImGuiChildFlags_ResizeX, ImGuiWindowFlags_HorizontalScrollbar);
        
        // The widget owns the popup, so pushing here is the only way it picks up the same styling.
        ImGuiX::PushMenuWindowStyle();

        DrawFavorites();
        DirectoryListView.Draw(DirectoryContext);

        // Empty space below the tree acts on the current folder, matching the tile pane's background menu.
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        {
            ImGui::OpenPopup("DirectoryPaneContextMenu");
            ImGui::SetNextWindowSizeConstraints(ImVec2(240.0f, 0.0f), ImVec2(360.0f, FLT_MAX));
        }

        if (ImGui::BeginPopup("DirectoryPaneContextMenu"))
        {
            ImGuiX::PushMenuItemStyle();
            DrawContentDirectoryContextMenu();
            ImGuiX::PopMenuItemStyle();

            ImGui::EndPopup();
        }

        ImGuiX::PopMenuWindowStyle();

        // After Draw, so the nodes exist, and the scroll request lands on the next Draw.
        RevealPendingDirectory();

        ImGui::EndChild();
        
        ImGui::PopStyleColor();
    }

    void FContentBrowserEditorTool::DrawFavoriteMenuItem(FStringView VirtualPath)
    {
        const bool bFavorite = EditorFavorites::HasPath(VirtualPath);
        if (ImGui::MenuItem(bFavorite ? LE_ICON_STAR_OFF " Remove from Favorites" : LE_ICON_STAR " Add to Favorites"))
        {
            EditorFavorites::TogglePath(VirtualPath);
            bFavoritesStale = true;
        }
    }

    void FContentBrowserEditorTool::DrawFavorites()
    {
        if (bFavoritesStale)
        {
            bFavoritesStale = false;
            Favorites.Reset();
            for (const FString& Path : EditorFavorites::GetPaths())
            {
                if (VFS::Exists(Path))
                {
                    const bool bFolder = VFS::IsDirectory(Path);
                    const bool bAsset = VFS::Extension(Path) == ".lasset";
                    const char* Icon = bFolder ? LE_ICON_FOLDER : bAsset ? LE_ICON_FILE_DOCUMENT : LE_ICON_FILE;
                    const FStringView Name = bFolder || !bAsset ? VFS::FileName(Path) : VFS::AssetName(Path);
                    Favorites.Add({ Path, FString(Lumina::Format("{} {}", Icon, Name)), bFolder });
                }
            }
        }
        if (Favorites.IsEmpty() || !ImGui::CollapsingHeader(LE_ICON_STAR " Favorites", ImGuiTreeNodeFlags_DefaultOpen))
        {
            return;
        }

        for (const FFavorite& Favorite : Favorites)
        {
            const FStringView Path = Favorite.Path;
            ImGui::PushID(*Favorite.Path);
            if (ImGui::Selectable(*Favorite.Label, SelectedPath.View() == Path, ImGuiSelectableFlags_AllowDoubleClick))
            {
                if (Favorite.bFolder)
                {
                    NavigateTo(Path);
                }
                else if (!ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                {
                    BrowseToAsset(Path);
                }
                else if (const FAssetDataPtr Asset = FAssetRegistry::Get().GetAssetByPath(Path))
                {
                    ToolContext->OpenAssetEditor(Asset->AssetGUID);
                }
                else
                {
                    ToolContext->OpenFileEditor(Path);
                }
            }
            if (ImGui::BeginPopupContextItem())
            {
                ImGuiX::PushMenuItemStyle();
                DrawFavoriteMenuItem(Path);
                ImGuiX::PopMenuItemStyle();
                ImGui::EndPopup();
            }
            if (!Favorite.bFolder && ImGui::BeginDragDropSource())
            {
                if (const FAssetDataPtr Asset = FAssetRegistry::Get().GetAssetByPath(Path))
                {
                    DragDrop::SetAssetPayload(*Asset);
                }
                else
                {
                    DragDrop::SetFilePayload(Path);
                }
                ImGui::TextUnformatted(*Favorite.Label);
                ImGui::EndDragDropSource();
            }
            ImGuiX::TextTooltip("{}", Favorite.Path);
            ImGui::PopID();
        }
        ImGui::Separator();
    }

    void FContentBrowserEditorTool::RevealPendingDirectory()
    {
        if (PendingDirectoryReveal.IsEmpty() || DirectoryListView.IsDirty())
        {
            return;
        }

        // Copied out, since resetting the member writes a terminator where a view into it would start.
        const FFixedString Revealed = PendingDirectoryReveal;
        PendingDirectoryReveal.Reset();
        const FStringView Target(*Revealed, Revealed.Len());

        // True when NodePath is Target itself or one of its ancestors.
        auto LeadsToTarget = [Target](FStringView NodePath)
        {
            if (NodePath == ContentBrowserEditorToolInternal::kPluginsFolder && ContentBrowserEditorToolInternal::IsUnderPluginRoot(Target))
            {
                return true;
            }
            if (NodePath.IsEmpty() || !Target.StartsWith(NodePath))
            {
                return false;
            }

            return Target.Len() == NodePath.Len() || Target[NodePath.Len()] == '/';
        };

        // Node paths are full virtual paths, so a prefix walk finds the branch without segment math.
        auto FindChildLeadingToTarget = [&](FTreeNodeID Parent)
        {
            const int32 NumChildren = DirectoryListView.NumChildNodes(Parent);
            for (int32 Index = 0; Index < NumChildren; ++Index)
            {
                const FTreeNodeID Child = DirectoryListView.GetChildNode(Parent, Index);
                const ContentBrowserEditorToolInternal::FContentBrowserListViewItemData& Data = DirectoryListView.Get<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(Child);
                if (LeadsToTarget(FStringView(*Data.Path, Data.Path.Len())))
                {
                    return Child;
                }
            }

            return InvalidTreeNode;
        };

        FTreeNodeID Current = FindChildLeadingToTarget(InvalidTreeNode);
        if (!Current.IsValid())
        {
            return;
        }

        while (true)
        {
            // Copied, since ExpandNode creates nodes and can reallocate the node pool.
            const FFixedString CurrentPath = DirectoryListView.Get<ContentBrowserEditorToolInternal::FContentBrowserListViewItemData>(Current).Path;
            if (FStringView(*CurrentPath, CurrentPath.Len()) == Target)
            {
                break;
            }

            DirectoryListView.ExpandNode(Current, DirectoryContext);

            const FTreeNodeID Next = FindChildLeadingToTarget(Current);
            if (!Next.IsValid())
            {
                break;
            }

            Current = Next;
        }

        DirectoryListView.SetSelectionSilent(Current);
        DirectoryListView.RequestScrollToNode(Current);
    }

    void FContentBrowserEditorTool::DrawContentBrowser(bool bIsFocused, ImVec2 Size)
    {
        constexpr float Padding = 1.0f;

        ImVec2 AdjustedSize = ImVec2(Size.x - 2 * Padding, 0.0f);

        ImGui::SetCursorPos(ImGui::GetCursorPos() + ImVec2(Padding, Padding));

        ImGui::BeginChild("Content", AdjustedSize, true, ImGuiWindowFlags_None);

        // Hover rather than focus, so the thumb buttons work without clicking into the browser first.
        if (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows))
        {
            if (ImGui::IsMouseClicked(3))
            {
                NavigateBack();
            }
            else if (ImGui::IsMouseClicked(4))
            {
                NavigateForward();
            }
        }

        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right))
        {
            ImGui::OpenPopup("ContentContextMenu");
            ImGui::SetNextWindowSizeConstraints(ImVec2(240.0f, 0.0f), ImVec2(360.0f, FLT_MAX));
        }

        ImGuiX::PushMenuWindowStyle();

        if (ImGui::BeginPopup("ContentContextMenu"))
        {
            ImGuiX::PushMenuItemStyle();
            DrawContentDirectoryContextMenu();
            ImGuiX::PopMenuItemStyle();

            ImGui::EndPopup();
        }

        ImGuiX::PopMenuWindowStyle();
        
        if (ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
        {
            ContentBrowserTileView.ClearSelections();
        }
        
        // While either the rename or search box owns the keyboard, Delete is editing text.
        if (!ImGui::GetIO().WantTextInput
            && ImGui::IsWindowHovered() && !ImGui::IsAnyItemHovered()
            && ImGui::IsKeyPressed(ImGuiKey_Delete)
            && !ContentBrowserTileView.GetSelections().IsEmpty())
        {
            DeleteSelectedItems(ContentBrowserTileView.GetSelections());
        }
        
        ImGui::BeginHorizontal("Breadcrumbs");

        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(4, 2));
        ImGui::BeginDisabled(!CanNavigateBack());
        if (ImGui::Button(LE_ICON_ARROW_LEFT "##NavBack"))
        {
            NavigateBack();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Back");

        ImGui::BeginDisabled(!CanNavigateForward());
        if (ImGui::Button(LE_ICON_ARROW_RIGHT "##NavForward"))
        {
            NavigateForward();
        }
        ImGui::EndDisabled();
        ImGuiX::TextTooltip("Forward");
        ImGui::PopStyleVar();

        ImGui::Spring(0.0f, 10.0f);

        const FStringView FullPath(*SelectedPath, SelectedPath.Len());
        int CrumbIndex = 0;
        auto DrawCrumb = [&](FStringView Segment, FStringView CrumbPath, bool bCurrentFolder)
        {
            if (CrumbIndex > 0)
            {
                ImGuiX::TextColoredUnformatted(EditorColors::TextMuted(), LE_ICON_CHEVRON_RIGHT);
            }

            ImGui::PushID(CrumbIndex);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(3, 2));
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(2, 0));
            ImGui::PushStyleColor(ImGuiCol_Text, bCurrentFolder ? EditorColors::TextPrimary() : EditorColors::TextDim());
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.10f));
            ImGui::PushStyleColor(ImGuiCol_ButtonActive, EditorColors::WithAlpha(EditorColors::TextPrimary(), 0.16f));

            const FFixedString Display(Segment.GetData(), Segment.Len());
            if (ImGui::Button(*Display))
            {
                NavigateTo(CrumbPath);
            }

            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);
            ImGui::PopID();

            ++CrumbIndex;
        };

        // A plugin's root is listed inside the Plugins folder, so its trail starts there too.
        if (ContentBrowserEditorToolInternal::IsUnderPluginRoot(FullPath))
        {
            DrawCrumb("Plugins", ContentBrowserEditorToolInternal::kPluginsFolder, false);
        }

        int32 Cursor = 0;
        while (Cursor < FullPath.Len())
        {
            while (Cursor < FullPath.Len() && FullPath[Cursor] == '/') { ++Cursor; }
            if (Cursor >= FullPath.Len()) { break; }

            const int32 SegStart = Cursor;
            while (Cursor < FullPath.Len() && FullPath[Cursor] != '/') { ++Cursor; }
            DrawCrumb(FullPath.Mid(SegStart, Cursor - SegStart), FullPath.Mid(0, Cursor), FullPath.FindFirstNotOf("/", Cursor) == Constants::kIndexNone);
        }

        ImGui::EndHorizontal();

        ImGui::Separator();

        // The tile view opens item popups inside Draw(), so the styles have to be pushed around it.
        ImGuiX::PushMenuWindowStyle();
        ContentBrowserTileView.Draw(ContentBrowserTileViewContext);
        ImGuiX::PopMenuWindowStyle();

        ImVec2 ChildMin = ImGui::GetWindowPos();
        ImVec2 ChildMax = ImVec2(ChildMin.x + ImGui::GetWindowWidth(), ChildMin.y + ImGui::GetWindowHeight());
        
        ImRect Rect(ChildMin, ChildMax);

        ActionRegistry.ProcessAllOf<ContentBrowserEditorToolInternal::FPendingOSDrop>([&](const ContentBrowserEditorToolInternal::FPendingOSDrop& Drop)
        {
            if (Rect.Contains(Drop.MousePos))
            {
                TryImport(Drop.Path);
            }
		});
        
        ImGui::EndChild();
    
    }

    FAssetDataPtr FContentBrowserEditorTool::GetSelectedAsset() const
    {
        const TVector<FTileViewItem*>& Selections = ContentBrowserTileView.GetSelections();
        if (Selections.Num() != 1)
        {
            return nullptr;   // ambiguous (or nothing) to hand to a single-object property
        }

        const FTileItem* Item = static_cast<const FTileItem*>(Selections[0]);
        if (Item == nullptr || !Item->IsAsset())
        {
            return nullptr;
        }

        const FFixedString Path(Item->GetVirtualPath().GetData(), Item->GetVirtualPath().Len());
        return FAssetRegistry::Get().GetAssetByPath(Path);
    }

    FFixedString FContentBrowserEditorTool::GetSelectedFilePath() const
    {
        const TVector<FTileViewItem*>& Selections = ContentBrowserTileView.GetSelections();
        if (Selections.Num() != 1)
        {
            return FFixedString();
        }

        const FTileItem* Item = static_cast<const FTileItem*>(Selections[0]);
        if (Item == nullptr || Item->IsDirectory())
        {
            return FFixedString();
        }

        return FFixedString(Item->GetVirtualPath().GetData(), Item->GetVirtualPath().Len());
    }

    void FContentBrowserEditorTool::ExportAssets(const TVector<FGuid>& Assets)
    {
        FFixedString Directory;
        if (Assets.IsEmpty() || !Platform::OpenFileDialogue(Directory, "Export To Folder", nullptr, LastExportDirectory.IsEmpty() ? nullptr : *LastExportDirectory))
        {
            return;
        }
        LastExportDirectory = FString(*Directory);

        int32 Exported = 0;
        for (const FGuid& AssetGUID : Assets)
        {
            CObject* Asset = LoadObject<CObject>(AssetGUID);
            FString Written;
            FString Error;
            if (AssetExport::Export(Asset, FStringView(*Directory, Directory.Len()), Written, Error))
            {
                ++Exported;
                continue;
            }
            ImGuiX::Notifications::NotifyWarning("'{0}' {1}", Asset != nullptr ? *Asset->GetName() : "An asset", Error);
        }

        if (Exported > 0)
        {
            ImGuiX::Notifications::NotifySuccess("Exported {0} of {1} asset(s) to {2}", Exported, Assets.Num(), *Directory);
        }
    }

    void FContentBrowserEditorTool::DrawReimportAssetMenuItem(const FTileItem* ContentItem, bool bIsProtected)
    {
        const FFixedString AssetPath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
        const FAssetDataPtr  Data = FAssetRegistry::Get().GetAssetByPath(AssetPath);
        if (Data == nullptr)
        {
            return;
        }

        // Decided from the registry's class name, so drawing the menu never loads the asset.
        CClass* AssetClass = FindObject<CClass>(Data->AssetClass);
        CImporter* ImporterCDO = CImporter::FindReimporter(AssetClass);
        if (ImporterCDO == nullptr)
        {
            return;
        }

        const FGuid AssetGUID = Data->AssetGUID;

        if (ImGui::MenuItem(LE_ICON_REFRESH " Reimport", nullptr, false, !bIsProtected))
        {
            StartReimport(AssetGUID, FFixedString(), false);
        }
        ImGuiX::TextTooltip("{}", "Rebuild this asset from its source file with the settings it was last imported with.");

        if (ImGui::MenuItem(LE_ICON_FILE_REPLACE " Reimport From File...", nullptr, false, !bIsProtected))
        {
            // The modal manager allows a single owner, and a reimport under a batch would lose its dialogue.
            if (bImportWindowOpen)
            {
                ImGuiX::Notifications::NotifyWarning("An import is already in progress; finish it first.");
                return;
            }

            CObject* Asset = LoadObject<CObject>(AssetGUID);
            if (Asset == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Could not load '{0}' to reimport it.", AssetPath);
                return;
            }

            // The filter comes from the importer, so only files this asset type can be built from are offered.
            TVector<FStringView> Extensions;
            ImporterCDO->GetSupportedExtensions(Extensions);

            FFixedString Patterns;
            for (const FStringView& Ext : Extensions)
            {
                if (!Patterns.IsEmpty())
                {
                    Patterns.Append(";");
                }
                Patterns.Append("*").Append(Ext.GetData(), Ext.Len());
            }

            FFixedString Filter;
            Filter.Append("Supported Files (").Append(Patterns).Append(")");
            Filter.AppendChar('\0');
            Filter.Append(Patterns);
            Filter.AppendChar('\0');
            Filter.AppendChar('\0');

            const FString Previous = ImporterCDO->GetReimportSourcePath(Asset);

            FFixedString Picked;
            if (!Platform::OpenFileDialogue(Picked, "Reimport From File", *Filter,
                                            Previous.IsEmpty() ? nullptr : *Previous))
            {
                return;
            }

            // The dialog can hand back anything, and the importers assume a format they parse.
            if (!ImporterCDO->SupportsExtension(VFS::Extension(Picked)))
            {
                ImGuiX::Notifications::NotifyError("'{0}' is not a supported source file for this asset type.",
                                                   VFS::FileName(Picked).GetData());
                return;
            }

            StartReimport(AssetGUID, Picked, true);
        }
        ImGuiX::TextTooltip("{}", "Replace this asset's contents from a source file. The asset keeps its "
                                  "name, path and GUID, so everything referencing it stays pointed at it.");
    }

    void FContentBrowserEditorTool::StartReimport(const FGuid& AssetGUID, const FFixedString& SourceFile, bool bAskSettings)
    {
        // One settings dialog at a time, and an open import owns the flag its queue waits on.
        if (bImportWindowOpen)
        {
            ImGuiX::Notifications::NotifyWarning("Finish the open import before reimporting.");
            return;
        }

        CAsset* Asset = Cast<CAsset>(LoadObject<CObject>(AssetGUID));
        if (Asset == nullptr)
        {
            ProcessNextReimport();
            return;
        }

        FImportRequest Request;
        FString Error;
        CImporter* Importer = ImportPipeline::CreateReimporter(Asset, FStringView(*SourceFile, SourceFile.Len()), Request, Error);
        if (Importer == nullptr)
        {
            ImGuiX::Notifications::NotifyError("Cannot reimport '{0}': {1}", Asset->GetName(), Error);
            ProcessNextReimport();
            return;
        }

        bImportWindowOpen = true;

        Jobs::Spawn(Jobs::EJobPriority::Normal, [](FContentBrowserEditorTool* Self, FGuid InAssetGUID, CImporter* InImporter, FImportRequest InRequest, bool bInAskSettings) -> Jobs::TTask<void>
        {
            const FStringView SourceName = VFS::FileName(InRequest.SourcePath, true);
            const FFixedString Title = FormatAs<FFixedString>("Reading {}", FStringView(SourceName.GetData(), SourceName.Len()));
            FScopedSlowTask SlowTask(1.0f, Title, "Parsing source file...");

            FString Error;
            const bool bParsed = InImporter->ParseSource(InRequest, Error, &SlowTask);

            MainThread::Enqueue([Self, InAssetGUID, InImporter, InRequest, bParsed, bInAskSettings, Error]() mutable
            {
                if (!bParsed)
                {
                    ImGuiX::Notifications::NotifyError("Failed to read \"{0}\": {1}", InRequest.SourcePath, Error);
                    CImporter::DestroyImporter(InImporter);
                    Self->bImportWindowOpen = false;
                    Self->ProcessNextReimport();
                    return;
                }

                // Importers with no options go straight through, matching a fresh import of the same file.
                if (!bInAskSettings || !InImporter->HasSettingsDialogue())
                {
                    Self->FinishReimport(InAssetGUID, InImporter, InRequest);
                    Self->bImportWindowOpen = false;
                    return;
                }

                InImporter->PrepareSettingsPreview();
                Self->OpenImportSettingsTable(InImporter);

                constexpr bool bQueued = false;
                auto SharedState = MakeShared<FImportDialogState>(Self, InImporter, InRequest, bQueued);

                Self->ToolContext->PushModal("Reimport", {940, 900},
                    [Self, InAssetGUID, InImporter, InRequest, SharedState]() mutable
                    {
                        // A reimport is always one file, so the window shows no apply-to-all and ignores the flag.
                        bool bApplyToAll = false;

                        if (Self->DrawImportWindow(InImporter, InRequest, 0, SharedState->bShouldClose, bApplyToAll))
                        {
                            SharedState->bStarted = true;
                            Self->FinishReimport(InAssetGUID, InImporter, InRequest);
                        }

                        return SharedState->bShouldClose;
                    });
            });
            co_return;
        }, this, AssetGUID, Importer, Request, bAskSettings);
    }

    void FContentBrowserEditorTool::ReimportOutOfDate(const FFixedString& Folder)
    {
        uint32 Queued = 0;
        for (CAsset* Asset : ImportPipeline::FindImportedAssets(FStringView(*Folder, Folder.Len())))
        {
            FString Detail;
            if (ImportPipeline::IsOutOfDate(ImportPipeline::GetImportStatus(Asset, Detail)))
            {
                LOG_INFO("[Import] '{}' is out of date: {}", Asset->GetName(), Detail);
                PendingReimports.Enqueue(Asset->GetGUID());
                ++Queued;
            }
        }

        if (Queued == 0)
        {
            ImGuiX::Notifications::NotifySuccess("Everything under \"{0}\" is up to date.", Folder);
            return;
        }
        ImGuiX::Notifications::NotifyInfo("Reimporting {0} out-of-date asset(s).", Queued);
        if (!bReimportRunning)
        {
            ProcessNextReimport();
        }
    }

    void FContentBrowserEditorTool::ProcessNextReimport()
    {
        FGuid Next;
        bReimportRunning = PendingReimports.Dequeue(Next);
        if (bReimportRunning)
        {
            StartReimport(Next, FFixedString(), false);
        }
    }

    void FContentBrowserEditorTool::FinishReimport(const FGuid& AssetGUID, CImporter* Importer, const FImportRequest& Request)
    {
        // The RHI takes multi-threaded submission, and a geometry finalize would otherwise freeze the editor.
        Jobs::Spawn(Jobs::EJobPriority::Normal, [](FContentBrowserEditorTool* Self, FGuid InAssetGUID, CImporter* InImporter, FImportRequest InRequest) -> Jobs::TTask<void>
        {
            const FFixedString InSourceFile = InRequest.SourcePath;
            const FStringView SourceName = VFS::FileName(InSourceFile, true);
            const FFixedString Title = FormatAs<FFixedString>("Reimporting {}", FStringView(SourceName.GetData(), SourceName.Len()));
            FScopedSlowTask SlowTask(1.0f, Title, "Processing...");

            CObject* Asset = LoadObject<CObject>(InAssetGUID);
            if (Asset == nullptr)
            {
                MainThread::Enqueue([Self, InImporter, InSourceFile]()
                {
                    CImporter::DestroyImporter(InImporter);
                    ImGuiX::Notifications::NotifyError("The asset was gone before \"{0}\" could be applied.", InSourceFile);
                    Self->ProcessNextReimport();
                });
                co_return;
            }

            if (!InImporter->Reimport(Asset, InRequest, &SlowTask))
            {
                MainThread::Enqueue([Self, InImporter, InSourceFile]()
                {
                    Self->ProcessNextReimport();
                    CImporter::DestroyImporter(InImporter);
                    // ReimportAsset leaves the asset untouched when it fails, so there is nothing to undo.
                    ImGuiX::Notifications::NotifyError("Reimport failed; \"{0}\" was left unchanged.", InSourceFile);
                });
                co_return;
            }

            // It RENDERS into the package's thumbnail slot, so it must precede the save that embeds it.
            MainThread::Enqueue([Self, InAssetGUID, InImporter, InSourceFile]()
            {
                CImporter::DestroyImporter(InImporter);

                CObject* ReimportedAsset = LoadObject<CObject>(InAssetGUID);
                if (ReimportedAsset == nullptr)
                {
                    ImGuiX::Notifications::NotifyError("The asset was gone before \"{0}\" could be applied.", InSourceFile);
                    Self->ProcessNextReimport();
                    return;
                }

                CPackage* Package = ReimportedAsset->GetPackage();
                if (Package != nullptr)
                {
                    // A type with no renderer keeps its old image, and the cache drop still forces a re-read.
                    FThumbnailManager::Get().GenerateThumbnail(ReimportedAsset, Package);
                    FThumbnailManager::Get().InvalidateThumbnail(Package->GetName());
                }

                // Off the main thread for the write, since a mesh package is megabytes of meshlet data.
                Jobs::Spawn(Jobs::EJobPriority::Normal, [](FContentBrowserEditorTool* Tool, FGuid SavedGUID, FFixedString SavedFile) -> Jobs::TTask<void>
                {
                    bool bSaved = false;
                    if (CObject* LoadedAsset = LoadObject<CObject>(SavedGUID))
                    {
                        if (CPackage* AssetPackage = LoadedAsset->GetPackage())
                        {
                            bSaved = CPackage::SavePackage(AssetPackage, AssetPackage->GetPackagePath());
                        }
                    }

                    MainThread::Enqueue([Tool, SavedGUID, SavedFile, bSaved]()
                    {
                        if (CObject* SavedAsset = LoadObject<CObject>(SavedGUID))
                        {
                            // The asset already existed, so the registry entry keeps its GUID and path.
                            FAssetRegistry::Get().AssetSaved(SavedAsset);
                            FCoreEditorDelegates::OnAssetSaved.Broadcast(SavedAsset);

                            // Nothing about the reference changed, so no open tool would otherwise notice the swap.
                            AssetEvents::BroadcastAssetDataChanged(SavedAsset);
                        }

                        Tool->RefreshContentBrowser();
                        Tool->ProcessNextReimport();

                        if (bSaved)
                        {
                            ImGuiX::Notifications::NotifySuccess("Reimported from \"{0}\"", SavedFile);
                        }
                        else
                        {
                            ImGuiX::Notifications::NotifyWarning("Reimported from \"{0}\", but saving the package failed.", SavedFile);
                        }
                    });
                    co_return;
                }, Self, InAssetGUID, InSourceFile);
            });
            co_return;
        }, this, AssetGUID, Importer, Request);
    }

    void FContentBrowserEditorTool::DrawDuplicateAssetMenuItem(const FTileItem* ContentItem, bool bIsProtected)
    {
        const FFixedString SourcePath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
        const FAssetDataPtr  Data = FAssetRegistry::Get().GetAssetByPath(SourcePath);
        if (Data == nullptr)
        {
            return;
        }

        if (ImGui::MenuItem(LE_ICON_CONTENT_DUPLICATE " Duplicate", nullptr, false, !bIsProtected))
        {
            FFixedString NewPath;
            if (DuplicateAsset(FStringView(*SourcePath, SourcePath.Len()), NewPath) == nullptr)
            {
                ImGuiX::Notifications::NotifyError("Failed to duplicate '{0}'.", SourcePath);
                return;
            }

            ImGuiX::Notifications::NotifySuccess("Duplicated to '{0}'.", NewPath);

            // A duplicate lands as Name_Copy, which is even less likely to be wanted than a factory default.
            QueueRenameAfterCreate(FStringView(*NewPath, NewPath.Len()));
        }
    }

    void FContentBrowserEditorTool::DrawCreateVariantMenuItem(const FTileItem* ContentItem)
    {
        const FFixedString SourcePath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
        const FAssetDataPtr  Data = FAssetRegistry::Get().GetAssetByPath(SourcePath);
        if (Data == nullptr)
        {
            return;
        }

        CClass* AssetClass = FindObject<CClass>(Data->AssetClass);
        if (AssetClass == nullptr || !AssetClass->IsChildOf(CPrefab::StaticClass()))
        {
            return;
        }

        if (!ImGui::MenuItem(LE_ICON_SOURCE_BRANCH " Create Variant"))
        {
            return;
        }

        CPrefab* Parent = LoadObject<CPrefab>(Data->AssetGUID);
        if (Parent == nullptr)
        {
            ImGuiX::Notifications::NotifyError("Could not load '{0}'.", SourcePath);
            return;
        }

        const FFixedString NewPath = MakeSiblingAssetPath(
            FStringView(*SourcePath, SourcePath.Len()), "_Variant");

        // A variant owns no data, only a parent link, which is what keeps it following that parent.
        const TStrongObjectPtr<CPrefab> Variant(CFactory::CreateNewOf<CPrefab>(FStringView(*NewPath, NewPath.Len())));
        if (!Variant)
        {
            ImGuiX::Notifications::NotifyError("Could not create '{0}'.", NewPath);
            return;
        }

        Variant->ParentPrefab = Parent;
        Variant->Resolve();

        if (!CPackage::SavePackage(Variant->GetPackage(), FStringView(*NewPath, NewPath.Len())))
        {
            ImGuiX::Notifications::NotifyError("Failed to save variant '{0}'.", NewPath);
            CFactory::DiscardNew(Variant.Get());
            return;
        }

        FAssetRegistry::Get().AssetCreated(Variant.Get());
        ImGuiX::Notifications::NotifySuccess("Created variant '{0}'.", NewPath);

        QueueRenameAfterCreate(FStringView(*NewPath, NewPath.Len()));
    }

    void FContentBrowserEditorTool::DrawAssetContextMenu(FTileItem* ContentItem)
    {
        const bool bIsAsset      = ContentItem->IsAsset();
        const bool bIsDirectory  = ContentItem->IsDirectory();
        const bool bIsCSharp     = ContentItem->GetIconKind() == ContentBrowserEditorToolInternal::EIconKind::CSharpScript;
        const bool bIsProtected  = ContentItem->IsProtected();
        // UI markup (.rml document + .rcss stylesheet) has an in-engine editor; everything else opens externally.
        const bool bHasInEngineEditor = ContentItem->GetIconKind() == ContentBrowserEditorToolInternal::EIconKind::Markup
                                     || ContentItem->GetIconKind() == ContentBrowserEditorToolInternal::EIconKind::Stylesheet;
        const FString  Extension = ContentItem->GetExtension();

        const char* HeaderIcon;
        ImVec4      HeaderTint;
        if (bIsDirectory)
        {
            HeaderIcon = LE_ICON_FOLDER_OPEN;
            HeaderTint = EditorColors::AccentAlt();
        }
        else if (bIsAsset)
        {
            HeaderIcon = LE_ICON_FILE_DOCUMENT;
            HeaderTint = ContentBrowserEditorToolInternal::kMenuAccent;
        }
        else if (bIsCSharp)
        {
            HeaderIcon = LE_ICON_LANGUAGE_CSHARP;
            HeaderTint = ContentBrowserEditorToolInternal::kMenuAccentScript;
        }
        else
        {
            HeaderIcon = LE_ICON_FILE;
            HeaderTint = ImVec4(0.78f, 0.78f, 0.82f, 1.0f);
        }

        FFixedString TitleBuf(ContentItem->GetName().GetData(), ContentItem->GetName().Len());
        FFixedString SubtitleBuf(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());

        ImGuiX::PushMenuItemStyle();

        ContentBrowserEditorToolInternal::DrawMenuHeader(HeaderIcon, *TitleBuf, *SubtitleBuf, HeaderTint);

        ContentBrowserEditorToolInternal::DrawMenuSection("OPEN");

        if (bIsDirectory)
        {
            if (ImGui::MenuItem(LE_ICON_FOLDER_OPEN " Open Folder", "Dbl-Click"))
            {
                SelectedPath = FFixedString(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
                RefreshContentBrowser();
            }
        }
        else if (bIsAsset)
        {
            if (ImGui::MenuItem(LE_ICON_FOLDER_OPEN " Open Asset", "Dbl-Click"))
            {
                FFixedString Path(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
                if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
                {
                    ToolContext->OpenAssetEditor(Data->AssetGUID);
                }
            }
        }
        else
        {
            if (ImGui::MenuItem(LE_ICON_FOLDER_OPEN " Open", "Dbl-Click"))
            {
                if (bHasInEngineEditor)
                {
                    ToolContext->OpenFileEditor(ContentItem->GetVirtualPath());
                }
                else
                {
                    // A .cs or other loose file opens in the OS-associated app.
                    Platform::LaunchURL(UTF8_TO_TCHAR(ContentItem->GetPathSource().GetData()));
                }
            }
            if (ImGui::MenuItem(LE_ICON_OPEN_IN_NEW " Open Externally"))
            {
                Platform::LaunchURL(UTF8_TO_TCHAR(ContentItem->GetPathSource().GetData()));
            }
        }

        if (ImGui::MenuItem(LE_ICON_MICROSOFT_WINDOWS " Show in Explorer"))
        {
            FString Parent = Paths::Parent(ContentItem->GetPathSource());
            Platform::LaunchURL(UTF8_TO_TCHAR(*Parent));
        }

        // Plugins contribute here without touching the content browser, through FAssetActionRegistry.
        if (bIsAsset)
        {
            const FFixedString AssetPath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
            if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(AssetPath))
            {
                if (CClass* AssetClass = FindObject<CClass>(Data->AssetClass))
                {
                    TVector<const FAssetAction*> AvailableActions;
                    FAssetActionRegistry::Get().GatherActions(AssetClass, AvailableActions);

                    if (!AvailableActions.IsEmpty())
                    {
                        ContentBrowserEditorToolInternal::DrawMenuSection("ACTIONS");

                        const FAssetActionContext ActionContext{ ToolContext, Data };
                        for (const FAssetAction* Action : AvailableActions)
                        {
                            const bool bEnabled = Action->CanExecute == nullptr || Action->CanExecute(ActionContext);
                            if (ImGui::MenuItem(*Action->Label, nullptr, false, bEnabled))
                            {
                                Action->Execute(ActionContext);
                            }
                        }
                    }
                }
            }
        }

        ContentBrowserEditorToolInternal::DrawMenuSection("EDIT");

        bool bReplaceReferencesClicked = false;
        if (bIsAsset)
        {
            DrawDuplicateAssetMenuItem(ContentItem, bIsProtected);
            DrawCreateVariantMenuItem(ContentItem);
            DrawReimportAssetMenuItem(ContentItem, bIsProtected);

            const FFixedString ExportPath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
            const FAssetDataPtr ExportData = FAssetRegistry::Get().GetAssetByPath(ExportPath);
            if (ExportData != nullptr && AssetExport::CanExport(FindObject<CClass>(ExportData->AssetClass)))
            {
                if (ImGui::MenuItem(LE_ICON_EXPORT " Export..."))
                {
                    ExportAssets({ ExportData->AssetGUID });
                }
                ImGuiX::TextTooltip("Write the file this asset was imported from to a folder on disk.");
            }

            bReplaceReferencesClicked = ImGui::MenuItem(LE_ICON_LINK_VARIANT " Replace References...");
            ImGuiX::TextTooltip("Point everything that references this asset at a different one, or null them.");
        }

        if (ImGui::MenuItem(LE_ICON_RENAME " Rename", "F2", false, !bIsProtected))
        {
            ContentBrowserTileView.BeginInlineRename(ContentItem);
        }

        DrawFavoriteMenuItem(ContentItem->GetVirtualPath());

        if (ContentItem->GetFileInfo().IsReadOnly())
        {
            if (ImGui::MenuItem(LE_ICON_LOCK_OPEN_VARIANT " Make Writable"))
            {
                ToolContext->ConfirmWritable({ FString(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len()) },
                    [this] { RefreshContentBrowser(); }, false);
            }
            ImGuiX::TextTooltip("{}", "Clear the read-only flag so it can be saved, renamed, moved or deleted.");
        }

        ContentBrowserEditorToolInternal::DrawMenuSection("CLIPBOARD");

        if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Path"))
        {
            ImGui::SetClipboardText(ContentItem->GetVirtualPath().GetData());
            ImGuiX::Notifications::NotifyInfo("Path copied to clipboard");
        }
        if (ImGui::MenuItem(LE_ICON_TAG " Copy Name"))
        {
            FFixedString Name(ContentItem->GetName().GetData(), ContentItem->GetName().Len());
            ImGui::SetClipboardText(*Name);
            ImGuiX::Notifications::NotifyInfo("Name copied to clipboard");
        }
        if (bIsAsset)
        {
            if (ImGui::MenuItem(LE_ICON_LINK " Copy Reference"))
            {
                FFixedString Path(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
                if (const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(Path))
                {
                    FFixedString Reference;
                    Reference.Append("Asset(").Append(*Data->AssetClass).Append("'").Append(*Path).Append("')");
                    ImGui::SetClipboardText(*Reference);
                    ImGuiX::Notifications::NotifyInfo("Reference copied to clipboard");
                }
            }
        }

        ImGui::Spacing();
        ImGui::Separator();

        ImGui::PushStyleColor(ImGuiCol_Text,          EditorColors::Danger());
        const bool bWorldActive = IsAnyWorldPlayingOrSimulating();
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ContentBrowserEditorToolInternal::kMenuDangerHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(0.85f, 0.22f, 0.24f, 0.85f));
        const bool bDeleteClicked = ImGui::MenuItem(LE_ICON_TRASH_CAN " Delete", "Del", false, !bIsProtected && !bWorldActive);
        ImGui::PopStyleColor(3);

        if (bIsProtected)
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            const float OldX = ImGui::GetCursorPosX();
            ImGui::SetCursorPosX(OldX + 4.0f);
            ImGui::TextUnformatted(LE_ICON_LOCK " Protected, cannot be deleted");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
        }
        else if (bWorldActive)
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            const float OldX = ImGui::GetCursorPosX();
            ImGui::SetCursorPosX(OldX + 4.0f);
            ImGui::TextUnformatted(LE_ICON_LOCK " Stop play to delete");
            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
        }

        if (bDeleteClicked)
        {
            OpenDeletionWarningPopup(ContentItem);
        }
        else if (bReplaceReferencesClicked)
        {
            OpenReplaceReferencesModal(ContentItem);
        }

        ImGuiX::PopMenuItemStyle();
    }

    void FContentBrowserEditorTool::DrawMultiSelectionContextMenu(const TVector<FTileViewItem*>& Items)
    {
        int32 FolderCount    = 0;
        int32 AssetCount     = 0;
        int32 FileCount      = 0;
        int32 ProtectedCount = 0;

        for (FTileViewItem* Item : Items)
        {
            const auto* ContentItem = static_cast<const FTileItem*>(Item);

            if (ContentItem->IsProtected()) { ++ProtectedCount; }

            if (ContentItem->IsDirectory()) { ++FolderCount; }
            else if (ContentItem->IsAsset()) { ++AssetCount; }
            else { ++FileCount; }
        }

        FFixedString Title;
        Title.Append(*Format("{}", Items.Num())).Append(" items selected");

        FFixedString Subtitle;
        auto AppendPart = [&Subtitle](int32 Count, const char* Label)
        {
            if (Count == 0)
            {
                return;
            }
            if (!Subtitle.IsEmpty())
            {
                Subtitle.Append(", ");
            }
            Subtitle.Append(*Format("{}", Count)).Append(" ").Append(Label);
        };
        AppendPart(FolderCount, "folder(s)");
        AppendPart(AssetCount,  "asset(s)");
        AppendPart(FileCount,   "file(s)");

        ImGuiX::PushMenuItemStyle();

        ContentBrowserEditorToolInternal::DrawMenuHeader(LE_ICON_SELECT_MULTIPLE, *Title, *Subtitle, ContentBrowserEditorToolInternal::kMenuAccent);

        ContentBrowserEditorToolInternal::DrawMenuSection("CLIPBOARD");

        if (ImGui::MenuItem(LE_ICON_CONTENT_COPY " Copy Paths"))
        {
            FFixedString Clipboard;
            for (FTileViewItem* Item : Items)
            {
                const auto* ContentItem = static_cast<const FTileItem*>(Item);
                if (!Clipboard.IsEmpty())
                {
                    Clipboard.Append("\n");
                }
                Clipboard.Append(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
            }

            ImGui::SetClipboardText(*Clipboard);
            ImGuiX::Notifications::NotifyInfo("{0} paths copied to clipboard", Items.Num());
        }

        // Decided from the registry's class names, so drawing the menu never loads an asset.
        TVector<FGuid> Assets;
        TVector<FGuid> Exportable;
        for (FTileViewItem* Item : Items)
        {
            const auto* ContentItem = static_cast<const FTileItem*>(Item);
            const FFixedString ItemPath(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
            if (!ContentItem->IsAsset())
            {
                continue;
            }
            const FAssetDataPtr Data = FAssetRegistry::Get().GetAssetByPath(ItemPath);
            if (Data == nullptr || Data->IsClassMissing())
            {
                continue;
            }
            Assets.Add(Data->AssetGUID);
            if (AssetExport::CanExport(FindObject<CClass>(Data->AssetClass)))
            {
                Exportable.Add(Data->AssetGUID);
            }
        }

        const bool bWorldActive = IsAnyWorldPlayingOrSimulating();

        ContentBrowserEditorToolInternal::DrawMenuSection("BULK");

        if (ImGui::MenuItem(LE_ICON_TABLE_EDIT " Edit in Property Matrix", nullptr, false, !Assets.IsEmpty()))
        {
            ToolContext->OpenPropertyMatrix(Assets);
        }
        ImGuiX::TextTooltip("Compare and edit the selected assets' properties side by side. Folders and other files are skipped.");

        if (ImGui::MenuItem(LE_ICON_RENAME " Bulk Rename...", "F2", false, ProtectedCount < Items.Num() && !bWorldActive))
        {
            BulkRenameItems(Items);
        }
        ImGuiX::TextTooltip("Find and replace, prefix, suffix and numbering across the selection, previewed before anything moves.");

        if (ImGui::MenuItem(LE_ICON_CONTENT_SAVE " Save Selected", nullptr, false, !Assets.IsEmpty()))
        {
            TVector<CPackage*> Packages;
            for (const FGuid& Asset : Assets)
            {
                if (CObject* Resident = FindObject<CObject>(Asset))
                {
                    Packages.Add(Resident->GetPackage());
                }
            }
            ToolContext->SavePackages(Move(Packages));
        }

        ContentBrowserEditorToolInternal::DrawMenuSection("EXPORT");

        const FFixedString ExportLabel(*Format(LE_ICON_EXPORT " Export {} Asset{}...", Exportable.Num(), Exportable.Num() == 1 ? "" : "s"));
        if (ImGui::MenuItem(*ExportLabel, nullptr, false, !Exportable.IsEmpty()))
        {
            ExportAssets(Exportable);
        }
        ImGuiX::TextTooltip("Write each texture, sound and font back out as the file it was imported from. Other selected items are skipped.");

        ImGui::Spacing();
        ImGui::Separator();

        const bool bAllProtected = ProtectedCount == Items.Num();

        ImGui::PushStyleColor(ImGuiCol_Text,          EditorColors::Danger());
        ImGui::PushStyleColor(ImGuiCol_HeaderHovered, ContentBrowserEditorToolInternal::kMenuDangerHover);
        ImGui::PushStyleColor(ImGuiCol_HeaderActive,  ImVec4(0.85f, 0.22f, 0.24f, 0.85f));
        const bool bDeleteClicked = ImGui::MenuItem(LE_ICON_TRASH_CAN " Delete Selected", "Del", false, !bAllProtected && !bWorldActive);
        ImGui::PopStyleColor(3);

        // Protected entries are skipped rather than blocking, so say so before the batch runs.
        if (bAllProtected || bWorldActive || ProtectedCount > 0)
        {
            ImGuiX::Font::PushFont(ImGuiX::Font::EFont::Tiny);
            ImGui::PushStyleColor(ImGuiCol_Text, EditorColors::TextDim());
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + 4.0f);

            if (bWorldActive)
            {
                ImGui::TextUnformatted(LE_ICON_LOCK " Stop play to delete");
            }
            else if (bAllProtected)
            {
                ImGui::TextUnformatted(LE_ICON_LOCK " Every selected entry is protected");
            }
            else
            {
                ImGui::Text(LE_ICON_LOCK " %d protected entr%s will be skipped", ProtectedCount, ProtectedCount == 1 ? "y" : "ies");
            }

            ImGui::PopStyleColor();
            ImGuiX::Font::PopFont();
        }

        ImGuiX::PopMenuItemStyle();

        // Last, after every read of Items, since deleting clears the selection and queues the tiles.
        if (bDeleteClicked)
        {
            DeleteSelectedItems(Items);
        }
    }

    void FContentBrowserEditorTool::BulkRenameItems(const TVector<FTileViewItem*>& Items)
    {
        TVector<FFixedString> Paths;
        for (FTileViewItem* Item : Items)
        {
            const auto* ContentItem = static_cast<const FTileItem*>(Item);
            if (!ContentItem->IsProtected())
            {
                Paths.Emplace(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
            }
        }

        if (!Paths.IsEmpty())
        {
            OpenBulkRenameModal(ToolContext, Move(Paths), [this] { RefreshContentBrowser(); });
        }
    }

    void FContentBrowserEditorTool::DeleteSelectedItems(const TVector<FTileViewItem*>& Items)
    {
        if (Items.IsEmpty())
        {
            return;
        }

        // Snapshotted before anything can rebuild the tile tree, which frees the items themselves.
        TVector<FFixedString> Deletable;
        Deletable.Reserve(Items.Num());

        int32 ProtectedCount = 0;
        for (FTileViewItem* Item : Items)
        {
            const auto* ContentItem = static_cast<const FTileItem*>(Item);
            if (ContentItem->IsProtected())
            {
                ++ProtectedCount;
                continue;
            }

            Deletable.Emplace(ContentItem->GetVirtualPath().GetData(), ContentItem->GetVirtualPath().Len());
        }

        RequestDeletion(Move(Deletable), ProtectedCount);
    }


    void FContentBrowserEditorTool::DrawContentDirectoryContextMenu()
    {
        FStringView FolderName = VFS::FileName(FStringView(*SelectedPath, SelectedPath.Len()), true);
        FFixedString FolderTitle(FolderName.GetData(), FolderName.Len());
        if (FolderTitle.IsEmpty())
        {
            FolderTitle = "Content";
        }

        ContentBrowserEditorToolInternal::DrawMenuHeader(LE_ICON_FOLDER_OPEN, *FolderTitle, *SelectedPath, EditorColors::AccentAlt());

        if (SelectedPath.View() == ContentBrowserEditorToolInternal::kPluginsFolder)
        {
            if (ImGui::MenuItem(LE_ICON_REFRESH " Refresh"))
            {
                RefreshContentBrowser();
            }
            return;
        }

        // This is what stops scripts landing outside Scripts and assets landing inside it.
        const bool bScriptDir = MountRoots::IsInFolder(FStringView(*SelectedPath, SelectedPath.Len()), MountRoots::kScripts);

        DrawFavoriteMenuItem(SelectedPath);
        if (!bScriptDir && ImGui::MenuItem(LE_ICON_SYNC " Reimport Out-of-Date Assets", nullptr, false, !bImportWindowOpen && !bReimportRunning))
        {
            ReimportOutOfDate(SelectedPath);
        }
        ImGuiX::TextTooltip("{}", "Reimport every asset in this folder whose source file, rules, preset or processors changed since its last import.");

        ContentBrowserEditorToolInternal::DrawMenuSection("CREATE");

        if (ImGui::MenuItem(LE_ICON_FOLDER_PLUS " New Folder"))
        {
            FFixedString FinalPath = VFS::MakeUniqueFilePath(SelectedPath + "/NewFolder");
            VFS::CreateDir(FinalPath);
            // Same reasoning as a new asset, since NewFolder is a placeholder rather than a name.
            QueueRenameAfterCreate(FStringView(*FinalPath, FinalPath.Len()));
        }

        // Aggregated asset creation submenu (factory-driven), grouped into per-category submenus.
        const TVector<CFactory*>& Factories = CFactory::GetFactories();
        if (!bScriptDir && ImGui::BeginMenu(LE_ICON_PLUS_BOX " New Asset"))
        {
            auto CreateFromFactory = [this](CFactory* Factory)
            {
                if (!MountRoots::IsInFolder(FStringView(*SelectedPath, SelectedPath.Len()), MountRoots::kContent))
                {
                    ImGuiX::Notifications::NotifyWarning(
                        "Cannot create assets in \"{0}\". Assets have to live under a Content folder.",
                        SelectedPath);
                    return;
                }

                // Free of loaded packages and in-flight imports as well as files, since CreatePackage refuses all three.
                auto Reservation = MakeShared<Import::PathReservations::FScopedReservation>(Paths::Combine(SelectedPath, Factory->GetDefaultAssetCreationName()));
                if (!Reservation->IsValid())
                {
                    ImGuiX::Notifications::NotifyError("No free asset name in \"{0}\"", SelectedPath);
                    return;
                }
                FFixedString Path = Reservation->Get();
                CPackage::AddPackageExt(Path);

                if (Factory->HasCreationDialogue())
                {
                    // The reservation lives as long as the dialogue, however it closes.
                    ToolContext->PushModal("Create New", {500, 500}, [this, Factory, Path = Move(Path), Reservation]
                    {
                        bool bCreating = false;
                        const bool bShouldClose = CFactory::ShowCreationDialogue(Factory, Path, bCreating);
                        if (bCreating)
                        {
                            // The dialogue hands creation to a task, so the tile may not exist for several frames.
                            QueueRenameAfterCreate(FStringView(*Path, Path.Len()));
                        }
                        return bShouldClose;
                    });
                    return;
                }

                FString Error;
                if (CFactory::CreateAsset(Factory, Factory->GetAssetClass(), Path, Error).IsValid())
                {
                    ImGuiX::Notifications::NotifySuccess("Successfully Created: \"{0}\"", Path);
                    QueueRenameAfterCreate(FStringView(*Path, Path.Len()));
                }
                else
                {
                    ImGuiX::Notifications::NotifyError("Failed to create \"{0}\": {1}", Path, Error);
                }
            };

            // Collect the creatable factories and their distinct categories.
            TVector<CFactory*> Creatable;
            TVector<FString>   Categories;
            for (CFactory* Factory : Factories)
            {
                if (Factory->GetAssetClass() == nullptr)
                {
                    continue;
                }
                Creatable.Add(Factory);

                const FString Category = Factory->GetCategory();
                bool bSeen = false;
                for (const FString& Existing : Categories)
                {
                    if (Existing == Category) { bSeen = true; break; }
                }
                if (!bSeen)
                {
                    Categories.Add(Category);
                }
            }

            Algo::Sort(Categories);

            for (const FString& Category : Categories)
            {
                if (!ImGui::BeginMenu(*Category))
                {
                    continue;
                }

                TVector<CFactory*> InCategory;
                for (CFactory* Factory : Creatable)
                {
                    if (Factory->GetCategory() == Category)
                    {
                        InCategory.Add(Factory);
                    }
                }
                Algo::Sort(InCategory, [](CFactory* A, CFactory* B)
                {
                    return A->GetAssetName() < B->GetAssetName();
                });

                for (CFactory* Factory : InCategory)
                {
                    FString DisplayName = FString(LE_ICON_FILE_DOCUMENT_PLUS) + " " + Factory->GetAssetName();
                    if (ImGui::MenuItem(*DisplayName))
                    {
                        CreateFromFactory(Factory);
                    }
                }

                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        
        if (bScriptDir && ImGui::MenuItem(LE_ICON_LANGUAGE_CSHARP " New C# Script"))
        {
            FFixedString NewScriptPath = SelectedPath + "/" + "NewScript.cs";
            NewScriptPath = VFS::MakeUniqueFilePath(NewScriptPath);
            
            const FString Contents = CSharpScript::NewScriptSource(VFS::FileName(FStringView(*NewScriptPath, NewScriptPath.Len()), true));
            VFS::WriteFile(NewScriptPath, Contents);
            RefreshContentBrowser();
        }

        if (!bScriptDir && ImGui::MenuItem(LE_ICON_LANGUAGE_CSS3 " New UI Widget"))
        {
            FFixedString NewWidgetPath = SelectedPath + "/" + "NewWidget.rml";
            NewWidgetPath = VFS::MakeUniqueFilePath(NewWidgetPath);

            // RmlUi has no user-agent stylesheet, so every element is inline until a rule says otherwise.
            VFS::WriteFile(NewWidgetPath,
                "<rml>\n"
                "<head>\n"
                "    <title>New Widget</title>\n"
                "    <style>\n"
                "        /* RmlUi has no HTML-like default stylesheet: EVERY element starts as\n"
                "           display:inline, so containers must be made block (or flex) or they\n"
                "           collapse and ignore width/padding/margin. */\n"
                "        div { display: block; box-sizing: border-box; }\n"
                "\n"
                "        /* Fill the view and center the panel. 'dp' scales with the display. */\n"
                "        body { width: 100%; height: 100%; display: flex;\n"
                "               align-items: center; justify-content: center;\n"
                "               color: #cdd6f4; font-size: 16dp; }\n"
                "\n"
                "        .panel { padding: 24dp; background-color: #1e1e2e;\n"
                "                 border-width: 1dp; border-color: #45475a; border-radius: 8dp; }\n"
                "    </style>\n"
                "</head>\n"
                "<body>\n"
                "    <div class=\"panel\">\n"
                "        <div>Hello from RmlUi.</div>\n"
                "    </div>\n"
                "</body>\n"
                "</rml>\n");
            RefreshContentBrowser();
        }

        if (!bScriptDir && ImGui::MenuItem(LE_ICON_LANGUAGE_CSS3 " New UI Stylesheet"))
        {
            FFixedString NewSheetPath = SelectedPath + "/" + "NewStylesheet.rcss";
            NewSheetPath = VFS::MakeUniqueFilePath(NewSheetPath);
            VFS::WriteFile(NewSheetPath,
                "/* New RCSS stylesheet. Link it from a document (relative path):\n"
                "       <link type=\"text/rcss\" href=\"NewStylesheet.rcss\"/>\n"
                "   CPU-safe styling only: gradients (vertical-/horizontal-gradient),\n"
                "   border-radius, transforms, transitions, @keyframes, font-effect.\n"
                "   Avoid box-shadow / filter / linear-gradient (need shaders). */\n\n"
                "body\n"
                "{\n"
                "    color: #cdd6f4;\n"
                "}\n");
            RefreshContentBrowser();
        }

        // Imports bring in assets, so they are offered only outside Scripts.
        if (!bScriptDir)
        {
            ContentBrowserEditorToolInternal::DrawMenuSection("IMPORT");

            if (ImGui::MenuItem(LE_ICON_IMPORT " Import Asset..."))
            {
                TVector<FFixedString> SelectedFiles;
                const char* Filter = "Supported Assets (*.wav;*.png;*.jpg;*.hdr;*.fbx;*.gltf;*.glb;*.obj;*.ttf;*.otf)\0*.wav;*.png;*.jpg;*.hdr;*.fbx;*.gltf;*.glb;*.obj;*.ttf;*.otf\0All Files (*.*)\0*.*\0";
                if (Platform::OpenFileDialogueMulti(SelectedFiles, "Import Assets", Filter))
                {
                    TryImport(SelectedFiles);
                }
            }
        }

        // VIEW -------------------------------------------------------------
        ContentBrowserEditorToolInternal::DrawMenuSection("VIEW");

        if (ImGui::MenuItem(LE_ICON_REFRESH " Refresh"))
        {
            RefreshContentBrowser();
        }

        if (ImGui::MenuItem(LE_ICON_MICROSOFT_WINDOWS " Show in Explorer"))
        {
            FPathString Resolved = VFS::ResolvePath(FStringView(*SelectedPath, SelectedPath.Len()));
            const char* Target = Resolved.IsEmpty() ? *SelectedPath : *Resolved;
            Platform::LaunchURL(UTF8_TO_TCHAR(Target));
        }
    }
}
