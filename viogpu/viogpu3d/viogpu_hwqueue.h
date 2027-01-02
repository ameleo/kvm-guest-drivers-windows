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

#pragma once
#include "helper.h"
#include "viogpu_component.h"
#include "viogpum.h"

// The engines with hardware queues, which follow each other from VIOGPU_HW_QUEUE_NODE on.
#define VIOGPU_HW_ENGINES (VIOGPU_VIDEO_ENCODE_NODE - VIOGPU_HW_QUEUE_NODE + 1)
C_ASSERT(VIOGPU_VIDEO_NODE == VIOGPU_HW_QUEUE_NODE + 1 && VIOGPU_HW_ENGINES == 3);

class VioGpuAdapter;
class VioGpuHwQueues;
struct VIOGPU3D_CONTEXT;
struct VIOGPU3D_DEVICE;
struct VIOGPU_DMA_RECORD;

// What the driver has for a context with hardware queues. Like a queue, it lasts as long as the host works for it,
// which may be longer than Windows keeps it. What changes, but for References, is under VioGpuHwQueues::m_Lock.
struct VIOGPU_HW_CONTEXT
{
    VioGpuHwQueues *pQueues;
    // The one that Windows gave, NULL once it has destroyed the context, and the one it was given.
    HANDLE hRuntime;
    VIOGPU3D_CONTEXT *pContext;
    CONST VIOGPU3D_DEVICE *pDevice;
    volatile LONG References;
    // The jobs that were started and have not ended.
    UINT Started;
    // While ResetEngine stops its program: what ends is not told yet.
    BOOLEAN IsLost;
    // No other job starts. Windows waits for those that were started, when it was told that there are some.
    BOOLEAN IsSuspended;
    BOOLEAN IsAwaited;
    UINT64 SuspendFence;
};

struct VIOGPU_HW_QUEUE
{
    VioGpuHwQueues *pQueues;
    LIST_ENTRY Entry;
    VIOGPU_HW_CONTEXT *pContext;
    HANDLE hRuntime;
    volatile LONG References;
    // Windows has destroyed it, and its progress fences with it.
    BOOLEAN IsDead;
    // The jobs, in order, up to the first that has not ended.
    LIST_ENTRY Jobs;
};

// The hardware queues: Windows gives each queue of a program its own, instead of one list for the whole engine, and
// does not choose the order between them. The jobs of a queue start and end in order, and none waits for the ones of
// another queue. A job has ended when its number is in the progress fence of its queue, of 64 bits, which Windows and
// the program read: there is no interrupt for each, but one that says to look.
//
// They are engines of their own, VIOGPU_HW_QUEUE_NODE and the ones for video: such an engine refuses the contexts
// without queues, so the presents and Windows itself stay on the one of the programs. Each has an object of this class.
// They are there when Windows lets the driver have them, as the user may turn them off, and unless HwQueues is 0 in the
// registry key of the adapter.
//
// The pages of the documentation on these functions do not say which are required, nor what follows, found by reading
// what Windows does:
// - the interrupts on a context or a queue name it by the handle that Windows gave, which it takes for an address;
// - the device of a submission that is refused is lost;
// - it reads how long the engine worked in the log only (DxgkDdiSetSchedulingLogBuffer);
// - it resets the engine by itself about seven seconds after none of its queues goes on any more, and at once when the
//   driver tells that the engine has timed out (DXGK_INTERRUPT_GPU_ENGINE_TIMEOUT);
// - once the reset has succeeded, it stops the computer (bugcheck 0x119) for a suspended context that the driver has
//   not told about, and for any interrupt on the engine until it has called DxgkDdiResumeHwEngine.
//
// The thread tells that, after the delay that Windows has for all its timeouts (TdrDelay): a job is stuck when it keeps
// those of the other programs from ending for that long. How long it takes itself does not count, as the GPU may work
// for the others meanwhile.
//
// A component of its adapter, with a thread, which gives the jobs to the host: Windows submits above PASSIVE_LEVEL.
class VioGpuHwQueues : public VioGpuComponent
{
  public:
    // After Init: which of these engines it is.
    void SetNode(UINT Node)
    {
        m_Node = Node;
    }
    void Init(_In_ VioGpuAdapter *pAdapter);
    NTSTATUS Start(void) override;
    void Stop(void) override;

