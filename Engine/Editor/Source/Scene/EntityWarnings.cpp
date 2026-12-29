#include "EntityWarnings.h"

#include "Containers/StringFormat.h"
#include "Core/Object/Class.h"
#include "Core/Profiler/Profile.h"
#include "Core/Reflection/PropertyValidation.h"
#include "Core/Reflection/Type/LuminaTypes.h"
#include "Platform/Time/PlatformTime.h"
#include "Scripting/EntityScript.h"
#include "World/ECS/Registry.h"
#include "World/Entity/Components/Component.h"

namespace Lumina
{
    namespace EntityWarningsInternal
    {
        constexpr double SecondsBetweenChecks = 0.5;

        // What it remembers for rows scrolled away is dropped once it holds this many.
        constexpr int32 MaxRemembered = 4096;

        void AddLines(const CStruct* Component, FStringView Source, FStringView Text, TVector<FEntityWarning>& Out)
        {
            while (!Text.IsEmpty())
            {
                const int32 End = Text.Find('\n');
                const FStringView Line = End == Constants::kIndexNone ? Text : Text.Mid(0, End);
                Text = End == Constants::kIndexNone ? FStringView() : Text.Mid(End + 1);
                if (!Line.IsEmpty())
                {
                    Out.Add({ Component, Source.IsEmpty() ? FString(Line) : Format("{}: {}", Source, Line) });
                }
            }
        }

        void AddRuleWarnings(const CStruct* Component, FStringView Source, const CStruct* Type, const void* Value, TVector<FEntityWarning>& Out)
        {
            for (const PropertyValidation::FPropertyError& Unset : PropertyValidation::CollectUnset(Type, Value))
            {
                AddLines(Component, Source, Unset.Reason, Out);
            }
            for (const PropertyValidation::FPropertyError& Error : PropertyValidation::CollectErrors(Type, Value))
            {
                AddLines(Component, Source, Format("{}: {}", Error.Property->GetPropertyDisplayName(), Error.Reason), Out);
            }
        }

        // The component types that can report anything, so the rest of an entity's components cost nothing to skip.
        struct FCheckedStorage
        {
            const CStruct*          Type = nullptr;
            const FComponentOps*    Ops = nullptr;
            const ECS::FSparseSet*  Storage = nullptr;
        };

        TVector<FCheckedStorage> GatherCheckedStorages(const ECS::FRegistry& Registry)
        {
            TVector<FCheckedStorage> Checked;
            for (const ECS::FSparseSet* Storage : Registry.GetActiveStorages())
            {
                const CStruct* Type = Storage->IsEmpty() ? nullptr : FindComponentStructByTypeId(Storage->GetTypeInfo().TypeID);
                const FComponentOps* Ops = Type != nullptr ? Type->GetComponentOps() : nullptr;
                if (Ops != nullptr && (Ops->SetupWarning != nullptr || Type == SEntityScriptComponent::StaticStruct() || PropertyValidation::HasRules(Type)))
                {
                    Checked.Add({ Type, Ops, Storage });
                }
            }
            return Checked;
        }

        void CollectFrom(const FCheckedStorage& Checked, ECS::FRegistry& Registry, ECS::FEntity Entity, TVector<FEntityWarning>& Out)
        {
            void* Component = Checked.Ops->GetUnmarked(Registry, Entity);
            if (Component == nullptr)
            {
                return;
            }

            if (Checked.Ops->SetupWarning != nullptr)
            {
                AddLines(Checked.Type, {}, Checked.Ops->SetupWarning(Component, Registry, Entity), Out);
            }
            AddRuleWarnings(Checked.Type, {}, Checked.Type, Component, Out);

            if (Checked.Type == SEntityScriptComponent::StaticStruct())
            {
                // Copied, since a script's check may reach a function that changes the list.
                const auto Scripts = static_cast<const SEntityScriptComponent*>(Component)->Scripts;
                for (const TStrongObjectPtr<CEntityScript>& Script : Scripts)
                {
                    if (Script != nullptr)
                    {
                        const FString Name(*Script->GetClass()->MakeDisplayName());
                        AddLines(Checked.Type, Name, EntityScripts::GetSetupWarning(Registry, Entity, *Script), Out);
                        AddRuleWarnings(Checked.Type, Name, Script->GetClass(), Script.Get(), Out);
                    }
                }
            }
        }
    }

    TVector<FEntityWarning> FEntityWarnings::Collect(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        TVector<FEntityWarning> Warnings;
        for (const EntityWarningsInternal::FCheckedStorage& Checked : EntityWarningsInternal::GatherCheckedStorages(Registry))
        {
            if (Checked.Storage->Contains(Entity))
            {
                EntityWarningsInternal::CollectFrom(Checked, Registry, Entity, Warnings);
            }
        }
        return Warnings;
    }

    THashSet<ECS::FEntity> FEntityWarnings::FindAll(ECS::FRegistry& Registry)
    {
        LUMINA_PROFILE_SCOPE();

        THashSet<ECS::FEntity> Found;
        TVector<ECS::FEntity> Entities;
        TVector<FEntityWarning> Warnings;
        for (const EntityWarningsInternal::FCheckedStorage& Checked : EntityWarningsInternal::GatherCheckedStorages(Registry))
        {
            // Listed first, since a script's check could change the storage being walked.
            Entities.Reset();
            for (ECS::FEntity Entity : *Checked.Storage)
            {
                Entities.Add(Entity);
            }
            for (ECS::FEntity Entity : Entities)
            {
                if (Registry.IsValid(Entity) && !Found.Contains(Entity))
                {
                    Warnings.Reset();
                    EntityWarningsInternal::CollectFrom(Checked, Registry, Entity, Warnings);
                    if (!Warnings.IsEmpty())
                    {
                        Found.Add(Entity);
                    }
                }
            }
        }
        return Found;
    }

    const TVector<FEntityWarning>& FEntityWarnings::Get(ECS::FRegistry& Registry, ECS::FEntity Entity)
    {
        if (RememberedFrom != &Registry || Remembered.Num() > EntityWarningsInternal::MaxRemembered)
        {
            Remembered.Reset();
            RememberedFrom = &Registry;
        }

        const double Now = PlatformTime::Seconds();
        FRemembered& Entry = Remembered.FindOrAdd(Entity);
        if (Now >= Entry.NextCheck)
        {
            Entry.Warnings = Collect(Registry, Entity);
            Entry.NextCheck = Now + EntityWarningsInternal::SecondsBetweenChecks;
        }
        return Entry.Warnings;
    }
}
