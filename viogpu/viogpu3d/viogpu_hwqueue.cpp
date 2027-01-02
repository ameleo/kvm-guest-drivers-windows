/*
 * Copyright (C) 2027 Ameleo
 *
 * Written By: Mickaël Bourneuf <mickael.bourneuf@ameleo.fr>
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
#include "viogpu_hwqueue.h"
#include "viogpu_allocation.h"
#include "viogpum.h"

#if !DBG
#include "viogpu_hwqueue.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuHwQueues::Init(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();

    m_pAdapter = pAdapter;
    m_Node = VIOGPU_HW_QUEUE_NODE;
    m_IsOn = FALSE;
    m_hThread = NULL;
    m_Stopping = FALSE;
    KeInitializeEvent(&m_Work, SynchronizationEvent, FALSE);
    KeInitializeEvent(&m_Idle, NotificationEvent, TRUE);
    KeInitializeGuardedMutex(&m_Giving);
    KeInitializeSpinLock(&m_Lock);
    InitializeListHead(&m_Queues);
    InitializeListHead(&m_Jobs);
    InitializeListHead(&m_Waiting);
    m_WaitingCount = 0;
    m_StartedCount = 0;
    m_Queued = 0;
    m_IsAwaited = FALSE;
    m_IsReset = FALSE;
    m_IsHeld = FALSE;
    m_LastEnd = 0;
    m_IsTimeoutTold = FALSE;
    m_Delay = 0;
    m_CheckPeriod.QuadPart = 0;
    m_pLog = NULL;
    m_LogCount = 0;
    m_LogNext.QuadPart = 0;
    m_BusySince = 0;
}

// Windows lets a driver from WDDM 2.9 on ask, and the user may have turned them off ("hardware-accelerated GPU
// scheduling" in the settings). The documentation says that another interface replaces this function from Windows 11
// 24H2 (WDDM 3.2) on, which still answers.
BOOLEAN VioGpuHwQueues::IsAllowed(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();

    CONST DXGKRNL_INTERFACE *pInterface = pAdapter->GetDxgkInterface();
    if (!pAdapter->GetVioGpu()->WantsHwQueues() || !pAdapter->GetHost3D()->Has3D() ||
        pInterface->Size < RTL_SIZEOF_THROUGH_FIELD(DXGKRNL_INTERFACE, DxgkCbQueryFeatureSupport) ||
        pInterface->DxgkCbQueryFeatureSupport == NULL)
    {
        return FALSE;
    }
    DXGKARGCB_QUERYFEATURESUPPORT Query = {};
    Query.DeviceHandle = pInterface->DeviceHandle;
    Query.FeatureId = DXGK_FEATURE_HWSCH;
    Query.DriverSupportState = DXGK_FEATURE_SUPPORT_STABLE;
    NTSTATUS Status = pInterface->DxgkCbQueryFeatureSupport(&Query);
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s status 0x%X, %d\n", __FUNCTION__, Status, Query.Enabled));
    return NT_SUCCESS(Status) && Query.Enabled;
}

// The delay after which Windows takes a GPU as stuck, in seconds, where the user may have changed it ("TDR Registry
// Keys"). Nothing else gives it to a driver.
#define VIOGPU_TDR_DELAY_DEFAULT 2
LONGLONG VioGpuHwQueues::ReadDelay(void)
{
    PAGED_CODE();

    ULONG Delay = VIOGPU_TDR_DELAY_DEFAULT;
    ULONG Default = VIOGPU_TDR_DELAY_DEFAULT;
    RTL_QUERY_REGISTRY_TABLE Query[2] = {};
    Query[0].Flags = RTL_QUERY_REGISTRY_DIRECT | RTL_QUERY_REGISTRY_TYPECHECK;
    Query[0].Name = (PWSTR)L"TdrDelay";
    Query[0].EntryContext = &Delay;
    Query[0].DefaultType = (REG_DWORD << RTL_QUERY_REGISTRY_TYPECHECK_SHIFT) | REG_DWORD;
    Query[0].DefaultData = &Default;
    Query[0].DefaultLength = sizeof(Default);
    NTSTATUS Status = RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, L"GraphicsDrivers", Query, NULL, NULL);
    if (!NT_SUCCESS(Status) || Delay == 0)
    {
        Delay = VIOGPU_TDR_DELAY_DEFAULT;
    }
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %lu s, status 0x%X\n", __FUNCTION__, Delay, Status));
    return Delay;
}

NTSTATUS VioGpuHwQueues::Start(void)
{
    PAGED_CODE();

    m_IsOn = IsAllowed(m_pAdapter);
    if (!m_IsOn)
    {
        return STATUS_SUCCESS;
    }
    // Eight looks in a delay, whatever it is.
    LARGE_INTEGER Frequency;
    KeQueryPerformanceCounter(&Frequency);
    LONGLONG Seconds = ReadDelay();
    m_Delay = Seconds * Frequency.QuadPart;
    m_CheckPeriod.QuadPart = -Seconds * 10000000LL / 8;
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

void VioGpuHwQueues::Stop(void)
{
    PAGED_CODE();

    if (m_hThread == NULL)
    {
        return;
    }
    m_Stopping = TRUE;
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    ZwWaitForSingleObject(m_hThread, FALSE, NULL);
    ZwClose(m_hThread);
    m_hThread = NULL;
    // What is left was not started: the host has answered all when the device closed.
    Reset();
    SetLog(NULL, 0);
    m_IsReset = FALSE;
}

void VioGpuHwQueues::ThreadRoutine(_In_ PVOID Context)
{
    PAGED_CODE();
    // As the other engines: programs that keep the processors busy may not hold it back.
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    reinterpret_cast<VioGpuHwQueues *>(Context)->Run();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

void VioGpuHwQueues::Run(void)
{
    PAGED_CODE();

    while (!m_Stopping)
    {
        KeAcquireGuardedMutex(&m_Giving);
        JOB *pJob = Take();
        if (pJob != NULL)
        {
            NTSTATUS Status = STATUS_SUCCESS;
            BOOLEAN IsGiven = FALSE;
            if (pJob->pCommands != NULL)
            {
                Status = m_pAdapter->GetHost3D()->Submit(pJob->ContextId,
                                                         pJob->Epoch,
                                                         pJob->Ring,
                                                         pJob->pCommands,
                                                         pJob->CommandSize,
                                                         HostDone,
                                                         pJob);
                IsGiven = NT_SUCCESS(Status);
            }
            if (!IsGiven)
            {
                HostDone(pJob, Status);
            }
        }
        KeReleaseGuardedMutex(&m_Giving);
        if (pJob == NULL)
        {
            // At each turn: the programs may go on submitting while the engine is stuck.
            CheckProgress();
            KeWaitForSingleObject(&m_Work,
                                  Executive,
                                  KernelMode,
                                  FALSE,
                                  m_StartedCount != 0 ? &m_CheckPeriod : NULL);
        }
    }
}

VIOGPU_HW_CONTEXT *VioGpuHwQueues::CreateContext(_In_ VIOGPU3D_CONTEXT *pContext, _In_ HANDLE hRuntime)
{
    PAGED_CODE();

    VIOGPU_HW_CONTEXT *pHwContext = new (NonPagedPoolNx) VIOGPU_HW_CONTEXT;
    if (pHwContext != NULL)
    {
        RtlZeroMemory(pHwContext, sizeof(*pHwContext));
        pHwContext->pQueues = this;
        pHwContext->hRuntime = hRuntime;
        pHwContext->pContext = pContext;
        pHwContext->pDevice = reinterpret_cast<CONST VIOGPU3D_DEVICE *>(pContext->hDevice);
        pHwContext->References = 1;
    }
    return pHwContext;
}

#pragma code_seg(pop)

// Not paged from here: it takes the spin lock, or runs above PASSIVE_LEVEL.
#pragma code_seg(push)
#pragma code_seg()

void VioGpuHwQueues::Release(_In_ VIOGPU_HW_CONTEXT *pContext)
{
    if (InterlockedDecrement(&pContext->References) == 0)
    {
        delete pContext;
    }
}

void VioGpuHwQueues::Release(_In_ VIOGPU_HW_QUEUE *pQueue)
{
    if (InterlockedDecrement(&pQueue->References) == 0)
    {
        Release(pQueue->pContext);
        delete pQueue;
    }
}

void VioGpuHwQueues::Release(_In_ JOB *pJob)
{
    if (InterlockedDecrement(&pJob->References) == 0)
    {
        Release(pJob->pQueue);
        delete[] pJob->pCommands;
        delete pJob;
    }
}

void VioGpuHwQueues::DestroyContext(_In_ VIOGPU_HW_CONTEXT *pContext)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pContext->IsSuspended = TRUE;
    pContext->IsAwaited = FALSE;
    pContext->hRuntime = NULL;
    Changed();
    KeReleaseSpinLock(&m_Lock, OldIrql);
    Release(pContext);
}

VIOGPU_HW_QUEUE *VioGpuHwQueues::CreateQueue(_In_ VIOGPU_HW_CONTEXT *pContext, _In_ HANDLE hRuntime)
{
    VIOGPU_HW_QUEUE *pQueue = new (NonPagedPoolNx) VIOGPU_HW_QUEUE;
    if (pQueue == NULL)
    {
        return NULL;
    }
    RtlZeroMemory(pQueue, sizeof(*pQueue));
    InterlockedIncrement(&pContext->References);
    pQueue->pContext = pContext;
    pQueue->pQueues = this;
    pQueue->hRuntime = hRuntime;
    pQueue->References = 1;
    InitializeListHead(&pQueue->Jobs);
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    InsertTailList(&m_Queues, &pQueue->Entry);
    KeReleaseSpinLock(&m_Lock, OldIrql);
    return pQueue;
}

// The documentation does not say that Windows waits for the jobs first.
void VioGpuHwQueues::DestroyQueue(_In_ VIOGPU_HW_QUEUE *pQueue)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pQueue->IsDead = TRUE;
    RemoveEntryList(&pQueue->Entry);
    for (LIST_ENTRY *pEntry = pQueue->Jobs.Flink; pEntry != &pQueue->Jobs;)
    {
        JOB *pJob = CONTAINING_RECORD(pEntry, JOB, InQueue);
        pEntry = pEntry->Flink;
        if (!pJob->IsStarted)
        {
            Drop(pJob);
        }
    }
    Changed();
    KeReleaseSpinLock(&m_Lock, OldIrql);
    // The device may go away after this.
    KeAcquireGuardedMutex(&m_Giving);
    KeReleaseGuardedMutex(&m_Giving);
    Release(pQueue);
}

NTSTATUS VioGpuHwQueues::Suspend(_Inout_ VIOGPU_HW_CONTEXT *pContext, UINT64 Fence)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pContext->IsSuspended = TRUE;
    pContext->IsAwaited = pContext->Started != 0;
    pContext->SuspendFence = Fence;
    NTSTATUS Status = pContext->IsAwaited ? STATUS_PENDING : STATUS_SUCCESS;
    Changed();
    KeReleaseSpinLock(&m_Lock, OldIrql);
    return Status;
}

void VioGpuHwQueues::Resume(_Inout_ VIOGPU_HW_CONTEXT *pContext)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pContext->IsSuspended = FALSE;
    pContext->IsAwaited = FALSE;
    Changed();
    KeReleaseSpinLock(&m_Lock, OldIrql);
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
}

NTSTATUS VioGpuHwQueues::Submit(_In_ CONST DXGKARG_SUBMITCOMMANDTOHWQUEUE *pSubmit)
{
    VIOGPU_HW_QUEUE *pQueue = reinterpret_cast<VIOGPU_HW_QUEUE *>(pSubmit->hHwQueue);
    JOB *pJob = new (NonPagedPoolNx) JOB;
    if (pJob == NULL)
    {
        // The fence counts it with the next one.
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("3D: %s fence %I64u lost\n", __FUNCTION__, pSubmit->HwQueueProgressFenceId));
        return STATUS_INVALID_PARAMETER;
    }
    RtlZeroMemory(pJob, sizeof(*pJob));
    pJob->pOwner = this;
    pJob->pFence = (volatile UINT64 *)pSubmit->HwQueueProgressFenceCpuVa;
    pJob->Value = pSubmit->HwQueueProgressFenceId;
    pJob->References = 1;
    InterlockedIncrement(&pQueue->References);
    pJob->pQueue = pQueue;
    // The context stays as it is from its creation to the end of the device.
    pJob->ContextId = pQueue->pContext->pDevice->ContextId;
    pJob->Epoch = pQueue->pContext->pDevice->Epoch;

    // A present has nothing for the host.
    BOOLEAN IsRefused = FALSE;
    if (pSubmit->DmaBufferPrivateDataSize != 0 && !pSubmit->Flags.Present && !pSubmit->Flags.NullRendering)
    {
        CONST VIOGPU_COMMAND_HDR *pCommand =
            VioGpuEngine::GetCommand(pSubmit->pDmaBufferPrivateData, pSubmit->DmaBufferPrivateDataSize);
        IsRefused = TRUE;
        if (pCommand != NULL && pJob->ContextId != 0 && m_pAdapter->GetHost3D()->IsThere(pJob->Epoch))
        {
            pJob->pCommands = new (NonPagedPoolNx) UCHAR[pCommand->Size];
            if (pJob->pCommands != NULL)
            {
                pJob->CommandSize = pCommand->Size;
                pJob->Ring = (pCommand->Flags & VIOGPU_EXECBUF_RING_IDX) ? (INT)pCommand->RingIdx : -1;
                pJob->IsForGpu = pJob->Ring > 0;
                RtlCopyMemory(pJob->pCommands, pCommand + 1, pCommand->Size);
                IsRefused = FALSE;
            }
        }
    }
    DbgPrint(IsRefused ? TRACE_LEVEL_ERROR : TRACE_LEVEL_WARNING,
             ("3D: %s node %u, queue %p, fence %I64u, context %u, flags 0x%X, %u bytes: %s\n",
              __FUNCTION__,
              m_Node,
              pQueue,
              pJob->Value,
              pJob->ContextId,
              pSubmit->Flags.Value,
              pSubmit->DmaBufferPrivateDataSize,
              IsRefused ? "refused" : "taken"));

    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    pJob->Number = InterlockedIncrement64(&m_Queued);
    InsertTailList(&pQueue->Jobs, &pJob->InQueue);
    InsertTailList(&m_Jobs, &pJob->InAll);
    InsertTailList(&m_Waiting, &pJob->InWaiting);
    m_WaitingCount++;
    if (!pQueue->pContext->IsSuspended)
    {
        KeClearEvent(&m_Idle);
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    return IsRefused ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;
}

// The first one whose context is not suspended: the jobs of a queue have the same, so they start in order.
VioGpuHwQueues::JOB *VioGpuHwQueues::Take(void)
{
    JOB *pTaken = NULL;
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    for (LIST_ENTRY *pEntry = m_Waiting.Flink; pEntry != &m_Waiting && !m_IsReset && !m_IsHeld; pEntry = pEntry->Flink)
    {
        JOB *pJob = CONTAINING_RECORD(pEntry, JOB, InWaiting);
        if (pJob->pQueue->pContext->IsSuspended)
        {
            continue;
        }
        RemoveEntryList(&pJob->InWaiting);
        m_WaitingCount--;
        pJob->IsStarted = TRUE;
        pJob->BeginTime = KeQueryPerformanceCounter(NULL);
        InterlockedIncrement(&pJob->References);
        pJob->pQueue->pContext->Started++;
        if (m_StartedCount++ == 0)
        {
            m_BusySince = (ULONGLONG)pJob->BeginTime.QuadPart;
        }
        pTaken = pJob;
        break;
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    return pTaken;
}

// The queue of commands runs it at the latest when the device closes, before this component stops.
void VioGpuHwQueues::HostDone(_In_opt_ PVOID Context, _In_ NTSTATUS Status)
{
    // What Run gave.
    _Analysis_assume_(Context != NULL);
    JOB *pJob = reinterpret_cast<JOB *>(Context);
    VioGpuHwQueues *pThis = pJob->pOwner;
    LARGE_INTEGER Frequency;
    LARGE_INTEGER Now = KeQueryPerformanceCounter(&Frequency);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s queue %p, fence %I64u, context %u, ring %d, %u bytes, status 0x%X, %I64d us\n",
              __FUNCTION__,
              pJob->pQueue,
              pJob->Value,
              pJob->ContextId,
              pJob->Ring,
              pJob->CommandSize,
              Status,
              (Now.QuadPart - pJob->BeginTime.QuadPart) * 1000000 / Frequency.QuadPart));
    KIRQL OldIrql;
    KeAcquireSpinLock(&pThis->m_Lock, &OldIrql);
    if (!pJob->IsDropped)
    {
        pJob->HostStatus = Status;
        pThis->End(pJob);
    }
    KeReleaseSpinLock(&pThis->m_Lock, OldIrql);
    Release(pJob);
}

// The fence says that all up to a number has ended: a job that ends before an earlier one of its queue waits for it.
void VioGpuHwQueues::End(_In_ JOB *pJob)
{
    VIOGPU_HW_QUEUE *pQueue = pJob->pQueue;
    VIOGPU_HW_CONTEXT *pContext = pQueue->pContext;
    pJob->HasEnded = TRUE;
    RemoveEntryList(&pJob->InAll);
    // Before the fence: Windows reads the log when it is told to look at the fences.
    Log(pContext);
    m_StartedCount--;
    pContext->Started--;
    if (pJob->IsForGpu)
    {
        pContext->LastEnd = KeQueryPerformanceCounter(NULL).QuadPart;
        m_LastEnd = pContext->LastEnd;
        m_IsTimeoutTold = FALSE;
    }

    BOOLEAN IsNews = FALSE;
    while (!IsListEmpty(&pQueue->Jobs))
    {
        JOB *pFirst = CONTAINING_RECORD(pQueue->Jobs.Flink, JOB, InQueue);
        if (!pFirst->HasEnded)
        {
            break;
        }
        RemoveEntryList(&pFirst->InQueue);
        if (!pQueue->IsDead)
        {
            if (!NT_SUCCESS(pFirst->HostStatus))
            {
                TellFault(pFirst);
            }
            if (pFirst->pFence != NULL)
            {
                *pFirst->pFence = pFirst->Value;
            }
            IsNews = TRUE;
        }
        Release(pFirst);
    }
    if (IsNews)
    {
        TellFences();
    }
    // After the fence: Windows knows of the last job before it takes the context as suspended.
    TellSuspended(pContext);
    Changed();
}

// Forgets a job that has not ended, or waits for an earlier one.
void VioGpuHwQueues::Drop(_In_ JOB *pJob)
{
    pJob->IsDropped = TRUE;
    RemoveEntryList(&pJob->InQueue);
    if (!pJob->HasEnded)
    {
        RemoveEntryList(&pJob->InAll);
        if (pJob->IsStarted)
        {
            m_StartedCount--;
            pJob->pQueue->pContext->Started--;
        }
        else
        {
            RemoveEntryList(&pJob->InWaiting);
            m_WaitingCount--;
        }
    }
    Release(pJob);
}

void VioGpuHwQueues::DropQueue(_Inout_ VIOGPU_HW_QUEUE *pQueue)
{
    // The jobs may hold the last references.
    InterlockedIncrement(&pQueue->References);
    while (!IsListEmpty(&pQueue->Jobs))
    {
        JOB *pJob = CONTAINING_RECORD(pQueue->Jobs.Flink, JOB, InQueue);
        if (!pQueue->IsDead && pJob->pFence != NULL)
        {
            *pJob->pFence = pJob->Value;
        }
        Drop(pJob);
    }
    Release(pQueue);
}

void VioGpuHwQueues::DropAll(void)
{
    for (LIST_ENTRY *pEntry = m_Queues.Flink; pEntry != &m_Queues; pEntry = pEntry->Flink)
    {
        DropQueue(CONTAINING_RECORD(pEntry, VIOGPU_HW_QUEUE, Entry));
    }
    // Those of the queues that Windows has destroyed.
    while (!IsListEmpty(&m_Jobs))
    {
        DropQueue(CONTAINING_RECORD(m_Jobs.Flink, JOB, InAll)->pQueue);
    }
}

// After any change to what is started, or may start: tells who waits.
void VioGpuHwQueues::Changed(void)
{
    BOOLEAN IsIdle = m_StartedCount == 0;
    for (LIST_ENTRY *pEntry = m_Waiting.Flink; IsIdle && pEntry != &m_Waiting; pEntry = pEntry->Flink)
    {
        IsIdle = CONTAINING_RECORD(pEntry, JOB, InWaiting)->pQueue->pContext->IsSuspended;
    }
    if (IsIdle)
    {
        KeSetEvent(&m_Idle, IO_NO_INCREMENT, FALSE);
    }
    else
    {
        KeClearEvent(&m_Idle);
    }
    if (m_IsAwaited)
    {
        m_IsAwaited = FALSE;
        m_pAdapter->GetPagingEngine()->Wake();
    }
}

// Whether one of the records is to wait for this context.
static BOOLEAN WaitsFor(_In_reads_(Count) CONST VIOGPU_DMA_RECORD *pRecords, UINT Count, UINT ContextId)
{
    for (UINT i = 0; i < Count; i++)
    {
        if (pRecords[i].NeedsNoWait)
        {
            continue;
        }
        if (pRecords[i].UserCount == VIOGPU_ALL_USERS)
        {
            return TRUE;
        }
        for (UINT j = 0; j < pRecords[i].UserCount && j < VIOGPU_RECORD_USERS; j++)
        {
            if (pRecords[i].Users[j] == ContextId)
            {
                return TRUE;
            }
        }
    }
    return FALSE;
}

BOOLEAN VioGpuHwQueues::IsOver(LONG64 Number, _In_reads_(Count) CONST VIOGPU_DMA_RECORD *pRecords, UINT Count)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    BOOLEAN IsIt = TRUE;
    for (LIST_ENTRY *pEntry = m_Jobs.Flink; IsIt && pEntry != &m_Jobs; pEntry = pEntry->Flink)
    {
        CONST JOB *pJob = CONTAINING_RECORD(pEntry, JOB, InAll);
        if (pJob->Number > Number)
        {
            break;
        }
        IsIt = (!pJob->IsStarted && pJob->pQueue->pContext->IsSuspended) || pJob->pQueue->IsDead ||
               !WaitsFor(pRecords, Count, pJob->ContextId);
    }
    m_IsAwaited = m_IsAwaited || !IsIt;
    KeReleaseSpinLock(&m_Lock, OldIrql);
    return IsIt;
}

BOOLEAN VioGpuHwQueues::WaitIdle(ULONGLONG Deadline)
{
    ULONGLONG Now = KeQueryInterruptTime();
    LARGE_INTEGER Timeout;
    Timeout.QuadPart = Deadline > Now ? -(LONGLONG)(Deadline - Now) : 0;
    return KeWaitForSingleObject(&m_Idle, Executive, KernelMode, FALSE, &Timeout) == STATUS_SUCCESS;
}

void VioGpuHwQueues::Reset(void)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    UINT Started = m_StartedCount;
    UINT Waiting = m_WaitingCount;
    m_IsReset = TRUE;
    DropAll();
    Changed();
    KeReleaseSpinLock(&m_Lock, OldIrql);
    // Nothing goes to the host after this.
    KeAcquireGuardedMutex(&m_Giving);
    KeReleaseGuardedMutex(&m_Giving);
    DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s %u started, %u not started\n", __FUNCTION__, Started, Waiting));
}

void VioGpuHwQueues::Restart(void)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    m_IsReset = FALSE;
    m_IsHeld = FALSE;
    // The jobs that are left have a whole delay again.
    m_LastEnd = KeQueryPerformanceCounter(NULL).QuadPart;
    m_IsTimeoutTold = FALSE;
    if (!IsListEmpty(&m_Queues))
    {
        TellFences();
        for (LIST_ENTRY *pEntry = m_Queues.Flink; pEntry != &m_Queues; pEntry = pEntry->Flink)
        {
            TellSuspended(CONTAINING_RECORD(pEntry, VIOGPU_HW_QUEUE, Entry)->pContext);
        }
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
}

// Nothing has ended for the whole delay, and two programs at least have waited for all of it. A single one may take its
// time: it keeps nobody from going on.
BOOLEAN VioGpuHwQueues::IsStuck(void) const
{
    LONGLONG Since = KeQueryPerformanceCounter(NULL).QuadPart - m_Delay;
    if (m_LastEnd > Since)
    {
        return FALSE;
    }
    CONST VIOGPU3D_DEVICE *pFirst = NULL;
    for (LIST_ENTRY *pEntry = m_Jobs.Flink; pEntry != &m_Jobs; pEntry = pEntry->Flink)
    {
        CONST JOB *pJob = CONTAINING_RECORD(pEntry, JOB, InAll);
        if (!pJob->IsStarted || !pJob->IsForGpu || pJob->pQueue->IsDead || pJob->BeginTime.QuadPart > Since)
        {
            continue;
        }
        CONST VIOGPU3D_DEVICE *pDevice = pJob->pQueue->pContext->pDevice;
        if (pFirst != NULL && pFirst != pDevice)
        {
            return TRUE;
        }
        pFirst = pDevice;
    }
    return FALSE;
}

void VioGpuHwQueues::CheckProgress(void)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    BOOLEAN IsNews = !m_IsTimeoutTold && !m_IsHeld && !m_IsReset && IsStuck();
    if (IsNews)
    {
        m_IsTimeoutTold = TRUE;
        DXGKARGCB_NOTIFY_INTERRUPT_DATA Data = {};
        Data.InterruptType = DXGK_INTERRUPT_GPU_ENGINE_TIMEOUT;
        Data.GpuEngineTimeout.NodeOrdinal = m_Node;
        Notify(&Data);
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    if (IsNews)
    {
        DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s node %u is stuck\n", __FUNCTION__, m_Node));
    }
}

// The host does not tell which context holds its GPU. What is known is the order of things. The last job that ended
// tells when the GPU still worked for everybody: the one that holds it since then is one of those that had a job there
// at that time, or the first one to come after. Those that came later only wait. Among them it is the one that has gone
// the longest without an end: the GPU worked for the others until then. This may be wrong, as when two programs went on
// together until then. The engine is still stuck in that case, and the next one is found after another delay.
VIOGPU_HW_CONTEXT *VioGpuHwQueues::FindCulprit(void)
{
    VIOGPU_HW_CONTEXT *pFound = NULL;
    VIOGPU_HW_CONTEXT *pNext = NULL;
    LONGLONG NextBegin = 0;
    for (LIST_ENTRY *pEntry = m_Jobs.Flink; pEntry != &m_Jobs; pEntry = pEntry->Flink)
    {
        CONST JOB *pJob = CONTAINING_RECORD(pEntry, JOB, InAll);
        VIOGPU_HW_CONTEXT *pContext = pJob->pQueue->pContext;
        if (!pJob->IsStarted || !pJob->IsForGpu || pJob->pQueue->IsDead)
        {
            continue;
        }
        if (pJob->BeginTime.QuadPart <= m_LastEnd)
        {
            pFound = pFound == NULL || pContext->LastEnd < pFound->LastEnd ? pContext : pFound;
        }
        else if (pNext == NULL || pJob->BeginTime.QuadPart < NextBegin)
        {
            // It is no other one when this context had a job there before.
            BOOLEAN IsNew = TRUE;
            for (LIST_ENTRY *pOther = m_Jobs.Flink; pOther != pEntry && IsNew; pOther = pOther->Flink)
            {
                CONST JOB *pBefore = CONTAINING_RECORD(pOther, JOB, InAll);
                IsNew = !pBefore->IsStarted || !pBefore->IsForGpu || pBefore->pQueue->pContext != pContext ||
                        pBefore->BeginTime.QuadPart > m_LastEnd;
            }
            if (IsNew)
            {
                pNext = pContext;
                NextBegin = pJob->BeginTime.QuadPart;
            }
        }
    }
    return pFound == NULL || (pNext != NULL && pNext->LastEnd < pFound->LastEnd) ? pNext : pFound;
}

// The contexts of Windows that one program has on this engine, at most.
#define VIOGPU_LOST_CONTEXTS 32
NTSTATUS VioGpuHwQueues::ResetEngine(void)
{
    HANDLE Lost[VIOGPU_LOST_CONTEXTS];
    UINT Count = 0;
    UINT ContextId = 0;
    LONG Epoch = 0;
    NTSTATUS Status = STATUS_UNSUCCESSFUL;
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    CONST VIOGPU_HW_CONTEXT *pCulprit = FindCulprit();
    if (pCulprit != NULL)
    {
        // It goes first. All the contexts of its device are lost with it: the host has one for them.
        CONST VIOGPU3D_DEVICE *pDevice = pCulprit->pDevice;
        ContextId = pDevice->ContextId;
        Epoch = pDevice->Epoch;
        Lost[Count++] = pCulprit->hRuntime;
        Status = STATUS_SUCCESS;
        for (LIST_ENTRY *pEntry = m_Queues.Flink; pEntry != &m_Queues; pEntry = pEntry->Flink)
        {
            CONST VIOGPU_HW_CONTEXT *pContext = CONTAINING_RECORD(pEntry, VIOGPU_HW_QUEUE, Entry)->pContext;
            BOOLEAN IsNew = pContext->pDevice == pDevice && pContext->hRuntime != NULL;
            for (UINT i = 0; i < Count && IsNew; i++)
            {
                IsNew = Lost[i] != pContext->hRuntime;
            }
            if (IsNew && Count == VIOGPU_LOST_CONTEXTS)
            {
                Status = STATUS_UNSUCCESSFUL;
                break;
            }
            if (IsNew)
            {
                Lost[Count++] = pContext->hRuntime;
            }
        }
        if (NT_SUCCESS(Status))
        {
            for (LIST_ENTRY *pEntry = m_Queues.Flink; pEntry != &m_Queues; pEntry = pEntry->Flink)
            {
                VIOGPU_HW_QUEUE *pQueue = CONTAINING_RECORD(pEntry, VIOGPU_HW_QUEUE, Entry);
                if (pQueue->pContext->pDevice == pDevice)
                {
                    DropQueue(pQueue);
                }
            }
            TellFences();
            // Windows takes none of the contexts as running any more. Those of the other programs still do, and the
            // memory does not move under them: the engine that moves it waits for their jobs (IsOver).
            for (LIST_ENTRY *pEntry = m_Queues.Flink; pEntry != &m_Queues; pEntry = pEntry->Flink)
            {
                TellSuspended(CONTAINING_RECORD(pEntry, VIOGPU_HW_QUEUE, Entry)->pContext, TRUE);
            }
            m_IsHeld = TRUE;
            Changed();
        }
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    DbgPrint(TRACE_LEVEL_ERROR,
             ("3D: %s context %u, %u contexts of Windows, status 0x%X\n", __FUNCTION__, ContextId, Count, Status));
    if (!NT_SUCCESS(Status))
    {
        return Status;
    }

    // Nothing of it goes to the host after this.
    KeAcquireGuardedMutex(&m_Giving);
    KeReleaseGuardedMutex(&m_Giving);
    m_pAdapter->GetHost3D()->StopContext(ContextId, Epoch);
    // They last until this returns: Windows destroys none while it resets their engine.
    PDXGKRNL_INTERFACE pInterface = m_pAdapter->GetDxgkInterface();
    for (UINT i = 0; i < Count; i++)
    {
        DXGKARGCB_INVALIDATEHWCONTEXT Invalidate = {};
        Invalidate.hAdapter = pInterface->DeviceHandle;
        Invalidate.hHwContext = Lost[i];
        Invalidate.Flags.CollateralDamage = i != 0;
        NTSTATUS Told = pInterface->DxgkCbInvalidateHwContext(&Invalidate);
        if (!NT_SUCCESS(Told))
        {
            DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s context %p, status 0x%X\n", __FUNCTION__, Lost[i], Told));
        }
    }
    return STATUS_SUCCESS;
}

void VioGpuHwQueues::ResumeEngine(void)
{
    Restart();
}

// With Anyway, even while its jobs run.
void VioGpuHwQueues::TellSuspended(_Inout_ VIOGPU_HW_CONTEXT *pContext, BOOLEAN Anyway)
{
    if (!pContext->IsAwaited || (pContext->Started != 0 && !Anyway) || pContext->hRuntime == NULL || m_IsHeld)
    {
        return;
    }
    pContext->IsAwaited = FALSE;
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data = {};
    Data.InterruptType = DXGK_INTERRUPT_SUSPEND_CONTEXT_COMPLETED;
    Data.SuspendContextCompleted.hContext = pContext->hRuntime;
    Data.SuspendContextCompleted.ContextSuspendFence = pContext->SuspendFence;
    Notify(&Data);
}

// What is not told while the engine is held is at ResumeEngine: one interrupt stands for all the fences.
void VioGpuHwQueues::TellFences(void)
{
    if (m_IsHeld)
    {
        return;
    }
    // The values first: Windows compares them when it handles the interrupt.
    KeMemoryBarrier();
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data = {};
    Data.InterruptType = DXGK_INTERRUPT_MONITORED_FENCE_SIGNALED;
    Data.MonitoredFenceSignaled.NodeOrdinal = m_Node;
    Notify(&Data);
}

// The host did not run it: its device is lost, and the engine goes on. As VioGpuEngine::NotifyAtInterruptLevel does.
// While the engine is held, its program learns it from the host at its next submission.
void VioGpuHwQueues::TellFault(_In_ CONST JOB *pJob)
{
    if (m_IsHeld)
    {
        return;
    }
    DXGKARGCB_NOTIFY_INTERRUPT_DATA Data = {};
    Data.InterruptType = DXGK_INTERRUPT_HWQUEUE_PAGE_FAULTED;
    Data.HwQueuePageFaulted.FaultedFenceId = pJob->Value;
    Data.HwQueuePageFaulted.FaultedVirtualAddress = D3DGPU_NULL;
    Data.HwQueuePageFaulted.FaultedPrimitiveAPISequenceNumber = DXGK_PRIMITIVE_API_SEQUENCE_NUMBER_UNKNOWN;
    Data.HwQueuePageFaulted.FaultedHwQueue = pJob->pQueue->hRuntime;
    Data.HwQueuePageFaulted.NodeOrdinal = m_Node;
    Data.HwQueuePageFaulted.FaultedPipelineStage = DXGK_RENDER_PIPELINE_STAGE_UNKNOWN;
    Data.HwQueuePageFaulted.FaultedBindTableEntry = DXGK_BIND_TABLE_ENTRY_UNKNOWN;
    Data.HwQueuePageFaulted.FaultErrorCode.IsDeviceSpecificCodeReservedBit = 1;
    Data.HwQueuePageFaulted.FaultErrorCode.DeviceSpecificCode = (UINT)pJob->HostStatus & MAXLONG;
    Notify(&Data);
}

// dxgkrnl takes DxgkCbNotifyInterrupt at the interrupt level of the message it was told about only.
void VioGpuHwQueues::Notify(_In_ DXGKARGCB_NOTIFY_INTERRUPT_DATA *pData)
{
    PDXGKRNL_INTERFACE pDxgkInterface = m_pAdapter->GetDxgkInterface();
    NOTIFICATION Notification = {this, pData};
    BOOLEAN Ret = FALSE;
    NTSTATUS Status = pDxgkInterface->DxgkCbSynchronizeExecution(pDxgkInterface->DeviceHandle,
                                                                 NotifyAtInterruptLevel,
                                                                 &Notification,
                                                                 m_pAdapter->GetNotifyMessage(),
                                                                 &Ret);
    if (!NT_SUCCESS(Status))
    {
        DbgPrint(TRACE_LEVEL_FATAL,
                 ("3D: %s interrupt type %d, status 0x%X\n", __FUNCTION__, pData->InterruptType, Status));
    }
}

BOOLEAN VioGpuHwQueues::NotifyAtInterruptLevel(_In_opt_ PVOID Context)
{
    // What Notify gave.
    _Analysis_assume_(Context != NULL);
    CONST NOTIFICATION *pNotification = reinterpret_cast<CONST NOTIFICATION *>(Context);
    PDXGKRNL_INTERFACE pDxgkInterface = pNotification->pThis->m_pAdapter->GetDxgkInterface();
    pDxgkInterface->DxgkCbNotifyInterrupt(pDxgkInterface->DeviceHandle, pNotification->pData);
    pDxgkInterface->DxgkCbQueueDpc(pDxgkInterface->DeviceHandle);
    return TRUE;
}

void VioGpuHwQueues::SetLog(_In_opt_ DXGK_SCHEDULING_LOG_BUFFER *pLog, UINT Count)
{
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    m_pLog = Count != 0 ? pLog : NULL;
    m_LogCount = Count;
    m_LogNext.QuadPart = 0;
    if (m_pLog != NULL)
    {
        m_pLog->Header.AtomicWraparoundAndEntryIndex.QuadPart = 0;
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
}

// A job of the context has ended. The host does not say when it works for which one, and Windows adds up what it reads
// here: the time since the last job that ended goes to this one, so that jobs that run together are not counted twice.
void VioGpuHwQueues::Log(_In_ CONST VIOGPU_HW_CONTEXT *pContext)
{
    // The clock of DxgkDdiCalibrateGpuClock.
    ULONGLONG Now = (ULONGLONG)KeQueryPerformanceCounter(NULL).QuadPart;
    if (m_pLog != NULL && pContext->hRuntime != NULL)
    {
        WriteLog(m_BusySince, pContext, DXGK_SCHEDULING_LOG_CONTEXT_STATE_RUNNING);
        WriteLog(Now, pContext, DXGK_SCHEDULING_LOG_CONTEXT_STATE_IDLE);
    }
    m_BusySince = Now;
}

// DXGK_INTERRUPT_SCHEDULING_LOG_INTERRUPT is not raised at the entry Windows names: it makes another log for traces
// only, and reads the time at each fence, long before the log goes round.
void VioGpuHwQueues::WriteLog(ULONGLONG Time,
                              _In_ CONST VIOGPU_HW_CONTEXT *pContext,
                              DXGK_SCHEDULING_LOG_CONTEXT_STATE State)
{
    DXGK_SCHEDULING_LOG_ENTRY *pEntry = &m_pLog->Entries[m_LogNext.LowPart];
    pEntry->GpuTimeStamp = Time;
    pEntry->OperationType = DXGK_SCHEDULING_LOG_OPERATION_CONTEXT_STATE_CHANGE;
    pEntry->ReservedOperationTypeBits = 0;
    pEntry->ContextStateChange.hKmdContext = pContext->pContext;
    pEntry->ContextStateChange.newContextState = State;
    if (++m_LogNext.LowPart == m_LogCount)
    {
        m_LogNext.LowPart = 0;
        m_LogNext.HighPart++;
    }
    // The entry first.
    InterlockedExchange64((volatile LONG64 *)&m_pLog->Header.AtomicWraparoundAndEntryIndex.QuadPart,
                          (LONG64)m_LogNext.QuadPart);
}

#pragma code_seg(pop)
