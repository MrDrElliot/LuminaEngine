#include "EditorPCH.h"
#include "ImportPipeline.h"

#include "ImportPreset.h"
#include "Assets/Asset.h"
#include "Assets/AssetRegistry/AssetRegistry.h"
#include "Assets/Factories/Factory.h"
#include "Core/Math/Hash/Hash.h"
#include "Core/Object/Class.h"
#include "Core/Object/InstancedStruct.h"
#include "Core/Object/ObjectCore.h"
#include "Core/Object/Package/Package.h"
#include "Core/Reflection/Type/Properties/ArrayProperty.h"
#include "Core/Reflection/Type/Properties/InstancedStructProperty.h"
#include "Core/Reflection/Type/Properties/StructProperty.h"
#include "Core/Serialization/Structured/JsonStructuredArchive.h"
#include "FileSystem/FileSystem.h"
#include "GUID/GUID.h"
#include "Platform/Filesystem/PlatformFilesystem.h"
#include "Scripting/ScriptTypeRegistry.h"

namespace Lumina::ImportPipeline
{
    namespace
    {
        FStringView SourceFileName(FStringView Path)
        {
            for (int32 Index = Path.Len() - 1; Index >= 0; --Index)
            {
                if (Path[Index] == '/' || Path[Index] == '\\')
                {
                    return Path.Mid(Index + 1);
                }
            }
            return Path;
        }

        bool RuleMatches(const SImportRule& Rule, const FImportRequest& Request)
        {
            if (!Rule.bEnabled || Rule.Preset.IsNull())
            {
                return false;
            }
            const FStringView Source(*Request.SourcePath, Request.SourcePath.Len());
            const FStringView Destination(*Request.DestinationPath, Request.DestinationPath.Len());
            return (Rule.SourcePattern.IsEmpty() || MatchesWildcard(SourceFileName(Source), Rule.SourcePattern.View()))
                && (Rule.DestinationPattern.IsEmpty() || MatchesWildcard(Destination, Rule.DestinationPattern.View()));
        }

        bool ParsePatch(FStringView Text, FJsonValue& Out)
        {
            Out = FJsonValue::MakeObject();
            return Text.IsEmpty() || FJsonValue::Parse(Text, Out);
        }

        void CompleteFromDefaults(FProperty* Property, FJsonValue& Value);

        // A JSON load empties any array whose key is missing, so a partial struct is filled from its type's defaults first.
        void CompleteStructFromDefaults(CStruct* Struct, FJsonValue& Value)
        {
            if (Struct == nullptr || !Value.IsObject())
            {
                return;
            }
            for (FJsonMember& Member : Value.Members())
            {
                if (FProperty* Property = Struct->GetProperty(FName(Member.Key.View())))
                {
                    CompleteFromDefaults(Property, Member.Value);
                }
            }

            FInstancedStruct Defaults;
            Defaults.InitializeAs(Struct);
            if (Defaults.GetScriptStruct() == nullptr)
            {
                return;
            }
            FJsonValue Complete;
            FJsonStructuredArchive::SaveStruct(Complete, Struct, Defaults.GetMutableMemory());
            Complete.MergePatch(Value);
            Value = Lumina::Move(Complete);
        }

        void CompleteFromDefaults(FProperty* Property, FJsonValue& Value)
        {
            switch (Property->GetType())
            {
            case EPropertyTypeFlags::Vector:
                if (FProperty* Inner = static_cast<FArrayProperty*>(Property)->GetInternalProperty(); Inner != nullptr && Value.IsArray())
                {
                    for (FJsonValue& Element : Value.AsArray())
                    {
                        CompleteFromDefaults(Inner, Element);
                    }
                }
                break;

            case EPropertyTypeFlags::InstancedStruct:
                if (Value.IsObject() && Value["StructType"].IsString())
                {
                    CStruct* Type = ResolveInstancedStructType(static_cast<FInstancedStructProperty*>(Property)->GetMetaStruct(), FName(Value["StructType"].AsString()));
                    FJsonValue& Data = Value.FindOrAdd("Data");
                    if (!Data.IsObject())
                    {
                        Data = FJsonValue::MakeObject();
                    }
                    CompleteStructFromDefaults(Type, Data);
                }
                break;

            case EPropertyTypeFlags::Struct:
                CompleteStructFromDefaults(static_cast<FStructProperty*>(Property)->GetStruct(), Value);
                break;

            default:
                break;
            }
        }

