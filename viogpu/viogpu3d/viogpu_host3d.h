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

// For VIOGPU_BLOB_FLAG_BY_WINDOWS: the end of the shared memory, where Windows chooses the places.
#define SHARED_SIZE_OF_WINDOWS 0x40000000ULL
struct VIOGPU_MEMORY;
struct VIOGPU_OPEN_ALLOCATION;

// What the host has for 3D: the protocols it speaks, each a capset with an id, as vDRM (6), virgl (1 and 2) or Venus
// (4). The driver gives the list to the programs as the host gave it, and knows none of them: the user-mode driver of a
// protocol looks for its own.
//
// And the memory it shares with the guest, a window in a BAR of the device, where the host puts what the programs look
// at, each at a place the driver chooses. A program only sees the pages of its own.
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
    // The part where the driver chooses the places; Windows has the rest.
    ULONGLONG GetOwnSize(void) const
    {
        return m_SharedSize > 2 * SHARED_SIZE_OF_WINDOWS ? m_SharedSize - SHARED_SIZE_OF_WINDOWS : m_SharedSize;
    }
    // Windows has put the memory there, in its part, or taken it away (-1).
    void MoveTo(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Offset);
    // Copies a part of such memory to or from the pages of the guest that stand for it while it is not there.
    void Transfer(_Inout_ VIOGPU_MEMORY *pMemory,
                  ULONGLONG Offset,
                  ULONGLONG Size,
                  BOOLEAN ToGuest,
                  _In_reads_(PageCount) CONST PFN_NUMBER *pPages,
                  UINT PageCount);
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
    // Lets the context of a device use it, or no longer. FALSE when there was nothing to tell the host.
    BOOLEAN AttachMemory(_Inout_ VIOGPU3D_DEVICE *pDevice, _In_ CONST VIOGPU_MEMORY *pMemory, BOOLEAN Attach);
    // Shows the memory to the program that calls, for one of its devices, and undoes that once, or all of it.
    NTSTATUS MapMemory(_Inout_ VIOGPU_OPEN_ALLOCATION *pOpen);
    void UnmapMemory(_Inout_ VIOGPU_OPEN_ALLOCATION *pOpen, BOOLEAN All);
    // Only takes it from the program: for when the adapter is gone. TRUE when the program saw it.
    static BOOLEAN CloseWindow(_Inout_ VIOGPU_OPEN_ALLOCATION *pOpen);

  private:
    VioGpuPagingSpace m_PagingSpace;
    void ReadCapabilities(void);
    void UseSharedMemory(_In_ CONST struct VIRTIO_SHARED_MEMORY_CAP *pCap);
    BOOLEAN HasCapset(UINT Id) const
    {
        return Id != 0 && Id <= VIRTIO_GPU_MAX_CAPSET_ID && (GetCapsets() & (1ULL << Id)) != 0;
    }
    NTSTATUS GetCapset(_In_ CONST VIOGPU_CAPSET_REQ *pRequest);
    NTSTATUS CreateContext(_Inout_ VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_CTX_INIT_REQ *pRequest);
    NTSTATUS QueryMemory(_In_ VIOGPU3D_DEVICE *pDevice, _Inout_ VIOGPU_RES_INFO_REQ *pRequest, BOOLEAN Map);
    NTSTATUS ReleaseWindow(_In_ VIOGPU3D_DEVICE *pDevice, _In_ CONST VIOGPU_RES_RELEASE_REQ *pRequest);
    VIOGPU_OPEN_ALLOCATION *AcquireOpen(_In_ CONST VIOGPU3D_DEVICE *pDevice,
                                        D3DKMT_HANDLE Handle,
                                        _Out_ DXGKARGCB_RELEASEHANDLEDATA *pRelease);
    void ReleaseOpen(_In_ CONST DXGKARGCB_RELEASEHANDLEDATA *pRelease);
    NTSTATUS Place(_Inout_ VIOGPU_MEMORY *pMemory);
    void Unplace(_Inout_ VIOGPU_MEMORY *pMemory);
    void MoveToLocked(_Inout_ VIOGPU_MEMORY *pMemory, LONGLONG Offset);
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
    // The pages of the shared memory that are taken, a bit each, under the lock.
    FAST_MUTEX m_PlacesLock;
    RTL_BITMAP m_Places;
    PULONG m_pPlacesBuffer;
    // Changes when the device closes: the host then forgets every context, so one of another epoch is gone.
    volatile LONG m_Epoch;
    VioGpuIdr m_ContextIds;
};
