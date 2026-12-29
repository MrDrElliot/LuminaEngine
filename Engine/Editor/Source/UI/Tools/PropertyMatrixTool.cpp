#include "PropertyMatrixTool.h"

#include "EditorToolContext.h"
#include "Assets/AssetRegistry/AssetData.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/AssetTypes/Textures/Texture.h"
#include "Assets/Factories/TextureFactory/TextureFactory.h"
#include "Containers/Algorithm.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/Cast.h"
#include "Core/Object/Class.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/PropertyChangedEvent.h"
#include "Core/Serialization/MemoryArchiver.h"
#include "Core/Serialization/ObjectArchiver.h"
#include "Tools/UI/ImGui/EditorColors.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "Transactions/ObjectSnapshotCommand.h"

namespace Lumina
{
    static constexpr const char* GridWindowName     = "Assets";
    static constexpr const char* DetailsWindowName  = "Selection";
    static constexpr int32       kMaxDefaultColumns = 8;
    static constexpr int32       kFallbackColumns   = 6;

    namespace
    {
        // Settings such as a texture's compression only reach its pixels through a cook.
        bool NeedsRecook(const FProperty* Property)
        {
            return Property != nullptr && Property->HasEditorFlag(EPropertyEditorFlags::RequiresRecook);
        }

        void RecookTextures(TSpan<CObject* const> Objects)
        {
            int32 Recooked = 0;
            int32 Failed = 0;
            for (CObject* Object : Objects)
            {
                if (CTexture* Texture = Cast<CTexture>(Object))
                {
                    ++(CTextureFactory::Recook(Texture) ? Recooked : Failed);
                }
            }

            if (Failed > 0)
            {
                ImGuiX::Notifications::NotifyError("Recooked {0} texture(s), {1} failed, see the log.", Recooked, Failed);
            }
            else if (Recooked > 0)
            {
                ImGuiX::Notifications::NotifySuccess("Recooked {0} texture(s).", Recooked);
            }
        }

        void CaptureValue(FProperty* Property, CObject* Object, TVector<uint8>& Out)
        {
            Out.Reset();
            FMemoryWriter Writer(Out);
            FObjectProxyArchiver Ar(Writer, false);
            Property->Serialize(Ar, Property->GetValuePtr<void>(Object));
        }
    }

    // Every target's snapshot as one step, recooking after a restore so the pixels follow the restored settings.
    class FMatrixEditCommand final : public IUndoableCommand
    {
    public:

        FMatrixEditCommand(FName InName, const TVector<CObject*>& InTargets)
            : Name(InName)
            , Targets(InTargets)
        {
            for (CObject* Target : Targets)
            {
                Snapshots.Add(MakeUnique<FObjectSnapshotCommand>(Target, InName));
            }
        }

        // Only the answer is kept, since a script reload can free the property while this waits to be undone.
        void SetProperty(const FProperty* Property) { bRecooks = NeedsRecook(Property); }

        void Undo() override
        {
            for (TUniquePtr<FObjectSnapshotCommand>& Snapshot : Snapshots)
            {
                Snapshot->Undo();
            }
            RecookIfNeeded();
        }

        void Redo() override
        {
            for (TUniquePtr<FObjectSnapshotCommand>& Snapshot : Snapshots)
            {
                Snapshot->Redo();
            }
            RecookIfNeeded();
        }

        void Finalize() override
        {
            for (TUniquePtr<FObjectSnapshotCommand>& Snapshot : Snapshots)
            {
                Snapshot->Finalize();
            }
        }

        bool IsNoOp() const override
        {
            return Algo::AllOf(Snapshots, [](const TUniquePtr<FObjectSnapshotCommand>& Snapshot) { return Snapshot->IsNoOp(); });
        }

        FName GetName() const override { return Name; }

        void VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func) override
        {
            for (TUniquePtr<FObjectSnapshotCommand>& Snapshot : Snapshots)
            {
                Snapshot->VisitObjectReferences(Func);
            }
            for (CObject*& Target : Targets)
            {
                Target = Func(Target);
            }
        }

    private:

        void RecookIfNeeded() const
        {
            if (bRecooks)
            {
                RecookTextures(Targets);
            }
        }

