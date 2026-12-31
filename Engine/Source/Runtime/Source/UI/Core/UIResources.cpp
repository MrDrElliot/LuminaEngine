#include "UIResources.h"

#include "FileSystem/FileSystem.h"

#include <charconv>

namespace Lumina
{
    namespace
    {
        constexpr FStringView kDrawingFile = ".svg";
        constexpr FStringView kCropMark = "#crop";
        constexpr FStringView kGlyphMark = "glyph:";

        // Written as path.svg#crop?w=64&h=64, where the last two parts may be missing.
        struct FDrawingPath
        {
            FName        File;
            bool         bCropped = false;
            FUIntVector2 Pixels{ 0u, 0u };

            explicit FDrawingPath(FName Path)
            {
                FStringView Text(*Path);
                if (const int32 Query = Text.Find("?w="); Query >= 0)
                {
                    const char* End = Text.GetData() + Text.Len();
                    const char* Next = std::from_chars(Text.GetData() + Query + 3, End, Pixels.x).ptr;
                    if (End - Next > 3)
                    {
                        std::from_chars(Next + 3, End, Pixels.y);
                    }
                    Text = Text.Left(Query);
                }
                bCropped = Text.EndsWith(kCropMark);
                Text = bCropped ? Text.Left(Text.Len() - kCropMark.Len()) : Text;
                File = Text.EndsWith(kDrawingFile) ? FName(Text) : FName();
            }

            NODISCARD bool IsSized() const { return Pixels.x > 0 && Pixels.y > 0; }
        };

        uint64 HashNode(const FUIMarkupNode& Node)
        {
            uint64 Hash = Containers::HashBytes(Node.Text.GetData(), Node.Text.Len());
            Hash = Containers::CombineHash(Hash, GetTypeHash(Node.Tag));
            for (const FUIAttribute& Attribute : Node.Attributes)
            {
                Hash = Containers::CombineHash(Containers::CombineHash(Hash, GetTypeHash(Attribute.Name)), Containers::HashBytes(Attribute.Value.GetData(), Attribute.Value.Len()));
            }
            for (const FUIMarkupNode& Child : Node.Children)
            {
                Hash = Containers::CombineHash(Hash, HashNode(Child));
            }
            return Hash;
        }
    }

    template<typename T, typename TParse>
    TSharedPtr<const T> FUIResources::FindFile(THashMap<FName, TFile<T>>& Files, FName Path, TVector<FUIDiagnostic>& Out, TParse&& Parse)
    {
        FScopeLock Guard(FileLock);
        TFile<T>* File = Files.Find(Path);
        if (!File)
        {
            File = &Files.FindOrAdd(Path);
            FString Text;
            if (VFS::ReadFile(Text, *Path))
            {
                File->Parsed = Parse(Text, File->Problems);
            }
            else
            {
                File->Problems.Add({ true, Format("Could not read '{}'", *Path) });
            }
        }
        for (const FUIDiagnostic& Problem : File->Problems)
        {
            Out.Add(Problem);
        }
        return File->Parsed;
    }

    TSharedPtr<const FUIMarkup> FUIResources::FindMarkup(FName Path, TVector<FUIDiagnostic>& Out)
    {
        return FindFile(Pages, Path, Out, [&](FStringView Text, TVector<FUIDiagnostic>& Problems) { return FUIMarkup::Parse(Text, Path, Problems); });
    }

    TSharedPtr<const FUIStyleSheet> FUIResources::FindSheet(FName Path, TVector<FUIDiagnostic>& Out)
    {
        return FindFile(Sheets, Path, Out, [&](FStringView Text, TVector<FUIDiagnostic>& Problems) { return FUIStyleSheet::Parse(Text, Path, Problems); });
    }

    TSharedPtr<const FUIDrawing> FUIResources::FindDrawing(FName Path, TVector<FUIDiagnostic>& Out)
    {
        {
            FScopeLock Guard(FileLock);
            if (const TSharedPtr<const FUIDrawing>* Own = OwnDrawings.Find(Path))
            {
                return *Own;
            }
        }
        return FindFile(Drawings, Path, Out, [&](FStringView Text, TVector<FUIDiagnostic>& Problems) { return FUIDrawing::Parse(Text, Path, Problems); });
    }

    FName FUIResources::AddDrawing(const FUIMarkupNode& Root, FName Page, TVector<FUIDiagnostic>& Out)
    {
        const FName Path(Format("drawing:{:016x}{}", HashNode(Root), kDrawingFile));
        FScopeLock Guard(FileLock);
        if (!OwnDrawings.Contains(Path))
        {
            OwnDrawings.FindOrAdd(Path) = FUIDrawing::Make(Root, Page, Out);
        }
        return Path;
    }

