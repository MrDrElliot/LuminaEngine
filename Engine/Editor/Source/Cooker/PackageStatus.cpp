#include "PackageStatus.h"

#include <cstdio>

#include "Containers/Algorithm.h"
#include "Core/Json/Json.h"

namespace Lumina
{
    namespace
    {
        // LuminaBuildTool reads the same messages, in Modes/PackageGameMode.cs.
        constexpr FStringView kMessagePrefix = "@package ";

        constexpr EPackageStage kStages[] = { EPackageStage::Idle, EPackageStage::Opening, EPackageStage::Building, EPackageStage::Cooking,
            EPackageStage::Staging, EPackageStage::Starting, EPackageStage::Succeeded, EPackageStage::Failed };

        constexpr EPackageLineKind kLineKinds[] = { EPackageLineKind::Info, EPackageLineKind::Warning, EPackageLineKind::Error };

        const char* LexToString(EPackageLineKind Kind)
        {
            switch (Kind)
            {
                case EPackageLineKind::Info:    return "Info";
                case EPackageLineKind::Warning: return "Warning";
                case EPackageLineKind::Error:   return "Error";
            }
            return "Info";
        }

        template<typename TEnum, size_t Count>
        TEnum FindByName(const TEnum (&Values)[Count], FStringView Name)
        {
            const TEnum* Found = Algo::FindIf(Values, [Name](TEnum Value) { return Name == LexToString(Value); });
            return Found != std::end(Values) ? *Found : Values[0];
        }

        FString Message(FStringView Name, FJsonValue Value)
        {
            FJsonValue Json;
            Json.Set(Name, Move(Value));
            return FString(kMessagePrefix) + Json.ToString();
        }
    }

    const char* LexToString(EPackageStage Stage)
    {
        switch (Stage)
        {
            case EPackageStage::Idle:      return "Idle";
            case EPackageStage::Opening:   return "Opening";
            case EPackageStage::Building:  return "Building";
            case EPackageStage::Cooking:   return "Cooking";
            case EPackageStage::Staging:   return "Staging";
            case EPackageStage::Starting:  return "Starting";
            case EPackageStage::Succeeded: return "Succeeded";
            case EPackageStage::Failed:    return "Failed";
        }
        return "Idle";
    }

    FString PackageMessages::Write(const FPackageLine& Line)
    {
        return Message("Line", FJsonValue::MakeObject({ { "Text", Line.Text }, { "Kind", LexToString(Line.Kind) } }));
    }

    FString PackageMessages::Write(const FPackageStatus& Status)
    {
        FJsonValue Chunks = FJsonValue::MakeArray(Status.Chunks.Num());
        for (const FCookChunkResult& Chunk : Status.Chunks)
        {
            Chunks.Add(FJsonValue::MakeObject({ { "Chunk", Chunk.Chunk.ToString() }, { "PakPath", Chunk.PakPath }, { "Assets", Chunk.NumAssets }, { "Bytes", Chunk.Bytes } }));
        }
        return Message("Status", FJsonValue::MakeObject(
        {
            { "Stage",        LexToString(Status.Stage) },
            { "AssetsDone",   Status.AssetsDone },
            { "AssetsTotal",  Status.AssetsTotal },
            { "AssetsCooked", Status.AssetsCooked },
            { "Executable",   Status.Executable },
            { "Error",        Status.Error },
            { "Chunks",       Move(Chunks) },
        }));
    }

    bool PackageMessages::Read(FStringView Output, FPackageLog& Log, FPackageStatus& Status)
    {
        FJsonValue Json;
        if (!Output.StartsWith(kMessagePrefix) || !FJsonValue::Parse(Output.Mid(kMessagePrefix.Len()), Json))
        {
            return false;
        }

        if (const FJsonValue& Line = Json["Line"]; Line.IsObject())
        {
            Log.Add(Line.GetString("Text"), FindByName(kLineKinds, Line["Kind"].AsString()));
            return true;
        }

        const FJsonValue& Sent = Json["Status"];
        if (!Sent.IsObject())
        {
            return false;
        }

        Status = {};
        Status.Stage        = FindByName(kStages, Sent["Stage"].AsString());
        Status.AssetsDone   = Sent["AssetsDone"].AsInt32();
        Status.AssetsTotal  = Sent["AssetsTotal"].AsInt32();
        Status.AssetsCooked = Sent["AssetsCooked"].AsInt32();
        Status.Executable   = Sent.GetString("Executable");
        Status.Error        = Sent.GetString("Error");
        for (const FJsonValue& Chunk : Sent["Chunks"].AsArray())
        {
            FCookChunkResult& Result = Status.Chunks.AddDefaultedGetRef();
            Result.Chunk     = FName(Chunk["Chunk"].AsString());
            Result.PakPath   = Chunk.GetString("PakPath");
            Result.NumAssets = Chunk["Assets"].AsInt32();
            Result.Bytes     = Chunk["Bytes"].AsInt64();
        }
        return true;
    }

    void PackageMessages::Send(const FString& Message)
    {
        // Written whole, so the engine's log, which prints from a thread of its own, cannot land inside a message.
        const FString Line = Message + "\n";
        std::fwrite(*Line, 1, Line.Len(), stdout);
        std::fflush(stdout);
    }
}
