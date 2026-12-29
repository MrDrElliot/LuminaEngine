#include "RuntimePCH.h"
#include "MorphPose.h"

namespace Lumina
{
    const SMorphTargetWeight* SMorphWeights::Find(const FName& Target) const
    {
        return Entries.FindByPredicate([&](const SMorphTargetWeight& Entry) { return Entry.Target == Target; });
    }

    void SMorphWeights::Set(const FName& Target, float Weight)
    {
        SMorphTargetWeight* Held = Entries.FindByPredicate([&](const SMorphTargetWeight& Entry) { return Entry.Target == Target; });
        if (Held == nullptr)
        {
            Held = &Entries.EmplaceGetRef();
            Held->Target = Target;
        }
        Held->Weight = Weight;
    }

    bool SMorphWeights::Remove(const FName& Target)
    {
        return Entries.RemoveAll([&](const SMorphTargetWeight& Entry) { return Entry.Target == Target; }) > 0;
    }
}
