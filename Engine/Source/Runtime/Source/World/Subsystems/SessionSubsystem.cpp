#include "RuntimePCH.h"
#include "SessionSubsystem.h"

#include "Networking/INetworkRuntime.h"

namespace Lumina
{
    bool CSessionSubsystem::CreateSession(const SNetSessionSettings& Settings)
    {
        INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr && Runtime->CreateSession(GetWorld(), Settings);
    }

    bool CSessionSubsystem::FindSessions(const FString& Service)
    {
        INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr && Runtime->FindSessions(Service);
    }

    bool CSessionSubsystem::IsFindingSessions()
    {
        const INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr && Runtime->IsFindingSessions();
    }

    TSpan<const SNetSessionInfo> CSessionSubsystem::GetFoundSessions()
    {
        const INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr ? Runtime->GetFoundSessions() : TSpan<const SNetSessionInfo>();
    }

    int32 CSessionSubsystem::GetFoundSessionCount()
    {
        return static_cast<int32>(GetFoundSessions().Num());
    }

    const SNetSessionInfo* CSessionSubsystem::GetFoundSession(int32 Index)
    {
        const TSpan<const SNetSessionInfo> Found = GetFoundSessions();
        return Index >= 0 && Index < static_cast<int32>(Found.Num()) ? &Found[Index] : nullptr;
    }

    bool CSessionSubsystem::JoinSession(const SNetSessionInfo& Session, const FString& Options)
    {
        INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr && Runtime->JoinSession(GetWorld(), Session, Options);
    }

    void CSessionSubsystem::LeaveSession()
    {
        if (INetworkRuntime* Runtime = GetNetworkRuntime())
        {
            Runtime->LeaveSession();
        }
    }

    bool CSessionSubsystem::IsInSession()
    {
        return GetSession() != nullptr;
    }

    const SNetSessionInfo* CSessionSubsystem::GetSession()
    {
        const INetworkRuntime* Runtime = GetNetworkRuntime();
        return Runtime != nullptr ? Runtime->GetSession() : nullptr;
    }
}
