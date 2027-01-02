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
#include "viogpu_host3d.h"

#if !DBG
#include "viogpu_host3d.tmh"
#endif

// The capability of a shared memory region, as the virtio specification lays it out ("Shared memory capability"). The
// VirtIO library does not read it.
#define VIRTIO_PCI_CAP_SHARED_MEMORY 8
// The region of virtio-gpu that the host maps blob resources into.
#define VIRTIO_GPU_SHM_HOST_VISIBLE  1
#pragma pack(1)
struct VIRTIO_SHARED_MEMORY_CAP
{
    UCHAR Vendor; // PCI_CAPABILITY_ID_VENDOR_SPECIFIC
    UCHAR Next;
    UCHAR Length;
    UCHAR Type;
    UCHAR Bar;
    UCHAR Id;
    UCHAR Padding[2];
    ULONG Offset;
    ULONG Size;
    ULONG OffsetHigh;
    ULONG SizeHigh;
};
#pragma pack()
C_ASSERT(sizeof(VIRTIO_SHARED_MEMORY_CAP) == 24);

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuHost3D::Init(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();
    m_pAdapter = pAdapter;
    RtlZeroMemory(m_Infos, sizeof(m_Infos));
    m_Capsets = 0;
    m_SharedAddress.QuadPart = 0;
    m_SharedSize = 0;
    m_KeepsStateInD3 = FALSE;
    m_Kept = FALSE;
    m_Epoch = 1;
    m_ContextIds.Init(1);
    m_HasCardSize = FALSE;
    ExInitializeFastMutex(&m_ContextsLock);
    InitializeListHead(&m_Contexts);
    ExInitializeFastMutex(&m_ArrivingLock);
    m_pArriving = NULL;
    m_PagingSpace.Init();
}

NTSTATUS VioGpuHost3D::Start(void)
{
    PAGED_CODE();
    ReadCapabilities();
    return STATUS_SUCCESS;
}

void VioGpuHost3D::Stop(void)
{
    PAGED_CODE();
    m_PagingSpace.Clear();
}

void VioGpuHost3D::ReadCapabilities(void)
{
    PAGED_CODE();

    UCHAR Config[256] = {};
    ULONG BytesRead = 0;
    PDXGKRNL_INTERFACE pDxgkInterface = m_pAdapter->GetDxgkInterface();
    NTSTATUS Status = pDxgkInterface->DxgkCbReadDeviceSpace(pDxgkInterface->DeviceHandle,
                                                            DXGK_WHICHSPACE_CONFIG,
                                                            Config,
                                                            0,
                                                            sizeof(Config),
                                                            &BytesRead);
    CONST PCI_COMMON_HEADER *pHeader = (CONST PCI_COMMON_HEADER *)Config;
    if (!NT_SUCCESS(Status) || BytesRead != sizeof(Config) || !(pHeader->Status & PCI_STATUS_CAPABILITIES_LIST))
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s no capabilities, status 0x%X, %lu bytes\n", __FUNCTION__, Status, BytesRead));
        return;
    }

    // Each capability is at least a multiple of four bytes, which bounds their number.
    BOOLEAN HasShared = FALSE;
    UCHAR Offset = pHeader->u.type0.CapabilitiesPtr & ~3;
    for (UINT i = 0; i < sizeof(Config) / 4 && Offset >= sizeof(PCI_COMMON_HEADER); i++)
    {
        CONST VIRTIO_SHARED_MEMORY_CAP *pCap = (CONST VIRTIO_SHARED_MEMORY_CAP *)&Config[Offset];
        if (!HasShared && Offset + sizeof(*pCap) <= sizeof(Config) &&
            pCap->Vendor == PCI_CAPABILITY_ID_VENDOR_SPECIFIC && pCap->Length >= sizeof(*pCap) &&
            pCap->Type == VIRTIO_PCI_CAP_SHARED_MEMORY && pCap->Id == VIRTIO_GPU_SHM_HOST_VISIBLE &&
            pCap->Bar < PCI_TYPE0_ADDRESSES)
        {
            HasShared = TRUE;
            UseSharedMemory(pCap);
        }
        else if (pCap->Vendor == PCI_CAPABILITY_ID_POWER_MANAGEMENT &&
                 Offset + sizeof(PCI_PM_CAPABILITY) <= sizeof(Config))
        {
            m_KeepsStateInD3 = ((CONST PCI_PM_CAPABILITY *)pCap)->PMCSR.ControlStatus.NoSoftReset != 0;
        }
        Offset = Config[Offset + 1] & ~3;
    }
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s shared memory %d, state kept in D3 %d\n", __FUNCTION__, HasShared, m_KeepsStateInD3));
}

void VioGpuHost3D::UseSharedMemory(_In_ CONST VIRTIO_SHARED_MEMORY_CAP *pCap)
{
    PAGED_CODE();

    CPciBar *pBar = m_pAdapter->GetPciResources()->GetPciBar(pCap->Bar);
    ULONGLONG Start = pCap->Offset | ((ULONGLONG)pCap->OffsetHigh << 32);
    ULONGLONG Size = pCap->Size | ((ULONGLONG)pCap->SizeHigh << 32);
    BOOLEAN Usable = Size != 0 && Start <= pBar->GetSize() && Size <= pBar->GetSize() - Start &&
                     BYTE_OFFSET(Start) == 0 && BYTE_OFFSET(Size) == 0;
    DbgPrint(Usable ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s %I64u bytes at 0x%I64X of BAR %u, which is at 0x%I64X with %I64u: %s\n",
              __FUNCTION__,
              Size,
              Start,
              pCap->Bar,
              pBar->GetPA().QuadPart,
              pBar->GetSize(),
              Usable ? "taken" : "not taken"));
    if (Usable)
    {
        m_SharedAddress.QuadPart = pBar->GetPA().QuadPart + (LONGLONG)Start;
        m_SharedSize = Size;
    }
}

