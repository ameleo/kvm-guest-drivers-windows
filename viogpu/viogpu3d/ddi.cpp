/*
 * Copyright (C) 2019-2022 Red Hat, Inc.
 *
 * Written By: Vadim Rozenfeld <vrozenfe@redhat.com>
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
static DXGKDDI_CREATECONTEXT VioGpu3DCreateContext;
static DXGKDDI_DESTROYCONTEXT VioGpu3DDestroyContext;
static DXGKDDI_ACQUIRESWIZZLINGRANGE VioGpu3DAcquireSwizzlingRange;
static DXGKDDI_RELEASESWIZZLINGRANGE VioGpu3DReleaseSwizzlingRange;
static DXGKDDI_BUILDPAGINGBUFFER VioGpu3DBuildPagingBuffer;
static DXGKDDI_RENDER VioGpu3DRender;
static DXGKDDI_PRESENT VioGpu3DPresent;
static DXGKDDI_PATCH VioGpu3DPatch;
static DXGKDDI_SUBMITCOMMAND VioGpu3DSubmitCommand;
static DXGKDDI_PREEMPTCOMMAND VioGpu3DPreemptCommand;
static DXGKDDI_QUERYCURRENTFENCE VioGpu3DQueryCurrentFence;
static DXGKDDI_SETVIDPNSOURCEADDRESS VioGpu3DSetVidPnSourceAddress;
static DXGKDDI_COMMITVIDPN VioGpu3DCommitVidPn;
static DXGKDDI_RESETFROMTIMEOUT VioGpu3DResetFromTimeout;
static DXGKDDI_RESTARTFROMTIMEOUT VioGpu3DRestartFromTimeout;
static DXGKDDI_COLLECTDBGINFO VioGpu3DCollectDbgInfo;

// The address of the aperture segment, which the GPU sees. No device has it: the host does not read the segment yet.
#define APERTURE_SEGMENT_ID      1
#define APERTURE_SEGMENT_ADDRESS 0xC0000000LL
#define APERTURE_SEGMENT_SIZE    0x40000000LL
// The memory shared with the host, after it. The address is the driver's choice too.
#define SHARED_SEGMENT_ADDRESS   (APERTURE_SEGMENT_ADDRESS + APERTURE_SEGMENT_SIZE)

// The warnings are in the traces a test package has on.
#define TRACE_CALL() DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s\n", __FUNCTION__))

#pragma code_seg(push)
#pragma code_seg("INIT")

extern "C" NTSTATUS DriverEntry(_In_ DRIVER_OBJECT *pDriverObject, _In_ UNICODE_STRING *pRegistryPath)
{
    PAGED_CODE();
    WPP_INIT_TRACING(pDriverObject, pRegistryPath);

    DbgPrint(TRACE_LEVEL_FATAL, ("---> viogpu3d build on %s %s\n", __DATE__, __TIME__));

    DRIVER_INITIALIZATION_DATA InitialData = {0};

    // The version viogpudo declares: only what differs between the two kinds of driver changes here.
    InitialData.Version = DXGKDDI_INTERFACE_VERSION_WIN8;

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
    InitialData.DxgkDdiSetVidPnSourceVisibility = VioGpuDodSetVidPnSourceVisibility;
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
    InitialData.DxgkDdiPreemptCommand = VioGpu3DPreemptCommand;
    InitialData.DxgkDdiQueryCurrentFence = VioGpu3DQueryCurrentFence;
    InitialData.DxgkDdiSetVidPnSourceAddress = VioGpu3DSetVidPnSourceAddress;
    InitialData.DxgkDdiCommitVidPn = VioGpu3DCommitVidPn;
    InitialData.DxgkDdiResetFromTimeout = VioGpu3DResetFromTimeout;
    InitialData.DxgkDdiRestartFromTimeout = VioGpu3DRestartFromTimeout;
    InitialData.DxgkDdiCollectDbgInfo = VioGpu3DCollectDbgInfo;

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

// Windows asks twice: first how many segments there are, without an array of descriptors, then for each of them
// (learn.microsoft.com/windows-hardware/drivers/display/initializing-use-of-memory-segments).
//
// One aperture segment: pages of the guest at addresses of the GPU, which the paging buffer needs to be in. From the
// viogpu3d of Max (max8rr8), https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943.
//
// Then the memory shared with the host, when there is some, after utmapp/viogpu-wddm: memory of the GPU, which the
// processor sees too. No surface may go there yet (SupportedWriteSegmentSet), so Windows has nothing to put in it.
static NTSTATUS QuerySegments(_In_ CONST HANDLE hAdapter, _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT3))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    DXGK_QUERYSEGMENTOUT3 *pSegmentInfo = (DXGK_QUERYSEGMENTOUT3 *)pQueryAdapterInfo->pOutputData;
    DXGK_SEGMENTDESCRIPTOR3 *pSegment = pSegmentInfo->pSegmentDescriptor;
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %s\n", __FUNCTION__, pSegment == NULL ? "how many" : "which"));

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    ULONGLONG SharedSize = pAdapter != NULL ? pAdapter->GetHost3D()->GetSharedSize() : 0;
    pSegmentInfo->NbSegment = SharedSize != 0 ? 2 : 1;
    if (pSegment == NULL)
    {
        return STATUS_SUCCESS;
    }

    // Segments are numbered from 1.
    pSegmentInfo->PagingBufferSegmentId = APERTURE_SEGMENT_ID;
    pSegmentInfo->PagingBufferSize = 10 * PAGE_SIZE;
    pSegmentInfo->PagingBufferPrivateDataSize = 0;

    RtlZeroMemory(pSegment, sizeof(*pSegment));
    pSegment->Flags.Aperture = TRUE;
    pSegment->Flags.CacheCoherent = TRUE;
    pSegment->BaseAddress.QuadPart = APERTURE_SEGMENT_ADDRESS;
    pSegment->Size = APERTURE_SEGMENT_SIZE;
    pSegment->CommitLimit = pSegment->Size;

    if (SharedSize != 0)
    {
        // CacheCoherent is for aperture segments only, whatever the host maps.
        pSegment++;
        RtlZeroMemory(pSegment, sizeof(*pSegment));
        pSegment->Flags.CpuVisible = TRUE;
        pSegment->BaseAddress.QuadPart = SHARED_SEGMENT_ADDRESS;
        pSegment->CpuTranslatedAddress = pAdapter->GetHost3D()->GetSharedAddress();
        pSegment->Size = (SIZE_T)SharedSize;
        pSegment->CommitLimit = pSegment->Size;
    }
    return STATUS_SUCCESS;
}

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
    Info.SupportedCapsetIDs = pAdapter->GetHost3D()->GetCapsets();
    Info.AdapterLuid = pVioGpuDod->GetAdapterLuid();
    RtlCopyMemory(pQueryAdapterInfo->pOutputData, &Info, sizeof(Info));
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s 3D %d, protocols 0x%I64X\n", __FUNCTION__, Info.Flags.Supports3d, Info.SupportedCapsetIDs));
    return STATUS_SUCCESS;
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
        case DXGKQAITYPE_QUERYSEGMENT3:
            Status = QuerySegments(hAdapter, pQueryAdapterInfo);
            break;
        default:
            Status = VioGpuDodQueryAdapterInfo(hAdapter, pQueryAdapterInfo);
            break;
    }
    if (NT_SUCCESS(Status) && pQueryAdapterInfo->Type == DXGKQAITYPE_DRIVERCAPS &&
        pQueryAdapterInfo->OutputDataSize >= RTL_SIZEOF_THROUGH_FIELD(DXGK_DRIVERCAPS, GpuEngineTopology))
    {
        DXGK_DRIVERCAPS *pDriverCaps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;
        // One engine, and contexts (DxgkDdiCreateContext).
        pDriverCaps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
        pDriverCaps->SchedulingCaps.MultiEngineAware = 1;
        // The preemption of Windows 8, which a full driver has to support. It is answered when what was submitted
        // before has ended, so no granularity is claimed. It requires the flips to be made by address, at interrupt
        // level (DxgkDdiSetVidPnSourceAddress).
        pDriverCaps->SchedulingCaps.PreemptionAware = 1;
        pDriverCaps->PreemptionCaps.GraphicsPreemptionGranularity = D3DKMDT_GRAPHICS_PREEMPTION_NONE;
        pDriverCaps->PreemptionCaps.ComputePreemptionGranularity = D3DKMDT_COMPUTE_PREEMPTION_NONE;
        pDriverCaps->FlipCaps.FlipOnVSyncMmIo = 1;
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
    TRACE_CALL();

    VIOGPU3D_DEVICE *pDevice = new (NonPagedPoolNx) VIOGPU3D_DEVICE;
    if (pDevice == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pDevice->hAdapter = hAdapter;
    ExInitializeFastMutex(&pDevice->Lock);
    pDevice->ContextId = 0;
    pDevice->Epoch = 0;
    pCreateDevice->hDevice = pDevice;
    return STATUS_SUCCESS;
}

// Also when the program ends without closing it.
static NTSTATUS APIENTRY VioGpu3DDestroyDevice(_In_ CONST HANDLE hDevice)
{
    PAGED_CODE();
    TRACE_CALL();

    VIOGPU3D_DEVICE *pDevice = reinterpret_cast<VIOGPU3D_DEVICE *>(hDevice);
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(pDevice->hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetHost3D()->DestroyContext(pDevice);
    }
    delete pDevice;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCreateContext(_In_ CONST HANDLE hDevice, _Inout_ DXGKARG_CREATECONTEXT *pCreateContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s node %u, flags 0x%X\n", __FUNCTION__, pCreateContext->NodeOrdinal, pCreateContext->Flags.Value));

    VIOGPU3D_CONTEXT *pContext = new (NonPagedPoolNx) VIOGPU3D_CONTEXT;
    if (pContext == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pContext->hDevice = hDevice;
    pCreateContext->hContext = pContext;
    // The buffers Windows makes for the context. DxgkDdiPresent goes on in another one when a page is not enough.
    pCreateContext->ContextInfo.DmaBufferSize = PAGE_SIZE;
    pCreateContext->ContextInfo.DmaBufferSegmentSet = 0;
    pCreateContext->ContextInfo.DmaBufferPrivateDataSize = 4 * sizeof(VIOGPU_DMA_RECORD);
    pCreateContext->ContextInfo.AllocationListSize = 16;
    pCreateContext->ContextInfo.PatchLocationListSize = 16;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyContext(_In_ CONST HANDLE hContext)
{
    PAGED_CODE();
    TRACE_CALL();
    delete reinterpret_cast<VIOGPU3D_CONTEXT *>(hContext);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DAcquireSwizzlingRange(_In_ CONST HANDLE, _Inout_ DXGKARG_ACQUIRESWIZZLINGRANGE *)
{
    PAGED_CODE();
    TRACE_CALL();
    return STATUS_GRAPHICS_UNSWIZZLING_APERTURE_UNSUPPORTED;
}

static NTSTATUS APIENTRY VioGpu3DReleaseSwizzlingRange(_In_ CONST HANDLE, _In_ CONST DXGKARG_RELEASESWIZZLINGRANGE *)
{
    PAGED_CODE();
    TRACE_CALL();
    return STATUS_SUCCESS;
}

// Any error but the two it names is a bugcheck. The host does not read the pages of the segment yet, so there is
// nowhere to map them: a surface keeps them, for the engine. To be written with the first thing that reads them.
static NTSTATUS APIENTRY VioGpu3DBuildPagingBuffer(_In_ CONST HANDLE,
                                                   _Inout_ DXGKARG_BUILDPAGINGBUFFER *pBuildPagingBuffer)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s operation %d\n", __FUNCTION__, pBuildPagingBuffer->Operation));

    // Without an allocation, it is a buffer of Windows.
    VioGpuAllocation *pAllocation = NULL;
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT)
    {
        pAllocation = reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->MapApertureSegment.hAllocation);
    }
    else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)
    {
        pAllocation = reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->UnmapApertureSegment.hAllocation);
    }
    if (pAllocation == NULL)
    {
        return STATUS_SUCCESS;
    }

    // The change is made here, not in the paging buffer, so the engine must be done with the surface. Windows waits
    // for it, and calls again.
    if (pAllocation->IsHeld())
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p is in use\n", __FUNCTION__, pAllocation));
        return STATUS_GRAPHICS_ALLOCATION_BUSY;
    }
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT)
    {
        PHYSICAL_ADDRESS Address;
        Address.QuadPart = APERTURE_SEGMENT_ADDRESS +
                           (LONGLONG)pBuildPagingBuffer->MapApertureSegment.OffsetInPages * PAGE_SIZE;
        pAllocation->SetPages(Address,
                              pBuildPagingBuffer->MapApertureSegment.pMdl,
                              pBuildPagingBuffer->MapApertureSegment.MdlOffset,
                              pBuildPagingBuffer->MapApertureSegment.NumberOfPages);
    }
    else
    {
        pAllocation->ClearPages();
    }
    return STATUS_SUCCESS;
}

// Gives the VSync the address of the primary the source displays, which Windows expects in each one. It is where
// Windows mapped the primary in the segment, until DxgkDdiSetVidPnSourceAddress names one: what to report before that
// is not documented. Before the commit, which may start the VSync.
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
        if (Address.QuadPart != 0)
        {
            pAdapter->GetVSync()->SetSourceAddress(pCommitVidPn->AffectedVidPnSourceId, Address);
        }
    }
    return VioGpuDodCommitVidPn(hAdapter, pCommitVidPn);
}

// No user-mode driver comes with this one, so no command buffer is known.
static NTSTATUS APIENTRY VioGpu3DRender(_In_ CONST HANDLE, _Inout_ DXGKARG_RENDER *)
{
    PAGED_CODE();
    TRACE_CALL();
    return STATUS_INVALID_PARAMETER;
}

// The same bytes for the same colors, whether the fourth one is alpha or nothing.
static BOOLEAN ArePixelsAlike(D3DDDIFORMAT First, D3DDDIFORMAT Second)
{
    PAGED_CODE();
    BOOLEAN FirstIsBgr = First == D3DDDIFMT_A8R8G8B8 || First == D3DDDIFMT_X8R8G8B8;
    BOOLEAN SecondIsBgr = Second == D3DDDIFMT_A8R8G8B8 || Second == D3DDDIFMT_X8R8G8B8;
    return FirstIsBgr == SecondIsBgr;
}

static VioGpuAllocation *GetPresentAllocation(_In_ CONST DXGKARG_PRESENT *pPresent, UINT Index)
{
    PAGED_CODE();
    VIOGPU_OPEN_ALLOCATION *pOpen =
        reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(pPresent->pAllocationList[Index].hDeviceSpecificAllocation);
    return pOpen != NULL ? pOpen->pAllocation : NULL;
}

// Writes a copy into the DMA buffer. Only a plain one: no stretching, rotation, color key, fill or conversion, which
// are traced, to tell whether Windows needs them.
static NTSTATUS APIENTRY VioGpu3DPresent(_In_ CONST HANDLE, _Inout_ DXGKARG_PRESENT *pPresent)
{
    PAGED_CODE();

    // A flip by address comes without a DMA buffer: there is only the source to check.
    // DxgkDdiSetVidPnSourceAddress makes it.
    if (pPresent->Flags.Flip && pPresent->pDmaBuffer == NULL)
    {
        VioGpuAllocation *pFlipped = GetPresentAllocation(pPresent, DXGK_PRESENT_SOURCE_INDEX);
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s flip to %p, flags 0x%X\n", __FUNCTION__, pFlipped, pPresent->Flags.Value));
        return pFlipped != NULL ? STATUS_SUCCESS : STATUS_INVALID_HANDLE;
    }

    CONST RECT *pSrc = &pPresent->SrcRect;
    CONST RECT *pDst = &pPresent->DstRect;
    DXGK_PRESENTFLAGS Blt = {};
    Blt.Blt = 1;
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

    VioGpuAllocation *pSource = GetPresentAllocation(pPresent, DXGK_PRESENT_SOURCE_INDEX);
    VioGpuAllocation *pDestination = GetPresentAllocation(pPresent, DXGK_PRESENT_DESTINATION_INDEX);
    if (pSource == NULL || pDestination == NULL || pSource == pDestination)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s refused: from %p to %p\n", __FUNCTION__, pSource, pDestination));
        return STATUS_INVALID_HANDLE;
    }
    CONST VIOGPU_SURFACE *pFrom = pSource->GetSurface();
    CONST VIOGPU_SURFACE *pTo = pDestination->GetSurface();
    if (!ArePixelsAlike(pFrom->Format, pTo->Format))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: format %d to %d\n", __FUNCTION__, pFrom->Format, pTo->Format));
        return STATUS_GRAPHICS_CANNOTCOLORCONVERT;
    }

    CONST UINT HeaderSize = FIELD_OFFSET(VIOGPU_COPY_COMMAND, Rects);
    if (pPresent->DmaSize < HeaderSize + sizeof(RECT) ||
        pPresent->DmaBufferPrivateDataSize < sizeof(VIOGPU_DMA_RECORD) || pPresent->PatchLocationListOutSize < 2)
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
    LONG Right = min(min(pDst->right, (LONG)pTo->Width), (LONG)pFrom->Width - pCopy->OffsetX);
    LONG Bottom = min(min(pDst->bottom, (LONG)pTo->Height), (LONG)pFrom->Height - pCopy->OffsetY);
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

    // Nothing in the buffer is an address to patch, but both surfaces have to be listed: Windows maps them for it.
    RtlZeroMemory(pPresent->pPatchLocationListOut, 2 * sizeof(D3DDDI_PATCHLOCATIONLIST));
    pPresent->pPatchLocationListOut[0].AllocationIndex = DXGK_PRESENT_SOURCE_INDEX;
    pPresent->pPatchLocationListOut[1].AllocationIndex = DXGK_PRESENT_DESTINATION_INDEX;

    pPresent->pDmaBuffer = (PUCHAR)pPresent->pDmaBuffer + pCopy->Header.Size;
    pPresent->pDmaBufferPrivateData = pRecord + 1;
    pPresent->pPatchLocationListOut += 2;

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
    pCurrentFence->CurrentFence = pAdapter != NULL ? pAdapter->GetEngine()->GetLastCompletedFence() : 0;
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %u\n", __FUNCTION__, pCurrentFence->CurrentFence));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DResetFromTimeout(_In_ CONST HANDLE hAdapter)
{
    PAGED_CODE();
    TRACE_CALL();
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetEngine()->Reset();
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DRestartFromTimeout(_In_ CONST HANDLE)
{
    PAGED_CODE();
    TRACE_CALL();
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)

// Called above PASSIVE_LEVEL: not paged.
#pragma code_seg(push)
#pragma code_seg()

// An error from any of the next three is a bugcheck.

static NTSTATUS APIENTRY VioGpu3DPatch(_In_ CONST HANDLE, _In_ CONST DXGKARG_PATCH *)
{
    TRACE_CALL();
    return STATUS_SUCCESS;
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
    pAdapter->GetEngine()->Submit(pSubmitCommand);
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
    pAdapter->GetEngine()->Preempt(pPreemptCommand);
    return STATUS_SUCCESS;
}

// At interrupt level, with FlipOnVSyncMmIo. The next VSync reports the new address.
static NTSTATUS APIENTRY VioGpu3DSetVidPnSourceAddress(_In_ CONST HANDLE hAdapter,
                                                       _In_ CONST DXGKARG_SETVIDPNSOURCEADDRESS *pSetVidPnSourceAddress)
{
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s source %u at 0x%I64X\n",
              __FUNCTION__,
              pSetVidPnSourceAddress->VidPnSourceId,
              pSetVidPnSourceAddress->PrimaryAddress.QuadPart));
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (pAdapter != NULL)
    {
        pAdapter->GetVSync()->SetSourceAddress(pSetVidPnSourceAddress->VidPnSourceId,
                                               pSetVidPnSourceAddress->PrimaryAddress);
    }
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCollectDbgInfo(_In_ CONST HANDLE, _In_ CONST DXGKARG_COLLECTDBGINFO *pCollectDbgInfo)
{
    DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s reason 0x%X\n", __FUNCTION__, pCollectDbgInfo->Reason));
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)