    FName FUIResources::SizedPath(FName Drawing, FVector2 Size)
    {
        // Small ones are made for every size, and larger ones a little too large, so that one growing over time does not leave hundreds behind.
        constexpr float kExactUpTo = 128.0f;
        constexpr float kLargest = 4096.0f;
        constexpr float kStepsPerDouble = 4.0f;
        const float Longest = Math::Max(Size.x, Size.y);
        const float Wanted = Longest <= kExactUpTo ? Longest : Math::Min(Math::Pow(2.0f, Math::Ceil(Math::Log2(Longest) * kStepsPerDouble) / kStepsPerDouble), kLargest);
        const FVector2 Pixels = Size * (Wanted / Math::Max(Longest, 1.0f));
        return FName(Format("{}?w={}&h={}", Drawing, Math::Max(int32(Math::Round(Pixels.x)), 1), Math::Max(int32(Math::Round(Pixels.y)), 1)));
    }

    FName FUIResources::GlyphPath(int32 Index) { return FName(Format("{}{}", kGlyphMark, Index)); }

    bool FUIResources::MakePixels(FName Path, FUIPixels& Out)
    {
        if (const FStringView Text(*Path); Text.StartsWith(kGlyphMark))
        {
            int32 Index = 0;
            std::from_chars(Text.GetData() + kGlyphMark.Len(), Text.GetData() + Text.Len(), Index);
            return Fonts.FindColored(Index, Out);
        }
        const FDrawingPath Asked(Path);
        TVector<FUIDiagnostic> Problems;
        const TSharedPtr<const FUIDrawing> Drawing = Asked.File.IsNone() || !Asked.IsSized() ? nullptr : FindDrawing(Asked.File, Problems);
        if (!Drawing)
        {
            return false;
        }
        LUMINA_PROFILE_SECTION("Draw SVG");
        Out.Size = Asked.Pixels;
        Drawing->Draw(Out.Size, Asked.bCropped, Out.Colors);
        return true;
    }

    void FUIResources::RedrawDrawings()
    {
        TVector<FUIImage*> Old;
        {
            FReadScopeLock Guard(ImageLock);
            for (const auto& [Path, Image] : Images)
            {
                if (!FDrawingPath(Path).File.IsNone())
                {
                    Old.Add(Image.Get());
                }
            }
        }
        for (FUIImage* Image : Old)
        {
            ReadImage(*Image);
        }
    }

    void FUIResources::ReadImage(FUIImage& Image)
    {
        const FDrawingPath Asked(Image.Path);
        Image.bDrawing = !Asked.File.IsNone() && !Asked.IsSized();
        if (!Image.bDrawing)
        {
            if (ImageLoader)
            {
                std::ignore = ImageLoader(Image.Path, Image);
            }
            return;
        }
        TVector<FUIDiagnostic> Problems;
        const TSharedPtr<const FUIDrawing> Drawing = FindDrawing(Asked.File, Problems);
        Image.Size = Drawing ? Drawing->GetSize(Asked.bCropped) : FVector2(0.0f, 0.0f);
        for (const FUIDiagnostic& Problem : Problems)
        {
            LOG_WARN("[UI] {}", Problem.Message);
        }
    }

    void FUIResources::Forget(FName Path)
    {
        FScopeLock Guard(FileLock);
        Pages.Remove(Path);
        Sheets.Remove(Path);
        Drawings.Remove(Path);
    }

    void FUIResources::ForgetFiles()
    {
        FScopeLock Guard(FileLock);
        Pages.Reset();
        Sheets.Reset();
        Drawings.Reset();
    }

    const FUIImage* FUIResources::FindImage(FName Path)
    {
        {
            FReadScopeLock Guard(ImageLock);
            if (const TUniquePtr<FUIImage>* Image = Images.Find(Path))
            {
                return Image->Get();
            }
        }
        FWriteScopeLock Guard(ImageLock);
        Wanted.AddUnique(Path);
        return nullptr;
    }

    const FUIImage* FUIResources::LoadImage(FName Path)
    {
        if (const FUIImage* Image = FindImage(Path))
        {
            return Image;
        }
        auto Loaded = MakeUnique<FUIImage>();
        Loaded->Path = Path;
        ReadImage(*Loaded);
        FWriteScopeLock Guard(ImageLock);
        Wanted.Remove(Path);
        TUniquePtr<FUIImage>& Slot = Images[Path];
        Slot = std::move(Loaded);
        return Slot.Get();
    }

    void FUIResources::ForEachImage(TFunctionRef<void(const FUIImage& Image)> Function) const
    {
        FReadScopeLock Guard(ImageLock);
        for (const auto& [Path, Image] : Images)
        {
            Function(*Image);
        }
    }

    void FUIResources::LoadWantedImages()
    {
        TVector<FName> Paths;
        {
            FWriteScopeLock Guard(ImageLock);
            std::swap(Paths, Wanted);
        }
        for (const FName Path : Paths)
        {
            std::ignore = LoadImage(Path);
        }
    }

    bool FUIResources::RetryImages(TFunctionRef<bool(FName Path)> Exists)
    {
        TVector<FUIImage*> Missing;
        {
            FReadScopeLock Guard(ImageLock);
            for (const auto& [Path, Image] : Images)
            {
                if (Image->Size == FVector2(0.0f, 0.0f))
                {
                    Missing.Add(Image.Get());
                }
            }
        }
        bool bLoaded = false;
        for (FUIImage* Image : Missing)
        {
            bLoaded |= ImageLoader && Exists(Image->Path) && ImageLoader(Image->Path, *Image);
        }
        return bLoaded;
    }
}
