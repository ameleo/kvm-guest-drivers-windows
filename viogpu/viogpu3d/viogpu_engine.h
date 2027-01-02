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

#pragma once
#include "helper.h"
#include "viogpu_component.h"
#include "viogpu_hwqueue.h"

class VioGpuAdapter;
class VioGpuAllocation;
struct VIOGPU3D_DEVICE;
struct _VIOGPU_COMMAND_HDR;

// The engines that Windows knows, by number (DXGK_DRIVERCAPS::GpuEngineTopology): the one of the programs, and the one
// that moves the memory (DXGK_PHYSICALADAPTERCAPS::PagingNodeIndex). These two are a VioGpuEngine each. The user-mode
// drivers know the next ones by number (VIOGPU_HW_QUEUE_NODE).
#define VIOGPU_NODE_3D     0
#define VIOGPU_NODE_PAGING 1
#define VIOGPU_ENGINES     2

// What is in a DMA buffer: commands one after the other, each with this in front. Another kind of work, as the one of a
// 3D protocol, is another type, which VioGpuEngine::Execute runs.
enum VIOGPU_COMMAND_TYPE
{
    VIOGPU_COMMAND_COPY = 1,
    // What a paging buffer asks for, a VIOGPU_MEMORY_COMMAND each.
    VIOGPU_COMMAND_MAP = 2,       // the allocation has these pages, at Address of the aperture segment
    VIOGPU_COMMAND_UNMAP = 3,     // it has none any more
    VIOGPU_COMMAND_RESIDENCY = 4, // it is at Place of the shared memory, or nowhere (-1)
    VIOGPU_COMMAND_TRANSFER = 5,  // Size bytes at Address in it go to its pages, or come from them
};

struct VIOGPU_COMMAND
{
    UINT Type;
    // Of the whole command, this included.
    UINT Size;
};

// Copies rectangles from a surface, or an image of a program, to a surface of the same pixels. DxgkDdiPresent has
// checked them against both.
struct VIOGPU_COPY_COMMAND
{
    VIOGPU_COMMAND Header;
    VioGpuAllocation *pSource;
    VioGpuAllocation *pDestination;
    // From a place in the destination to the one in the source.
    INT OffsetX;
    INT OffsetY;
    UINT RectCount;
    RECT Rects[ANYSIZE_ARRAY];
};

// Runs in its turn: what Windows submitted before has ended, and nothing after has started. It holds a reference on the
// allocation (VioGpuEngine::AddPending), and owns the MDL (VioGpuAllocation::DescribePages).
struct VIOGPU_MEMORY_COMMAND
{
    VIOGPU_COMMAND Header;
    VioGpuAllocation *pAllocation;
    LONGLONG Address;
    LONGLONG Place;
    ULONGLONG Size;
    PMDL pOwnMdl;
    BOOLEAN ToGuest;
    // For a copy, the numbers of the pages of the guest. Fewer than Size takes when its two ends are not known.
    UINT PageCount;
    PFN_NUMBER Pages[ANYSIZE_ARRAY];
};

// The private data of a DMA buffer, a record for each call that wrote to it: a submission gives the address of the
// private data, but not one of the buffer that the processor can use. A record is good for one submission.
//
// It holds an address of the kernel, so only what the driver wrote has records: paging buffers, the contexts of Windows
// itself, and the presents. A program writes the private data of its own submissions (DXGKARG_SUBMITCOMMANDVIRTUAL).
#define VIOGPU_DMA_RECORD_MAGIC 0x414D4456 // 'VDMA'
#define VIOGPU_DMA_RECORDS      16
#define VIOGPU_RECORD_USERS     8
#define VIOGPU_ALL_USERS        MAXUINT
struct VIOGPU_DMA_RECORD
{
    UINT Magic;
    UINT Size;
    VOID *pCommands;
    // Runs while the host still runs what came before: what is given a place, and filled, is in use by nobody yet.
    BOOLEAN NeedsNoWait;
    // Otherwise, of the hardware queues, it waits for these contexts of the host only, the ones that have the memory: a
    // program that holds the GPU does not keep the memory of the others from moving. VIOGPU_ALL_USERS for too many.
    UINT UserCount;
    UINT Users[VIOGPU_RECORD_USERS];
};

