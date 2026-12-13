#include "RuntimePCH.h"
#include "FunctionNamespace.h"

#include "Function.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Reflection/ReflectionDesc.h"
#include "Log/Log.h"

namespace Lumina
{
    FFunction* FFunctionNamespace::FindFunction(const FName& FunctionName) const
    {
        for (FFunction* Function : Functions)
        {
            if (Function->GetFunctionName() == FunctionName)
            {
                return Function;
            }
        }
        return nullptr;
    }

    void FFunctionNamespace::AddGroup(const FFunctionGroupDesc& Group)
    {
        CreateFFunctions(Arena, nullptr, Group.Functions, Group.NumFunctions, [this](FFunction* Function)
        {
            // The reflector refuses a repeated name, so a second one here means two modules reflected the same function.
            if (FindFunction(Function->GetFunctionName()) != nullptr)
            {
                LOG_ERROR("Reflected function '{}::{}' is registered twice, so the later one is ignored", Name, Function->GetFunctionName());
                return;
            }
            Function->OwnerNamespace = this;
            Function->Flags |= EFunctionFlags::Namespaced;
            Functions.Add(Function);
        });
    }
}
