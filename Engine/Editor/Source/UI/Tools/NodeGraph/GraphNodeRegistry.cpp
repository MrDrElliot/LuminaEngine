#include "GraphNodeRegistry.h"

#include "EdGraphNode.h"
#include "Core/Delegates/CoreDelegates.h"
#include "Core/Object/ObjectIteration.h"

namespace Lumina
{
    FGraphNodeRegistry& FGraphNodeRegistry::Get()
    {
        static FGraphNodeRegistry Registry;
        return Registry;
    }

    FGraphNodeRegistry::FGraphNodeRegistry()
    {
        // Several loading phases run AFTER the editor UI is up, so a stale palette would persist.
        (void)FCoreDelegates::OnModuleLoaded.AddLambda([this](FModuleInfo*)
        {
            Invalidate();
        });
    }

    const THashSet<CClass*>& FGraphNodeRegistry::GetNodesForGraphClass(CClass* GraphClass)
    {
        auto Existing = Cache.Find(GraphClass);
        if (Existing != nullptr)
        {
            return (*Existing);
        }

        return Cache.FindOrAdd(GraphClass, BuildForGraphClass(GraphClass));
    }

    THashSet<CClass*> FGraphNodeRegistry::BuildForGraphClass(CClass* GraphClass) const
    {
        CClass* NodeBase = CEdGraphNode::StaticClass();

        // NotPlaceable marks family bases and the root nodes a graph creates itself.
        TVector<CClass*> Candidates;
        NodeBase->ForEachSubclass([&Candidates](CClass* Class)
        {
            if (!Class->HasMeta("NotPlaceable"))
            {
                Candidates.Add(Class);
            }
        });

        THashSet<CClass*> Supported;
        for (CClass* Class : Candidates)
        {
            CEdGraphNode* CDO = Class->GetDefaultObject<CEdGraphNode>();
            if (CDO != nullptr && CDO->IsSupportedInGraph(GraphClass))
            {
                Supported.TryAdd(Class);
            }
        }

        return Supported;
    }
}
