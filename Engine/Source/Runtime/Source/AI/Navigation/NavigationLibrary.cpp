#include "RuntimePCH.h"

#include "NavigationLibrary.h"

namespace Lumina::Navigation
{
    FString DescribePathResult(ENavPathResult Result)
    {
        return FString(ToString(Result));
    }
}
