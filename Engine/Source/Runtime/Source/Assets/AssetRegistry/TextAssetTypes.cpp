#include "RuntimePCH.h"
#include "TextAssetTypes.h"

#include "FileSystem/FileSystem.h"

namespace Lumina::TextAsset
{
    ETextAssetKind KindFromExtension(FStringView Ext)
    {
        // Accept with or without the leading dot.
        if (!Ext.IsEmpty() && Ext[0] == '.') Ext = Ext.Mid(1);

        if (EqualsIgnoreCase(Ext, FStringView("rml")))  return ETextAssetKind::RmlDocument;
        if (EqualsIgnoreCase(Ext, FStringView("rcss"))) return ETextAssetKind::RmlStyleSheet;
        return ETextAssetKind::None;
    }

    ETextAssetKind KindFromPath(FStringView Path)
    {
        return KindFromExtension(VFS::Extension(Path));
    }

    FStringView ExtensionForKind(ETextAssetKind Kind)
    {
        switch (Kind)
        {
        case ETextAssetKind::RmlDocument:   return ".rml";
        case ETextAssetKind::RmlStyleSheet: return ".rcss";
        default:                            return {};
        }
    }

    FStringView DisplayName(ETextAssetKind Kind)
    {
        switch (Kind)
        {
        case ETextAssetKind::RmlDocument:   return "RML Document";
        case ETextAssetKind::RmlStyleSheet: return "RML Stylesheet";
        default:                            return "None";
        }
    }

    bool IsTextAssetPath(FStringView Path)
    {
        return KindFromPath(Path) != ETextAssetKind::None;
    }

    TVector<ETextAssetKind> ParseAssetTypeMeta(FStringView Meta)
    {
        TVector<ETextAssetKind> Out;

        auto AddUnique = [&Out](ETextAssetKind K)
        {
            if (K == ETextAssetKind::None) return;
            for (ETextAssetKind Existing : Out) { if (Existing == K) return; }
            Out.Add(K);
        };

        // Split on commas / whitespace.
        int32 i = 0;
        const int32 N = Meta.Len();
        bool bHadTokens = false;
        while (i < N)
        {
            while (i < N && (Meta[i] == ',' || Meta[i] == ' ' || Meta[i] == '\t')) ++i;
            int32 Start = i;
            while (i < N && Meta[i] != ',' && Meta[i] != ' ' && Meta[i] != '\t') ++i;
            if (i <= Start) continue;

            FStringView Token = Meta.Mid(Start, i - Start);
            bHadTokens = true;

            if (EqualsIgnoreCase(Token, FStringView("any")) || EqualsIgnoreCase(Token, FStringView("*")))
            {
                Out.Reset();
                AddUnique(ETextAssetKind::RmlDocument);
                AddUnique(ETextAssetKind::RmlStyleSheet);
                return Out;
            }

            // Extension/alias forms first.
            ETextAssetKind K = KindFromExtension(Token);
            if (K == ETextAssetKind::None)
            {
                if (EqualsIgnoreCase(Token, FStringView("document"))) K = ETextAssetKind::RmlDocument;
                else if (EqualsIgnoreCase(Token, FStringView("stylesheet")) || EqualsIgnoreCase(Token, FStringView("css"))) K = ETextAssetKind::RmlStyleSheet;
            }
            AddUnique(K);
        }

        // Empty/whitespace-only meta == accept everything; an unrecognized token stays empty.
        if (!bHadTokens)
        {
            AddUnique(ETextAssetKind::RmlDocument);
            AddUnique(ETextAssetKind::RmlStyleSheet);
        }
        return Out;
    }
}
