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

#include "helper.h"
#include "driver.h"
#include "viogpudo.h"
#include "baseobj.h"
#include "viogpu_allocation.h"
#include <dxgiformat.h>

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

void VioGpuAllocation::SetPages(PHYSICAL_ADDRESS Address, _In_opt_ PMDL pOwnMdl)
{
    PAGED_CODE();

    ClearPages();
    m_Address = Address;
    m_pMdl = pOwnMdl;
}

PMDL VioGpuAllocation::DescribePages(_In_opt_ PMDL pMdl, ULONG MdlOffset, SIZE_T PageCount)
{
    PAGED_CODE();

    if (!m_IsSurface)
    {
        // What a program has is on the host, and the copies of it find its pages on their own (VioGpuPagingSpace).
        return NULL;
    }

    SIZE_T Size = (SIZE_T)m_Surface.Pitch * m_Surface.Height;
    SIZE_T Offset = (SIZE_T)MdlOffset * PAGE_SIZE;
    // Only what is mapped whole can be read or written here. And a partial MDL shares the mapping of its source when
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
        return NULL;
    }
    PVOID VirtualAddress = (PUCHAR)MmGetMdlVirtualAddress(pMdl) + Offset;
    PMDL pOwnMdl = IoAllocateMdl(VirtualAddress, (ULONG)Size, FALSE, FALSE, NULL);
    if (pOwnMdl == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s %p: no memory\n", __FUNCTION__, this));
        return NULL;
    }
    IoBuildPartialMdl(pMdl, pOwnMdl, VirtualAddress, (ULONG)Size);
    return pOwnMdl;
}

