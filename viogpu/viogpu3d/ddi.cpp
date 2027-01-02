/*
 * Copyright (C) 2027 Ameleo
 *
 * Written By: Mickaël Bourneuf <mickael.bourneuf@ameleo.fr>
 *
 * Portions after the viogpu3d of Max R (max8rr8), https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943,
 * and utmapp/viogpu-wddm.
 *
 * Redistribution and use in source and binary forms, with or without
 * modification, are permitted provided that the following conditions
 * are met :
 * 1. Redistributions of source code must retain the above copyright
 *    notice, this list of conditions and the following disclaimer.
 * 2. Redistributions in binary form must reproduce the above copyright
 *    notice, this list of conditions and the following disclaimer in the
 *    documentation and / or other materials provided with the distribution.
 * 3. Neither the names of the copyright holders nor the names of their contributors
 *    may be used to endorse or promote products derived from this software
 *    without specific prior written permission.
 * THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS ``AS IS'' AND
 * ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
 * IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE
 * ARE DISCLAIMED.IN NO EVENT SHALL THE COPYRIGHT HOLDERS OR CONTRIBUTORS BE LIABLE
 * FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
 * DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS
 * OR SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION)
 * HOWEVER CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT
 * LIABILITY, OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY
 * OUT OF THE USE OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF
 * SUCH DAMAGE.
 */

#include "driver.h"
#include "viogpudo.h"
#include "helper.h"
#include "baseobj.h"
#include "viogpu_allocation.h"

#if !DBG
#include "ddi.tmh"
#else
// In driver.cpp of viogpudo.
void InitializeDebugPrints(IN PDRIVER_OBJECT DriverObject, IN PUNICODE_STRING RegistryPath);
#endif

// What a full display miniport driver has on top of viogpudo, which brings the rest: its files are built into this
// driver. Step by step: this is the declaration to Windows, and the least each function may do by its documentation.
// There are two segments, surfaces in the first one (viogpu_allocation.cpp), an engine that copies between them
// (viogpu_engine.cpp), and what the host has for 3D (viogpu_host3d.cpp). Every call is traced, to tell which ones
// Windows makes.
//
// The documentation of each is at
// learn.microsoft.com/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-<the type below, in lower case>

static DXGKDDI_QUERYADAPTERINFO VioGpu3DQueryAdapterInfo;
static DXGKDDI_ESCAPE VioGpu3DEscape;
static DXGKDDI_CREATEDEVICE VioGpu3DCreateDevice;
static DXGKDDI_DESTROYDEVICE VioGpu3DDestroyDevice;
static DXGKDDI_CREATEPROCESS VioGpu3DCreateProcess;
static DXGKDDI_DESTROYPROCESS VioGpu3DDestroyProcess;
static DXGKDDI_GETROOTPAGETABLESIZE VioGpu3DGetRootPageTableSize;
static DXGKDDI_SETROOTPAGETABLE VioGpu3DSetRootPageTable;
static DXGKDDI_GETNODEMETADATA VioGpu3DGetNodeMetadata;
static DXGKDDI_CALIBRATEGPUCLOCK VioGpu3DCalibrateGpuClock;
static DXGKDDI_SETSTABLEPOWERSTATE VioGpu3DSetStablePowerState;
static DXGKDDI_CREATECONTEXT VioGpu3DCreateContext;
static DXGKDDI_DESTROYCONTEXT VioGpu3DDestroyContext;
static DXGKDDI_ACQUIRESWIZZLINGRANGE VioGpu3DAcquireSwizzlingRange;
static DXGKDDI_RELEASESWIZZLINGRANGE VioGpu3DReleaseSwizzlingRange;
static DXGKDDI_BUILDPAGINGBUFFER VioGpu3DBuildPagingBuffer;
static DXGKDDI_RENDER VioGpu3DRender;
static DXGKDDI_PRESENT VioGpu3DPresent;
static DXGKDDI_PATCH VioGpu3DPatch;
static DXGKDDI_SUBMITCOMMAND VioGpu3DSubmitCommand;
static DXGKDDI_SUBMITCOMMANDVIRTUAL VioGpu3DSubmitCommandVirtual;
static DXGKDDI_PREEMPTCOMMAND VioGpu3DPreemptCommand;
static DXGKDDI_QUERYCURRENTFENCE VioGpu3DQueryCurrentFence;
static DXGKDDI_SETVIDPNSOURCEADDRESS VioGpu3DSetVidPnSourceAddress;
static DXGKDDI_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 VioGpu3DSetVidPnSourcePlanes;
static DXGKDDI_UPDATEMONITORLINKINFO VioGpu3DUpdateMonitorLinkInfo;
static DXGKDDI_COMMITVIDPN VioGpu3DCommitVidPn;
static DXGKDDI_SETTIMINGSFROMVIDPN VioGpu3DSetTimingsFromVidPn;
static DXGKDDI_SETVIDPNSOURCEVISIBILITY VioGpu3DSetVidPnSourceVisibility;
static DXGKDDI_RESETFROMTIMEOUT VioGpu3DResetFromTimeout;
static DXGKDDI_RESTARTFROMTIMEOUT VioGpu3DRestartFromTimeout;
static DXGKDDI_QUERYDEPENDENTENGINEGROUP VioGpu3DQueryDependentEngineGroup;
static DXGKDDI_QUERYENGINESTATUS VioGpu3DQueryEngineStatus;
static DXGKDDI_RESETENGINE VioGpu3DResetEngine;
static DXGKDDI_RESETHWENGINE VioGpu3DResetHwEngine;
static DXGKDDI_RESUMEHWENGINE VioGpu3DResumeHwEngine;
static DXGKDDI_COLLECTDBGINFO VioGpu3DCollectDbgInfo;
static DXGKDDI_GET_CHILD_CONTAINER_ID VioGpu3DGetChildContainerId;
static DXGKDDI_COLLECTDIAGNOSTICINFO VioGpu3DCollectDiagnosticInfo;
static DXGKDDI_CREATEHWQUEUE VioGpu3DCreateHwQueue;
static DXGKDDI_DESTROYHWQUEUE VioGpu3DDestroyHwQueue;
static DXGKDDI_SUBMITCOMMANDTOHWQUEUE VioGpu3DSubmitCommandToHwQueue;
static DXGKDDI_SUSPENDCONTEXT VioGpu3DSuspendContext;
static DXGKDDI_RESUMECONTEXT VioGpu3DResumeContext;
static DXGKDDI_PRESENTTOHWQUEUE VioGpu3DPresentToHwQueue;
static DXGKDDI_SIGNALMONITOREDFENCE VioGpu3DSignalMonitoredFence;
static DXGKDDI_SETSCHEDULINGLOGBUFFER VioGpu3DSetSchedulingLogBuffer;

// The address of the aperture segment, which the GPU sees. No device has it: the host does not read the segment yet.
#define APERTURE_SEGMENT_ADDRESS 0xC0000000LL
#define APERTURE_SEGMENT_SIZE    0x40000000LL
// The one that holds nothing, before it (VIOGPU_SEGMENT_NONE).
#define NONE_SEGMENT_ADDRESS     (APERTURE_SEGMENT_ADDRESS - PAGE_SIZE)
// The memory shared with the host, after it, then the one the processor does not see. The address is the driver's
// choice too.
#define SHARED_SEGMENT_ADDRESS   (APERTURE_SEGMENT_ADDRESS + APERTURE_SEGMENT_SIZE)

#pragma code_seg(push)
#pragma code_seg("PAGE")

// Windows refuses a driver of a later version than its own, and gives the programs what both know: the latest version
// that this Windows has, from 2.9 on. With an earlier one, DxgkInitialize fails.
//
// The registry may ask for an earlier one, to find what a version changes: the DWORD WddmVersion under Parameters in
// the key of the driver's service, 0x2900, 0x3000, 0x3100 or 0x3200. It is for all the cards, as Windows wants.
static ULONG g_LatestVersion = MAXULONG;
struct WDDM_VERSION
{
    ULONG Build;
    ULONG Interface;
    DXGK_WDDMVERSION Version;
};
static WDDM_VERSION GetVersion(void)
{
    PAGED_CODE();
    static CONST WDDM_VERSION Versions[] = {
        {26100, DXGKDDI_INTERFACE_VERSION_WDDM3_2, DXGKDDI_WDDMv3_2}, // Windows 11 24H2
        {22621, DXGKDDI_INTERFACE_VERSION_WDDM3_1, DXGKDDI_WDDMv3_1}, // Windows 11 22H2
        {22000, DXGKDDI_INTERFACE_VERSION_WDDM3_0, DXGKDDI_WDDMv3_0}, // Windows 11 21H2
        {0, DXGKDDI_INTERFACE_VERSION_WDDM2_9, DXGKDDI_WDDMv2_9},     // Windows Server 2022
    };
    RTL_OSVERSIONINFOW Windows = {};
    Windows.dwOSVersionInfoSize = sizeof(Windows);
    UINT i = ARRAYSIZE(Versions) - 1;
    if (NT_SUCCESS(RtlGetVersion(&Windows)))
    {
        for (i = 0; i < ARRAYSIZE(Versions) - 1; i++)
        {
            if (Windows.dwBuildNumber >= Versions[i].Build && (ULONG)Versions[i].Version <= g_LatestVersion)
            {
                break;
            }
        }
    }
    return Versions[i];
}

#pragma code_seg(pop)

#pragma code_seg(push)
#pragma code_seg("INIT")

static void ReadLatestVersion(_In_ CONST UNICODE_STRING *pRegistryPath)
{
    PAGED_CODE();

    // The path may have no zero at its end.
    SIZE_T Length = pRegistryPath->Length / sizeof(WCHAR);
    WCHAR *pPath = new (PagedPool) WCHAR[Length + 1];
    if (pPath == NULL)
    {
        return;
    }
    RtlCopyMemory(pPath, pRegistryPath->Buffer, Length * sizeof(WCHAR));
    pPath[Length] = 0;
    ULONG Default = MAXULONG;
    RTL_QUERY_REGISTRY_TABLE Query[3] = {};
    Query[0].Flags = RTL_QUERY_REGISTRY_SUBKEY;
    Query[0].Name = (PWSTR)L"Parameters";
    Query[1].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Query[1].Name = (PWSTR)L"WddmVersion";
    Query[1].EntryContext = &g_LatestVersion;
    Query[1].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    Query[1].DefaultData = &Default;
    Query[1].DefaultLength = sizeof(Default);
    if (!NT_SUCCESS(RtlQueryRegistryValues(RTL_REGISTRY_ABSOLUTE, pPath, Query, NULL, NULL)))
    {
        g_LatestVersion = MAXULONG;
    }
    delete[] pPath;
}

