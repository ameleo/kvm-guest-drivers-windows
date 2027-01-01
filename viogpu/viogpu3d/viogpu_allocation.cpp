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

#include "helper.h"
#include "driver.h"
#include "viogpudo.h"
#include "baseobj.h"
#include "viogpu_allocation.h"

#if !DBG
#include "viogpu_allocation.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuAllocation::ClearPages(void)
{
    PAGED_CODE();

    m_Address.QuadPart = 0;
    if (m_pMdl != NULL)
    {
        // Ends the mapping of Map too.
        IoFreeMdl(m_pMdl);
        m_pMdl = NULL;
    }
}

void VioGpuAllocation::SetPages(PHYSICAL_ADDRESS Address, _In_ PMDL pMdl, ULONG MdlOffset, SIZE_T PageCount)
{
    PAGED_CODE();

    ClearPages();
    m_Address = Address;

    SIZE_T Size = (SIZE_T)m_Surface.Pitch * m_Surface.Height;
    SIZE_T Offset = (SIZE_T)MdlOffset * PAGE_SIZE;
    // Only a surface mapped whole can be read or written here. And a partial MDL shares the mapping of its source when
    // there is one, which would end with it.
    if (pMdl == NULL || MmGetMdlByteOffset(pMdl) != 0 || Offset + Size > MmGetMdlByteCount(pMdl) ||
        PageCount < BYTES_TO_PAGES(Size) || (pMdl->MdlFlags & (MDL_MAPPED_TO_SYSTEM_VA | MDL_SOURCE_IS_NONPAGED_POOL)))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s %p: %Iu pages from %lu not taken, MDL of %lu bytes, flags 0x%X\n",
                  __FUNCTION__,
                  this,
                  PageCount,
                  MdlOffset,
                  pMdl != NULL ? MmGetMdlByteCount(pMdl) : 0,
                  pMdl != NULL ? pMdl->MdlFlags : 0));
        return;
    }
    PVOID VirtualAddress = (PUCHAR)MmGetMdlVirtualAddress(pMdl) + Offset;
    m_pMdl = IoAllocateMdl(VirtualAddress, (ULONG)Size, FALSE, FALSE, NULL);
    if (m_pMdl == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s %p: no memory\n", __FUNCTION__, this));
        return;
    }
    IoBuildPartialMdl(pMdl, m_pMdl, VirtualAddress, (ULONG)Size);
}

PVOID VioGpuAllocation::Map(void)
{
    PAGED_CODE();
    // The pages keep the cache type they have.
    return m_pMdl != NULL ? MmGetSystemAddressForMdlSafe(m_pMdl, NormalPagePriority | MdlMappingNoExecute) : NULL;
}

static BOOLEAN IsFormatSupported(D3DDDIFORMAT Format)
{
    PAGED_CODE();
    return Format == D3DDDIFMT_A8R8G8B8 || Format == D3DDDIFMT_X8R8G8B8 || Format == D3DDDIFMT_A8B8G8R8 ||
           Format == D3DDDIFMT_X8B8G8R8;
}

static BOOLEAN IsSurfaceValid(_In_ CONST VIOGPU_SURFACE *pSurface)
{
    PAGED_CODE();
    // The size follows from these, and cannot overflow within the limits.
    return pSurface->Magic == VIOGPU_SURFACE_MAGIC && pSurface->Width != 0 && pSurface->Width <= MAX_WIDTH_SIZE &&
           pSurface->Height != 0 && pSurface->Height <= MAX_HEIGHT_SIZE &&
           pSurface->Pitch == pSurface->Width * SURFACE_BYTES_PER_PIXEL && IsFormatSupported(pSurface->Format);
}

// Copies the private data of an allocation, then checks the copy.
static BOOLEAN ReadSurface(_In_reads_bytes_opt_(Size) CONST VOID *pPrivateData,
                           UINT Size,
                           _Out_ VIOGPU_SURFACE *pSurface)
{
    PAGED_CODE();

    RtlZeroMemory(pSurface, sizeof(*pSurface));
    if (pPrivateData == NULL || Size < sizeof(*pSurface))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s %u bytes of private data\n", __FUNCTION__, Size));
        return FALSE;
    }
    RtlCopyMemory(pSurface, pPrivateData, sizeof(*pSurface));
    if (!IsSurfaceValid(pSurface))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: %ux%u, pitch %u, format %d\n",
                  __FUNCTION__,
                  pSurface->Width,
                  pSurface->Height,
                  pSurface->Pitch,
                  pSurface->Format));
        return FALSE;
    }
    return TRUE;
}