BOOLEAN VioGpuHost3D::Has3D(void) const
{
    PAGED_CODE();
    return m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL) && m_pAdapter->HasFeature(VIRTIO_GPU_F_RESOURCE_BLOB) &&
           m_pAdapter->HasFeature(VIRTIO_GPU_F_CONTEXT_INIT);
}

#define VIOGPU_VIDEO_MEMORY_MIN 0x10000000ULL

// Windows shows their sum as the memory of the card. Without a size, each of the two kinds is as large as the shared
// memory. The one that the processor sees is a quarter of a given size: most of what the programs have is not there.
void VioGpuHost3D::GetSegmentSizes(_Out_ VIOGPU_SEGMENT_SIZES *pSizes) const
{
    PAGED_CODE();

    RtlZeroMemory(pSizes, sizeof(*pSizes));
    if (m_SharedSize == 0)
    {
        return;
    }
    ULONGLONG Total = m_pAdapter->GetVioGpu()->GetVideoMemorySize();
    ULONGLONG Visible = m_SharedSize;
    pSizes->Card = m_SharedSize;
    if (Total != 0)
    {
        Total = max(Total, VIOGPU_VIDEO_MEMORY_MIN);
        Visible = min(m_SharedSize, Total / 4);
        pSizes->Card = Total - Visible;
    }
    // Two screens took less than 100 MB of 4 GB. What the programs look at has to fit in the rest, and the images for
    // the screen go there too when this is full.
    pSizes->Screen = (Visible / 16) & ~(ULONGLONG)(PAGE_SIZE - 1);
    pSizes->Shared = Visible - pSizes->Screen;
}

LONGLONG VioGpuHost3D::GetPlace(UINT Segment, ULONGLONG Offset) const
{
    PAGED_CODE();

    VIOGPU_SEGMENT_SIZES Sizes;
    GetSegmentSizes(&Sizes);
    if (Segment == VIOGPU_SEGMENT_SHARED && Offset < Sizes.Shared)
    {
        return (LONGLONG)Offset;
    }
    if (Segment == VIOGPU_SEGMENT_SCREEN && Offset < Sizes.Screen)
    {
        return (LONGLONG)(Sizes.Shared + Offset);
    }
    return -1;
}

void VioGpuHost3D::Open(void)
{
    PAGED_CODE();

    if (m_Kept)
    {
        m_Kept = FALSE;
        return;
    }

    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s virgl %d, blob %d, context init %d, %u protocols\n",
              __FUNCTION__,
              m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL),
              m_pAdapter->HasFeature(VIRTIO_GPU_F_RESOURCE_BLOB),
              m_pAdapter->HasFeature(VIRTIO_GPU_F_CONTEXT_INIT),
              m_pAdapter->GetNumCapsets()));
    if (!m_pAdapter->HasFeature(VIRTIO_GPU_F_VIRGL))
    {
        // The host lists none.
        return;
    }

    LONG64 Capsets = 0;
    UINT Count = min(m_pAdapter->GetNumCapsets(), (UINT)VIRTIO_GPU_MAX_CAPSET_ID);
    for (UINT i = 0; i < Count; i++)
    {
        GPU_RESP_CAPSET_INFO Info = {};
        NTSTATUS Status = m_pAdapter->GetCommands()->GetCapsetInfo(i, &Info);
        if (!NT_SUCCESS(Status))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s protocol %u not read, status 0x%X\n", __FUNCTION__, i, Status));
            if (VioGpuCommands::NoAnswer(Status))
            {
                // Each one not answered holds up the start.
                break;
            }
            continue;
        }
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s protocol %u: id %u, version %u, %u bytes\n",
                  __FUNCTION__,
                  i,
                  Info.capset_id,
                  Info.capset_max_version,
                  Info.capset_max_size));
        if (Info.capset_id == 0 || Info.capset_id > VIRTIO_GPU_MAX_CAPSET_ID)
        {
            continue;
        }
        m_Infos[Info.capset_id].MaxVersion = Info.capset_max_version;
        m_Infos[Info.capset_id].MaxSize = Info.capset_max_size;
        Capsets |= 1LL << Info.capset_id;
    }
    InterlockedExchange64(&m_Capsets, Capsets);
}

void VioGpuHost3D::Close(void)
{
    PAGED_CODE();
    if (!m_Kept)
    {
        Forget();
    }
}

void VioGpuHost3D::Forget(void)
{
    PAGED_CODE();
    m_Kept = FALSE;
    InterlockedExchange64(&m_Capsets, 0);
    InterlockedIncrement(&m_Epoch);
}

// The largest answer about a protocol that is read: the known ones take less than 2 KB.
#define VIOGPU_CAPSET_MAX_SIZE 0x10000

