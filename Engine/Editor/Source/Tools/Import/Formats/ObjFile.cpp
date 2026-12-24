#include "EditorPCH.h"
#include "ObjFile.h"

#include <charconv>
#include <cmath>

#include "Containers/Algorithm.h"
#include "Containers/HashTable.h"
#include "Containers/StringFormat.h"
#include "FileSystem/FileSystem.h"
#include "Log/Log.h"
#include "Modeling/PolyGeometry.h"
#include "Paths/Paths.h"
#include "Platform/Filesystem/PlatformFilesystem.h"

namespace Lumina::Import
{
    namespace
    {
        // Hands out one line at a time, joining the ones a trailing backslash continues.
        class FObjLines
        {
        public:

            explicit FObjLines(FStringView InText)
                : Text(InText.StartsWith("\xEF\xBB\xBF") ? InText.Mid(3) : InText)
            {
            }

            bool Next(FStringView& OutLine)
            {
                if (Text.IsEmpty())
                {
                    return false;
                }

                OutLine = TakeLine();
                if (!OutLine.EndsWith('\\'))
                {
                    return true;
                }

                Joined.Reset();
                while (OutLine.EndsWith('\\'))
                {
                    Joined.Append(OutLine.LeftChop(1)).AppendChar(' ');
                    OutLine = Text.IsEmpty() ? FStringView() : TakeLine();
                }
                Joined.Append(OutLine);
                OutLine = Joined.View();
                return true;
            }

        private:

            FStringView TakeLine()
            {
                int32 End = 0;
                while (End < Text.Len() && Text[End] != '\n' && Text[End] != '\r')
                {
                    ++End;
                }

                const FStringView Line = Text.Left(End).TrimStartAndEnd();
                const bool bCarriageReturn = Text.Mid(End).StartsWith("\r\n");
                Text = Text.Mid(End + (bCarriageReturn ? 2 : 1));
                return Line;
            }

            FStringView Text;
            FString     Joined;
        };

        FStringView NextToken(FStringView& Rest)
        {
            Rest = Rest.TrimStart();
            int32 End = 0;
            while (End < Rest.Len() && Rest[End] != ' ' && Rest[End] != '\t')
            {
                ++End;
            }
            const FStringView Token = Rest.Left(End);
            Rest = Rest.Mid(End).TrimStart();
            return Token;
        }

        bool ReadFloat(FStringView Token, float& Out)
        {
            if (Token.StartsWith('+'))
            {
                Token = Token.Mid(1);
            }
            float Value = 0.0f;
            const auto [End, Error] = std::from_chars(Token.GetData(), Token.GetData() + Token.Len(), Value);
            if (Error != std::errc() || !std::isfinite(Value))
            {
                return false;
            }
            Out = Value;
            return true;
        }

        float NextFloat(FStringView& Rest, float Default = 0.0f)
        {
            float Value = Default;
            ReadFloat(NextToken(Rest), Value);
            return Value;
        }

        FVector3 NextVector(FStringView& Rest)
        {
            const float X = NextFloat(Rest);
            const float Y = NextFloat(Rest);
            return FVector3(X, Y, NextFloat(Rest));
        }

        // The format lets a color stop after red, which then stands for all three.
        FVector3 NextColor(FStringView& Rest)
        {
            const float Red   = NextFloat(Rest);
            const float Green = NextFloat(Rest, Red);
            return FVector3(Red, Green, NextFloat(Rest, Red));
        }

        // Counts from one, or backward from the newest element when negative.
        int32 ResolveIndex(int32 Written, int32 Count)
        {
            const int32 Index = Written > 0 ? Written - 1 : Written < 0 ? Count + Written : Constants::kIndexNone;
            return Index >= 0 ? Index : Constants::kIndexNone;
        }