        FName                                       Name;
        TVector<CObject*>                           Targets;
        TVector<TUniquePtr<FObjectSnapshotCommand>> Snapshots;
        bool                                        bRecooks = false;
    };

    FPropertyMatrixTool::FPropertyMatrixTool(IEditorToolContext* Context, TVector<FGuid> InAssets)
        : FEditorTool(Context, "Property Matrix", nullptr)
    {
        for (const FGuid& Asset : InAssets)
        {
            if (CObject* Object = CPackage::LoadAssetGraph(Asset))
            {
                Rows.Emplace(Object);
            }
        }

        Algo::Sort(Rows, [](const FRow& A, const FRow& B) { return A.Object->GetName().ToString() < B.Object->GetName().ToString(); });
        BindColumns();
        RefreshSelection();
        if (CommonClass != nullptr)
        {
            ToolName = FName(*Format("Property Matrix ({0} {1})", Rows.Num(), *CommonClass->MakeDisplayName()));
        }

        // A cell can hold a script's own customization and an open edit its property, so both end while that class is still alive.
        ScriptsWillReloadHandle = FCoreDelegates::OnScriptsWillReload.AddLambda([this]
        {
            FinishEdit();
            DropCells();
        });
    }

    FPropertyMatrixTool::~FPropertyMatrixTool()
    {
        FCoreDelegates::OnScriptsWillReload.Remove(ScriptsWillReloadHandle);
    }

    void FPropertyMatrixTool::OnInitialize()
    {
        CreateToolWindow(GridWindowName, [this](bool) { DrawGrid(); });
        CreateToolWindow(DetailsWindowName, [this](bool) { DrawDetails(); });

        Details.SetEditMultipleValues(true);
        Details.SetStartEditCallback([this](const FPropertyChangedEvent& Event)
        {
            if (!Selection.IsEmpty())
            {
                BeginEdit(Event.PropertyName, Selection, Selection[0], nullptr);
            }
        });
        Details.SetPostEditCallback([this](const FPropertyChangedEvent&) { SpreadEdit(); });
        Details.SetFinishEditCallback([this](const FPropertyChangedEvent&) { FinishEdit(); });

        Details.SetMultiValueFn([this](FProperty* Property)
        {
            return Algo::AnyOf(Selection, [this, Property](CObject* Object)
            {
                return !Property->Identical_InContainer(Selection[0], Object);
            });
        });

        Details.SetTrailingControl([this](FProperty* Property, FStringView)
        {
            if (!Algo::Contains(ColumnCandidates, Property))
            {
                return;
            }

            const bool bPinned = Algo::Contains(Columns, Property);
            ImGui::PushStyleColor(ImGuiCol_Text, bPinned ? EditorColors::Accent() : EditorColors::TextDim());
            if (ImGui::SmallButton(bPinned ? LE_ICON_PIN "##Pin" : LE_ICON_PIN_OUTLINE "##Pin"))
            {
                TogglePinned(Property);
            }
            ImGui::PopStyleColor();
            if (bPinned)
            {
                ImGuiX::TextTooltip("Remove this column from the grid");
            }
            else
            {
                ImGuiX::TextTooltip("Show this property as a column in the grid");
            }
        }, ImGui::GetFrameHeight());
    }

    void FPropertyMatrixTool::InitializeDockingLayout(ImGuiID InDockspaceID, const ImVec2& InDockspaceSize) const
    {
        ImGui::DockBuilderRemoveNodeChildNodes(InDockspaceID);

        ImGuiID GridDockID = 0;
        ImGuiID DetailsDockID = 0;
        ImGui::DockBuilderSplitNode(InDockspaceID, ImGuiDir_Right, 0.32f, &DetailsDockID, &GridDockID);

        ImGui::DockBuilderDockWindow(*GetToolWindowName(GridWindowName), GridDockID);
        ImGui::DockBuilderDockWindow(*GetToolWindowName(DetailsWindowName), DetailsDockID);
    }

    void FPropertyMatrixTool::VisitObjectReferences(FObjectReferenceVisitor::FSlotFunc Func)
    {
        FEditorTool::VisitObjectReferences(Func);
        if (Edit.IsSet())
        {
            for (CObject*& Target : Edit->Targets)
            {
                Target = Func(Target);
            }
            Edit->Targets.Remove(nullptr);
            Edit->Source = Func(Edit->Source);
            if (Edit->Source == nullptr)
            {
                AbortEdit();
            }
        }
        for (FRow& Row : Rows)
        {
            Row.Object = Func(Row.Object.Get());
        }
        DropDeletedRows();
        if (FindCommonClass() != CommonClass)
        {
            BindColumns();
        }
        else
        {
            RebuildCells();
        }
        RefreshSelection();
    }

    void FPropertyMatrixTool::OnSave()
    {
        TVector<CPackage*> Packages;
        for (const FRow& Row : Rows)
        {
            Packages.Add(Row.Object->GetPackage());
        }
        ToolContext->SavePackages(Move(Packages));
    }

    bool FPropertyMatrixTool::IsUnsavedDocument()
    {
        return Algo::AnyOf(Rows, [](const FRow& Row)
        {
            const CPackage* Package = Row.Object->GetPackage();
            return Package != nullptr && Package->IsDirty();
        });
    }

    void FPropertyMatrixTool::DrawToolMenu(const FUpdateContext& UpdateContext)
    {
        if (ImGui::BeginMenu(LE_ICON_TABLE_COLUMN " Columns"))
        {
            DrawColumnsMenu();
            ImGui::EndMenu();
        }
    }

    void FPropertyMatrixTool::DrawHelpMenu()
    {
        DrawHelpTextRow("Rows", "Every asset the matrix was opened on. Click to select, Ctrl+Click to toggle, Shift+Click for a range, double-click to open its editor.");
        DrawHelpTextRow("Columns", "Pin a property from the Selection panel or the Columns menu to show it as a column. Cells edit in place.");
        DrawHelpTextRow("Bulk edits", "The Selection panel edits every selected asset at once, and so does a cell in a selected row. Dimmed rows differ between the selected assets.");
        DrawHelpTextRow("Saving", "Edits mark the assets dirty. Save writes every one of them, and each edit is one undo step for all of them.");
    }

    void FPropertyMatrixTool::OnPostUndoRedo()
    {
        // A restore can resize containers the rows were built from, so the details rebuild rather than trust them.
        Details.MarkDirty();
    }

    void FPropertyMatrixTool::DrawColumnsMenu()
    {
        for (FProperty* Property : ColumnCandidates)
        {
            const bool bPinned = Algo::Contains(Columns, Property);
            if (ImGui::MenuItem(*Property->GetPropertyDisplayName(), nullptr, bPinned))
            {
                TogglePinned(Property);
            }
        }
    }

    void FPropertyMatrixTool::DrawGrid()
    {
        DropDeletedRows();

        ImGui::SetNextItemWidth(260.0f * ImGuiX::GetUIScale());
        NameFilter.Draw(LE_ICON_MAGNIFY "##Filter");
        ImGui::SameLine();
        if (ImGui::Button("All"))
        {
            for (FRow& Row : Rows)
            {
                Row.bSelected = NameFilter.PassFilter(*Row.Object->GetName());
            }
            RefreshSelection();
        }
        ImGuiX::TextTooltip("Select every row the filter shows");
        ImGui::SameLine();
        if (ImGui::Button("None"))
        {
            for (FRow& Row : Rows)
            {
                Row.bSelected = false;
            }
            RefreshSelection();
        }
        ImGui::SameLine();
        ImGui::TextColored(EditorColors::TextDim(), "%d of %d selected", Selection.Num(), Rows.Num());

        TVector<int32> Visible;
        Visible.Reserve(Rows.Num());
        for (int32 Index = 0; Index < Rows.Num(); ++Index)
        {
            if (NameFilter.PassFilter(*Rows[Index].Object->GetName()))
            {
                Visible.Add(Index);
            }
        }

        constexpr ImGuiTableFlags TableFlags = ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY
            | ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_Sortable | ImGuiTableFlags_SizingFixedFit;

        if (!ImGui::BeginTable("##Matrix", 1 + Columns.Num(), TableFlags))
        {
            return;
        }

        const float Scale = ImGuiX::GetUIScale();
        ImGui::TableSetupScrollFreeze(1, 1);
        // No initial width, so the fixed-fit table sizes the column to the longest name.
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_NoHide | ImGuiTableColumnFlags_DefaultSort);
        for (FProperty* Property : Columns)
        {
            ImGui::TableSetupColumn(*Property->GetPropertyDisplayName(), ImGuiTableColumnFlags_NoSort, 170.0f * Scale);
        }
        ImGui::TableHeadersRow();

        if (ImGuiTableSortSpecs* Specs = ImGui::TableGetSortSpecs(); Specs != nullptr && Specs->SpecsDirty && Specs->SpecsCount > 0)
        {
            const bool bAscending = Specs->Specs[0].SortDirection == ImGuiSortDirection_Ascending;
            Algo::Sort(Rows, [bAscending](const FRow& A, const FRow& B)
            {
                const FString NameA = A.Object->GetName().ToString();
                const FString NameB = B.Object->GetName().ToString();
                return bAscending ? NameA < NameB : NameB < NameA;
            });
            Specs->SpecsDirty = false;
            RefreshSelection();
            ImGui::EndTable();
            return;
        }

        if (Algo::AnyOf(Rows, [this](const FRow& Row) { return Row.Cells.Num() != Columns.Num(); }))
        {
            RebuildCells();
        }

        ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
        ImGuiListClipper Clipper;
        Clipper.Begin(Visible.Num());
        while (Clipper.Step())
        {
            for (int32 Position = Clipper.DisplayStart; Position < Clipper.DisplayEnd; ++Position)
            {
                FRow& Row = Rows[Visible[Position]];
                ImGui::TableNextRow();
                ImGui::PushID(Visible[Position]);

                ImGui::TableSetColumnIndex(0);
                constexpr ImGuiSelectableFlags RowFlags = ImGuiSelectableFlags_SpanAllColumns | ImGuiSelectableFlags_AllowOverlap | ImGuiSelectableFlags_AllowDoubleClick;
                if (ImGui::Selectable(*Row.Object->GetName(), Row.bSelected, RowFlags, ImVec2(0.0f, ImGui::GetFrameHeight())))
                {
                    if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
                    {
                        ToolContext->OpenAssetEditor(Row.Object->GetGUID());
                    }
                    else
                    {
                        const ImGuiIO& IO = ImGui::GetIO();
                        SelectRow(Visible, Position, IO.KeyCtrl, IO.KeyShift);
                    }
                }
                if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal))
                {
                    ImGuiX::TextTooltip("{0}", Row.Object->GetPackage() != nullptr ? *Row.Object->GetPackage()->GetName() : "");
                }

                for (int32 Column = 0; Column < Columns.Num(); ++Column)
                {
                    ImGui::TableSetColumnIndex(1 + Column);
                    DrawCell(Row, Column);
                }

                ImGui::PopID();
            }
        }
        ImGui::PopStyleVar();

        ImGui::EndTable();
    }

    void FPropertyMatrixTool::DrawCell(FRow& Row, int32 Column)
    {
        FCell& Cell = Row.Cells[Column];
        FProperty* Property = Columns[Column];

        ImGui::PushID(Column);
        ImGui::SetNextItemWidth(-FLT_MIN);
        const FPropertyDrawArgs Args{ Property->IsReadOnly() };
        const EPropertyChangeOp Op = Cell.Customization->UpdateAndDraw(Cell.Handle, Args);
        ImGui::PopID();

        if (Op == EPropertyChangeOp::None)
        {
            return;
        }

        if (!Edit.IsSet())
        {
            TVector<CObject*> Targets = Row.bSelected ? Selection : TVector<CObject*>{ Row.Object.Get() };
            BeginEdit(Property->Name, Move(Targets), Row.Object.Get(), Property);
        }

        Cell.Customization->UpdatePropertyValue(Cell.Handle);
        SpreadEdit();

        if (Op == EPropertyChangeOp::Finished)
        {
            FinishEdit();
        }
    }

    void FPropertyMatrixTool::DrawDetails()
    {
        if (Selection.IsEmpty())
        {
            ImGui::TextColored(EditorColors::TextDim(), "Select rows to edit them together.");
            return;
        }

        if (Details.GetObject() != Selection[0])
        {
            Details.SetObject(Selection[0], CommonClass, CommonClass->GetDefaultObject());
        }

        if (Selection.Num() == 1)
        {
            ImGui::TextColored(EditorColors::TextDim(), "Editing %s", *Selection[0]->GetName());
        }
        else
        {
            ImGui::TextColored(EditorColors::TextDim(), "Editing %d assets", Selection.Num());
        }
        Details.DrawTree();
    }

    CClass* FPropertyMatrixTool::FindCommonClass() const
    {
        CClass* Common = Rows.IsEmpty() ? nullptr : Rows[0].Object->GetClass();
        for (const FRow& Row : Rows)
        {
            while (Common != nullptr && !Row.Object->GetClass()->IsChildOf(Common))
            {
                Common = Common->GetSuperClass();
            }
        }
        return Common;
    }

    void FPropertyMatrixTool::BindColumns()
    {
        // A reload replaces a script class whose shape changed, so the columns it still has are found again by name.
        const TVector<FProperty*> Previous = Move(Columns);
        Columns.Reset();
        ColumnCandidates.Reset();
        Details.SetObject(nullptr, nullptr);

        CommonClass = FindCommonClass();
        if (CommonClass != nullptr)
        {
            for (FProperty* Property : CommonClass->GetProperties())
            {
                if (Property->IsVisible() && MakeInlinePropertyCustomization(Property) != nullptr)
                {
                    ColumnCandidates.Add(Property);
                }
            }
        }

        for (const FProperty* Pinned : Previous)
        {
            const int32 Index = Algo::IndexOf(ColumnCandidates, Pinned->Name, [](const FProperty* Candidate) { return Candidate->Name; });
            if (Index != Constants::kIndexNone)
            {
                Columns.Add(ColumnCandidates[Index]);
            }
        }

        if (Columns.IsEmpty())
        {
            PinDefaultColumns();
        }
        RebuildCells();
    }

    void FPropertyMatrixTool::RebuildCells()
    {
        DropCells();
        CObject* Defaults = CommonClass != nullptr ? CommonClass->GetDefaultObject() : nullptr;
        for (FRow& Row : Rows)
        {
            for (FProperty* Property : Columns)
            {
                Row.Cells.Emplace(MakeShared<FPropertyHandle>(Row.Object.Get(), Defaults, Property), MakeInlinePropertyCustomization(Property));
            }
        }
    }

    void FPropertyMatrixTool::DropCells()
    {
        for (FRow& Row : Rows)
        {
            Row.Cells.Reset();
        }
    }

    void FPropertyMatrixTool::RefreshSelection()
    {
        Selection.Reset();
        for (const FRow& Row : Rows)
        {
            if (Row.bSelected)
            {
                Selection.Add(Row.Object.Get());
            }
        }
    }

    void FPropertyMatrixTool::PinDefaultColumns()
    {
        // The properties the assets disagree on are the ones worth comparing first.
        for (FProperty* Property : ColumnCandidates)
        {
            const bool bDiffers = Algo::AnyOf(Rows, [&](const FRow& Row)
            {
                return !Property->Identical_InContainer(Rows[0].Object.Get(), Row.Object.Get());
            });
            if (bDiffers && Columns.Num() < kMaxDefaultColumns)
            {
                Columns.Add(Property);
            }
        }

        for (int32 Index = 0; Columns.IsEmpty() && Index < ColumnCandidates.Num() && Index < kFallbackColumns; ++Index)
        {
            Columns.Add(ColumnCandidates[Index]);
        }
    }

    void FPropertyMatrixTool::TogglePinned(FProperty* Property)
    {
        if (Algo::Contains(Columns, Property))
        {
            Columns.Remove(Property);
        }
        else
        {
            Columns.Add(Property);
        }
        RebuildCells();
    }

    void FPropertyMatrixTool::DropDeletedRows()
    {
        const auto IsGone = [](const FRow& Row)
        {
            return Row.Object == nullptr || Row.Object->GetPackage() == nullptr || Row.Object->GetPackage()->HasAnyFlag(OF_MarkedDestroy);
        };
        if (Algo::AnyOf(Rows, IsGone))
        {
            Rows.RemoveAll(IsGone);
            RefreshSelection();
            Details.SetObject(nullptr, nullptr);
        }
    }

    void FPropertyMatrixTool::SelectRow(const TVector<int32>& Visible, int32 Position, bool bToggle, bool bRange)
    {
        FRow& Clicked = Rows[Visible[Position]];
        const int32 Anchor = Algo::IndexOf(Visible, LastClickedAsset, [this](int32 Index) { return Rows[Index].Object->GetGUID(); });

        if (bRange && Anchor != Constants::kIndexNone)
        {
            if (!bToggle)
            {
                for (FRow& Row : Rows)
                {
                    Row.bSelected = false;
                }
            }
            for (int32 Index = Math::Min(Anchor, Position); Index <= Math::Max(Anchor, Position); ++Index)
            {
                Rows[Visible[Index]].bSelected = true;
            }
        }
        else if (bToggle)
        {
            Clicked.bSelected = !Clicked.bSelected;
            LastClickedAsset = Clicked.Object->GetGUID();
        }
        else
        {
            for (FRow& Row : Rows)
            {
                Row.bSelected = &Row == &Clicked;
            }
            LastClickedAsset = Clicked.Object->GetGUID();
        }

        RefreshSelection();
    }

    void FPropertyMatrixTool::BeginEdit(FName Label, TVector<CObject*> Targets, CObject* Source, FProperty* Property)
    {
        FBulkEdit& Open = Edit.Emplace();
        Open.Targets = Move(Targets);
        Open.Source = Source;
        Open.Property = Property;

        if (Property == nullptr)
        {
            for (FProperty* Candidate : CommonClass->GetProperties())
            {
                CaptureValue(Candidate, Source, Open.SourceBaseline.EmplaceGetRef());
            }
        }

        TUniquePtr<FMatrixEditCommand> Command = MakeUnique<FMatrixEditCommand>(Label, Open.Targets);
        Command->SetProperty(Property);
        Open.Command = Command.get();

        TransactionManager.BeginTransaction(Label);
        TransactionManager.Record(Move(Command));
    }

    void FPropertyMatrixTool::SpreadEdit()
    {
        if (!Edit.IsSet())
        {
            return;
        }

        if (Edit->Property == nullptr)
        {
            Edit->Property = FindChangedProperty();
            Edit->Command->SetProperty(Edit->Property);
        }

        if (Edit->Property == nullptr)
        {
            return;
        }

        for (CObject* Target : Edit->Targets)
        {
            if (Target != Edit->Source)
            {
                Edit->Property->CopyCompleteValue_InContainer(Target, Edit->Source);
            }
        }
    }

    void FPropertyMatrixTool::FinishEdit()
    {
        if (!Edit.IsSet())
        {
            return;
        }

        const TVector<CObject*> Targets = Move(Edit->Targets);
        FProperty* Property = Edit->Property;
        Edit.Reset();

        TransactionManager.CommitTransaction();
        if (Property == nullptr)
        {
            return;
        }

        for (CObject* Target : Targets)
        {
            Target->PostPropertyChange(Property);
            Target->MarkPackageDirty();
        }

        if (NeedsRecook(Property))
        {
            RecookTextures(Targets);
        }

        // A container another row received has new elements, and the details rows were built over the old ones.
        Details.MarkDirty();
    }

    void FPropertyMatrixTool::AbortEdit()
    {
        Edit.Reset();
        TransactionManager.CancelTransaction();
        Details.MarkDirty();
    }

    FProperty* FPropertyMatrixTool::FindChangedProperty() const
    {
        TVector<uint8> Current;
        const TSpan<FProperty* const> Properties = CommonClass->GetProperties();
        for (int32 Index = 0; Index < Properties.Num(); ++Index)
        {
            CaptureValue(Properties[Index], Edit->Source, Current);
            if (Current != Edit->SourceBaseline[Index])
            {
                return Properties[Index];
            }
        }
        return nullptr;
    }
}
