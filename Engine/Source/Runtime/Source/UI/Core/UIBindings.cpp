#include "UI/Core/UIBindings.h"

#include "Containers/Algorithm.h"
#include "TaskSystem/TaskSystem.h"
#include "UI/Core/UIControl.h"
#include "UI/Core/UIResources.h"

namespace Lumina
{
    namespace
    {
        // Values can feed each other through a control, which has to come to an end.
        constexpr int32  kMostRounds = 10;
        // How many rows of a long list are made to find out how large they are.
        constexpr int32  kFirstRows = 16;
        constexpr int32  kFewestSpareLines = 3;
        constexpr uint32 kFewestViewsToSplit = 256;
        constexpr int32  kHiddenKeyword = 1;
        constexpr FStringView kBindingPrefix = "data-";

        bool CanNameVariable(FName Name)
        {
            constexpr FStringView kTaken[] = { "ev", "true", "false" };
            const FStringView Text = *Name;
            const auto IsLetter = [](char C) { return C == '_' || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'); };
            return !Text.IsEmpty() && IsLetter(Text[0]) && !Algo::AnyOf(kTaken, [&](FStringView Taken) { return EqualsIgnoreCase(Taken, Text); })
                && Algo::AllOf(Text, [&](char C) { return IsLetter(C) || (C >= '0' && C <= '9'); });
        }

        int32 DepthOf(const FUIElement& Element)
        {
            int32 Depth = 0;
            for (const FUIElement* Above = Element.Parent; Above; Above = Above->Parent)
            {
                ++Depth;
            }
            return Depth;
        }

        constexpr FStringView kListenerPrefix = "on";
        constexpr FStringView kCaptureSuffix = "capture";

        FUIData ReadEvent(FName Member, const FUIElementEvent& Event)
        {
            const auto Is = [Member](FStringView Name) { return EqualsIgnoreCase(Name, *Member); };
            if (Is("mouse_x"))        { return FUIData(double(Event.Mouse.x)); }
            if (Is("mouse_y"))        { return FUIData(double(Event.Mouse.y)); }
            if (Is("button"))         { return FUIData(int32(Event.Button)); }
            if (Is("wheel_delta_x"))  { return FUIData(double(Event.Wheel.x)); }
            if (Is("wheel_delta_y"))  { return FUIData(double(Event.Wheel.y)); }
            if (Is("key_identifier")) { return FUIData(int32(Event.Key)); }
            if (Is("ctrl_key"))       { return FUIData(Event.Has(UIControlKey)); }
            if (Is("shift_key"))      { return FUIData(Event.Has(UIShiftKey)); }
            if (Is("alt_key"))        { return FUIData(Event.Has(UIAltKey)); }
            if (Is("meta_key"))       { return FUIData(Event.Has(UIMetaKey)); }
            if (Is("focus_visible"))  { return FUIData(Event.bFocusVisible); }
            if (Is("dragged"))        { return FUIData(Event.Dragged ? FStringView(*Event.Dragged->Id) : FStringView()); }
            if (Is("target"))         { return FUIData(Event.Target ? FStringView(*Event.Target->Id) : FStringView()); }
            if (Is("checked"))        { return FUIData(Event.Target && Event.Target->HasPseudo(EUIPseudo::Checked)); }
            if (const FString* Value = Event.FindValue(Member)) { return FUIData(*Value); }
            return Is("value") || Is("text") || Is("property") || Is("tab_index") ? FUIData(Event.Text) : FUIData();
        }
    }

    int32 FUIModel::AddVariable(FName Variable)
    {
        if (!CanNameVariable(Variable) || FindVariable(Variable) >= 0)
        {
            return -1;
        }
        Variables.AddDefaultedGetRef().Name = Variable;
        return Variables.Num() - 1;
    }

    int32 FUIModel::AddCommand(FName Command)
    {
        if (!CanNameVariable(Command) || FindCommand(Command) >= 0)
        {
            return -1;
        }
        Commands.Add(Command);
        return Commands.Num() - 1;
    }

    int32 FUIModel::FindVariable(FName Variable) const
    {
        return Variables.IndexOfByPredicate([&](const FVariable& Entry) { return Entry.Name == Variable; });
    }

    int32 FUIModel::FindCommand(FName Command) const
    {
        return Commands.IndexOfByPredicate([&](FName Entry) { return Entry == Command; });
    }

    void FUIModel::Touch(int32 Variable)
    {
        FVariable& Entry = Variables[Variable];
        Entry.bEverything = Entry.bTouched = bTouched = true;
    }

    void FUIModel::TouchRow(int32 Variable, int32 Row)
    {
        FVariable& Entry = Variables[Variable];
        if (Row >= Entry.Rows.Num())
        {
            Entry.Rows.SetNum(Row + 1);
        }
        Entry.Rows[Row] = Entry.bTouched = bTouched = true;
    }

    void FUIModel::TouchCount(int32 Variable)
    {
        FVariable& Entry = Variables[Variable];
        Entry.bCount = Entry.bTouched = bTouched = true;
    }

    void FUIModel::TouchAll()
    {
        for (int32 Variable = 0; Variable < Variables.Num(); ++Variable)
        {
            Touch(Variable);
        }
    }

    int32 FUIValueModel::AddValue(FName Value, EUIVarType Type)
    {
        const int32 Variable = AddVariable(Value);
        if (Variable >= 0)
        {
            Slots.AddDefaultedGetRef().Type = Type;
            Type == EUIVarType::String ? SetText(Variable, {}) : SetNumber(Variable, 0.0);
        }
        return Variable;
    }

    int32 FUIValueModel::AddList(FName List)
    {
        const int32 Variable = AddVariable(List);
        if (Variable >= 0)
        {
            Slots.AddDefaultedGetRef().List = MakeUnique<FList>();
        }
        return Variable;
    }

    int32 FUIValueModel::AddListMember(int32 List, FName Member)
    {
        FList* Found = FindList(List);
        if (!Found || Member.IsNone())
        {
            return -1;
        }
        Found->Members.Add(Member);
        return Found->Members.Num() - 1;
    }

    void FUIValueModel::SetNumber(int32 Value, double Number)
    {
        if (!Slots.IsValidIndex(Value) || Slots[Value].List)
        {
            return;
        }
        FSlot& Slot = Slots[Value];
        switch (Slot.Type)
        {
        case EUIVarType::Bool:   Slot.Value = FUIData(Number != 0.0); break;
        case EUIVarType::Int:    Slot.Value = FUIData(FUIData(Number).AsInt()); break;
        case EUIVarType::Float:  Slot.Value = FUIData(double(float(Number))); break;
        case EUIVarType::Double: Slot.Value = FUIData(Number); break;
        case EUIVarType::String: Slot.Value = FUIData(FUIData(Number).AsText()); break;
        }
    }

    void FUIValueModel::SetText(int32 Value, FStringView Text)
    {
        if (!Slots.IsValidIndex(Value) || Slots[Value].List)
        {
            return;
        }
        if (Slots[Value].Type == EUIVarType::String)
        {
            Slots[Value].Value = FUIData(Text);
        }
        else
        {
            SetNumber(Value, FUIData(Text).AsNumber());
        }
    }

    FString FUIValueModel::GetText(int32 Value) const
    {
        return Slots.IsValidIndex(Value) ? Slots[Value].Value.AsText() : FString();
    }

