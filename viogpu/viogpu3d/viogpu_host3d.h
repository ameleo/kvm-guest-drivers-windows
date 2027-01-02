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
#include "viogpu.h"
#include "viogpu_idr.h"
#include "viogpu_queue.h"
#include "viogpu_component.h"
#include "viogpu_paging.h"

class VioGpuAdapter;
struct VIOGPU3D_DEVICE;

struct VIOGPU_MEMORY;
struct VIOGPU_OPEN_ALLOCATION;

// The segments of Windows for the memory of the card, and their sizes.
//
// Two are parts of the shared memory, which the processor sees: what the programs look at, from the start of it, then
// the images for the screen, which the documentation wants there too (D3DDDI_ALLOCATIONINFO2::Flags.Primary). They are
// apart because of a sleep. The programs still run while it takes the shared memory away, so that Windows has to save
// what they write to. None writes to an image for the screen with the processor: the host keeps those, as it keeps the
// third, which the processor does not see.
#define VIOGPU_SEGMENT_SHARED 2
#define VIOGPU_SEGMENT_CARD   3
#define VIOGPU_SEGMENT_SCREEN 4
// An aperture segment that holds nothing. From WDDM 3.0 on, Windows refuses an allocation that a program may lock when
// it supports no aperture segment. The documentation asks for it only for memory that the processor does not see. The
// reason is to have a place for it in the memory of the guest. But the host does not read that memory, and Windows
// would put pictures there as soon as the shared memory is full. So they support this segment, whose CommitLimit lets
// Windows place nothing in it: it goes on with the others, as before. The documentation speaks of a single aperture
// segment, and Windows 11 24H2 takes several.
#define VIOGPU_SEGMENT_NONE   5
#define VIOGPU_SEGMENTS       VIOGPU_SEGMENT_NONE
struct VIOGPU_SEGMENT_SIZES
{
    ULONGLONG Shared;
    ULONGLONG Screen;
    ULONGLONG Card;
};

// VioGpuHost3D::OpenRows.
struct VIOGPU_ROWS
{
    // The first pixel of the first row.
    CONST UCHAR *pPixels;
    PVOID pMapped;
    SIZE_T MappedSize;
};

// What the host has for 3D: the protocols it speaks, each a capset with an id, as vDRM (6), virgl (1 and 2) or Venus
// (4). The driver gives the list to the programs as the host gave it, and knows none of them: the user-mode driver of a
// protocol looks for its own.
//
// And the memory it shares with the guest, a window in a BAR of the device, where the host puts what the programs look
// at, each at the place that Windows gives it: it is a segment for Windows, which also shows it to the programs.
//
// A component of its adapter: the list is read each time the device opens, as the host may not be the same after a
// sleep, unless the device was kept as it was (Keep).
//
// After the viogpu3d of Max (max8rr8), https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943, and
// utmapp/viogpu-wddm.
class VioGpuHost3D : public VioGpuComponent
{
  public:
    void Init(_In_ VioGpuAdapter *pAdapter);
    NTSTATUS Start(void) override;
    void Stop(void) override;
    void Open(void) override;
    void Close(void) override;

    // Contexts and blob resources, which every protocol needs, were negotiated.
    BOOLEAN Has3D(void) const;
    // A bit for each protocol, 1 << its capset id.
    ULONGLONG GetCapsets(void) const
    {
        return (ULONGLONG)m_Capsets;
    }

    // Where the processor sees the shared memory, and its size, 0 when the device has none. They stay the same while
    // the adapter exists.
    PHYSICAL_ADDRESS GetSharedAddress(void) const
    {
        return m_SharedAddress;
    }
    ULONGLONG GetSharedSize(void) const
    {
        return m_SharedSize;
    }
    void GetSegmentSizes(_Out_ VIOGPU_SEGMENT_SIZES *pSizes) const;
    // Where a place in a segment is in the shared memory, -1 for another segment.
    LONGLONG GetPlace(UINT Segment, ULONGLONG Offset) const;
    // Windows has put the memory at this place of the shared memory, or taken it away (-1).
    void MoveTo(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Place);
    // Copies a part of such memory, whose place is Place for the time of the copy, to or from the pages of the guest
    // that stand for it while it is not there. What came back from the guest stays at its place until Windows tells it
    // (MoveTo): the programs may already look there.
    void Transfer(_Inout_ VIOGPU_MEMORY *pMemory,
                  LONGLONG Place,
                  ULONGLONG Offset,
                  ULONGLONG Size,
                  BOOLEAN ToGuest,
                  _In_reads_(PageCount) CONST PFN_NUMBER *pPages,
                  UINT PageCount);
    // Shows Count rows of an image of a program to the processor, from First, while Windows has it in the shared
    // memory. It stays there until CloseRows, which follows each success. The lock of the memory is held until then.
    _When_(return >= 0, _IRQL_raises_(APC_LEVEL) _IRQL_saves_global_(OldIrql, pMemory))
    _When_(return >= 0, _At_(pRows->pPixels, _Post_notnull_))
    NTSTATUS OpenRows(_Inout_ VIOGPU_MEMORY *pMemory, UINT First, UINT Count, _Out_ VIOGPU_ROWS *pRows);
    _IRQL_requires_(APC_LEVEL) _IRQL_restores_global_(OldIrql, pMemory)
    void CloseRows(_Inout_ VIOGPU_MEMORY *pMemory, _In_ CONST VIOGPU_ROWS *pRows);
    VioGpuPagingSpace *GetPagingSpace(void)
    {
        return &m_PagingSpace;
    }
    // The device keeps its state in D3, as No_Soft_Reset in its PCI power management capability says: what the host
    // has is still there after a sleep. Else going to D0 resets it.
    BOOLEAN KeepsStateInD3(void) const
    {
        return m_KeepsStateInD3;
    }
    // What was made on the host at this epoch is still there.
    BOOLEAN IsThere(LONG Epoch) const
    {
        return Epoch == m_Epoch;
    }
    // The next Close, and the Open after it, leave everything as it is: the device is not reset between them.
    void Keep(void)
    {
        m_Kept = TRUE;
    }
    // The host has lost everything, or is about to.
    void Forget(void);

