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
#include "viogpu_engine.h"
#include "viogpu_allocation.h"
#include "viogpum.h"

#if !DBG
#include "viogpu_engine.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuEngine::Init(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();

    m_pAdapter = pAdapter;
    m_hThread = NULL;
    KeInitializeSpinLock(&m_Lock);
    InitializeListHead(&m_Jobs);
    m_DropStarted = FALSE;
    m_Queued = 0;
    m_Over = 0;
    InitializeListHead(&m_Started);
    m_StartedCount = 0;
    m_StartedMost = 0;
    KeInitializeEvent(&m_Work, SynchronizationEvent, FALSE);
    KeInitializeEvent(&m_Idle, NotificationEvent, TRUE);
    m_Stopping = FALSE;
    m_LastCompletedFence = 0;
    m_IsReset = FALSE;
    InitializeListHead(&m_TakenAway);
    ExInitializeFastMutex(&m_PendingLock);
    InitializeListHead(&m_Pending);
}

NTSTATUS VioGpuEngine::Start(void)
{
    PAGED_CODE();

    OBJECT_ATTRIBUTES Attributes;
    InitializeObjectAttributes(&Attributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    m_Stopping = FALSE;
    NTSTATUS Status = PsCreateSystemThread(&m_hThread, THREAD_ALL_ACCESS, &Attributes, NULL, NULL, ThreadRoutine, this);
    if (!NT_SUCCESS(Status))
    {
        m_hThread = NULL;
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s no thread, status 0x%X\n", __FUNCTION__, Status));
    }
    return Status;
}

void VioGpuEngine::Stop(void)
{
    PAGED_CODE();

    // When Windows gave up on the card after a reset.
    Restart();
    m_Stopping = TRUE;
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    ZwWaitForSingleObject(m_hThread, FALSE, NULL);
    ZwClose(m_hThread);
    m_hThread = NULL;
    DropPending();
    CONST char *pName = m_pAdapter->GetPagingEngine() == this ? "of the memory" : "of the programs";
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s %s, last fence %u, %u jobs at a time at most\n",
              __FUNCTION__,
              pName,
              GetLastCompletedFence(),
              m_StartedMost));
}