PVOID VioGpuAllocation::Map(void)
{
    PAGED_CODE();
    // The pages keep the cache type they have.
    ExAcquireFastMutex(&m_MapLock);
    PVOID pMapped =
        m_pMdl != NULL ? MmGetSystemAddressForMdlSafe(m_pMdl, NormalPagePriority | MdlMappingNoExecute) : NULL;
    ExReleaseFastMutex(&m_MapLock);
    return pMapped;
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
            Surface.IsPrimary = TRUE;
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

// The private data of an allocation is either a surface of ours or what a program wrote, of which nothing can be
// trusted. Copies and checks the latter.
static BOOLEAN ReadMemoryRequest(_In_reads_bytes_opt_(Size) CONST VOID *pPrivateData,
                                 UINT Size,
                                 _Out_ VIOGPU_CREATE_MEMORY *pRequest)
{
    PAGED_CODE();

    RtlZeroMemory(pRequest, sizeof(*pRequest));
    if (pPrivateData == NULL || Size < sizeof(*pRequest))
    {
        return FALSE;
    }
    RtlCopyMemory(pRequest, pPrivateData, sizeof(*pRequest));
    BOOLEAN IsKnown = pRequest->Type == VIOGPU_RESOURCE_TYPE_SHARED;
    if (pRequest->Type == VIOGPU_RESOURCE_TYPE_BLOB)
    {
        IsKnown = pRequest->Blob.blob_mem == VIOGPU_BLOB_MEM_HOST3D &&
                  (pRequest->Blob.blob_flags & ~(VIOGPU_BLOB_FLAG_USE_MAPPABLE | VIOGPU_BLOB_FLAG_USE_SHAREABLE)) == 0;
    }
    return IsKnown && pRequest->Size != 0 && BYTE_OFFSET(pRequest->Size) == 0 &&
           pRequest->CmdSize <= VIOGPU_CREATE_CMD_MAX &&
           pRequest->CmdSize % sizeof(ULONG) == 0 && pRequest->CmdSize <= Size - sizeof(*pRequest);
}

// For what opens it with Direct3D, or presents it. Windows only asks for the formats of a screen.
static D3DDDIFORMAT FormatOf(UINT DxgiFormat)
{
    PAGED_CODE();
    switch (DxgiFormat)
    {
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            return D3DDDIFMT_A8R8G8B8;
        case DXGI_FORMAT_B8G8R8X8_UNORM:
        case DXGI_FORMAT_B8G8R8X8_UNORM_SRGB:
            return D3DDDIFMT_X8R8G8B8;
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            return D3DDDIFMT_A8B8G8R8;
        case DXGI_FORMAT_R10G10B10A2_UNORM:
            return D3DDDIFMT_A2B10G10R10;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:
            return D3DDDIFMT_A16B16G16R16F;
        default:
            return D3DDDIFMT_UNKNOWN;
    }
}

// What a program says of an image it shares, of which nothing can be trusted. FALSE for an image for the screen, or to
// be copied, that could not be read.
static BOOLEAN ReadPicture(_In_ CONST VIOGPU_CREATE_MEMORY *pRequest, _Out_ VIOGPU_PICTURE *pPicture)
{
    PAGED_CODE();

    CONST VIOGPU_RESOURCE_SHARED_OPTIONS *pShared = &pRequest->Shared;
    RtlZeroMemory(pPicture, sizeof(*pPicture));
    pPicture->Width = pShared->width;
    pPicture->Height = pShared->height;
    pPicture->Format = FormatOf(pShared->format);
    if (pShared->primary == 0)
    {
        return TRUE;
    }

    CONST VIOGPU_BLOB_INFO *pInfo = &pShared->ScanoutInfo;
    BOOLEAN IsFormatKnown = pInfo->format == VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM ||
                            pInfo->format == VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM ||
                            pInfo->format == VIRTIO_GPU_FORMAT_R8G8B8A8_UNORM ||
                            pInfo->format == VIRTIO_GPU_FORMAT_R8G8B8X8_UNORM;
    if (!IsFormatKnown || pInfo->width == 0 || pInfo->width > MAX_WIDTH_SIZE || pInfo->height == 0 ||
        pInfo->height > MAX_HEIGHT_SIZE || pInfo->width != pShared->width || pInfo->height != pShared->height ||
        pInfo->strides[0] < pInfo->width * SURFACE_BYTES_PER_PIXEL ||
        pInfo->offsets[0] + (ULONGLONG)pInfo->strides[0] * pInfo->height > pRequest->Size)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: %ux%u, format %u, stride %u from %u, %I64u bytes\n",
                  __FUNCTION__,
                  pInfo->width,
                  pInfo->height,
                  pInfo->format,
                  pInfo->strides[0],
                  pInfo->offsets[0],
                  pRequest->Size));
        return FALSE;
    }
    pPicture->IsPrimary = pShared->primary != VIOGPU_SHARED_TO_COPY;
    pPicture->HostFormat = pInfo->format;
    pPicture->Stride = pInfo->strides[0];
    pPicture->Offset = pInfo->offsets[0];
    return TRUE;
}

