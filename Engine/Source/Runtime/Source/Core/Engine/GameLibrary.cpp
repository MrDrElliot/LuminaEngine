#include "RuntimePCH.h"

#include "GameLibrary.h"

#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"

namespace Lumina
{
    void CGameLibrary::QuitGame()
    {
        if (Global::GEngine != nullptr)
        {
            Global::GEngine->RequestExitGame();
        }
    }

    bool CGameLibrary::IsHeadless()
    {
        return Global::GIsHeadless;
    }

    bool CGameLibrary::HasCommandLineSwitch(const FString& Name)
    {
        return Global::GCommandLine != nullptr && Global::GCommandLine->Has(Name);
    }

    FString CGameLibrary::GetCommandLineValue(const FString& Name)
    {
        const TOptional<FFixedString> Value = Global::GCommandLine != nullptr ? Global::GCommandLine->Get(Name) : NullOpt;
        return Value ? FString(**Value) : FString();
    }
}