        // Settings an importer no longer has are dropped rather than failing a reimport the asset cannot change.
        FJsonValue WithoutUnknownSettings(const CClass* ImporterClass, const FJsonValue& Patch)
        {
            FJsonValue Known = FJsonValue::MakeObject();
            for (const FJsonMember& Member : Patch.Members())
            {
                if (IsSetting(ImporterClass, Member.Key.View()))
                {
                    Known.Set(Member.Key.View(), Member.Value);
                }
                else
                {
                    LOG_WARN("[Import] '{}' is no longer a setting of {}, so it is ignored.", Member.Key.View(), ImporterClass->GetName());
                }
            }
            return Known;
        }

        void MergeSettings(const CClass* ImporterClass, FJsonValue& Settings, const FJsonValue& Patch)
        {
            FJsonValue Complete = Patch;
            for (FJsonMember& Member : Complete.Members())
            {
                if (FProperty* Property = ImporterClass->GetProperty(FName(Member.Key.View())))
                {
                    CompleteFromDefaults(Property, Member.Value);
                }
            }
            Settings.MergePatch(Complete);
        }

        bool LayPreset(const CClass* ImporterClass, const CImportPreset& Preset, FJsonValue& Settings, FString& OutError)
        {
            FJsonValue Patch;
            if (!ParsePatch(Preset.Settings.View(), Patch) || !Patch.IsObject())
            {
                OutError = Format("preset '{}' holds settings that are not a JSON object", Preset.GetName());
                return false;
            }
            MergeSettings(ImporterClass, Settings, WithoutUnknownSettings(ImporterClass, Patch));
            return true;
        }

        void LoadSettings(CImporter* Importer, const FJsonValue& Settings)
        {
            FJsonValue Copy = Settings;
            FJsonStructuredArchive::LoadStruct(Copy, Importer->GetClass(), Importer, true);
        }
    }

    bool IsSetting(const CClass* ImporterClass, FStringView Key)
    {
        return ImporterClass != nullptr && ImporterClass->GetProperty(FName(Key)) != nullptr;
    }

    FJsonValue SaveSettings(CImporter* Importer)
    {
        FJsonValue Settings = FJsonValue::MakeObject();
        FJsonStructuredArchive::SaveStruct(Settings, Importer->GetClass(), Importer, true);
        return Settings;
    }

    bool ApplySettings(CImporter* Importer, const FJsonValue& Patch, FString& OutError)
    {
        if (Patch.IsNull() || Patch.IsEmpty())
        {
            return true;
        }
        if (!Patch.IsObject())
        {
            OutError = "settings must be a JSON object";
            return false;
        }
        for (const FJsonMember& Member : Patch.Members())
        {
            if (!IsSetting(Importer->GetClass(), Member.Key.View()))
            {
                OutError = Format("'{}' is not a setting of {}", Member.Key.View(), Importer->GetClass()->GetName());
                return false;
            }
        }
        FJsonValue Settings = SaveSettings(Importer);
        MergeSettings(Importer->GetClass(), Settings, Patch);
        LoadSettings(Importer, Settings);
        return true;
    }

    FJsonValue SettingsFromDefaults(CImporter* Importer)
    {
        return FJsonValue::MakeMergePatch(SaveSettings(Importer->GetClass()->GetDefaultObject<CImporter>()), SaveSettings(Importer));
    }