extern "C" NTSTATUS DriverEntry(_In_ DRIVER_OBJECT *pDriverObject, _In_ UNICODE_STRING *pRegistryPath)
{
    PAGED_CODE();
    VioGpuDodStartTraces(pDriverObject, pRegistryPath);
    ReadLatestVersion(pRegistryPath);

    DbgPrint(TRACE_LEVEL_FATAL,
             ("---> viogpu3d build on %s %s, WDDM 0x%X\n", __DATE__, __TIME__, (UINT)GetVersion().Version));

    DRIVER_INITIALIZATION_DATA InitialData = {0};

    // WDDM 2.0 is the first with virtual addresses for the GPU, which the user-mode drivers need. What the versions
    // above ask of a driver that claims none of their features was found in a driver before this one, not in the
    // documentation:
    // - from 2.3, DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3, which gets every flip (bugcheck 0xD1 without it);
    // - from 2.4, DxgkDdiUpdateMonitorLinkInfo, without which the adapter does not start;
    // - from 2.4, flips without VSync, which Windows takes as supported.
    // And from the documentation:
    // - from 2.7, DxgkDdiCollectDiagnosticInfo when the screen stays black.
    // And from what Windows does: from 3.2, DxgkDdiSetTimingsFromVidPn, without which the desktop flickers.
    // 2.9 is the first where Windows lets a driver ask for hardware queues. The versions above ask for nothing more of
    // a driver that claims none of their features.
    InitialData.Version = GetVersion().Interface;

    // The functions of viogpudo. Not its DxgkDdiPresentDisplayOnly, which only a display-only driver has.
    InitialData.DxgkDdiAddDevice = VioGpuDodAddDevice;
    InitialData.DxgkDdiStartDevice = VioGpuDodStartDevice;
    InitialData.DxgkDdiStopDevice = VioGpuDodStopDevice;
    InitialData.DxgkDdiResetDevice = VioGpuDodResetDevice;
    InitialData.DxgkDdiRemoveDevice = VioGpuDodRemoveDevice;
    InitialData.DxgkDdiDispatchIoRequest = VioGpuDodDispatchIoRequest;
    InitialData.DxgkDdiInterruptRoutine = VioGpuDodInterruptRoutine;
    InitialData.DxgkDdiDpcRoutine = VioGpuDodDpcRoutine;
    InitialData.DxgkDdiQueryChildRelations = VioGpuDodQueryChildRelations;
    InitialData.DxgkDdiQueryChildStatus = VioGpuDodQueryChildStatus;
    InitialData.DxgkDdiQueryDeviceDescriptor = VioGpuDodQueryDeviceDescriptor;
    InitialData.DxgkDdiSetPowerState = VioGpuDodSetPowerState;
    InitialData.DxgkDdiUnload = VioGpuDodUnload;
    InitialData.DxgkDdiSetPointerPosition = VioGpuDodSetPointerPosition;
    InitialData.DxgkDdiSetPointerShape = VioGpuDodSetPointerShape;
    InitialData.DxgkDdiIsSupportedVidPn = VioGpuDodIsSupportedVidPn;
    InitialData.DxgkDdiRecommendFunctionalVidPn = VioGpuDodRecommendFunctionalVidPn;
    InitialData.DxgkDdiEnumVidPnCofuncModality = VioGpuDodEnumVidPnCofuncModality;
    InitialData.DxgkDdiUpdateActiveVidPnPresentPath = VioGpuDodUpdateActiveVidPnPresentPath;
    InitialData.DxgkDdiRecommendMonitorModes = VioGpuDodRecommendMonitorModes;
    InitialData.DxgkDdiQueryVidPnHWCapability = VioGpuDodQueryVidPnHWCapability;
    InitialData.DxgkDdiStopDeviceAndReleasePostDisplayOwnership = VioGpuDodStopDeviceAndReleasePostDisplayOwnership;
    InitialData.DxgkDdiSystemDisplayEnable = VioGpuDodSystemDisplayEnable;
    InitialData.DxgkDdiSystemDisplayWrite = VioGpuDodSystemDisplayWrite;
    InitialData.DxgkDdiControlInterrupt = VioGpuDodControlInterrupt;
    InitialData.DxgkDdiGetScanLine = VioGpuDodGetScanLine;

    // The functions of this file.
    InitialData.DxgkDdiQueryAdapterInfo = VioGpu3DQueryAdapterInfo;
    InitialData.DxgkDdiEscape = VioGpu3DEscape;
    InitialData.DxgkDdiCreateDevice = VioGpu3DCreateDevice;
    InitialData.DxgkDdiDestroyDevice = VioGpu3DDestroyDevice;
    InitialData.DxgkDdiCreateProcess = VioGpu3DCreateProcess;
    InitialData.DxgkDdiDestroyProcess = VioGpu3DDestroyProcess;
    InitialData.DxgkDdiGetRootPageTableSize = VioGpu3DGetRootPageTableSize;
    InitialData.DxgkDdiSetRootPageTable = VioGpu3DSetRootPageTable;
    InitialData.DxgkDdiGetNodeMetadata = VioGpu3DGetNodeMetadata;
    // Windows 11 24H2 does not start a WDDM 2 driver without these two: its trace says so, not the documentation.
    InitialData.DxgkDdiCalibrateGpuClock = VioGpu3DCalibrateGpuClock;
    InitialData.DxgkDdiSetStablePowerState = VioGpu3DSetStablePowerState;
    InitialData.DxgkDdiCreateContext = VioGpu3DCreateContext;
    InitialData.DxgkDdiDestroyContext = VioGpu3DDestroyContext;
    InitialData.DxgkDdiCreateAllocation = VioGpu3DCreateAllocation;
    InitialData.DxgkDdiDestroyAllocation = VioGpu3DDestroyAllocation;
    InitialData.DxgkDdiDescribeAllocation = VioGpu3DDescribeAllocation;
    InitialData.DxgkDdiOpenAllocation = VioGpu3DOpenAllocation;
    InitialData.DxgkDdiCloseAllocation = VioGpu3DCloseAllocation;
    InitialData.DxgkDdiGetStandardAllocationDriverData = VioGpu3DGetStandardAllocationDriverData;
    InitialData.DxgkDdiAcquireSwizzlingRange = VioGpu3DAcquireSwizzlingRange;
    InitialData.DxgkDdiReleaseSwizzlingRange = VioGpu3DReleaseSwizzlingRange;
    InitialData.DxgkDdiBuildPagingBuffer = VioGpu3DBuildPagingBuffer;
    InitialData.DxgkDdiRender = VioGpu3DRender;
    InitialData.DxgkDdiPresent = VioGpu3DPresent;
    InitialData.DxgkDdiPatch = VioGpu3DPatch;
    InitialData.DxgkDdiSubmitCommand = VioGpu3DSubmitCommand;
    InitialData.DxgkDdiSubmitCommandVirtual = VioGpu3DSubmitCommandVirtual;
    InitialData.DxgkDdiPreemptCommand = VioGpu3DPreemptCommand;
    InitialData.DxgkDdiQueryCurrentFence = VioGpu3DQueryCurrentFence;
    InitialData.DxgkDdiSetVidPnSourceAddress = VioGpu3DSetVidPnSourceAddress;
    InitialData.DxgkDdiSetVidPnSourceAddressWithMultiPlaneOverlay3 = VioGpu3DSetVidPnSourcePlanes;
    InitialData.DxgkDdiUpdateMonitorLinkInfo = VioGpu3DUpdateMonitorLinkInfo;
    InitialData.DxgkDdiCommitVidPn = VioGpu3DCommitVidPn;
    InitialData.DxgkDdiSetTimingsFromVidPn = VioGpu3DSetTimingsFromVidPn;
    InitialData.DxgkDdiSetVidPnSourceVisibility = VioGpu3DSetVidPnSourceVisibility;
    InitialData.DxgkDdiResetFromTimeout = VioGpu3DResetFromTimeout;
    InitialData.DxgkDdiRestartFromTimeout = VioGpu3DRestartFromTimeout;
    InitialData.DxgkDdiQueryDependentEngineGroup = VioGpu3DQueryDependentEngineGroup;
    InitialData.DxgkDdiQueryEngineStatus = VioGpu3DQueryEngineStatus;
    InitialData.DxgkDdiResetEngine = VioGpu3DResetEngine;
    InitialData.DxgkDdiResetHwEngine = VioGpu3DResetHwEngine;
    InitialData.DxgkDdiResumeHwEngine = VioGpu3DResumeHwEngine;
    InitialData.DxgkDdiCollectDbgInfo = VioGpu3DCollectDbgInfo;
    InitialData.DxgkDdiGetChildContainerId = VioGpu3DGetChildContainerId;
    InitialData.DxgkDdiCollectDiagnosticInfo = VioGpu3DCollectDiagnosticInfo;
    // Only called for the engine of the hardware queues, when there is one (VioGpuHwQueues).
    InitialData.DxgkDdiCreateHwQueue = VioGpu3DCreateHwQueue;
    InitialData.DxgkDdiDestroyHwQueue = VioGpu3DDestroyHwQueue;
    InitialData.DxgkDdiSubmitCommandToHwQueue = VioGpu3DSubmitCommandToHwQueue;
    InitialData.DxgkDdiSuspendContext = VioGpu3DSuspendContext;
    InitialData.DxgkDdiResumeContext = VioGpu3DResumeContext;
    InitialData.DxgkDdiPresentToHwQueue = VioGpu3DPresentToHwQueue;
    InitialData.DxgkDdiSignalMonitoredFence = VioGpu3DSignalMonitoredFence;
    InitialData.DxgkDdiSetSchedulingLogBuffer = VioGpu3DSetSchedulingLogBuffer;

    NTSTATUS Status = DxgkInitialize(pDriverObject, pRegistryPath, &InitialData);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("DxgkInitialize failed with Status: 0x%X\n", Status));
    }
    return Status;
}

#pragma code_seg(pop)

#pragma code_seg(push)
#pragma code_seg("PAGE")

// The most bytes that a command copies: a DMA buffer that runs for two seconds makes Windows reset the adapter.
#define TRANSFER_MAX 0x400000ULL

#define PAGING_BUFFER_SIZE (10 * PAGE_SIZE)
C_ASSERT(sizeof(VIOGPU_MEMORY_COMMAND) + (TRANSFER_MAX >> PAGE_SHIFT) * sizeof(PFN_NUMBER) <= PAGING_BUFFER_SIZE);

// Windows asks twice: first how many segments there are, without an array of descriptors, then for each of them
// (learn.microsoft.com/windows-hardware/drivers/display/initializing-use-of-memory-segments).
//
// One aperture segment: pages of the guest at addresses of the GPU, which the paging buffer needs to be in. From the
// viogpu3d of Max (max8rr8), https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943.
//
// Then the memory shared with the host, when there is some, after utmapp/viogpu-wddm: memory of the GPU, which the
// processor sees too, where Windows puts what the programs look at and the images for the screen. And the memory of the
// GPU that the processor does not see, for the rest (VIOGPU_SEGMENT_SHARED).
static NTSTATUS QuerySegments(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT4))
    {
        return STATUS_INVALID_PARAMETER;
    }

    // Without descriptors on the first call, whose number is then 0.
    DXGK_QUERYSEGMENTOUT4 *pSegmentInfo = (DXGK_QUERYSEGMENTOUT4 *)pQueryAdapterInfo->pOutputData;
    BYTE *pSegments = pSegmentInfo->NbSegment != 0 ? pSegmentInfo->pSegmentDescriptor : NULL;
    DXGK_SEGMENTDESCRIPTOR4 *pSegment = (DXGK_SEGMENTDESCRIPTOR4 *)pSegments;
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %s\n", __FUNCTION__, pSegment == NULL ? "how many" : "which"));

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    VIOGPU_SEGMENT_SIZES Sizes = {};
    if (pAdapter != NULL)
    {
        pAdapter->GetHost3D()->GetSegmentSizes(&Sizes);
    }
    pSegmentInfo->NbSegment = Sizes.Shared == 0 ? 1 : VIOGPU_SEGMENTS;
    if (pSegment == NULL)
    {
        return STATUS_SUCCESS;
    }
    // The size of an element is Windows's.
    SIZE_T Stride = pSegmentInfo->SegmentDescriptorStride;
    if (Stride < sizeof(*pSegment))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s descriptors of %Iu bytes\n", __FUNCTION__, Stride));
        return STATUS_INVALID_PARAMETER;
    }

    // 0 is system memory. In the aperture segment, which the processor does not see, the reset after a timeout failed
    // in the driver this one is compared with.
    pSegmentInfo->PagingBufferSegmentId = 0;
    pSegmentInfo->PagingBufferSize = PAGING_BUFFER_SIZE;
    pSegmentInfo->PagingBufferPrivateDataSize = VIOGPU_DMA_RECORDS * sizeof(VIOGPU_DMA_RECORD);

    RtlZeroMemory(pSegment, sizeof(*pSegment));
    pSegment->Flags.Aperture = TRUE;
    pSegment->Flags.CacheCoherent = TRUE;
    pSegment->BaseAddress.QuadPart = APERTURE_SEGMENT_ADDRESS;
    pSegment->Size = APERTURE_SEGMENT_SIZE;
    pSegment->CommitLimit = pSegment->Size;

    if (Sizes.Shared != 0)
    {
        // CacheCoherent is for aperture segments only, whatever the host maps.
        pSegment = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegments + (VIOGPU_SEGMENT_SHARED - 1) * Stride);
        RtlZeroMemory(pSegment, sizeof(*pSegment));
        // Not said to be preserved: Windows then takes what is there to the memory of the guest before a sleep, which
        // takes the shared memory away while the programs still run, and brings it back after.
        pSegment->Flags.CpuVisible = TRUE;
        // Images for the screen may be there, and the host shows them from there.
        pSegment->Flags.DirectFlip = TRUE;
        pSegment->BaseAddress.QuadPart = SHARED_SEGMENT_ADDRESS;
        pSegment->CpuTranslatedAddress = pAdapter->GetHost3D()->GetSharedAddress();
        pSegment->Size = (SIZE_T)Sizes.Shared;
        pSegment->CommitLimit = pSegment->Size;

        // Their own, with nothing to save before a sleep.
        pSegment = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegments + (VIOGPU_SEGMENT_SCREEN - 1) * Stride);
        RtlZeroMemory(pSegment, sizeof(*pSegment));
        pSegment->Flags.CpuVisible = TRUE;
        pSegment->Flags.DirectFlip = TRUE;
        pSegment->Flags.PreservedDuringStandby = pAdapter->GetHost3D()->KeepsStateInD3();
        pSegment->BaseAddress.QuadPart = SHARED_SEGMENT_ADDRESS + (LONGLONG)Sizes.Shared;
        pSegment->CpuTranslatedAddress = pAdapter->GetHost3D()->GetSharedAddress();
        pSegment->CpuTranslatedAddress.QuadPart += (LONGLONG)Sizes.Shared;
        pSegment->Size = (SIZE_T)Sizes.Screen;
        pSegment->CommitLimit = pSegment->Size;

        // Nor here.
        pSegment = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegments + (VIOGPU_SEGMENT_CARD - 1) * Stride);
        RtlZeroMemory(pSegment, sizeof(*pSegment));
        pSegment->Flags.PreservedDuringStandby = pAdapter->GetHost3D()->KeepsStateInD3();
        pSegment->BaseAddress.QuadPart = SHARED_SEGMENT_ADDRESS + (LONGLONG)pAdapter->GetHost3D()->GetSharedSize();
        pSegment->Size = (SIZE_T)Sizes.Card;
        pSegment->CommitLimit = pSegment->Size;

        // Less than a page may be committed, so nothing. With 0, Windows takes the size instead.
        pSegment = (DXGK_SEGMENTDESCRIPTOR4 *)(pSegments + (VIOGPU_SEGMENT_NONE - 1) * Stride);
        RtlZeroMemory(pSegment, sizeof(*pSegment));
        pSegment->Flags.Aperture = TRUE;
        pSegment->Flags.CacheCoherent = TRUE;
        pSegment->BaseAddress.QuadPart = NONE_SEGMENT_ADDRESS;
        pSegment->Size = PAGE_SIZE;
        pSegment->CommitLimit = 1;
    }
    return STATUS_SUCCESS;
}

// How many engines Windows knows, from 0 on.
static UINT GetNodeCount(_In_ CONST HANDLE hAdapter)
{
    PAGED_CODE();
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    return pAdapter != NULL && pAdapter->GetHwQueues()->IsOn() ? VIOGPU_ENGINES + VIOGPU_HW_ENGINES : VIOGPU_ENGINES;
}
C_ASSERT(VIOGPU_HW_QUEUE_NODE == VIOGPU_ENGINES);

