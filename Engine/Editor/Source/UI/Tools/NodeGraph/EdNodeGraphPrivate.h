#pragma once

#include "EdNodeGraph.h"
#include "Containers/Algorithm.h"

// Shared by the files CEdNodeGraph is split across, and by nothing outside them.
namespace Lumina::NodeGraphPrivate
{
    inline constexpr float kRerouteKnotRadius = 6.0f;

    inline const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>* FindLink(const TVector<TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>>& Links, uint64 LinkID)
    {
        if (LinkID == 0)
        {
            return nullptr;
        }
        auto Link = Algo::FindIf(Links, [LinkID](const TPair<FEdNodeGraphPin*, FEdNodeGraphPin*>& Pair) { return CEdNodeGraph::MakeLinkID(Pair.Key, Pair.Value) == LinkID; });
        return Link != Links.end() ? &*Link : nullptr;
    }
}
