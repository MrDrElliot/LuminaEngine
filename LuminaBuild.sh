#!/usr/bin/env bash
#
# Front end for LuminaBuildTool, and the Unix counterpart to LuminaBuild.bat. Builds the tool if
# needed, then forwards every argument to it.
#
#   ./LuminaBuild.sh Build Reflector -TargetType=Program
#   ./LuminaBuild.sh Build Lumina -TargetType=Editor
#
# LUMINA_SKIP_TOOL_BUILD=1 skips rebuilding the tool itself.

set -uo pipefail

LuminaRoot="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
BuildToolProject="$LuminaRoot/Engine/Tools/LuminaBuildTool/LuminaBuildTool.csproj"
BuildToolDll="$LuminaRoot/Binaries/DotNet/BuildTool/LuminaBuildTool.dll"

# dotnet-install.sh drops .NET in $HOME/.dotnet and persists nothing, so a new shell loses it and
# every script here fails claiming the SDK is missing when it is sitting right there.
if ! command -v dotnet >/dev/null 2>&1 && [ -x "$HOME/.dotnet/dotnet" ]; then
    export PATH="$HOME/.dotnet:$PATH"
fi

if ! command -v dotnet >/dev/null 2>&1; then
    echo "error: the .NET SDK is required to run LuminaBuildTool. Install .NET 10 or newer." >&2
    exit 1
fi

# Reached when this script was copied out of an engine root, so the failure names the tree it looked in.
if [ ! -f "$BuildToolProject" ]; then
    echo "error: LuminaBuildTool source is missing at \"$BuildToolProject\"." >&2
    echo "\"$LuminaRoot\" does not look like a Lumina engine root." >&2
    exit 1
fi

# Always rebuild: the no-op case is well under a second, and a stale tool silently produces stale
# rules behaviour that is very hard to diagnose.
if [ -z "${LUMINA_SKIP_TOOL_BUILD:-}" ]; then
    # Skipping the restore is a third of this step. A fresh clone has nothing restored to build from yet.
    if [ ! -f "$(dirname "$BuildToolProject")/obj/project.assets.json" ] ||
        ! dotnet build "$BuildToolProject" -v quiet --nologo --no-restore 1>&2; then
        dotnet build "$BuildToolProject" -v quiet --nologo 1>&2 || exit 1
    fi
fi

if [ ! -f "$BuildToolDll" ]; then
    if [ -n "${LUMINA_SKIP_TOOL_BUILD:-}" ]; then
        echo "error: LuminaBuildTool is missing at \"$BuildToolDll\" and LUMINA_SKIP_TOOL_BUILD is set." >&2
        echo "Clear LUMINA_SKIP_TOOL_BUILD and run this script again to build it." >&2
    else
        echo "error: LuminaBuildTool did not produce \"$BuildToolDll\"." >&2
    fi
    exit 1
fi

# First, so one given explicitly wins and nothing lands behind a "--".
exec dotnet "$BuildToolDll" -EngineRoot="$LuminaRoot" "$@"