void VioGpuEngine::ThreadRoutine(_In_ PVOID Context)
{
    PAGED_CODE();
    // Windows resets the adapter when a submission takes two seconds: programs that keep the processors busy may not
    // hold the thread back for that long.
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    reinterpret_cast<VioGpuEngine *>(Context)->Run();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void VioGpuEngine::Execute(_In_ JOB *pJob)
{
    PAGED_CODE();

    if (pJob->pCommands != NULL && !pJob->Dropped)
    {
        StartOnHost(pJob);
        return;
    }

    for (UINT i = 0; i < pJob->RecordCount; i++)
    {
        VIOGPU_COMMAND *pCommand = (VIOGPU_COMMAND *)pJob->Records[i].pCommands;
        switch (pCommand->Type)
        {
            case VIOGPU_COMMAND_COPY:
                if (!pJob->Dropped)
                {
                    Copy((CONST VIOGPU_COPY_COMMAND *)pCommand);
                }
                break;
            case VIOGPU_COMMAND_MAP:
            case VIOGPU_COMMAND_UNMAP:
            case VIOGPU_COMMAND_RESIDENCY:
            case VIOGPU_COMMAND_TRANSFER:
                RunMemory((VIOGPU_MEMORY_COMMAND *)pCommand, pJob->Dropped);
                break;
            default:
                DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s unknown command %u\n", __FUNCTION__, pCommand->Type));
                break;
        }
    }
    pJob->Ended = TRUE;
}

void VioGpuEngine::RunMemory(_Inout_ VIOGPU_MEMORY_COMMAND *pCommand, BOOLEAN Dropped)
{
    PAGED_CODE();

    VioGpuAllocation *pAllocation = pCommand->pAllocation;
    PHYSICAL_ADDRESS Address;
    Address.QuadPart = pCommand->Address;
    switch (pCommand->Header.Type)
    {
        case VIOGPU_COMMAND_MAP:
            m_pAdapter->GetScreen()->SetPages(pAllocation, Address, pCommand->pOwnMdl);
            break;
        case VIOGPU_COMMAND_UNMAP:
            m_pAdapter->GetScreen()->ClearPages(pAllocation, FALSE);
            break;
        case VIOGPU_COMMAND_RESIDENCY:
            m_pAdapter->GetHost3D()->MoveTo(pAllocation->GetMemory(), pCommand->Place);
            if (pAllocation->IsForScreen() && pCommand->Place >= 0)
            {
                m_pAdapter->GetScreen()->SetPages(pAllocation, Address, NULL);
            }
            else if (pAllocation->IsForScreen())
            {
                m_pAdapter->GetScreen()->ClearPages(pAllocation, FALSE);
            }
            break;
        case VIOGPU_COMMAND_TRANSFER:
            if (Dropped)
            {
                DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s %p: a copy is lost\n", __FUNCTION__, pAllocation));
                break;
            }
            m_pAdapter->GetHost3D()->Transfer(pAllocation->GetMemory(),
                                              pCommand->Place,
                                              (ULONGLONG)pCommand->Address,
                                              pCommand->Size,
                                              pCommand->ToGuest,
                                              pCommand->Pages,
                                              pCommand->PageCount);
            break;
    }
    m_pAdapter->GetPagingEngine()->EndPending(pAllocation);
}

void VioGpuEngine::AddPending(_Inout_ VioGpuAllocation *pAllocation)
{
    PAGED_CODE();

    pAllocation->AddRef();
    ExAcquireFastMutex(&m_PendingLock);
    if (pAllocation->m_Pending++ == 0)
    {
        InsertTailList(&m_Pending, &pAllocation->m_PendingEntry);
    }
    ExReleaseFastMutex(&m_PendingLock);
}

void VioGpuEngine::EndPending(_Inout_ VioGpuAllocation *pAllocation)
{
    PAGED_CODE();

    ExAcquireFastMutex(&m_PendingLock);
    if (--pAllocation->m_Pending == 0)
    {
        RemoveEntryList(&pAllocation->m_PendingEntry);
    }
    ExReleaseFastMutex(&m_PendingLock);
    pAllocation->Release();
}

// No command runs any more.
void VioGpuEngine::DropPending(void)
{
    PAGED_CODE();

    UINT Count = 0;
    while (!IsListEmpty(&m_Pending))
    {
        EndPending(CONTAINING_RECORD(m_Pending.Flink, VioGpuAllocation, m_PendingEntry));
        Count++;
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %u commands never submitted\n", __FUNCTION__, Count));
}

void VioGpuEngine::TakeAway(UINT Type, _In_ VioGpuAllocation *pAllocation)
{
    PAGED_CODE();

    VIOGPU_MEMORY_COMMAND Command = {};
    Command.Header.Type = Type;
    Command.Header.Size = sizeof(Command);
    Command.pAllocation = pAllocation;
    Command.Place = -1;
    AddPending(pAllocation);
    TAKEN_AWAY *pTaken = new (NonPagedPoolNx) TAKEN_AWAY;
    if (pTaken == NULL)
    {
        // Better too early than never: another allocation gets the place.
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s no memory\n", __FUNCTION__));
        RunMemory(&Command, FALSE);
        return;
    }
    pTaken->Command = Command;
    InsertTailList(&m_TakenAway, &pTaken->Entry);
}

void VioGpuEngine::Restart(void)
{
    PAGED_CODE();

    UINT Count = 0;
    while (!IsListEmpty(&m_TakenAway))
    {
        TAKEN_AWAY *pTaken = CONTAINING_RECORD(RemoveHeadList(&m_TakenAway), TAKEN_AWAY, Entry);
        RunMemory(&pTaken->Command, FALSE);
        delete pTaken;
        Count++;
    }
    m_IsReset = FALSE;
    if (Count != 0)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %u allocations taken away\n", __FUNCTION__, Count));
    }
}

// However long the host takes: Windows decides when it is too long, and resets the engine. What the host refuses, or
// does not get, ends as an error of its program (Retire), and the engine goes on.
void VioGpuEngine::StartOnHost(_In_ JOB *pJob)
{
    PAGED_CODE();

    pJob->BeginTime = KeQueryPerformanceCounter(NULL);
    InterlockedIncrement(&pJob->References);
    NTSTATUS Status = m_pAdapter->GetHost3D()->Submit(pJob->ContextId,
                                                      pJob->Epoch,
                                                      pJob->Ring,
                                                      pJob->pCommands,
                                                      pJob->CommandSize,
                                                      HostDone,
                                                      pJob);
    if (!NT_SUCCESS(Status))
    {
        // The host never had it: HostDone does not run.
        HostDone(pJob, Status);
    }
}

// Copies the rectangles, whose first row is FirstRow of the destination, from where that row is at pSource.
static ULONGLONG CopyRects(_In_ CONST VIOGPU_COPY_COMMAND *pCopy,
                           LONG FirstRow,
                           _In_ CONST UCHAR *pSource,
                           SIZE_T SourcePitch,
                           _Inout_ UCHAR *pDestination,
                           SIZE_T DestinationPitch)
{
    PAGED_CODE();

    ULONGLONG Bytes = 0;
    for (UINT i = 0; i < pCopy->RectCount; i++)
    {
        CONST RECT *pRect = &pCopy->Rects[i];
        SIZE_T Width = (SIZE_T)(pRect->right - pRect->left) * SURFACE_BYTES_PER_PIXEL;
        CONST UCHAR *pFrom = pSource + (SIZE_T)(pRect->top - FirstRow) * SourcePitch +
                             (SIZE_T)(pRect->left + pCopy->OffsetX) * SURFACE_BYTES_PER_PIXEL;
        UCHAR *pTo = pDestination + (SIZE_T)pRect->top * DestinationPitch +
                     (SIZE_T)pRect->left * SURFACE_BYTES_PER_PIXEL;
        for (LONG y = pRect->top; y < pRect->bottom; y++)
        {
            RtlCopyMemory(pTo, pFrom, Width);
            pFrom += SourcePitch;
            pTo += DestinationPitch;
            Bytes += Width;
        }
    }
    return Bytes;
}

void VioGpuEngine::Copy(_In_ CONST VIOGPU_COPY_COMMAND *pCopy)
{
    PAGED_CODE();

    if (pCopy->RectCount == 0)
    {
        return;
    }
    RECT All = {MAXLONG, MAXLONG, 0, 0};
    for (UINT i = 0; i < pCopy->RectCount; i++)
    {
        CONST RECT *pRect = &pCopy->Rects[i];
        All.left = min(All.left, pRect->left);
        All.top = min(All.top, pRect->top);
        All.right = max(All.right, pRect->right);
        All.bottom = max(All.bottom, pRect->bottom);
    }

    LARGE_INTEGER Frequency;
    LARGE_INTEGER Begin = KeQueryPerformanceCounter(&Frequency);
    LONG SourceRow = All.top + pCopy->OffsetY;
    SIZE_T Pitch = pCopy->pDestination->GetSurface()->Pitch;
    UCHAR *pDestination = (UCHAR *)pCopy->pDestination->Map();
    ULONGLONG Bytes = 0;
    CONST char *pFromWhat = "a surface";
    if (pDestination != NULL && pCopy->pSource->IsSurface())
    {
        SIZE_T SourcePitch = pCopy->pSource->GetSurface()->Pitch;
        CONST UCHAR *pSource = (CONST UCHAR *)pCopy->pSource->Map();
        if (pSource != NULL)
        {
            pSource += (SIZE_T)SourceRow * SourcePitch;
            Bytes = CopyRects(pCopy, All.top, pSource, SourcePitch, pDestination, Pitch);
        }
    }
    else if (pDestination != NULL)
    {
        // The image of a program, whose memory stays where it is from OpenRows to CloseRows.
        VIOGPU_MEMORY *pMemory = pCopy->pSource->GetMemory();
        pFromWhat = pMemory->Cache == MmCached ? "a program" : "uncached memory";
        VIOGPU_ROWS Rows;
        VioGpuHost3D *pHost = m_pAdapter->GetHost3D();
        if (NT_SUCCESS(pHost->OpenRows(pMemory, (UINT)SourceRow, (UINT)(All.bottom - All.top), &Rows)))
        {
            Bytes = CopyRects(pCopy, All.top, Rows.pPixels, pMemory->Picture.Stride, pDestination, Pitch);
            pHost->CloseRows(pMemory, &Rows);
        }
    }
    if (Bytes == 0)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s not done: from %s, source %p, destination %p at %p\n",
                  __FUNCTION__,
                  pFromWhat,
                  pCopy->pSource,
                  pCopy->pDestination,
                  pDestination));
        return;
    }
    LARGE_INTEGER End = KeQueryPerformanceCounter(NULL);
    m_pAdapter->GetScreen()->Changed(pCopy->pDestination->GetAddress(), &All);
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s from %s, %u rectangles, %I64u bytes, %I64d us\n",
              __FUNCTION__,
              pFromWhat,
              pCopy->RectCount,
              Bytes,
              (End.QuadPart - Begin.QuadPart) * 1000000 / Frequency.QuadPart));
}