// What the processor may look at goes in the memory shared with the host: the host shows it where Windows puts it, and
// a program locks it. So does one that the engine copies. And so does an image for the screen, which its address there
// names, in a segment of its own, or among the others when that is full (VIOGPU_SEGMENT_SCREEN). The rest is in the
// segment of the card, where the place that Windows gives means nothing: the host has its own.
static NTSTATUS CreateMemory(ULONGLONG SharedSize, _Inout_ DXGK_ALLOCATIONINFO *pInfo)
{
    PAGED_CODE();

    VIOGPU_CREATE_MEMORY Request;
    if (!ReadMemoryRequest(pInfo->pPrivateDriverData, pInfo->PrivateDriverDataSize, &Request) ||
        Request.Size > SharedSize)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s refused: type %u, %I64u bytes, command %u, private data %u\n",
                  __FUNCTION__,
                  Request.Type,
                  Request.Size,
                  Request.CmdSize,
                  pInfo->PrivateDriverDataSize));
        return STATUS_INVALID_PARAMETER;
    }
    VIOGPU_MEMORY Memory = {};
    // The host has to let other contexts have what is shared.
    BOOLEAN IsShared = Request.Type == VIOGPU_RESOURCE_TYPE_SHARED;
    Memory.Flags = IsShared ? VIOGPU_BLOB_FLAG_USE_SHAREABLE : Request.Blob.blob_flags;
    Memory.Flags |= IsShared && Request.Shared.primary != 0 ? VIOGPU_BLOB_FLAG_USE_MAPPABLE : 0;
    Memory.IsVisible = (Memory.Flags & VIOGPU_BLOB_FLAG_USE_MAPPABLE) != 0;
    Memory.BlobId = IsShared ? Request.Shared.blob_id : Request.Blob.blob_id;
    Memory.Size = Request.Size;
    Memory.PlacedAt = -1;
    if (IsShared && !ReadPicture(&Request, &Memory.Picture))
    {
        return STATUS_INVALID_PARAMETER;
    }
    VioGpuAllocation *pAllocation = new (NonPagedPoolNx) VioGpuAllocation(&Memory);
    if (pAllocation == NULL)
    {
        return STATUS_NO_MEMORY;
    }

    pInfo->hAllocation = pAllocation;
    pInfo->Size = (SIZE_T)Request.Size;
    pInfo->Alignment = 0;
    pInfo->PitchAlignedSize = 0;
    pInfo->HintedBank.Value = 0;
    // Segment 1 is bit 0 of a set. None to evict to: only an aperture segment may be named there.
    pInfo->PreferredSegment.Value = 0;
    pInfo->PreferredSegment.SegmentId0 = VIOGPU_SEGMENT_CARD;
    pInfo->SupportedReadSegmentSet = 1 << (VIOGPU_SEGMENT_CARD - 1);
    pInfo->SupportedWriteSegmentSet = pInfo->SupportedReadSegmentSet;
    pInfo->EvictionSegmentSet = 0;
    pInfo->PhysicalAdapterIndex = 0;
    pInfo->FlagsWddm2.Value = 0;
    if (Memory.IsVisible)
    {
        // In one piece (AccessedPhysically), at a place that DXGK_OPERATION_NOTIFY_RESIDENCY tells. Evicted to the
        // memory of the guest, with a copy whose page tables tell the pages that take the content (VioGpuPagingSpace).
        pInfo->EvictionSegmentSet = 1;
        pInfo->PreferredSegment.SegmentId0 = VIOGPU_SEGMENT_SHARED;
        pInfo->SupportedReadSegmentSet = 1 << (VIOGPU_SEGMENT_SHARED - 1);
        if (Memory.Picture.IsPrimary)
        {
            pInfo->PreferredSegment.SegmentId0 = VIOGPU_SEGMENT_SCREEN;
            pInfo->PreferredSegment.SegmentId1 = VIOGPU_SEGMENT_SHARED;
            pInfo->SupportedReadSegmentSet |= 1 << (VIOGPU_SEGMENT_SCREEN - 1);
        }
        else
        {
            // Wanted with CpuVisible. Nothing goes there.
            pInfo->SupportedReadSegmentSet |= 1 << (VIOGPU_SEGMENT_NONE - 1);
        }
        pInfo->SupportedWriteSegmentSet = pInfo->SupportedReadSegmentSet;
        // For a program to lock it. None locks an image for the screen: being in a segment that the processor sees is
        // enough for Windows. And with direct flips Windows makes these images shareable, which it refuses together
        // with this flag outside of an aperture segment.
        pInfo->FlagsWddm2.CpuVisible = !Memory.Picture.IsPrimary;
        pInfo->FlagsWddm2.AccessedPhysically = TRUE;
        pInfo->FlagsWddm2.ExplicitResidencyNotification = TRUE;
    }
    pInfo->pAllocationUsageHint = NULL;
    pInfo->AllocationPriority = D3DDDI_ALLOCATIONPRIORITY_NORMAL;
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s %p, type %u, %I64u bytes, flags 0x%X, blob %I64u, %ux%u%s\n",
              __FUNCTION__,
              pAllocation,
              Request.Type,
              Memory.Size,
              Memory.Flags,
              Memory.BlobId,
              Memory.Picture.Width,
              Memory.Picture.Height,
              Memory.Picture.IsPrimary ? " for the screen" : ""));
    return STATUS_SUCCESS;
}

