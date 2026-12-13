#include "RuntimePCH.h"

#include "GameLibrary.h"

#include "Core/CommandLine/CommandLine.h"
#include "Core/Engine/Engine.h"
#include "Core/Object/Class.h"
#include "Core/Object/ObjectCore.h"

namespace Lumina
{
    void Game::QuitGame()
    {
        if (Global::GEngine != nullptr)
        {
            Global::GEngine->RequestExitGame();
        }
    }

    bool Game::IsHeadless()
    {
        return Global::GIsHeadless;
    }

    bool Game::HasCommandLineSwitch(const FString& Name)
    {
        return Global::GCommandLine != nullptr && Global::GCommandLine->Has(Name);
    }

    FString Game::GetCommandLineValue(const FString& Name)
    {
        const TOptional<FFixedString> Value = Global::GCommandLine != nullptr ? Global::GCommandLine->Get(Name) : NullOpt;
        return Value ? FString(**Value) : FString();
    }
}
