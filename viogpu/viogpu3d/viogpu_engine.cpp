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
    m_Resets = 0;
    KeInitializeEvent(&m_Work, SynchronizationEvent, FALSE);
    KeInitializeEvent(&m_Idle, NotificationEvent, TRUE);
    KeInitializeEvent(&m_GiveUp, NotificationEvent, FALSE);
    m_Stopping = FALSE;
    m_LastCompletedFence = 0;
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

    m_Stopping = TRUE;
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    ZwWaitForSingleObject(m_hThread, FALSE, NULL);
    ZwClose(m_hThread);
    m_hThread = NULL;
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s last fence %u\n", __FUNCTION__, GetLastCompletedFence()));
}

void VioGpuEngine::ThreadRoutine(_In_ PVOID Context)
{
    PAGED_CODE();
    reinterpret_cast<VioGpuEngine *>(Context)->Run();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN VioGpuEngine::Execute(_In_ JOB *pJob)
{
    PAGED_CODE();

    if (pJob->pCommands != NULL)
    {
        return RunOnHost(pJob);
    }

    for (UINT i = 0; i < pJob->RecordCount; i++)
    {
        CONST VIOGPU_COMMAND *pCommand = (CONST VIOGPU_COMMAND *)pJob->Records[i].pCommands;
        switch (pCommand->Type)
        {
            case VIOGPU_COMMAND_COPY:
                Copy((CONST VIOGPU_COPY_COMMAND *)pCommand);
                break;
            default:
                DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s unknown command %u\n", __FUNCTION__, pCommand->Type));
                break;
        }
    }
    return TRUE;
}

// However long the host takes: Windows decides when it is too long, and resets the engine. What the host refuses, or
// does not get, as after a sleep, ends all the same: the other programs do not have to suffer a reset for it.
BOOLEAN VioGpuEngine::RunOnHost(_In_ JOB *pJob)
{
    PAGED_CODE();

    LARGE_INTEGER Frequency;
    LARGE_INTEGER Begin = KeQueryPerformanceCounter(&Frequency);
    InterlockedIncrement(&pJob->References);
    NTSTATUS Status = m_pAdapter->GetHost3D()->Submit(pJob->ContextId,
                                                      pJob->Epoch,
                                                      pJob->Ring,
                                                      pJob->pCommands,
                                                      pJob->CommandSize,
                                                      HostDone,
                                                      pJob);
    BOOLEAN Ended = TRUE;
    if (!NT_SUCCESS(Status))
    {
        Release(pJob);
    }
    else
    {
        PVOID Events[] = {&pJob->Answered, &m_GiveUp};
        // The first one set, in this order.
        Ended = KeWaitForMultipleObjects(ARRAYSIZE(Events),
                                         Events,
                                         WaitAny,
                                         Executive,
                                         KernelMode,
                                         FALSE,
                                         NULL,
                                         NULL) == STATUS_WAIT_0;
        Status = Ended ? pJob->HostStatus : STATUS_IO_TIMEOUT;
    }
    LARGE_INTEGER End = KeQueryPerformanceCounter(NULL);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s fence %u, context %u, ring %d, %u bytes, status 0x%X, %I64d us\n",
              __FUNCTION__,
              pJob->Fence,
              pJob->ContextId,
              pJob->Ring,
              pJob->CommandSize,
              Status,
              (End.QuadPart - Begin.QuadPart) * 1000000 / Frequency.QuadPart));
    return Ended;
}

void VioGpuEngine::Copy(_In_ CONST VIOGPU_COPY_COMMAND *pCopy)
{
    PAGED_CODE();

    CONST UCHAR *pSource = (CONST UCHAR *)pCopy->pSource->Map();
    UCHAR *pDestination = (UCHAR *)pCopy->pDestination->Map();
    if (pSource == NULL || pDestination == NULL)
    {
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s not done: source %p at %p, destination %p at %p\n",
                  __FUNCTION__,
                  pCopy->pSource,
                  pSource,
                  pCopy->pDestination,
                  pDestination));
        return;
    }

    LARGE_INTEGER Frequency;
    LARGE_INTEGER Begin = KeQueryPerformanceCounter(&Frequency);
    SIZE_T SourcePitch = pCopy->pSource->GetSurface()->Pitch;
    SIZE_T DestinationPitch = pCopy->pDestination->GetSurface()->Pitch;
    ULONGLONG Bytes = 0;
    for (UINT i = 0; i < pCopy->RectCount; i++)
    {
        CONST RECT *pRect = &pCopy->Rects[i];
        SIZE_T Width = (SIZE_T)(pRect->right - pRect->left) * SURFACE_BYTES_PER_PIXEL;
        CONST UCHAR *pFrom = pSource + (SIZE_T)(pRect->top + pCopy->OffsetY) * SourcePitch +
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
    LARGE_INTEGER End = KeQueryPerformanceCounter(NULL);
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s %u rectangles, %I64u bytes, %I64d us\n",
              __FUNCTION__,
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
        pJob->Kind = Kind;
        pJob->Fence = Fence;
        pJob->NodeOrdinal = NodeOrdinal;
        pJob->EngineOrdinal = EngineOrdinal;
        KeInitializeEvent(&pJob->Answered, NotificationEvent, FALSE);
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

void VioGpuEngine::HostDone(_In_opt_ PVOID Context, _In_ NTSTATUS Status)
{
    JOB *pJob = reinterpret_cast<JOB *>(Context);
    pJob->HostStatus = Status;
    KeSetEvent(&pJob->Answered, IO_NO_INCREMENT, FALSE);
    Release(pJob);
}

void VioGpuEngine::Hold(_In_ CONST JOB *pJob, BOOLEAN Held)
{
    for (UINT i = 0; i < pJob->RecordCount; i++)
    {
        CONST VIOGPU_COMMAND *pCommand = (CONST VIOGPU_COMMAND *)pJob->Records[i].pCommands;
        if (pCommand->Type == VIOGPU_COMMAND_COPY)
        {
            CONST VIOGPU_COPY_COMMAND *pCopy = (CONST VIOGPU_COPY_COMMAND *)pCommand;
            pCopy->pSource->Hold(Held);
            pCopy->pDestination->Hold(Held);
        }
    }
}

void VioGpuEngine::Queue(_In_ JOB *pJob)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    Hold(pJob, TRUE);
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
            pRecords[i].Magic = 0;
        }
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s fence %u, %u commands\n", __FUNCTION__, Fence, pJob->RecordCount));
    Queue(pJob);
}