static BOOLEAN IsSurfaceData(_In_reads_bytes_opt_(Size) CONST VOID *pPrivateData, UINT Size)
{
    PAGED_CODE();
    return pPrivateData != NULL && Size >= sizeof(UINT) &&
           *(CONST UINT UNALIGNED *)pPrivateData == VIOGPU_SURFACE_MAGIC;
}

NTSTATUS APIENTRY VioGpu3DCreateAllocation(_In_ CONST HANDLE hAdapter,
                                           _Inout_ DXGKARG_CREATEALLOCATION *pCreateAllocation)
{
    PAGED_CODE();

    NTSTATUS Status = STATUS_SUCCESS;
    UINT Created = 0;
    for (; Created < pCreateAllocation->NumAllocations; Created++)
    {
        DXGK_ALLOCATIONINFO *pInfo = &pCreateAllocation->pAllocationInfo[Created];
        if (!IsSurfaceData(pInfo->pPrivateDriverData, pInfo->PrivateDriverDataSize))
        {
            VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
            Status = CreateMemory(pAdapter != NULL ? pAdapter->GetHost3D()->GetSharedSize() : 0, pInfo);
            if (!NT_SUCCESS(Status))
            {
                break;
            }
            continue;
        }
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
        // Windows then maps the surface in its segment, which tells them (VioGpuAllocation::DescribePages).
        pInfo->FlagsWddm2.Value = 0;
        pInfo->FlagsWddm2.CpuVisible = TRUE;
        pInfo->FlagsWddm2.AccessedPhysically = TRUE;
        // Windows reads the others with the processor, as the one it copies to a window after a present.
        pInfo->FlagsWddm2.Cached = !Surface.IsPrimary;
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
            reinterpret_cast<VioGpuAllocation *>(pCreateAllocation->pAllocationInfo[Created].hAllocation)->Release();
            pCreateAllocation->pAllocationInfo[Created].hAllocation = NULL;
        }
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s failed with status 0x%X\n", __FUNCTION__, Status));
    }
    // No handle for the resource, which is allowed: there is nothing to keep for it.
    return Status;
}

NTSTATUS APIENTRY VioGpu3DDestroyAllocation(_In_ CONST HANDLE hAdapter,
                                            _In_ CONST DXGKARG_DESTROYALLOCATION *pDestroyAllocation)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    for (UINT i = 0; i < pDestroyAllocation->NumAllocations; i++)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, pDestroyAllocation->pAllocationList[i]));
        VioGpuAllocation *pAllocation = reinterpret_cast<VioGpuAllocation *>(pDestroyAllocation->pAllocationList[i]);
        if (!pAllocation->IsSurface() && pAdapter != NULL)
        {
            // First off the screen.
            pAdapter->GetScreen()->ClearPages(pAllocation, TRUE);
            pAdapter->GetHost3D()->DestroyMemory(pAllocation->GetMemory());
        }
        else if (pAdapter != NULL)
        {
            pAdapter->GetScreen()->ClearPages(pAllocation, TRUE);
        }
        pAllocation->Release();
    }
    return STATUS_SUCCESS;
}

