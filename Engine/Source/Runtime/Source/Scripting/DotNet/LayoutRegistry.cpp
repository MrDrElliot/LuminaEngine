#include "RuntimePCH.h"

#include "LayoutRegistry.h"
#include "NameSizeRegistry.h"
#include "DotNetExport.h"
#include "ExportSignature.h"

namespace Lumina::DotNet
{
    void RegisterLayout(const char* Key, int32 Value)
    {
        NameSizeRegistry::Register(ENameSizeRegistry::Layout, Key, Value);
    }

    // Each field goes in as Key.Name, and their count as Key#, so the validator can tell a field it lacks from one it added.
    void RegisterLayoutFieldOffsets(const char* Key, const char* Names, const int32* Offsets, int32 Num)
    {
        const std::string_view List(Names);
        size_t Begin = 0;
        for (int32 Index = 0; Index < Num; ++Index)
        {
            const size_t Comma = List.find(',', Begin);
            const std::string_view Name = List.substr(Begin, Comma == std::string_view::npos ? Comma : Comma - Begin);
            RegisterLayout((std::string(Key) + '.' + std::string(Name)).c_str(), Offsets[Index]);
            Begin = Comma == std::string_view::npos ? List.size() : List.find_first_not_of(' ', Comma + 1);
        }
        RegisterLayout((std::string(Key) + '#').c_str(), Num);
    }

    bool FindLayoutValue(const char* Key, int32 Len, int32& OutValue)
    {
        if (Key == nullptr || Len <= 0)
        {
            return false;
        }
        const NameSizeRegistry::FMap& Map = NameSizeRegistry::Get(ENameSizeRegistry::Layout);
        const auto It = Map.find(std::string_view(Key, static_cast<size_t>(Len)));
        if (It == Map.end())
        {
            return false;
        }
        OutValue = It->second;
        return true;
    }
}

LUMINA_DOTNET_EXPORT(uint8, FindLayoutValue)(const char* Key, int Len, int* OutValue)
{
    return Lumina::DotNet::FindLayoutValue(Key, Len, *OutValue) ? 1 : 0;
}

LUMINA_DOTNET_SIGNATURES(
    LUMINA_DOTNET_SIG(FindLayoutValue)
);