// Nothing in an escape can be trusted, and what to check is not documented: the sizes, the numbers, and the address to
// write to, which ProbeForWrite keeps in the program.
NTSTATUS VioGpuHost3D::Escape(_In_ CONST DXGKARG_ESCAPE *pEscape)
{
    PAGED_CODE();

    CONST UINT HeaderSize = FIELD_OFFSET(VIOGPU_ESCAPE, Id);
    if (pEscape->pPrivateDriverData == NULL || pEscape->PrivateDriverDataSize < HeaderSize)
    {
        return STATUS_NOT_SUPPORTED;
    }
    VIOGPU_ESCAPE *pHeader = (VIOGPU_ESCAPE *)pEscape->pPrivateDriverData;
    VOID *pData = &pHeader->Id;
    UINT Size = min((UINT)pHeader->DataLength, pEscape->PrivateDriverDataSize - HeaderSize);
    NTSTATUS Status;
    switch (pHeader->Type)
    {
        case VIOGPU_GET_CAPS:
            {
                if (pHeader->DataLength < sizeof(VIOGPU_CAPSET_REQ))
                {
                    // VIOGPU_SET_CUSTOM_RESOLUTION.
                    return STATUS_NOT_SUPPORTED;
                }
                Status = Size >= sizeof(VIOGPU_CAPSET_REQ) ? GetCapset((CONST VIOGPU_CAPSET_REQ *)pData)
                                                           : STATUS_INVALID_PARAMETER;
                break;
            }
        case VIOGPU_CTX_INIT:
            {
                if (Size < sizeof(VIOGPU_CTX_INIT_REQ) || pEscape->hDevice == NULL)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = CreateContext(reinterpret_cast<VIOGPU3D_DEVICE *>(pEscape->hDevice),
                                       (VIOGPU_CTX_INIT_REQ *)pData);
                break;
            }
        case VIOGPU_SET_STOP_COMMANDS:
            {
                if (Size < FIELD_OFFSET(VIOGPU_STOP_COMMANDS_REQ, Commands) || pEscape->hDevice == NULL)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = SetStopCommands(reinterpret_cast<VIOGPU3D_DEVICE *>(pEscape->hDevice),
                                         (CONST VIOGPU_STOP_COMMANDS_REQ *)pData,
                                         Size - FIELD_OFFSET(VIOGPU_STOP_COMMANDS_REQ, Commands));
                break;
            }
        case VIOGPU_SET_CARD_SIZE:
            {
                Status = Size >= sizeof(VIOGPU_CARD_SIZE_REQ) ? SetCardSize((CONST VIOGPU_CARD_SIZE_REQ *)pData)
                                                              : STATUS_INVALID_PARAMETER;
                break;
            }
        case VIOGPU_RES_QUERY:
            {
                if (Size < sizeof(VIOGPU_RES_INFO_REQ) || pEscape->hDevice == NULL)
                {
                    Status = STATUS_INVALID_PARAMETER;
                    break;
                }
                Status = QueryMemory(reinterpret_cast<CONST VIOGPU3D_DEVICE *>(pEscape->hDevice),
                                     (VIOGPU_RES_INFO_REQ *)pData);
                break;
            }
        default:
            return STATUS_NOT_SUPPORTED;
    }
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s type 0x%X, %u bytes, status 0x%X\n", __FUNCTION__, pHeader->Type, Size, Status));
    return Status;
}

NTSTATUS VioGpuHost3D::GetCapset(_In_ CONST VIOGPU_CAPSET_REQ *pRequest)
{
    PAGED_CODE();

    if (!HasCapset(pRequest->CapsetId) || pRequest->Version > m_Infos[pRequest->CapsetId].MaxVersion ||
        pRequest->Size == 0 || pRequest->Capset == 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    ULONG DataSize = m_Infos[pRequest->CapsetId].MaxSize;
    if (DataSize == 0 || DataSize > VIOGPU_CAPSET_MAX_SIZE)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s protocol %u has %lu bytes\n", __FUNCTION__, pRequest->CapsetId, DataSize));
        return STATUS_INVALID_PARAMETER;
    }

    ULONG AnswerSize = FIELD_OFFSET(GPU_RESP_CAPSET, capset_data) + DataSize;
    PGPU_RESP_CAPSET pAnswer = (PGPU_RESP_CAPSET) new (PagedPool) UCHAR[AnswerSize];
    if (pAnswer == NULL)
    {
        return STATUS_NO_MEMORY;
    }
    RtlZeroMemory(pAnswer, AnswerSize);
    NTSTATUS Status = m_pAdapter->GetCommands()->GetCapset(pRequest->CapsetId, pRequest->Version, pAnswer, AnswerSize);
    if (NT_SUCCESS(Status))
    {
        // The escape runs in the program that sent it.
        ULONG Copied = min(DataSize, pRequest->Size);
        VOID *pTarget = (VOID *)(ULONG_PTR)pRequest->Capset;
        __try
        {
            ProbeForWrite(pTarget, Copied, sizeof(UCHAR));
            RtlCopyMemory(pTarget, pAnswer->capset_data, Copied);
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
            Status = STATUS_INVALID_PARAMETER;
        }
    }
    delete[] reinterpret_cast<UCHAR *>(pAnswer);
    return Status;
}