    void FUIValueModel::ResizeList(int32 List, int32 Rows)
    {
        if (FList* Found = FindList(List))
        {
            if (!Found->bResized)
            {
                Found->Shown = Move(Found->Cells);
                Found->NumShown = Found->NumRows;
                Found->bResized = true;
            }
            Found->NumRows = Math::Max(Rows, 0);
            Found->Cells.Reset();
            Found->Cells.SetNum(Found->NumRows * Found->Width());
        }
    }

    void FUIValueModel::SetCell(int32 List, int32 Row, int32 Column, FStringView Text)
    {
        FList* Found = FindList(List);
        if (!Found || Row < 0 || Row >= Found->NumRows || Column < 0 || Column >= Found->Width())
        {
            return;
        }
        FString& Cell = Found->Cells[Row * Found->Width() + Column];
        if (Cell.View() != Text)
        {
            Cell = FString(Text);
            if (!Found->bResized)
            {
                TouchRow(List, Row);
            }
        }
    }

    void FUIValueModel::TouchList(int32 List)
    {
        FList* Found = FindList(List);
        if (!Found || !Found->bResized)
        {
            return;
        }
        Found->bResized = false;
        if (Found->NumRows != Found->NumShown)
        {
            TouchCount(List);
        }
        const int32 Width = Found->Width();
        for (int32 Row = 0; Row < Math::Min(Found->NumRows, Found->NumShown); ++Row)
        {
            const FString* Now = Found->Cells.GetData() + Row * Width;
            const FString* Before = Found->Shown.GetData() + Row * Width;
            if (!Algo::Equal(TSpan<const FString>(Now, Width), TSpan<const FString>(Before, Width)))
            {
                TouchRow(List, Row);
            }
        }
        Found->Shown.Reset();
    }

    void FUIValueModel::Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const
    {
        const FList* List = FindList(Variable);
        if (!List)
        {
            if (Path.IsEmpty())
            {
                Out = Slots[Variable].Value;
            }
            return;
        }
        if (Path.IsEmpty())
        {
            return;
        }
        if (Path[0].Index < 0)
        {
            if (EqualsIgnoreCase(FStringView(*Path[0].Member), "size"))
            {
                Out = FUIData(List->NumRows);
            }
            return;
        }
        const int32 Column = Path.Num() < 2 ? 0 : List->Members.IndexOfByPredicate([&](FName Member) { return Member == Path[1].Member; });
        if (Path[0].Index < List->NumRows && Column >= 0)
        {
            Out = FUIData(List->Cells[Path[0].Index * List->Width() + Column]);
        }
    }

    int32 FUIValueModel::Num(int32 Variable, TSpan<const FUIPathStep> Path) const
    {
        const FList* List = FindList(Variable);
        return List && Path.IsEmpty() ? List->NumRows : 0;
    }

    void FUIValueModel::ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const
    {
        const FList* List = FindList(Variable);
        if (List && Path.Num() == 1)
        {
            Out = List->Members;
        }
    }

    bool FUIValueModel::Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value)
    {
        if (!Path.IsEmpty() || Slots[Variable].List)
        {
            return false;
        }
        FUIData Before = Slots[Variable].Value;
        Slots[Variable].Type == EUIVarType::String ? SetText(Variable, Value.AsText()) : SetNumber(Variable, Value.AsNumber());
        if (Slots[Variable].Value == Before)
        {
            return false;
        }
        if (OnWritten)
        {
            OnWritten(Variable, Slots[Variable].Value);
        }
        return true;
    }

    void FUIValueModel::Run(int32 Command, TSpan<const FUIData> Arguments)
    {
        if (OnCommand)
        {
            OnCommand(Command, Arguments);
        }
    }

    void FUIModels::AddFunction(FName Name, FUIFunction Function)
    {
        if (Function)
        {
            Functions[Name] = MakeShared<FUIFunction>(Move(Function));
        }
        else
        {
            Functions.Remove(Name);
        }
        for (const TSharedPtr<FUIModel>& Model : Models)
        {
            Model->TouchAll();
        }
    }

    bool FUIModels::FBound::PointAt(uint32 Id, int32 Row)
    {
        bool bFound = false;
        for (FUIPathStep& Step : Steps)
        {
            const bool bOfRow = Id != 0 && Step.Row == Id;
            Step.Index = bOfRow ? Row : Step.Index;
            bFound |= bOfRow;
        }
        return bFound;
    }

    // Reads and writes a model from one place on a page.
    struct FUIModels::FScope final : public FUIExpression::IScope
    {
        FScope(FUIContext& InContext, FUIModel& InModel, TSpan<const FBound> InBound, const FUIElementEvent* InEvent = nullptr)
            : Context(InContext), Model(InModel), Bound(InBound), Event(InEvent) {}

        template<typename F>
        void Follow(int32 Reference, TSpan<const int64> Computed, F&& Function)
        {
            const FBound& Place = Bound[Reference];
            if (Computed.IsEmpty())
            {
                Function(Place.Variable, TSpan<const FUIPathStep>(Place.Steps));
                return;
            }
            TVector<FUIPathStep, 4> Steps(Place.Steps.GetData(), Place.Steps.GetData() + Place.Steps.Num());
            int32 Next = 0;
            for (FUIPathStep& Step : Steps)
            {
                if (Step.Index == FUIPathStep::kComputed)
                {
                    // A place before the start is as empty as one past the end.
                    const int64 Index = Computed[Next++];
                    Step.Index = Index >= 0 && Index < TNumericLimits<int32>::Max() ? int32(Index) : TNumericLimits<int32>::Max();
                }
            }
            Function(Place.Variable, TSpan<const FUIPathStep>(Steps));
        }

        void Read(int32 Reference, TSpan<const int64> Computed, FUIData& Out) override
        {
            Follow(Reference, Computed, [&](int32 Variable, TSpan<const FUIPathStep> Steps)
            {
                if (Variable >= 0)
                {
                    Model.Read(Variable, Steps, Out);
                }
                else if (Variable == FBound::kNumber)
                {
                    Out = FUIData(Steps[0].Index);
                }
                else if (Variable == FBound::kEvent && Event)
                {
                    Out = ReadEvent(Steps[0].Member, *Event);
                }
            });
        }

        void Write(int32 Reference, TSpan<const int64> Computed, const FUIData& Value) override
        {
            Follow(Reference, Computed, [&](int32 Variable, TSpan<const FUIPathStep> Steps)
            {
                if (Variable >= 0 && !Model.bClosed && Model.Write(Variable, Steps, Value))
                {
                    Model.Touch(Variable);
                }
            });
        }

        void Run(FName Command, TSpan<const FUIData> Arguments) override
        {
            const int32 Found = Model.FindCommand(Command);
            if (Found < 0)
            {
                Context.Problems.Add({ false, Format("Data model '{}' has no command '{}'", Model.GetName(), Command) });
            }
            else if (!Model.bClosed)
            {
                Model.Run(Found, Arguments);
            }
        }

        void Call(FName Function, TSpan<const FUIData> Arguments, FUIData& Out) override
        {
            if (const TSharedPtr<const FUIFunction>* Found = Context.Models->Functions.Find(Function))
            {
                Out = (**Found)(Arguments);
            }
        }

        FUIContext&        Context;
        FUIModel&          Model;
        TSpan<const FBound> Bound;
        const FUIElementEvent*    Event;
    };

