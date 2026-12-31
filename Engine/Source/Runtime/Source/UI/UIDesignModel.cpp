#include "UI/UIDesignModel.h"

#include "UI/Core/UIBindings.h"

namespace Lumina
{
    void RecordFiredCommand(TVector<FString>& Out, FStringView Name, TSpan<const FUIData> Arguments)
    {
        constexpr int32 kMostRecorded = 64;
        if (Out.Num() >= kMostRecorded)
        {
            return;
        }
        FString& Call = Out.EmplaceGetRef(Name);
        Call.AppendChar('(');
        for (const FUIData& Argument : Arguments)
        {
            if (&Argument != Arguments.GetData())
            {
                Call += ", ";
            }
            Argument.AppendTo(Call);
        }
        Call.AppendChar(')');
    }

    void SetDesignRows(FUIValueModel& Model, int32 List, const TVector<TVector<FString>>& Rows)
    {
        Model.ResizeList(List, Rows.Num());
        for (int32 Row = 0; Row < Rows.Num(); ++Row)
        {
            for (int32 Column = 0; Column < Rows[Row].Num(); ++Column)
            {
                Model.SetCell(List, Row, Column, Rows[Row][Column]);
            }
        }
        Model.TouchList(List);
    }

    TSharedPtr<FUIValueModel> MakeDesignModel(const FUIDesignModel& Design)
    {
        TSharedPtr<FUIValueModel> Model = MakeShared<FUIValueModel>(FName(Design.Name));
        for (const FUIDesignScalar& Scalar : Design.Scalars)
        {
            Model->SetText(Model->AddValue(FName(Scalar.Name), Scalar.Type), Scalar.Value);
        }
        for (const FUIDesignList& List : Design.Lists)
        {
            const int32 Index = Model->AddList(FName(List.Name));
            for (const FString& Member : List.Members)
            {
                std::ignore = Model->AddListMember(Index, FName(Member));
            }
            SetDesignRows(*Model, Index, List.Rows);
        }
        for (const FUIDesignCommand& Command : Design.Commands)
        {
            std::ignore = Model->AddCommand(FName(Command.Name));
        }
        return Model;
    }
}