NTSTATUS VioGpuHost3D::CreateContext(_Inout_ VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_CTX_INIT_REQ *pRequest)
{
    PAGED_CODE();

    if (!Has3D() || !HasCapset(pRequest->CapsetID))
    {
        return STATUS_INVALID_PARAMETER;
    }
    ULONG Length = 0;
    while (Length < sizeof(pRequest->DebugName) && pRequest->DebugName[Length] != 0)
    {
        Length++;
    }

    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&pDevice->Lock);
    // One per device, even when a sleep took it: what the program made in it is gone too, so it has to start over with
    // another device.
    if (pDevice->ContextId == 0)
    {
        UINT Id = m_ContextIds.GetId();
        LONG Epoch = m_Epoch;
        Status = m_pAdapter->GetCommands()->CtxCreate(Id, pRequest->CapsetID, pRequest->DebugName, Length);
        if (NT_SUCCESS(Status))
        {
            pDevice->ContextId = Id;
            pDevice->Epoch = Epoch;
            pRequest->CtxId = Id;
            ExAcquireFastMutex(&m_ContextsLock);
            InsertTailList(&m_Contexts, &pDevice->Entry);
            ExReleaseFastMutex(&m_ContextsLock);
        }
        else if (Status == STATUS_IO_TIMEOUT)
        {
            // It may be made yet: the commands are run in order.
            m_pAdapter->GetCommands()->CtxDestroy(Id);
        }
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s context %u, protocol %u, %u rings, status 0x%X\n",
                  __FUNCTION__,
                  Id,
                  pRequest->CapsetID,
                  pRequest->NumRings,
                  Status));
    }
    ExReleaseFastMutex(&pDevice->Lock);
    return Status;
}

void VioGpuHost3D::DestroyContext(_Inout_ VIOGPU3D_DEVICE *pDevice)
{
    PAGED_CODE();

    ExAcquireFastMutex(&pDevice->Lock);
    if (pDevice->ContextId != 0)
    {
        BOOLEAN Gone = pDevice->Epoch != m_Epoch;
        // First: the host waits for what a context runs before it ends it.
        ExAcquireFastMutex(&m_ContextsLock);
        Stop(pDevice);
        RemoveEntryList(&pDevice->Entry);
        ExReleaseFastMutex(&m_ContextsLock);
        NTSTATUS Status = Gone ? STATUS_SUCCESS : m_pAdapter->GetCommands()->CtxDestroy(pDevice->ContextId);
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s context %u, gone already %d, status 0x%X\n", __FUNCTION__, pDevice->ContextId, Gone, Status));
        pDevice->ContextId = 0;
    }
    ExReleaseFastMutex(&pDevice->Lock);
}

// Any program may send it. The first one is the desktop, before any user has a session: the others change nothing. The
// size is only what Windows shows and how it shares the memory out, never an address.
#define VIOGPU_CARD_SIZE_MAX 0x10000000000ULL
NTSTATUS VioGpuHost3D::SetCardSize(_In_ CONST VIOGPU_CARD_SIZE_REQ *pRequest)
{
    PAGED_CODE();

    ULONGLONG Size = pRequest->Size;
    if (Size < VIOGPU_VIDEO_MEMORY_MIN || Size > VIOGPU_CARD_SIZE_MAX)
    {
        return STATUS_INVALID_PARAMETER;
    }
    if (InterlockedExchange(&m_HasCardSize, TRUE) == FALSE)
    {
        m_pAdapter->GetVioGpu()->KeepCardSize(Size);
    }
    return STATUS_SUCCESS;
}

// Size bytes at most follow the header.
NTSTATUS VioGpuHost3D::SetStopCommands(_Inout_ VIOGPU3D_DEVICE *pDevice,
                                       _In_ CONST VIOGPU_STOP_COMMANDS_REQ *pRequest,
                                       UINT Size)
{
    PAGED_CODE();

    UINT Count = pRequest->Size;
    if (Count > Size || Count > VIOGPU_STOP_COMMANDS_MAX || Count % sizeof(ULONG) != 0)
    {
        return STATUS_INVALID_PARAMETER;
    }
    UCHAR *pCommands = NULL;
    if (Count != 0)
    {
        pCommands = new (PagedPool) UCHAR[Count];
        if (pCommands == NULL)
        {
            return STATUS_NO_MEMORY;
        }
        RtlCopyMemory(pCommands, pRequest->Commands, Count);
    }
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    ExAcquireFastMutex(&pDevice->Lock);
    if (pDevice->ContextId != 0)
    {
        ExAcquireFastMutex(&m_ContextsLock);
        UCHAR *pBefore = pDevice->pStopCommands;
        pDevice->pStopCommands = pCommands;
        pDevice->StopSize = Count;
        ExReleaseFastMutex(&m_ContextsLock);
        pCommands = pBefore;
        Status = STATUS_SUCCESS;
    }
    ExReleaseFastMutex(&pDevice->Lock);
    delete[] pCommands;
    return Status;
}

// How long these commands may wait for room on their way to the host: Windows gives a reset of the adapter five
// seconds, for all the contexts, then stops the computer (TdrDdiDelay).
#define VIOGPU_STOP_ROOM_MS 20

// For the owner of m_ContextsLock.
void VioGpuHost3D::Stop(_Inout_ VIOGPU3D_DEVICE *pDevice)
{
    PAGED_CODE();

    if (pDevice->pStopCommands == NULL)
    {
        return;
    }
    if (pDevice->Epoch == m_Epoch)
    {
        ULONGLONG Deadline = KeQueryInterruptTime() + VIOGPU_STOP_ROOM_MS * 10000ULL;
        NTSTATUS Status = m_pAdapter->GetCommands()->Until(Deadline).Submit3DAsync(pDevice->ContextId,
                                                                                 pDevice->pStopCommands,
                                                                                 pDevice->StopSize);
        DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
                 ("3D: %s context %u, %u bytes, status 0x%X\n",
                  __FUNCTION__,
                  pDevice->ContextId,
                  pDevice->StopSize,
                  Status));
    }
    delete[] pDevice->pStopCommands;
    pDevice->pStopCommands = NULL;
    pDevice->StopSize = 0;
}

