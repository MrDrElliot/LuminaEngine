#pragma once

#include "Containers/List.h"
#include <vulkan/vulkan.h>
#if WITH_AFTERMATH
#ifndef VULKAN_H_
#define VULKAN_H_ 1
#endif
#include <NvidiaAftermath/GFSDK_Aftermath_GpuCrashDumpDecoding.h>
#endif
#include "Containers/Name.h"
#include "Renderer/ErrorHandling/CrashTracker.h"
#include "Containers/HashTable.h"

namespace Lumina::RHI
{
    class FVulkanCrashTracker : public ICrashTracker
    {
    public:

        FVulkanCrashTracker();
        ~FVulkanCrashTracker() override = default;
        LE_NO_COPYMOVE(FVulkanCrashTracker);

        void Initialize(RHIDevice InDevice, RHIPhysicalDevice InPhysicalDevice) override;
        void Shutdown() override;

        void OnDeviceLost() override;

        // Aftermath diagnostics-config pNext for vkCreateDevice (null when Aftermath is off).
        void* GetDeviceCreatePNext();

        // Set by CreateDevice when VK_EXT_device_fault was successfully enabled.
        void SetDeviceFaultEnabled(bool bEnabled) { bDeviceFaultEnabled = bEnabled; }

        void GPUCrashDumpCallback(const void* GPUCrashDump, uint32 CrashDumpSize) override;
        void OnShaderDebugInfo(const void* ShaderDebugInfo, const uint32 ShaderDebugInfoSize) override;

        void RegisterShader(const TVector<uint32>& SPRIV, const FString& Name) override;
        void SetMarker(RHICommandBuffer cmdBuffer, const char* markerName) override;
        void BeginMarker(RHICommandBuffer cmdBuffer, const char* markerName) override;
        void EndMarker(RHICommandBuffer cmdBuffer) override;
        void PollCrashDumps() override;

        // Resolved per call rather than cached, since the tracker is built during RHI init before any project loads.
        FString GetCrashDumpDirectory() const;

        #if WITH_AFTERMATH
        // Decoder lookup handlers (called from static callback shims)
        void OnShaderDebugInfoLookup(const GFSDK_Aftermath_ShaderDebugInfoIdentifier& Identifier, PFN_GFSDK_Aftermath_SetData SetShaderDebugInfo) const;
        void OnShaderLookup(const GFSDK_Aftermath_ShaderBinaryHash& ShaderHash, PFN_GFSDK_Aftermath_SetData SetShaderBinary) const;
        void OnShaderSourceDebugInfoLookup(const GFSDK_Aftermath_ShaderDebugName& DebugName, PFN_GFSDK_Aftermath_SetData SetShaderBinary) const;
        #endif
        
    private:

        struct FRegisteredShader
        {
            TVector<uint8> Binary;
            FString        DebugName;
            FString        FriendlyName;
            uint64         Sequence = 0;
        };

        struct FShaderRegistration
        {
            uint64 Hash     = 0;
            uint64 Sequence = 0;
        };

        // Every material edit compiles new binaries, so without a ceiling the registry grows for the whole session.
        static constexpr size_t kShaderRegistryBudgetBytes = 256 * Constants::kMiB;

        // Caller holds ShaderRegistryMutex. Drops the oldest registrations until the binaries fit the budget.
        void EvictOldShadersLocked();

        mutable FSharedMutex ShaderRegistryMutex;
        // Keyed by GFSDK_Aftermath_ShaderBinaryHash::hash (uint64)
        THashMap<uint64, FRegisteredShader> RegisteredShaders;
        // Shader hash by the debug name GFSDK_Aftermath_GetShaderDebugNameSpirv reports
        THashMap<FString, uint64> DebugNameToHash;
        TVector<FShaderRegistration> RegistrationOrder;
        int32                        RegistrationHead = 0;
        size_t                       RegisteredBytes  = 0;
        uint64                       NextSequence     = 0;

        mutable FSharedMutex ShaderDebugInfoMutex;
        // Keyed by combined hash of the identifier id[0]/id[1] pair
        THashMap<uint64, TVector<uint8>> ShaderDebugInfos;

        mutable FSharedMutex MarkerMutex;
        TList<FString> MarkerStorage;

        const void* StoreMarker(const char* MarkerName);

        FString LogDeviceInfo() const;
        FString LogDeviceFaultInfo() const;

        #if WITH_RGD
        bool IsAmdDevice() const;
        void LogRgdGuidance() const;
        #endif

        VkDevice Device = VK_NULL_HANDLE;
        VkPhysicalDevice PhysicalDevice = VK_NULL_HANDLE;

        bool bInitialized = false;
        bool bDeviceFaultEnabled = false;
    };

}
