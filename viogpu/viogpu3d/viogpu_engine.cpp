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

void VioGpuEngine::Execute(_In_ CONST JOB *pJob)
{
    PAGED_CODE();

    for (UINT i = 0; i < pJob->RecordCount; i++)
    {
        CONST VIOGPU_COMMAND *pCommand = (CONST VIOGPU_COMMAND *)pJob->pRecords[i].pCommands;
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

void VioGpuEngine::Hold(_In_ CONST JOB *pJob, BOOLEAN Held)
{
    for (UINT i = 0; i < pJob->RecordCount; i++)
    {
        CONST VIOGPU_COMMAND *pCommand = (CONST VIOGPU_COMMAND *)pJob->pRecords[i].pCommands;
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
void VioGpuEngine::Submit(_In_ CONST DXGKARG_SUBMITCOMMAND *pSubmitCommand)
{
    JOB *pJob = new (NonPagedPoolNx) JOB;
    if (pJob == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s fence %u lost\n", __FUNCTION__, pSubmitCommand->SubmissionFenceId));
        return;
    }
    pJob->Kind = DXGK_INTERRUPT_DMA_COMPLETED;
    pJob->Fence = pSubmitCommand->SubmissionFenceId;
    pJob->NodeOrdinal = pSubmitCommand->NodeOrdinal;
    pJob->EngineOrdinal = pSubmitCommand->EngineOrdinal;
    pJob->pRecords = NULL;
    pJob->RecordCount = 0;

    // A paging buffer has no private data, and nothing to run.
    UINT Begin = pSubmitCommand->DmaBufferPrivateDataSubmissionStartOffset;
    UINT End = pSubmitCommand->DmaBufferPrivateDataSubmissionEndOffset;
    if (pSubmitCommand->pDmaBufferPrivateData != NULL && !pSubmitCommand->Flags.Paging && Begin < End &&
        End <= pSubmitCommand->DmaBufferPrivateDataSize)
    {
        pJob->pRecords = (CONST VIOGPU_DMA_RECORD *)((CONST UCHAR *)pSubmitCommand->pDmaBufferPrivateData + Begin);
        while (pJob->RecordCount < (End - Begin) / sizeof(VIOGPU_DMA_RECORD) &&
               pJob->pRecords[pJob->RecordCount].Magic == VIOGPU_DMA_RECORD_MAGIC)
        {
            pJob->RecordCount++;
        }
    }
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s fence %u, flags 0x%X, %u commands\n",
              __FUNCTION__,
              pJob->Fence,
              pSubmitCommand->Flags.Value,
              pJob->RecordCount));
    Queue(pJob);
}

void VioGpuEngine::Preempt(_In_ CONST DXGKARG_PREEMPTCOMMAND *pPreemptCommand)
{
    JOB *pJob = new (NonPagedPoolNx) JOB;
    if (pJob == NULL)
    {
        DbgPrint(TRACE_LEVEL_FATAL, ("3D: %s fence %u lost\n", __FUNCTION__, pPreemptCommand->PreemptionFenceId));
        return;
    }
    pJob->Kind = DXGK_INTERRUPT_DMA_PREEMPTED;
    pJob->Fence = pPreemptCommand->PreemptionFenceId;
    pJob->NodeOrdinal = pPreemptCommand->NodeOrdinal;
    pJob->EngineOrdinal = pPreemptCommand->EngineOrdinal;
    pJob->pRecords = NULL;
    pJob->RecordCount = 0;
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

            Execute(pJob);

            // The surfaces first: Windows may take them back as soon as it knows.
            Hold(pJob, FALSE);
            KeAcquireSpinLock(&m_Lock, &OldIrql);
            BOOLEAN Dropped = Resets != m_Resets;
            KeReleaseSpinLock(&m_Lock, OldIrql);
            if (!Dropped)
            {
                Notify(pJob);
            }
            delete pJob;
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
        delete pJob;
        Count++;
    }
    // The thread finds the queue empty after the job it runs, or right away.
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    KeWaitForSingleObject(&m_Idle, Executive, KernelMode, FALSE, NULL);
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