// For the user-mode drivers, which find the host's protocols in it.
static NTSTATUS QueryPrivate(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    VioGpuDod *pVioGpuDod = reinterpret_cast<VioGpuDod *>(hAdapter);
    VioGpuAdapter *pAdapter = pVioGpuDod->GetAdapter();
    if (pAdapter == NULL || pQueryAdapterInfo->pOutputData == NULL ||
        pQueryAdapterInfo->OutputDataSize < sizeof(VIOGPU_ADAPTERINFO))
    {
        return STATUS_INVALID_PARAMETER;
    }
    VIOGPU_ADAPTERINFO Info = {};
    Info.IamVioGPU = VIOGPU_IAM;
    Info.Flags.Supports3d = pAdapter->GetHost3D()->Has3D();
    Info.Flags.HasShmem = pAdapter->GetHost3D()->GetSharedSize() != 0;
    Info.Flags.Wddm2 = 1;
    Info.Flags.HwQueues = pAdapter->GetHwQueues()->IsOn();
    Info.Flags.VideoNode = Info.Flags.HwQueues;
    Info.Flags.VideoEncodeNode = Info.Flags.HwQueues;
    Info.Flags.StopCommands = 1;
    Info.Flags.CardSize = 1;
    Info.Flags.Contract = VIOGPU_CONTRACT_VERSION;
    Info.SupportedCapsetIDs = pAdapter->GetHost3D()->GetCapsets();
    Info.AdapterLuid = pVioGpuDod->GetAdapterLuid();
    RtlCopyMemory(pQueryAdapterInfo->pOutputData, &Info, sizeof(Info));
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s 3D %d, hardware queues %d, protocols 0x%I64X, contract %u\n",
              __FUNCTION__,
              Info.Flags.Supports3d,
              Info.Flags.HwQueues,
              Info.SupportedCapsetIDs,
              Info.Flags.Contract));
    return STATUS_SUCCESS;
}

// The page tables of the GPU, which the host's GPU never sees: Windows keeps them in system memory, four levels of 4 KB
// pages with 512 entries of 8 bytes, and that is all. ExplicitPageTableInvalidation is for a driver that emulates them:
// Windows tells it of each change.
#define GPU_VA_BITS             48
#define GPU_PAGE_TABLE_LEVELS   4
#define GPU_PAGE_TABLE_BITS     9
#define GPU_PAGE_TABLE_ENTRY    8
#define GPU_PAGE_TABLE_SIZE     PAGE_SIZE
C_ASSERT((1 << GPU_PAGE_TABLE_BITS) * GPU_PAGE_TABLE_ENTRY == GPU_PAGE_TABLE_SIZE);
C_ASSERT(GPU_PAGE_TABLE_LEVELS * GPU_PAGE_TABLE_BITS + PAGE_SHIFT == GPU_VA_BITS);

// What WDDM 2 asks on top. STATUS_NOT_SUPPORTED for another type. After utmapp/viogpu-wddm: refusing one of them stops
// the start of the adapter, which the documentation does not say.
static NTSTATUS QueryVirtualMemory(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    VOID *pOutput = pQueryAdapterInfo->pOutputData;
    UINT Size = pQueryAdapterInfo->OutputDataSize;
    switch (pQueryAdapterInfo->Type)
    {
        case DXGKQAITYPE_GPUMMUCAPS:
            {
                if (Size < sizeof(DXGK_GPUMMUCAPS))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                DXGK_GPUMMUCAPS *pCaps = (DXGK_GPUMMUCAPS *)pOutput;
                RtlZeroMemory(pCaps, Size);
                pCaps->ZeroInPteSupported = 1;
                pCaps->ExplicitPageTableInvalidation = 1;
                pCaps->CacheCoherentMemorySupported = 1;
                pCaps->PageTableUpdateMode = DXGK_PAGETABLEUPDATE_CPU_VIRTUAL;
                pCaps->VirtualAddressBitCount = GPU_VA_BITS;
                pCaps->PageTableLevelCount = GPU_PAGE_TABLE_LEVELS;
                return STATUS_SUCCESS;
            }
        case DXGKQAITYPE_PAGETABLELEVELDESC:
            {
                CONST DXGK_QUERYPAGETABLELEVELDESCIN *pLevel =
                    (CONST DXGK_QUERYPAGETABLELEVELDESCIN *)pQueryAdapterInfo->pInputData;
                if (Size < sizeof(DXGK_PAGE_TABLE_LEVEL_DESC) || pLevel == NULL ||
                    pQueryAdapterInfo->InputDataSize < sizeof(*pLevel) || pLevel->LevelIndex >= GPU_PAGE_TABLE_LEVELS)
                {
                    return STATUS_INVALID_PARAMETER;
                }
                // Segment 0, system memory, where a table may not be larger than 4 KB.
                DXGK_PAGE_TABLE_LEVEL_DESC *pDesc = (DXGK_PAGE_TABLE_LEVEL_DESC *)pOutput;
                RtlZeroMemory(pDesc, Size);
                pDesc->PageTableIndexBitCount = GPU_PAGE_TABLE_BITS;
                pDesc->PageTableSizeInBytes = GPU_PAGE_TABLE_SIZE;
                pDesc->PageTableAlignmentInBytes = GPU_PAGE_TABLE_SIZE;
                return STATUS_SUCCESS;
            }
        case DXGKQAITYPE_PHYSICALADAPTERCAPS:
            {
                if (Size < RTL_SIZEOF_THROUGH_FIELD(DXGK_PHYSICALADAPTERCAPS, Flags))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                // One GPU, with an engine for the paging. The handle is the one Windows gave the adapter.
                DXGK_PHYSICALADAPTERCAPS *pCaps = (DXGK_PHYSICALADAPTERCAPS *)pOutput;
                RtlZeroMemory(pCaps, Size);
                pCaps->NumExecutionNodes = (USHORT)GetNodeCount(hAdapter);
                pCaps->PagingNodeIndex = VIOGPU_NODE_PAGING;
                pCaps->DxgkPhysicalAdapterHandle =
                    reinterpret_cast<VioGpuDod *>(hAdapter)->GetDxgkInterface()->DeviceHandle;
                pCaps->Flags.GpuMmuSupported = 1;
                return STATUS_SUCCESS;
            }
        case DXGKQAITYPE_HISTORYBUFFERPRECISION:
            {
                // An element per engine. No history is written: the clock would be the processor's.
                if (Size < sizeof(DXGKARG_HISTORYBUFFERPRECISION))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                DXGKARG_HISTORYBUFFERPRECISION *pPrecision = (DXGKARG_HISTORYBUFFERPRECISION *)pOutput;
                RtlZeroMemory(pPrecision, Size);
                for (UINT i = 0; i < min(Size / (UINT)sizeof(*pPrecision), GetNodeCount(hAdapter)); i++)
                {
                    pPrecision[i].PrecisionBits = 64;
                }
                return STATUS_SUCCESS;
            }
        case DXGKQAITYPE_WDDMDEVICECAPS:
            {
                // Before the device starts.
                if (Size < sizeof(DXGK_WDDMDEVICECAPS))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                ((DXGK_WDDMDEVICECAPS *)pOutput)->WDDMVersion = GetVersion().Version;
                return STATUS_SUCCESS;
            }
        case DXGKQAITYPE_PHYSICAL_MEMORY_CAPS:
            {
                // As DXGK_DRIVERCAPS::HighestAcceptableAddress.
                if (Size < sizeof(DXGK_PHYSICAL_MEMORY_CAPS))
                {
                    return STATUS_INVALID_PARAMETER;
                }
                ((DXGK_PHYSICAL_MEMORY_CAPS *)pOutput)->HighestVisibleAddress.QuadPart = (ULONG64)-1;
                return STATUS_SUCCESS;
            }
        // Nothing tells which pages of the memory the GPU writes.
        case DXGKQAITYPE_DIRTYBITTRACKINGCAPS:
        // Zeroes say that the colors of the monitor are those of its EDID.
        case DXGKQAITYPE_QUERYCOLORIMETRYOVERRIDES:
        case DXGKQAITYPE_DISPLAY_DRIVERCAPS_EXTENSION:
        case DXGKQAITYPE_64BITONLYCAPS:
        // Clocks, temperature, fan: the host tells none. Refused, the Task Manager would show no engine at work.
        case DXGKQAITYPE_NODEPERFDATA:
        case DXGKQAITYPE_ADAPTERPERFDATA:
        case DXGKQAITYPE_ADAPTERPERFDATA_CAPS:
            {
                // None of them.
                if (pOutput == NULL || Size == 0)
                {
                    return STATUS_INVALID_PARAMETER;
                }
                RtlZeroMemory(pOutput, Size);
                return STATUS_SUCCESS;
            }
        default:
            return STATUS_NOT_SUPPORTED;
    }
}

static NTSTATUS APIENTRY VioGpu3DQueryAdapterInfo(_In_ CONST HANDLE hAdapter,
                                                  _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    NTSTATUS Status;
    switch (pQueryAdapterInfo->Type)
    {
        case DXGKQAITYPE_UMDRIVERPRIVATE:
            Status = QueryPrivate(hAdapter, pQueryAdapterInfo);
            break;
        case DXGKQAITYPE_QUERYSEGMENT4:
            Status = QuerySegments(hAdapter, pQueryAdapterInfo);
            break;
        default:
            Status = QueryVirtualMemory(hAdapter, pQueryAdapterInfo);
            if (Status == STATUS_NOT_SUPPORTED)
            {
                Status = VioGpuDodQueryAdapterInfo(hAdapter, pQueryAdapterInfo);
            }
            break;
    }
    if (NT_SUCCESS(Status) && pQueryAdapterInfo->Type == DXGKQAITYPE_DRIVERCAPS &&
        pQueryAdapterInfo->OutputDataSize >= RTL_SIZEOF_THROUGH_FIELD(DXGK_DRIVERCAPS, GpuEngineTopology))
    {
        DXGK_DRIVERCAPS *pDriverCaps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;
        // As DriverEntry declares.
        pDriverCaps->WDDMVersion = GetVersion().Version;
        // Each process has its virtual addresses.
        pDriverCaps->MemoryManagementCaps.VirtualAddressingSupported = 1;
        pDriverCaps->MemoryManagementCaps.GpuMmuSupported = 1;
        // Required from WDDM 1.3.
        pDriverCaps->FlipCaps.FlipIndependent = 1;
        // Required from WDDM 1.2: the image of a program takes the place of the desktop on the screen, without a copy.
        // All the images for the screen are alike for the host, which shows any of them (VIOGPU_SHARED_FOR_SCREEN). The
        // user-mode driver says which ones can replace each other (CheckDirectFlipSupport).
        pDriverCaps->SupportDirectFlip = 1;
        // Required from WDDM 1.2 (VioGpu3DResetHwEngine).
        pDriverCaps->SupportPerEngineTDR = 1;
        // The engines, and contexts (DxgkDdiCreateContext).
        pDriverCaps->GpuEngineTopology.NbAsymetricProcessingNodes = GetNodeCount(hAdapter);
        pDriverCaps->SchedulingCaps.MultiEngineAware = 1;
        // The preemption of Windows 8, which a full driver has to support. It is answered when what was submitted
        // before has ended, so no granularity is claimed. It requires the flips to be made by address, at interrupt
        // level (DxgkDdiSetVidPnSourceAddress).
        pDriverCaps->SchedulingCaps.PreemptionAware = 1;
        pDriverCaps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_NONE;
        pDriverCaps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_NONE;
        pDriverCaps->FlipCaps.FlipOnVSyncMmIo = 1;
        // Without VSync too, which every driver has to support: both are shown as soon as the host can. Without this
        // one, Windows gives such a flip a DMA buffer, and the program may not write one (VioGpu3DPresent).
        pDriverCaps->FlipCaps.FlipImmediateMmIo = 1;
        // And when the program accepts tearing, Windows does not wait for VSync between two flips. The bit claims that
        // such a flip never tears within a line (d3dkmddi.h): the host takes whole images.
        pDriverCaps->FlipCaps.FlipImmediateOnHSync = 1;
        pDriverCaps->MaxQueuedFlipOnVSync = 1;
        // The processor writes to a shared primary, and an aperture segment is not CPU visible: Windows refuses the
        // primary unless it is backed by a section (the remarks of DXGK_SEGMENTFLAGS).
        pDriverCaps->MemoryManagementCaps.SectionBackedPrimary = 1;
    }
    else if (Status == STATUS_NOT_SUPPORTED)
    {
        // For a type it does not know: not one of the codes DXGKDDI_QUERYADAPTERINFO may return.
        Status = STATUS_INVALID_PARAMETER;
    }
    // A type not answered yet may be the one Windows needs to go on.
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s type %d, %u bytes: 0x%X\n",
              __FUNCTION__,
              pQueryAdapterInfo->Type,
              pQueryAdapterInfo->OutputDataSize,
              Status));
    return Status;
}

// The user-mode drivers' escapes, then those of the helpers, which viogpudo answers.
static NTSTATUS APIENTRY VioGpu3DEscape(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_ESCAPE *pEscape)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    NTSTATUS Status = pAdapter != NULL ? pAdapter->GetHost3D()->Escape(pEscape) : STATUS_NOT_SUPPORTED;
    return Status == STATUS_NOT_SUPPORTED ? VioGpuDodEscape(hAdapter, pEscape) : Status;
}