#pragma code_seg(pop)

// Not paged from here: it takes the spin lock, or runs above PASSIVE_LEVEL.
#pragma code_seg(push)
#pragma code_seg()

VioGpuEngine::JOB *VioGpuEngine::NewJob(DXGK_INTERRUPT_TYPE Kind, UINT Fence, UINT NodeOrdinal, UINT EngineOrdinal)
{
    JOB *pJob = new (NonPagedPoolNx) JOB;
    if (pJob != NULL)
    {
        RtlZeroMemory(pJob, sizeof(*pJob));
        pJob->pEngine = this;
        pJob->Kind = Kind;
        pJob->Fence = Fence;
        pJob->NodeOrdinal = NodeOrdinal;
        pJob->EngineOrdinal = EngineOrdinal;
        pJob->References = 1;
    }
    return pJob;
}

void VioGpuEngine::Release(_In_ JOB *pJob)
{
    if (InterlockedDecrement(&pJob->References) == 0)
    {
        delete[] pJob->pCommands;
        delete pJob;
    }
}

// The queue of commands runs it at the latest when the device closes, before the engine stops.
void VioGpuEngine::HostDone(_In_opt_ PVOID Context, _In_ NTSTATUS Status)
{
    // What StartOnHost gave.
    _Analysis_assume_(Context != NULL);
    JOB *pJob = reinterpret_cast<JOB *>(Context);
    VioGpuEngine *pThis = pJob->pEngine;
    pJob->HostStatus = Status;
    pJob->EndTime = KeQueryPerformanceCounter(NULL);
    InterlockedExchange(&pJob->Ended, TRUE);
    Release(pJob);
    KeSetEvent(&pThis->m_Work, IO_NO_INCREMENT, FALSE);
}