    // The escapes of the user-mode drivers. STATUS_NOT_SUPPORTED for one that is not theirs.
    NTSTATUS Escape(_In_ CONST DXGKARG_ESCAPE *pEscape);
    // Ends the context a device has on the host, if it has one.
    void DestroyContext(_Inout_ VIOGPU3D_DEVICE *pDevice);

    // Has the host stop what a context runs, or what each one does, when its program told how. It does not wait for it:
    // how long it takes depends on the work.
    void StopContext(UINT ContextId, LONG Epoch);
    void StopContexts(void);

    // Gives the host commands of a program for a context of this epoch, on one of its rings, or on none when Ring is
    // negative. Done runs once the host has finished them, at DISPATCH_LEVEL or below, and never when this fails.
    NTSTATUS Submit(UINT ContextId,
                    LONG Epoch,
                    INT Ring,
                    _In_reads_bytes_(Size) CONST VOID *pCommands,
                    UINT Size,
                    PVIOGPU_COMPLETE Done,
                    _In_ VOID *pDoneContext);

    // The memory of the programs. Creates it in the context of a device, after CommandSize bytes of commands of the
    // program, if any, which the host runs in that context.
    NTSTATUS CreateMemory(_Inout_ VIOGPU3D_DEVICE *pDevice,
                          _Inout_ VIOGPU_MEMORY *pMemory,
                          _In_reads_bytes_(CommandSize) CONST UCHAR *pCommands,
                          UINT CommandSize);
    void DestroyMemory(_Inout_ VIOGPU_MEMORY *pMemory);
    // The contexts that have it, and how many, VIOGPU_ALL_USERS for more than VIOGPU_RECORD_USERS.
    UINT GetUsers(_Inout_ VIOGPU_MEMORY *pMemory, _Out_writes_(VIOGPU_RECORD_USERS) UINT *pUsers);
    // Lets the context of a device use it, or no longer. FALSE when there was nothing to tell the host.
    BOOLEAN AttachMemory(_Inout_ VIOGPU3D_DEVICE *pDevice, _In_ CONST VIOGPU_MEMORY *pMemory, BOOLEAN Attach);

  private:
    void ReadCapabilities(void);
    void UseSharedMemory(_In_ CONST struct VIRTIO_SHARED_MEMORY_CAP *pCap);
    BOOLEAN HasCapset(UINT Id) const
    {
        return Id != 0 && Id <= VIRTIO_GPU_MAX_CAPSET_ID && (GetCapsets() & (1ULL << Id)) != 0;
    }
    NTSTATUS GetCapset(_In_ CONST VIOGPU_CAPSET_REQ *pRequest);
    NTSTATUS CreateContext(_Inout_ VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_CTX_INIT_REQ *pRequest);
    NTSTATUS SetStopCommands(_Inout_ VIOGPU3D_DEVICE *pDevice,
                             _In_ CONST VIOGPU_STOP_COMMANDS_REQ *pRequest,
                             UINT Size);
    void Stop(_Inout_ VIOGPU3D_DEVICE *pDevice);
    NTSTATUS SetCardSize(_In_ CONST VIOGPU_CARD_SIZE_REQ *pRequest);
    NTSTATUS QueryMemory(_In_ CONST VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_RES_INFO_REQ *pRequest);
    VIOGPU_OPEN_ALLOCATION *AcquireOpen(_In_ CONST VIOGPU3D_DEVICE *pDevice,
                                        D3DKMT_HANDLE Handle,
                                        _Out_ DXGKARGCB_RELEASEHANDLEDATA *pRelease);
    void ReleaseOpen(_In_ CONST DXGKARGCB_RELEASEHANDLEDATA *pRelease);
    NTSTATUS MoveToLocked(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Place);
    BOOLEAN EndArrival(_In_opt_ CONST VIOGPU_MEMORY *pMemory);
    static MEMORY_CACHING_TYPE CacheOf(ULONG Info);

    struct CAPSET
    {
        ULONG MaxVersion;
        ULONG MaxSize;
    };

    VioGpuAdapter *m_pAdapter;
    // Of the protocols in m_Capsets, which is set last.
    CAPSET m_Infos[VIRTIO_GPU_MAX_CAPSET_ID + 1];
    volatile LONG64 m_Capsets;
    PHYSICAL_ADDRESS m_SharedAddress;
    ULONGLONG m_SharedSize;
    BOOLEAN m_KeepsStateInD3;
    BOOLEAN m_Kept;
    VioGpuPagingSpace m_PagingSpace;
    // Changes when the device closes: the host then forgets every context, so one of another epoch is gone.
    volatile LONG m_Epoch;
    VioGpuIdr m_ContextIds;
    // VIOGPU_SET_CARD_SIZE came.
    volatile LONG m_HasCardSize;
    // The devices with a context (VIOGPU3D_DEVICE::Entry). Taken after the lock of a device.
    FAST_MUTEX m_ContextsLock;
    LIST_ENTRY m_Contexts;
    // The memory that Transfer has left at its place, and that Windows has not told to be there yet, NULL for none. The
    // lock is taken before the one of a memory.
    FAST_MUTEX m_ArrivingLock;
    VIOGPU_MEMORY *m_pArriving;
};