static NTSTATUS APIENTRY VioGpu3DCreateDevice(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_CREATEDEVICE *pCreateDevice)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));

    VIOGPU3D_DEVICE *pDevice = new (NonPagedPoolNx) VIOGPU3D_DEVICE;
    if (pDevice == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pDevice->hAdapter = hAdapter;
    ExInitializeFastMutex(&pDevice->Lock);
    pDevice->ContextId = 0;
    pDevice->Epoch = 0;
    InitializeListHead(&pDevice->Entry);
    pDevice->pStopCommands = NULL;
    pDevice->StopSize = 0;
    pCreateDevice->hDevice = pDevice;
    return STATUS_SUCCESS;
}

// Also when the program ends without closing it.
static NTSTATUS APIENTRY VioGpu3DDestroyDevice(_In_ CONST HANDLE hDevice)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));

    VIOGPU3D_DEVICE *pDevice = reinterpret_cast<VIOGPU3D_DEVICE *>(hDevice);
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(pDevice->hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetHost3D()->DestroyContext(pDevice);
    }
    delete[] pDevice->pStopCommands;
    delete pDevice;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCreateProcess(_In_ CONST HANDLE, _Inout_ DXGKARG_CREATEPROCESS *pCreateProcess)
{
    PAGED_CODE();

    VIOGPU3D_PROCESS *pProcess = new (NonPagedPoolNx) VIOGPU3D_PROCESS;
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s %p, flags 0x%X\n", __FUNCTION__, pProcess, pCreateProcess->Flags.Value));
    if (pProcess == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pProcess->hDxgkProcess = pCreateProcess->hDxgkProcess;
    pProcess->IsSystem = pCreateProcess->Flags.SystemProcess;
    pCreateProcess->hKmdProcess = pProcess;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyProcess(_In_ CONST HANDLE, _In_ CONST HANDLE hKmdProcess)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, hKmdProcess));
    delete reinterpret_cast<VIOGPU3D_PROCESS *>(hKmdProcess);
    return STATUS_SUCCESS;
}

// Only called for tables of two levels. The number of entries that fit in whole pages.
static SIZE_T APIENTRY VioGpu3DGetRootPageTableSize(_In_ CONST HANDLE,
                                                    _Inout_ DXGKARG_GETROOTPAGETABLESIZE *pGetRootPageTableSize)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    SIZE_T Size = ROUND_TO_PAGES(max((SIZE_T)pGetRootPageTableSize->NumberOfPte, 1) * GPU_PAGE_TABLE_ENTRY);
    pGetRootPageTableSize->NumberOfPte = (UINT)(Size / GPU_PAGE_TABLE_ENTRY);
    return Size;
}

// Nothing reads the tables, so there is nothing to tell.
static VOID APIENTRY VioGpu3DSetRootPageTable(_In_ CONST HANDLE, _In_ CONST DXGKARG_SETROOTPAGETABLE *)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
}

static NTSTATUS APIENTRY VioGpu3DGetNodeMetadata(_In_ CONST HANDLE hAdapter,
                                                 UINT NodeOrdinalAndAdapterIndex,
                                                 _Out_ DXGKARG_GETNODEMETADATA *pGetNodeMetadata)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node 0x%X\n", __FUNCTION__, NodeOrdinalAndAdapterIndex));

    UINT Node = DXGKNODEMETADATA_GETNODEORDINAL(NodeOrdinalAndAdapterIndex);
    if (Node >= GetNodeCount(hAdapter))
    {
        return STATUS_INVALID_PARAMETER;
    }
    // The name stays empty, but for an engine of another type.
    RtlZeroMemory(pGetNodeMetadata, sizeof(*pGetNodeMetadata));
    // An adapter has exactly one 3D engine, the one that does its 3D work (DXGK_ENGINE_TYPE), and the Task Manager shows
    // it as such. With hardware queues it is theirs, and little more than the presents stays on engine 0.
    BOOLEAN HasQueues = GetNodeCount(hAdapter) > VIOGPU_HW_QUEUE_NODE;
    switch (Node)
    {
        case VIOGPU_NODE_PAGING:
            pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_COPY;
            break;
        case VIOGPU_HW_QUEUE_NODE:
            pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_3D;
            break;
        case VIOGPU_VIDEO_NODE:
            pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_VIDEO_DECODE;
            break;
        case VIOGPU_VIDEO_ENCODE_NODE:
            pGetNodeMetadata->EngineType = DXGK_ENGINE_TYPE_VIDEO_ENCODE;
            break;
        default:
            pGetNodeMetadata->EngineType = HasQueues ? DXGK_ENGINE_TYPE_OTHER : DXGK_ENGINE_TYPE_3D;
            break;
    }
    if (pGetNodeMetadata->EngineType == DXGK_ENGINE_TYPE_OTHER)
    {
        static CONST WCHAR Name[] = L"Present";
        C_ASSERT(sizeof(Name) <= sizeof(pGetNodeMetadata->FriendlyName));
        RtlCopyMemory(pGetNodeMetadata->FriendlyName, Name, sizeof(Name));
    }
    pGetNodeMetadata->Flags.ContextSchedulingSupported = Node >= VIOGPU_HW_QUEUE_NODE;
    pGetNodeMetadata->GpuMmuSupported = TRUE;
    return STATUS_SUCCESS;
}

// For a tool that measures. The clocks are the host's.
static VOID APIENTRY VioGpu3DSetStablePowerState(_In_ CONST HANDLE, _In_ CONST DXGKARG_SETSTABLEPOWERSTATE *)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
}

// NULL for a context without.
static VioGpuHwQueues *GetHwQueues(_In_ CONST VIOGPU3D_CONTEXT *pContext)
{
    PAGED_CODE();
    return pContext->pHwContext != NULL ? pContext->pHwContext->pQueues : NULL;
}

