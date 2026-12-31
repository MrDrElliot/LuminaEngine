#pragma once

#include "UI/Core/UIContext.h"
#include "UI/Core/UIExpression.h"
#include "UI/Core/UIFunction.h"
#include "UI/UITypes.h"

namespace Lumina
{
    // Named values, lists and commands that pages read from and write to.
    class RUNTIME_API FUIModel
    {
    public:

        explicit FUIModel(FName InName) : Name(InName) {}
        virtual ~FUIModel() = default;
        FUIModel(const FUIModel&) = delete;
        FUIModel& operator=(const FUIModel&) = delete;

        // -1 when the name is taken or cannot be written in an expression.
        int32 AddVariable(FName Variable);
        int32 AddCommand(FName Command);
        NODISCARD int32 FindVariable(FName Variable) const;
        NODISCARD int32 FindCommand(FName Command) const;
        NODISCARD FName GetName() const { return Name; }
        NODISCARD FName GetCommandName(int32 Command) const { return Commands[Command]; }
        NODISCARD int32 NumVariables() const { return Variables.Num(); }
        NODISCARD FName GetVariableName(int32 Variable) const { return Variables[Variable].Name; }
        NODISCARD TSpan<const FName> GetCommands() const { return Commands; }

        // Shows the variable again wherever a page uses it, or only what reads that row of a list.
        void Touch(int32 Variable);
        void TouchRow(int32 Variable, int32 Row);
        // For a list that only became longer or shorter.
        void TouchCount(int32 Variable);
        void TouchAll();

        // May run on several threads at once.
        virtual void Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const = 0;
        NODISCARD virtual int32 Num(int32 Variable, TSpan<const FUIPathStep> Path) const { return 0; }
        // What a value at the end of Path is made of, for tools that show whole models.
        virtual void ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const {}
        // Returns false when nothing was written.
        virtual bool Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value) { return false; }
        virtual void Run(int32 Command, TSpan<const FUIData> Arguments) {}

    private:

        friend class FUIModels;

        // Which part of a variable a view depends on, where a positive number is one row.
        static constexpr int32 kEverything = -1;
        static constexpr int32 kCount = -2;

        struct FReader
        {
            int32  View = 0;
            uint32 Serial = 0;
            int32  Part = kEverything;
        };

        struct FVariable
        {
            FName            Name;
            TVector<FReader> Readers;
            TVector<bool>    Rows;
            bool             bEverything = false;
            bool             bCount = false;
            bool             bTouched = false;
        };