    uint64 ComputeFingerprint(CImporter* Importer, const FString& Settings)
    {
        // XXH64, since the result is stored in packages and must not change between builds.
        uint64 Fingerprint = Hash::XXHash::GetHash64(*Settings, static_cast<size_t>(Settings.Len()));
        for (const TInstancedStruct<SImportProcessor>& Step : Importer->Processors)
        {
            if (const SImportProcessor* Processor = Step.Get())
            {
                const FString Identity = StructIdentity(Step.GetScriptStruct()).ToString();
                Fingerprint = Hash::XXHash::GetHash64(*Identity, static_cast<size_t>(Identity.Len()), Fingerprint);
                const uint32 Version = Processor->GetVersion();
                Fingerprint = Hash::XXHash::GetHash64(&Version, sizeof(Version), Fingerprint);
            }
        }
        return Fingerprint;
    }

    uint64 HashSourceFile(FStringView Path)
    {
        TVector64<uint8> Bytes;
        if (Path.IsEmpty() || !Filesystem::ReadFile(Bytes, Path))
        {
            return 0;
        }
        return Hash::XXHash::GetHash64(Bytes.GetData(), static_cast<size_t>(Bytes.Num()));
    }

    bool PresetAppliesTo(const CImportPreset* Preset, const CClass* ImporterClass)
    {
        return Preset != nullptr && Preset->Importer.IsValid() && ImporterClass != nullptr && ImporterClass->IsChildOf(Preset->Importer.Get());
    }

    bool ResolveSettings(CImporter* Importer, const FImportRequest& Request, const FImportSetup& Setup, FString& OutError)
    {
        CClass* ImporterClass = Importer->GetClass();
        Importer->Provenance = FImportProvenance();

        FJsonValue Settings = SaveSettings(ImporterClass->GetDefaultObject<CImporter>());
        for (const SImportRule& Rule : GetDefault<CImportSettings>()->Rules)
        {
            if (!RuleMatches(Rule, Request))
            {
                continue;
            }
            TStrongObjectPtr<CImportPreset> Preset = Rule.Preset.LoadSynchronous();
            if (!PresetAppliesTo(Preset.Get(), ImporterClass))
            {
                continue;
            }
            if (!LayPreset(ImporterClass, *Preset, Settings, OutError))
            {
                OutError = Format("rule '{}': {}", Rule.Name, OutError);
                return false;
            }
            Importer->Provenance.Rules.Add(Rule.Name.IsEmpty() ? Preset->GetName().ToString() : Rule.Name);
        }

        Importer->Provenance.Ruled = Settings;

        if (Setup.Preset.IsValid())
        {
            if (!PresetAppliesTo(Setup.Preset.Get(), ImporterClass))
            {
                OutError = Format("preset '{}' is not for {}", Setup.Preset->GetName(), ImporterClass->GetName());
                return false;
            }
            if (!LayPreset(ImporterClass, *Setup.Preset, Settings, OutError))
            {
                return false;
            }
            Importer->Provenance.Preset = Setup.Preset->GetGUID().ToString();
        }

        LoadSettings(Importer, Settings);
        Importer->Provenance.Base = SaveSettings(Importer);
        return ApplySettings(Importer, Setup.Overrides, OutError);
    }

    CImporter* CreateImporter(CClass* ImporterClass, const FImportRequest& Request, const FImportSetup& Setup, FString& OutError)
    {
        CImporter* Importer = CImporterRegistry::CreateImporterOfClass(ImporterClass);
        if (Importer == nullptr)
        {
            OutError = "no importer could be created";
            return nullptr;
        }
        if (!ResolveSettings(Importer, Request, Setup, OutError))
        {
            CImporterRegistry::DestroyImporter(Importer);
            return nullptr;
        }
        return Importer;
    }