NTSTATUS APIENTRY VioGpu3DDescribeAllocation(_In_ CONST HANDLE hAdapter,
                                             _Inout_ DXGKARG_DESCRIBEALLOCATION *pDescribeAllocation)
{
    PAGED_CODE();

    VioGpuAllocation *pAllocation = reinterpret_cast<VioGpuAllocation *>(pDescribeAllocation->hAllocation);
    CONST VIOGPU_SURFACE *pSurface = pAllocation->GetSurface();
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p\n", __FUNCTION__, pAllocation));
    CONST VIOGPU_PICTURE *pPicture = &pAllocation->GetMemory()->Picture;
    BOOLEAN IsSurface = pAllocation->IsSurface();
    if (!IsSurface && pPicture->Width == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }

    pDescribeAllocation->Width = IsSurface ? pSurface->Width : pPicture->Width;
    pDescribeAllocation->Height = IsSurface ? pSurface->Height : pPicture->Height;
    pDescribeAllocation->Format = IsSurface ? pSurface->Format : pPicture->Format;
    // Not multisampled.
    pDescribeAllocation->MultisampleMethod.NumSamples = 0;
    pDescribeAllocation->MultisampleMethod.NumQualityLevels = 0;
    pDescribeAllocation->RefreshRate = pSurface->RefreshRate;
    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(hAdapter)->GetAdapter();
    if (!IsSurface && pPicture->IsPrimary && pAdapter != NULL)
    {
        // Windows refuses to set a mode with a primary that has none. Every mode on offer has this one.
        pDescribeAllocation->RefreshRate.Numerator = pAdapter->GetController()->GetRefreshRate();
        pDescribeAllocation->RefreshRate.Denominator = 1;
    }
    pDescribeAllocation->PrivateDriverFormatAttribute = 0;
    return STATUS_SUCCESS;
}

// Another open of the same memory by the same device has the host let its context use it. Under the lock of the memory.
static BOOLEAN IsAttachedElsewhere(_In_ CONST VIOGPU_MEMORY *pMemory, _In_ CONST VIOGPU_OPEN_ALLOCATION *pOpen)
{
    PAGED_CODE();

    for (CONST LIST_ENTRY *pEntry = pMemory->Opens.Flink; pEntry != &pMemory->Opens; pEntry = pEntry->Flink)
    {
        CONST VIOGPU_OPEN_ALLOCATION *pOther = CONTAINING_RECORD(pEntry, VIOGPU_OPEN_ALLOCATION, Entry);
        if (pOther != pOpen && pOther->pDevice == pOpen->pDevice && pOther->IsAttached)
        {
            return TRUE;
        }
    }
    return FALSE;
}

// The context of a device gets to use the memory with the first open, and until the last is closed.
static void Attach(_In_ VioGpuAdapter *pAdapter, _Inout_ VIOGPU_OPEN_ALLOCATION *pOpen)
{
    PAGED_CODE();

    VIOGPU_MEMORY *pMemory = pOpen->pAllocation->GetMemory();
    ExAcquireFastMutex(&pMemory->Lock);
    pOpen->IsAttached = IsAttachedElsewhere(pMemory, pOpen) ||
                        pAdapter->GetHost3D()->AttachMemory(pOpen->pDevice, pMemory, TRUE);
    InsertTailList(&pMemory->Opens, &pOpen->Entry);
    ExReleaseFastMutex(&pMemory->Lock);
}

static void Detach(_In_opt_ VioGpuAdapter *pAdapter, _Inout_ VIOGPU_OPEN_ALLOCATION *pOpen)
{
    PAGED_CODE();

    VIOGPU_MEMORY *pMemory = pOpen->pAllocation->GetMemory();
    ExAcquireFastMutex(&pMemory->Lock);
    RemoveEntryList(&pOpen->Entry);
    if (pOpen->IsAttached && pAdapter != NULL && !IsAttachedElsewhere(pMemory, pOpen))
    {
        pAdapter->GetHost3D()->AttachMemory(pOpen->pDevice, pMemory, FALSE);
    }
    pOpen->IsAttached = FALSE;
    ExReleaseFastMutex(&pMemory->Lock);
}

