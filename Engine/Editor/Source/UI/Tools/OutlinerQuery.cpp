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

        bool StartsWithIgnoreCase(FStringView Text, FStringView Prefix)
        {
            return Text.Len() >= Prefix.Len() && EqualsIgnoreCase(Text.Mid(0, Prefix.Len()), Prefix);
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

        while (!Text.IsEmpty())
        {
            const int32 Space = Text.Find(' ');
            const FStringView Word = Space == Constants::kIndexNone ? Text : Text.Mid(0, Space);
            Text = Space == Constants::kIndexNone ? FStringView() : Text.Mid(Space + 1);

            const FPrefix* Prefix = nullptr;
            for (const FPrefix& Candidate : Prefixes)
            {
                if (OutlinerQueryInternal::StartsWithIgnoreCase(Word, Candidate.Text))
                {
                    Prefix = &Candidate;
                    break;
                }
            }

            if (Prefix == nullptr)
            {
                if (!Word.IsEmpty())
                {
                    Words += Words.IsEmpty() ? "" : " ";
                    Words.Append(Word.GetData(), Word.Len());
                }
                continue;
            }

            // A prefix still being typed after filters nothing yet.
            if (const FStringView Value = Word.Mid(Prefix->Text.Len()); !Value.IsEmpty())
            {
                Terms.Add(FTerm{ Prefix->Kind, FString(Value) });
            }
        }

        for (const FName& Component : RequiredComponents)
        {
            Terms.Add(FTerm{ ETermKind::ExactComponent, FString(*Component) });
        }
    }

    bool FOutlinerQuery::MatchesFolder(FStringView Name) const
    {
        return Terms.IsEmpty() && ImGuiX::PassSearchFilter(Words.View(), Name);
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
                if (Storage != nullptr && OutlinerQueryInternal::StartsWithIgnoreCase(State.Name, Value))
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

    TVector<ECS::FEntity> FOutlinerQuery::FindMatches(const ECS::FRegistry& Registry, TFunctionRef<bool(ECS::FEntity)> IsListed) const
    {
        LUMINA_PROFILE_SCOPE();

        TVector<ECS::FEntity> Matches;
        const ECS::FSparseSet* Named = Registry.FindStorage(ECS::GetComponentTypeID<SNameComponent>());
        if (Named == nullptr)
        {
            return Matches;
        }

        TVector<TVector<const ECS::FSparseSet*>> StoragesPerTerm;
        for (const FTerm& Term : Terms)
        {
            StoragesPerTerm.Add(FindStorages(Registry, Term));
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
            for (const TVector<const ECS::FSparseSet*>& Storages : StoragesPerTerm)
            {
                if (!Algo::AnyOf(Storages, [Entity](const ECS::FSparseSet* Storage) { return Storage->Contains(Entity); }))
                {
                    return false;
                }
            }
            return Words.IsEmpty() || ImGuiX::PassSearchFilter(Words.View(), *static_cast<const SNameComponent*>(Named->GetRaw(Entity))->Name);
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