void VioGpuEngine::Queue(_In_ JOB *pJob)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pJob->Number = InterlockedIncrement64(&m_Queued);
    InsertTailList(&m_Jobs, &pJob->Entry);
    KeClearEvent(&m_Idle);
    KeReleaseSpinLock(&m_Lock, OldIrql);
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
}

// DxgkDdiSubmitCommand may not fail. Without memory for the job its fence never completes: Windows then finds the
// engine hung and resets it (Reset).
void VioGpuEngine::Submit(UINT Fence,
                          UINT NodeOrdinal,
                          UINT EngineOrdinal,
                          _Inout_updates_bytes_opt_(Size) VIOGPU_DMA_RECORD *pRecords,
                          UINT Size)
{
    JOB *pJob = NewJob(DXGK_INTERRUPT_DMA_COMPLETED, Fence, NodeOrdinal, EngineOrdinal);
    if (pJob == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s fence %u lost\n", __FUNCTION__, Fence));
        return;
    }
    if (pRecords != NULL)
    {
        // Each record is used up: Windows uses the buffer again, maybe for something that writes none.
        UINT Count = min(Size / (UINT)sizeof(*pRecords), (UINT)VIOGPU_DMA_RECORDS);
        for (UINT i = 0; i < Count && pRecords[i].Magic == VIOGPU_DMA_RECORD_MAGIC; i++)
        {
            pJob->Records[pJob->RecordCount++] = pRecords[i];
            pJob->Waits = pJob->Waits || !pRecords[i].NeedsNoWait;
            pRecords[i].Magic = 0;
        }
    }
    if (NodeOrdinal == VIOGPU_NODE_PAGING)
    {
        pJob->Barrier = InterlockedCompareExchange64(&m_pAdapter->GetEngine()->m_Queued, 0, 0);
        for (UINT i = 0; i < VIOGPU_HW_ENGINES; i++)
        {
            pJob->HwBarriers[i] = m_pAdapter->GetHwQueues(VIOGPU_HW_QUEUE_NODE + i)->GetQueuedCount();
        }
    }
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s node %u, fence %u, %u commands\n", __FUNCTION__, NodeOrdinal, Fence, pJob->RecordCount));
    Queue(pJob);
}

