#pragma once

#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "imgui.h"

namespace Lumina
{
    class CClass;
    class CObject;
    class FProperty;
}

namespace Lumina::AssetPickerFilter
{
    // One definition for every picker row, so object, id and document slots match and unity builds see no duplicates.
    constexpr ImVec2 kButtonSize(42, 0);

    /** Where an asset came from, derived from the VFS root its path is mounted under. */
    enum class EAssetSource : uint8
    {
        Project,    // /Game
        Engine,     // /Engine, /Editor
        Plugin,     // every other mount alias -- plugins mount as "/<PluginName>"
    };

    /** Classifies by the leading path segment rather than by asking the plugin manager: a plugin mounts as
     *  "/<PluginName>" (FPlugin::GetMountAlias), so anything that is neither the project nor the engine is
     *  a plugin by construction -- and stays classified correctly for a plugin that failed to register. */
    EAssetSource ClassifyAssetPath(FStringView AssetPath);

    /** Which sources the asset pickers currently hide.
     *
     *  Shared by every picker rather than owned per-property: hiding engine content is a statement about
     *  what you are looking for right now, and having to re-set it on each of a dozen property slots would
     *  make it useless. Session-scoped -- it is deliberately not persisted, so a fresh editor always starts
     *  showing everything and no asset can go missing because of a setting nobody remembers changing. */
    struct FState
    {
        bool bHideEngineContent  = false;
        bool bHidePluginContent  = false;
        bool bHideProjectContent = false;

        NODISCARD bool IsAnyActive() const { return bHideEngineContent || bHidePluginContent || bHideProjectContent; }
    };

    FState& GetState();

    /** True when an asset at this path should be listed under the current filter. */
    NODISCARD bool PassesSourceFilter(FStringView AssetPath);

    /** The filter button plus its popup, drawn inline in a picker's search row. Tinted while any filter is
     *  active, so a short result list reads as "filtered" rather than as "that asset is missing". */
    void DrawFilterButton(float ButtonWidth);

    // The Content Browser selection when its class is-a Class, else null.
    NODISCARD FAssetDataPtr GetSelectedAssetOfClass(const CClass* Class);

    bool DrawClearButton(const char* Tooltip);

    enum class ESlotAction : uint8
    {
        None,
        UseSelected,
        Clear,
    };

    // The small buttons that end the line of any value naming an asset, and the room they need. Browsing to AssetPath happens inside.
    float GetSlotActionsWidth();
    ESlotAction DrawSlotActions(bool bSelectionFits, const char* SelectHint, FStringView AssetPath, bool bHasValue);

    // Name is dim while the slot is empty, and red while it is empty but required or names something missing.
    bool BeginSlotCombo(FStringView Name, bool bRequired, bool bMissing, ImGuiComboFlags HeightFlag);
    NODISCARD bool IsSlotRequired(const FProperty* Property);

    // Registry assets whose class is-a the requested class, sorted by name and rescanned only after the registry changes.
    class EDITOR_API FAssetsOfClassCache
    {
    public:

        const TVector<FAssetDataPtr>& Get(const CClass* Class);

    private:

        const CClass*             CachedClass = nullptr;
        TVector<FAssetDataPtr>    Assets;
        FAssetRegistryStaleLatch  StaleLatch;
    };

    // One line that names an asset, with its picture, its picker and what else can be done with it. Nothing here loads the asset.
    class FAssetSlot
    {
    public:

        struct FValue
        {
            FStringView Name;
            FStringView Path;
            bool        bRequired = false;
            bool        bMissing = false;
        };

        struct FEdit
        {
            FAssetDataPtr   Picked;
            CObject*        Dropped = nullptr;
            bool            bCleared = false;

            explicit operator bool() const { return bCleared || Dropped != nullptr || Picked != nullptr; }
        };

        FEdit Draw(CClass* Class, const FValue& Value);

    private:

        void DrawThumbnail(CClass* Class, const FValue& Value, FEdit& Edit);
        void DrawMenu(const FValue& Value, FEdit& Edit);
        void DrawPicker(const CClass* Class, const FValue& Value, FEdit& Edit);

        ImGuiTextFilter     SearchFilter;
        FAssetsOfClassCache Assets;
    };
}