    bool FUIModels::Add(TSharedPtr<FUIModel> Model, const FUIDocument* Page)
    {
        const TSharedPtr<FUIModel> Taken = Find(Model->GetName(), Page);
        if (Taken && Taken->OnlyPage == Page)
        {
            LOG_WARN("[UI] There already is a data model '{}' here.", Model->GetName());
            return false;
        }
        Model->OnlyPage = Page;
        Models.Add(Move(Model));
        return true;
    }

    void FUIModels::Remove(FUIModel& Model)
    {
        Model.bClosed = true;
        for (int32 Index = 0; Index < Views.Num(); ++Index)
        {
            if (Views[Index]->Model.Get() == &Model)
            {
                if (FNode* Node = Nodes.Find(Views[Index]->Element))
                {
                    Node->Views.Remove(Index);
                }
                FreeView(Index);
            }
        }
        for (auto& [Element, Node] : Nodes)
        {
            if (Node.Model.Get() == &Model)
            {
                Node.Model.Reset();
            }
        }
        Models.RemoveAll([&](const TSharedPtr<FUIModel>& Entry) { return Entry.Get() == &Model; });
    }

    void FUIModels::RemoveModelsOf(const FUIDocument& Page)
    {
        for (int32 Index = Models.Num() - 1; Index >= 0; --Index)
        {
            if (Models[Index]->OnlyPage == &Page)
            {
                const TSharedPtr<FUIModel> Model = Models[Index];
                Remove(*Model);
            }
        }
    }

    TSharedPtr<FUIModel> FUIModels::Find(FName Name, const FUIDocument* Page) const
    {
        TSharedPtr<FUIModel> Shared;
        for (const TSharedPtr<FUIModel>& Model : Models)
        {
            if (Model->GetName() == Name && Page && Model->OnlyPage == Page)
            {
                return Model;
            }
            Shared = Model->GetName() == Name && !Model->OnlyPage ? Model : Shared;
        }
        return Shared;
    }

    bool FUIModels::IsDirty() const
    {
        return !Queued.IsEmpty() || Algo::AnyOf(Models, [](const TSharedPtr<FUIModel>& Model) { return Model->bTouched; });
    }

    void FUIModels::Update()
    {
        if (!IsDirty())
        {
            return;
        }
        LUMINA_PROFILE_SECTION("UI Bindings");
        TVector<TPair<int32, uint32>> Late;
        TVector<FView*> Round;
        TVector<FUIData> Values;
        const auto TakeAlive = [this, &Round](TVector<TPair<int32, uint32>>& From, auto&& Wanted)
        {
            Round.Reset();
            for (const TPair<int32, uint32>& Entry : From)
            {
                FView& View = *Views[Entry.Key];
                if (View.Serial == Entry.Value && View.Element && Wanted(View))
                {
                    View.bQueued = false;
                    Round.Add(&View);
                }
            }
        };
        const auto ShowRound = [&]
        {
            Algo::StableSort(Round, [](const FView* A, const FView* B) { return A->Kind < B->Kind; });
            Values.Reset();
            Values.SetNum(Round.Num());
            // A script's functions only run on this thread.
            const auto Evaluate = [&](int32 Index, bool bCalls)
            {
                FView& View = *Round[Index];
                if (View.Expression->GetFunctions().IsEmpty() != bCalls)
                {
                    FScope Scope(Context, *View.Model, View.Bound);
                    View.Expression->Evaluate(Scope, Values[Index]);
                }
            };
            Jobs::ParallelForOrSerial(uint32(Round.Num()), kFewestViewsToSplit, [&](uint32 Index) { Evaluate(int32(Index), false); });
            for (int32 Index = 0; Index < Round.Num(); ++Index)
            {
                if (Round[Index]->Element)
                {
                    Evaluate(Index, true);
                }
                // New markup can take away elements that were still waiting for their turn.
                if (Round[Index]->Element)
                {
                    Apply(*Round[Index], Move(Values[Index]));
                }
            }
        };

        for (int32 Rounds = 0; Rounds < kMostRounds; ++Rounds)
        {
            QueueTouched();
            if (Queued.IsEmpty())
            {
                if (Late.IsEmpty())
                {
                    break;
                }
                TakeAlive(Late, [](const FView&) { return true; });
                Late.Reset();
                ShowRound();
                continue;
            }
            TVector<TPair<int32, uint32>> Now = Move(Queued);
            Queued.Reset();
            TakeAlive(Now, [](const FView& View) { return View.Kind == EView::For; });
            Algo::StableSort(Round, [](const FView* A, const FView* B) { return DepthOf(*A->Element) < DepthOf(*B->Element); });
            for (int32 Index = 0; Index < Round.Num(); ++Index)
            {
                if (Round[Index]->Element)
                {
                    UpdateRows(*Round[Index]);
                }
            }
            // A chosen value may only exist once the rows it is chosen from do.
            for (const TPair<int32, uint32>& Entry : Now)
            {
                const FView& View = *Views[Entry.Key];
                if (View.Serial == Entry.Value && View.Element && View.Kind >= EView::Value)
                {
                    Late.Add(Entry);
                }
            }
            TakeAlive(Now, [](const FView& View) { return View.Kind != EView::For && View.Kind < EView::Value; });
            ShowRound();
        }
    }

    void FUIModels::QueueTouched()
    {
        for (const TSharedPtr<FUIModel>& Model : Models)
        {
            if (!Model->bTouched)
            {
                continue;
            }
            Model->bTouched = false;
            for (FUIModel::FVariable& Variable : Model->Variables)
            {
                if (!Variable.bTouched)
                {
                    continue;
                }
                const int32 Before = Queued.Num();
                for (int32 Index = 0; Index < Variable.Readers.Num();)
                {
                    const FUIModel::FReader& Reader = Variable.Readers[Index];
                    if (Views[Reader.View]->Serial != Reader.Serial)
                    {
                        Variable.Readers.RemoveAtSwap(Index);
                        continue;
                    }
                    const bool bReads = Variable.bEverything || Reader.Part == FUIModel::kEverything
                        || (Reader.Part == FUIModel::kCount ? Variable.bCount : Reader.Part < Variable.Rows.Num() && Variable.Rows[Reader.Part]);
                    if (bReads)
                    {
                        Queue(Reader.View);
                    }
                    ++Index;
                }
                if (Context.Trace)
                {
                    Context.Trace->DataChanged(Format("{}.{}", Model->GetName(), Variable.Name), Queued.Num() - Before);
                }
                Variable.Rows.Reset();
                Variable.bEverything = Variable.bCount = Variable.bTouched = false;
            }
        }
    }

    void FUIModels::Queue(int32 View)
    {
        if (!Views[View]->bQueued)
        {
            Views[View]->bQueued = true;
            Queued.Add({ View, Views[View]->Serial });
        }
    }

    TSharedPtr<FUIModel> FUIModels::ModelOf(const FUIElement& Element) const
    {
        for (const FUIElement* Above = &Element; Above; Above = Above->Parent)
        {
            const FNode* Node = Above->bHasBinding ? Nodes.Find(Above) : nullptr;
            if (Node && Node->Model)
            {
                return Node->Model;
            }
        }
        return nullptr;
    }

