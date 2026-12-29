#include "PropertyRows.h"

#include "Containers/Algorithm.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/InstancedStructProperty.h"
#include "Core/Reflection/Type/Properties/MapProperty.h"
#include "Core/Reflection/Type/Properties/OptionalProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Memory/Memory.h"
#include "Scripting/ScriptTypeRegistry.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiDesignIcons.h"
#include "Tools/UI/ImGui/ImGuiX.h"

namespace Lumina::PropertyTableInternal
{
    bool IsFixedHeightPropertyType(EPropertyTypeFlags Type)
    {
        switch (Type)
        {
        case EPropertyTypeFlags::Struct:
        case EPropertyTypeFlags::Vector:
        case EPropertyTypeFlags::Map:
        case EPropertyTypeFlags::Optional:
        case EPropertyTypeFlags::InstancedStruct:
            return false;
        default:
            return true;
        }
    }

    TSharedPtr<FPropertyHandle> MakeMapValueHandle(FMapPropertyRow* MapRow, int32 Index)
    {
        FMapProperty* Map = MapRow->GetMapProperty();
        void* Container = MapRow->GetPropertyHandle()->GetValuePtr();
        void* DefaultContainer = MapRow->GetPropertyHandle()->GetDefaultValuePtr();
        return MakeShared<FPropertyHandle>(Map, Container, DefaultContainer, Map->GetValueProperty(), Index, false);
    }

    const char* InstancedStructLabel(const CStruct* Type)
    {
        return *StructIdentity(Type);
    }

    // Whether Candidate lists Interface among the interfaces its C# type implements.
    bool ImplementsInterface(const CStruct* Candidate, FStringView Interface)
    {
        if (!Candidate->HasMeta("Implements"))
        {
            return false;
        }
        const FString& Listed = Candidate->GetMeta("Implements");
        const FStringView All(*Listed, Listed.Len());
        int32 Start = 0;
        while (Start <= All.Len())
        {
            int32 End = Start;
            while (End < All.Len() && All[End] != ';')
            {
                ++End;
            }
            if (All.Mid(Start, End - Start) == Interface)
            {
                return true;
            }
            Start = End + 1;
        }
        return false;
    }

    // A None entry sits at index 0. A nonempty Implements keeps only the structs that implement that interface.
    CStruct* DrawInstancedStructTypePicker(const char* StrId, CStruct* Base, FStringView Implements, CStruct* Current, bool& bOutChanged)
    {
        bOutChanged = false;

        // Gathered only while the list is open, since walking every struct each frame for a closed combo is wasted.
        TVector<CStruct*> Candidates;
        if (ImGuiX::IsSearchableComboOpen(StrId))
        {
            Candidates = GatherInstancableStructSubtypes(Base, true);
            if (!Implements.IsEmpty())
            {
                Candidates.RemoveAll([Implements](CStruct* Candidate) { return !ImplementsInterface(Candidate, Implements); });
            }

            Algo::Sort(Candidates, [](CStruct* A, CStruct* B)
            {
                return strcmp(InstancedStructLabel(A), InstancedStructLabel(B)) < 0;
            });
        }

        int32 CurrentIndex = 0;
        for (int32 i = 0; i < Candidates.Num(); ++i)
        {
            if (Candidates[i] == Current)
            {
                CurrentIndex = i + 1;
                break;
            }
        }

        const char* Preview = Current ? InstancedStructLabel(Current) : "None";

        ImGui::PushItemWidth(ImGui::GetContentRegionAvail().x);
        const int32 Picked = ImGuiX::SearchableCombo(StrId, Preview, Candidates.Num() + 1, CurrentIndex,
            [&Candidates](int32 Index) -> FFixedString
            {
                return (Index == 0) ? FFixedString("None") : FFixedString(InstancedStructLabel(Candidates[Index - 1]));
            }, LE_ICON_CUBE_OUTLINE);
        ImGui::PopItemWidth();

        if (Picked != Constants::kIndexNone)
        {
            bOutChanged = true;
            return (Picked == 0) ? nullptr : Candidates[Picked - 1];
        }

        return Current;
    }

    void DrawCount(int32 Count, const char* Singular, const char* Plural)
    {
        ImGui::TextColored(EditorColors::TextMuted(), "%d %s", Count, Count == 1 ? Singular : Plural);
    }

