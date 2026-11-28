#pragma once

#include "Agent/AgentTool.h"
#include "Containers/Function.h"
#include "Containers/HashTable.h"
#include "Core/Threading/Sync.h"

namespace Lumina::Agent
{
    // Every tool an external agent can call. Editor only, and it knows nothing about MCP or any transport.
    class AGENTCORE_API FToolRegistry
    {
    public:

        static FToolRegistry& Get();

        // CEngineToolset::GpuProfile registers as engine.gpu_profile. Returns how many of its functions became tools.
        int32 RegisterToolset(FStringView Owner, CClass* Toolset);

        // Every loaded CAgentToolset subclass, which is how the server finds tools no one registers by hand.
        int32 RegisterAllToolsets(FStringView Owner);

        // The toolset class's doc comment, empty for a toolset that is only a shared name prefix.
        NODISCARD FString GetToolsetDescription(FStringView Toolset) const;

        bool Unregister(FStringView Name);

        // Returns how many went away, which is what plugin unload and script reload both need.
        int32 UnregisterOwner(FStringView Owner);

        NODISCARD bool Contains(FStringView Name) const;
        NODISCARD int32 GetToolCount() const;

        // Copied out rather than held, so a tool may register or unregister while another one runs.
        NODISCARD bool TryGetTool(FStringView Name, FTool& OutTool) const;

        // Holds a read lock, so the functor must not register or unregister anything.
        void ForEachTool(const TFunction<void(const FTool&)>& Functor) const;

    private:

        bool RegisterInternal(FStringView Owner, FStringView Name, FStringView Description, FTool&& Tool);

        struct FToolsetEntry
        {
            FString Owner;
            FString Description;
        };

        THashMap<FString, FTool> Tools;
        THashMap<FString, FToolsetEntry> Toolsets;

        mutable FSharedMutex ToolsMutex;
    };
}
