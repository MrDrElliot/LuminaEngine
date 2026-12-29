#pragma once

#include "Containers/String.h"
#include "ModuleAPI.h"

namespace Lumina::DragDrop
{
    struct FPayload;
}

namespace Lumina::CodeDrop
{
    // What dropping Payload into a file of this name writes, empty when it has no meaning in code. Declaring writes an editable property to assign it to.
    NODISCARD EDITOR_API FString MakeText(FStringView FileName, const DragDrop::FPayload& Payload, bool bDeclare);
}