// The commands of a packet, NULL when it is malformed. A program wrote all of it.
static CONST VIOGPU_COMMAND_HDR *GetCommand(_In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmit)
{
    CONST UINT HeaderSize = FIELD_OFFSET(VIOGPU_DMA_PRIVATE, Body);
    CONST VIOGPU_DMA_PRIVATE *pPacket = (CONST VIOGPU_DMA_PRIVATE *)pSubmit->pDmaBufferPrivateData;
    UINT Size = min(pSubmit->DmaBufferUmdPrivateDataSize, pSubmit->DmaBufferPrivateDataSize);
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

// Without memory for the commands the program loses its device, and not every program the card.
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
    CONST VIOGPU_COMMAND_HDR *pCommand = GetCommand(pSubmit);
    // The context stays as it is from its creation to the end of the device, which waits for its submissions.
    pJob->ContextId = pDevice->ContextId;
    pJob->Epoch = pDevice->Epoch;
    if (pCommand != NULL && pJob->ContextId != 0)
    {
        pJob->pCommands = new (NonPagedPoolNx) UCHAR[pCommand->Size];
    }
    if (pJob->pCommands != NULL)
    {
        pJob->CommandSize = pCommand->Size;
        pJob->Ring = (pCommand->Flags & VIOGPU_EXECBUF_RING_IDX) ? (INT)pCommand->RingIdx : -1;
        RtlCopyMemory(pJob->pCommands, pCommand + 1, pCommand->Size);
    }
    else
    {
        pJob->Refused = TRUE;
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

void VioGpuEngine::Run(void)
{
    for (;;)
    {
        KeWaitForSingleObject(&m_Work, Executive, KernelMode, FALSE, NULL);
        for (;;)
        {
            KIRQL OldIrql;
            JOB *pJob = NULL;
            KeAcquireSpinLock(&m_Lock, &OldIrql);
            ULONG Resets = m_Resets;
            if (IsListEmpty(&m_Jobs))
            {
                KeSetEvent(&m_Idle, IO_NO_INCREMENT, FALSE);
            }
            else
            {
                pJob = CONTAINING_RECORD(RemoveHeadList(&m_Jobs), JOB, Entry);
            }
            KeReleaseSpinLock(&m_Lock, OldIrql);
            if (pJob == NULL)
            {
                break;
            }

            BOOLEAN Ended = Execute(pJob);

            // The surfaces first: Windows may take them back as soon as it knows.
            Hold(pJob, FALSE);
            KeAcquireSpinLock(&m_Lock, &OldIrql);
            BOOLEAN Dropped = !Ended || Resets != m_Resets;
            KeReleaseSpinLock(&m_Lock, OldIrql);
            if (!Dropped && pJob->Refused)
            {
                // Windows counts it as completed by itself.
                m_LastCompletedFence = (LONG)pJob->Fence;
            }
            else if (!Dropped)
            {
                Notify(pJob);
            }
            Release(pJob);
        }
        if (m_Stopping)
        {
            return;
        }
    }
}

void VioGpuEngine::Reset(void)
{
    LIST_ENTRY Dropped;
    InitializeListHead(&Dropped);

    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    m_Resets++;
    while (!IsListEmpty(&m_Jobs))
    {
        InsertTailList(&Dropped, RemoveHeadList(&m_Jobs));
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);

    ULONG Count = 0;
    while (!IsListEmpty(&Dropped))
    {
        JOB *pJob = CONTAINING_RECORD(RemoveHeadList(&Dropped), JOB, Entry);
        Hold(pJob, FALSE);
        Release(pJob);
        Count++;
    }
    // The thread finds the queue empty after the job it runs, which no longer waits for the host, or right away.
    KeSetEvent(&m_GiveUp, IO_NO_INCREMENT, FALSE);
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&m_Idle, Executive, KernelMode, FALSE, NULL);
    KeClearEvent(&m_GiveUp);
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s %lu dropped, last fence %u\n", __FUNCTION__, Count, GetLastCompletedFence()));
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
             ("3D: %s fence %u, interrupt type %d, status 0x%X\n", __FUNCTION__, pJob->Fence, pJob->Kind, Status));
}

BOOLEAN VioGpuEngine::NotifyAtInterruptLevel(_In_opt_ PVOID Context)
{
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