    void FContainerPropertyRow::Update()
    {
        if (PendingMutations.IsEmpty())
        {
            return;
        }

        // Started fires before the mutation, so an undo snapshot captures the value as it was.
        DispatchChange(EPropertyChangeOp::Started);
        CaptureElementStates();
        for (const TFunction<void()>& Mutation : PendingMutations)
        {
            Mutation();
        }
        PendingMutations.Reset();
        RebuildChildren();
        DispatchChange(EPropertyChangeOp::Finished);
    }

    void FContainerPropertyRow::QueueMutation(TFunction<void()> Mutation)
    {
        PendingMutations.Add(Move(Mutation));
    }

    void FContainerPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        bool bClipped = false;
        const ImGuiTreeNodeFlags Flags = GetElementCount() > 0 ? 0 : ImGuiTreeNodeFlags_Leaf;
        bExpanded = DrawRowFoldout(*PropertyHandle->Property->GetPropertyDisplayName(), bExpanded, Flags, bClipped);
        DrawPropertyTooltip(PropertyHandle->Property, bClipped);
    }

    bool FContainerPropertyRow::AllowResize() const
    {
        // Disabling only the value widgets left the add and trash buttons live, a bigger edit than refused.
        return !bDrawReadOnly && !PropertyHandle->Property->HasEditorFlag(EPropertyEditorFlags::NoResize);
    }

    float FContainerPropertyRow::GetExtraControlsSectionWidth() const
    {
        return ElementButtonWidth * 2.0f + ImGui::GetStyle().ItemSpacing.x;
    }

    void FContainerPropertyRow::DrawExtraControlsSection()
    {
        const auto QueueEdit = [this](void (FContainerPropertyRow::*Edit)(void*))
        {
            QueueMutation([this, Edit]
            {
                if (void* Container = PropertyHandle->GetValuePtr())
                {
                    (this->*Edit)(Container);
                }
            });
        };

        if (ElementButton(LE_ICON_PLUS, true, "Add"))
        {
            QueueEdit(&FContainerPropertyRow::AddDefaultElement);
        }
        ImGui::SameLine();
        if (ElementButton(LE_ICON_TRASH_CAN, GetElementCount() > 0, "Remove all"))
        {
            QueueEdit(&FContainerPropertyRow::RemoveAllElements);
        }
    }

    FArrayPropertyRow::FArrayPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FContainerPropertyRow(InPropHandle, InParentRow, InCallbacks)
        , ArrayProperty(static_cast<FArrayProperty*>(InPropHandle->Property))
    {
        RebuildChildren();
    }

    void FArrayPropertyRow::Update()
    {
        FContainerPropertyRow::Update();

        // Game code can resize the array and a scroll leaves rows far behind, so the window is clamped before this frame draws.
        const int32 Count = GetElementCount();
        const int32 WindowEnd = WindowBegin + Children.Num();
        if (Children.IsEmpty() || WindowEnd > Count)
        {
            SetWindow(0, Math::Min(Count, ComplexArrayDisplayLimit));
        }
        else if (Children.Num() > MaxLiveElementRows && IsInnerFixedHeight())
        {
            SetWindow(Math::Max(0, LastVisibleBegin - ElementRowMargin), Math::Min(Count, LastVisibleEnd + ElementRowMargin));
        }
    }

    void FArrayPropertyRow::CaptureElementStates()
    {
        // Live rows hold the newest state, while elements outside the window keep whatever was saved for them.
        const int32 Needed = Math::Max(GetElementCount(), WindowBegin + Children.Num());
        if (ElementStates.Num() < Needed)
        {
            ElementStates.SetNum(Needed);
        }
        for (int32 i = 0; i < Children.Num(); ++i)
        {
            FRowExpansionState& State = ElementStates[WindowBegin + i];
            State.Reset();
            Children[i]->CaptureExpansion(State);
        }
    }

    void FArrayPropertyRow::SyncChildren()
    {
        if (GetPropertyHandle()->GetValuePtr() != BuiltArray)
        {
            CaptureElementStates();
            RebuildChildren();
        }
    }

    void FArrayPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        DrawCount(GetElementCount(), "element", "elements");
    }

    bool FArrayPropertyRow::IsInnerFixedHeight() const
    {
        if (ArrayProperty == nullptr)
        {
            return false;
        }

        FProperty* Inner = ArrayProperty->GetInternalProperty();
        if (Inner == nullptr)
        {
            return false;
        }

        return IsFixedHeightPropertyType(Inner->GetType());
    }

    void FArrayPropertyRow::DrawChildren(float ChildOffset, const FPropertyDrawArgs& Args)
    {
        const int32 Count = GetElementCount();
        if (Count == 0)
        {
            return;
        }

        if (IsInnerFixedHeight())
        {
            // A known row height skips the clipper's measuring pass, which would otherwise pull element 0 into a scrolled window.
            ImGuiListClipper Clipper;
            Clipper.Begin(Count, ElementRowHeight);
            int32 Widest = 0;
            float Bottom = 0.0f;
            while (Clipper.Step())
            {
                CoverElements(Clipper.DisplayStart, Clipper.DisplayEnd);
                for (int32 i = Clipper.DisplayStart; i < Clipper.DisplayEnd; ++i)
                {
                    Children[i - WindowBegin]->DrawRow(ChildOffset, Args);
                }
                if (Clipper.DisplayEnd - Clipper.DisplayStart > Widest)
                {
                    Widest = Clipper.DisplayEnd - Clipper.DisplayStart;
                    LastVisibleBegin = Clipper.DisplayStart;
                    LastVisibleEnd = Clipper.DisplayEnd;
                    Bottom = GetTableRowBottom();
                }
            }
            if (Clipper.ItemsHeight > 0.0f)
            {
                ElementRowHeight = Clipper.ItemsHeight;
            }
            TrackElementDrag(LastVisibleBegin, Widest > 0 ? LastVisibleEnd : LastVisibleBegin, Bottom);
            return;
        }

        const int32 DisplayCount = bShowAllElements ? Count : Math::Min(Count, ComplexArrayDisplayLimit);
        CoverElements(0, DisplayCount);
        for (int32 i = 0; i < DisplayCount; ++i)
        {
            Children[i - WindowBegin]->DrawRow(ChildOffset, Args);
        }
        TrackElementDrag(0, DisplayCount, GetTableRowBottom());

        if (DisplayCount < Count)
        {
            DrawTruncationRow(ChildOffset, Count - DisplayCount);
        }
    }

    void FArrayPropertyRow::TrackElementDrag(int32 Begin, int32 End, float Bottom)
    {
        if (DraggedElement == Constants::kIndexNone)
        {
            return;
        }

        // Dropped before the first element whose middle is below the mouse, or after the last one drawn.
        int32 Slot = End;
        float SlotY = Bottom;
        while (Slot > Begin)
        {
            const float Top = Children[Slot - 1 - WindowBegin]->GetDrawnTop();
            if (ImGui::GetIO().MousePos.y >= (Top + SlotY) * 0.5f)
            {
                break;
            }
            --Slot;
            SlotY = Top;
        }

        const int32 Dragged = DraggedElement;
        const bool bCanceled = Begin == End || Dragged >= GetElementCount() || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
        if (bCanceled || !ImGui::IsMouseDown(ImGuiMouseButton_Left))
        {
            DraggedElement = Constants::kIndexNone;
            // Taking the element out moves every later slot up by one.
            const int32 Target = Slot > Dragged ? Slot - 1 : Slot;
            if (!bCanceled && Target != Dragged && ImGui::IsMouseReleased(ImGuiMouseButton_Left))
            {
                QueueMoveElement(Dragged, Target);
            }
            return;
        }

        const ImRect& View = ImGui::GetCurrentTable()->InnerClipRect;
        ImDrawList* DrawList = ImGui::GetForegroundDrawList(ImGui::GetWindowViewport());
        DrawList->PushClipRect(View.Min, View.Max);
        DrawList->AddLine(ImVec2(View.Min.x, SlotY), ImVec2(View.Max.x, SlotY), EditorColors::U32(EditorColors::Accent()), 2.0f * ImGuiX::GetUIScale());
        DrawList->PopClipRect();
    }

    void FArrayPropertyRow::DrawTruncationRow(float Offset, int32 HiddenCount)
    {
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::Dummy(ImVec2(Offset, 0));
        ImGui::SameLine();
        ImGui::TextDisabled("%d more element%s hidden", HiddenCount, HiddenCount == 1 ? "" : "s");

        ImGui::TableNextColumn();
        if (ImGui::SmallButton("Show All"))
        {
            bShowAllElements = true;
        }
    }

    void FArrayPropertyRow::AddDefaultElement(void* Container)
    {
        ArrayProperty->Add(Container, nullptr);
    }

    void FArrayPropertyRow::RemoveAllElements(void* Container)
    {
        ArrayProperty->Reset(Container);
        ElementStates.Reset();
    }

    void FArrayPropertyRow::RebuildChildren()
    {
        BuiltArray = GetPropertyHandle()->GetValuePtr();
        DestroyChildren();
        WindowBegin = 0;
        bShowAllElements = false;
        SetWindow(0, Math::Min(GetElementCount(), ComplexArrayDisplayLimit));
    }

    int32 FArrayPropertyRow::GetElementCount() const
    {
        const void* Array = PropertyHandle->GetValuePtr();
        return Array != nullptr ? ArrayProperty->Num(Array) : 0;
    }

    void FArrayPropertyRow::SetExpandedRecursive(bool bExpand)
    {
        // Saved states would override the choice on every element created afterwards.
        ElementStates.Reset();
        ElementExpansion = bExpand;
        FPropertyRow::SetExpandedRecursive(bExpand);
    }

    TUniquePtr<FPropertyRow> FArrayPropertyRow::CreateElementRow(int32 Index)
    {
        TSharedPtr<FPropertyHandle> ElementPropHandle = MakeShared<FPropertyHandle>(
            ArrayProperty,
            GetPropertyHandle()->GetValuePtr(),
            GetPropertyHandle()->GetDefaultValuePtr(),
            ArrayProperty->GetInternalProperty(),
            Index);
        TUniquePtr<FPropertyRow> NewRow = CreatePropertyRow(ElementPropHandle, this, Callbacks);
        NewRow->SetIsArrayElement(true);
        if (ElementExpansion.IsSet())
        {
            NewRow->SetExpandedRecursive(*ElementExpansion);
        }
        if (Index < ElementStates.Num())
        {
            NewRow->RestoreExpansion(ElementStates[Index]);
        }
        return NewRow;
    }

    void FArrayPropertyRow::QueueMoveElement(int32 Index, int32 Target)
    {
        QueueMutation([this, Index, Target]
        {
            void* Array = PropertyHandle->GetValuePtr();
            const int32 Num = GetElementCount();
            if (Array == nullptr || Index < 0 || Index >= Num || Target < 0 || Target >= Num)
            {
                return;
            }
            // One neighbor at a time, so the elements in between keep their order.
            const int32 Step = Target > Index ? 1 : -1;
            for (int32 i = Index; i != Target; i += Step)
            {
                ArrayProperty->Swap(Array, i, i + Step);
                if (Math::Max(i, i + Step) < ElementStates.Num())
                {
                    ElementStates.Swap(i, i + Step);
                }
            }
        });
    }

    void FArrayPropertyRow::QueueInsertElement(int32 Index)
    {
        QueueMutation([this, Index]
        {
            void* Array = PropertyHandle->GetValuePtr();
            const int32 Num = GetElementCount();
            if (Array == nullptr || Index < 0 || Index > Num)
            {
                return;
            }
            ArrayProperty->Add(Array, nullptr);
            for (int32 i = Num; i > Index; --i)
            {
                ArrayProperty->Swap(Array, i, i - 1);
            }
            if (Index <= ElementStates.Num())
            {
                ElementStates.Insert(FRowExpansionState(), Index);
            }
        });
    }

    void FArrayPropertyRow::QueueRemoveElement(int32 Index)
    {
        QueueMutation([this, Index]
        {
            void* Array = PropertyHandle->GetValuePtr();
            if (Array == nullptr || Index < 0 || Index >= GetElementCount())
            {
                return;
            }
            ArrayProperty->RemoveAt(Array, Index);
            if (Index < ElementStates.Num())
            {
                ElementStates.RemoveAt(Index);
            }
        });
    }

    void FArrayPropertyRow::SetWindow(int32 Begin, int32 End)
    {
        const int32 OldBegin = WindowBegin;
        const int32 OldEnd = WindowBegin + Children.Num();

        // Rows inside both windows move across, so one drawn earlier this frame stays alive.
        TVector<TUniquePtr<FPropertyRow>> Rows;
        Rows.Reserve(Math::Max(0, End - Begin));
        for (int32 i = Begin; i < End; ++i)
        {
            Rows.Add(i >= OldBegin && i < OldEnd ? Move(Children[i - OldBegin]) : CreateElementRow(i));
        }
        Children = Move(Rows);
        WindowBegin = Begin;
    }

    void FArrayPropertyRow::CoverElements(int32 Begin, int32 End)
    {
        const int32 WindowEnd = WindowBegin + Children.Num();
        if (Begin >= WindowBegin && End <= WindowEnd)
        {
            return;
        }

        int32 NewBegin = Math::Min(Begin, WindowBegin);
        int32 NewEnd = Math::Max(End, WindowEnd);
        if (Children.IsEmpty() || NewEnd - NewBegin > MaxLiveElementRows)
        {
            NewBegin = Begin;
            NewEnd = End;
        }
        SetWindow(NewBegin, NewEnd);
    }

    bool FArrayPropertyRow::AllowReorder() const
    {
        return !bDrawReadOnly && (ArrayProperty == nullptr || !ArrayProperty->HasEditorFlag(EPropertyEditorFlags::NoReorder));
    }

    FMapPropertyRow::FMapPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FContainerPropertyRow(InPropHandle, InParentRow, InCallbacks)
        , MapProperty(static_cast<FMapProperty*>(InPropHandle->Property))
    {
        RebuildChildren();
    }

    void FMapPropertyRow::QueueRemoveEntry(int32 Index)
    {
        QueueMutation([this, Index]
        {
            void* Container = PropertyHandle->GetValuePtr();
            if (Container == nullptr || Index < 0 || Index >= MapProperty->Num(Container))
            {
                return;
            }

            // Copied out first, since the key it names lives in the slot the removal destroys.
            FMapKeyScratch Key(MapProperty);
            MapProperty->GetKeyProperty()->CopyCompleteValue(Key.Get(), MapProperty->GetKeyAt(Container, Index));
            MapProperty->Remove(Container, Key.Get());
        });
    }

    void FMapPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        DrawCount(GetElementCount(), "entry", "entries");
    }

    void FMapPropertyRow::SyncChildren()
    {
        if (PropertyHandle->GetValuePtr() != BuiltMap || GetElementCount() != Children.Num())
        {
            RebuildChildren();
        }
    }

    int32 FMapPropertyRow::GetElementCount() const
    {
        const void* Container = PropertyHandle->GetValuePtr();
        return Container != nullptr ? MapProperty->Num(Container) : 0;
    }

    void FMapPropertyRow::AddDefaultElement(void* Container)
    {
        // A colliding default key is a no-op, since Insert is insert-or-assign.
        FMapKeyScratch Key(MapProperty);
        MapProperty->Add(Container, Key.Get(), nullptr);
    }

    void FMapPropertyRow::RemoveAllElements(void* Container)
    {
        MapProperty->Reset(Container);
    }

    void FMapPropertyRow::RebuildChildren()
    {
        DestroyChildren();

        void* Container = GetPropertyHandle()->GetValuePtr();
        BuiltMap = Container;
        if (Container == nullptr || MapProperty == nullptr)
        {
            return;
        }

        const int32 Count = MapProperty->Num(Container);
        Children.Reserve(Count);
        for (int32 i = 0; i < Count; ++i)
        {
            Children.Add(MakeUnique<FMapEntryRow>(this, i, Callbacks));
        }
    }

    FMapKeyScratch::FMapKeyScratch(FMapProperty* Map)
        : KeyProperty(Map->GetKeyProperty())
    {
        const uint32 Size = Math::Max(Map->GetKeySize(), 1u);
        Memory = Memory::Malloc(Size, 16);
        Memory::Memzero(Memory, Size);
        KeyProperty->ConstructValue(Memory);
    }

    FMapKeyScratch::~FMapKeyScratch()
    {
        KeyProperty->DestructValue(Memory);
        Memory::Free(Memory);
    }

    FMapEntryRow::FMapEntryRow(FMapPropertyRow* InMapRow, int32 InIndex, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(MakeMapValueHandle(InMapRow, InIndex), InMapRow, InCallbacks)
        , MapRow(InMapRow)
        , Map(InMapRow->GetMapProperty())
        , KeyProperty(Map->GetKeyProperty())
        , MapContainer(InMapRow->GetPropertyHandle()->GetValuePtr())
        , PreviousKey(Map)
        , EntryIndex(InIndex)
    {
        KeyHandle = MakeShared<FPropertyHandle>(Map, MapContainer, MapRow->GetPropertyHandle()->GetDefaultValuePtr(), KeyProperty, InIndex, true);
        KeyCustomization = MakeInlinePropertyCustomization(KeyProperty);

        // A value with member rows (a struct, array or map) has nothing to draw inline, so it nests below the key.
        TUniquePtr<FPropertyRow> Row = CreatePropertyRow(PropertyHandle, this, Callbacks);
        if (Row->HasCustomization())
        {
            ValueRow = Move(Row);
        }
        else
        {
            Children.Add(Move(Row));
        }
    }

    void FMapEntryRow::CaptureKeySnapshot()
    {
        if (const void* Slot = KeyHandle->GetValuePtr())
        {
            KeyProperty->CopyCompleteValue(PreviousKey.Get(), Slot);
        }
    }

    bool FMapEntryRow::KeyDuplicatesAnotherEntry() const
    {
        const void* MyKey = KeyHandle->GetValuePtr();
        if (MyKey == nullptr)
        {
            return false;
        }
        const int32 Count = Map->Num(MapContainer);
        for (int32 j = 0; j < Count; ++j)
        {
            if (j == EntryIndex)
            {
                continue;
            }
            const void* OtherKey = Map->GetKeyAt(MapContainer, j);
            if (OtherKey != nullptr && KeyProperty->Identical(MyKey, OtherKey))
            {
                return true;
            }
        }
        return false;
    }

    void FMapEntryRow::Update()
    {
        if (ValueRow)
        {
            ValueRow->UpdateRow();
        }

        const EPropertyChangeOp Op = KeyChangeOp;
        KeyChangeOp = EPropertyChangeOp::None;
        if (Op == EPropertyChangeOp::None || KeyCustomization == nullptr)
        {
            return;
        }

        // Taken before the edit's first write, so a duplicate has the committed key to revert to.
        if (!bKeyEditSessionActive)
        {
            CaptureKeySnapshot();
        }

        const bool bCommit = Op == EPropertyChangeOp::Finished || (Op == EPropertyChangeOp::Updated && !bKeyEditSessionActive);
        DispatchPropertyChange(Op, bKeyEditSessionActive, Callbacks, Map, MapContainer, [this, bCommit]
        {
            KeyCustomization->UpdatePropertyValue(KeyHandle);

            // A key duplicating another entry would silently collapse on reload, so the commit reverts it.
            if (bCommit && KeyDuplicatesAnotherEntry())
            {
                if (void* Slot = KeyHandle->GetValuePtr())
                {
                    KeyProperty->CopyCompleteValue(Slot, PreviousKey.Get());
                }
                KeyCustomization->HandleExternalUpdate(KeyHandle);
                ImGuiX::Notifications::NotifyWarning("Duplicate map key ignored; keys must be unique.");
            }
        });
    }

    void FMapEntryRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        if (KeyCustomization)
        {
            KeyChangeOp = KeyCustomization->UpdateAndDraw(KeyHandle, FPropertyDrawArgs{ Args.bReadOnly || IsReadOnly(), Args.Context });
        }
        else
        {
            // A non-leaf key gets a read-only placeholder and is edited through add and remove.
            ImGui::TextDisabled("<key %lld>", static_cast<long long>(EntryIndex));
        }
    }

    void FMapEntryRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        if (ValueRow)
        {
            ValueRow->DrawEditor(Args);
        }
    }

    bool FMapEntryRow::HasExtraControls() const
    {
        return MapRow->AllowResize();
    }

    float FMapEntryRow::GetExtraControlsSectionWidth() const
    {
        return ElementButtonWidth + 4.0f;
    }

    void FMapEntryRow::DrawExtraControlsSection()
    {
        if (ElementButton(LE_ICON_TRASH_CAN, true, "Remove entry"))
        {
            MapRow->QueueRemoveEntry(EntryIndex);
        }
    }

    FStructPropertyRow::FStructPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(InPropHandle, InParentRow, InCallbacks)
        , StructProperty(static_cast<FStructProperty*>(InPropHandle->Property))
    {
        Customization = FindCustomization(*StructProperty);

        if (StructProperty->HasEditorFlag(EPropertyEditorFlags::DefaultCollapsed))
        {
            bExpanded = false;
        }

        RebuildChildren();
    }

    void FStructPropertyRow::SyncChildren()
    {
        if (Customization == nullptr && PropertyHandle->GetValuePtr() != BuiltValue)
        {
            RebuildKeepingExpansion([this] { RebuildChildren(); });
        }
    }

    FFixedString FStructPropertyRow::GetHeaderLabel() const
    {
        if (!IsArrayElement())
        {
            return FFixedString(*StructProperty->GetPropertyDisplayName());
        }

        char Index[32];
        snprintf(Index, sizeof(Index), "[%d]", PropertyHandle->Index);
        FFixedString Label(Index);
        const FArrayPropertyRow* ArrayRow = static_cast<const FArrayPropertyRow*>(ParentRow);
        FProperty* ArrayProperty = ArrayRow->GetPropertyHandle()->Property;
        FCStringView TitleName = ArrayProperty->GetMetadata("TitleProperty");
        if (TitleName.IsEmpty())
        {
            TitleName = "Name";
        }

        FProperty* TitleProperty = StructProperty->GetStruct()->GetProperty(FName(FStringView(*TitleName, TitleName.Len())));
        void* StructValue = PropertyHandle->GetValuePtr();
        if (TitleProperty == nullptr || StructValue == nullptr)
        {
            return Label;
        }

        const char* Title = nullptr;
        if (TitleProperty->GetType() == EPropertyTypeFlags::Name)
        {
            const FName* Value = TitleProperty->GetValuePtr<FName>(StructValue);
            Title = Value->IsNone() ? nullptr : *(*Value);
        }
        else if (TitleProperty->GetType() == EPropertyTypeFlags::String)
        {
            Title = *(*TitleProperty->GetValuePtr<FString>(StructValue));
        }

        if (Title != nullptr && Title[0] != 0)
        {
            Label += "  ";
            Label += Title;
        }
        return Label;
    }

    void FStructPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        const FFixedString Label = GetHeaderLabel();

        // A customization draws the whole value in one row, so there is nothing for an arrow to fold.
        if (Customization)
        {
            DrawValueName(*Label);
            return;
        }

        bool bClipped = false;
        bExpanded = DrawRowFoldout(*Label, bExpanded, 0, bClipped, this);
        DrawRowTooltip(PropertyHandle.get(), StructProperty, bClipped, FStringView(*Label, Label.Len()));
    }

    void FStructPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        if (Customization)
        {
            DrawCustomizedValue(Args);
        }
    }

    void FStructPropertyRow::RebuildChildren()
    {
        BuiltValue = PropertyHandle->GetValuePtr();

        // A customization draws the whole value itself, so member rows would show it twice.
        if (Customization)
        {
            return;
        }
        BuildMemberRows(StructProperty->GetStruct(), BuiltValue, PropertyHandle->GetDefaultValuePtr());
    }

    FInstancedStructPropertyRow::FInstancedStructPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(InPropHandle, InParentRow, InCallbacks)
        , InstancedStructProperty(static_cast<FInstancedStructProperty*>(InPropHandle->Property))
    {
        if (InstancedStructProperty->HasEditorFlag(EPropertyEditorFlags::DefaultCollapsed))
        {
            bExpanded = false;
        }

        RebuildChildren();
    }

    void FInstancedStructPropertyRow::SyncChildren()
    {
        // Loading or assigning the value reallocates its memory even when the type stays, as every undo does.
        auto* Instance = static_cast<FInstancedStruct*>(PropertyHandle->GetValuePtr());
        void* Memory = Instance ? Instance->GetMutableMemory() : nullptr;
        CStruct* Type = Instance ? Instance->GetScriptStruct() : nullptr;
        if (Type == CachedType && Memory == BuiltMemory)
        {
            return;
        }

        if (Type != CachedType)
        {
            RebuildChildren();
        }
        else
        {
            RebuildKeepingExpansion([this] { RebuildChildren(); });
        }
    }

    void FInstancedStructPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        bool bClipped = false;
        bExpanded = DrawRowFoldout(*InstancedStructProperty->GetPropertyDisplayName(), bExpanded, 0, bClipped);
        DrawRowTooltip(PropertyHandle.get(), InstancedStructProperty, bClipped);
    }

    void FInstancedStructPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        auto* Instance = static_cast<FInstancedStruct*>(PropertyHandle->GetValuePtr());
        if (Instance == nullptr)
        {
            return;
        }

        // Type picker on the header line; visible whether expanded or not so the type is always changeable.
        ImGui::BeginDisabled(Args.bReadOnly || IsReadOnly());

        bool bChanged = false;
        CStruct* Current = Instance->GetScriptStruct();
        const FCStringView Implements = InstancedStructProperty->GetMetadata("Implements");
        CStruct* Picked = DrawInstancedStructTypePicker("##instancedstructpicker", InstancedStructProperty->GetMetaStruct(),
            FStringView(Implements.GetData(), Implements.Len()), Current, bChanged);

        if (bChanged && Picked != Current)
        {
            // A type swap reallocates the instance, so it runs as one transaction and rebuilds the member rows.
            DispatchChange(EPropertyChangeOp::Started);
            Instance->InitializeAs(Picked);
            RebuildChildren();
            DispatchChange(EPropertyChangeOp::Finished);
        }

        ImGui::EndDisabled();
    }

    void FInstancedStructPropertyRow::RebuildChildren()
    {
        auto* Instance = static_cast<FInstancedStruct*>(PropertyHandle->GetValuePtr());
        BuiltMemory = Instance ? Instance->GetMutableMemory() : nullptr;
        CStruct* Type = Instance ? Instance->GetScriptStruct() : nullptr;
        CachedType = Type;

        if (Instance == nullptr || Type == nullptr)
        {
            DestroyChildren();
            return;
        }

        // Diff/reset of the instance's own fields compares against that struct's default instance.
        BuildMemberRows(Type, BuiltMemory, Type->GetDefaultInstance());
    }

    FOptionalPropertyRow::FOptionalPropertyRow(const TSharedPtr<FPropertyHandle>& InPropHandle, FPropertyRow* InParentRow, const FPropertyChangedEventCallbacks& InCallbacks)
        : FPropertyRow(InPropHandle, InParentRow, InCallbacks)
        , OptionalProperty(static_cast<FOptionalProperty*>(InPropHandle->Property))
    {
        RebuildChildren();
    }

    void FOptionalPropertyRow::SyncChildren()
    {
        void* ContainerPtr = PropertyHandle->GetValuePtr();
        void* Payload = ContainerPtr != nullptr && OptionalProperty->IsSet(ContainerPtr) ? OptionalProperty->GetValue(ContainerPtr) : nullptr;
        if (Payload != BuiltPayload)
        {
            RebuildChildren();
        }
    }

    void FOptionalPropertyRow::DrawHeader(const FPropertyDrawArgs& Args)
    {
        const bool bClipped = DrawHeaderLabel(*OptionalProperty->GetPropertyDisplayName());
        DrawRowTooltip(PropertyHandle.get(), OptionalProperty, bClipped);
    }

    void FOptionalPropertyRow::DrawEditor(const FPropertyDrawArgs& Args)
    {
        void* ContainerPtr = GetPropertyHandle()->GetValuePtr();
        if (ContainerPtr == nullptr)
        {
            return;
        }
        bool bEngaged = OptionalProperty->IsSet(ContainerPtr);

        ImGui::BeginDisabled(Args.bReadOnly || IsReadOnly());
        if (ImGui::Checkbox("##OptionalSet", &bEngaged))
        {
            // Opened before the write, so an undo snapshot captures the optional as it was.
            DispatchChange(EPropertyChangeOp::Started);
            if (bEngaged)
            {
                OptionalProperty->SetValue(ContainerPtr, nullptr);
            }
            else
            {
                OptionalProperty->Reset(ContainerPtr);
            }
            RebuildChildren();
            DispatchChange(EPropertyChangeOp::Finished);
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::TextDisabled(bEngaged ? "set" : "(none)");
    }

    void FOptionalPropertyRow::RebuildChildren()
    {
        DestroyChildren();
        BuiltPayload = nullptr;

        void* ContainerPtr = GetPropertyHandle()->GetValuePtr();
        void* DefaultContainerPtr = GetPropertyHandle()->GetDefaultValuePtr();
        if (ContainerPtr == nullptr || !OptionalProperty->IsSet(ContainerPtr))
        {
            return;
        }

        FProperty* Inner = OptionalProperty->GetInternalProperty();
        if (Inner == nullptr)
        {
            return;
        }

        // The payload is the child's container, and the default only counts when the default is engaged too.
        void* DefaultPayload = nullptr;
        if (DefaultContainerPtr != nullptr && OptionalProperty->IsSet(DefaultContainerPtr))
        {
            DefaultPayload = OptionalProperty->GetValue(DefaultContainerPtr);
        }
        BuiltPayload = OptionalProperty->GetValue(ContainerPtr);
        AddPropertyRow(MakeShared<FPropertyHandle>(BuiltPayload, DefaultPayload, Inner));
    }
}