    // Decided by Start.
    BOOLEAN IsOn(void) const
    {
        return m_IsOn;
    }

    // At PASSIVE_LEVEL. NULL without memory.
    VIOGPU_HW_CONTEXT *CreateContext(_In_ VIOGPU3D_CONTEXT *pContext, _In_ HANDLE hRuntime);
    void DestroyContext(_In_ VIOGPU_HW_CONTEXT *pContext);
    VIOGPU_HW_QUEUE *CreateQueue(_In_ VIOGPU_HW_CONTEXT *pContext, _In_ HANDLE hRuntime);
    void DestroyQueue(_In_ VIOGPU_HW_QUEUE *pQueue);
    // STATUS_PENDING when jobs of the context run: an interrupt tells when they have ended.
    NTSTATUS Suspend(_Inout_ VIOGPU_HW_CONTEXT *pContext, UINT64 Fence);
    void Resume(_Inout_ VIOGPU_HW_CONTEXT *pContext);
    // At DISPATCH_LEVEL or below. When it is refused, the fence still counts it in its turn.
    NTSTATUS Submit(_In_ CONST DXGKARG_SUBMITCOMMANDTOHWQUEUE *pSubmit);
    // Where Windows reads how long the engine worked, NULL for nowhere.
    void SetLog(_In_opt_ DXGK_SCHEDULING_LOG_BUFFER *pLog, UINT Count);

    // For the engine that moves the memory: all that was submitted up to this number, GetQueuedCount at some time, by
    // the users of the memory that these records name, has ended, or is not to start before Windows resumes its
    // context, which it does not while it takes memory away. Nobody misses what a program that has ended still writes.
    // The engine is woken when that may have changed. At DISPATCH_LEVEL or below.
    BOOLEAN IsOver(LONG64 Number, _In_reads_(Count) CONST VIOGPU_DMA_RECORD *pRecords, UINT Count);
    LONG64 GetQueuedCount(void) const
    {
        return m_Queued;
    }
    UINT GetWaitingCount(void) const
    {
        return m_WaitingCount;
    }
    UINT GetStartedCount(void) const
    {
        return m_StartedCount;
    }
    // As those of VioGpuEngine. The fences of what is dropped count it, so that nobody waits for it: the devices are
    // lost. Windows is told at Restart.
    BOOLEAN WaitIdle(ULONGLONG Deadline);
    void Reset(void);
    void Restart(void);
    // The reset of this engine alone: the program that seems to hold it is lost, and the others go on. An error when
    // there is none, or too many contexts of it: Windows then resets the adapter. At PASSIVE_LEVEL.
    NTSTATUS ResetEngine(void);
    void ResumeEngine(void);

  private:
    struct JOB
    {
        VioGpuHwQueues *pOwner;
        VIOGPU_HW_QUEUE *pQueue;
        LIST_ENTRY InQueue;   // VIOGPU_HW_QUEUE::Jobs
        LIST_ENTRY InAll;     // m_Jobs, until it ends
        LIST_ENTRY InWaiting; // m_Waiting, until it starts
        LONG64 Number;
        volatile UINT64 *pFence;
        UINT64 Value;
        // NULL for none: it ends as soon as it starts.
        UCHAR *pCommands;
        UINT CommandSize;
        UINT ContextId;
        LONG Epoch;
        INT Ring;
        // The GPU works for it: it has commands, on a ring that is for the GPU (VIOGPU_EXECBUF_RING_IDX). The others
        // end whatever the GPU does.
        BOOLEAN IsForGpu;
        BOOLEAN IsStarted;
        BOOLEAN HasEnded;
        // Reset or Stop came: the lists and the queue have forgotten it.
        BOOLEAN IsDropped;
        NTSTATUS HostStatus;
        LARGE_INTEGER BeginTime;
        // One for the lists, and one while the thread or the host has it.
        volatile LONG References;
    };
    struct NOTIFICATION
    {
        VioGpuHwQueues *pThis;
        DXGKARGCB_NOTIFY_INTERRUPT_DATA *pData;
    };

