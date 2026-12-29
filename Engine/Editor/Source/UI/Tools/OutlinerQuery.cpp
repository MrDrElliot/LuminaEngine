#include "OutlinerQuery.h"
#include "Core/Object/Class.h"
#include "TaskSystem/TaskSystem.h"
#include "Tools/UI/ImGui/ImGuiX.h"
#include "World/Entity/Components/Component.h"
#include "World/Entity/Components/EditorComponent.h"
#include "World/Entity/Components/EntityTags.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/Entity/Components/TagComponent.h"
#include "World/Entity/Components/VisibilityComponent.h"
#include "Assets/AssetTypes/Prefabs/PrefabComponents.h"
#include "Scripting/EntityScript.h"

namespace Lumina
{
    namespace OutlinerQueryInternal
    {
        // SPointLightComponent as PointLight, so neither the prefix nor the suffix matches everything.
        FStringView ShortComponentName(FStringView Name)
        {
            constexpr FStringView Suffix = "Component";
            if (Name.Len() > Suffix.Len() && Name.EndsWith(Suffix))
            {
                Name = Name.Mid(0, Name.Len() - Suffix.Len());
            }
            const bool bPrefixed = Name.Len() > 1 && Name[0] == 'S' && Name[1] >= 'A' && Name[1] <= 'Z';
            return bPrefixed ? Name.Mid(1) : Name;
        }
    }

    FOutlinerQuery::FOutlinerQuery(FStringView Text, const TVector<FName>& RequiredComponents)
    {
        struct FPrefix
        {
            FStringView Text;
            ETermKind   Kind;
        };
        constexpr FPrefix Prefixes[] =
        {
            { "component:", ETermKind::Component },
            { "c:",         ETermKind::Component },
            { "tag:",       ETermKind::Tag },
            { "is:",        ETermKind::State },
        };

        TVector<FTerm> Terms;
        const auto EndAlternative = [this, &Terms]
        {
            // Nothing on one side of an "or" is one still being typed, which must not match everything.
            if (!Terms.IsEmpty())
            {
                Alternatives.Add(Move(Terms));
                Terms.Reset();
            }
        };

        while (!Text.IsEmpty())
        {
            const int32 End = Text.FindFirstOf(FStringView(" |"));
            const bool bLast = End == Constants::kIndexNone;
            FStringView Word = bLast ? Text : Text.Mid(0, End);
            const bool bIsOr = Word == FStringView("OR");
            const bool bEndsAlternative = bIsOr || (!bLast && Text[End] == '|');
            Text = bLast ? FStringView() : Text.Mid(End + 1);

            if (!bIsOr)
            {
                FTerm Term;
                Term.bExcluded = !Word.IsEmpty() && Word[0] == '-';
                Word = Word.Mid(Term.bExcluded ? 1 : 0);
                for (const FPrefix& Prefix : Prefixes)
                {
                    if (StartsWithIgnoreCase(Word, Prefix.Text))
                    {
                        Term.Kind = Prefix.Kind;
                        Word = Word.Mid(Prefix.Text.Len());
                        break;
                    }
                }

                // A prefix or a minus still being typed after filters nothing yet.
                if (!Word.IsEmpty())
                {
                    Term.Value = FString(Word);
                    Terms.Add(Move(Term));
                }
            }

            if (bEndsAlternative)
            {
                EndAlternative();
            }
        }
        EndAlternative();

        if (Alternatives.IsEmpty() && !RequiredComponents.IsEmpty())
        {
            Alternatives.Emplace();
        }
        for (TVector<FTerm>& Alternative : Alternatives)
        {
            for (const FName& Component : RequiredComponents)
            {
                Alternative.Add(FTerm{ ETermKind::ExactComponent, false, FString(*Component) });
            }
        }
    }

    bool FOutlinerQuery::MatchesFolder(FStringView Name) const
    {
        return Algo::AnyOf(Alternatives, [Name](const TVector<FTerm>& Terms)
        {
            const auto Holds = [Name](const FTerm& Term)
            {
                return (Term.Kind == ETermKind::Name && ImGuiX::PassSearchFilter(Term.Value.View(), Name)) != Term.bExcluded;
            };
            return Algo::AllOf(Terms, Holds) && Algo::AnyOf(Terms, [](const FTerm& Term) { return !Term.bExcluded; });
        });
    }

    bool FOutlinerQuery::FTerm::IsForWarnings() const
    {
        return Kind == ETermKind::State && StartsWithIgnoreCase(FStringView("warning"), Value.View());
    }

    bool FOutlinerQuery::AsksForWarnings() const
    {
        return Algo::AnyOf(Alternatives, [](const TVector<FTerm>& Terms) { return Algo::AnyOf(Terms, &FTerm::IsForWarnings); });
    }

