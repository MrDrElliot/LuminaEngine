#pragma once

#include "Containers/String.h"
#include "Platform/GenericPlatform.h"

namespace Lumina
{
    // A connection / level-open target.
    struct FURL
    {
        FString Map;            // world asset path, e.g. "/Game/Maps/NewWorld"
        FString Host;           // remote host; empty => local (host / standalone)
        uint16  Port      = 7777;
        bool    bListen    = false;
        bool    bDedicated = false; // listen as a clientless, non-rendered dedicated server
        // Starts a game world when none is running, which a travel inside the editor otherwise refuses.
        bool    bStartGame = false;
        // Every option the engine does not read itself, as key=value pairs split by '?', for the netcode and the game.
        FString Options;

        bool IsClient() const { return !Host.IsEmpty(); }

        // The value of Key in an options string, or empty when it is absent or a bare flag.
        static FString FindOption(FStringView Options, FStringView Key)
        {
            int32 Cursor = 0;
            while (Cursor < Options.Len())
            {
                int32 Next = Cursor;
                while (Next < Options.Len() && Options.GetData()[Next] != '?')
                {
                    ++Next;
                }
                const FStringView Pair(Options.GetData() + Cursor, Next - Cursor);
                if (Pair.Len() > Key.Len() && Pair.GetData()[Key.Len()] == '=' && Pair.StartsWith(Key))
                {
                    return FString(Pair.GetData() + Key.Len() + 1, Pair.Len() - Key.Len() - 1);
                }
                Cursor = Next + 1;
            }
            return {};
        }

        FString GetOption(FStringView Key) const { return FindOption(Options, Key); }

        // The port Text spells, or -1 when it is not one.
        static int32 ParsePort(FStringView Text)
        {
            if (Text.IsEmpty() || Text.Len() > 5)
            {
                return -1;
            }
            int32 Value = 0;
            for (const char C : Text)
            {
                if (C < '0' || C > '9')
                {
                    return -1;
                }
                Value = Value * 10 + (C - '0');
            }
            return Value <= 65535 ? Value : -1;
        }

        // A leading '/' token is the map, otherwise it is host and optional port, with options after '?'.
        static FURL Parse(FStringView Str)
        {
            FURL URL;
            FString S(Str.GetData(), Str.Len());

            // Split off options on the first '?'.
            FString Main = S;
            FString Options;
            const int32 Q = S.Find('?');
            if (Q != Constants::kIndexNone)
            {
                Main    = S.Mid(0, Q);
                Options = S.Mid(Q + 1);
            }

            if (!Main.IsEmpty() && Main[0] == '/')
            {
                URL.Map = Main;
            }
            else if (!Main.IsEmpty())
            {
                // Only a real port splits off, so a Steam address made of a scheme and a SteamID stays whole.
                const int32 Colon = Main.FindLast(':');
                const int32 Port = Colon != Constants::kIndexNone ? ParsePort(Main.Mid(Colon + 1)) : -1;
                if (Port >= 0)
                {
                    URL.Host = Main.Mid(0, Colon);
                    URL.Port = static_cast<uint16>(Port);
                }
                else
                {
                    URL.Host = Main;
                }
            }

            URL.ApplyOptions(Options);
            return URL;
        }

        // Reads listen and port, and keeps every other '?'-separated option for whoever asks for it.
        void ApplyOptions(const FString& Text)
        {
            int32 Cursor = 0;
            while (Cursor < Text.Len())
            {
                int32 Next = Text.Find('?', Cursor);
                if (Next == Constants::kIndexNone) { Next = Text.Len(); }
                const FString Opt = Text.Mid(Cursor, Next - Cursor);
                Cursor = Next + 1;

                if (Opt == "listen")
                {
                    bListen = true;
                }
                else if (Opt.Len() > 5 && Opt.Mid(0, 5) == "port=")
                {
                    if (const int32 Parsed = ParsePort(Opt.Mid(5)); Parsed >= 0)
                    {
                        Port = static_cast<uint16>(Parsed);
                    }
                }
                else if (!Opt.IsEmpty())
                {
                    if (!Options.IsEmpty())
                    {
                        Options += '?';
                    }
                    Options += Opt;
                }
            }
        }
    };
}