static NTSTATUS APIENTRY VioGpu3DCreateContext(_In_ CONST HANDLE hDevice, _Inout_ DXGKARG_CREATECONTEXT *pCreateContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s node %u, flags 0x%X\n", __FUNCTION__, pCreateContext->NodeOrdinal, pCreateContext->Flags.Value));

    BOOLEAN IsSystem = pCreateContext->Flags.SystemContext || pCreateContext->Flags.GdiContext;
    if (!IsSystem && !pCreateContext->Flags.VirtualAddressing)
    {
        // No program needs physical addresses.
        return STATUS_INVALID_PARAMETER;
    }
    CONST HANDLE hAdapter = reinterpret_cast<CONST VIOGPU3D_DEVICE *>(hDevice)->hAdapter;
    BOOLEAN HasQueues = pCreateContext->NodeOrdinal >= VIOGPU_HW_QUEUE_NODE;
    if (pCreateContext->NodeOrdinal >= GetNodeCount(hAdapter) ||
        HasQueues != (BOOLEAN)pCreateContext->Flags.HwQueueSupported || (IsSystem && HasQueues) ||
        (!IsSystem && pCreateContext->NodeOrdinal == VIOGPU_NODE_PAGING))
    {
        // The engine that moves the memory gives nothing to the host.
        return STATUS_INVALID_PARAMETER;
    }
    VIOGPU3D_CONTEXT *pContext = new (NonPagedPoolNx) VIOGPU3D_CONTEXT;
    if (pContext == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pContext->hDevice = hDevice;
    pContext->IsSystem = IsSystem;
    pContext->IsVirtual = pCreateContext->Flags.VirtualAddressing;
    pContext->pHwContext = NULL;
    if (HasQueues)
    {
        // There is an adapter, as the engine is one that GetNodeCount counts.
        VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
        pContext->pHwContext =
            pAdapter->GetHwQueues(pCreateContext->NodeOrdinal)->CreateContext(pContext, pCreateContext->hContext);
        if (pContext->pHwContext == NULL)
        {
            delete pContext;
            return STATUS_NO_MEMORY;
        }
    }
    pCreateContext->hContext = pContext;
    // The buffers Windows makes for the context. DxgkDdiPresent goes on in another one when a page is not enough. They
    // have to be in the aperture segment, bit 0: with none, Windows 11 24H2 stops in its own code (bugcheck 0x3B) in
    // the driver this one is compared with.
    RtlZeroMemory(&pCreateContext->ContextInfo, sizeof(pCreateContext->ContextInfo));
    pCreateContext->ContextInfo.DmaBufferSize = PAGE_SIZE;
    pCreateContext->ContextInfo.DmaBufferSegmentSet = 1;
    // The commands of a program are in the private data.
    pCreateContext->ContextInfo.DmaBufferPrivateDataSize = IsSystem ? VIOGPU_DMA_RECORDS * sizeof(VIOGPU_DMA_RECORD)
                                                                    : VIOGPU_DMA_PRIV_SIZE_VIRTUAL;
    pCreateContext->ContextInfo.AllocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    pCreateContext->ContextInfo.PatchLocationListSize = DXGK_ALLOCATION_LIST_SIZE_GDICONTEXT;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyContext(_In_ CONST HANDLE hContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    VIOGPU3D_CONTEXT *pContext = reinterpret_cast<VIOGPU3D_CONTEXT *>(hContext);
    VioGpuHwQueues *pQueues = GetHwQueues(pContext);
    if (pQueues != NULL)
    {
        pQueues->DestroyContext(pContext->pHwContext);
    }
    delete pContext;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCreateHwQueue(_In_ CONST HANDLE hHwContext,
                                               _Inout_ DXGKARG_CREATEHWQUEUE *pCreateHwQueue)
{
    PAGED_CODE();

    CONST VIOGPU3D_CONTEXT *pContext = reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(hHwContext);
    VioGpuHwQueues *pQueues = GetHwQueues(pContext);
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s flags 0x%X\n", __FUNCTION__, pCreateHwQueue->Flags.Value));
    // Each of these takes away the submissions, or the progress fence, by which the driver works.
    if (pQueues == NULL || pCreateHwQueue->Flags.NoKmdAccess || pCreateHwQueue->Flags.UserModeSubmission ||
        pCreateHwQueue->Flags.NativeProgressFence)
    {
        return STATUS_INVALID_PARAMETER;
    }
    VIOGPU_HW_QUEUE *pQueue = pQueues->CreateQueue(pContext->pHwContext, pCreateHwQueue->hHwQueue);
    if (pQueue == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pCreateHwQueue->hHwQueue = pQueue;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyHwQueue(_In_ CONST HANDLE hHwQueue)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, hHwQueue));
    VIOGPU_HW_QUEUE *pQueue = reinterpret_cast<VIOGPU_HW_QUEUE *>(hHwQueue);
    pQueue->pQueues->DestroyQueue(pQueue);
    return STATUS_SUCCESS;
}

// Windows suspends the contexts of an engine with hardware queues, as before it takes memory away from their programs.
static NTSTATUS APIENTRY VioGpu3DSuspendContext(_In_ CONST HANDLE, _In_ CONST DXGKARG_SUSPENDCONTEXT *pSuspendContext)
{
    PAGED_CODE();
    CONST VIOGPU3D_CONTEXT *pContext = reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(pSuspendContext->hContext);
    VioGpuHwQueues *pQueues = GetHwQueues(pContext);
    NTSTATUS Status = pQueues != NULL ? pQueues->Suspend(pContext->pHwContext, pSuspendContext->contextSuspendFence)
                                      : STATUS_SUCCESS;
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s fence %I64u, status 0x%X\n", __FUNCTION__, pSuspendContext->contextSuspendFence, Status));
    return Status;
}

static NTSTATUS APIENTRY VioGpu3DResumeContext(_In_ CONST HANDLE, _In_ CONST DXGKARG_RESUMECONTEXT *pResumeContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    CONST VIOGPU3D_CONTEXT *pContext = reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(pResumeContext->hContext);
    VioGpuHwQueues *pQueues = GetHwQueues(pContext);
    if (pQueues != NULL)
    {
        pQueues->Resume(pContext->pHwContext);
    }
    return STATUS_SUCCESS;
}

// The user-mode drivers present on engine 0 (VIOGPU_HW_QUEUE_NODE), but a program may still ask for it here. Only a
// flip by address, which has nothing to write: no processor copies for these queues.
static NTSTATUS APIENTRY VioGpu3DPresentToHwQueue(_In_ CONST HANDLE hHwQueue, _Inout_ DXGKARG_PRESENT *pPresent)
{
    PAGED_CODE();
    if (!pPresent->Flags.Flip || pPresent->pDmaBuffer != NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s refused: flags 0x%X\n", __FUNCTION__, pPresent->Flags.Value));
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    return VioGpu3DPresent(reinterpret_cast<CONST VIOGPU_HW_QUEUE *>(hHwQueue)->pContext->pContext, pPresent);
}

// To add what signals the progress fence to a buffer that Windows made itself. The driver signals it when the
// submission ends: there is nothing to add. Windows does not check that the function is there.
static NTSTATUS APIENTRY VioGpu3DSignalMonitoredFence(_In_ CONST HANDLE, _Inout_ DXGKARG_SIGNALMONITOREDFENCE *)
{
    PAGED_CODE();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DSetSchedulingLogBuffer(_In_ CONST HANDLE hAdapter,
                                                        _In_ CONST DXGKARG_SETSCHEDULINGLOGBUFFER *pSetLog)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s node %u, %u entries\n", __FUNCTION__, pSetLog->NodeOrdinal, pSetLog->NumberOfEntries));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    VioGpuHwQueues *pQueues = pAdapter != NULL ? pAdapter->GetHwQueues(pSetLog->NodeOrdinal) : NULL;
    if (pQueues == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    pQueues->SetLog(pSetLog->LogBufferCpuVa, pSetLog->NumberOfEntries);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DAcquireSwizzlingRange(_In_ CONST HANDLE, _Inout_ DXGKARG_ACQUIRESWIZZLINGRANGE *)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    return STATUS_GRAPHICS_UNSWIZZLING_APERTURE_UNSUPPORTED;
}

static NTSTATUS APIENTRY VioGpu3DReleaseSwizzlingRange(_In_ CONST HANDLE, _In_ CONST DXGKARG_RELEASESWIZZLINGRANGE *)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

// Writes a command to a paging buffer, with a reference on the allocation, and room for the numbers of PageCount pages,
// which the caller fills. NULL when there is no room.
static VIOGPU_MEMORY_COMMAND *AddMemoryCommand(_In_ VioGpuAdapter *pAdapter,
                                               _Inout_ DXGKARG_BUILDPAGINGBUFFER *pArgs,
                                               UINT Type,
                                               _In_ VioGpuAllocation *pAllocation,
                                               LONGLONG Address,
                                               BOOLEAN NeedsNoWait = FALSE,
                                               ULONGLONG Size = 0,
                                               UINT PageCount = 0)
{
    PAGED_CODE();

    UINT CommandSize = sizeof(VIOGPU_MEMORY_COMMAND) + PageCount * sizeof(PFN_NUMBER);
    if (pArgs->pDmaBuffer == NULL || pArgs->DmaSize < CommandSize || pArgs->pDmaBufferPrivateData == NULL ||
        pArgs->DmaBufferPrivateDataSize < sizeof(VIOGPU_DMA_RECORD))
    {
        return NULL;
    }
    VIOGPU_MEMORY_COMMAND *pCommand = (VIOGPU_MEMORY_COMMAND *)pArgs->pDmaBuffer;
    RtlZeroMemory(pCommand, CommandSize);
    pCommand->Header.Type = Type;
    pCommand->Header.Size = CommandSize;
    pCommand->pAllocation = pAllocation;
    pCommand->Address = Address;
    pCommand->Size = Size;
    pCommand->PageCount = PageCount;
    if (Type == VIOGPU_COMMAND_MAP)
    {
        pCommand->pOwnMdl = pAllocation->DescribePages(pArgs->MapApertureSegment.pMdl,
                                                       pArgs->MapApertureSegment.MdlOffset,
                                                       pArgs->MapApertureSegment.NumberOfPages);
    }
    pAdapter->GetPagingEngine()->AddPending(pAllocation);

    VIOGPU_DMA_RECORD *pRecord = (VIOGPU_DMA_RECORD *)pArgs->pDmaBufferPrivateData;
    pRecord->Magic = VIOGPU_DMA_RECORD_MAGIC;
    pRecord->Size = pCommand->Header.Size;
    pRecord->pCommands = pCommand;
    pRecord->NeedsNoWait = NeedsNoWait;
    pRecord->UserCount = 0;
    if (!NeedsNoWait && !pAllocation->IsSurface())
    {
        pRecord->UserCount = pAdapter->GetHost3D()->GetUsers(pAllocation->GetMemory(), pRecord->Users);
    }
    pArgs->pDmaBuffer = (UCHAR *)pCommand + CommandSize;
    pArgs->pDmaBufferPrivateData = pRecord + 1;
    pArgs->DmaBufferPrivateDataSize -= sizeof(*pRecord);
    return pCommand;
}

// Writes what Windows wants done with its memory, for the engine to do in its turn. What needs nothing done succeeds
// without a command: the host has its own page tables, and fills its memory itself. Any error but two is a bugcheck.
static NTSTATUS APIENTRY VioGpu3DBuildPagingBuffer(_In_ CONST HANDLE hAdapter,
                                                   _Inout_ DXGKARG_BUILDPAGINGBUFFER *pBuildPagingBuffer)
{
    PAGED_CODE();
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_UPDATE_PAGE_TABLE)
    {
        // The tables themselves stay as they are: nothing reads them. Only the copies of Windows need what its own say.
        CONST DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *pUpdate = &pBuildPagingBuffer->UpdatePageTable;
        CONST VIOGPU3D_PROCESS *pProcess = reinterpret_cast<CONST VIOGPU3D_PROCESS *>(pUpdate->hProcess);
        BOOLEAN IsSystem = pProcess == NULL || pProcess->IsSystem;
        CONST DXGK_PTE *pFirst = pUpdate->NumPageTableEntries != 0 ? pUpdate->pPageTableEntries : NULL;
        DbgPrint(pUpdate->hAllocation != NULL ? TRACE_LEVEL_WARNING : TRACE_LEVEL_VERBOSE,
                 ("3D: %s page table of %p, system %u, at 0x%I64X, level %u, %p, %u entries, repeat %u, "
                  "first 0x%I64X at 0x%I64X\n",
                  __FUNCTION__,
                  pProcess,
                  IsSystem,
                  pUpdate->FirstPteVirtualAddress,
                  pUpdate->PageTableLevel,
                  pUpdate->hAllocation,
                  pUpdate->NumPageTableEntries,
                  pUpdate->Flags.Repeat,
                  pFirst != NULL ? pFirst->Flags : 0,
                  pFirst != NULL ? pFirst->PageAddress : 0));
        if (pAdapter != NULL && IsSystem)
        {
            pAdapter->GetHost3D()->GetPagingSpace()->Update(pUpdate);
        }
        return STATUS_SUCCESS;
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s operation %d\n", __FUNCTION__, pBuildPagingBuffer->Operation));
    if (pAdapter == NULL)
    {
        return STATUS_SUCCESS;
    }

    // Without an allocation, it is a buffer of Windows.
    VioGpuAllocation *pAllocation = NULL;
    BOOLEAN IsWritten = TRUE;
    switch (pBuildPagingBuffer->Operation)
    {
        case DXGK_OPERATION_MAP_APERTURE_SEGMENT:
            pAllocation = reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->MapApertureSegment.hAllocation);
            if (pAllocation != NULL && pAllocation->IsSurface())
            {
                LONGLONG Address = APERTURE_SEGMENT_ADDRESS +
                                   (LONGLONG)pBuildPagingBuffer->MapApertureSegment.OffsetInPages * PAGE_SIZE;
                IsWritten =
                    AddMemoryCommand(pAdapter, pBuildPagingBuffer, VIOGPU_COMMAND_MAP, pAllocation, Address) != NULL;
            }
            break;
        case DXGK_OPERATION_UNMAP_APERTURE_SEGMENT:
            pAllocation = reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->UnmapApertureSegment.hAllocation);
            if (pAllocation != NULL && pAllocation->IsSurface() && pAdapter->GetPagingEngine()->IsReset())
            {
                pAdapter->GetPagingEngine()->TakeAway(VIOGPU_COMMAND_UNMAP, pAllocation);
            }
            else if (pAllocation != NULL && pAllocation->IsSurface())
            {
                IsWritten =
                    AddMemoryCommand(pAdapter, pBuildPagingBuffer, VIOGPU_COMMAND_UNMAP, pAllocation, 0) != NULL;
            }
            break;
        case DXGK_OPERATION_NOTIFY_RESIDENCY:
        {
            CONST DXGK_BUILDPAGINGBUFFER_NOTIFYRESIDENCY *pNotify = &pBuildPagingBuffer->NotifyResidency;
            pAllocation = reinterpret_cast<VioGpuAllocation *>(pNotify->hAllocation);
            DbgPrint(TRACE_LEVEL_WARNING,
                     ("3D: %s %p, resident %u, segment %u at 0x%I64X\n",
                      __FUNCTION__,
                      pAllocation,
                      pNotify->Resident,
                      pNotify->PhysicalAddress.SegmentId,
                      pNotify->PhysicalAddress.SegmentOffset));
            if (pAllocation != NULL && pAllocation->GetMemory()->IsVisible)
            {
                // From the start of the segment, which the documentation does not say. The address is for the screen.
                LONGLONG Place = -1;
                if (pNotify->Resident)
                {
                    Place = pAdapter->GetHost3D()->GetPlace(pNotify->PhysicalAddress.SegmentId,
                                                            pNotify->PhysicalAddress.SegmentOffset);
                }
                BOOLEAN IsThere = Place >= 0;
                if (!IsThere && pAdapter->GetPagingEngine()->IsReset())
                {
                    pAdapter->GetPagingEngine()->TakeAway(VIOGPU_COMMAND_RESIDENCY, pAllocation);
                    break;
                }
                VIOGPU_MEMORY_COMMAND *pCommand = AddMemoryCommand(pAdapter,
                                                                   pBuildPagingBuffer,
                                                                   VIOGPU_COMMAND_RESIDENCY,
                                                                   pAllocation,
                                                                   IsThere ? SHARED_SEGMENT_ADDRESS + Place : 0,
                                                                   IsThere);
                IsWritten = pCommand != NULL;
                if (IsWritten)
                {
                    pCommand->Place = Place;
                }
            }
            break;
        }
        case DXGK_OPERATION_VIRTUAL_TRANSFER:
        {
            CONST DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL *pTransfer = &pBuildPagingBuffer->TransferVirtual;
            pAllocation = reinterpret_cast<VioGpuAllocation *>(pTransfer->hAllocation);
            if (pAllocation == NULL || !pAllocation->GetMemory()->IsVisible)
            {
                // The host keeps the rest where it is.
                break;
            }
            DbgPrint(TRACE_LEVEL_WARNING,
                     ("3D: %s %p, transfer %d of %I64u bytes at %I64u, from 0x%I64X to 0x%I64X, pass %u\n",
                      __FUNCTION__,
                      pAllocation,
                      pTransfer->TransferDirection,
                      pTransfer->TransferSizeInBytes,
                      pTransfer->AllocationOffsetInBytes,
                      pTransfer->SourceVirtualAddress,
                      pTransfer->DestinationVirtualAddress,
                      pBuildPagingBuffer->MultipassOffset));
            if (pTransfer->TransferDirection == DXGK_MEMORY_TRANSFER_LOCAL_TO_LOCAL)
            {
                // The host shows the same memory at the new place.
                break;
            }
            // A part for each paging buffer.
            ULONGLONG Done = pBuildPagingBuffer->MultipassOffset * TRANSFER_MAX;
            if (Done < pTransfer->TransferSizeInBytes)
            {
                ULONGLONG Size = min(pTransfer->TransferSizeInBytes - Done, TRANSFER_MAX);
                VIOGPU_MEMORY_COMMAND *pCommand =
                    AddMemoryCommand(pAdapter,
                                     pBuildPagingBuffer,
                                     VIOGPU_COMMAND_TRANSFER,
                                     pAllocation,
                                     (LONGLONG)(pTransfer->AllocationOffsetInBytes + Done),
                                     pTransfer->TransferDirection == DXGK_MEMORY_TRANSFER_SYSTEM_TO_LOCAL,
                                     Size,
                                     (UINT)(Size >> PAGE_SHIFT));
                IsWritten = pCommand != NULL;
                if (IsWritten)
                {
                    pCommand->ToGuest = pTransfer->TransferDirection == DXGK_MEMORY_TRANSFER_LOCAL_TO_SYSTEM;
                    // The offset in the allocation is not for these addresses. The place is in one piece.
                    D3DGPU_VIRTUAL_ADDRESS Guest = pCommand->ToGuest ? pTransfer->DestinationVirtualAddress
                                                                     : pTransfer->SourceVirtualAddress;
                    D3DGPU_VIRTUAL_ADDRESS Host = pCommand->ToGuest ? pTransfer->SourceVirtualAddress
                                                                    : pTransfer->DestinationVirtualAddress;
                    VioGpuPagingSpace *pSpace = pAdapter->GetHost3D()->GetPagingSpace();
                    PFN_NUMBER First = 0;
                    LONGLONG Place = -1;
                    if (pSpace->GetPages(Host, VIOGPU_SEGMENT_SHARED, 1, &First))
                    {
                        Place = pAdapter->GetHost3D()->GetPlace(VIOGPU_SEGMENT_SHARED, (ULONGLONG)First << PAGE_SHIFT);
                    }
                    else if (pSpace->GetPages(Host, VIOGPU_SEGMENT_SCREEN, 1, &First))
                    {
                        Place = pAdapter->GetHost3D()->GetPlace(VIOGPU_SEGMENT_SCREEN, (ULONGLONG)First << PAGE_SHIFT);
                    }
                    BOOLEAN IsKnown = Place >= 0 &&
                                      pSpace->GetPages(Guest + Done, 0, pCommand->PageCount, pCommand->Pages);
                    pCommand->Place = Place - (LONGLONG)pTransfer->AllocationOffsetInBytes;
                    if (!IsKnown)
                    {
                        // VioGpuHost3D::Transfer tells that the copy is not done.
                        pCommand->PageCount = 0;
                    }
                }
                if (IsWritten && Done + Size < pTransfer->TransferSizeInBytes)
                {
                    pBuildPagingBuffer->MultipassOffset++;
                    IsWritten = FALSE;
                }
            }
            break;
        }
        default:
            break;
    }
    return IsWritten ? STATUS_SUCCESS : STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
}

// The source displays the primary from here on, where Windows mapped it in the segment, until a flip names another.
static NTSTATUS APIENTRY VioGpu3DCommitVidPn(_In_ CONST HANDLE hAdapter,
                                             _In_ CONST DXGKARG_COMMITVIDPN *CONST pCommitVidPn)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL && pCommitVidPn->hPrimaryAllocation != NULL)
    {
        PHYSICAL_ADDRESS Address =
            reinterpret_cast<VioGpuAllocation *>(pCommitVidPn->hPrimaryAllocation)->GetAddress();
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s source %u, primary %p at 0x%I64X\n",
                  __FUNCTION__,
                  pCommitVidPn->AffectedVidPnSourceId,
                  pCommitVidPn->hPrimaryAllocation,
                  Address.QuadPart));
        pAdapter->GetScreen()->SetSourcePrimary(
            pCommitVidPn->AffectedVidPnSourceId,
            reinterpret_cast<CONST VioGpuAllocation *>(pCommitVidPn->hPrimaryAllocation));
    }
    NTSTATUS Status = VioGpuDodCommitVidPn(hAdapter, pCommitVidPn);
    if (pAdapter != NULL)
    {
        // The frame buffers the commit made are black.
        pAdapter->GetScreen()->Refresh(pCommitVidPn->AffectedVidPnSourceId);
    }
    return Status;
}