        // The file name is whatever follows the options, spaces included.
        FStringView ReadTextureName(FStringView Rest)
        {
            struct FOption
            {
                FStringView Name;
                int32       Required;
                int32       OptionalNumbers;
            };
            static constexpr FOption kOptions[] =
            {
                { "-blendu", 1, 0 }, { "-blendv", 1, 0 }, { "-boost", 1, 0 }, { "-mm", 2, 0 },   { "-o", 1, 2 },
                { "-s", 1, 2 },      { "-t", 1, 2 },      { "-texres", 1, 0 }, { "-clamp", 1, 0 }, { "-bm", 1, 0 },
                { "-imfchan", 1, 0 }, { "-type", 1, 0 },  { "-colorspace", 1, 0 },
            };

            while (Rest.StartsWith('-'))
            {
                FStringView After = Rest;
                const FStringView Name = NextToken(After);
                const FOption* Option = Algo::FindIf(kOptions, [Name](const FOption& Candidate) { return Candidate.Name == Name; });
                if (Option == std::end(kOptions))
                {
                    break;
                }

                for (int32 i = 0; i < Option->Required; ++i)
                {
                    NextToken(After);
                }
                for (int32 i = 0; i < Option->OptionalNumbers; ++i)
                {
                    FStringView Ahead = After;
                    float Ignored = 0.0f;
                    if (!ReadFloat(NextToken(Ahead), Ignored))
                    {
                        break;
                    }
                    After = Ahead;
                }
                Rest = After;
            }
            return Rest;
        }

