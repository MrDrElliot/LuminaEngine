#include "UIResources.h"

#include "FileSystem/FileSystem.h"

namespace Lumina
{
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

    void FUIResources::Forget(FName Path)
    {
        FScopeLock Guard(FileLock);
        Pages.Remove(Path);
        Sheets.Remove(Path);
    }

    void FUIResources::ForgetFiles()
    {
        FScopeLock Guard(FileLock);
        Pages.Reset();
        Sheets.Reset();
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
        if (ImageLoader)
        {
            std::ignore = ImageLoader(Path, *Loaded);
        }
        FWriteScopeLock Guard(ImageLock);
        Wanted.Remove(Path);
        TUniquePtr<FUIImage>& Slot = Images[Path];
        Slot = std::move(Loaded);
        return Slot.Get();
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