// A program wrote all of it.
CONST VIOGPU_COMMAND_HDR *VioGpuEngine::GetCommand(_In_reads_bytes_opt_(Size) CONST VOID *pPrivateData, UINT Size)
{
    CONST UINT HeaderSize = FIELD_OFFSET(VIOGPU_DMA_PRIVATE, Body);
    CONST VIOGPU_DMA_PRIVATE *pPacket = (CONST VIOGPU_DMA_PRIVATE *)pPrivateData;
    if (pPacket == NULL || Size < HeaderSize + sizeof(VIOGPU_COMMAND_HDR) || pPacket->Magic != VIOGPU_DMA_PRIV_MAGIC ||
        pPacket->BodySize < sizeof(VIOGPU_COMMAND_HDR) || pPacket->BodySize > Size - HeaderSize)
    {
        return NULL;
    }
    CONST VIOGPU_COMMAND_HDR *pCommand = (CONST VIOGPU_COMMAND_HDR *)pPacket->Body;
    if (pCommand->Type != VIOGPU_CMD_SUBMIT || pCommand->Size == 0 || pCommand->Size % sizeof(ULONG) != 0 ||
        pCommand->Size != pPacket->BodySize - sizeof(*pCommand) ||
        (pCommand->Flags & ~(VIOGPU_EXECBUF_RING_IDX | VIOGPU_EXECBUF_ASYNC)) != 0 ||
        ((pCommand->Flags & VIOGPU_EXECBUF_RING_IDX) && pCommand->RingIdx >= VIOGPU_MAX_RINGS))
    {
        return NULL;
    }
    return pCommand;
}

// Without memory for the commands the program loses its device, and not every program the card. Nor is there anything
// to do for a program whose context went with a reset of the device: refused, it knows that it has to start over.
NTSTATUS VioGpuEngine::SubmitProgram(_In_ CONST VIOGPU3D_DEVICE *pDevice,
                                     _In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmit)
{
    JOB *pJob = NewJob(DXGK_INTERRUPT_DMA_COMPLETED,
                       pSubmit->SubmissionFenceId,
                       pSubmit->NodeOrdinal,
                       pSubmit->EngineOrdinal);
    if (pJob == NULL)
    {
        // The fence counts as completed with the next one.
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s fence %u lost\n", __FUNCTION__, pSubmit->SubmissionFenceId));
        return STATUS_INVALID_PARAMETER;
    }
    CONST VIOGPU_COMMAND_HDR *pCommand =
        GetCommand(pSubmit->pDmaBufferPrivateData,
                   min(pSubmit->DmaBufferUmdPrivateDataSize, pSubmit->DmaBufferPrivateDataSize));
    // The context stays as it is from its creation to the end of the device, which waits for its submissions.
    pJob->ContextId = pDevice->ContextId;
    pJob->Epoch = pDevice->Epoch;
    pJob->Refused = TRUE;
    if (pCommand != NULL && pJob->ContextId != 0 && m_pAdapter->GetHost3D()->IsThere(pJob->Epoch))
    {
        pJob->pCommands = new (NonPagedPoolNx) UCHAR[pCommand->Size];
        if (pJob->pCommands != NULL)
        {
            pJob->CommandSize = pCommand->Size;
            pJob->Ring = (pCommand->Flags & VIOGPU_EXECBUF_RING_IDX) ? (INT)pCommand->RingIdx : -1;
            RtlCopyMemory(pJob->pCommands, pCommand + 1, pCommand->Size);
            pJob->Refused = FALSE;
        }
    }
    BOOLEAN Refused = pJob->Refused;
    DbgPrint(Refused ? TRACE_LEVEL_ERROR : TRACE_LEVEL_WARNING,
             ("3D: %s fence %u, context %u, %u bytes: %s\n",
              __FUNCTION__,
              pJob->Fence,
              pJob->ContextId,
              pSubmit->DmaBufferUmdPrivateDataSize,
              Refused ? "refused" : "taken"));
    // Not to be touched after this.
    Queue(pJob);
    return Refused ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}

