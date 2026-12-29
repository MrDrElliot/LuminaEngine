#pragma once

#include "Containers/HashTable.h"
#include "Containers/Optional.h"
#include "Core/Object/Class.h"
#include "PropertyEditCondition.h"
#include "PropertyTable.h"

namespace Lumina
{
    class FArrayProperty;
    class FInstancedStructProperty;
    class FMapProperty;
    class FOptionalProperty;
    class FStructProperty;
}

namespace Lumina::PropertyTableInternal
{
    using FRowExpansionState = THashMap<FString, bool>;

    constexpr FCStringView kFavoritesCategory = "Favorites";
    constexpr int32     ComplexArrayDisplayLimit = 32;
    constexpr int32     MaxLiveElementRows = 1024;
    constexpr int32     ElementRowMargin = 64;
    constexpr float     ChildIndentStep = 14.0f;
    constexpr float     ResetColumnWidth = 22.0f;
    constexpr float     MaxValueEditorWidth = 360.0f;
    constexpr float     ElementButtonWidth = 18.0f;
    constexpr float     CategoryGap = 8.0f;
    constexpr float     RestingNameAlpha = 0.7f;

    // What the rows are narrowed to, and whether that began or ended this frame.
    struct FRowSearch
    {
        const ImGuiTextFilter&  Text;
        bool                    bOnlyChanged = false;
        bool                    bJustActivated = false;
        bool                    bJustCleared = false;

        bool IsActive() const { return bOnlyChanged || Text.IsActive(); }
    };

    class FPropertyRow
    {
    public:

        explicit FPropertyRow(const FPropertyChangedEventCallbacks& InCallbacks);
        FPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);
        virtual ~FPropertyRow() = default;

        FPropertyRow(const FPropertyRow&) = delete;
        FPropertyRow& operator=(const FPropertyRow&) = delete;

        virtual void Update();
        virtual void SyncChildren() {}
        virtual void DrawHeader(const FPropertyDrawArgs& Args) {}
        virtual void DrawEditor(const FPropertyDrawArgs& Args) {}
        virtual void DrawChildren(float ChildOffset, const FPropertyDrawArgs& Args);
        virtual bool HasExtraControls() const;
        virtual float GetExtraControlsSectionWidth() const;
        virtual void DrawExtraControlsSection();
        virtual void OnValueResetToDefault() {}
        virtual void SetExpandedRecursive(bool bExpand);
        virtual FString GetExpansionKey() const;
        virtual FStringView GetFilterLabel() const;
        virtual bool IsCategory() const { return false; }
        // Whether a change to this value is one to all of it, as for a list, whose elements have no matching ones in the default.
        virtual bool ChangesWhole() const { return false; }

