#pragma once

#include "Containers/FunctionRef.h"
#include "Containers/Name.h"
#include "Containers/String.h"
#include "Containers/Vector.h"
#include "World/ECS/Registry.h"

namespace Lumina
{
    // What the outliner is asked to show, where every term has to hold.
    class EDITOR_API FOutlinerQuery
    {
    public:

        FOutlinerQuery() = default;

        // RequiredComponents are struct names, as the filter popup lists them.
        explicit FOutlinerQuery(FStringView Text, const TVector<FName>& RequiredComponents = {});

        NODISCARD bool IsEmpty() const { return Words.IsEmpty() && Terms.IsEmpty(); }

        // A folder has nothing but a name, so any other term rules it out.
        NODISCARD bool MatchesFolder(FStringView Name) const;

        // The named entities that pass, out of those IsListed accepts. It runs on worker threads.
        NODISCARD TVector<ECS::FEntity> FindMatches(const ECS::FRegistry& Registry, TFunctionRef<bool(ECS::FEntity)> IsListed) const;

    private:

        enum class ETermKind : uint8
        {
            Component,
            ExactComponent,
            Tag,
            State,
        };

        struct FTerm
        {
            ETermKind   Kind = ETermKind::Component;
            FString     Value;
        };

        // Holding any one of these storages satisfies Term.
        static TVector<const ECS::FSparseSet*> FindStorages(const ECS::FRegistry& Registry, const FTerm& Term);

        FString         Words;
        TVector<FTerm>  Terms;
    };
}