void VioGpuHost3D::StopContext(UINT ContextId, LONG Epoch)
{
    PAGED_CODE();

    ExAcquireFastMutex(&m_ContextsLock);
    for (LIST_ENTRY *pEntry = m_Contexts.Flink; pEntry != &m_Contexts; pEntry = pEntry->Flink)
    {
        VIOGPU3D_DEVICE *pDevice = CONTAINING_RECORD(pEntry, VIOGPU3D_DEVICE, Entry);
        if (pDevice->ContextId == ContextId && pDevice->Epoch == Epoch)
        {
            Stop(pDevice);
            break;
        }
    }
    ExReleaseFastMutex(&m_ContextsLock);
}

void VioGpuHost3D::StopContexts(void)
{
    PAGED_CODE();

    ExAcquireFastMutex(&m_ContextsLock);
    for (LIST_ENTRY *pEntry = m_Contexts.Flink; pEntry != &m_Contexts; pEntry = pEntry->Flink)
    {
        Stop(CONTAINING_RECORD(pEntry, VIOGPU3D_DEVICE, Entry));
    }
    ExReleaseFastMutex(&m_ContextsLock);
}

// A context of another epoch is gone, and its number may be that of a new one.
NTSTATUS VioGpuHost3D::Submit(UINT ContextId,
                              LONG Epoch,
                              INT Ring,
                              _In_reads_bytes_(Size) CONST VOID *pCommands,
                              UINT Size,
                              PVIOGPU_COMPLETE Done,
                              _In_ VOID *pDoneContext)
{
    PAGED_CODE();
    if (Epoch != m_Epoch)
    {
        return STATUS_DEVICE_NOT_READY;
    }
    return m_pAdapter->GetCommands()->Submit3DFenced(ContextId, Ring, pCommands, Size, Done, pDoneContext);
}

NTSTATUS VioGpuHost3D::CreateMemory(_Inout_ VIOGPU3D_DEVICE *pDevice,
                                    _Inout_ VIOGPU_MEMORY *pMemory,
                                    _In_reads_bytes_(CommandSize) CONST UCHAR *pCommands,
                                    UINT CommandSize)
{
    PAGED_CODE();

    VioGpuCommands *pHost = m_pAdapter->GetCommands();
    NTSTATUS Status = STATUS_INVALID_PARAMETER;
    UINT Id = 0;
    ExAcquireFastMutex(&pDevice->Lock);
    UINT ContextId = pDevice->ContextId;
    if (ContextId != 0 && pDevice->Epoch == m_Epoch)
    {
        Id = m_pAdapter->GetResources()->NewId();
        Status = CommandSize != 0 ? pHost->Submit3D(ContextId, pCommands, CommandSize) : STATUS_SUCCESS;
        if (NT_SUCCESS(Status))
        {
            Status = pHost->ResourceCreateHostBlob(ContextId, Id, pMemory->Flags, pMemory->BlobId, pMemory->Size);
            if (NT_SUCCESS(Status))
            {
                pMemory->ResourceId = Id;
                pMemory->Epoch = pDevice->Epoch;
            }
            else if (Status == STATUS_IO_TIMEOUT)
            {
                // It may be made yet: the commands are run in order.
                pHost->ResourceUnref(Id);
            }
        }
    }
    ExReleaseFastMutex(&pDevice->Lock);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s resource %u in context %u, %I64u bytes, command %u bytes, status 0x%X\n",
              __FUNCTION__,
              Id,
              ContextId,
              pMemory->Size,
              CommandSize,
              Status));
    return Status;
}

// After a sleep the host has forgotten it already.
void VioGpuHost3D::DestroyMemory(_Inout_ VIOGPU_MEMORY *pMemory)
{
    PAGED_CODE();

    ExAcquireFastMutex(&m_ArrivingLock);
    if (m_pArriving == pMemory)
    {
        m_pArriving = NULL;
    }
    ExReleaseFastMutex(&m_ArrivingLock);
    ExAcquireFastMutex(&pMemory->Lock);
    if (pMemory->ResourceId != 0)
    {
        if (pMemory->PlacedAt >= 0)
        {
            MoveToLocked(pMemory, -1);
        }
        BOOLEAN Gone = pMemory->Epoch != m_Epoch;
        NTSTATUS Status = Gone ? STATUS_SUCCESS : m_pAdapter->GetCommands()->ResourceUnref(pMemory->ResourceId);
        DbgPrint(TRACE_LEVEL_WARNING,
                 ("3D: %s resource %u, gone already %d, status 0x%X\n",
                  __FUNCTION__,
                  pMemory->ResourceId,
                  Gone,
                  Status));
        pMemory->ResourceId = 0;
    }
    ExReleaseFastMutex(&pMemory->Lock);
}