// Whether the mode that a VidPN has for a source is of the size that the source has now.
static BOOLEAN HasSameSize(D3DKMDT_HVIDPN hVidPn,
                           _In_ CONST DXGK_VIDPN_INTERFACE *pVidPn,
                           UINT SourceId,
                           _In_ CONST VIOGPU_SOURCE_VIEW *pView)
{
    PAGED_CODE();

    D3DKMDT_HVIDPNSOURCEMODESET hModes = NULL;
    CONST DXGK_VIDPNSOURCEMODESET_INTERFACE *pModes = NULL;
    if (!NT_SUCCESS(pVidPn->pfnAcquireSourceModeSet(hVidPn, SourceId, &hModes, &pModes)))
    {
        return FALSE;
    }
    BOOLEAN IsSame = FALSE;
    CONST D3DKMDT_VIDPN_SOURCE_MODE *pMode = NULL;
    if (NT_SUCCESS(pModes->pfnAcquirePinnedModeInfo(hModes, &pMode)) && pMode != NULL)
    {
        IsSame = pMode->Format.Graphics.PrimSurfSize.cx == pView->Width &&
                 pMode->Format.Graphics.PrimSurfSize.cy == pView->Height;
        pModes->pfnReleaseModeInfo(hModes, pMode);
    }
    pVidPn->pfnReleaseSourceModeSet(hVidPn, hModes);
    return IsSame;
}

// The sources whose path Windows wants left alone: those of a path that is not active, which the host keeps as it was,
// as when Windows powers off a path that it commits, and those that the host shows already, when nothing changed for
// them. Showing one again would flash its display each time that another one changes.
static ULONG GetUntouchedSources(_In_ VioGpuAdapter *pAdapter, _In_ CONST DXGKARG_SETTIMINGSFROMVIDPN *pSetTimings)
{
    PAGED_CODE();

    CONST DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pTopology = NULL;
    D3DKMDT_HVIDPNTOPOLOGY hTopology = NULL;
    if (!NT_SUCCESS(pAdapter->GetDxgkInterface()->DxgkCbQueryVidPnInterface(pSetTimings->hFunctionalVidPn,
                                                                            DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                                            &pVidPn)) ||
        !NT_SUCCESS(pVidPn->pfnGetTopology(pSetTimings->hFunctionalVidPn, &hTopology, &pTopology)))
    {
        return 0;
    }
    ULONG Untouched = 0;
    for (UINT i = 0; i < pSetTimings->PathCount; i++)
    {
        CONST DXGK_SET_TIMING_PATH_INFO *pPath = &pSetTimings->pSetTimingPathInfo[i];
        D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId = D3DDDI_ID_UNINITIALIZED;
        // A path that is removed has no source any more.
        if (!NT_SUCCESS(pTopology->pfnGetPathSourceFromTarget(hTopology, pPath->VidPnTargetId, &SourceId)) ||
            SourceId >= pAdapter->GetController()->GetSourceCount())
        {
            continue;
        }
        VIOGPU_SOURCE_VIEW View;
        pAdapter->GetController()->GetSource(SourceId, &View);
        if (!pPath->Input.Active ||
            (pPath->Input.VidPnPathUpdates == DXGK_PATH_UPDATE_UNMODIFIED && View.ShownOn == pPath->VidPnTargetId &&
             HasSameSize(pSetTimings->hFunctionalVidPn, pVidPn, SourceId, &View)))
        {
            Untouched |= 1UL << SourceId;
        }
    }
    return Untouched;
}

// The source of the path to a target, as a bit, 0 without one.
static ULONG GetSourceBit(_In_ VioGpuAdapter *pAdapter, D3DKMDT_HVIDPN hVidPn, D3DDDI_VIDEO_PRESENT_TARGET_ID TargetId)
{
    PAGED_CODE();

    CONST DXGK_VIDPN_INTERFACE *pVidPn = NULL;
    CONST DXGK_VIDPNTOPOLOGY_INTERFACE *pTopology = NULL;
    D3DKMDT_HVIDPNTOPOLOGY hTopology = NULL;
    D3DDDI_VIDEO_PRESENT_SOURCE_ID SourceId = D3DDDI_ID_UNINITIALIZED;
    if (!NT_SUCCESS(pAdapter->GetDxgkInterface()->DxgkCbQueryVidPnInterface(hVidPn,
                                                                            DXGK_VIDPN_INTERFACE_VERSION_V1,
                                                                            &pVidPn)) ||
        !NT_SUCCESS(pVidPn->pfnGetTopology(hVidPn, &hTopology, &pTopology)) ||
        !NT_SUCCESS(pTopology->pfnGetPathSourceFromTarget(hTopology, TargetId, &SourceId)))
    {
        return 0;
    }
    return SourceId < pAdapter->GetController()->GetSourceCount() ? 1UL << SourceId : 0;
}

// Takes the place of DxgkDdiCommitVidPn, which Windows then no longer calls. The documentation does not tell that the
// desktop needs it from WDDM 3.2 on. There, the window manager sets a mode with an image that it destroys at once,
// before its own. Without this function, Windows takes that image as the one on the display, turns the source off with
// it, and refuses the images that follow (STATUS_GRAPHICS_SETDISPLAYMODE_REQUIRED): the displays flicker without end.
//
// It names no primary: the image comes with a flip, or with DxgkDdiSetVidPnSourceAddress.
//
// A display that cannot be set is told by the state of its path, and does not keep the others from being set nor the
// call from succeeding, as the documentation asks.
static NTSTATUS APIENTRY VioGpu3DSetTimingsFromVidPn(_In_ CONST HANDLE hAdapter,
                                                     _Inout_ DXGKARG_SETTIMINGSFROMVIDPN *pSetTimings)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter == NULL)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    ULONG Untouched = GetUntouchedSources(pAdapter, pSetTimings);
    DXGKARG_COMMITVIDPN Commit = {};
    Commit.hFunctionalVidPn = pSetTimings->hFunctionalVidPn;
    // A display that is gone fails no path: Windows learns it from DxgkDdiQueryChildStatus.
    Commit.MonitorConnectivityChecks = D3DKMDT_MCC_IGNORE;
    Commit.AffectedVidPnSourceId = D3DDDI_ID_ALL;
    NTSTATUS Status = STATUS_SUCCESS;
    BOOLEAN IsTogether = Untouched == 0;
    if (IsTogether)
    {
        // For a display that goes from a source to another.
        Status = VioGpuDodCommitVidPn(hAdapter, &Commit);
        pAdapter->GetScreen()->Refresh(D3DDDI_ID_ALL);
        IsTogether = NT_SUCCESS(Status);
    }
    ULONG Failed = 0;
    for (UINT i = 0; i < pAdapter->GetController()->GetSourceCount() && !IsTogether; i++)
    {
        if ((Untouched & (1UL << i)) == 0)
        {
            Commit.AffectedVidPnSourceId = i;
            NTSTATUS SourceStatus = VioGpuDodCommitVidPn(hAdapter, &Commit);
            if (!NT_SUCCESS(SourceStatus))
            {
                Status = SourceStatus;
                Failed |= 1UL << i;
            }
            pAdapter->GetScreen()->Refresh(i);
        }
    }

    pSetTimings->pResultsFlags->Value = 0;
    for (UINT i = 0; i < pSetTimings->PathCount; i++)
    {
        DXGK_SET_TIMING_PATH_INFO *pPath = &pSetTimings->pSetTimingPathInfo[i];
        BOOLEAN IsSet =
            Failed == 0 || (Failed & GetSourceBit(pAdapter, pSetTimings->hFunctionalVidPn, pPath->VidPnTargetId)) == 0;
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s target %u, update %u, active %u, untouched sources 0x%X, status 0x%X, set %u\n",
                  __FUNCTION__,
                  pPath->VidPnTargetId,
                  pPath->Input.VidPnPathUpdates,
                  pPath->Input.Active,
                  Untouched,
                  Status,
                  IsSet));
        // Windows takes a path as failed without a state of its link, and without a number for it, never 0. A scanout
        // has no link to train.
        pPath->OutputFlags = 0;
        RtlZeroMemory(&pPath->TargetState, sizeof(pPath->TargetState));
        pPath->TargetState.ConnectionChangeId = pAdapter->GetScreen()->GetNextChange();
        pPath->TargetState.TargetId = pPath->VidPnTargetId;
        pPath->TargetState.ConnectionStatus = IsSet ? LinkConfigurationSucceeded : LinkConfigurationFailed;
        pPath->DiagnosticInfo = 0;
        // A new frame buffer is black until the next image.
        BOOLEAN IsChanged = pPath->Input.VidPnPathUpdates != DXGK_PATH_UPDATE_UNMODIFIED;
        pPath->GlitchCause = IsChanged ? DXGK_GLITCH_CAUSE_TIMING_CHANGE : DXGK_GLITCH_CAUSE_NONE;
        pPath->GlitchEffect = IsChanged ? DXGK_GLITCH_EFFECT_BLACK_CONTENT : DXGK_GLITCH_EFFECT_SEAMLESS;
        pPath->GlitchDuration = IsChanged ? DXGK_GLITCH_DURATION_MULTI_FRAME : DXGK_GLITCH_DURATION_NONE;
    }
    // Without a path, nothing else tells it.
    return pSetTimings->PathCount != 0 || Failed == 0 ? STATUS_SUCCESS : Status;
}

// A hidden source is blacked out on the host. Windows does not draw again what is in the primary when it shows it.
static NTSTATUS APIENTRY
VioGpu3DSetVidPnSourceVisibility(_In_ CONST HANDLE hAdapter,
                                 _In_ CONST DXGKARG_SETVIDPNSOURCEVISIBILITY *pSetVidPnSourceVisibility)
{
    PAGED_CODE();
    NTSTATUS Status = VioGpuDodSetVidPnSourceVisibility(hAdapter, pSetVidPnSourceVisibility);
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s source %u, visible %d\n",
              __FUNCTION__,
              pSetVidPnSourceVisibility->VidPnSourceId,
              pSetVidPnSourceVisibility->Visible));
    if (pAdapter != NULL && pSetVidPnSourceVisibility->Visible)
    {
        pAdapter->GetScreen()->Refresh(pSetVidPnSourceVisibility->VidPnSourceId);
    }
    return Status;
}

// No user-mode driver comes with this one, so no command buffer is known.
static NTSTATUS APIENTRY VioGpu3DRender(_In_ CONST HANDLE, _Inout_ DXGKARG_RENDER *)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    return STATUS_INVALID_PARAMETER;
}

// What a copy reads or writes. Every kind has 32-bit pixels, in one of two orders, whether the fourth byte is alpha or
// nothing.
struct PIXELS
{
    LONG Width;
    LONG Height;
    BOOLEAN IsBgr;
};

// FALSE for what the engine cannot read: memory of a program that is not an image described for that.
static BOOLEAN GetPixels(_In_ VioGpuAllocation *pAllocation, _Out_ PIXELS *pPixels)
{
    PAGED_CODE();
    if (pAllocation->IsSurface())
    {
        CONST VIOGPU_SURFACE *pSurface = pAllocation->GetSurface();
        pPixels->Width = (LONG)pSurface->Width;
        pPixels->Height = (LONG)pSurface->Height;
        pPixels->IsBgr = pSurface->Format == D3DDDIFMT_A8R8G8B8 || pSurface->Format == D3DDDIFMT_X8R8G8B8;
        return TRUE;
    }
    CONST VIOGPU_PICTURE *pPicture = &pAllocation->GetMemory()->Picture;
    pPixels->Width = (LONG)pPicture->Width;
    pPixels->Height = (LONG)pPicture->Height;
    pPixels->IsBgr = pPicture->HostFormat == VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM ||
                     pPicture->HostFormat == VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM;
    return pPicture->Stride != 0;
}

// Both lists are at the same place in DXGKARG_PRESENT. The documentation reserves pAllocationInfo for the system, but
// it is what a context with virtual addresses gets (utmapp/viogpu-wddm), and its elements are larger.
static VioGpuAllocation *GetPresentAllocation(_In_ CONST VIOGPU3D_CONTEXT *pContext,
                                              _In_ CONST DXGKARG_PRESENT *pPresent,
                                              UINT Index)
{
    PAGED_CODE();
    HANDLE hOpen = pContext->IsVirtual ? pPresent->pAllocationInfo[Index].hDeviceSpecificAllocation
                                       : pPresent->pAllocationList[Index].hDeviceSpecificAllocation;
    VIOGPU_OPEN_ALLOCATION *pOpen = reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(hOpen);
    return pOpen != NULL ? pOpen->pAllocation : NULL;
}