    CImporter* CreateReimporter(CAsset* Asset, FStringView SourcePath, FImportRequest& OutRequest, FString& OutError)
    {
        if (Asset == nullptr)
        {
            OutError = "there is no asset to reimport";
            return nullptr;
        }

        CClass* ImporterClass = FindReimportClass(Asset);
        if (ImporterClass == nullptr)
        {
            OutError = Format("no importer can rebuild a {}", Asset->GetClass()->GetName());
            return nullptr;
        }

        const SImportRecord& Record = Asset->GetImportRecord();
        const FString Source = SourcePath.IsEmpty() ? ImporterClass->GetDefaultObject<CImporter>()->GetReimportSourcePath(Asset) : FString(SourcePath);
        if (Source.IsEmpty())
        {
            OutError = Format("'{}' has no source file on record", Asset->GetName());
            return nullptr;
        }

        CPackage* Package = Asset->GetPackage();
        OutRequest = FImportRequest{ FFixedString(*Source), Package != nullptr ? Package->GetPackagePath() : FFixedString(), true };

        FImportSetup Setup;
        if (const TOptional<FGuid> PresetGuid = FGuid::TryParse(Record.Preset.View()); PresetGuid.IsSet() && PresetGuid->IsValid())
        {
            Setup.Preset = TStrongObjectPtr<CImportPreset>(LoadObject<CImportPreset>(*PresetGuid));
            if (!Setup.Preset.IsValid())
            {
                LOG_WARN("[Import] '{}' was imported with a preset that no longer exists, so it reimports without it.", Asset->GetName());
            }
        }

        FJsonValue Overrides;
        if (!ParsePatch(Record.Overrides.View(), Overrides) || !Overrides.IsObject())
        {
            LOG_WARN("[Import] '{}' recorded settings that are not a JSON object, so it reimports without them.", Asset->GetName());
            Overrides = FJsonValue::MakeObject();
        }
        Setup.Overrides = WithoutUnknownSettings(ImporterClass, Overrides);
        return CreateImporter(ImporterClass, OutRequest, Setup, OutError);
    }

    CClass* FindReimportClass(CAsset* Asset)
    {
        if (Asset == nullptr)
        {
            return nullptr;
        }
        const SImportRecord& Record = Asset->GetImportRecord();
        CClass* Recorded = Record.IsSet() ? FindObject<CClass>(Record.Importer) : nullptr;
        if (Recorded != nullptr && Recorded->GetDefaultObject<CImporter>()->CanReimport(Asset->GetClass()))
        {
            return Recorded;
        }
        CImporter* Reimporter = CImporterRegistry::Get().FindReimporter(Asset->GetClass());
        return Reimporter != nullptr ? Reimporter->GetClass() : nullptr;
    }

    FString FindSourcePath(CAsset* Asset)
    {
        CClass* ImporterClass = FindReimportClass(Asset);
        return ImporterClass != nullptr ? ImporterClass->GetDefaultObject<CImporter>()->GetReimportSourcePath(Asset) : FString();
    }

    EImportStatus GetImportStatus(CAsset* Asset, FString& OutDetail)
    {
        if (Asset == nullptr || !Asset->GetImportRecord().IsSet())
        {
            return EImportStatus::NotImported;
        }

        FImportRequest Request;
        CImporter* Importer = CreateReimporter(Asset, FStringView(), Request, OutDetail);
        if (Importer == nullptr)
        {
            return EImportStatus::SourceMissing;
        }

        const SImportRecord& Record = Asset->GetImportRecord();
        const FStringView Source(*Request.SourcePath, Request.SourcePath.Len());
        const uint64 Fingerprint = ComputeFingerprint(Importer, SettingsFromDefaults(Importer).ToString());
        CImporterRegistry::DestroyImporter(Importer);

        if (!Filesystem::Exists(Source))
        {
            OutDetail = Format("the source file '{}' is missing", Source);
            return EImportStatus::SourceMissing;
        }
        if (HashSourceFile(Source) != Record.SourceHash)
        {
            OutDetail = Format("'{}' changed since the last import", SourceFileName(Source));
            return EImportStatus::SourceChanged;
        }
        if (Fingerprint != Record.Fingerprint)
        {
            OutDetail = "its rules, preset or processors now resolve to different settings";
            return EImportStatus::SettingsChanged;
        }
        return EImportStatus::UpToDate;
    }

    bool IsOutOfDate(EImportStatus Status)
    {
        return Status == EImportStatus::SourceChanged || Status == EImportStatus::SettingsChanged;
    }

