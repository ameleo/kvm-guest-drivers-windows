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
#include "viogpum.h"

// The surfaces Windows makes: the primary of each source, and the shadow and staging ones it copies through. They are
// in the memory of the guest only; the host is not told about them yet. And the memory of the programs, which is on
// the host: a program sees it through the shared memory, where Windows puts what it may lock (D3DKMTLock2).
//
// After the VioGpuAllocation of the viogpu3d of Max (max8rr8),
// https://github.com/virtio-win/kvm-guest-drivers-windows/pull/943. What describes a surface is not tied to the
// protocol of a 3D driver here.

DXGKDDI_GETSTANDARDALLOCATIONDRIVERDATA VioGpu3DGetStandardAllocationDriverData;
DXGKDDI_CREATEALLOCATION VioGpu3DCreateAllocation;
DXGKDDI_DESTROYALLOCATION VioGpu3DDestroyAllocation;
DXGKDDI_DESCRIBEALLOCATION VioGpu3DDescribeAllocation;
DXGKDDI_OPENALLOCATIONINFO VioGpu3DOpenAllocation;
DXGKDDI_CLOSEALLOCATION VioGpu3DCloseAllocation;

// The private data of an allocation. VioGpu3DGetStandardAllocationDriverData writes it and Windows hands it back to
// VioGpu3DCreateAllocation, but a program can send its own: none of it is used before IsSurfaceValid.
#define VIOGPU_SURFACE_MAGIC 0x46535756 // 'VWSF'
#define SURFACE_BYTES_PER_PIXEL 4
struct VIOGPU_SURFACE
{
    UINT Magic;
    UINT Width;
    UINT Height;
    UINT Pitch;
    D3DDDIFORMAT Format;
    // Of a primary; 0/0 for the others.
    D3DDDI_RATIONAL RefreshRate;
    UINT IsPrimary;
};

// What a program says is in memory that it shares. Width is 0 when it does not say.
struct VIOGPU_PICTURE
{
    UINT Width;
    UINT Height;
    D3DDDIFORMAT Format;
    // For the screen.
    BOOLEAN IsPrimary;
    // For the screen or to be copied: how it is read, checked against the size of the memory. Else Stride is 0.
    UINT HostFormat; // VIRTIO_GPU_FORMAT_*
    UINT Stride;
    UINT Offset;
};

// Memory of a program. Its number on the host is 0 until a device with a context opens the allocation that it creates.
struct VIOGPU_MEMORY
{
    UINT Flags;
    ULONGLONG BlobId;
    ULONGLONG Size;
    VIOGPU_PICTURE Picture;
    // The processor may look at it: where the host shows it in the shared memory, -1 for nowhere, and how the host
    // caches it, under the lock.
    BOOLEAN IsVisible;
    FAST_MUTEX Lock;
    LONGLONG PlacedAt;
    MEMORY_CACHING_TYPE Cache;
    // Set once, by VioGpuHost3D::CreateMemory, before the allocation is known to the program.
    UINT ResourceId;
    LONG Epoch;
    // The devices it is open on (VIOGPU_OPEN_ALLOCATION::Entry), under the lock: a device may open it more than once.
    LIST_ENTRY Opens;
};

class VioGpuAllocation
{
  public:
    VioGpuAllocation(_In_ CONST VIOGPU_SURFACE *pSurface) : m_Surface(*pSurface)
    {
        InitializeListHead(&m_Entry);
        ExInitializeFastMutex(&m_MapLock);
        m_Address.QuadPart = 0;
        m_pMdl = NULL;
        m_References = 1;
        m_IsDestroyed = FALSE;
        InitializeListHead(&m_PendingEntry);
        m_Pending = 0;
        m_IsSurface = TRUE;
        RtlZeroMemory(&m_Memory, sizeof(m_Memory));
        ExInitializeFastMutex(&m_Memory.Lock);
        InitializeListHead(&m_Memory.Opens);
    }
    VioGpuAllocation(_In_ CONST VIOGPU_MEMORY *pMemory) : m_Memory(*pMemory)
    {
        InitializeListHead(&m_Entry);
        ExInitializeFastMutex(&m_MapLock);
        m_Address.QuadPart = 0;
        m_pMdl = NULL;
        m_References = 1;
        m_IsDestroyed = FALSE;
        InitializeListHead(&m_PendingEntry);
        m_Pending = 0;
        m_IsSurface = FALSE;
        RtlZeroMemory(&m_Surface, sizeof(m_Surface));
        ExInitializeFastMutex(&m_Memory.Lock);
        InitializeListHead(&m_Memory.Opens);
    }
    ~VioGpuAllocation(void)
    {
        ClearPages();
    }

