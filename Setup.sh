#!/usr/bin/env bash
#
# First-time setup on Linux, and the counterpart to Setup.bat: check prerequisites, build
# LuminaBuildTool, then fetch the external dependency bundle.
#
#   ./Setup.sh            interactive
#   ./Setup.sh -Yes       non-interactive
#
# SKIP_PREREQ_CHECKS=1 skips the prerequisite check.

set -uo pipefail

LuminaDir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

echo
echo "============================================================"
echo " LUMINA ENGINE SETUP"
echo "============================================================"
echo " Working directory: $LuminaDir"
echo

# --- prerequisites --------------------------------------------------------------------------
#
# Checked here rather than left to the first confusing compiler error. Everything below is needed
# to get as far as a linked editor; the X11 packages are GLFW's, and the build fails at link
# without them rather than at configure time (see GLFW.Build.cs).

# dotnet-install.sh drops .NET in $HOME/.dotnet and persists nothing, so a new shell loses it and
# every script here fails claiming the SDK is missing when it is sitting right there.
if ! command -v dotnet >/dev/null 2>&1 && [ -x "$HOME/.dotnet/dotnet" ]; then
    export PATH="$HOME/.dotnet:$PATH"
fi

if [ -z "${SKIP_PREREQ_CHECKS:-}" ]; then
    Missing=()

    command -v dotnet >/dev/null 2>&1 || Missing+=("dotnet (.NET 10 SDK)")

    # Construct.h uses __is_trivially_destructible, a builtin GCC only grew in 16.
    if command -v g++ >/dev/null 2>&1; then
        GccMajor="$(g++ -dumpfullversion -dumpversion 2>/dev/null | cut -d. -f1)"
        if [ -n "$GccMajor" ] && [ "$GccMajor" -lt 16 ]; then
            echo "warning: g++ $GccMajor is too old for this tree (__is_trivially_destructible needs 16+)."
            echo "         Install g++-16 or newer, or set CXX to a newer compiler."
            echo
        elif [ -n "$GccMajor" ] && [ "$GccMajor" -gt 16 ]; then
            echo "warning: g++ $GccMajor is newer than anything this tree has been built with (16)."
            echo "         Pre-release compilers reject old third-party code for reasons that are not"
            echo "         bugs in this engine."
            echo
        fi
    else
        Missing+=("g++ 16+")
    fi

    # GLFW links these directly; without the headers the build gets a long way and then fails.
    for Package in x11 xrandr xinerama xcursor xi xkbcommon; do
        if command -v pkg-config >/dev/null 2>&1 && ! pkg-config --exists "$Package" 2>/dev/null; then
            Missing+=("lib${Package}-dev")
        fi
    done

    if [ ${#Missing[@]} -gt 0 ]; then
        echo "error: missing prerequisites:"
        printf '  - %s\n' "${Missing[@]}"
        echo
        echo "On Debian or Ubuntu:"
        echo "  sudo apt-get install -y g++-16 libx11-dev libxrandr-dev libxinerama-dev \\"
        echo "      libxcursor-dev libxi-dev libxkbcommon-dev pkg-config"
        echo "  # .NET: https://dotnet.microsoft.com/download/dotnet/10.0"
        echo
        echo "Set SKIP_PREREQ_CHECKS=1 to bypass this check."
        exit 1
    fi
fi

# Run-time Vulkan checks only warn, since the headers are vendored and the engine's loader opens libvulkan at startup.

if [ -z "${SKIP_PREREQ_CHECKS:-}" ]; then
    VulkanNotes=()

    # Nothing below may be written as `producer | grep -q`. This script runs under pipefail, and
    # grep -q exits at the first match, which SIGPIPEs the producer and fails the whole pipeline --
    # so a successful match reads as a failed check and every probe here reports the opposite of
    # what it found. Capture first, match against the variable.

    # ldconfig is an administrative tool and lives in sbin, which is not on a normal user's PATH.
    # Looked up by absolute path as well, or this check answers "no Vulkan loader" on every machine
    # that has one.
    LdConfigBin=""
    for Candidate in ldconfig /usr/sbin/ldconfig /sbin/ldconfig; do
        if command -v "$Candidate" >/dev/null 2>&1; then
            LdConfigBin="$Candidate"
            break
        fi
    done

    # dlopen'd by SONAME, so what matters is that the dynamic linker can find that exact name --
    # not that a -dev symlink or a header exists. Skipped rather than guessed where there is no
    # ldconfig to ask, which is most non-glibc systems.
    if [ -n "$LdConfigBin" ]; then
        LibraryCache="$("$LdConfigBin" -p 2>/dev/null)"

        case "$LibraryCache" in
            *libvulkan.so.1*) ;;
            *) VulkanNotes+=("No libvulkan.so.1 on the library path. Install the Vulkan loader (Debian/Ubuntu: libvulkan1).") ;;
        esac
    fi

    # A loader with no ICD manifest enumerates zero devices and the editor exits reporting no
    # suitable GPU, which reads as an engine fault rather than a missing driver.
    if ! ls /usr/share/vulkan/icd.d/*.json >/dev/null 2>&1 \
        && ! ls /etc/vulkan/icd.d/*.json >/dev/null 2>&1 \
        && [ -z "${VK_ICD_FILENAMES:-}" ] && [ -z "${VK_DRIVER_FILES:-}" ]; then
        VulkanNotes+=("No Vulkan driver manifest found in /usr/share/vulkan/icd.d. Install your GPU vendor's Vulkan driver (mesa-vulkan-drivers, or the proprietary NVIDIA driver).")
    fi

    # The renderer skips any GPU reporting less than Vulkan 1.4, so say so before the build rather than after.
    if command -v vulkaninfo >/dev/null 2>&1; then
        VulkanSummary="$(vulkaninfo --summary 2>/dev/null)"
        bAnyVulkan14=0

        # Older vulkaninfo prints the packed number first, as in "4206592 (1.3.x)".
        while IFS= read -r Line; do
            if [[ "$Line" =~ apiVersion[^0-9]*([0-9]+\ \()?1\.([0-9]+)\. ]] && [ "${BASH_REMATCH[2]}" -ge 4 ]; then
                bAnyVulkan14=1
            fi
        done <<< "$VulkanSummary"

        if [ "$bAnyVulkan14" -eq 0 ]; then
            VulkanNotes+=("No installed GPU reports Vulkan 1.4. The renderer needs a Vulkan 1.4 driver; update the GPU driver, or check vulkaninfo --summary.")
        fi
    else
        VulkanNotes+=("vulkaninfo is not installed, so the GPU could not be checked. The renderer needs a Vulkan 1.4 driver. (Debian/Ubuntu: vulkan-tools)")
    fi

    if [ ${#VulkanNotes[@]} -gt 0 ]; then
        echo "warning: the editor needs a working Vulkan runtime to start. The build does not."
        printf '  - %s\n' "${VulkanNotes[@]}"
        echo
    fi
fi

# --- dependencies and hooks -----------------------------------------------------------------

"$LuminaDir/LuminaBuild.sh" Setup "$@"
Status=$?

if [ $Status -ne 0 ]; then
    echo
    echo "Setup failed."
    exit $Status
fi

echo
echo "============================================================"
echo " Setup complete."
echo
echo " Build and run the editor:"
echo "   ./LuminaBuild.sh Build Lumina -TargetType=Editor"
echo "   ./LuminaBuild.sh Run Lumina -TargetType=Editor"
echo
echo " The Reflector is a prerequisite of that target and builds itself."
echo
echo " For code completion, run ./GenerateProjectFiles.sh and point your"
echo " editor at the compile_commands.json it writes here."
echo "============================================================"