UINT VioGpuHost3D::GetUsers(_Inout_ VIOGPU_MEMORY *pMemory, _Out_writes_(VIOGPU_RECORD_USERS) UINT *pUsers)
{
    PAGED_CODE();

    UINT Count = 0;
    RtlZeroMemory(pUsers, VIOGPU_RECORD_USERS * sizeof(*pUsers));
    ExAcquireFastMutex(&pMemory->Lock);
    for (LIST_ENTRY *pEntry = pMemory->Opens.Flink; pEntry != &pMemory->Opens; pEntry = pEntry->Flink)
    {
        // It stays as it is from its creation to the end of the device.
        UINT ContextId = CONTAINING_RECORD(pEntry, VIOGPU_OPEN_ALLOCATION, Entry)->pDevice->ContextId;
        BOOLEAN IsNew = ContextId != 0;
        for (UINT i = 0; i < Count && IsNew; i++)
        {
            IsNew = pUsers[i] != ContextId;
        }
        if (IsNew && Count == VIOGPU_RECORD_USERS)
        {
            Count = VIOGPU_ALL_USERS;
            break;
        }
        if (IsNew)
        {
            pUsers[Count++] = ContextId;
        }
    }
    ExReleaseFastMutex(&pMemory->Lock);
    return Count;
}

BOOLEAN VioGpuHost3D::AttachMemory(_Inout_ VIOGPU3D_DEVICE *pDevice, _In_ CONST VIOGPU_MEMORY *pMemory, BOOLEAN Attach)
{
    PAGED_CODE();

    BOOLEAN Told = FALSE;
    ExAcquireFastMutex(&pDevice->Lock);
    if (pDevice->ContextId != 0 && pDevice->Epoch == m_Epoch && pMemory->ResourceId != 0 && pMemory->Epoch == m_Epoch)
    {
        Told = NT_SUCCESS(
            m_pAdapter->GetCommands()->CtxAttachResource(pDevice->ContextId, pMemory->ResourceId, Attach));
    }
    ExReleaseFastMutex(&pDevice->Lock);
    return Told;
}

// What an allocation is for the device it is open on, NULL for a handle of another device of the program. It lasts
// until ReleaseOpen, which is needed in both cases.
VIOGPU_OPEN_ALLOCATION *VioGpuHost3D::AcquireOpen(_In_ CONST VIOGPU3D_DEVICE *pDevice,
                                                  D3DKMT_HANDLE Handle,
                                                  _Out_ DXGKARGCB_RELEASEHANDLEDATA *pRelease)
{
    PAGED_CODE();

    DXGKARGCB_GETHANDLEDATA HandleData = {};
    HandleData.hObject = Handle;
    HandleData.Type = DXGK_HANDLE_ALLOCATION;
    HandleData.Flags.DeviceSpecific = 1;
    RtlZeroMemory(pRelease, sizeof(*pRelease));
    pRelease->Type = DXGK_HANDLE_ALLOCATION;
    VIOGPU_OPEN_ALLOCATION *pOpen = reinterpret_cast<VIOGPU_OPEN_ALLOCATION *>(
        m_pAdapter->GetDxgkInterface()->DxgkCbAcquireHandleData(&HandleData, &pRelease->ReleaseHandle));
    return pOpen != NULL && pOpen->pDevice == pDevice && !pOpen->pAllocation->IsSurface() ? pOpen : NULL;
}

void VioGpuHost3D::ReleaseOpen(_In_ CONST DXGKARGCB_RELEASEHANDLEDATA *pRelease)
{
    PAGED_CODE();
    if (pRelease->ReleaseHandle != NULL)
    {
        m_pAdapter->GetDxgkInterface()->DxgkCbReleaseHandleData(*pRelease);
    }
}

NTSTATUS VioGpuHost3D::QueryMemory(_In_ CONST VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_RES_INFO_REQ *pRequest)
{
    PAGED_CODE();

    DXGKARGCB_RELEASEHANDLEDATA Release;
    VIOGPU_OPEN_ALLOCATION *pOpen = AcquireOpen(pDevice, pRequest->ResHandle, &Release);
    if (pOpen != NULL)
    {
        CONST VIOGPU_MEMORY *pMemory = pOpen->pAllocation->GetMemory();
        pRequest->Id = pMemory->ResourceId;
        pRequest->IsBlob = TRUE;
        pRequest->IsCreated = pMemory->ResourceId != 0 && pMemory->Epoch == m_Epoch;
        pRequest->InfoValid = FALSE;
        pRequest->BlobMem = VIOGPU_BLOB_MEM_HOST3D;
        pRequest->BlobId = pMemory->BlobId;
        pRequest->Size = pMemory->Size;
        pRequest->UserVa = 0;
    }
    ReleaseOpen(&Release);
    return pOpen != NULL ? STATUS_SUCCESS : STATUS_INVALID_PARAMETER;
}

// Something is to be done with pMemory, NULL for any: whether it is the one that was arriving. Windows tells the place
// of a memory right after its copies, so another one that was arriving never will, and its place may go to this one: it
// is taken away from there.
BOOLEAN VioGpuHost3D::EndArrival(_In_opt_ CONST VIOGPU_MEMORY *pMemory)
{
    PAGED_CODE();

    ExAcquireFastMutex(&m_ArrivingLock);
    VIOGPU_MEMORY *pArriving = m_pArriving;
    m_pArriving = NULL;
    BOOLEAN IsSame = pArriving != NULL && pArriving == pMemory;
    if (pArriving != NULL && !IsSame)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s resource %u was not told there\n", __FUNCTION__, pArriving->ResourceId));
        ExAcquireFastMutex(&pArriving->Lock);
        MoveToLocked(pArriving, -1);
        ExReleaseFastMutex(&pArriving->Lock);
    }
    ExReleaseFastMutex(&m_ArrivingLock);
    return IsSame;
}

