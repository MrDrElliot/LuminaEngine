#include "CodeDrop.h"

#include "Containers/Algorithm.h"
#include "Containers/StringFormat.h"
#include "FileSystem/FileSystem.h"
#include "Tools/UI/ImGui/ImGuiDragDrop.h"
#include "World/Entity/Components/NameComponent.h"
#include "World/World.h"

namespace Lumina::CodeDrop
{
    namespace
    {
        enum class ESyntax : uint8
        {
            PlainText,
            Json,
            CSharp,
            Cpp,
        };

        ESyntax SyntaxOf(FStringView FileName)
        {
            const FStringView Extension = VFS::Extension(FileName);
            if (Extension == ".cs")
            {
                return ESyntax::CSharp;
            }
            if (Extension == ".json")
            {
                return ESyntax::Json;
            }
            constexpr FStringView CppExtensions[] = { ".h", ".hpp", ".cpp", ".inl" };
            return Algo::Contains(CppExtensions, Extension) ? ESyntax::Cpp : ESyntax::PlainText;
        }

        FString Quote(FStringView Text)
        {
            FString Quoted = "\"";
            for (const char C : Text)
            {
                if (C == '"' || C == '\\')
                {
                    Quoted += '\\';
                }
                Quoted += C;
            }
            Quoted += '"';
            return Quoted;
        }

        FString MakeIdentifier(FStringView Name)
        {
            FString Identifier;
            for (const char C : Name)
            {
                const bool bDigit = C >= '0' && C <= '9';
                if (bDigit || C == '_' || (C >= 'a' && C <= 'z') || (C >= 'A' && C <= 'Z'))
                {
                    if (bDigit && Identifier.IsEmpty())
                    {
                        Identifier += '_';
                    }
                    Identifier += C;
                }
            }
            return Identifier.IsEmpty() ? FString("Dropped") : Identifier;
        }

        FString MakeAssetText(ESyntax Syntax, const DragDrop::FPayload& Payload, bool bDeclare)
        {
            const FStringView Path = VFS::RemoveExtension(Payload.AssetPath);
            const FString Identifier = MakeIdentifier(VFS::AssetName(Payload.AssetPath));
            switch (Syntax)
            {
            case ESyntax::CSharp:
                return bDeclare
                    ? FString(Lumina::Format("[Property(Editable)] public {}? {};", Payload.AssetClassName, Identifier))
                    : FString(Lumina::Format("LoadObject<{}>({})", Payload.AssetClassName, Quote(Path)));
            case ESyntax::Cpp:
                return bDeclare
                    ? FString(Lumina::Format("PROPERTY(Editable) TStrongObjectPtr<{}> {};", Payload.AssetClassName, Identifier))
                    : FString(Lumina::Format("LoadObject<{}>({})", Payload.AssetClassName, Quote(Path)));
            case ESyntax::Json:
                return Quote(Path);
            default:
                return FString(Path);
            }
        }

        FString MakeEntityText(ESyntax Syntax, const DragDrop::FPayload& Payload, bool bDeclare)
        {
            const SNameComponent* Name = Payload.World != nullptr ? Payload.World->GetEntityRegistry().TryGet<ECS::Read<SNameComponent>>(Payload.Entity) : nullptr;
            if (Name == nullptr)
            {
                return {};
            }

            const FString EntityName = Name->Name.ToString();
            switch (Syntax)
            {
            case ESyntax::CSharp:
                return bDeclare
                    ? FString(Lumina::Format("[Property(Editable)] public FEntity {};", MakeIdentifier(EntityName)))
                    : FString(Lumina::Format("World.GetEntityByName({})", Quote(EntityName)));
            case ESyntax::Cpp:
                return bDeclare
                    ? FString(Lumina::Format("PROPERTY(Editable) ECS::FEntity {} = ECS::NullEntity;", MakeIdentifier(EntityName)))
                    : FString(Lumina::Format("GetWorld()->GetEntityByName({})", Quote(EntityName)));
            case ESyntax::Json:
                return Quote(EntityName);
            default:
                return EntityName;
            }
        }
    }

    FString MakeText(FStringView FileName, const DragDrop::FPayload& Payload, bool bDeclare)
    {
        const ESyntax Syntax = SyntaxOf(FileName);
        switch (Payload.Kind)
        {
        case DragDrop::EPayloadKind::Asset:
            return MakeAssetText(Syntax, Payload, bDeclare);
        case DragDrop::EPayloadKind::Entity:
            return MakeEntityText(Syntax, Payload, bDeclare);
        case DragDrop::EPayloadKind::File:
            return Syntax == ESyntax::PlainText ? FString(Payload.FilePath.View()) : Quote(Payload.FilePath);
        default:
            return {};
        }
    }
}
