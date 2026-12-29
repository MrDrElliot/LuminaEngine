#pragma once

#include "Containers/Algorithm.h"
#include "Containers/Vector.h"
#include "Core/Object/Class.h"
#include "Log/Log.h"

namespace Lumina
{
    // Every class a project derived from T, by name, each asked through ShouldCreate on its default object whether it is wanted.
    template<typename T>
    TVector<CClass*> FindProjectClasses()
    {
        TVector<CClass*> Classes;
        T::StaticClass()->ForEachSubclass([&Classes](CClass* Class)
        {
            T* const Defaults = Class->GetDefaultObject<T>();
            if (Defaults != nullptr && Defaults->ShouldCreate())
            {
                Classes.Add(Class);
            }
        });
        Algo::Sort(Classes, [](const CClass* A, const CClass* B) { return A->GetName().ToString() < B->GetName().ToString(); });
        return Classes;
    }

    // The one class a project supplies in place of the engine's own T, or null when it has none.
    template<typename T>
    CClass* FindProjectClass()
    {
        const TVector<CClass*> Classes = FindProjectClasses<T>();
        if (Classes.Num() > 1)
        {
            LOG_ERROR("{} and {} both derive from {} and only one can run, so {} is used. Return false from ShouldCreate on the other.",
                Classes[0]->GetName(), Classes[1]->GetName(), T::StaticClass()->GetName(), Classes[0]->GetName());
        }
        return Classes.IsEmpty() ? nullptr : Classes[0];
    }
}