void VioGpuHost3D::MoveTo(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Place)
{
    PAGED_CODE();
    EndArrival(pMemory);
    ExAcquireFastMutex(&pMemory->Lock);
    MoveToLocked(pMemory, Place);
    ExReleaseFastMutex(&pMemory->Lock);
}

// The memory is nowhere when this fails, and what the programs see at its place is not memory.
NTSTATUS VioGpuHost3D::MoveToLocked(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Place)
{
    PAGED_CODE();

    LONGLONG From = pMemory->PlacedAt;
    LONGLONG To = Place < 0 ? -1 : Place;
    BOOLEAN IsHere = pMemory->ResourceId != 0 && pMemory->Epoch == m_Epoch;
    NTSTATUS Out = STATUS_SUCCESS;
    NTSTATUS In = STATUS_SUCCESS;
    ULONG Info = 0;
    if (From >= 0 && From != To && IsHere)
    {
        Out = m_pAdapter->GetCommands()->ResourceUnmapBlob(pMemory->ResourceId);
    }
    if (To >= 0 && From != To)
    {
        In = IsHere ? m_pAdapter->GetCommands()->ResourceMapBlob(pMemory->ResourceId, (ULONGLONG)To, &Info)
                    : STATUS_INVALID_PARAMETER;
    }
    if (To >= 0 && From != To)
    {
        pMemory->Cache = CacheOf(Info);
    }
    pMemory->PlacedAt = NT_SUCCESS(In) ? To : -1;
    DbgPrint(NT_SUCCESS(Out) && NT_SUCCESS(In) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s resource %u, %I64u bytes, from 0x%I64X to 0x%I64X, cache %lu, status 0x%X, 0x%X\n",
              __FUNCTION__,
              pMemory->ResourceId,
              pMemory->Size,
              From,
              To,
              Info & VIRTIO_GPU_MAP_CACHE_MASK,
              Out,
              In));
    return In;
}

// As the host caches it: two kinds of caching for the same memory read stale data.
MEMORY_CACHING_TYPE VioGpuHost3D::CacheOf(ULONG Info)
{
    PAGED_CODE();
    switch (Info & VIRTIO_GPU_MAP_CACHE_MASK)
    {
        case VIRTIO_GPU_MAP_CACHE_WC:
            return MmWriteCombined;
        case VIRTIO_GPU_MAP_CACHE_UNCACHED:
            return MmNonCached;
        default:
            return MmCached;
    }
}

static ULONG ProtectOf(MEMORY_CACHING_TYPE Cache, ULONG Access)
{
    PAGED_CODE();
    return Access | (Cache == MmWriteCombined ? PAGE_WRITECOMBINE : Cache == MmNonCached ? PAGE_NOCACHE : 0);
}

// Reads memory that the processor does not cache. Of the ways measured on the memory of a graphics card, the fastest:
// twice as fast as streaming loads (MOVNTDQA), which slow down further with several threads.
static void CopyFromDevice(_Out_writes_bytes_(Size) VOID *pTo, _In_reads_bytes_(Size) CONST VOID *pFrom, SIZE_T Size)
{
    PAGED_CODE();
#if defined(_M_AMD64)
    __movsb((PUCHAR)pTo, (CONST UCHAR *)pFrom, Size);
#else
    RtlCopyMemory(pTo, pFrom, Size);
#endif
}

