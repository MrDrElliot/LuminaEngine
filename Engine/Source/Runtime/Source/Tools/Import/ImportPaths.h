#pragma once

#include "Containers/String.h"
#include "Platform/GenericPlatform.h"

namespace Lumina::Import
{
    // Keeps [A-Za-z0-9], collapses other runs into one underscore, and falls back to Fallback when empty.
    inline FString SanitizeAssetName(FStringView In, FStringView Fallback = "Asset")
    {
        FString Out;
        Out.Reserve(In.Len());
        bool bSep = false;
        for (char C : In)
        {
            const bool bKeep = (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z') || (C >= '0' && C <= '9');
            if (bKeep)
            {
                if (bSep && !Out.IsEmpty())
                {
                    Out.AppendChar('_');
                }
                Out.AppendChar(C);
                bSep = false;
            }
            else
            {
                bSep = true;
            }
        }
        if (Out.IsEmpty())
        {
            Out = FStringView(Fallback.GetData(), Fallback.Len());
        }
        return Out;
    }

    // Skips the prefix when the name already begins with it (case-insensitive) so a re-import never becomes "T_T_Foo".
    inline FString MakeAssetName(FStringView Prefix, FStringView Raw, FStringView Fallback = "Asset")
    {
        FString Name = SanitizeAssetName(Raw, Fallback);

        bool bHasPrefix = Name.Len() >= Prefix.Len();
        for (int32 i = 0; bHasPrefix && i < Prefix.Len(); ++i)
        {
            char A = Name[i];
            char B = Prefix[i];
            if (A >= 'a' && A <= 'z') { A -= 32; }
            if (B >= 'a' && B <= 'z') { B -= 32; }
            if (A != B) { bHasPrefix = false; }
        }
        if (bHasPrefix)
        {
            return Name;
        }

        FString Out(Prefix.GetData(), Prefix.Len());
        Out.Append(Name);
        return Out;
    }
}

namespace Lumina::Import::PathReservations
{
    // The one owner of import destination names, so two importers cannot hand out the same path.

    /** True when no loaded package, nothing on disk and no in-flight import already owns Path. */
    RUNTIME_API bool IsFree(FStringView Path);

    // The first of Path, Path_1, Path_2 and so on nothing owns, without reserving it, for a name taken at once. Takes and returns no extension.
    RUNTIME_API FFixedString FindFree(FStringView Path);

    /** Reserves Path, or Path_1, Path_2 and so on when it is taken. Empty when nothing was free. */
    RUNTIME_API FFixedString Reserve(FStringView Path);

    /** Hands a reservation back, whether the import committed or failed. */
    RUNTIME_API void Release(FStringView Path);

    /** Drops every reservation, for a teardown that cannot pair its releases. */
    RUNTIME_API void ReleaseAll();

    // Releases what it reserved unless Commit is called, so an early return cannot leak a name.
    class RUNTIME_API FScopedReservation
    {
    public:

        explicit FScopedReservation(FStringView Path);
        ~FScopedReservation();

        FScopedReservation(const FScopedReservation&) = delete;
        FScopedReservation& operator=(const FScopedReservation&) = delete;
        FScopedReservation(FScopedReservation&&) = delete;
        FScopedReservation& operator=(FScopedReservation&&) = delete;

        const FFixedString& Get() const { return Reserved; }
        bool IsValid() const { return !Reserved.IsEmpty(); }

        /** Keeps the reservation past this scope, for a name the caller now owns. */
        void Commit() { bCommitted = true; }

    private:

        FFixedString Reserved;
        bool         bCommitted = false;
    };
}
