#include "Scripting/ScriptReturn.h"
#include "Scripting/DotNet/DotNetExport.h"
#include "Scripting/DotNet/ExportSignature.h"
#include "Containers/Vector.h"
#include "Memory/Memcpy.h"
#include "Core/Object/Object.h"
#include "Core/Object/ObjectArray.h"

using namespace Lumina;

namespace
{
    // Keyed by the caller's scratch buffer, which is unique to the one managed call that overflowed it.
    struct FCallOverflow
    {
        const void*    Scratch = nullptr;
        TVector<uint8> Bytes;
        bool           bHandedObjects = false;
    };

    thread_local FCallOverflow GCallOverflow;

    // Gives back the references of stashed objects from FirstByte on, which no caller will wrap.
    void ReleaseUntakenObjects(int32 FirstByte)
    {
        if (!GCallOverflow.bHandedObjects)
        {
            return;
        }
        const int32 Count = GCallOverflow.Bytes.Num() / (int32)sizeof(CObject*);
        CObject* const* Objects = reinterpret_cast<CObject* const*>(GCallOverflow.Bytes.GetData());
        for (int32 Index = FirstByte / (int32)sizeof(CObject*); Index < Count; ++Index)
        {
            if (Objects[Index] != nullptr)
            {
                Object::Internal::ReleaseStrongRef(static_cast<CObjectBase*>(Objects[Index]));
            }
        }
        GCallOverflow.bHandedObjects = false;
    }
}

void Lumina::Scripting::StashCallOverflow(const void* CallerScratch, const void* Data, size_t Bytes)
{
    ReleaseUntakenObjects(0);
    GCallOverflow.Scratch = CallerScratch;
    GCallOverflow.Bytes.SetNum(IntCastChecked<int32>(Bytes));
    if (Bytes > 0)
    {
        Memory::Memcpy(GCallOverflow.Bytes.GetData(), Data, Bytes);
    }
}

void Lumina::Scripting::StashHandedObjects(const void* CallerScratch, const void* Objects, int Count)
{
    StashCallOverflow(CallerScratch, Objects, (size_t)Count * sizeof(CObject*));
    GCallOverflow.bHandedObjects = true;
}

// Returns the bytes copied, or -1 when the call that overflowed this scratch left nothing, so the caller calls again.
LUMINA_DOTNET_EXPORT(int32, TakeCallOverflow)(const void* CallerScratch, void* Dest, int32 Bytes)
{
    if (CallerScratch == nullptr || GCallOverflow.Scratch != CallerScratch || Dest == nullptr || Bytes < 0)
    {
        return -1;
    }

    const int32 Stashed = GCallOverflow.Bytes.Num();
    const int32 Copied = Bytes < Stashed ? Bytes : Stashed;
    if (Copied > 0)
    {
        Memory::Memcpy(Dest, GCallOverflow.Bytes.GetData(), (size_t)Copied);
    }

    ReleaseUntakenObjects(Copied);
    GCallOverflow.Scratch = nullptr;
    GCallOverflow.Bytes.Reset();
    return Copied;
}

LUMINA_DOTNET_SIGNATURES(
    LUMINA_DOTNET_SIG(TakeCallOverflow)
);