void VioGpuEngine::Preempt(_In_ CONST DXGKARG_PREEMPTCOMMAND *pPreemptCommand)
{
    JOB *pJob = NewJob(DXGK_INTERRUPT_DMA_PREEMPTED,
                       pPreemptCommand->PreemptionFenceId,
                       pPreemptCommand->NodeOrdinal,
                       pPreemptCommand->EngineOrdinal);
    if (pJob == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s fence %u lost\n", __FUNCTION__, pPreemptCommand->PreemptionFenceId));
        return;
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s fence %u\n", __FUNCTION__, pJob->Fence));
    Queue(pJob);
}

BOOLEAN VioGpuEngine::HasToWait(_In_ CONST JOB *pJob) const
{
    if (!pJob->Waits || pJob->Dropped)
    {
        return FALSE;
    }
    // It may copy what an earlier one makes, or take away what it uses.
    CONST VioGpuEngine *pPrograms = m_pAdapter->GetEngine();
    if (!IsListEmpty(&m_Started))
    {
        return TRUE;
    }
    if (pPrograms == this)
    {
        return FALSE;
    }
    // Each is asked, to be told when it goes on.
    BOOLEAN IsOver = InterlockedCompareExchange64((volatile LONG64 *)&pPrograms->m_Over, 0, 0) >= pJob->Barrier;
    for (UINT i = 0; i < VIOGPU_HW_ENGINES; i++)
    {
        VioGpuHwQueues *pQueues = m_pAdapter->GetHwQueues(VIOGPU_HW_QUEUE_NODE + i);
        IsOver = pQueues->IsOver(pJob->HwBarriers[i], pJob->Records, pJob->RecordCount) && IsOver;
    }
    return !IsOver;
}

void VioGpuEngine::SetOver(_In_ CONST JOB *pJob)
{
    InterlockedExchange64(&m_Over, pJob->Number);
    VioGpuEngine *pPaging = m_pAdapter->GetPagingEngine();
    if (pPaging != this)
    {
        pPaging->Wake();
    }
}

VioGpuEngine::JOB *VioGpuEngine::Take(void)
{
    JOB *pJob = NULL;
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    if (!IsListEmpty(&m_Jobs))
    {
        pJob = CONTAINING_RECORD(m_Jobs.Flink, JOB, Entry);
        if (HasToWait(pJob))
        {
            pJob = NULL;
        }
        else
        {
            RemoveEntryList(&pJob->Entry);
        }
    }
    else if (IsListEmpty(&m_Started))
    {
        KeSetEvent(&m_Idle, IO_NO_INCREMENT, FALSE);
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    return pJob;
}

BOOLEAN VioGpuEngine::Retire(void)
{
    BOOLEAN Any = FALSE;
    while (!IsListEmpty(&m_Started))
    {
        JOB *pJob = CONTAINING_RECORD(m_Started.Flink, JOB, Entry);
        if (!InterlockedCompareExchange(&pJob->Ended, FALSE, FALSE))
        {
            break;
        }
        RemoveEntryList(&pJob->Entry);
        m_StartedCount--;
        Any = TRUE;
        if (pJob->pCommands != NULL)
        {
            LARGE_INTEGER Frequency;
            KeQueryPerformanceCounter(&Frequency);
            DbgPrint(NT_SUCCESS(pJob->HostStatus) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
                     ("3D: %s fence %u, context %u, ring %d, %u bytes, status 0x%X, %I64d us, %u behind\n",
                      __FUNCTION__,
                      pJob->Fence,
                      pJob->ContextId,
                      pJob->Ring,
                      pJob->CommandSize,
                      pJob->HostStatus,
                      (pJob->EndTime.QuadPart - pJob->BeginTime.QuadPart) * 1000000 / Frequency.QuadPart,
                      m_StartedCount));
            if (!NT_SUCCESS(pJob->HostStatus))
            {
                pJob->Kind = DXGK_INTERRUPT_DMA_PAGE_FAULTED;
            }
        }
        if (pJob->Refused)
        {
            // Windows counts it as completed by itself.
            m_LastCompletedFence = (LONG)pJob->Fence;
        }
        else
        {
            Notify(pJob);
        }
        SetOver(pJob);
        Release(pJob);
    }
    return Any;
}

void VioGpuEngine::DropStarted(void)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    BOOLEAN Drop = m_DropStarted;
    m_DropStarted = FALSE;
    KeReleaseSpinLock(&m_Lock, OldIrql);
    if (!Drop)
    {
        return;
    }
    while (!IsListEmpty(&m_Started))
    {
        JOB *pJob = CONTAINING_RECORD(RemoveHeadList(&m_Started), JOB, Entry);
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s fence %u, context %u, ring %d, ended %d\n",
                  __FUNCTION__,
                  pJob->Fence,
                  pJob->ContextId,
                  pJob->Ring,
                  pJob->Ended));
        SetOver(pJob);
        Release(pJob);
    }
    m_StartedCount = 0;
}