// Called for the size of the private data, without buffers, then for the data. STATUS_SUCCESS and STATUS_NO_MEMORY are
// the only answers it may give.
NTSTATUS APIENTRY VioGpu3DGetStandardAllocationDriverData(_In_ CONST HANDLE,
                                                          _Inout_ DXGKARG_GETSTANDARDALLOCATIONDRIVERDATA *pData)
{
    PAGED_CODE();

    VIOGPU_SURFACE Surface = {};
    Surface.Magic = VIOGPU_SURFACE_MAGIC;
    switch (pData->StandardAllocationType)
    {
        case D3DKMDT_STANDARDALLOCATION_SHAREDPRIMARYSURFACE:
            Surface.Width = pData->pCreateSharedPrimarySurfaceData->Width;
            Surface.Height = pData->pCreateSharedPrimarySurfaceData->Height;
            Surface.Format = pData->pCreateSharedPrimarySurfaceData->Format;
            Surface.RefreshRate = pData->pCreateSharedPrimarySurfaceData->RefreshRate;
            break;
        case D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE:
            Surface.Width = pData->pCreateShadowSurfaceData->Width;
            Surface.Height = pData->pCreateShadowSurfaceData->Height;
            Surface.Format = pData->pCreateShadowSurfaceData->Format;
            break;
        case D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE:
            Surface.Width = pData->pCreateStagingSurfaceData->Width;
            Surface.Height = pData->pCreateStagingSurfaceData->Height;
            Surface.Format = D3DDDIFMT_X8R8G8B8;
            break;
        default:
            DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s type %d refused\n", __FUNCTION__, pData->StandardAllocationType));
            return STATUS_NO_MEMORY;
    }

    BOOLEAN SizeOnly = pData->pAllocationPrivateDriverData == NULL;
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s type %d, %ux%u, format %d, %s\n",
              __FUNCTION__,
              pData->StandardAllocationType,
              Surface.Width,
              Surface.Height,
              Surface.Format,
              SizeOnly ? "size" : "data"));

    // All of it is in the data of the allocation: one of the two sizes may be 0, not both.
    // Both are out parameters, so the buffer of the second call is taken to be as large as the first one asked.
    pData->ResourcePrivateDriverDataSize = 0;
    pData->AllocationPrivateDriverDataSize = sizeof(Surface);
    if (SizeOnly)
    {
        // The data of the surface may not be changed by this call.
        return STATUS_SUCCESS;
    }

    if (Surface.Width <= MAX_WIDTH_SIZE)
    {
        Surface.Pitch = Surface.Width * SURFACE_BYTES_PER_PIXEL;
    }
    if (!IsSurfaceValid(&Surface))
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s refused\n", __FUNCTION__));
        return STATUS_NO_MEMORY;
    }
    if (pData->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_SHADOWSURFACE)
    {
        pData->pCreateShadowSurfaceData->Pitch = Surface.Pitch;
    }
    else if (pData->StandardAllocationType == D3DKMDT_STANDARDALLOCATION_STAGINGSURFACE)
    {
        pData->pCreateStagingSurfaceData->Pitch = Surface.Pitch;
    }
    RtlCopyMemory(pData->pAllocationPrivateDriverData, &Surface, sizeof(Surface));
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY VioGpu3DCreateAllocation(_In_ CONST HANDLE, _Inout_ DXGKARG_CREATEALLOCATION *pCreateAllocation)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    UINT Created = 0;
    for (; Created < pCreateAllocation->NumAllocations; Created++)
    {
        DXGK_ALLOCATIONINFO *pInfo = &pCreateAllocation->pAllocationInfo[Created];
        VIOGPU_SURFACE Surface;
        if (!ReadSurface(pInfo->pPrivateDriverData, pInfo->PrivateDriverDataSize, &Surface))
        {
            Status = STATUS_INVALID_PARAMETER;
            break;
        }
        VioGpuAllocation *pAllocation = new (NonPagedPoolNx) VioGpuAllocation(&Surface);
        if (pAllocation == NULL)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }

        pInfo->hAllocation = pAllocation;
        pInfo->Size = (SIZE_T)Surface.Pitch * Surface.Height;
        pInfo->Alignment = 0;
        pInfo->PitchAlignedSize = 0;
        pInfo->HintedBank.Value = 0;
        // The aperture segment, the only one: number 1, which is bit 0 of a set.
        pInfo->PreferredSegment.Value = 0;
        pInfo->PreferredSegment.SegmentId0 = 1;
        pInfo->SupportedReadSegmentSet = 1;
        pInfo->SupportedWriteSegmentSet = 1;
        pInfo->EvictionSegmentSet = 1;
        pInfo->PhysicalAdapterIndex = 0;
        // A primary may not be cached nor fixed in memory. The engine uses the pages themselves, not a virtual address:
        // Windows then maps the surface in its segment, which tells them (VioGpuAllocation::SetPages).
        pInfo->FlagsWddm2.Value = 0;
        pInfo->FlagsWddm2.CpuVisible = TRUE;
        pInfo->FlagsWddm2.AccessedPhysically = TRUE;
        pInfo->pAllocationUsageHint = NULL;
        pInfo->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;

        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s %p, %ux%u, %Iu bytes\n",
                  __FUNCTION__,
                  pAllocation,
                  Surface.Width,
                  Surface.Height,
                  pInfo->Size));
    }

    if (!NT_SUCCESS(Status))
    {
        // All of them or none.
        while (Created > 0)
        {
            Created--;
            delete reinterpret_cast<VioGpuAllocation *>(pCreateAllocation->pAllocationInfo[Created].hAllocation);
            pCreateAllocation->pAllocationInfo[Created].hAllocation = NULL;
        }
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s failed with status 0x%X\n", __FUNCTION__, Status));
    }
    // No handle for the resource, which is allowed: there is nothing to keep for it.
    return Status;
}