    TVector<CAsset*> FindImportedAssets(FStringView Folder)
    {
        while (Folder.Len() > 1 && Folder[Folder.Len() - 1] == '/')
        {
            Folder = Folder.Mid(0, Folder.Len() - 1);
        }

        THashMap<FName, bool> Reimportable;
        auto InFolder = [Folder](FStringView Path)
        {
            return Path.StartsWith(Folder) && (Path.Len() == Folder.Len() || Path[Folder.Len()] == '/' || Path[Folder.Len()] == '.');
        };
        auto CanReimport = [&Reimportable](const FName& ClassName)
        {
            if (const bool* Known = Reimportable.Find(ClassName))
            {
                return *Known;
            }
            const CClass* Class = FindObject<CClass>(ClassName);
            return Reimportable[ClassName] = Class != nullptr && CImporterRegistry::Get().FindReimporter(Class) != nullptr;
        };

        TVector<CAsset*> Assets;
        for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([&](const FAssetData& Candidate) { return InFolder(Candidate.Path.View()) && CanReimport(Candidate.AssetClass); }))
        {
            if (CAsset* Asset = Cast<CAsset>(LoadObject<CObject>(Data->AssetGUID)); Asset != nullptr && Asset->GetImportRecord().IsSet())
            {
                Assets.Add(Asset);
            }
        }
        return Assets;
    }

    const char* ToString(EImportStatus Status)
    {
        switch (Status)
        {
        case EImportStatus::NotImported:     return "NotImported";
        case EImportStatus::UpToDate:        return "UpToDate";
        case EImportStatus::SourceChanged:   return "SourceChanged";
        case EImportStatus::SettingsChanged: return "SettingsChanged";
        case EImportStatus::SourceMissing:   return "SourceMissing";
        }
        return "Unknown";
    }

    CImportPreset* FindProvenancePreset(const CImporter* Importer)
    {
        const TOptional<FGuid> Guid = FGuid::TryParse(Importer->Provenance.Preset.View());
        return Guid.IsSet() && Guid->IsValid() ? LoadObject<CImportPreset>(*Guid) : nullptr;
    }

    TVector<CImportPreset*> FindPresetsFor(const CClass* ImporterClass)
    {
        const FName PresetClass = CImportPreset::StaticClass()->GetName();
        TVector<CImportPreset*> Presets;
        for (const FAssetDataPtr& Data : FAssetRegistry::Get().FindByPredicate([&](const FAssetData& Candidate) { return Candidate.AssetClass == PresetClass; }))
        {
            CImportPreset* Preset = LoadObject<CImportPreset>(Data->AssetGUID);
            if (PresetAppliesTo(Preset, ImporterClass))
            {
                Presets.Add(Preset);
            }
        }
        return Presets;
    }

    TStrongObjectPtr<CImportPreset> CreatePreset(CImporter* Importer, FStringView PackagePath, FString& OutError)
    {
        TStrongObjectPtr<CImportPreset> Preset = CFactory::CreateNewOf<CImportPreset>(PackagePath);
        if (Preset == nullptr)
        {
            OutError = Format("a preset could not be created at '{}'", PackagePath);
            return {};
        }
        if (!SavePreset(Preset.Get(), Importer, OutError))
        {
            CPackage* Package = Preset->GetPackage();
            Preset.Reset();
            CFactory::DiscardNewPackage(Package);
            return {};
        }
        FAssetRegistry::Get().AssetCreated(Preset.Get());
        return Preset;
    }

    bool SavePreset(CImportPreset* Preset, CImporter* Importer, FString& OutError)
    {
        Preset->Importer = Importer->GetClass();
        Preset->Settings = SettingsFromDefaults(Importer).ToString();

        CPackage* Package = Preset->GetPackage();
        if (Package == nullptr || !CPackage::SavePackage(Package, Package->GetPackagePath()))
        {
            OutError = Format("the preset '{}' could not be saved", Preset->GetName());
            return false;
        }
        return true;
    }
}
