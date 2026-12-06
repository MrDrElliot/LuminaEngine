# Steamworks SDK

The SteamNetworking plugin builds against Valve's Steamworks SDK. The SDK is not part of this
repository, because the Steamworks SDK Access Agreement does not let it be redistributed in a
public one. Nothing else in the engine needs it, and the plugin is off by default.

To build the plugin, install the SDK here yourself.

1. Sign in at https://partner.steamgames.com and download the Steamworks SDK. The plugin was
   written against version 1.60.
2. Copy the SDK's `public/steam` folder to `include/steam` in this folder, so that
   `include/steam/steam_api.h` exists.
3. Copy `redistributable_bin/win64/steam_api64.dll` and `steam_api64.lib` to `lib/win64` in this
   folder.
4. Turn the plugin on for your project and build.

Git ignores `include` and `lib` here, so your copy never ends up in a commit.

A packaged game ships `steam_api64.dll` beside its executable. The build copies it from `lib/win64`
when it is there.