// Copies between the memory of the host, mapped at pHost, and pages of the guest. Windows holds the pages until the
// paging buffer that names them ends.
static NTSTATUS CopyPages(_Inout_updates_bytes_(Count *PAGE_SIZE) UCHAR *pHost,
                          _In_reads_(Count) CONST PFN_NUMBER *pPages,
                          UINT Count,
                          BOOLEAN ToGuest)
{
    PAGED_CODE();
    for (UINT First = 0, Next; First < Count; First = Next)
    {
        // Those that follow each other, together.
        for (Next = First + 1; Next < Count && pPages[Next] == pPages[Next - 1] + 1;)
        {
            Next++;
        }
        PHYSICAL_ADDRESS Address;
        Address.QuadPart = (LONGLONG)pPages[First] << PAGE_SHIFT;
        SIZE_T Size = (SIZE_T)(Next - First) * PAGE_SIZE;
        PVOID pGuest = MmMapIoSpaceEx(Address, Size, PAGE_READWRITE);
        if (pGuest == NULL)
        {
            return STATUS_INSUFFICIENT_RESOURCES;
        }
        if (ToGuest)
        {
            CopyFromDevice(pGuest, pHost + (SIZE_T)First * PAGE_SIZE, Size);
        }
        else
        {
            RtlCopyMemory(pHost + (SIZE_T)First * PAGE_SIZE, pGuest, Size);
        }
        MmUnmapIoSpace(pGuest, Size);
    }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS VioGpuHost3D::OpenRows(VIOGPU_MEMORY *pMemory, UINT First, UINT Count, VIOGPU_ROWS *pRows)
{
    PAGED_CODE();

    RtlZeroMemory(pRows, sizeof(*pRows));
    CONST VIOGPU_PICTURE *pPicture = &pMemory->Picture;
    if (Count == 0 || First >= pPicture->Height || Count > pPicture->Height - First)
    {
        return STATUS_INVALID_PARAMETER;
    }
    // Within the memory (ReadPicture).
    ULONGLONG Begin = pPicture->Offset + (ULONGLONG)First * pPicture->Stride;
    ULONGLONG End = Begin + (ULONGLONG)Count * pPicture->Stride;
    ExAcquireFastMutex(&pMemory->Lock);
    if (pMemory->PlacedAt < 0 || pMemory->ResourceId == 0 || pMemory->Epoch != m_Epoch)
    {
        ExReleaseFastMutex(&pMemory->Lock);
        return STATUS_DEVICE_NOT_READY;
    }
    PHYSICAL_ADDRESS Address = m_SharedAddress;
    Address.QuadPart += pMemory->PlacedAt + (LONGLONG)(Begin - BYTE_OFFSET(Begin));
    pRows->MappedSize = (SIZE_T)ROUND_TO_PAGES(End - Begin + BYTE_OFFSET(Begin));
    pRows->pMapped = MmMapIoSpaceEx(Address, pRows->MappedSize, ProtectOf(pMemory->Cache, PAGE_READONLY));
    if (pRows->pMapped == NULL)
    {
        ExReleaseFastMutex(&pMemory->Lock);
        return STATUS_INSUFFICIENT_RESOURCES;
    }
    pRows->pPixels = (CONST UCHAR *)pRows->pMapped + BYTE_OFFSET(Begin);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
void VioGpuHost3D::CloseRows(VIOGPU_MEMORY *pMemory, CONST VIOGPU_ROWS *pRows)
{
    PAGED_CODE();
    MmUnmapIoSpace(pRows->pMapped, pRows->MappedSize);
    ExReleaseFastMutex(&pMemory->Lock);
}

// Windows tells the eviction before the copy to the guest, and the place after the copy from it: the memory is nowhere
// in both, but the place is its own, and the host shows it there for the time of the copy. After the copy from the
// guest it stays there: Windows gives the place back to the programs before the driver is told, and they would read
// zeros, and lose what they write.
void VioGpuHost3D::Transfer(_Inout_ VIOGPU_MEMORY *pMemory,
                            LONGLONG Place,
                            ULONGLONG Offset,
                            ULONGLONG Size,
                            BOOLEAN ToGuest,
                            _In_reads_(PageCount) CONST PFN_NUMBER *pPages,
                            UINT PageCount)
{
    PAGED_CODE();

    LARGE_INTEGER Frequency;
    LARGE_INTEGER Begin = KeQueryPerformanceCounter(&Frequency);
    BOOLEAN IsArriving = EndArrival(ToGuest ? NULL : pMemory);
    NTSTATUS Status = PageCount != 0 && PageCount == Size >> PAGE_SHIFT ? STATUS_SUCCESS : STATUS_NOT_FOUND;
    ExAcquireFastMutex(&pMemory->Lock);
    if (NT_SUCCESS(Status) &&
        (Offset > pMemory->Size || Size > pMemory->Size - Offset || Size > MAXLONG || Place < 0 ||
         (ULONGLONG)Place > m_SharedSize || pMemory->Size > m_SharedSize - (ULONGLONG)Place))
    {
        Status = STATUS_INVALID_PARAMETER;
    }
    else if (NT_SUCCESS(Status) && (pMemory->ResourceId == 0 || pMemory->Epoch != m_Epoch))
    {
        Status = STATUS_DEVICE_NOT_READY;
    }
    LONGLONG Before = pMemory->PlacedAt;
    if (NT_SUCCESS(Status) && Before != Place)
    {
        Status = MoveToLocked(pMemory, Place);
    }
    if (NT_SUCCESS(Status))
    {
        PHYSICAL_ADDRESS Address = m_SharedAddress;
        Address.QuadPart += Place + (LONGLONG)Offset;
        PVOID pHost = MmMapIoSpaceEx(Address, (SIZE_T)Size, ProtectOf(pMemory->Cache, PAGE_READWRITE));
        if (pHost == NULL)
        {
            Status = STATUS_INSUFFICIENT_RESOURCES;
        }
        else
        {
            Status = CopyPages((UCHAR *)pHost, pPages, PageCount, ToGuest);
            KeMemoryBarrier();
            MmUnmapIoSpace(pHost, (SIZE_T)Size);
        }
        if (!ToGuest && Before < 0 && NT_SUCCESS(Status))
        {
            IsArriving = TRUE;
        }
        else if (Before != Place)
        {
            MoveToLocked(pMemory, Before);
        }
    }
    ExReleaseFastMutex(&pMemory->Lock);
    if (IsArriving)
    {
        ExAcquireFastMutex(&m_ArrivingLock);
        m_pArriving = pMemory;
        ExReleaseFastMutex(&m_ArrivingLock);
    }
    LARGE_INTEGER End = KeQueryPerformanceCounter(NULL);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s resource %u, %I64u bytes at %I64u %s, cache %d, status 0x%X, %I64d us\n",
              __FUNCTION__,
              pMemory->ResourceId,
              Size,
              Offset,
              ToGuest ? "to the guest" : "to the host",
              pMemory->Cache,
              Status,
              (End.QuadPart - Begin.QuadPart) * 1000000 / Frequency.QuadPart));
}

#pragma code_seg(pop)