// An engine of the adapter: a thread that starts the DMA buffers Windows submits in order, and tells Windows when each
// has ended, in the same order. Those of the programs carry commands for the host, which runs them in the context of
// their device: the thread gives them to the host as they come, and several may run at a time. Those of Windows copy
// surfaces in the memory of the guest, and its paging buffers move memory: the thread does it itself, once all that
// came before has ended, but for what nobody uses yet (VIOGPU_DMA_RECORD::NeedsNoWait).
//
// There are two, so that the programs go on while memory moves. Windows keeps a program from running before its memory
// is there ("Residency overview"). That it waits for the programs to be done with memory before it takes it away is not
// documented: the engine that moves the memory waits for all that the other, and the hardware queues, were given before
// (JOB::Barrier).
//
// The order of the ends is not documented. Each is told as the latest one (DXGKARGCB_NOTIFY_INTERRUPT_DATA), so none is
// told before an earlier one.
//
// A component of its adapter. The thread lives from Start to Stop, and ends with nothing left in the queue.
//
// After the VioGpuCommander of the viogpu3d of Max (max8rr8),
// https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943, and utmapp/viogpu-wddm.
class VioGpuEngine : public VioGpuComponent
{
  public:
    void Init(_In_ VioGpuAdapter *pAdapter);
    NTSTATUS Start(void) override;
    void Stop(void) override;

    // At DISPATCH_LEVEL or below. pRecords, which may be NULL, are those of a context of Windows, Size bytes at most.
    void Submit(UINT Fence,
                UINT NodeOrdinal,
                UINT EngineOrdinal,
                _Inout_updates_bytes_opt_(Size) VIOGPU_DMA_RECORD *pRecords,
                UINT Size);
    // The same for the private data of a program (VIOGPU_DMA_PRIVATE), which is checked and copied. When it is refused,
    // with the one error DxgkDdiSubmitCommandVirtual may return, the fence still counts as completed in its turn.
    NTSTATUS SubmitProgram(_In_ CONST VIOGPU3D_DEVICE *pDevice, _In_ CONST DXGKARG_SUBMITCOMMANDVIRTUAL *pSubmit);
    // The commands in the private data of a program, NULL when it is malformed.
    static CONST _VIOGPU_COMMAND_HDR *GetCommand(_In_reads_bytes_opt_(Size) CONST VOID *pPrivateData, UINT Size);
    void Preempt(_In_ CONST DXGKARG_PREEMPTCOMMAND *pPreemptCommand);
    // What a job waits for has changed. At DISPATCH_LEVEL or below.
    void Wake(void)
    {
        KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    }
    UINT GetLastCompletedFence(void) const
    {
        return (UINT)m_LastCompletedFence;
    }
    // The jobs that were queued since the start, and those that are over.
    LONG64 GetQueuedCount(void) const
    {
        return m_Queued;
    }
    LONG64 GetOverCount(void) const
    {
        return m_Over;
    }
    // FALSE when there is still work at Deadline, interrupt time in 100 ns units. At PASSIVE_LEVEL.
    BOOLEAN WaitIdle(ULONGLONG Deadline);
    // Drops what is queued and what the host runs, and returns once the thread touches no surface. Windows still counts
    // on what the paging buffers said of the places of its memory, so that is done. At PASSIVE_LEVEL.
    //
    // From then until Restart, Windows tells what it takes away from the card, whose content it counts as lost, and
    // submits none of the paging buffers that it has made for that, which the documentation does not say. Nor should
    // the driver use the card ("Thread Synchronization and TDR"): what there is to do waits for Restart (TakeAway).
    void Reset(void);
    void Restart(void);
    BOOLEAN IsReset(void) const
    {
        return m_IsReset;
    }
    // A paging buffer names the allocation, which lasts until the command has run. Windows does not submit each buffer
    // that it has made, as when the card stops, which the documentation does not say: Stop gives back what is left.
    // These three are for the engine that moves the memory (VioGpuAdapter::GetPagingEngine).
    void AddPending(_Inout_ VioGpuAllocation *pAllocation);
    // The allocation has no place, or no pages, any more: Type is VIOGPU_COMMAND_RESIDENCY or VIOGPU_COMMAND_UNMAP.
    void TakeAway(UINT Type, _In_ VioGpuAllocation *pAllocation);