    static BOOLEAN IsAllowed(_In_ VioGpuAdapter *pAdapter);
    static KSTART_ROUTINE ThreadRoutine;
    void Run(void);
    // The next job to give to the host, with a reference, NULL for none.
    JOB *Take(void);
    static void HostDone(_In_opt_ PVOID Context, _In_ NTSTATUS Status);
    static void Release(_In_ JOB *pJob);
    static void Release(_In_ VIOGPU_HW_QUEUE *pQueue);
    static void Release(_In_ VIOGPU_HW_CONTEXT *pContext);
    // These are for the owner of m_Lock.
    void End(_In_ JOB *pJob);
    void Drop(_In_ JOB *pJob);
    void DropAll(void);
    void DropQueue(_Inout_ VIOGPU_HW_QUEUE *pQueue);
    VIOGPU_HW_CONTEXT *FindCulprit(void);
    // Whether programs have waited for each other for the whole delay.
    BOOLEAN IsStuck(void) const;
    void CheckProgress(void);
    static LONGLONG ReadDelay(void);
    void Changed(void);
    void TellSuspended(_Inout_ VIOGPU_HW_CONTEXT *pContext, BOOLEAN Anyway = FALSE);
    void TellFences(void);
    void TellFault(_In_ CONST JOB *pJob);
    void Notify(_In_ DXGKARGCB_NOTIFY_INTERRUPT_DATA *pData);
    static KSYNCHRONIZE_ROUTINE NotifyAtInterruptLevel;
    void Log(_In_ CONST VIOGPU_HW_CONTEXT *pContext);
    void WriteLog(ULONGLONG Time, _In_ CONST VIOGPU_HW_CONTEXT *pContext, DXGK_SCHEDULING_LOG_CONTEXT_STATE State);

    VioGpuAdapter *m_pAdapter;
    UINT m_Node;
    BOOLEAN m_IsOn;
    HANDLE m_hThread;
    volatile BOOLEAN m_Stopping;
    // There may be something to start, or the thread is to end.
    KEVENT m_Work;
    // The delay of Windows, in the units of the performance counter, and of the waits of the kernel.
    LONGLONG m_Delay;
    LARGE_INTEGER m_CheckPeriod;
    // Nothing is started, nor ready to. Changed under m_Lock.
    KEVENT m_Idle;
    // Held while a job is taken and given to the host: who takes it after having removed some knows that none is left.
    KGUARDED_MUTEX m_Giving;

    // All the rest is under this lock. The interrupts are raised under it, so that no context or queue goes away while
    // Windows is told about it.
    KSPIN_LOCK m_Lock;
    LIST_ENTRY m_Queues;
    // In the order of their numbers: the jobs that have not ended, and those among them that were not started.
    LIST_ENTRY m_Jobs;
    LIST_ENTRY m_Waiting;
    UINT m_WaitingCount;
    UINT m_StartedCount;
    volatile LONG64 m_Queued;
    // IsOver said no.
    BOOLEAN m_IsAwaited;
    BOOLEAN m_IsReset;
    // From ResetEngine to ResumeEngine: nothing starts, and Windows is told nothing.
    BOOLEAN m_IsHeld;
    // ResetEngine is at work: nothing starts.
    BOOLEAN m_IsResetting;
    // When a job for the GPU last ended, and whether Windows was told since then that the engine has timed out.
    LONGLONG m_LastEnd;
    BOOLEAN m_IsTimeoutTold;
    // The log, how many entries it has, and the next one, as in its header.
    DXGK_SCHEDULING_LOG_BUFFER *m_pLog;
    UINT m_LogCount;
    ULARGE_INTEGER m_LogNext;
    // While some jobs are started: what comes before is in the log.
    ULONGLONG m_BusySince;
};
