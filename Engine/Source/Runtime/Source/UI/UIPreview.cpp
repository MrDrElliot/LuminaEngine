#include "UI/UIPreview.h"

#include "Containers/Algorithm.h"
#include "UI/UIScreen.h"
#include "UI/UIStructModel.h"

namespace Lumina
{
    FUIPreview::FUIPreview()
    {
        const FUIPageLock Pages;
        if (FUIManager* Manager = FUIManager::TryGet())
        {
            FUIScreen* Made = Manager->CreateScreen(nullptr);
            Made->bMadeUpData = true;
            Screen = Made->Id;
            FScopeLock Drawing(Manager->DrawLock);
            Manager->Previews.Add(this);
        }
    }

    FUIPreview::~FUIPreview()
    {
        const FUIPageLock Pages;
        if (FUIManager* Manager = FUIManager::TryGet())
        {
            Manager->DestroyScreen(Screen);
            FScopeLock Drawing(Manager->DrawLock);
            Manager->Previews.Remove(this);
        }
    }

    void FUIPreview::SetTarget(RHI::FTextureH InTarget, FUIntVector2 InSize)
    {
        const FUIPageLock Pages;
        if (FUIManager* Manager = FUIManager::TryGet(); Manager && (Target != InTarget || Size != InSize))
        {
            FScopeLock Drawing(Manager->DrawLock);
            Target = InTarget;
            Size = InSize;
            if (FUIScreen* Found = Manager->FindScreen(Screen))
            {
                Found->bNeedsDraw = true;
            }
        }
    }

    void FUIPreview::SetScale(float InScale)
    {
        constexpr float kLeastScale = 0.1f;
        Scale = Math::Max(kLeastScale, InScale);
    }

    void FUIPreview::SetModels(const TVector<FUIDesignModel>& Designs)
    {
        ClearPage();
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        if (!Found)
        {
            return;
        }
        for (const TSharedPtr<FUIValueModel>& Model : Models)
        {
            Found->Context.Models->Remove(*Model);
        }
        Models.Reset();
        for (const TSharedPtr<FUIStructModel>& Model : Structs)
        {
            Model->Release();
            Found->Context.Models->Remove(*Model);
        }
        Structs.Reset();
        for (const FUIDesignModel& Design : Designs)
        {
            const TSharedPtr<FUIValueModel> Model = MakeDesignModel(Design);
            Model->OnCommand = [this, &Named = *Model](int32 Command, TSpan<const FUIData> Arguments)
            {
                RecordFiredCommand(Fired, *Named.GetCommandName(Command), Arguments);
            };
            if (Found->Context.Models->Add(Model))
            {
                Models.Add(Model);
            }
        }
    }

    TSharedPtr<FUIStructModel> FUIPreview::AddStruct(FStringView Name, CStruct& Type, void* Data)
    {
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        TSharedPtr<FUIStructModel> Model = Found ? MakeShared<FUIStructModel>(FName(Name), Type, Data) : nullptr;
        if (!Model || !Found->Context.Models->Add(Model))
        {
            return nullptr;
        }
        Structs.Add(Model);
        return Model;
    }

    void FUIPreview::Poll()
    {
        for (const TSharedPtr<FUIStructModel>& Model : Structs)
        {
            Model->Poll();
        }
    }

    FUIValueModel* FUIPreview::FindModel(FStringView Name) const
    {
        const TSharedPtr<FUIValueModel>* Found = Algo::FindIf(Models, [Wanted = FName(Name)](const TSharedPtr<FUIValueModel>& Model) { return Model->GetName() == Wanted; });
        return Found != Models.end() ? Found->Get() : nullptr;
    }

    bool FUIPreview::ShowPage(FStringView Markup, FStringView Path, TVector<FUIDiagnostic>& OutProblems, TSpan<const FUIUnsavedSheet> Unsaved)
    {
        ClearPage();
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        if (!Found)
        {
            return false;
        }
        // The sheets it uses may be open in another tab and just saved.
        Found->Context.Resources.ForgetFiles();
        TVector<TSharedPtr<const FUIStyleSheet>> Sheets;
        for (const FUIUnsavedSheet& Sheet : Unsaved)
        {
            Sheets.Add(FUIStyleSheet::Parse(Sheet.Text, FName(Sheet.Path), OutProblems));
        }
        FUIDocument* Loaded = Found->LoadMarkup(Markup, FName(Path), &OutProblems, Sheets);
        if (!Loaded)
        {
            return false;
        }
        Page = Loaded->Root->Handle;
        Found->Context.Show(*Loaded);
        Found->Context.UpdateDocument(*Loaded);
        for (FUIDiagnostic& Problem : Found->Context.Problems)
        {
            OutProblems.Add(Move(Problem));
        }
        Found->Context.Problems.Reset();
        OutProblems.RemoveAll([](const FUIDiagnostic& Problem) { return Problem.bAboutData; });
        return true;
    }

    void FUIPreview::ClearPage()
    {
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        if (FUIDocument* Loaded = Found ? Found->Context.ResolveDocument(Page) : nullptr)
        {
            Found->Context.Unload(*Loaded);
        }
        Page = 0;
    }

    void FUIPreview::SetValue(FStringView Model, FStringView Variable, FStringView Text)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = FindModel(Model);
        const int32 Index = Found ? Found->FindVariable(FName(Variable)) : -1;
        if (Index >= 0)
        {
            Found->SetText(Index, Text);
            Found->TouchValue(Index);
        }
    }

    FString FUIPreview::GetValue(FStringView Model, FStringView Variable) const
    {
        const FUIPageLock Pages;
        const FUIValueModel* Found = FindModel(Model);
        return Found ? Found->GetText(Found->FindVariable(FName(Variable))) : FString();
    }

    void FUIPreview::SetRows(FStringView Model, FStringView List, const TVector<TVector<FString>>& Rows)
    {
        const FUIPageLock Pages;
        FUIValueModel* Found = FindModel(Model);
        const int32 Index = Found ? Found->FindVariable(FName(List)) : -1;
        if (Index >= 0)
        {
            SetDesignRows(*Found, Index, Rows);
        }
    }

    void FUIPreview::TakeFired(TVector<FString>& Out)
    {
        const FUIPageLock Pages;
        const auto Take = [&](TVector<FString>& From)
        {
            for (FString& Command : From)
            {
                Out.Add(Move(Command));
            }
            From.Reset();
        };
        Take(Fired);
        for (const TSharedPtr<FUIStructModel>& Model : Structs)
        {
            Take(Model->Fired);
        }
    }

    void FUIPreview::MoveMouse(FVector2 Position, float Wheel, bool bLeft, bool bRight)
    {
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        if (!Found)
        {
            return;
        }
        Found->Context.MouseMove(Position);
        if (std::exchange(bLeftDown, bLeft) != bLeft)
        {
            Found->Context.MouseButton(0, bLeft);
        }
        if (std::exchange(bRightDown, bRight) != bRight)
        {
            Found->Context.MouseButton(1, bRight);
        }
        if (Wheel != 0.0f)
        {
            // Turning the wheel away scrolls up.
            Found->Context.MouseWheel(FVector2(0.0f, -Wheel));
        }
    }

    void FUIPreview::LeaveMouse()
    {
        const FUIPageLock Pages;
        if (FUIScreen* Found = Pages.FindScreen(Screen))
        {
            Found->Context.MouseLeave();
        }
        bLeftDown = bRightDown = false;
    }
}