void VioGpuEngine::Run(void)
{
    for (;;)
    {
        DropStarted();
        BOOLEAN Any = Retire();
        JOB *pJob = Take();
        if (pJob != NULL && pJob->Dropped)
        {
            Execute(pJob);
            SetOver(pJob);
            Release(pJob);
        }
        else if (pJob != NULL)
        {
            InsertTailList(&m_Started, &pJob->Entry);
            m_StartedCount++;
            m_StartedMost = max(m_StartedMost, m_StartedCount);
            Execute(pJob);
        }
        else if (!Any)
        {
            if (m_Stopping && IsListEmpty(&m_Started))
            {
                return;
            }
            // Set by each job queued, each answer of the host, each job of the programs that is over, a reset and the
            // stop, after what they change.
            KeWaitForSingleObject(&m_Work, Executive, KernelMode, FALSE, NULL);
        }
    }
}

BOOLEAN VioGpuEngine::WaitIdle(ULONGLONG Deadline)
{
    ULONGLONG Now = KeQueryInterruptTime();
    LARGE_INTEGER Timeout;
    Timeout.QuadPart = Deadline > Now ? -(LONGLONG)(Deadline - Now) : 0;
    return KeWaitForSingleObject(&m_Idle, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS;
}

void VioGpuEngine::Reset(void)
{
    ULONG Count = 0;
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    m_DropStarted = TRUE;
    // Set again once the thread has gone through all of it.
    KeClearEvent(&m_Idle);
    for (LIST_ENTRY *pEntry = m_Jobs.Flink; pEntry != &m_Jobs; pEntry = pEntry->Flink)
    {
        CONTAINING_RECORD(pEntry, JOB, Entry)->Dropped = TRUE;
        Count++;
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);

    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&m_Idle, Executive, KernelMode, FALSE, NULL);
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s %lu not started, last fence %u\n", __FUNCTION__, Count, GetLastCompletedFence()));
    m_IsReset = TRUE;
}