        void UpdateRow();
        void DrawRow(float Offset, const FPropertyDrawArgs& Args);
        bool ApplyFilter(const FRowSearch& Search, bool bAncestorMatched = false, bool bAncestorChanged = false);
        void CaptureExpansion(FRowExpansionState& Out, const FString& Path = FString()) const;
        void RestoreExpansion(const FRowExpansionState& In, const FString& Path = FString());
        void AddPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle);
        FPropertyRow* FindOrCreateCategoryChild(const FName& InCategory);

        const TSharedPtr<FPropertyHandle>& GetPropertyHandle() const { return PropertyHandle; }
        bool HasCustomization() const { return Customization != nullptr; }
        bool FillsRow() const { return Customization != nullptr && Customization->FillsRow(); }
        bool PassesFilter() const { return bPassesFilter; }
        bool IsArrayElement() const { return bArrayElement; }
        void SetIsArrayElement(bool bTrue) { bArrayElement = bTrue; }
        bool IsReadOnly() const;
        // The EditConditionReason while the row's condition disables it, empty otherwise.
        FStringView GetDisabledReason() const;
        bool IsVisible() const;
        bool IsTopLevel() const;
        float GetDrawnTop() const { return DrawnTop; }

        // Dotted from the object, and empty when a list, map or optional value stands between.
        FString GetMemberPath() const;

    protected:

        // The two cells of a value its customization draws.
        void DrawValueName(const char* Label);
        void DrawCustomizedValue(const FPropertyDrawArgs& Args);

        void DispatchChange(EPropertyChangeOp Op);
        // One line of the value, or all of it.
        void PerformResetToDefault(int32 Line = Constants::kIndexNone);
        bool CanPastePropertyValue() const;
        void CopyPropertyValue();
        void PastePropertyValue();
        void DestroyChildren();
        void* GetEditConditionContainer() const;
        void BuildMemberRows(CStruct* Type, void* Instance, void* DefaultInstance);

        template<typename TRebuild>
        void RebuildKeepingExpansion(TRebuild&& Rebuild)
        {
            FRowExpansionState State;
            CaptureExpansion(State);
            Rebuild();
            RestoreExpansion(State);
        }

        const FPropertyChangedEventCallbacks&   Callbacks;
        FPropertyEditCondition                  EditCondition;
        TSharedPtr<IPropertyTypeCustomization>  Customization;
        TSharedPtr<FPropertyHandle>             PropertyHandle;
        FPropertyRow*                           ParentRow = nullptr;
        TVector<TUniquePtr<FPropertyRow>>       Children;
        EPropertyChangeOp                       ChangeOp = EPropertyChangeOp::None;
        float                                   LastDrawnHeight = 0.0f;
        float                                   DrawnTop = 0.0f;
        bool                                    bEditSessionActive = false;
        bool                                    bArrayElement = false;
        bool                                    bExpanded = true;
        bool                                    bExpandedSaved = true;
        bool                                    bPassesFilter = true;
        bool                                    bDrawReadOnly = false;

    private:

        struct FRowDrawState
        {
            bool bHasProperty = false;
            bool bTopLevel = false;
            bool bMultipleValues = false;
            bool bValuesLocked = false;
            bool bEditable = false;
            bool bDiffers = false;
        };

        void DrawCells(float Offset, const FPropertyDrawArgs& Args, FRowDrawState& State);
        void DrawNameCellActions(const FRowDrawState& State);
        void DrawValueCell(const FPropertyDrawArgs& Args, const FRowDrawState& State);
        void DrawResetButtons();
        void DrawModifiedMarkers(float RowTopY) const;
        TSpan<const FCStringView> GetLineNames() const;
        bool HasMultipleValues() const;
        bool IsChanged() const;
    };

    class FLeafPropertyRow : public FPropertyRow
    {
    public:

        FLeafPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void DrawHeader(const FPropertyDrawArgs& Args) override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
    };

    // A list or map. Its edits wait for the next update, so no row is destroyed while it draws.
    class FContainerPropertyRow : public FPropertyRow
    {
    public:

        using FPropertyRow::FPropertyRow;

        void Update() override;
        void DrawHeader(const FPropertyDrawArgs& Args) override;
        bool HasExtraControls() const override { return AllowResize(); }
        float GetExtraControlsSectionWidth() const override;
        void DrawExtraControlsSection() override;
        void OnValueResetToDefault() override { RebuildChildren(); }
        bool ChangesWhole() const override { return true; }

        virtual int32 GetElementCount() const = 0;
        bool AllowResize() const;

    protected:

        virtual void RebuildChildren() = 0;
        virtual void AddDefaultElement(void* Container) = 0;
        virtual void RemoveAllElements(void* Container) = 0;
        virtual void CaptureElementStates() {}
        void QueueMutation(TFunction<void()> Mutation);

    private:

        TVector<TFunction<void()>> PendingMutations;
    };

    class FArrayPropertyRow : public FContainerPropertyRow
    {
    public:

        FArrayPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void Update() override;
        void SyncChildren() override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        void DrawChildren(float ChildOffset, const FPropertyDrawArgs& Args) override;
        void SetExpandedRecursive(bool bExpand) override;

        int32 GetElementCount() const override;
        bool AllowReorder() const;
        // Follows the mouse from here until its button comes up, which moves the element to the slot under it.
        void BeginElementDrag(int32 Index) { DraggedElement = Index; }
        void QueueMoveElement(int32 Index, int32 Target);
        void QueueInsertElement(int32 Index);
        void QueueRemoveElement(int32 Index);

    private:

        void RebuildChildren() override;
        void AddDefaultElement(void* Container) override;
        void RemoveAllElements(void* Container) override;
        void CaptureElementStates() override;
        bool IsInnerFixedHeight() const;
        TUniquePtr<FPropertyRow> CreateElementRow(int32 Index);
        void SetWindow(int32 Begin, int32 End);
        void CoverElements(int32 Begin, int32 End);
        void DrawTruncationRow(float Offset, int32 HiddenCount);
        // Begin and End are the elements drawn this frame, the last of which ends at Bottom.
        void TrackElementDrag(int32 Begin, int32 End, float Bottom);

        FArrayProperty*                 ArrayProperty = nullptr;
        TVector<FRowExpansionState>     ElementStates;
        TOptional<bool>                 ElementExpansion;
        void*                           BuiltArray = nullptr;
        float                           ElementRowHeight = -1.0f;
        int32                           WindowBegin = 0;
        int32                           LastVisibleBegin = 0;
        int32                           LastVisibleEnd = 0;
        // Kept here rather than as an ImGui payload, which is dropped once the dragged row scrolls out of view.
        int32                           DraggedElement = Constants::kIndexNone;
        bool                            bShowAllElements = false;
    };

    class FMapPropertyRow : public FContainerPropertyRow
    {
    public:

        FMapPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void SyncChildren() override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        int32 GetElementCount() const override;

        FMapProperty* GetMapProperty() const { return MapProperty; }
        void QueueRemoveEntry(int32 Index);

    private:

        void RebuildChildren() override;
        void AddDefaultElement(void* Container) override;
        void RemoveAllElements(void* Container) override;

        FMapProperty*               MapProperty = nullptr;
        void*                       BuiltMap = nullptr;
    };

    // A heap key built through the key property, so it never depends on a map instance staying alive.
    class FMapKeyScratch
    {
    public:

        explicit FMapKeyScratch(FMapProperty* Map);
        ~FMapKeyScratch();

        FMapKeyScratch(const FMapKeyScratch&) = delete;
        FMapKeyScratch& operator=(const FMapKeyScratch&) = delete;

        void* Get() const { return Memory; }

    private:

        FProperty*  KeyProperty = nullptr;
        void*       Memory = nullptr;
    };

    // One map entry, its key edited in the header column and its value through a composed row.
    class FMapEntryRow : public FPropertyRow
    {
    public:

        FMapEntryRow(FMapPropertyRow* InMapRow, int32 InIndex, const FPropertyChangedEventCallbacks& InCallbacks);

        void Update() override;
        void DrawHeader(const FPropertyDrawArgs& Args) override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        bool HasExtraControls() const override;
        float GetExtraControlsSectionWidth() const override;
        void DrawExtraControlsSection() override;
        FStringView GetFilterLabel() const override { return FStringView(); }

    private:

        void CaptureKeySnapshot();
        bool KeyDuplicatesAnotherEntry() const;

        FMapPropertyRow*                        MapRow = nullptr;
        FMapProperty*                           Map = nullptr;
        FProperty*                              KeyProperty = nullptr;
        void*                                   MapContainer = nullptr;
        FMapKeyScratch                          PreviousKey;
        TSharedPtr<FPropertyHandle>             KeyHandle;
        TSharedPtr<IPropertyTypeCustomization>  KeyCustomization;
        TUniquePtr<FPropertyRow>                ValueRow;
        int32                                   EntryIndex = 0;
        EPropertyChangeOp                       KeyChangeOp = EPropertyChangeOp::None;
        bool                                    bKeyEditSessionActive = false;
    };

    class FStructPropertyRow : public FPropertyRow
    {
    public:

        FStructPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void SyncChildren() override;
        void DrawHeader(const FPropertyDrawArgs& Args) override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        void OnValueResetToDefault() override { RebuildChildren(); }

    private:

        void RebuildChildren();
        FFixedString GetHeaderLabel() const;

        FStructProperty*    StructProperty = nullptr;
        void*               BuiltValue = nullptr;
    };

    class FInstancedStructPropertyRow : public FPropertyRow
    {
    public:

        FInstancedStructPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void SyncChildren() override;
        void DrawHeader(const FPropertyDrawArgs& Args) override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        void OnValueResetToDefault() override { RebuildChildren(); }

    private:

        void RebuildChildren();

        FInstancedStructProperty*   InstancedStructProperty = nullptr;
        CStruct*                    CachedType = nullptr;
        void*                       BuiltMemory = nullptr;
    };

    class FOptionalPropertyRow : public FPropertyRow
    {
    public:

        FOptionalPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);

        void SyncChildren() override;
        void DrawHeader(const FPropertyDrawArgs& Args) override;
        void DrawEditor(const FPropertyDrawArgs& Args) override;
        void OnValueResetToDefault() override { RebuildChildren(); }

    private:

        void RebuildChildren();

        FOptionalProperty*  OptionalProperty = nullptr;
        void*               BuiltPayload = nullptr;
    };

    class FCategoryPropertyRow : public FPropertyRow
    {
    public:

        FCategoryPropertyRow(const FName& InCategory, const FPropertyChangedEventCallbacks& InCallbacks);

        void DrawHeader(const FPropertyDrawArgs& Args) override;
        FString GetExpansionKey() const override { return Category.ToString(); }
        FStringView GetFilterLabel() const override;
        bool IsCategory() const override { return true; }

        const FName& GetCategoryName() const { return Category; }

    private:

        FName Category;
    };

    void OpenPropertyEdit(const FPropertyChangedEventCallbacks& Callbacks, const FPropertyChangedEvent& Event);
    void ReportPropertyEdit(const FPropertyChangedEventCallbacks& Callbacks, const FPropertyChangedEvent& Event);

    TSharedPtr<IPropertyTypeCustomization> FindCustomization(const FProperty& Property);
    TSharedPtr<IPropertyTypeCustomization> FindCustomization(const CStruct& Type);
    TUniquePtr<FPropertyRow> CreatePropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks);
    TVector<FName> SplitCategoryPath(FStringView Path);

    bool DrawHeaderLabel(const char* Label);
    bool DrawRowFoldout(const char* Label, bool bOpen, ImGuiTreeNodeFlags Flags, bool& bOutClipped, const void* StableId = nullptr);
    void DrawPropertyTooltip(const FProperty* Property, bool bLabelClipped = false, FStringView DisabledReason = FStringView());
    void DrawRowTooltip(const FPropertyHandle* Handle, const FProperty* Property, bool bLabelClipped, FStringView Label = FStringView(), FStringView DisabledReason = FStringView());
    bool ElementButton(const char* Icon, bool bEnabled, const char* Tooltip);
    void DrawCategoryGap();
    // Where the table row being drawn ends so far.
    float GetTableRowBottom();

    // A lone Updated or Finished, from a widget with no drag, is a whole edit that opens and closes its own transaction.
    template<typename TApply>
    void DispatchPropertyChange(EPropertyChangeOp Op, bool& bSessionActive, const FPropertyChangedEventCallbacks& Callbacks, FProperty* Property, const void* ValuePtr, TApply&& Apply)
    {
        if (Op == EPropertyChangeOp::None)
        {
            return;
        }

        const bool bAtomic = !bSessionActive && (Op == EPropertyChangeOp::Updated || Op == EPropertyChangeOp::Finished);
        const bool bStart = Op == EPropertyChangeOp::Started || bAtomic;
        const bool bCommit = Op == EPropertyChangeOp::Finished || bAtomic;
        const FPropertyChangedEvent Event{ Callbacks.Type, Property, Property != nullptr ? Property->Name : FName(),
            bCommit, Callbacks.Type != nullptr ? Callbacks.Type->OffsetWithin(Callbacks.Instance, ValuePtr) : -1 };

        if (bStart)
        {
            OpenPropertyEdit(Callbacks, Event);
        }
        bSessionActive = Op == EPropertyChangeOp::Started || (bSessionActive && Op != EPropertyChangeOp::Finished);

        Apply();
        ReportPropertyEdit(Callbacks, Event);
    }
}