// Writes a copy into the DMA buffer. Only a plain one: no stretching, rotation, color key, fill or conversion, which
// are traced, to tell whether Windows needs them.
static NTSTATUS APIENTRY VioGpu3DPresent(_In_ CONST HANDLE hContext, _Inout_ DXGKARG_PRESENT *pPresent)
{
    PAGED_CODE();

    CONST VIOGPU3D_CONTEXT *pContext = reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(hContext);

    // A flip by address comes without a DMA buffer: there is only the source to check.
    // DxgkDdiSetVidPnSourceAddress makes it.
    if (pPresent->Flags.Flip && pPresent->pDmaBuffer == NULL)
    {
        VioGpuAllocation *pFlipped = GetPresentAllocation(pContext, pPresent, DXGK_PRESENT_SOURCE_INDEX);
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s flip to %p, flags 0x%X\n", __FUNCTION__, pFlipped, pPresent->Flags.Value));
        return pFlipped != NULL && pFlipped->IsForScreen() ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }

    VioGpuAllocation *pSource = GetPresentAllocation(pContext, pPresent, DXGK_PRESENT_SOURCE_INDEX);
    VioGpuAllocation *pDestination = GetPresentAllocation(pContext, pPresent, DXGK_PRESENT_DESTINATION_INDEX);
    CONST RECT *pSrc = &pPresent->SrcRect;
    CONST RECT *pDst = &pPresent->DstRect;
    DXGK_PRESENTFLAGS Blt = {};
    Blt.Blt = 1;
    // Windows goes by the format that the program gave its own image. The one to copy has the colors of the screen
    // already (VIOGPU_SHARED_TO_COPY).
    Blt.LinearToSrgb = pPresent->Flags.LinearToSrgb && pSource != NULL && !pSource->IsSurface();
    if (pPresent->Flags.Value != Blt.Value || pSrc->right - pSrc->left != pDst->right - pDst->left ||
        pSrc->bottom - pSrc->top != pDst->bottom - pDst->top)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: flags 0x%X, (%d,%d)-(%d,%d) to (%d,%d)-(%d,%d)\n",
                  __FUNCTION__,
                  pPresent->Flags.Value,
                  pSrc->left,
                  pSrc->top,
                  pSrc->right,
                  pSrc->bottom,
                  pDst->left,
                  pDst->top,
                  pDst->right,
                  pDst->bottom));
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    PIXELS From;
    PIXELS To;
    if (pSource == NULL || pDestination == NULL || pSource == pDestination || !pDestination->IsSurface() ||
        !GetPixels(pSource, &From) || !GetPixels(pDestination, &To))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s refused: from %p to %p\n", __FUNCTION__, pSource, pDestination));
        return STATUS_INVALID_HANDLE;
    }
    if (From.IsBgr != To.IsBgr)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: the colors change, blue first %d to %d\n", __FUNCTION__, From.IsBgr, To.IsBgr));
        return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
    }

    CONST UINT HeaderSize = FIELD_OFFSET(VIOGPU_COPY_COMMAND, Rects);
    if (pPresent->DmaSize < HeaderSize + sizeof(RECT) ||
        pPresent->DmaBufferPrivateDataSize < sizeof(VIOGPU_DMA_RECORD) ||
        (!pContext->IsVirtual && pPresent->PatchLocationListOutSize < 2))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: %u bytes, %u private, %u patch locations\n",
                  __FUNCTION__,
                  pPresent->DmaSize,
                  pPresent->DmaBufferPrivateDataSize,
                  pPresent->PatchLocationListOutSize));
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    VIOGPU_COPY_COMMAND *pCopy = (VIOGPU_COPY_COMMAND *)pPresent->pDmaBuffer;
    pCopy->Header.Type = VIOGPU_COMMAND_COPY;
    pCopy->pSource = pSource;
    pCopy->pDestination = pDestination;
    pCopy->OffsetX = pSrc->left - pDst->left;
    pCopy->OffsetY = pSrc->top - pDst->top;
    pCopy->RectCount = 0;

    // The whole rectangle when there are no parts. Each part is cut to both surfaces.
    CONST RECT *pParts = pPresent->SubRectCnt != 0 ? pPresent->pDstSubRects : pDst;
    UINT PartCount = pPresent->SubRectCnt != 0 ? pPresent->SubRectCnt : 1;
    UINT Room = (pPresent->DmaSize - HeaderSize) / sizeof(RECT);
    LONG Left = max(max(pDst->left, 0), -pCopy->OffsetX);
    LONG Top = max(max(pDst->top, 0), -pCopy->OffsetY);
    LONG Right = min(min(pDst->right, To.Width), From.Width - pCopy->OffsetX);
    LONG Bottom = min(min(pDst->bottom, To.Height), From.Height - pCopy->OffsetY);
    UINT Part = pPresent->MultipassOffset;
    for (; Part < PartCount && pCopy->RectCount < Room; Part++)
    {
        RECT Rect;
        Rect.left = max(pParts[Part].left, Left);
        Rect.top = max(pParts[Part].top, Top);
        Rect.right = min(pParts[Part].right, Right);
        Rect.bottom = min(pParts[Part].bottom, Bottom);
        if (Rect.left < Rect.right && Rect.top < Rect.bottom)
        {
            pCopy->Rects[pCopy->RectCount++] = Rect;
        }
    }
    pCopy->Header.Size = HeaderSize + pCopy->RectCount * sizeof(RECT);

    VIOGPU_DMA_RECORD *pRecord = (VIOGPU_DMA_RECORD *)pPresent->pDmaBufferPrivateData;
    pRecord->Magic = VIOGPU_DMA_RECORD_MAGIC;
    pRecord->Size = pCopy->Header.Size;
    pRecord->pCommands = pCopy;
    pRecord->NeedsNoWait = FALSE;
    pRecord->UserCount = 0;

    // Nothing in the buffer is an address to patch, but both surfaces have to be listed: Windows maps them for it. With
    // virtual addresses there is no list.
    if (!pContext->IsVirtual)
    {
        RtlZeroMemory(pPresent->pPatchLocationListOut, 2 * sizeof(D3DDDI_PATCHLOCATIONLIST));
        pPresent->pPatchLocationListOut[0].AllocationIndex = DXGK_PRESENT_SOURCE_INDEX;
        pPresent->pPatchLocationListOut[1].AllocationIndex = DXGK_PRESENT_DESTINATION_INDEX;
        pPresent->pPatchLocationListOut += 2;
    }

    pPresent->pDmaBuffer = (PUCHAR)pPresent->pDmaBuffer + pCopy->Header.Size;
    pPresent->pDmaBufferPrivateData = pRecord + 1;

    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s %p to %p, %u parts of %u\n", __FUNCTION__, pSource, pDestination, pCopy->RectCount, PartCount));
    if (Part < PartCount)
    {
        pPresent->MultipassOffset = Part;
        return STATUS_GRAPHICS_INSUFFICIENT_DMA_BUFFER;
    }
    return STATUS_SUCCESS;
}

// Every completion has been reported by then: the engine reports each as it ends.
static NTSTATUS APIENTRY VioGpu3DQueryCurrentFence(_In_ CONST HANDLE hAdapter,
                                                   _Inout_ DXGKARG_QUERYCURRENTFENCE *pCurrentFence)
{
    PAGED_CODE();
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    pCurrentFence->CurrentFence = 0;
    if (pAdapter != NULL)
    {
        pCurrentFence->CurrentFence = pAdapter->GetEngine(pCurrentFence->NodeOrdinal)->GetLastCompletedFence();
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u, %u\n", __FUNCTION__, pCurrentFence->NodeOrdinal, pCurrentFence->CurrentFence));
    return STATUS_SUCCESS;
}

// Each engine is reset alone, or with the whole adapter.
static NTSTATUS APIENTRY VioGpu3DQueryDependentEngineGroup(_In_ CONST HANDLE,
                                                           _Inout_ DXGKARG_QUERYDEPENDENTENGINEGROUP *pQuery)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u\n", __FUNCTION__, pQuery->NodeOrdinal));
    pQuery->DependentNodeOrdinalMask = 1ULL << (pQuery->NodeOrdinal & 63);
    return STATUS_SUCCESS;
}

// The threads that are the engines always answer, whatever the host does.
static NTSTATUS APIENTRY VioGpu3DQueryEngineStatus(_In_ CONST HANDLE, _Inout_ DXGKARG_QUERYENGINESTATUS *pQuery)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u\n", __FUNCTION__, pQuery->NodeOrdinal));
    pQuery->EngineStatus.Value = 0;
    pQuery->EngineStatus.Responsive = 1;
    return STATUS_SUCCESS;
}

// Engine 0 and the one that moves the memory. Windows would submit again what the other programs have on engine 0,
// which the host already runs, and it resets the adapter anyway when memory was moving. So this fails, which makes
// Windows reset the adapter, as the documentation allows. It also calls this during such a reset, for any engine that
// has work left, and whether the driver claims SupportPerEngineTDR or not, which is not documented.
static NTSTATUS APIENTRY VioGpu3DResetEngine(_In_ CONST HANDLE, _Inout_ DXGKARG_RESETENGINE *pReset)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u refused\n", __FUNCTION__, pReset->NodeOrdinal));
    return STATUS_UNSUCCESSFUL;
}

// One with hardware queues.
static NTSTATUS APIENTRY VioGpu3DResetHwEngine(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_RESETHWENGINE *pReset)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u\n", __FUNCTION__, pReset->NodeOrdinal));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    VioGpuHwQueues *pQueues = pAdapter != NULL ? pAdapter->GetHwQueues(pReset->NodeOrdinal) : NULL;
    return pQueues != NULL ? pQueues->ResetEngine() : STATUS_UNSUCCESSFUL;
}

static NTSTATUS APIENTRY VioGpu3DResumeHwEngine(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_RESUMEHWENGINE *pResume)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s node %u\n", __FUNCTION__, pResume->NodeOrdinal));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    VioGpuHwQueues *pQueues = pAdapter != NULL ? pAdapter->GetHwQueues(pResume->NodeOrdinal) : NULL;
    if (pQueues == NULL)
    {
        return STATUS_UNSUCCESSFUL;
    }
    pQueues->ResumeEngine();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DResetFromTimeout(_In_ CONST HANDLE hAdapter)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        // The programs first: the other may wait for what they do.
        pAdapter->GetEngine()->Reset();
        for (UINT i = 0; i < VIOGPU_HW_ENGINES; i++)
        {
            pAdapter->GetHwQueues(VIOGPU_HW_QUEUE_NODE + i)->Reset();
        }
        pAdapter->GetPagingEngine()->Reset();
        // Every device is lost. The host would still go on with their work, and the next ones would wait for it.
        pAdapter->GetHost3D()->StopContexts();
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DRestartFromTimeout(_In_ CONST HANDLE hAdapter)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetPagingEngine()->Restart();
        pAdapter->GetEngine()->Restart();
        for (UINT i = 0; i < VIOGPU_HW_ENGINES; i++)
        {
            pAdapter->GetHwQueues(VIOGPU_HW_QUEUE_NODE + i)->Restart();
        }
    }
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)

// Called above PASSIVE_LEVEL: not paged.
#pragma code_seg(push)
#pragma code_seg()

// An error from any of the next ones is a bugcheck, but STATUS_INVALID_PARAMETER from VioGpu3DSubmitCommandVirtual.

static NTSTATUS APIENTRY VioGpu3DPatch(_In_ CONST HANDLE, _In_ CONST DXGKARG_PATCH *)
{
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__));
    return STATUS_SUCCESS;
}

// Only a paging buffer, which has no context, and a context of Windows have records (VIOGPU_DMA_RECORD).
static BOOLEAN HasRecords(_In_opt_ HANDLE hContext, DXGK_SUBMITCOMMANDFLAGS Flags)
{
    return Flags.Paging || (hContext != NULL && reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(hContext)->IsSystem);
}

static NTSTATUS APIENTRY VioGpu3DSubmitCommand(_In_ CONST HANDLE hAdapter,
                                               _In_ CONST DXGKARG_SUBMITCOMMAND *pSubmitCommand)
{
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s without an adapter\n", __FUNCTION__));
        return STATUS_SUCCESS;
    }
    UINT Begin = pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset;
    UINT End = pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset;
    VIOGPU_DMA_RECORD *pRecords = NULL;
    if (HasRecords(pSubmitCommand->hContext, pSubmitCommand->Flags) && pSubmitCommand->pDmaBufferPrivateData != NULL &&
        Begin < End && End <= pSubmitCommand->DmaBufferPrivateDataSize)
    {
        pRecords = (VIOGPU_DMA_RECORD *)((UCHAR *)pSubmitCommand->pDmaBufferPrivateData + Begin);
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s flags 0x%X\n", __FUNCTION__, pSubmitCommand->Flags.Value));
    pAdapter->GetEngine(pSubmitCommand->NodeOrdinal)
        ->Submit(pSubmitCommand->SubmissionFenceId,
                 pSubmitCommand->NodeOrdinal,
                 pSubmitCommand->EngineOrdinal,
                 pRecords,
                 pRecords != NULL ? End - Begin : 0);
    return STATUS_SUCCESS;
}

// The private data of a submission come from a program, not from Windows or from VioGpu3DPresent.
static BOOLEAN IsFromProgram(_In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmitCommand)
{
    return !pSubmitCommand->Flags.Paging && !pSubmitCommand->Flags.Present && !pSubmitCommand->Flags.NullRendering &&
           pSubmitCommand->hContext != NULL && pSubmitCommand->DmaBufferUmdPrivateDataSize != 0 &&
           !reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(pSubmitCommand->hContext)->IsSystem;
}

// What VioGpu3DPresent wrote for a program: Windows sets the flag for a buffer that DxgkDdiPresent made.
// DmaBufferUmdPrivateDataSize is then how much it wrote, which the documentation does not say. What follows in the
// buffer may be left from a program.
static BOOLEAN IsPresentOfProgram(_In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmitCommand)
{
    return pSubmitCommand->Flags.Present && !pSubmitCommand->Flags.NullRendering &&
           pSubmitCommand->DmaBufferUmdPrivateDataSize <= pSubmitCommand->DmaBufferPrivateDataSize;
}

