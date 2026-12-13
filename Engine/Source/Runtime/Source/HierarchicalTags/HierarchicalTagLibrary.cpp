#include "RuntimePCH.h"

#include "HierarchicalTagLibrary.h"

#include "HierarchicalTags/HierarchicalTagRegistry.h"

namespace Lumina
{
    uint32 HierarchicalTags::RequestTag(const FString& Name)
    {
        return Name.IsEmpty() ? 0u : FHierarchicalTagRegistry::Get().RequestTag(FStringView(*Name, Name.Len()));
    }

    FString HierarchicalTags::GetTagName(uint32 TagId)
    {
        return FHierarchicalTagRegistry::Get().GetName(TagId);
    }

    bool HierarchicalTags::Matches(uint32 A, uint32 B)
    {
        return FHierarchicalTagRegistry::Get().Matches(A, B);
    }

    bool HierarchicalTags::MatchesExact(uint32 A, uint32 B)
    {
        return FHierarchicalTagRegistry::Get().MatchesExact(A, B);
    }

    uint32 HierarchicalTags::GetParent(uint32 TagId)
    {
        return FHierarchicalTagRegistry::Get().GetParent(TagId);
    }

    bool HierarchicalTags::IsValidTag(uint32 TagId)
    {
        return FHierarchicalTagRegistry::Get().IsValid(TagId);
    }
}
