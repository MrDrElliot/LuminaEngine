#include "RuntimePCH.h"
#include "PackageStep.h"

namespace Lumina
{
    void CPackageStep::AddAsset(const FString& Path, const FString& ContentPack)
    {
        Assets.Emplace(Path, FName(ContentPack), !ContentPack.IsEmpty());
    }
}
