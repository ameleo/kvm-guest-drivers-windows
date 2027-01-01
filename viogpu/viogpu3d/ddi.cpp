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
// There is one segment, surfaces in it (viogpu_allocation.cpp), and no work for the GPU yet. Every call is traced, to
// tell which ones Windows makes.
//
// The documentation of each is at
// learn.microsoft.com/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-<the type below, in lower case>

static DXGKDDI_QUERYADAPTERINFO VioGpu3DQueryAdapterInfo;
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
    InitialData.DxgkDdiEscape = VioGpuDodEscape;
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
static NTSTATUS QuerySegments(_In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    if (pQueryAdapterInfo->OutputDataSize < sizeof(DXGK_QUERYSEGMENTOUT3))
    {
        return STATUS_BUFFER_TOO_SMALL;
    }

    DXGK_QUERYSEGMENTOUT3 *pSegmentInfo = (DXGK_QUERYSEGMENTOUT3 *)pQueryAdapterInfo->pOutputData;
    DXGK_SEGMENTDESCRIPTOR3 *pSegment = pSegmentInfo->pSegmentDescriptor;
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %s\n", __FUNCTION__, pSegment == NULL ? "how many" : "which"));

    pSegmentInfo->NbSegment = 1;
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
    pSegment->Size = 256 * 1024 * PAGE_SIZE;
    pSegment->CommitLimit = pSegment->Size;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DQueryAdapterInfo(_In_ CONST HANDLE hAdapter,
                                                  _In_ CONST DXGKARG_QUERYADAPTERINFO *pQueryAdapterInfo)
{
    PAGED_CODE();

    NTSTATUS Status = pQueryAdapterInfo->Type == DXGKQAITYPE_QUERYSEGMENT3
                          ? QuerySegments(pQueryAdapterInfo)
                          : VioGpuDodQueryAdapterInfo(hAdapter, pQueryAdapterInfo);
    if (NT_SUCCESS(Status) && pQueryAdapterInfo->Type == DXGKQAITYPE_DRIVERCAPS &&
        pQueryAdapterInfo->OutputDataSize >= RTL_SIZEOF_THROUGH_FIELD(DXGK_DRIVERCAPS, GpuEngineTopology))
    {
        DXGK_DRIVERCAPS *pDriverCaps = (DXGK_DRIVERCAPS *)pQueryAdapterInfo->pOutputData;
        // One engine, and contexts (DxgkDdiCreateContext).
        pDriverCaps->GpuEngineTopology.NbAsymetricProcessingNodes = 1;
        pDriverCaps->SchedulingCaps.MultiEngineAware = 1;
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

// A device and a context hold nothing yet, but Windows needs a handle for each.
struct VIOGPU3D_OBJECT
{
    HANDLE hParent;
};

static HANDLE CreateObject(HANDLE hParent)
{
    PAGED_CODE();

    VIOGPU3D_OBJECT *pObject = new (NonPagedPoolNx) VIOGPU3D_OBJECT;
    if (pObject != NULL)
    {
        pObject->hParent = hParent;
    }
    return pObject;
}

static NTSTATUS APIENTRY VioGpu3DCreateDevice(_In_ CONST HANDLE hAdapter, _Inout_ DXGKARG_CREATEDEVICE *pCreateDevice)
{
    PAGED_CODE();
    TRACE_CALL();

    HANDLE hObject = CreateObject(hAdapter);
    if (hObject == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pCreateDevice->hDevice = hObject;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyDevice(_In_ CONST HANDLE hDevice)
{
    PAGED_CODE();
    TRACE_CALL();
    delete reinterpret_cast<VIOGPU3D_OBJECT *>(hDevice);
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DCreateContext(_In_ CONST HANDLE hDevice, _Inout_ DXGKARG_CREATECONTEXT *pCreateContext)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s node %u, flags 0x%X\n", __FUNCTION__, pCreateContext->NodeOrdinal, pCreateContext->Flags.Value));

    HANDLE hObject = CreateObject(hDevice);
    if (hObject == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    pCreateContext->hContext = hObject;
    // The buffers Windows makes for the context: small ones, as no command goes into them yet.
    pCreateContext->ContextInfo.DmaBufferSize = PAGE_SIZE;
    pCreateContext->ContextInfo.DmaBufferSegmentSet = 0;
    pCreateContext->ContextInfo.DmaBufferPrivateDataSize = 0;
    pCreateContext->ContextInfo.AllocationListSize = 16;
    pCreateContext->ContextInfo.PatchLocationListSize = 16;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DDestroyContext(_In_ CONST HANDLE hContext)
{
    PAGED_CODE();
    TRACE_CALL();
    delete reinterpret_cast<VIOGPU3D_OBJECT *>(hContext);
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

// Any error but the two it names is a bugcheck. The host does not read the pages of the segment yet, so there is nowhere
// to map them: only the address of a surface is kept. To be written with the first thing that reads them.
static NTSTATUS APIENTRY VioGpu3DBuildPagingBuffer(_In_ CONST HANDLE,
                                                   _Inout_ DXGKARG_BUILDPAGINGBUFFER *pBuildPagingBuffer)
{
    PAGED_CODE();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s operation %d\n", __FUNCTION__, pBuildPagingBuffer->Operation));

    PHYSICAL_ADDRESS Address = {};
    if (pBuildPagingBuffer->Operation == DXGK_OPERATION_MAP_APERTURE_SEGMENT)
    {
        // Without an allocation, it is a buffer of Windows. Another part of a surface mapped in parts says nothing of
        // where it starts.
        if (pBuildPagingBuffer->MapApertureSegment.hAllocation != NULL &&
            pBuildPagingBuffer->MapApertureSegment.MdlOffset == 0)
        {
            Address.QuadPart = APERTURE_SEGMENT_ADDRESS +
                               (LONGLONG)pBuildPagingBuffer->MapApertureSegment.OffsetInPages * PAGE_SIZE;
            reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->MapApertureSegment.hAllocation)
                ->SetAddress(Address);
        }
    }
    else if (pBuildPagingBuffer->Operation == DXGK_OPERATION_UNMAP_APERTURE_SEGMENT)
    {
        if (pBuildPagingBuffer->UnmapApertureSegment.hAllocation != NULL)
        {
            reinterpret_cast<VioGpuAllocation *>(pBuildPagingBuffer->UnmapApertureSegment.hAllocation)
                ->SetAddress(Address);
        }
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

static NTSTATUS APIENTRY VioGpu3DPresent(_In_ CONST HANDLE, _Inout_ DXGKARG_PRESENT *)
{
    PAGED_CODE();
    TRACE_CALL();
    return STATUS_INSUFFICIENT_RESOURCES;
}

// The GPU has done all it was given, which is nothing.
static NTSTATUS APIENTRY VioGpu3DQueryCurrentFence(_In_ CONST HANDLE, _Inout_ DXGKARG_QUERYCURRENTFENCE *pCurrentFence)
{
    PAGED_CODE();
    TRACE_CALL();
    pCurrentFence->CurrentFence = 0;
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DResetFromTimeout(_In_ CONST HANDLE)
{
    PAGED_CODE();
    TRACE_CALL();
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

// An error from any of the next three is a bugcheck. A command submitted is not completed yet: Windows then takes the
// GPU as hung.

static NTSTATUS APIENTRY VioGpu3DPatch(_In_ CONST HANDLE, _In_ CONST DXGKARG_PATCH *)
{
    TRACE_CALL();
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DSubmitCommand(_In_ CONST HANDLE, _In_ CONST DXGKARG_SUBMITCOMMAND *pSubmitCommand)
{
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s fence %u, not completed yet\n", __FUNCTION__, pSubmitCommand->SubmissionFenceId));
    return STATUS_SUCCESS;
}

static NTSTATUS APIENTRY VioGpu3DPreemptCommand(_In_ CONST HANDLE, _In_ CONST DXGKARG_PREEMPTCOMMAND *pPreemptCommand)
{
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s fence %u, not completed yet\n", __FUNCTION__, pPreemptCommand->PreemptionFenceId));
    return STATUS_SUCCESS;
}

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
