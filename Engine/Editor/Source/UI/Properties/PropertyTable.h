#pragma once

#include "Containers/Function.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "Core/Delegates/Delegate.h"
#include "Core/Reflection/PropertyChangedEvent.h"
#include "Core/Reflection/PropertyCustomization/PropertyCustomization.h"
#include "Memory/SmartPtr.h"
#include "Scripting/ManagedTypeRegistry.h"
#include "imgui.h"

namespace Lumina::PropertyTableInternal
{
    class FCategoryPropertyRow;
}

namespace Lumina
{
    class CObject;
    class CStruct;
    class FFunction;
    class FProperty;
    struct FInstancedStruct;

    // Whether Property's EditCondition holds for the struct or object at Container, true when it has none or it does not parse.
    EDITOR_API bool IsPropertyEditConditionMet(FProperty* Property, void* Container);

    // The search above a list of properties, with the switch that leaves only what differs from its default.
    EDITOR_API void DrawPropertySearchBar(const char* Id, const char* Hint, ImGuiTextFilter& Filter, bool& bOnlyChanged, float TrailingWidth = 0.0f);

    // The red line drawn under a value that its property's EditValidate function refuses.
    EDITOR_API void DrawPropertyError(FStringView Message);

    using FPropertyChangedEventFn = TFunction<void(const FPropertyChangedEvent&)>;
    using FPropertyMultiValueFn = TFunction<bool(FProperty*)>;
    // Path is dotted from the table's object, such as PostProcess.Exposure.
    using FPropertyTrailingControlFn = TFunction<void(FProperty* Property, FStringView Path)>;
    using FPropertyButtonFn = TFunction<void(const FFunction& Button, const FPropertyDrawArgs& Args)>;

    struct FPropertyChangedEventCallbacks
    {
        CStruct*                    Type = nullptr;
        void*                       Instance = nullptr;
        FPropertyChangedEventFn     PostChangeCallback;
        FPropertyChangedEventFn     StartChangeCallback;
        FPropertyChangedEventFn     FinishChangeCallback;
        FPropertyMultiValueFn       IsMultiValueFn;
        FPropertyTrailingControlFn  TrailingControlFn;
        FName                       Heading;
        float                       TrailingControlWidth = 0.0f;
        bool                        bTrailingOnMembers = false;
        bool                        bEditMultipleValues = false;
    };

    class EDITOR_API FPropertyTable : public Scripting::IScriptReloadListener
    {
    public:

        FPropertyTable();
        FPropertyTable(void* InObject, CStruct* InType);
        FPropertyTable(void* InObject, CStruct* InType, void* InDefaultObject);
        explicit FPropertyTable(CObject* InObject);
        ~FPropertyTable() override;

        FPropertyTable(const FPropertyTable&) = delete;
        FPropertyTable(FPropertyTable&&) = delete;
        FPropertyTable& operator=(const FPropertyTable&) = delete;
        FPropertyTable& operator=(FPropertyTable&&) = delete;

        // Out-of-view rows reserve their last height, and this frame draws them all so no height stays stale.
        static bool IsDetailsRemeasureFrame() { return ImGui::GetFrameCount() % 32 == 0; }

        void DrawTree(bool bReadOnly = false);
        void DrawTree(const FPropertyDrawArgs& Args);
        void UpdateRows();
        void MarkDirty();

        // Whether drawing would show nothing, no property, button or customization.
        bool IsEmpty();

        void SetObject(void* InObject, CStruct* StructType);
        void SetObject(void* InObject, CStruct* StructType, void* InDefaultObject);
        CStruct* GetType() const { return Struct; }
        void* GetObject() const { return Object; }
        void* GetDefaultObject() const { return DefaultObject; }

        void SetPostEditCallback(FPropertyChangedEventFn Callback);
        void SetStartEditCallback(FPropertyChangedEventFn Callback);
        void SetFinishEditCallback(FPropertyChangedEventFn Callback);
        void SetMultiValueFn(FPropertyMultiValueFn Fn);
        void SetEditMultipleValues(bool bEdit);
        // Drawn beside every top level property, and with bOnMembers beside the members of its structs too.
        void SetTrailingControl(FPropertyTrailingControlFn Fn, float Width, bool bOnMembers = false);

        // Runs a pressed FUNCTION(Button) of the object. Without one the call is an edit of the object, reported and undone like a changed property.
        void SetButtonHandler(FPropertyButtonFn Fn) { ButtonHandler = Move(Fn); }

        void SetContext(const FPropertyEditContext* InContext) { Context = InContext; }
        void SetShowSearchBar(bool bShow) { bShowSearchBar = bShow; }
        // The title right above the table, which a lone category or a property of the same name then does not repeat.
        void SetHeading(const FName& InHeading) { Callbacks.Heading = InHeading; }
        void SetSearch(const FPropertySearch& Search);
        bool PrepareAndTestFilter();
        bool MatchesSearch(const FPropertySearch& Search, FStringView Title);

    private:

        void OnScriptsReloaded(const Scripting::FScriptReload& Reload) override;

        void Bind(void* InObject, CStruct* StructType, void* InDefaultObject);
        void DropRows();
        void EnsureTreeBuilt();
        void RebuildTree();
        bool IsFiltering() const { return bOnlyChanged || PropertyFilter.IsActive(); }
        void ApplyFilterState();
        const TSharedPtr<FPropertyHandle>& GetCustomizationHandle();
        void DrawCustomization(const FPropertyDrawArgs& Args);
        void DrawProperties(const FPropertyDrawArgs& Args);
        float UpdateLabelColumn();
        void DrawButtons(const FPropertyDrawArgs& Args);
        void PressButton(const FFunction& Button, const FPropertyDrawArgs& Args);
        PropertyTableInternal::FCategoryPropertyRow* FindOrCreateCategoryRow(const FName& CategoryName);

        FPropertyChangedEventCallbacks                                      Callbacks;
        TVector<TUniquePtr<PropertyTableInternal::FCategoryPropertyRow>>    Categories;
        TSharedPtr<IPropertyTypeCustomization>                              Customization;
        TSharedPtr<FPropertyHandle>                                         CustomizationHandle;
        ImGuiTextFilter                                                     PropertyFilter;
        TVector<const FFunction*>                                           Buttons;
        FPropertyButtonFn                                                   ButtonHandler;
        FDelegateHandle                                                     ScriptsWillReloadHandle;
        const FPropertyEditContext*                                         Context = nullptr;
        CStruct*                                                            Struct = nullptr;
        void*                                                               Object = nullptr;
        void*                                                               DefaultObject = nullptr;
        uint64                                                              BuiltFavorites = 0;
        float                                                               LastRowsHeight = 0.0f;
        bool                                                                bDirty = true;
        bool                                                                bShowSearchBar = true;
        bool                                                                bOnlyChanged = false;
        bool                                                                bDraggingLabels = false;
        bool                                                                bWasFiltering = false;
        bool                                                                bCustomizationEditActive = false;
    };

    // The editor for a value that fits one cell, a leaf or anything with a customization, or null when it needs member rows.
    TSharedPtr<IPropertyTypeCustomization> MakeInlinePropertyCustomization(FProperty* Prop);

    bool DrawInstancedStructEditor(const char* StrId, FInstancedStruct& Value, CStruct* BaseStruct, FPropertyTable& Table);
}