        void ReadMaterialLibrary(FStringView Text, TVector<FObjFile::FMaterial>& OutMaterials)
        {
            bool bHasDiffuse  = false;
            bool bHasDissolve = false;

            FObjLines Lines(Text);
            for (FStringView Rest; Lines.Next(Rest);)
            {
                const FStringView Key = NextToken(Rest);
                if (Key == "newmtl")
                {
                    OutMaterials.AddDefaultedGetRef().Name = FString(Rest);
                    bHasDiffuse = bHasDissolve = false;
                    continue;
                }
                if (OutMaterials.IsEmpty())
                {
                    continue;
                }

                FObjFile::FMaterial& Material = OutMaterials.Last();
                if (Key == "Kd")
                {
                    Material.Diffuse = NextColor(Rest);
                    bHasDiffuse = true;
                }
                else if (Key == "map_Kd")
                {
                    Material.DiffuseMap = FString(ReadTextureName(Rest));
                    if (!bHasDiffuse)
                    {
                        Material.Diffuse = FVector3(0.6f);
                    }
                }
                else if (Key == "d")
                {
                    if (Rest.StartsWith("-halo"))
                    {
                        NextToken(Rest);
                    }
                    Material.Dissolve = NextFloat(Rest, 1.0f);
                    bHasDissolve = true;
                }
                else if (Key == "Tr" && !bHasDissolve)
                {
                    Material.Dissolve = 1.0f - NextFloat(Rest);
                }
                else if (Key == "Ke")       { Material.Emission     = NextColor(Rest); }
                else if (Key == "Ns")       { Material.Shininess    = NextFloat(Rest); }
                else if (Key == "Pr")       { Material.Roughness    = NextFloat(Rest); }
                else if (Key == "Pm")       { Material.Metallic     = NextFloat(Rest); }
                else if (Key == "norm")     { Material.NormalMap    = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Ke")   { Material.EmissionMap  = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Ka")   { Material.AmbientMap   = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Ks")   { Material.SpecularMap  = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Ns")   { Material.ShininessMap = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Pm")   { Material.MetallicMap  = FString(ReadTextureName(Rest)); }
                else if (Key == "map_Pr")   { Material.RoughnessMap = FString(ReadTextureName(Rest)); }
                else if (Key == "bump" || Key == "map_bump" || Key == "map_Bump")
                {
                    Material.BumpMap = FString(ReadTextureName(Rest));
                }
            }
        }

        class FObjParser
        {
        public:

            FObjParser(FObjFile& InFile, FStringView InPath)
                : File(InFile)
                , Path(InPath)
            {
            }

            void Parse(FStringView Text)
            {
                FObjLines Lines(Text);
                for (FStringView Rest; Lines.Next(Rest);)
                {
                    const FStringView Key = NextToken(Rest);
                    if (Key == "v")           { File.Positions.Add(NextVector(Rest)); }
                    else if (Key == "vn")     { File.Normals.Add(NextVector(Rest)); }
                    else if (Key == "vt")
                    {
                        const float U = NextFloat(Rest);
                        File.UVs.Add(FVector2(U, NextFloat(Rest)));
                    }
                    else if (Key == "f")      { AddFace(Rest); }
                    else if (Key == "usemtl") { UseMaterial(Rest); }
                    else if (Key == "mtllib") { LoadMaterials(Rest); }
                    else if (Key == "o")      { BeginShape(FString(Rest)); }
                    else if (Key == "g")      { BeginShape(JoinTokens(Rest)); }
                }
                BuildSurfaces();
            }

        private:

            struct FFace
            {
                int32 FirstCorner;
                int32 CornerCount;
                int32 Shape;
                int32 Material;
            };

            static FString JoinTokens(FStringView Rest)
            {
                FString Joined;
                while (!Rest.IsEmpty())
                {
                    if (!Joined.IsEmpty())
                    {
                        Joined.AppendChar(' ');
                    }
                    Joined.Append(NextToken(Rest));
                }
                return Joined;
            }

            void BeginShape(FString&& Name)
            {
                ShapeName  = Move(Name);
                bShapeOpen = false;
            }

            void UseMaterial(FStringView Name)
            {
                const int32* Found = MaterialByName.Find(Name);
                Material = Found != nullptr ? *Found : Constants::kIndexNone;
                if (Found == nullptr)
                {
                    LOG_WARN("[OBJ] '{}' uses material '{}', which none of its material files define.", Path, Name);
                }
            }

            bool TryLoadLibrary(FStringView Name)
            {
                FString Text;
                if (Name.IsEmpty() || !Filesystem::ReadFile(Text, Paths::Combine(VFS::Parent(Path), Name)))
                {
                    return false;
                }

                const int32 First = File.Materials.Num();
                ReadMaterialLibrary(Text.View(), File.Materials);
                for (int32 i = First; i < File.Materials.Num(); ++i)
                {
                    MaterialByName.TryAdd(File.Materials[i].Name, i);
                }
                return true;
            }

            // The line may name several files, or one whose name has spaces in it.
            void LoadMaterials(FStringView Names)
            {
                bool bLoaded = TryLoadLibrary(Names);
                for (FStringView Rest = Names; !bLoaded && !Rest.IsEmpty();)
                {
                    FString Name(NextToken(Rest));
                    while (Name.EndsWith("\\") && !Rest.IsEmpty())
                    {
                        Name[Name.Len() - 1] = ' ';
                        Name.Append(NextToken(Rest));
                    }
                    bLoaded = TryLoadLibrary(Name.View());
                }
                if (!bLoaded)
                {
                    LOG_WARN("[OBJ] '{}' names the material file '{}', which could not be read.", Path, Names);
                }
            }

            void AddFace(FStringView Rest)
            {
                if (!bShapeOpen)
                {
                    File.ShapeNames.Add(ShapeName);
                    bShapeOpen = true;
                }

                const int32 First = Corners.Num();
                while (!Rest.IsEmpty() && !Rest.StartsWith('#'))
                {
                    const FStringView Token = NextToken(Rest);
                    const char* Cursor = Token.GetData();
                    const char* const End = Cursor + Token.Len();

                    int32 Written[3] = { 0, 0, 0 };
                    for (int32& Index : Written)
                    {
                        Cursor = std::from_chars(Cursor, End, Index).ptr;
                        if (Cursor == End || *Cursor != '/')
                        {
                            break;
                        }
                        ++Cursor;
                    }

                    Corners.Emplace(ResolveIndex(Written[0], File.Positions.Num()),
                                    ResolveIndex(Written[1], File.UVs.Num()),
                                    ResolveIndex(Written[2], File.Normals.Num()));
                }
                Faces.Emplace(First, Corners.Num() - First, File.ShapeNames.Num() - 1, Material);
            }

            // Runs once the whole file is read, since a face may name a vertex written after it.
            void BuildSurfaces()
            {
                int32 BrokenFaces = 0;
                for (const FFace& Face : Faces)
                {
                    const TSpan<FObjFile::FCorner> Loop(Corners.GetData() + Face.FirstCorner, Face.CornerCount);
                    const bool bBroken = Algo::AnyOf(Loop, [this](const FObjFile::FCorner& Corner) { return !File.Positions.IsValidIndex(Corner.Position); });
                    BrokenFaces += bBroken ? 1 : 0;
                    if (bBroken || Loop.Num() < 3)
                    {
                        continue;
                    }

                    for (FObjFile::FCorner& Corner : Loop)
                    {
                        Corner.UV     = File.UVs.IsValidIndex(Corner.UV) ? Corner.UV : Constants::kIndexNone;
                        Corner.Normal = File.Normals.IsValidIndex(Corner.Normal) ? Corner.Normal : Constants::kIndexNone;
                    }

                    Triangulate(Loop);
                    TVector<FObjFile::FCorner>& Out = SurfaceFor(Face).Corners;
                    for (uint32 Index : Triangles)
                    {
                        Out.Add(Loop[Index]);
                    }
                }

                if (BrokenFaces > 0)
                {
                    LOG_WARN("[OBJ] '{}': skipped {} face(s) that name vertices the file does not have.", Path, BrokenFaces);
                }
            }

            void Triangulate(TSpan<const FObjFile::FCorner> Loop)
            {
                Triangles.Reset();
                if (Loop.Num() == 3)
                {
                    Triangles.Append({ 0u, 1u, 2u });
                    return;
                }

                LoopPositions.Reset();
                for (const FObjFile::FCorner& Corner : Loop)
                {
                    LoopPositions.Add(File.Positions[Corner.Position]);
                }

                if (Loop.Num() > 4)
                {
                    PolyGeometry::TriangulatePolygon(LoopPositions, Triangles);
                }
                else if (Math::LengthSquared(LoopPositions[2] - LoopPositions[0]) < Math::LengthSquared(LoopPositions[3] - LoopPositions[1]))
                {
                    Triangles.Append({ 0u, 1u, 2u, 0u, 2u, 3u });
                }
                else
                {
                    Triangles.Append({ 0u, 1u, 3u, 1u, 2u, 3u });
                }
            }

            // Shapes arrive in order, so only the surfaces at the end can belong to this one.
            FObjFile::FSurface& SurfaceFor(const FFace& Face)
            {
                for (int32 i = File.Surfaces.Num() - 1; i >= 0 && File.Surfaces[i].Shape == Face.Shape; --i)
                {
                    if (File.Surfaces[i].Material == Face.Material)
                    {
                        return File.Surfaces[i];
                    }
                }

                FObjFile::FSurface& Surface = File.Surfaces.AddDefaultedGetRef();
                Surface.Shape    = Face.Shape;
                Surface.Material = Face.Material;
                return Surface;
            }

            FObjFile&                  File;
            FStringView                Path;

            THashMap<FString, int32>   MaterialByName;
            TVector<FObjFile::FCorner> Corners;
            TVector<FFace>             Faces;
            TVector<FVector3>          LoopPositions;
            TVector<uint32>            Triangles;

            FString                    ShapeName;
            int32                      Material   = Constants::kIndexNone;
            bool                       bShapeOpen = false;
        };
    }

    bool FObjFile::Load(FStringView Path, FString& OutReason)
    {
        FString Text;
        if (!Filesystem::ReadFile(Text, Path))
        {
            OutReason = "the file could not be read.";
            return false;
        }

        FObjParser(*this, Path).Parse(Text.View());
        if (Surfaces.IsEmpty())
        {
            OutReason = "it has no faces to import.";
            return false;
        }
        return true;
    }
}
