#pragma once

#include <gtest/gtest.h>

#include "Containers/StringFormat.h"
#include "Core/Object/ObjectCore.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Tools/Import/MeshImporter.h"

namespace Lumina::TestUtil
{
    // A file in the temp folder for as long as the test needs it.
    struct FTempSource
    {
        FTempSource(FStringView Extension, FStringView Text)
            : Name(Format("SourceFormat_{}{}", FGuid::New().ToString(), Extension))
            , Path(Format("{}/{}", Filesystem::GetTempDirectory(), Name))
        {
            Write(Text);
        }

        ~FTempSource() { Filesystem::RemoveFile(Path); }

        void Write(FStringView Text) const
        {
            ASSERT_TRUE(Filesystem::WriteFile(Path, TSpan64<const uint8>(reinterpret_cast<const uint8*>(Text.GetData()), Text.Len())));
        }

        FString Name;
        FString Path;
    };

    // Overwrites, cuts and repeats bytes of a good file, which must import or fail but never crash.
    template<std::derived_from<CMeshImporter> TImporter>
    void ParseDamagedCopies(FStringView Extension, FStringView Good, int32 Copies)
    {
        FTempSource Source(Extension, Good);
        FImportRequest Request;
        Request.SourcePath = FFixedString(Source.Path.View());
        Request.DestinationPath = "/Game/Damaged";
        TStrongObjectPtr<TImporter> Importer = NewObject<TImporter>(nullptr, FName("DamagedImporter"), FGuid::New(), OF_Transient);

        FString Error;
        ASSERT_TRUE(Importer->ParseSource(Request, Error, nullptr)) << *Error;

        uint32 State = 1;
        auto Random = [&State](int32 Limit)
        {
            State = State * 1664525u + 1013904223u;
            return static_cast<int32>((State >> 8) % static_cast<uint32>(Limit));
        };

        constexpr FStringView Replacements = "0123456789-.,:/[]{}\"e \n";
        for (int32 Copy = 0; Copy < Copies; ++Copy)
        {
            FString Damaged(Good);
            for (int32 Edits = 1 + Random(4); Edits > 0; --Edits)
            {
                const int32 At = Random(Damaged.Len());
                Damaged[At] = Random(3) == 0 ? static_cast<char>(Random(256)) : Replacements[Random(Replacements.Len())];
            }
            if (Random(4) == 0)
            {
                Damaged = FString(Damaged.View().Left(Random(Damaged.Len())));
            }
            Source.Write(Damaged);
            Error.Reset();
            const bool bParsed = Importer->ParseSource(Request, Error, nullptr);
            EXPECT_EQ(bParsed, Error.IsEmpty()) << "copy " << Copy;
        }
        Importer->ReleaseSourceData();
    }
}