// The memory of a program is made on the host here and not in VioGpu3DCreateAllocation, which does not know the device,
// and so neither the context it belongs to. The other devices that open it, for what is shared, only get to use it: it
// belongs to the adapter, and stays until VioGpu3DDestroyAllocation, even when the device that made it is gone. Windows
// opens it for devices of its own too, which have no context.
static NTSTATUS OpenMemory(BOOLEAN Create,
                           _In_ CONST DXGK_OPENALLOCATIONINFO *pInfo,
                           _Inout_ VIOGPU_OPEN_ALLOCATION *pOpen)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(pOpen->pDevice->hAdapter)->GetAdapter();
    if (pAdapter == NULL)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (Create)
    {
        VIOGPU_CREATE_MEMORY Request;
        if (!ReadMemoryRequest(pInfo->pPrivateDriverData, pInfo->PrivateDriverDataSize, &Request))
        {
            return STATUS_INVALID_PARAMETER;
        }
        // The names of the memory are those of the context that makes it.
        if (Request.Type == VIOGPU_RESOURCE_TYPE_SHARED && Request.Shared.create_ctx_id != 0 &&
            Request.Shared.create_ctx_id != pOpen->pDevice->ContextId)
        {
            return STATUS_INVALID_PARAMETER;
        }
        CONST UCHAR *pCommands = (CONST UCHAR *)pInfo->pPrivateDriverData + sizeof(Request);
        NTSTATUS Status = pAdapter->GetHost3D()->CreateMemory(pOpen->pDevice,
                                                              pOpen->pAllocation->GetMemory(),
                                                              pCommands,
                                                              Request.CmdSize);
        if (!NT_SUCCESS(Status))
        {
            return Status == STATUS_INSUFFICIENT_RESOURCES ? STATUS_NO_MEMORY : STATUS_INVALID_PARAMETER;
        }
    }
    Attach(pAdapter, pOpen);
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s resource %u, %s, context %u %s\n",
              __FUNCTION__,
              pOpen->pAllocation->GetMemory()->ResourceId,
              Create ? "created" : "opened",
              pOpen->pDevice->ContextId,
              pOpen->IsAttached ? "has it" : "does not have it"));
    return STATUS_SUCCESS;
}

static void CloseOpened(_In_ VIOGPU_OPEN_ALLOCATION *pOpen)
{
    PAGED_CODE();

    VioGpuAdapter *pAdapter = reinterpret_cast<VioGpuDod *>(pOpen->pDevice->hAdapter)->GetAdapter();
    if (!pOpen->pAllocation->IsSurface())
    {
        Detach(pAdapter, pOpen);
    }
    delete pOpen;
}

NTSTATUS APIENTRY VioGpu3DOpenAllocation(_In_ CONST HANDLE hDevice, _In_ CONST DXGKARG_OPENALLOCATION *pOpenAllocation)
{
    PAGED_CODE();

    VIOGPU3D_DEVICE *pDevice = reinterpret_cast<VIOGPU3D_DEVICE *>(hDevice);
    PDXGKRNL_INTERFACE pDxgkInterface = reinterpret_cast<VioGpuDod *>(pDevice->hAdapter)->GetDxgkInterface();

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
        // DxgkCbGetHandleData is refused from WDDM 2.0. The object is ours: it lasts until DxgkDdiDestroyAllocation,
        // which comes after every DxgkDdiCloseAllocation, so it can be kept past the release.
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
        pOpen->pDevice = pDevice;
        InitializeListHead(&pOpen->Entry);
        pOpen->IsAttached = FALSE;
        if (!pOpen->pAllocation->IsSurface())
        {
            Status = OpenMemory(pOpenAllocation->Flags.Create, pInfo, pOpen);
            if (!NT_SUCCESS(Status))
            {
                delete pOpen;
                break;
            }
        }
        pInfo->hDeviceSpecificAllocation = pOpen;
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %p as %p\n", __FUNCTION__, pOpen->pAllocation, pOpen));
    }

    if (!NT_SUCCESS(Status))
    {
        while (Opened > 0)
        {
            Opened--;
            CloseOpened(reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(
                pOpenAllocation->pOpenAllocation[Opened].hDeviceSpecificAllocation));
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
        CloseOpened(reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(pCloseAllocation->pOpenHandleList[i]));
    }
    return STATUS_SUCCESS;
}

#pragma code_seg(pop)