    TSharedPtr<const FUIExpression> FUIModels::FindExpression(const FUIElement& Element, FStringView Text, FUIExpression::EForm Form)
    {
        THashMap<FString, TSharedPtr<const FUIExpression>>& Known = Expressions[int32(Form)];
        if (const TSharedPtr<const FUIExpression>* Found = Known.Find(FString(Text)))
        {
            return *Found;
        }
        FString Problem;
        TSharedPtr<const FUIExpression> Parsed = FUIExpression::Parse(Text, Form, Problem);
        if (!Parsed)
        {
            Warn(Element, Move(Problem));
        }
        Known[FString(Text)] = Parsed;
        return Parsed;
    }

    bool FUIModels::Resolve(const FUIElement& Element, const FUIModel& Model, const FUIExpression::FReference& Reference, FBound& Out) const
    {
        if (*Reference.Root == FStringView("ev"))
        {
            Out.Variable = FBound::kEvent;
            Out.Steps = Reference.Steps;
            return Reference.Steps.Num() == 1;
        }
        Out.Variable = Model.FindVariable(Reference.Root);
        if (Out.Variable >= 0)
        {
            Out.Steps = Reference.Steps;
            return true;
        }
        for (const FUIElement* Above = &Element; Above; Above = Above->Parent)
        {
            const FNode* Node = Above->bHasBinding ? Nodes.Find(Above) : nullptr;
            if (!Node)
            {
                continue;
            }
            for (const FAlias& Alias : Node->Aliases)
            {
                if (Alias.Name == Reference.Root)
                {
                    Out = Alias.Means;
                    Out.Steps.Append(Reference.Steps.GetData(), Reference.Steps.Num());
                    return true;
                }
            }
            if (Node->Model)
            {
                break;
            }
        }
        return false;
    }

    bool FUIModels::ResolveAll(const FUIElement& Element, const FUIModel& Model, const FUIExpression& Expression, TVector<FBound, 2>& Out, FString* OutProblem) const
    {
        const auto Complain = [&](FString Message)
        {
            if (OutProblem)
            {
                *OutProblem = Move(Message);
            }
            else
            {
                Warn(Element, Move(Message));
            }
        };
        for (const FUIExpression::FReference& Reference : Expression.GetReferences())
        {
            if (!Resolve(Element, Model, Reference, Out.AddDefaultedGetRef()))
            {
                Complain(Format("Data model '{}' has no variable '{}'", Model.GetName(), Reference.Root));
                return false;
            }
        }
        for (const FName Function : Expression.GetFunctions())
        {
            if (!Functions.Contains(Function))
            {
                Complain(Format("There is no function called '{}'", Function));
                return false;
            }
        }
        return true;
    }

    bool FUIModels::Evaluate(const FUIElement& Element, FStringView Text, bool bCommands, FUIData& Out, FString& OutProblem) const
    {
        const TSharedPtr<FUIModel> Model = ModelOf(Element);
        if (!Model)
        {
            OutProblem = "No data model reaches this element";
            return false;
        }
        const TSharedPtr<const FUIExpression> Expression = FUIExpression::Parse(Text, bCommands ? FUIExpression::EForm::Commands : FUIExpression::EForm::Value, OutProblem);
        TVector<FBound, 2> Bound;
        if (!Expression || !ResolveAll(Element, *Model, *Expression, Bound, &OutProblem))
        {
            return false;
        }
        FScope Scope(Context, *Model, Bound);
        Expression->Evaluate(Scope, Out);
        return true;
    }

    FString FUIModels::SpellPlace(const FUIModel& Model, const FBound& Place)
    {
        if (Place.Variable < 0)
        {
            return Place.Variable == FBound::kNumber && !Place.Steps.IsEmpty() ? Format("{}", Place.Steps[0].Index) : FString();
        }
        FString Out(*Model.GetVariableName(Place.Variable));
        for (const FUIPathStep& Step : Place.Steps)
        {
            Out.Append(Step.Member.IsNone() ? Format("[{}]", Step.Index) : Format(".{}", Step.Member));
        }
        return Out;
    }

    void FUIModels::DescribeNames(const FUIElement& Element, TVector<TPair<FString, FString>>& Out) const
    {
        for (const FUIElement* Above = &Element; Above; Above = Above->Parent)
        {
            const FNode* Node = Above->bHasBinding ? Nodes.Find(Above) : nullptr;
            const TSharedPtr<FUIModel> Model = Node ? ModelOf(*Above) : nullptr;
            for (int32 Index = 0; Model && Index < Node->Aliases.Num(); ++Index)
            {
                Out.Add({ FString(*Node->Aliases[Index].Name), SpellPlace(*Model, Node->Aliases[Index].Means) });
            }
            if (Node && Node->Model)
            {
                return;
            }
        }
    }

    void FUIModels::Describe(const FUIElement& Element, TVector<FUIReading>& Out) const
    {
        const FNode* Node = Element.bHasBinding ? Nodes.Find(&Element) : nullptr;
        for (int32 Index = 0; Node && Index < Node->Views.Num(); ++Index)
        {
            const FView& View = *Views[Node->Views[Index]];
            FUIReading& Reading = Out.AddDefaultedGetRef();
            const auto Named = [&](FStringView Kind)
            {
                FString Name = View.Target.IsNone() ? Format("data-{}", Kind) : Format("data-{}-{}", Kind, View.Target);
                Name.ToLower();
                return Name;
            };
            switch (View.Kind)
            {
            case EView::For:         Reading.Attribute = "data-for"; break;
            case EView::Text:        Reading.Attribute = View.Target.IsNone() ? "text" : "data-text"; break;
            case EView::Markup:      Reading.Attribute = "data-rml"; break;
            case EView::Class:       Reading.Attribute = Named("class"); break;
            case EView::Attribute:   Reading.Attribute = Named("attr"); break;
            case EView::AttributeIf: Reading.Attribute = Named("attrif"); break;
            case EView::If:          Reading.Attribute = "data-if"; break;
            case EView::Visible:     Reading.Attribute = "data-visible"; break;
            case EView::Style:       Reading.Attribute = Named("style"); break;
            case EView::Value:       Reading.Attribute = "data-value"; break;
            case EView::Checked:     Reading.Attribute = "data-checked"; break;
            }
            if (const FRows* Rows = View.Rows.Get())
            {
                Reading.Written = SpellPlace(*View.Model, Rows->List);
                Reading.Shows = Format("rows {} to {} of {}", Rows->First, Rows->End(), View.Model->Num(Rows->List.Variable, Rows->List.Steps));
                continue;
            }
            const bool bWritten = View.Kind == EView::Text && View.Target.IsNone();
            for (const auto& [Text, Known] : Expressions[int32(bWritten ? FUIExpression::EForm::Text : FUIExpression::EForm::Value)])
            {
                if (Known == View.Expression)
                {
                    Reading.Written = Text;
                }
            }
            FUIData Value;
            FScope Scope(Context, *View.Model, View.Bound);
            View.Expression->Evaluate(Scope, Value);
            Reading.Shows = Value.AsText();
        }
    }

    void FUIModels::ForEachReader(const FUIModel& Model, int32 Variable, TFunctionRef<void(FUIElement& Reader)> Function) const
    {
        for (const FUIModel::FReader& Reader : Model.Variables[Variable].Readers)
        {
            const FView& View = *Views[Reader.View];
            if (View.Element && View.Serial == Reader.Serial)
            {
                Function(*View.Element);
            }
        }
    }