    TVector<const ECS::FSparseSet*> FOutlinerQuery::FindStorages(const ECS::FRegistry& Registry, const FTerm& Term)
    {
        TVector<const ECS::FSparseSet*> Storages;
        const FStringView Value = Term.Value.View();

        if (Term.Kind == ETermKind::State)
        {
            struct FState
            {
                FStringView             Name;
                ECS::FComponentTypeID   Component;
            };
            const FState States[] =
            {
                { "disabled", ECS::GetComponentTypeID<SInheritedDisabledTag>() },
                { "hidden",   ECS::GetComponentTypeID<FHiddenInEditorTag>() },
                { "hidden",   ECS::GetComponentTypeID<SInheritedHiddenTag>() },
                { "prefab",   ECS::GetComponentTypeID<SPrefabInstanceComponent>() },
                { "script",   ECS::GetComponentTypeID<SEntityScriptComponent>() },
                { "selected", ECS::GetComponentTypeID<FSelectedInEditorComponent>() },
            };
            for (const FState& State : States)
            {
                const ECS::FSparseSet* Storage = Registry.FindStorage(State.Component);
                if (Storage != nullptr && StartsWithIgnoreCase(State.Name, Value))
                {
                    Storages.Add(Storage);
                }
            }
            return Storages;
        }

        const ECS::FComponentTypeID TagType = ECS::GetComponentTypeID<STagComponent>();
        const ECS::FSparseSet* UnnamedTags = Registry.FindStorage(TagType);
        for (const ECS::FSparseSet* Storage : Registry.GetActiveStorages())
        {
            const bool bNamedTag = Storage->GetTypeInfo().TypeID == TagType && Storage != UnnamedTags;
            if (Term.Kind == ETermKind::Tag)
            {
                // Each tag has a storage of its own, so any holder names it.
                if (bNamedTag && !Storage->IsEmpty()
                    && ImGuiX::PassSearchFilter(Value, *static_cast<const STagComponent*>(Storage->GetRaw(*Storage->begin()))->Tag))
                {
                    Storages.Add(Storage);
                }
                continue;
            }

            const CStruct* Struct = bNamedTag ? nullptr : FindComponentStructByTypeId(Storage->GetTypeInfo().TypeID);
            if (Struct == nullptr)
            {
                continue;
            }

            const FName Name = Struct->GetName();
            const bool bMatches = Term.Kind == ETermKind::ExactComponent
                ? Value == FStringView(*Name)
                : ImGuiX::PassSearchFilter(Value, OutlinerQueryInternal::ShortComponentName(*Name));
            if (bMatches)
            {
                Storages.Add(Storage);
            }
        }
        return Storages;
    }

    TVector<ECS::FEntity> FOutlinerQuery::FindMatches(const ECS::FRegistry& Registry, const THashSet<ECS::FEntity>& Warned, TFunctionRef<bool(ECS::FEntity)> IsListed) const
    {
        LUMINA_PROFILE_SCOPE();

        TVector<ECS::FEntity> Matches;
        const ECS::FSparseSet* Named = Registry.FindStorage(ECS::GetComponentTypeID<SNameComponent>());
        if (Named == nullptr)
        {
            return Matches;
        }

        struct FTest
        {
            const FTerm*                    Term = nullptr;
            TVector<const ECS::FSparseSet*> Storages;
            bool                            bWarned = false;
        };
        TVector<TVector<FTest>> TestsPerAlternative;
        for (const TVector<FTerm>& Terms : Alternatives)
        {
            TVector<FTest>& Tests = TestsPerAlternative[TestsPerAlternative.Emplace()];
            for (const FTerm& Term : Terms)
            {
                Tests.Add(FTest{ &Term, Term.Kind == ETermKind::Name ? TVector<const ECS::FSparseSet*>() : FindStorages(Registry, Term), Term.IsForWarnings() });
            }
        }

        TVector<ECS::FEntity> Candidates;
        Candidates.Reserve(Named->Num());
        for (ECS::FEntity Entity : *Named)
        {
            Candidates.Add(Entity);
        }

        const auto Passes = [&](ECS::FEntity Entity)
        {
            if (!IsListed(Entity))
            {
                return false;
            }

            const auto Holds = [&](const FTest& Test)
            {
                const bool bFound = Test.Term->Kind == ETermKind::Name
                    ? ImGuiX::PassSearchFilter(Test.Term->Value.View(), *static_cast<const SNameComponent*>(Named->GetRaw(Entity))->Name)
                    : (Test.bWarned && Warned.Contains(Entity)) || Algo::AnyOf(Test.Storages, [Entity](const ECS::FSparseSet* Storage) { return Storage->Contains(Entity); });
                return bFound != Test.Term->bExcluded;
            };
            return Algo::AnyOf(TestsPerAlternative, [&Holds](const TVector<FTest>& Tests) { return Algo::AllOf(Tests, Holds); });
        };

        constexpr uint32 MinPerWorker = 1024;
        TVector<uint8> Kept;
        Kept.SetNum(Candidates.Num());
        Jobs::ParallelFor(static_cast<uint32>(Candidates.Num()), [&](uint32 Index) { Kept[Index] = Passes(Candidates[Index]) ? 1 : 0; }, MinPerWorker);
        for (int32 Index = 0; Index < Candidates.Num(); ++Index)
        {
            if (Kept[Index] != 0)
            {
                Matches.Add(Candidates[Index]);
            }
        }
        return Matches;
    }
}