// The same for a context with virtual addresses, into the same queues.
static NTSTATUS APIENTRY VioGpu3DSubmitCommandVirtual(_In_ CONST HANDLE hAdapter,
                                                      _In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmitCommand)
{
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s without an adapter\n", __FUNCTION__));
        return STATUS_SUCCESS;
    }
    if (IsFromProgram(pSubmitCommand))
    {
        CONST VIOGPU3D_CONTEXT *pContext = reinterpret_cast<CONST VIOGPU3D_CONTEXT *>(pSubmitCommand->hContext);
        return pAdapter->GetEngine()->SubmitProgram(reinterpret_cast<CONST VIOGPU3D_DEVICE *>(pContext->hDevice),
                                                    pSubmitCommand);
    }
    VIOGPU_DMA_RECORD *pRecords = NULL;
    UINT RecordsSize = 0;
    if (HasRecords(pSubmitCommand->hContext, pSubmitCommand->Flags))
    {
        pRecords = (VIOGPU_DMA_RECORD *)pSubmitCommand->pDmaBufferPrivateData;
        RecordsSize = pSubmitCommand->DmaBufferPrivateDataSize;
    }
    else if (IsPresentOfProgram(pSubmitCommand))
    {
        pRecords = (VIOGPU_DMA_RECORD *)pSubmitCommand->pDmaBufferPrivateData;
        RecordsSize = pSubmitCommand->DmaBufferUmdPrivateDataSize;
    }
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s flags 0x%X, %u bytes of records\n", __FUNCTION__, pSubmitCommand->Flags.Value, RecordsSize));
    pAdapter->GetEngine(pSubmitCommand->NodeOrdinal)
        ->Submit(pSubmitCommand->SubmissionFenceId,
                 pSubmitCommand->NodeOrdinal,
                 pSubmitCommand->EngineOrdinal,
                 pRecords,
                 RecordsSize);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DPreemptCommand(_In_ CONST HANDLE hAdapter,
                                                _In_ CONST DXGKARG_PREEMPTCOMMAND *pPreemptCommand)
{
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s without an adapter\n", __FUNCTION__));
        return STATUS_SUCCESS;
    }
    pAdapter->GetEngine(pPreemptCommand->NodeOrdinal)->Preempt(pPreemptCommand);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DSubmitCommandToHwQueue(_In_ CONST HANDLE,
                                                        _In_ CONST DXGKARG_SUBMITCOMMANDTOHWQUEUE *pSubmitCommand)
{
    return reinterpret_cast<VIOGPU_HW_QUEUE *>(pSubmitCommand->hHwQueue)->pQueues->Submit(pSubmitCommand);
}

// Every 30 ms or so. The host does not give the clock of its GPU, and the engine runs on the processor: the clock of
// the processor stands for both, after utmapp/viogpu-wddm.
static NTSTATUS APIENTRY VioGpu3DCalibrateGpuClock(_In_ CONST HANDLE,
                                                   UINT32,
                                                   UINT32,
                                                   _Out_ DXGKARG_CALIBRATEGPUCLOCK *pClockCalibration)
{
    LARGE_INTEGER Frequency;
    LARGE_INTEGER Counter = KeQueryPerformanceCounter(&Frequency);
    RtlZeroMemory(pClockCalibration, sizeof(*pClockCalibration));
    pClockCalibration->GpuFrequency = (ULONGLONG)Frequency.QuadPart;
    pClockCalibration->GpuClockCounter = (ULONGLONG)Counter.QuadPart;
    pClockCalibration->CpuClockCounter = (ULONGLONG)Counter.QuadPart;
    return STATUS_SUCCESS;
}

// The link to the monitor. A scanout has none: no HDR, no wide colors, no dithering.
#pragma code_seg(push)
#pragma code_seg("PAGE")
static NTSTATUS APIENTRY VioGpu3DUpdateMonitorLinkInfo(_In_ CONST HANDLE,
                                                       _Inout_ DXGKARG_UPDATEMONITORLINKINFO *pUpdate)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s target %u\n", __FUNCTION__, pUpdate->VideoPresentTargetId));
    pUpdate->MonitorLinkInfo.Capabilities.Value = 0;
    RtlZeroMemory(&pUpdate->MonitorLinkInfo.DitheringSupport, sizeof(pUpdate->MonitorLinkInfo.DitheringSupport));
    return STATUS_SUCCESS;
}

// What makes one device of a monitor and of what it contains. Windows has made the identifier from the EDID and the
// target: a scanout has none of its own, so that one stands.
static NTSTATUS APIENTRY VioGpu3DGetChildContainerId(_In_ PVOID,
                                                     _In_ ULONG ChildUid,
                                                     _Inout_ PDXGK_CHILD_CONTAINER_ID)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s target %u\n", __FUNCTION__, ChildUid));
    return ChildUid < MAX_CHILDREN ? STATUS_MONITOR_NO_DESCRIPTOR : STATUS_INVALID_PARAMETER;
}

// What the driver adds to the report that Windows makes when the screen stays black. The places are addresses of the
// GPU. Nothing in it comes from the programs.
#define VIOGPU_BLACK_SCREEN_VERSION 2
struct VIOGPU_BLACK_SCREEN
{
    UINT Version;
    UINT Size;
    UINT IsOpen;
    UINT SourceCount;
    struct
    {
        LONG64 Queued;
        LONG64 Over;
        LONG64 LastCompletedFence;
    } Engines[VIOGPU_ENGINES];
    UINT HwQueuesStarted;
    UINT HwQueuesWaiting;
    struct
    {
        LONG64 Address;
        LONG64 Shown;
        LONG64 PresentId;
    } Sources[MAX_VIEWS];
};

// Windows makes a report when the adapter cannot be added or started, and when the screen stays black. It sorts the
// reports by a name without blanks, the same for the same cause in every version of the driver.
//
// Called while anything else may run, and maybe stuck: it takes no lock and waits for nothing.
static NTSTATUS APIENTRY VioGpu3DCollectDiagnosticInfo(_In_ CONST PDEVICE_OBJECT,
                                                       _Inout_ DXGKARG_COLLECTDIAGNOSTICINFO *pCollect)
{
    PAGED_CODE();

    CONST char *pName = "viogpu3d_unknown";
    pCollect->BufferSizeOut = 0;
    pCollect->DescriptionString[0] = 0;
    if (pCollect->Type == DXGK_DI_ADDDEVICE || pCollect->Type == DXGK_DI_STARTDEVICE)
    {
        // The adapter may be gone already, or never have been there.
        pName = pCollect->Type == DXGK_DI_ADDDEVICE ? "viogpu3d_add_device" : "viogpu3d_start_device";
    }
    else if (pCollect->Type == DXGK_DI_BLACKSCREEN)
    {
        VioGpuAdapter *pAdapter =
            pCollect->hAdapter != NULL ? reinterpret_cast<VioGpuDod *>(pCollect->hAdapter)->GetAdapter() : NULL;
        if (pAdapter == NULL)
        {
            pName = "viogpu3d_not_started";
        }
        else
        {
            VIOGPU_BLACK_SCREEN Report = {};
            Report.Version = VIOGPU_BLACK_SCREEN_VERSION;
            Report.Size = sizeof(Report);
            Report.SourceCount = min(pAdapter->GetController()->GetSourceCount(), (UINT)MAX_VIEWS);
            BOOLEAN IsBusy = FALSE;
            for (UINT i = 0; i < VIOGPU_ENGINES; i++)
            {
                CONST VioGpuEngine *pEngine = pAdapter->GetEngine(i);
                // In this order, or a job that ends in between would be over before it was queued.
                Report.Engines[i].Over = pEngine->GetOverCount();
                Report.Engines[i].Queued = pEngine->GetQueuedCount();
                Report.Engines[i].LastCompletedFence = pEngine->GetLastCompletedFence();
                IsBusy = IsBusy || Report.Engines[i].Queued != Report.Engines[i].Over;
            }
            for (UINT i = 0; i < VIOGPU_HW_ENGINES; i++)
            {
                CONST VioGpuHwQueues *pQueues = pAdapter->GetHwQueues(VIOGPU_HW_QUEUE_NODE + i);
                Report.HwQueuesStarted += pQueues->GetStartedCount();
                Report.HwQueuesWaiting += pQueues->GetWaitingCount();
            }
            IsBusy = IsBusy || Report.HwQueuesStarted != 0 || Report.HwQueuesWaiting != 0;
            BOOLEAN IsNamed = FALSE;
            BOOLEAN IsLate = FALSE;
            for (UINT i = 0; i < Report.SourceCount; i++)
            {
                Report.IsOpen = pAdapter->GetScreen()->GetState(i,
                                                                &Report.Sources[i].Address,
                                                                &Report.Sources[i].Shown,
                                                                &Report.Sources[i].PresentId);
                IsNamed = IsNamed || Report.Sources[i].Address != 0;
                IsLate = IsLate || Report.Sources[i].Address != Report.Sources[i].Shown;
            }
            pName = !Report.IsOpen ? "viogpu3d_device_closed"
                    : !IsNamed     ? "viogpu3d_no_primary"
                    : IsLate       ? "viogpu3d_primary_not_shown"
                    : IsBusy       ? "viogpu3d_engine_at_work"
                                   : "viogpu3d_primary_shown";
            RtlStringCbPrintfA(pCollect->DescriptionString,
                               sizeof(pCollect->DescriptionString),
                               "sources_%u,_programs_%I64d/%I64d,_paging_%I64d/%I64d,_queues_%u/%u",
                               Report.SourceCount,
                               Report.Engines[VIOGPU_NODE_3D].Over,
                               Report.Engines[VIOGPU_NODE_3D].Queued,
                               Report.Engines[VIOGPU_NODE_PAGING].Over,
                               Report.Engines[VIOGPU_NODE_PAGING].Queued,
                               Report.HwQueuesStarted,
                               Report.HwQueuesWaiting);
            if (pCollect->pBuffer != NULL && pCollect->BufferSizeIn >= sizeof(Report))
            {
                RtlCopyMemory(pCollect->pBuffer, &Report, sizeof(Report));
                pCollect->BufferSizeOut = sizeof(Report);
            }
        }
    }
    RtlStringCbCopyA(pCollect->BucketingString, sizeof(pCollect->BucketingString), pName);
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s type %d: %s %s\n", __FUNCTION__, pCollect->Type, pName, pCollect->DescriptionString));
    return STATUS_SUCCESS;
}
#pragma code_seg(pop)

// The flips, at interrupt level. The desktop is the only plane: no other is claimed. VSync reports the number of the
// flip once the host shows the primary, as the one before may be used again from then on.
static NTSTATUS APIENTRY
VioGpu3DSetVidPnSourcePlanes(_In_ CONST HANDLE hAdapter,
                             _Inout_ DXGKARG_SETVIDPNSOURCEADDRESSWITHMULTIPLANEOVERLAY3 *pSet)
{
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    pSet->OutputFlags.Value = 0;
    for (UINT i = 0; i < pSet->PlaneCount; i++)
    {
        DXGK_MULTIPLANE_OVERLAY_PLANE3 *pPlane = pSet->ppPlanes[i];
        pPlane->OutputFlags.Value = 0;
        // Windows turns the plane off when the primary goes away. The source keeps what it shows until the next flip,
        // as one that is not visible does, and the flip counts as done: there is nothing to wait for.
        PHYSICAL_ADDRESS Address = {};
        PHYSICAL_ADDRESS Given = {};
        if (pPlane->InputFlags.Enabled && pPlane->ContextCount != 0 && pPlane->ppContextData[0]->hAllocation != NULL)
        {
            Given = pPlane->ppContextData[0]->SegmentAddress;
            Address = reinterpret_cast<VioGpuAllocation *>(pPlane->ppContextData[0]->hAllocation)->GetAddress();
            if (Address.QuadPart == 0)
            {
                // Windows may name it before its memory is there.
                Address = Given;
            }
        }
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s source %u, plane %u, flip %I64u, flags 0x%X, at 0x%I64X, given 0x%I64X\n",
                  __FUNCTION__,
                  pSet->VidPnSourceId,
                  pPlane->LayerIndex,
                  pPlane->PresentId,
                  pPlane->InputFlags.Value,
                  Address.QuadPart,
                  Given.QuadPart));
        if (pPlane->LayerIndex == 0 && pAdapter != NULL)
        {
            pAdapter->GetScreen()->SetSourceAddress(pSet->VidPnSourceId, Address, pPlane->PresentId);
        }
    }
    return STATUS_SUCCESS;
}

// The same without planes nor numbers. Windows is not expected to use it from WDDM 2.3 on.
static NTSTATUS APIENTRY VioGpu3DSetVidPnSourceAddress(_In_ CONST HANDLE hAdapter,
                                                       _In_ CONST DXGKARG_SETVIDPNSOURCEADDRESS *pSetVidPnSourceAddress)
{
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s source %u at 0x%I64X, flags 0x%X\n",
              __FUNCTION__,
              pSetVidPnSourceAddress->VidPnSourceId,
              pSetVidPnSourceAddress->PrimaryAddress.QuadPart,
              pSetVidPnSourceAddress->Flags.Value));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetScreen()->SetSourceAddress(pSetVidPnSourceAddress->VidPnSourceId,
                                                pSetVidPnSourceAddress->PrimaryAddress,
                                                0);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCollectDbgInfo(_In_ CONST HANDLE, _In_ CONST DXGKARG_COLLECTDBGINFO *pCollectDbgInfo)
{
    DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s reason 0x%X\n", __FUNCTION__, pCollectDbgInfo->Reason));
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)