    void FUIModels::Watch(int32 View, const FBound& Bound, bool bCountOnly)
    {
        if (Bound.Variable < 0)
        {
            return;
        }
        const bool bOneRow = !Bound.Steps.IsEmpty() && Bound.Steps[0].Index >= 0;
        const int32 Part = bOneRow ? Bound.Steps[0].Index : bCountOnly && Bound.Steps.IsEmpty() ? FUIModel::kCount : FUIModel::kEverything;
        Views[View]->Model->Variables[Bound.Variable].Readers.Add({ View, Views[View]->Serial, Part });
    }

    void FUIModels::WatchAll(int32 Index)
    {
        const FView& View = *Views[Index];
        for (const FBound& Place : View.Bound)
        {
            Watch(Index, Place, false);
        }
        if (View.Rows)
        {
            Watch(Index, View.Rows->List, !View.Rows->Key);
        }
    }

    FUIModels::FView* FUIModels::AddView(FUIElement& Element, const TSharedPtr<FUIModel>& Model, EView Kind, FName Target, FStringView Text)
    {
        TVector<FBound, 2> Bound;
        TSharedPtr<const FUIExpression> Expression;
        if (Kind != EView::For)
        {
            const bool bWritten = Kind == EView::Text && Target.IsNone();
            Expression = FindExpression(Element, Text, bWritten ? FUIExpression::EForm::Text : FUIExpression::EForm::Value);
            if (!Expression || !ResolveAll(Element, *Model, *Expression, Bound))
            {
                return nullptr;
            }
        }
        if (FreeViews.IsEmpty())
        {
            FreeViews.Add(Views.Num());
            Views.Add(MakeUnique<FView>());
        }
        const int32 Index = FreeViews.Last();
        FreeViews.Pop();
        FView& View = *Views[Index];
        View.Element = &Element;
        View.Kind = Kind;
        View.Target = Target;
        View.Model = Model;
        View.Expression = Move(Expression);
        View.Bound = Move(Bound);
        WatchAll(Index);
        Element.bHasBinding = true;
        Nodes[&Element].Views.Add(Index);
        Queue(Index);
        return &View;
    }

    void FUIModels::FreeView(int32 Index)
    {
        FView& View = *Views[Index];
        View.Element = nullptr;
        ++View.Serial;
        View.bQueued = View.bShown = false;
        View.Model.Reset();
        View.Expression.Reset();
        View.Bound.Reset();
        View.Value = FUIData();
        View.Rows.Reset();
        FreeViews.Add(Index);
    }

    void FUIModels::AddHandler(FUIElement& Element, const TSharedPtr<FUIModel>& Model, FName Event, FStringView Text, bool bCapture)
    {
        const TSharedPtr<const FUIExpression> Expression = FindExpression(Element, Text, FUIExpression::EForm::Commands);
        TSharedPtr<FHandler> Handler = MakeShared<FHandler>();
        if (!Expression || !ResolveAll(Element, *Model, *Expression, Handler->Bound))
        {
            return;
        }
        Handler->Model = Model;
        Handler->Expression = Expression;
        KeepHandler(Element, Handler);
        // The handler may take its own element away.
        std::ignore = Context.Listen(Element, UIEvents::Find(*Event), [&Context = Context, Handler](FUIElementEvent& Sent)
        {
            FScope Scope(Context, *Handler->Model, Handler->Bound, &Sent);
            FUIData Unused;
            Handler->Expression->Evaluate(Scope, Unused);
        }, bCapture, Event);
    }

    void FUIModels::KeepHandler(FUIElement& Element, const TSharedPtr<FHandler>& Handler)
    {
        const auto IsOfRow = [](const FBound& Place) { return Algo::AnyOf(Place.Steps, [](const FUIPathStep& Step) { return Step.Row != 0; }); };
        if (Algo::AnyOf(Handler->Bound, IsOfRow))
        {
            Element.bHasBinding = true;
            Nodes[&Element].Handlers.Add(Handler);
        }
    }

    void FUIModels::AddWriter(FUIElement& Element, const TSharedPtr<FUIModel>& Model, const FView& View)
    {
        if (!View.Expression->IsVariable())
        {
            return;
        }
        const bool bChecked = View.Kind == EView::Checked;
        const EUIEvent Event = Element.Is(Context.Resources.Names.TabSet) ? EUIEvent::TabChange : EUIEvent::Change;
        TSharedPtr<FHandler> Handler = MakeShared<FHandler>();
        Handler->Model = Model;
        Handler->Bound = View.Bound;
        KeepHandler(Element, Handler);
        std::ignore = Context.Listen(Element, Event, [&Context = Context, Handler, bChecked, Handle = Element.Handle](FUIElementEvent& Sent)
        {
            if (!Sent.Target || Sent.Target->Handle != Handle)
            {
                return;
            }
            FScope Scope(Context, *Handler->Model, Handler->Bound, &Sent);
            FUIData Now;
            Scope.Read(0, {}, Now);
            const bool bSwitch = bChecked && !Now.IsText();
            Scope.Write(0, {}, bSwitch ? FUIData(Sent.Target->FindAttribute(Context.Resources.Names.Checked) != nullptr) : FUIData(Sent.Text));
        });
    }

