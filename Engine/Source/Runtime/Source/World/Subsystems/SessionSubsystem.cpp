#include "RuntimePCH.h"
#include "SessionSubsystem.h"

#include "Networking/INetworkRuntime.h"

namespace Lumina
{
    bool CSessionSubsystem::CreateSession(const SNetSessionSettings& Settings)
    {
        return GetNetworkRuntime().CreateSession(GetWorld(), Settings);
    }

    bool CSessionSubsystem::FindSessions(const FString& Service)
    {
        return GetNetworkRuntime().FindSessions(Service);
    }

    bool CSessionSubsystem::IsFindingSessions()
    {
        return GetNetworkRuntime().IsFindingSessions();
    }

    TSpan<const SNetSessionInfo> CSessionSubsystem::GetFoundSessions()
    {
        return GetNetworkRuntime().GetFoundSessions();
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
        return GetNetworkRuntime().JoinSession(GetWorld(), Session, Options);
    }

    void CSessionSubsystem::LeaveSession()
    {
        GetNetworkRuntime().LeaveSession();
    }

    bool CSessionSubsystem::IsInSession()
    {
        return GetSession() != nullptr;
    }

    const SNetSessionInfo* CSessionSubsystem::GetSession()
    {
        return GetNetworkRuntime().GetSession();
    }
}