// dxgkrnl takes DxgkCbNotifyInterrupt at the interrupt level of the message it was told about only, as the ISR would
// call it. DxgkCbNotifyDpc follows from the DPC (VioGpuDod::DpcRoutine).
void VioGpuEngine::Notify(_In_ CONST JOB *pJob)
{
    PDXGKRNL_INTERFACE pDxgkInterface = m_pAdapter->GetDxgkInterface();
    NOTIFICATION Notification = {this, pJob};
    BOOLEAN Ret = FALSE;
    NTSTATUS Status = pDxgkInterface->DxgkCbSynchronizeExecution(pDxgkInterface->DeviceHandle,
                                                                 NotifyAtInterruptLevel,
                                                                 &Notification,
                                                                 m_pAdapter->GetNotifyMessage(),
                                                                 &Ret);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_FATAL,
             ("3D: %s node %u, fence %u, interrupt type %d, status 0x%X\n",
              __FUNCTION__,
              pJob->NodeOrdinal,
              pJob->Fence,
              pJob->Kind,
              Status));
}

BOOLEAN VioGpuEngine::NotifyAtInterruptLevel(_In_opt_ PVOID Context)
{
    // What Notify gave.
    _Analysis_assume_(Context != NULL);
    CONST NOTIFICATION *pNotification = reinterpret_cast<CONST NOTIFICATION *>(Context);
    VioGpuEngine *pThis = pNotification->pEngine;
    CONST JOB *pJob = pNotification->pJob;
    PDXGKRNL_INTERFACE pDxgkInterface = pThis->m_pAdapter->GetDxgkInterface();

    DXGKARGCB_NOTIFY_INTERRUPT_DATA NotifyInterrupt = {};
    NotifyInterrupt.InterruptType = pJob->Kind;
    if (pJob->Kind == DXGK_INTERRUPT_DMA_COMPLETED)
    {
        pThis->m_LastCompletedFence = (LONG)pJob->Fence;
        NotifyInterrupt.DmaCompleted.SubmissionFenceId = pJob->Fence;
        NotifyInterrupt.DmaCompleted.NodeOrdinal = pJob->NodeOrdinal;
        NotifyInterrupt.DmaCompleted.EngineOrdinal = pJob->EngineOrdinal;
    }
    else if (pJob->Kind == DXGK_INTERRUPT_DMA_PAGE_FAULTED)
    {
        // Not only for page faults: for any error that puts the device of the packet in error. Windows takes what was
        // submitted before as completed, and the driver counts this one too. No flag: nothing has to be reset.
        pThis->m_LastCompletedFence = (LONG)pJob->Fence;
        NotifyInterrupt.DmaPageFaulted.FaultedFenceId = pJob->Fence;
        NotifyInterrupt.DmaPageFaulted.FaultedPrimitiveAPISequenceNumber = DXGK_PRIMITIVE_API_SEQUENCE_NUMBER_UNKNOWN;
        NotifyInterrupt.DmaPageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
        NotifyInterrupt.DmaPageFaulted.FaultedBindTableEntry = DXGK_BIND_TABLE_ENTRY_UNKNOWN;
        NotifyInterrupt.DmaPageFaulted.FaultedVirtualAddress = D3DGPU_NULL;
        NotifyInterrupt.DmaPageFaulted.NodeOrdinal = pJob->NodeOrdinal;
        NotifyInterrupt.DmaPageFaulted.EngineOrdinal = pJob->EngineOrdinal;
        // The low bits of the status, which tell it from the others.
        NotifyInterrupt.DmaPageFaulted.FaultErrorCode.IsDeviceSpecificCodeReservedBit = 1;
        NotifyInterrupt.DmaPageFaulted.FaultErrorCode.DeviceSpecificCode = (UINT)pJob->HostStatus & MAXLONG;
    }
    else
    {
        NotifyInterrupt.DmaPreempted.PreemptionFenceId = pJob->Fence;
        NotifyInterrupt.DmaPreempted.LastCompletedFenceId = pThis->GetLastCompletedFence();
        NotifyInterrupt.DmaPreempted.NodeOrdinal = pJob->NodeOrdinal;
        NotifyInterrupt.DmaPreempted.EngineOrdinal = pJob->EngineOrdinal;
    }
    pDxgkInterface->DxgkCbNotifyInterrupt(pDxgkInterface->DeviceHandle, &NotifyInterrupt);
    pDxgkInterface->DxgkCbQueueDpc(pDxgkInterface->DeviceHandle);
    return TRUE;
}

#pragma code_seg(pop)
