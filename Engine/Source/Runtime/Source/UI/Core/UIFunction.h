#pragma once

#include "Containers/Function.h"
#include "Containers/Span.h"

namespace Lumina
{
    struct FUIData;

    // Works out one value from others, for expressions such as {{ Price | money }}.
    using FUIFunction = TFunction<FUIData(TSpan<const FUIData> Arguments)>;
}