NTSTATUS APIENTRY VioGpu3DDestroyAllocation(_In_ CONST HANDLE, _In_ CONST DXGKARG_DESTROYALLOCATION *pDestroyAllocation)
{
    PAGED_CODE();

    for (UINT i = 0; i < pDestroyAllocation->NumAllocations; i++)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, pDestroyAllocation->pAllocationList[i]));
        delete reinterpret_cast<VioGpuAllocation *>(pDestroyAllocation->pAllocationList[i]);
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY VioGpu3DDescribeAllocation(_In_ CONST HANDLE, _Inout_ DXGKARG_DESCRIBEALLOCATION *pDescribeAllocation)
{
    PAGED_CODE();

    CONST VIOGPU_SURFACE *pSurface =
        reinterpret_cast<VioGpuAllocation *>(pDescribeAllocation->hAllocation)->GetSurface();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, pDescribeAllocation->hAllocation));

    pDescribeAllocation->Width = pSurface->Width;
    pDescribeAllocation->Height = pSurface->Height;
    pDescribeAllocation->Format = pSurface->Format;
    // Not multisampled.
    pDescribeAllocation->MultisampleMethod.NumSamples = 0;
    pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
    pDescribeAllocation->RefreshRate = pSurface->RefreshRate;
    pDescribeAllocation->PrivateDriverFormatAttribute = 0;
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY VioGpu3DOpenAllocation(_In_ CONST HANDLE hDevice, _In_ CONST DXGKARG_OPENALLOCATION *pOpenAllocation)
{
    PAGED_CODE();

    PDXGKRNL_INTERFACE pDxgkInterface =
        reinterpret_cast<VioGpuDod *>(reinterpret_cast<VIOGPU3D_DEVICE *>(hDevice)->hAdapter)->GetDxgkInterface();

    NTSTATUS Status = STATUS_SUCCESS;
    UINT Opened = 0;
    for (; Opened < pOpenAllocation->NumAllocations; Opened++)
    {
        DXGK_OPENALLOCATIONINFO *pInfo = &pOpenAllocation->pOpenAllocation[Opened];
        VIOGPU_OPEN_ALLOCATION *pOpen = new (NonPagedPoolNx) VIOGPU_OPEN_ALLOCATION;
        if (pOpen == NULL)
        {
            Status = STATUS_NO_MEMORY;
            break;
        }
        DXGKARGCB_GETHANDLEDATA HandleData = {};
        HandleData.hObject = pInfo->hAllocation;
        HandleData.Type = DXGK_HANDLE_ALLOCATION;
        // DxgkCbGetHandleData is refused from WDDM 2.0. The object is ours: it lasts until DxgkDdiDestroyAllocation, which
        // comes after every DxgkDdiCloseAllocation, so it can be kept past the release.
        DXGKARGCB_RELEASEHANDLEDATA Release = {};
        Release.Type = DXGK_HANDLE_ALLOCATION;
        pOpen->pAllocation = reinterpret_cast<VioGpuAllocation *>(
            pDxgkInterface->DxgkCbAcquireHandleData(&HandleData, &Release.ReleaseHandle));
        if (Release.ReleaseHandle != NULL)
        {
            pDxgkInterface->DxgkCbReleaseHandleData(Release);
        }
        if (pOpen->pAllocation == NULL)
        {
            delete pOpen;
            Status = STATUS_INVALID_HANDLE;
            break;
        }
        pInfo->hDeviceSpecificAllocation = pOpen;
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p as %p\n", __FUNCTION__, pOpen->pAllocation, pOpen));
    }

    if (!NT_SUCCESS(Status))
    {
        while (Opened > 0)
        {
            Opened--;
            delete reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(
                pOpenAllocation->pOpenAllocation[Opened].hDeviceSpecificAllocation);
            pOpenAllocation->pOpenAllocation[Opened].hDeviceSpecificAllocation = NULL;
        }
    }
    return Status;
}

NTSTATUS APIENTRY VioGpu3DCloseAllocation(_In_ CONST HANDLE, _In_ CONST DXGKARG_CLOSEALLOCATION *pCloseAllocation)
{
    PAGED_CODE();

    for (UINT i = 0; i < pCloseAllocation->NumAllocations; i++)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, pCloseAllocation->pOpenHandleList[i]));
        delete reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(pCloseAllocation->pOpenHandleList[i]);
    }
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)