  private:
    struct JOB
    {
        LIST_ENTRY Entry;
        VioGpuEngine *pEngine;
        // DXGK_INTERRUPT_DMA_COMPLETED for a DMA buffer, which becomes DXGK_INTERRUPT_DMA_PAGE_FAULTED when the host
        // did not run it, and DXGK_INTERRUPT_DMA_PREEMPTED for a preemption, which is answered when its turn comes:
        // all that was submitted before has completed then.
        DXGK_INTERRUPT_TYPE Kind;
        UINT Fence;
        UINT NodeOrdinal;
        UINT EngineOrdinal;
        VIOGPU_DMA_RECORD Records[VIOGPU_DMA_RECORDS];
        UINT RecordCount;
        // One of them needs what came before to have ended, on the engine of the programs and in the hardware queues
        // too, up to the jobs with these numbers.
        BOOLEAN Waits;
        LONG64 Barrier;
        LONG64 HwBarriers[VIOGPU_HW_ENGINES];
        // Each job of an engine has the next number.
        LONG64 Number;
        // Reset came: nothing to report, and only what a paging buffer said of places to do.
        BOOLEAN Dropped;
        // Of a program that was told of an error: nothing to run or to report.
        BOOLEAN Refused;
        // The commands of a program, NULL for none, and where they go (VioGpuHost3D::Submit).
        UCHAR *pCommands;
        UINT CommandSize;
        UINT ContextId;
        LONG Epoch;
        INT Ring;
        // It has ended, HostStatus and EndTime being set, and waits for its turn to be told. The job lasts until both
        // the thread and the host are done with it: after a reset the host may answer late.
        volatile LONG Ended;
        NTSTATUS HostStatus;
        LARGE_INTEGER BeginTime;
        LARGE_INTEGER EndTime;
        volatile LONG References;
    };
    struct TAKEN_AWAY
    {
        LIST_ENTRY Entry;
        VIOGPU_MEMORY_COMMAND Command;
    };
    struct NOTIFICATION
    {
        VioGpuEngine *pEngine;
        CONST JOB *pJob;
    };

    JOB *NewJob(DXGK_INTERRUPT_TYPE Kind, UINT Fence, UINT NodeOrdinal, UINT EngineOrdinal);
    static void Release(_In_ JOB *pJob);
    void Queue(_In_ JOB *pJob);
    static KSTART_ROUTINE ThreadRoutine;
    void Run(void);
    // Takes the next job, unless it has to wait. NULL when there is none to start.
    JOB *Take(void);
    BOOLEAN HasToWait(_In_ CONST JOB *pJob) const;
    // The job is over: tells the engine that moves the memory, which may wait for it.
    void SetOver(_In_ CONST JOB *pJob);
    // Starts a job. It has ended already on return, unless the host runs it.
    void Execute(_In_ JOB *pJob);
    void StartOnHost(_In_ JOB *pJob);
    // Tells Windows about the jobs that have ended, up to the first one that has not. FALSE when there was none.
    BOOLEAN Retire(void);
    // Forgets what was started, when Reset ran.
    void DropStarted(void);
    static void HostDone(_In_opt_ PVOID Context, _In_ NTSTATUS Status);
    void Copy(_In_ CONST VIOGPU_COPY_COMMAND *pCopy);
    void EndPending(_Inout_ VioGpuAllocation *pAllocation);
    void DropPending(void);
    void RunMemory(_Inout_ VIOGPU_MEMORY_COMMAND *pCommand, BOOLEAN Dropped);
    void Notify(_In_ CONST JOB *pJob);
    static KSYNCHRONIZE_ROUTINE NotifyAtInterruptLevel;

    VioGpuAdapter *m_pAdapter;
    HANDLE m_hThread;
    KSPIN_LOCK m_Lock;
    // Under m_Lock: the jobs not started, and whether Reset wants those that are to be dropped.
    LIST_ENTRY m_Jobs;
    BOOLEAN m_DropStarted;
    // The number of the last job queued, and of the last one that is over. They end in order.
    volatile LONG64 m_Queued;
    volatile LONG64 m_Over;
    // The jobs started and not told to Windows yet, in order. Only the thread uses them.
    LIST_ENTRY m_Started;
    UINT m_StartedCount;
    UINT m_StartedMost;
    // There is something to do, or the thread is to end.
    KEVENT m_Work;
    // Nothing is queued or started. Changed under m_Lock.
    KEVENT m_Idle;
    volatile BOOLEAN m_Stopping;
    // From Reset to Restart, and what there is to take away then, in order. Only Windows's recovery uses them, in one
    // thread.
    volatile BOOLEAN m_IsReset;
    LIST_ENTRY m_TakenAway;
    // The allocations with commands that have not run (VioGpuAllocation::m_PendingEntry).
    FAST_MUTEX m_PendingLock;
    LIST_ENTRY m_Pending;
    volatile LONG m_LastCompletedFence;
};