    // A surface of Windows, or else memory of a program.
    BOOLEAN IsSurface(void) const
    {
        return m_IsSurface;
    }
    // Windows may have a source scan it out.
    BOOLEAN IsForScreen(void) const
    {
        return m_IsSurface || m_Memory.Picture.IsPrimary;
    }
    VIOGPU_MEMORY *GetMemory(void)
    {
        return &m_Memory;
    }
    CONST VIOGPU_SURFACE *GetSurface(void) const
    {
        return &m_Surface;
    }

    // Where Windows has it, for the GPU: a surface in the aperture segment, the image of a program for the screen in
    // the shared memory. 0 while it is not there, and for what is not for the screen.
    PHYSICAL_ADDRESS GetAddress(void) const
    {
        return m_Address;
    }

    // Our own description of the pages that Windows maps, as how long its own lasts is not documented. NULL for pages
    // that nobody reads, or that cannot be read here.
    PMDL DescribePages(_In_opt_ PMDL pMdl, ULONG MdlOffset, SIZE_T PageCount);
    // Windows has it at this address. Takes the description of the pages of a surface.
    void SetPages(PHYSICAL_ADDRESS Address, _In_opt_ PMDL pOwnMdl);
    void ClearPages(void);
    // The address of these pages for the processor, NULL if they are not known. Valid until ClearPages.
    PVOID Map(void);

    // What is in a paging buffer names it: Windows may destroy it before the buffer runs, or never run the buffer. At
    // PASSIVE_LEVEL.
    void AddRef(void)
    {
        InterlockedIncrement(&m_References);
    }
    void Release(void)
    {
        if (InterlockedDecrement(&m_References) == 0)
        {
            delete this;
        }
    }
    // Under the mutex of VioGpuScreen.
    BOOLEAN IsDestroyed(void) const
    {
        return m_IsDestroyed;
    }
    void SetDestroyed(void)
    {
        m_IsDestroyed = TRUE;
    }

    // Its place in the list of VioGpuScreen, on its own while it has no pages.
    LIST_ENTRY m_Entry;
    // For VioGpuEngine, under its lock: how many commands name it that have not run, and its place in the list of those
    // that have some.
    LIST_ENTRY m_PendingEntry;
    UINT m_Pending;

  private:
    BOOLEAN m_IsSurface;
    VIOGPU_SURFACE m_Surface;
    VIOGPU_MEMORY m_Memory;
    PHYSICAL_ADDRESS m_Address;
    PMDL m_pMdl;
    // Held to map it: the engine and the screen may both need it for the first time.
    FAST_MUTEX m_MapLock;
    volatile LONG m_References;
    BOOLEAN m_IsDestroyed;
};

// An allocation opened by a device.
struct VIOGPU3D_DEVICE;
struct VIOGPU_OPEN_ALLOCATION
{
    VioGpuAllocation *pAllocation;
    VIOGPU3D_DEVICE *pDevice;
    // For memory: its place in VIOGPU_MEMORY::Opens, and whether the context of the device uses the resource on the
    // host (VioGpuHost3D::AttachMemory).
    LIST_ENTRY Entry;
    BOOLEAN IsAttached;
};

// A device, whose parent is the adapter.
struct VIOGPU3D_DEVICE
{
    HANDLE hAdapter;
    // The context it has on the host, if it has one (VioGpuHost3D::CreateContext), under the lock.
    FAST_MUTEX Lock;
    UINT ContextId;
    LONG Epoch;
    // While it has a context: its place among those of the adapter, and the commands that stop it, NULL for none
    // (VIOGPU_SET_STOP_COMMANDS). Under VioGpuHost3D::m_ContextsLock.
    LIST_ENTRY Entry;
    UCHAR *pStopCommands;
    UINT StopSize;
};

// A context Windows makes on a device. It is not one of the host.
struct VIOGPU_HW_CONTEXT;
struct VIOGPU3D_CONTEXT
{
    HANDLE hDevice;
    // With hardware queues, which only such a context has. NULL for the others.
    VIOGPU_HW_CONTEXT *pHwContext;
    // Of Windows itself, as the one that draws the desktop without a user-mode driver, and not of a program.
    BOOLEAN IsSystem;
    // It works with virtual addresses: what it presents is described by DXGK_PRESENTALLOCATIONINFO.
    BOOLEAN IsVirtual;
};

// A process that uses the adapter. The virtual addresses of a program are kept by Windows only: nothing reads them.
struct VIOGPU3D_PROCESS
{
    HANDLE hDxgkProcess;
    // The one that Windows does its paging in (VioGpuPagingSpace). The documentation does not say that this process and
    // the one of the flag SystemProcess are the same.
    BOOLEAN IsSystem;
};