    bool FUIModels::AddRows(FUIElement& Element, const TSharedPtr<FUIModel>& Model, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner, FStringView Text)
    {
        FStringView Names;
        FStringView List = Text;
        if (const int32 Colon = Text.Find(':'); Colon >= 0)
        {
            Names = Text.Left(Colon).TrimStartAndEnd();
            List = Text.Mid(Colon + 1);
        }
        const int32 Comma = Names.Find(',');
        const FStringView Item = Comma < 0 ? Names : Names.Left(Comma).TrimStartAndEnd();
        const FStringView Index = Comma < 0 ? FStringView() : Names.Mid(Comma + 1).TrimStartAndEnd();

        const TSharedPtr<const FUIExpression> Expression = FindExpression(Element, List, FUIExpression::EForm::Value);
        TVector<FBound, 2> Bound;
        if (!Expression || !ResolveAll(Element, *Model, *Expression, Bound))
        {
            return false;
        }
        if (!Expression->IsVariable() || Bound[0].Variable < 0 || Algo::AnyOf(Bound[0].Steps, [](const FUIPathStep& Step) { return Step.Index == FUIPathStep::kComputed; }))
        {
            Warn(Element, Format("'{}' is not a list that rows can be made from", List.TrimStartAndEnd()));
            return false;
        }
        FView* View = AddView(Element, Model, EView::For, FName(), {});
        View->Rows = MakeUnique<FRows>();
        View->Rows->Node = &Node;
        View->Rows->Owner = Owner;
        View->Rows->Item = FName(Item.IsEmpty() ? FStringView("it") : Item);
        View->Rows->Index = FName(Index.IsEmpty() ? FStringView("it_index") : Index);
        View->Rows->List = Move(Bound[0]);
        if (const FString* Key = Node.FindAttribute(Context.Resources.Names.DataKey))
        {
            // The names of a row mean something to the key for as long as it is looked up.
            NameRow(Element, *View->Rows, 0, kEveryRow);
            const TSharedPtr<const FUIExpression> Told = FindExpression(Element, *Key, FUIExpression::EForm::Value);
            if (Told && ResolveAll(Element, *Model, *Told, View->Rows->KeyBound))
            {
                View->Rows->Key = Told;
            }
            Nodes[&Element].Aliases.Reset();
        }
        if (Node.FindAttribute(Context.Resources.Names.DataVirtual))
        {
            for (uint64* Handle : { &View->Rows->Above, &View->Rows->Below })
            {
                FUIElement* Spacer = Context.Create(Context.Resources.Names.Spacer);
                Element.Parent->InsertChild(Spacer, &Element);
                *Handle = Spacer->Handle;
                Spacer->StandsFor = 0;
                Spacer->SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::None)));
                Spacer->SetProperty("flex", "none");
                Spacer->SetProperty("width", "100%");
                Spacer->SetProperty("grid-column", "1 / -1");
            }
            Windows.Add({ Nodes[&Element].Views.Last(), View->Serial });
        }
        WatchAll(Nodes[&Element].Views.Last());
        return true;
    }

    void FUIModels::UpdateRows(FView& View)
    {
        FRows& Rows = *View.Rows;
        const int32 Wanted = View.Model->Num(Rows.List.Variable, Rows.List.Steps);
        if (!Rows.Below)
        {
            ShowRows(View, 0, Wanted);
            return;
        }
        // Enough of them to measure, and the rest follows once it is known where they are.
        const int32 Num = Math::Min(Math::Max(Rows.Shown.Num(), kFirstRows), Wanted);
        const int32 First = Math::Min(Rows.First, Wanted - Num);
        ShowRows(View, First, First + Num);
    }

    void FUIModels::ShowRows(FView& View, int32 First, int32 End)
    {
        FRows& Rows = *View.Rows;
        TVector<FRow> Old = Move(Rows.Shown);
        TVector<bool> Taken;
        Taken.SetNum(Old.Num());
        THashMap<FString, int32> Places;
        if (Rows.Key)
        {
            for (int32 Index = 0; Index < Old.Num(); ++Index)
            {
                Places.FindOrAdd(Old[Index].Key) = Index;
            }
        }

        TVector<int32> From;
        THashSet<FString> Keys;
        Rows.Shown.Reset();
        for (int32 Index = First; Index < End; ++Index)
        {
            FRow& Row = Rows.Shown.AddDefaultedGetRef();
            int32 Place = Index - Rows.First;
            if (Rows.Key)
            {
                Row.Key = KeyOf(View, Index);
                const int32* Known = Places.Find(Row.Key);
                Place = Known ? *Known : -1;
                if (Keys.Contains(Row.Key) && !Rows.bWarned)
                {
                    Rows.bWarned = true;
                    Warn(*View.Element, Format("Two rows have the same data-key '{}'", Row.Key));
                }
                Keys.Add(Row.Key);
            }
            const bool bKnown = Old.IsValidIndex(Place) && !Taken[Place];
            From.Add(bKnown ? Place : -1);
            if (bKnown)
            {
                Taken[Place] = true;
                Row.Element = Old[Place].Element;
                Row.Id = Old[Place].Id;
            }
        }

        FUIElement* Next = Rows.Below ? Context.Resolve(Rows.Below) : nullptr;
        Next = Next ? Next : View.Element;
        for (int32 Index = Old.Num() - 1; Index >= 0; --Index)
        {
            FUIElement* Row = Context.Resolve(Old[Index].Element);
            if (Row && Taken[Index])
            {
                Next = Row;
            }
            else if (Row)
            {
                Context.Destroy(*Row);
            }
        }

        for (int32 Index = First; Index < End; ++Index)
        {
            FRow& Row = Rows.Shown[Index - First];
            const int32 Place = From[Index - First];
            if (Place < 0)
            {
                Row.Id = Rows.Key ? ++LastRowId : 0;
                BuildingRows = &Rows;
                BuildingRow = Index;
                BuildingId = Row.Id;
                const FUIElement* Made = Context.Build(*View.Element->Parent, *Rows.Node, Rows.Owner, Next);
                BuildingRows = nullptr;
                Row.Element = Made ? Made->Handle : 0;
                continue;
            }
            FUIElement* Element = Context.Resolve(Row.Element);
            if (!Element)
            {
                continue;
            }
            if (Element == Next)
            {
                Next = Element->Next;
            }
            else
            {
                Context.Move(*Element, *Element->Parent, Next);
            }
            if (Place + Rows.First != Index)
            {
                PointRowAt(*Element, Row.Id, Index);
            }
        }
        Rows.First = First;
    }

    FString FUIModels::KeyOf(FView& View, int32 Row)
    {
        FRows& Rows = *View.Rows;
        for (FBound& Place : Rows.KeyBound)
        {
            Place.PointAt(kEveryRow, Row);
        }
        FScope Scope(Context, *View.Model, Rows.KeyBound);
        FUIData Key;
        Rows.Key->Evaluate(Scope, Key);
        return Key.AsText();
    }

    void FUIModels::NameRow(FUIElement& Element, const FRows& Rows, int32 Row, uint32 Id)
    {
        Element.bHasBinding = true;
        FNode& Entry = Nodes[&Element];
        FBound Item = Rows.List;
        Item.Steps.Add({ FName(), Row, Id });
        Entry.Aliases.Add({ Rows.Item, Move(Item) });
        FBound Index;
        Index.Variable = FBound::kNumber;
        Index.Steps.Add({ FName(), Row, Id });
        Entry.Aliases.Add({ Rows.Index, Move(Index) });
    }

    void FUIModels::PointRowAt(FUIElement& Element, uint32 Id, int32 Row)
    {
        const auto PointAll = [&](TVector<FBound, 2>& Bound)
        {
            bool bMoved = false;
            for (FBound& Place : Bound)
            {
                bMoved |= Place.PointAt(Id, Row);
            }
            return bMoved;
        };
        Element.ForEachBelow([&](FUIElement& Below)
        {
            FNode* Node = Below.bHasBinding ? Nodes.Find(&Below) : nullptr;
            if (!Node)
            {
                return;
            }
            for (FAlias& Alias : Node->Aliases)
            {
                Alias.Means.PointAt(Id, Row);
            }
            for (const TSharedPtr<FHandler>& Handler : Node->Handlers)
            {
                PointAll(Handler->Bound);
            }
            for (const int32 Index : Node->Views)
            {
                FView& View = *Views[Index];
                bool bMoved = PointAll(View.Bound);
                if (View.Rows)
                {
                    bMoved |= View.Rows->List.PointAt(Id, Row);
                    PointAll(View.Rows->KeyBound);
                }
                if (!bMoved)
                {
                    continue;
                }
                // Those that watched the old place are dropped with the old serial.
                const uint32 Before = View.Serial++;
                for (TPair<int32, uint32>& Window : Windows)
                {
                    Window.Value = Window.Key == Index && Window.Value == Before ? View.Serial : Window.Value;
                }
                WatchAll(Index);
                View.bQueued = false;
                Queue(Index);
            }
        });
    }

    bool FUIModels::MeasureRows(const FView& View, int32& OutAcross, float& OutPitch, float& OutTop) const
    {
        const FRows& Rows = *View.Rows;
        const FUIElement* Top = Rows.Shown.IsEmpty() ? nullptr : Context.Resolve(Rows.Shown[0].Element);
        const FUIElement* Last = Top ? Context.Resolve(Rows.Shown.Last().Element) : nullptr;
        if (!Last)
        {
            return false;
        }
        const auto IsLevel = [Top](const FUIElement* Row) { return Row && Math::Abs(Row->Absolute.y - Top->Absolute.y) < 0.5f; };
        OutAcross = 1;
        while (OutAcross < Rows.Shown.Num() && IsLevel(Context.Resolve(Rows.Shown[OutAcross].Element)))
        {
            ++OutAcross;
        }
        const int32 Lines = (Rows.Shown.Num() + OutAcross - 1) / OutAcross;
        OutPitch = Lines > 1 ? (Last->Absolute.y - Top->Absolute.y) / float(Lines - 1) : Top->Box.MarginSize().y;
        OutTop = Top->Absolute.y - Top->Box.Margin[UITop] - float(Rows.First / OutAcross) * OutPitch;
        return OutPitch >= 1.0f;
    }

    bool FUIModels::MoveWindow(FView& View)
    {
        FRows& Rows = *View.Rows;
        FUIElement* Above = Context.Resolve(Rows.Above);
        FUIElement* Below = Context.Resolve(Rows.Below);
        const int32 Total = View.Model->Num(Rows.List.Variable, Rows.List.Steps);
        int32 Across;
        float Pitch;
        float Top;
        if (!Above || !Below || !View.Element->Document->bVisible || Rows.End() > Total || !MeasureRows(View, Across, Pitch, Top))
        {
            return false;
        }

        const FUIElement* Outer = View.Element->Parent;
        while (Outer && !Outer->Style.Box.ClipsY())
        {
            Outer = Outer->Parent;
        }
        const float ShownTop = Outer ? Outer->Absolute.y + Outer->Box.Border[UITop] : 0.0f;
        const float ShownHeight = Outer ? Outer->ClientSize().y : Context.Size.y;
        const int32 Lines = (Total + Across - 1) / Across;
        const auto LineAt = [&](float Y) { return Math::Clamp(int32(Math::Floor((Y - Top) / Pitch)), 0, Lines - 1); };
        const int32 FirstSeen = LineAt(ShownTop);
        const int32 EndSeen = LineAt(ShownTop + ShownHeight) + 1;
        const int32 Spare = Math::Max(kFewestSpareLines, (EndSeen - FirstSeen) / 2);

        int32 First = Rows.First;
        int32 End = Rows.End();
        const bool bHoldsSeen = First <= Math::Max(FirstSeen - 1, 0) * Across && End >= Math::Min((EndSeen + 1) * Across, Total);
        if (!bHoldsSeen || First % Across != 0 || End - First > (EndSeen - FirstSeen + 4 * Spare) * Across)
        {
            First = Math::Max(FirstSeen - Spare, 0) * Across;
            End = Math::Min((EndSeen + Spare) * Across, Total);
        }

        const FUIElement& Parent = *View.Element->Parent;
        const float Gap = Parent.Style.Box.ArrangesItems() ? Parent.Style.Box.RowGap.Resolve(Parent.ClientSize().y) : 0.0f;
        bool bChanged = First != Rows.First || End != Rows.End();
        const auto Fill = [&](FUIElement& Spacer, int32 NumLines, int32 NumRows)
        {
            const float Height = NumLines > 0 ? Math::Max(float(NumLines) * Pitch - Gap, 0.0f) : 0.0f;
            const bool bShown = Spacer.Style.Box.Display != EUIDisplay::None;
            if (Spacer.StandsFor == NumRows && bShown == (NumLines > 0) && Math::Abs(Spacer.Box.Content.y * float(bShown) - Height) < 0.5f)
            {
                return;
            }
            bChanged = true;
            Spacer.StandsFor = NumRows;
            Spacer.SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(NumLines > 0 ? EUIDisplay::Block : EUIDisplay::None)));
            Spacer.SetProperty(EUIProp::Height, FUIValue::MakeNumber(Height, EUIUnit::Px));
        };
        Fill(*Above, First / Across, First);
        Fill(*Below, Lines - (End + Across - 1) / Across, Total - End);
        if (First != Rows.First || End != Rows.End())
        {
            ShowRows(View, First, End);
        }
        return bChanged;
    }

    bool FUIModels::MoveWindows()
    {
        bool bMoved = false;
        for (int32 Index = 0; Index < Windows.Num();)
        {
            FView& View = *Views[Windows[Index].Key];
            if (View.Serial != Windows[Index].Value || !View.Element)
            {
                Windows.RemoveAtSwap(Index);
                continue;
            }
            bMoved |= MoveWindow(View);
            ++Index;
        }
        return bMoved;
    }

    FUIElement* FUIModels::FindRow(FUIElement& List, int32 Row)
    {
        const auto IsWanted = [&](const TUniquePtr<FView>& View) { return View->Element && View->Kind == EView::For && View->Element->Parent == &List; };
        const auto Found = Algo::FindIf(Views, IsWanted);
        if (Found == Views.end() || Row < 0)
        {
            return nullptr;
        }
        FView& View = **Found;
        const FRows& Rows = *View.Rows;
        if (Row >= Rows.First && Row < Rows.End())
        {
            return Context.Resolve(Rows.Shown[Row - Rows.First].Element);
        }
        int32 Across;
        float Pitch;
        float Top;
        FUIElement* Outer = &List;
        while (Outer && Outer->Style.Box.OverflowY < EUIOverflow::Auto)
        {
            Outer = Outer->Parent;
        }
        if (Outer && Row < View.Model->Num(Rows.List.Variable, Rows.List.Steps) && MeasureRows(View, Across, Pitch, Top))
        {
            Outer->ScrollTo(FVector2(Outer->ScrollOffset.x, Outer->ScrollOffset.y + Top + float(Row / Across) * Pitch - Outer->Absolute.y - Outer->Box.Border[UITop]));
        }
        return nullptr;
    }

    bool FUIModels::Attach(FUIElement& Element, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner)
    {
        const FUINames& Names = Context.Resources.Names;
        const bool bRow = BuildingRows && BuildingRows->Node == &Node;
        if (bRow)
        {
            NameRow(Element, *BuildingRows, BuildingRow, BuildingId);
            BuildingRows = nullptr;
        }
        const FString* Rows = bRow ? nullptr : Node.FindAttribute(Names.DataFor);
        if (const FString* Written = Node.FindAttribute(Names.DataModel); Written && !Rows)
        {
            const FName Name(*Written);
            if (TSharedPtr<FUIModel> Found = Find(Name, Element.Document))
            {
                Element.bHasBinding = true;
                Nodes[&Element].Model = Move(Found);
            }
            else
            {
                Element.Report(true, Format("There is no data model '{}' for {}", Name, Element.Document->Path));
            }
        }

        const TSharedPtr<FUIModel> Model = ModelOf(Element);
        if (Rows)
        {
            Element.SetProperty(EUIProp::Display, FUIValue::MakeKeyword(int32(EUIDisplay::None)));
            if (Model)
            {
                AddRows(Element, Model, Node, Owner, *Rows);
            }
            return false;
        }
        if (Model)
        {
            // What a control writes back has to be in the model before any command that looks at it.
            for (const bool bTwoWay : { true, false })
            {
                for (const FUIAttribute& Entry : Node.Attributes)
                {
                    const FStringView Name = *Entry.Name;
                    if (StartsWithIgnoreCase(Name, kBindingPrefix) && bTwoWay == (EqualsIgnoreCase(Name, "data-value") || EqualsIgnoreCase(Name, "data-checked")))
                    {
                        AttachAttribute(Element, Model, Name.Mid(kBindingPrefix.Len()), Entry.Value);
                    }
                }
            }
            for (const FUIAttribute& Entry : Node.Attributes)
            {
                FStringView Name = *Entry.Name;
                if (!StartsWithIgnoreCase(Name, kListenerPrefix))
                {
                    continue;
                }
                Name = Name.Mid(kListenerPrefix.Len());
                const FStringView Plain = Name.Left(Math::Max(Name.Len() - kCaptureSuffix.Len(), 0));
                const bool bCapture = EqualsIgnoreCase(Name.Mid(Plain.Len()), kCaptureSuffix);
                const FStringView Event = bCapture ? Plain : Name;
                if (const EUIEvent Known = UIEvents::Find(Event); Known != EUIEvent::None && Known != EUIEvent::Custom)
                {
                    AddHandler(Element, Model, FName(Event), Entry.Value, bCapture);
                }
            }
        }
        return true;
    }

    void FUIModels::AttachAttribute(FUIElement& Element, const TSharedPtr<FUIModel>& Model, FStringView Kind, FStringView Text)
    {
        const int32 Dash = Kind.Find('-');
        const FName Target = Dash < 0 ? FName() : FName(Kind.Mid(Dash + 1));
        const auto Is = [Base = Dash < 0 ? Kind : Kind.Left(Dash)](FStringView Name) { return EqualsIgnoreCase(Base, Name); };
        if (Target.IsNone())
        {
            if (Is("if"))
            {
                AddView(Element, Model, EView::If, FName(), Text);
            }
            else if (Is("visible"))
            {
                AddView(Element, Model, EView::Visible, FName(), Text);
            }
            else if (Is("rml"))
            {
                AddView(Element, Model, EView::Markup, FName(), Text);
            }
            else if (Is("text"))
            {
                FUIElement* Inside = Context.Create(FName());
                Inside->bText = true;
                Inside->bMatchDirty = Inside->bComputeDirty = Inside->bBelowStyleDirty = false;
                Element.InsertChild(Inside);
                AddView(*Inside, Model, EView::Text, Context.Resources.Names.Value, Text);
            }
            else if (Is("value") || Is("checked"))
            {
                if (const FView* View = AddView(Element, Model, Is("value") ? EView::Value : EView::Checked, FName(), Text))
                {
                    AddWriter(Element, Model, *View);
                }
            }
            return;
        }
        if (Is("event"))
        {
            AddHandler(Element, Model, Target, Text);
        }
        else if (Is("class"))
        {
            AddView(Element, Model, EView::Class, Target, Text);
        }
        else if (Is("style"))
        {
            AddView(Element, Model, EView::Style, Target, Text);
        }
        else if (Is("attr"))
        {
            AddView(Element, Model, EView::Attribute, Target, Text);
        }
        else if (Is("attrif"))
        {
            AddView(Element, Model, EView::AttributeIf, Target, Text);
        }
        else if (Is("alias"))
        {
            const TSharedPtr<const FUIExpression> Expression = FindExpression(Element, Text, FUIExpression::EForm::Value);
            TVector<FBound, 2> Bound;
            if (Expression && Expression->IsVariable() && ResolveAll(Element, *Model, *Expression, Bound))
            {
                Element.bHasBinding = true;
                Nodes[&Element].Aliases.Add({ Target, Move(Bound[0]) });
            }
        }
    }

    void FUIModels::AttachText(FUIElement& Element)
    {
        if (const TSharedPtr<FUIModel> Model = ModelOf(Element))
        {
            AddView(Element, Model, EView::Text, FName(), FString(Element.Text));
        }
    }

    void FUIModels::Detach(FUIElement& Element)
    {
        if (const FNode* Node = Nodes.Find(&Element))
        {
            for (const int32 View : Node->Views)
            {
                FreeView(View);
            }
            Nodes.Remove(&Element);
        }
        Element.bHasBinding = false;
    }

    void FUIModels::Apply(FView& View, FUIData Value)
    {
        FUIElement& Element = *View.Element;
        const auto Toggle = [&Element, bOn = Value.AsBool()](EUIProp Prop, int32 Off)
        {
            if (bOn)
            {
                Element.RemoveProperty(Prop);
            }
            else
            {
                Element.SetProperty(Prop, FUIValue::MakeKeyword(Off));
            }
        };
        const auto SetAttributeText = [&Element](FName Name, const FString& Text)
        {
            const FString* Now = Element.FindAttribute(Name);
            if (!Now || *Now != Text)
            {
                Element.SetAttribute(Name, Text);
            }
        };
        const auto SetFlag = [&Element](FName Name, bool bOn)
        {
            if ((Element.FindAttribute(Name) != nullptr) != bOn)
            {
                bOn ? Element.SetAttribute(Name, {}) : Element.RemoveAttribute(Name);
            }
        };

        switch (View.Kind)
        {
        case EView::If:
            Toggle(EUIProp::Display, int32(EUIDisplay::None));
            return;
        case EView::Visible:
            Toggle(EUIProp::Visibility, kHiddenKeyword);
            return;
        case EView::Class:
            if (Element.HasClass(View.Target) != Value.AsBool())
            {
                Element.SetClass(View.Target, Value.AsBool());
            }
            return;
        case EView::Attribute:
            SetAttributeText(View.Target, Value.AsText());
            return;
        case EView::AttributeIf:
            SetFlag(View.Target, Value.AsBool());
            return;
        case EView::Checked:
        {
            const FUINames& Names = Context.Resources.Names;
            SetFlag(Names.Checked, Value.IsText() ? !Value.Text.IsEmpty() && Element.Attribute(Names.Value) == Value.Text : Value.AsBool());
            return;
        }
        case EView::Value:
        {
            const bool bControl = Element.Control && Element.Control->HasValue();
            const FString Now = bControl ? Element.Control->GetValue() : FString(Element.Attribute(Context.Resources.Names.Value));
            // A number that is half typed, such as 1., must not be rewritten under the cursor.
            const bool bSameNumber = !Value.IsText() && (!Now.IsEmpty() || Context.GetFocused() == &Element) && FUIData(FStringView(Now)).AsNumber() == Value.AsNumber();
            const FString Wanted = Value.AsText();
            if (!bSameNumber && Now != Wanted)
            {
                bControl ? Element.Control->SetValue(Wanted) : Element.SetAttribute(Context.Resources.Names.Value, Wanted);
            }
            return;
        }
        default:
            break;
        }

        if (View.bShown && View.Value == Value)
        {
            return;
        }
        View.bShown = true;
        View.Value = Move(Value);
        if (View.Kind == EView::Text)
        {
            Element.SetText(View.Value.AsText());
        }
        else if (View.Kind == EView::Markup)
        {
            // The new markup may contain this very view when an element is filled from itself.
            Element.SetInnerMarkup(View.Value.AsText());
        }
        else if (!Element.SetProperty(*View.Target, View.Value.AsText()))
        {
            Warn(Element, Format("'{}' is not a value for '{}'", View.Value.AsText(), View.Target), true);
        }
    }

    void FUIModels::Warn(const FUIElement& Element, FString Message, bool bAboutData) const
    {
        Element.Report(false, Format("{} (in {} of {})", Message, Element.bText ? FString("text") : UIMarkup::LowerName(Element.Tag), Element.Document->Path), bAboutData);
    }
}