        FName              Name;
        // The only page that can use it, or null for one that every page of the surface can.
        const FUIDocument* OnlyPage = nullptr;
        TVector<FVariable> Variables;
        TVector<FName>     Commands;
        bool               bTouched = false;
        // Set once it was taken off its surface, while something may still be holding it.
        bool               bClosed = false;
    };

    // A model that keeps its own values, filled in by scripts and by editor previews.
    class RUNTIME_API FUIValueModel final : public FUIModel
    {
    public:

        using FUIModel::FUIModel;

        int32 AddValue(FName Value, EUIVarType Type);
        int32 AddList(FName List);
        int32 AddListMember(int32 List, FName Member);

        // Neither of these shows before the value is touched.
        void SetNumber(int32 Value, double Number);
        void SetText(int32 Value, FStringView Text);
        NODISCARD FString GetText(int32 Value) const;
        NODISCARD EUIVarType GetType(int32 Value) const { return Slots[Value].Type; }
        void ResizeList(int32 List, int32 Rows);
        void SetCell(int32 List, int32 Row, int32 Column, FStringView Text);
        // Works out which rows differ from what is shown.
        void TouchList(int32 List);
        void TouchValue(int32 Value) { Touch(Value); }

        void Read(int32 Variable, TSpan<const FUIPathStep> Path, FUIData& Out) const override;
        NODISCARD int32 Num(int32 Variable, TSpan<const FUIPathStep> Path) const override;
        void ListMembers(int32 Variable, TSpan<const FUIPathStep> Path, TVector<FName>& Out) const override;
        bool Write(int32 Variable, TSpan<const FUIPathStep> Path, const FUIData& Value) override;
        void Run(int32 Command, TSpan<const FUIData> Arguments) override;

        TFunction<void(int32 Value, const FUIData& Written)>             OnWritten;
        TFunction<void(int32 Command, TSpan<const FUIData> Arguments)>   OnCommand;

    private:

        struct FList
        {
            TVector<FName>   Members;
            TVector<FString> Cells;
            // The cells as they were when the list was last touched.
            TVector<FString> Shown;
            int32            NumRows = 0;
            int32            NumShown = 0;
            bool             bResized = false;

            NODISCARD int32 Width() const { return Math::Max(Members.Num(), 1); }
        };

        struct FSlot
        {
            EUIVarType        Type = EUIVarType::String;
            FUIData           Value;
            TUniquePtr<FList> List;
        };

        NODISCARD FList* FindList(int32 Slot) const { return Slots.IsValidIndex(Slot) ? Slots[Slot].List.Get() : nullptr; }

        TVector<FSlot> Slots;
    };

    // One place where a page shows something from a model, the way a tool lists it.
    struct FUIReading
    {
        FString Attribute;
        FString Written;
        FString Shows;
    };

    // The data models of one surface and every place on its pages that uses them.
    class FUIModels
    {
    public:

        explicit FUIModels(FUIContext& InContext) : Context(InContext) {}

        // False when a model with that name is already there. One for a page alone goes with it, and is found before those for all pages.
        RUNTIME_API bool Add(TSharedPtr<FUIModel> Model, const FUIDocument* Page = nullptr);
        RUNTIME_API void Remove(FUIModel& Model);
        void RemoveModelsOf(const FUIDocument& Page);
        NODISCARD RUNTIME_API TSharedPtr<FUIModel> Find(FName Name, const FUIDocument* Page = nullptr) const;
        NODISCARD TSpan<const TSharedPtr<FUIModel>> GetModels() const { return Models; }
        // Takes the place of an earlier one with the same name, and an empty one takes it away.
        RUNTIME_API void AddFunction(FName Name, FUIFunction Function);

        NODISCARD bool IsDirty() const;
        void Update();
        // Brings long lists up to date with what can be seen of them, and returns whether that changed the page.
        bool MoveWindows();
        // Null for a row that does not exist, after scrolling to where it is going to be.
        FUIElement* FindRow(FUIElement& List, int32 Row);
        // Returns false when the element is only a pattern for rows, so its insides must not be built.
        bool Attach(FUIElement& Element, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner);
        void AttachText(FUIElement& Element);
        void Detach(FUIElement& Element);

        // The model an element reads from, or null.
        NODISCARD TSharedPtr<FUIModel> ModelOf(const FUIElement& Element) const;
        RUNTIME_API void Describe(const FUIElement& Element, TVector<FUIReading>& Out) const;
        // The names given to rows around an element, with what each of them stands for.
        RUNTIME_API void DescribeNames(const FUIElement& Element, TVector<TPair<FString, FString>>& Out) const;
        RUNTIME_API void ForEachReader(const FUIModel& Model, int32 Variable, TFunctionRef<void(FUIElement& Reader)> Function) const;
        // Works out an expression, or runs commands, as if they were written on the element.
        RUNTIME_API bool Evaluate(const FUIElement& Element, FStringView Text, bool bCommands, FUIData& Out, FString& OutProblem) const;

    private:

        enum class EView : uint8 { For, Text, Markup, Class, Attribute, AttributeIf, If, Visible, Style, Value, Checked };

        // A reference as it reads from one place on a page, with the names given to rows already followed.
        struct FBound
        {
            static constexpr int32 kMissing = -1;
            static constexpr int32 kNumber = -2;
            static constexpr int32 kEvent = -3;

            int32                   Variable = kMissing;
            TVector<FUIPathStep, 2> Steps;

            // Returns whether this is a reference to that row.
            bool PointAt(uint32 Id, int32 Row);
        };

        struct FAlias
        {
            FName  Name;
            FBound Means;
        };

        struct FRow
        {
            uint64  Element = 0;
            // Marks every reference to this row, so that all of them can follow it to another place.
            uint32  Id = 0;
            FString Key;
        };

        struct FRows
        {
            const FUIMarkupNode*        Node = nullptr;
            TSharedPtr<const FUIMarkup> Owner;
            FName                       Item;
            FName                       Index;
            FBound                      List;
            TVector<FRow>               Shown;
            // Which row of the list the first of them is.
            int32                       First = 0;
            // What tells rows apart when the list changes, where without one they are told apart by their place.
            TSharedPtr<const FUIExpression> Key;
            TVector<FBound, 2>          KeyBound;
            bool                        bWarned = false;
            // Only rows around what can be seen exist when these are there, which take up the room of all others.
            uint64                      Above = 0;
            uint64                      Below = 0;

            NODISCARD int32 End() const { return First + Shown.Num(); }
        };

        struct FView
        {
            FUIElement*                     Element = nullptr;
            uint32                          Serial = 1;
            EView                           Kind = EView::Text;
            bool                            bQueued = false;
            bool                            bShown = false;
            FName                           Target;
            TSharedPtr<FUIModel>            Model;
            TSharedPtr<const FUIExpression> Expression;
            TVector<FBound, 2>              Bound;
            FUIData                         Value;
            TUniquePtr<FRows>               Rows;
        };

        // What an element does to its model when something happens to it.
        struct FHandler
        {
            TSharedPtr<FUIModel>            Model;
            TSharedPtr<const FUIExpression> Expression;
            TVector<FBound, 2>              Bound;
        };

        struct FNode
        {
            TSharedPtr<FUIModel>             Model;
            TVector<FAlias, 2>               Aliases;
            TVector<int32, 4>                Views;
            // Only those inside of rows that can change places.
            TVector<TSharedPtr<FHandler>, 1> Handlers;
        };

        struct FScope;

        NODISCARD TSharedPtr<const FUIExpression> FindExpression(const FUIElement& Element, FStringView Text, FUIExpression::EForm Form);
        NODISCARD bool Resolve(const FUIElement& Element, const FUIModel& Model, const FUIExpression::FReference& Reference, FBound& Out) const;
        // Complains about every name that means nothing where the element is, unless somebody wants to hear about it instead.
        NODISCARD bool ResolveAll(const FUIElement& Element, const FUIModel& Model, const FUIExpression& Expression, TVector<FBound, 2>& Out, FString* OutProblem = nullptr) const;
        NODISCARD static FString SpellPlace(const FUIModel& Model, const FBound& Place);
        FView* AddView(FUIElement& Element, const TSharedPtr<FUIModel>& Model, EView Kind, FName Target, FStringView Text);
        void Watch(int32 View, const FBound& Bound, bool bCountOnly);
        void WatchAll(int32 View);
        void AddHandler(FUIElement& Element, const TSharedPtr<FUIModel>& Model, FName Event, FStringView Text, bool bCapture = false);
        void AddWriter(FUIElement& Element, const TSharedPtr<FUIModel>& Model, const FView& View);
        bool AddRows(FUIElement& Element, const TSharedPtr<FUIModel>& Model, const FUIMarkupNode& Node, const TSharedPtr<const FUIMarkup>& Owner, FStringView Text);
        void AttachAttribute(FUIElement& Element, const TSharedPtr<FUIModel>& Model, FStringView Kind, FStringView Text);
        void QueueTouched();
        void Queue(int32 View);
        void KeepHandler(FUIElement& Element, const TSharedPtr<FHandler>& Handler);
        void UpdateRows(FView& View);
        void ShowRows(FView& View, int32 First, int32 End);
        NODISCARD FString KeyOf(FView& View, int32 Row);
        void NameRow(FUIElement& Element, const FRows& Rows, int32 Row, uint32 Id);
        // Has everything inside of a row that changed places read from where it is now.
        void PointRowAt(FUIElement& Element, uint32 Id, int32 Row);
        bool MoveWindow(FView& View);
        NODISCARD bool MeasureRows(const FView& View, int32& OutAcross, float& OutPitch, float& OutTop) const;
        void Apply(FView& View, FUIData Value);
        void FreeView(int32 View);
        void Warn(const FUIElement& Element, FString Message, bool bAboutData = false) const;

        FUIContext&                          Context;
        TVector<TSharedPtr<FUIModel>>        Models;
        THashMap<const FUIElement*, FNode>   Nodes;
        TVector<TUniquePtr<FView>>           Views;
        TVector<int32>                       FreeViews;
        TVector<TPair<int32, uint32>>        Queued;
        // Lists of which only a part exists.
        TVector<TPair<int32, uint32>>        Windows;
        THashMap<FString, TSharedPtr<const FUIExpression>> Expressions[3];
        THashMap<FName, TSharedPtr<const FUIFunction>>     Functions;
        // The row being built, which takes the names its pattern gives to rows.
        const FRows*                         BuildingRows = nullptr;
        int32                                BuildingRow = 0;
        uint32                               BuildingId = 0;
        // The first one stands for any row while a key is worked out.
        static constexpr uint32              kEveryRow = 1;
        uint32                               LastRowId = kEveryRow;
    };
}
