#include "RuntimePCH.h"
#include "MountRoots.h"
#include "Plugin.h"
#include "PluginManager.h"

namespace Lumina::MountRoots
{
    namespace
    {
        // A prefix match is only real on a path boundary, or "/Game/ContentPacks" would pass for "/Game/Content".
        bool IsAtOrUnder(FStringView VirtualPath, FStringView Root)
        {
            if (VirtualPath.Len() < Root.Len() || !EqualsIgnoreCase(VirtualPath.Mid(0, Root.Len()), Root))
            {
                return false;
            }
            return VirtualPath.Len() == Root.Len() || VirtualPath[Root.Len()] == '/';
        }

        const FPlugin* MountedPluginAt(FStringView Alias)
        {
            const FPlugin* Plugin = Alias.Len() > 1 ? FPluginManager::Get().FindPlugin(Alias.Mid(1)) : nullptr;
            return Plugin != nullptr && Plugin->IsEnabled() && Plugin->IsMounted() ? Plugin : nullptr;
        }

        // The first segment with its slash, which for everything but the engine is the whole root.
        FStringView FirstSegment(FStringView VirtualPath)
        {
            if (VirtualPath.IsEmpty() || VirtualPath[0] != '/')
            {
                return {};
            }
            const int32 Slash = VirtualPath.Find('/', 1);
            return Slash == Constants::kIndexNone ? VirtualPath : VirtualPath.Mid(0, Slash);
        }
    }

    TVector<FRoot> Gather()
    {
        TVector<FRoot> Roots;
        Roots.Add(FRoot{ FString(kEngineAlias), "Engine", EKind::Engine, true });
        Roots.Add(FRoot{ FString(kGameAlias), "Game", EKind::Game, true });
        for (const FPlugin* Plugin : FPluginManager::Get().GetAllPlugins())
        {
            if (Plugin->IsEnabled() && Plugin->IsMounted())
            {
                Roots.Add(FRoot{ Plugin->GetMountAlias(), FString(Plugin->GetName()), EKind::Plugin, Plugin->GetDescriptor().bContainsContent });
            }
        }
        return Roots;
    }

    TVector<FString> Folders(FStringView Folder)
    {
        TVector<FString> Paths;
        for (const FRoot& Root : Gather())
        {
            if (Root.bHasContent || Folder != kContent)
            {
                Paths.Add(Root.Alias + "/" + FString(Folder));
            }
        }
        return Paths;
    }

    FStringView RootOf(FStringView VirtualPath)
    {
        if (IsAtOrUnder(VirtualPath, kEngineAlias))
        {
            return VirtualPath.Mid(0, kEngineAlias.Len());
        }
        const FStringView Alias = FirstSegment(VirtualPath);
        if (EqualsIgnoreCase(Alias, kGameAlias) || MountedPluginAt(Alias) != nullptr)
        {
            return Alias;
        }
        return {};
    }

    bool IsInFolder(FStringView VirtualPath, FStringView Folder)
    {
        const FStringView Root = RootOf(VirtualPath);
        if (Root.IsEmpty() || VirtualPath.Len() <= Root.Len())
        {
            return false;
        }
        if (Folder == kContent)
        {
            if (const FPlugin* Plugin = MountedPluginAt(Root); Plugin != nullptr && !Plugin->GetDescriptor().bContainsContent)
            {
                return false;
            }
        }
        return IsAtOrUnder(VirtualPath.Mid(Root.Len() + 1), Folder);
    }

    bool IsProtected(FStringView VirtualPath)
    {
        const FStringView Root = RootOf(VirtualPath);
        if (Root.IsEmpty())
        {
            return false;
        }
        if (VirtualPath.Len() == Root.Len())
        {
            return true;
        }
        const FStringView Rest = VirtualPath.Mid(Root.Len() + 1);
        return EqualsIgnoreCase(Rest, kContent) || EqualsIgnoreCase(Rest, kScripts);
    }
}
