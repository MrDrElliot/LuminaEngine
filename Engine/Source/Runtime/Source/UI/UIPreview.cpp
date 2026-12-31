#include "UI/UIPreview.h"

#include "UI/UIObjectModel.h"
#include "UI/UIScreen.h"

namespace Lumina
{
    FUIPreview::FUIPreview()
    {
        const FUIPageLock Pages;
        if (FUIManager* Manager = FUIManager::TryGet())
        {
            Screen = Manager->CreateScreen()->Id;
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
        for (const uint64 Model : Models)
        {
            Found->RemoveModel({ Model });
        }
        Models.Reset();
        for (const FUIDesignModel& Design : Designs)
        {
            const TSharedPtr<FUIValueModel> Model = MakeDesignModel(Design);
            Model->OnCommand = [this, &Named = *Model](int32 Command, TSpan<const FUIData> Arguments)
            {
                RecordFiredCommand(Fired, *Named.GetCommandName(Command), Arguments);
            };
            if (const SUIDataModel Added = Found->AddModel(Model); Added.Handle != 0)
            {
                Models.Add(Added.Handle);
            }
        }
    }

    TSharedPtr<FUIObjectModel> FUIPreview::AddObject(FStringView Name, CObject& Object)
    {
        const FUIPageLock Pages;
        FUIScreen* Found = Pages.FindScreen(Screen);
        TSharedPtr<FUIObjectModel> Model = Found ? MakeShared<FUIObjectModel>(FName(Name), Object, true) : nullptr;
        return Model && Found->AddObject(Model) ? Model : nullptr;
    }

    void FUIPreview::RemoveObject(FUIObjectModel& Model)
    {
        const FUIPageLock Pages;
        if (FUIScreen* Found = Pages.FindScreen(Screen))
        {
            Found->RemoveObject(Model);
        }
    }

    bool FUIPreview::ShowPage(FStringView Markup, FStringView Path, TVector<FUIDiagnostic>& OutProblems)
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
        FUIDocument* Loaded = Found->LoadMarkup(Markup, FName(Path), &OutProblems);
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
        for (const uint64 Handle : Models)
        {
            FUIValueModel* Found = Pages.Find(SUIDataModel{ Handle });
            const int32 Index = Found && Found->GetName() == FName(Model) ? Found->FindVariable(FName(Variable)) : -1;
            if (Index >= 0)
            {
                Found->SetText(Index, Text);
                Found->TouchValue(Index);
            }
        }
    }

    FString FUIPreview::GetValue(FStringView Model, FStringView Variable) const
    {
        const FUIPageLock Pages;
        for (const uint64 Handle : Models)
        {
            const FUIValueModel* Found = Pages.Find(SUIDataModel{ Handle });
            if (Found && Found->GetName() == FName(Model))
            {
                return Found->GetText(Found->FindVariable(FName(Variable)));
            }
        }
        return {};
    }

    void FUIPreview::SetRows(FStringView Model, FStringView List, const TVector<TVector<FString>>& Rows)
    {
        const FUIPageLock Pages;
        for (const uint64 Handle : Models)
        {
            FUIValueModel* Found = Pages.Find(SUIDataModel{ Handle });
            const int32 Index = Found && Found->GetName() == FName(Model) ? Found->FindVariable(FName(List)) : -1;
            if (Index >= 0)
            {
                SetDesignRows(*Found, Index, Rows);
            }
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
        if (const FUIScreen* Found = Pages.FindScreen(Screen))
        {
            for (const TSharedPtr<FUIObjectModel>& Object : Found->Objects)
            {
                Take(Object->Fired);
            }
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

    void FUIPreview::GatherSlots(TVector<FUISlot>& Out) const
    {
        const FUIPageLock Pages;
        const FUIScreen* Found = Pages.FindScreen(Screen);
        const FUIDocument* Loaded = Found ? Found->Context.ResolveDocument(Page) : nullptr;
        if (!Loaded)
        {
            return;
        }
        Loaded->Root->ForEachBelow([&](const FUIElement& Element)
        {
            if (Element.bText || Element.Id.IsNone())
            {
                return;
            }
            FUISlot& Slot = Out.EmplaceGetRef();
            Slot.Id = FString(*Element.Id);
            Slot.Tag = FString(*Element.Tag);
            Slot.Offset = Element.Absolute;
            Slot.Size = Element.Box.BorderSize();
            for (const FUIElement* Above = &Element; Above != Loaded->Root; Above = Above->Parent)
            {
                ++Slot.Depth;
            }
            for (const FUIElement* Child = Element.FirstElement(); Child; Child = Child->NextElement())
            {
                ++Slot.NumChildren;
            }
        });
    }
}
