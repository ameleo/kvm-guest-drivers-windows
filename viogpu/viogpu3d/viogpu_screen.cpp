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
#include "viogpu_allocation.h"
#include "viogpu_screen.h"

#if !DBG
#include "viogpu_screen.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuScreen::Init(_In_ VioGpuAdapter *pAdapter)
{
    PAGED_CODE();

    m_pAdapter = pAdapter;
    m_hThread = NULL;
    m_Stopping = FALSE;
    KeInitializeEvent(&m_Work, SynchronizationEvent, FALSE);
    KeInitializeDpc(&m_WakeDpc, Wake, this);
    for (UINT i = 0; i < MAX_VIEWS; i++)
    {
        m_Address[i] = 0;
        m_PresentId[i] = 0;
        m_Shown[i] = 0;
        m_pLeft[i] = NULL;
    }
    m_Named = 0;
    m_Whole = 0;
    m_Change = 0;
    KeInitializeSpinLock(&m_Lock);
    RtlZeroMemory(m_Dirty, sizeof(m_Dirty));
    KeInitializeGuardedMutex(&m_Mutex);
    InitializeListHead(&m_Surfaces);
    m_IsOpen = FALSE;
}

NTSTATUS VioGpuScreen::Start(void)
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

void VioGpuScreen::Stop(void)
{
    PAGED_CODE();

    // A DPC on its way still uses the component.
    KeRemoveQueueDpc(&m_WakeDpc);
    KeFlushQueuedDpcs();
    m_Stopping = TRUE;
    KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    ZwWaitForSingleObject(m_hThread, FALSE, NULL);
    ZwClose(m_hThread);
    m_hThread = NULL;

    // What Windows has not taken away yet may outlive the component.
    KeAcquireGuardedMutex(&m_Mutex);
    while (!IsListEmpty(&m_Surfaces))
    {
        InitializeListHead(RemoveHeadList(&m_Surfaces));
    }
    RtlZeroMemory(m_pLeft, sizeof(m_pLeft));
    KeReleaseGuardedMutex(&m_Mutex);
}

void VioGpuScreen::Open(void)
{
    PAGED_CODE();
    KeAcquireGuardedMutex(&m_Mutex);
    m_IsOpen = TRUE;
    KeReleaseGuardedMutex(&m_Mutex);
    Refresh(D3DDDI_ID_ALL);
}

// Waits for the surface that is being sent.
void VioGpuScreen::Close(void)
{
    PAGED_CODE();
    KeAcquireGuardedMutex(&m_Mutex);
    m_IsOpen = FALSE;
    RtlZeroMemory(m_Shown, sizeof(m_Shown));
    KeReleaseGuardedMutex(&m_Mutex);
}

void VioGpuScreen::SetPages(_Inout_ VioGpuAllocation *pSurface, PHYSICAL_ADDRESS Address, _In_opt_ PMDL pOwnMdl)
{
    PAGED_CODE();

    KeAcquireGuardedMutex(&m_Mutex);
    if (pSurface->IsDestroyed())
    {
        // Since the paging buffer was built.
        KeReleaseGuardedMutex(&m_Mutex);
        if (pOwnMdl != NULL)
        {
            IoFreeMdl(pOwnMdl);
        }
        return;
    }
    Leave(pSurface);
    RemoveEntryList(&pSurface->m_Entry);
    pSurface->SetPages(Address, pOwnMdl);
    if (m_Stopping)
    {
        // The engine, which stops later, ends what is queued: the surface may outlive the list.
        InitializeListHead(&pSurface->m_Entry);
    }
    else
    {
        InsertTailList(&m_Surfaces, &pSurface->m_Entry);
    }
    for (UINT SourceId = 0; SourceId < MAX_VIEWS; SourceId++)
    {
        if (m_pLeft[SourceId] == pSurface)
        {
            // Unless Windows named another one meanwhile.
            if (InterlockedCompareExchange64(&m_Address[SourceId], Address.QuadPart, 0) == 0)
            {
                InterlockedOr(&m_Named, (LONG)(1UL << SourceId));
            }
            m_pLeft[SourceId] = NULL;
        }
    }
    KeReleaseGuardedMutex(&m_Mutex);
    for (UINT SourceId = 0; SourceId < MAX_VIEWS; SourceId++)
    {
        // Windows may name the primary before it maps it.
        if (m_Address[SourceId] == Address.QuadPart)
        {
            Refresh(SourceId);
        }
    }
}

void VioGpuScreen::ClearPages(_Inout_ VioGpuAllocation *pSurface, BOOLEAN Destroyed)
{
    PAGED_CODE();

    KeAcquireGuardedMutex(&m_Mutex);
    Leave(pSurface);
    for (UINT SourceId = 0; Destroyed && SourceId < MAX_VIEWS; SourceId++)
    {
        if (m_pLeft[SourceId] == pSurface)
        {
            m_pLeft[SourceId] = NULL;
        }
    }
    RemoveEntryList(&pSurface->m_Entry);
    InitializeListHead(&pSurface->m_Entry);
    pSurface->ClearPages();
    if (Destroyed)
    {
        pSurface->SetDestroyed();
    }
    KeReleaseGuardedMutex(&m_Mutex);
}

void VioGpuScreen::SetSourcePrimary(UINT SourceId, _In_ CONST VioGpuAllocation *pPrimary)
{
    PAGED_CODE();

    if (SourceId >= MAX_VIEWS)
    {
        return;
    }
    KeAcquireGuardedMutex(&m_Mutex);
    PHYSICAL_ADDRESS Address = pPrimary->GetAddress();
    if (Address.QuadPart == 0)
    {
        InterlockedExchange64(&m_Address[SourceId], 0);
        m_pLeft[SourceId] = pPrimary;
    }
    KeReleaseGuardedMutex(&m_Mutex);
    if (Address.QuadPart != 0)
    {
        SetSourceAddress(SourceId, Address, 0);
    }
}

// A surface is about to leave its address, if it has one. Under the mutex.
void VioGpuScreen::Leave(_In_ VioGpuAllocation *pSurface)
{
    PAGED_CODE();

    LONG64 Address = pSurface->GetAddress().QuadPart;
    for (UINT SourceId = 0; Address != 0 && SourceId < MAX_VIEWS; SourceId++)
    {
        if (InterlockedCompareExchange64(&m_Address[SourceId], 0, Address) == Address)
        {
            m_pLeft[SourceId] = pSurface;
        }
        if (m_Shown[SourceId] != Address)
        {
            continue;
        }
        m_Shown[SourceId] = 0;
        if (m_IsOpen && !pSurface->IsSurface() && m_pAdapter->GetController()->ShowsImage(SourceId))
        {
            // Windows is not expected to take away what a source still scans out.
            DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s %p is on source %u\n", __FUNCTION__, pSurface, SourceId));
            m_pAdapter->GetController()->ShowOwn(SourceId);
        }
    }
}

void VioGpuScreen::ThreadRoutine(_In_ PVOID Context)
{
    PAGED_CODE();
    // Windows resets the adapter when a flip takes two seconds, which happened with the processors busy and the thread
    // at the priority of the programs.
    KeSetPriorityThread(KeGetCurrentThread(), LOW_REALTIME_PRIORITY);
    reinterpret_cast<VioGpuScreen *>(Context)->Run();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// The surface or the image that Windows has at an address of the segment. Under the mutex.
VioGpuAllocation *VioGpuScreen::Find(LONG64 Address)
{
    PAGED_CODE();

    for (LIST_ENTRY *pEntry = m_Surfaces.Flink; Address != 0 && pEntry != &m_Surfaces; pEntry = pEntry->Flink)
    {
        VioGpuAllocation *pSurface = CONTAINING_RECORD(pEntry, VioGpuAllocation, m_Entry);
        if (pSurface->GetAddress().QuadPart == Address)
        {
            return pSurface;
        }
    }
    return NULL;
}

NTSTATUS VioGpuScreen::ShowMemory(UINT SourceId, _In_ VioGpuAllocation *pImage)
{
    PAGED_CODE();

    CONST VIOGPU_MEMORY *pMemory = pImage->GetMemory();
    if (!pMemory->Picture.IsPrimary || pMemory->ResourceId == 0 || !m_pAdapter->GetHost3D()->IsThere(pMemory->Epoch))
    {
        return STATUS_INVALID_PARAMETER;
    }
    VIOGPU_IMAGE Image;
    Image.ResourceId = pMemory->ResourceId;
    Image.Width = pMemory->Picture.Width;
    Image.Height = pMemory->Picture.Height;
    Image.Format = pMemory->Picture.HostFormat;
    Image.Stride = pMemory->Picture.Stride;
    Image.Offset = pMemory->Picture.Offset;
    NTSTATUS Status = m_pAdapter->GetController()->ShowImage(SourceId, &Image);
    DbgPrint(NT_SUCCESS(Status) ? TRACE_LEVEL_WARNING : TRACE_LEVEL_ERROR,
             ("3D: %s source %u, %p, resource %u, %ux%u, status 0x%X, %s\n",
              __FUNCTION__,
              SourceId,
              pImage,
              Image.ResourceId,
              Image.Width,
              Image.Height,
              Status,
              m_pAdapter->GetController()->ShowsImage(SourceId) ? "on screen" : "hidden"));
    return Status;
}

// Sends what changed on the primary of a source. Under the mutex.
NTSTATUS VioGpuScreen::Show(UINT SourceId, LONG64 Address, BOOLEAN Whole, RECT Rect)
{
    PAGED_CODE();

    VioGpuAllocation *pPrimary = Find(Address);
    if (pPrimary != NULL && !pPrimary->IsSurface())
    {
        return ShowMemory(SourceId, pPrimary);
    }
    PVOID pPixels = pPrimary != NULL ? pPrimary->Map() : NULL;
    if (pPixels == NULL)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s source %u: nothing at 0x%I64X\n", __FUNCTION__, SourceId, Address));
        return STATUS_NOT_FOUND;
    }
    CONST VIOGPU_SURFACE *pSurface = pPrimary->GetSurface();
    if (pSurface->Format != D3DDDIFMT_X8R8G8B8 && pSurface->Format != D3DDDIFMT_A8R8G8B8)
    {
        // Not the order of the colors of the frame buffer, nor of any mode the driver offers.
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s source %u: format %d not shown\n", __FUNCTION__, SourceId, pSurface->Format));
        return STATUS_NOT_SUPPORTED;
    }
    // The controller cuts it to the mode of the source, which may not be that of the primary for a while.
    Rect.left = Whole ? 0 : max(Rect.left, 0);
    Rect.top = Whole ? 0 : max(Rect.top, 0);
    Rect.right = Whole ? (LONG)pSurface->Width : min(Rect.right, (LONG)pSurface->Width);
    Rect.bottom = Whole ? (LONG)pSurface->Height : min(Rect.bottom, (LONG)pSurface->Height);
    if (Rect.left >= Rect.right || Rect.top >= Rect.bottom)
    {
        return STATUS_SUCCESS;
    }

    DXGKARG_PRESENT_DISPLAYONLY Present = {};
    Present.VidPnSourceId = SourceId;
    Present.pSource = pPixels;
    Present.BytesPerPixel = SURFACE_BYTES_PER_PIXEL;
    Present.Pitch = (LONG)pSurface->Pitch;
    Present.NumDirtyRects = 1;
    Present.pDirtyRect = &Rect;
    NTSTATUS Status = m_pAdapter->GetController()->Present(SourceId, &Present);
    DbgPrint(TRACE_LEVEL_WARNING,
             ("3D: %s source %u, %p, (%d,%d)-(%d,%d), status 0x%X\n",
              __FUNCTION__,
              SourceId,
              pPrimary,
              Rect.left,
              Rect.top,
              Rect.right,
              Rect.bottom,
              Status));
    if (NT_SUCCESS(Status) && m_pAdapter->GetController()->ShowsImage(SourceId))
    {
        // After an image of a program: the frame buffer is up to date by now.
        m_pAdapter->GetController()->ShowOwn(SourceId);
    }
    return Status;
}

#pragma code_seg(pop)

// Not paged from here: it takes the spin lock, or runs above PASSIVE_LEVEL.
#pragma code_seg(push)
#pragma code_seg()

void VioGpuScreen::Wake(_In_ KDPC *, _In_opt_ PVOID Context, _In_opt_ PVOID, _In_opt_ PVOID)
{
    // What Init gave.
    _Analysis_assume_(Context != NULL);
    KeSetEvent(&reinterpret_cast<VioGpuScreen *>(Context)->m_Work, IO_NO_INCREMENT, FALSE);
}

void VioGpuScreen::SetSourceAddress(UINT SourceId, PHYSICAL_ADDRESS Address, ULONGLONG PresentId)
{
    if (SourceId < MAX_VIEWS)
    {
        // In this order: the thread that finds the number finds the address too, or a later one.
        if (Address.QuadPart != 0)
        {
            InterlockedExchange64(&m_Address[SourceId], Address.QuadPart);
        }
        if (PresentId != 0)
        {
            InterlockedExchange64(&m_PresentId[SourceId], (LONG64)PresentId);
        }
        InterlockedOr(&m_Named, (LONG)(1UL << SourceId));
        KeInsertQueueDpc(&m_WakeDpc, NULL, NULL);
    }
}

void VioGpuScreen::Refresh(UINT SourceId)
{
    if (SourceId < MAX_VIEWS || SourceId == D3DDDI_ID_ALL)
    {
        InterlockedOr(&m_Whole, SourceId == D3DDDI_ID_ALL ? (LONG)MAXULONG : (LONG)(1UL << SourceId));
        KeInsertQueueDpc(&m_WakeDpc, NULL, NULL);
    }
}

void VioGpuScreen::Changed(PHYSICAL_ADDRESS Address, _In_ CONST RECT *pRect)
{
    BOOLEAN Any = FALSE;
    KIRQL OldIrql;
    KeAcquireSpinLock(&m_Lock, &OldIrql);
    for (UINT SourceId = 0; SourceId < MAX_VIEWS; SourceId++)
    {
        if (Address.QuadPart != 0 && m_Address[SourceId] == Address.QuadPart)
        {
            RECT *pDirty = &m_Dirty[SourceId];
            BOOLEAN IsEmpty = pDirty->left >= pDirty->right;
            pDirty->left = IsEmpty ? pRect->left : min(pDirty->left, pRect->left);
            pDirty->top = IsEmpty ? pRect->top : min(pDirty->top, pRect->top);
            pDirty->right = IsEmpty ? pRect->right : max(pDirty->right, pRect->right);
            pDirty->bottom = IsEmpty ? pRect->bottom : max(pDirty->bottom, pRect->bottom);
            Any = TRUE;
        }
    }
    KeReleaseSpinLock(&m_Lock, OldIrql);
    if (Any)
    {
        KeSetEvent(&m_Work, IO_NO_INCREMENT, FALSE);
    }
}

// What changes while the device is closed is not kept: all is shown again when it opens. Whatever comes of it, VSync
// reports the last flip, or Windows would wait for it, and reset the adapter.
void VioGpuScreen::Run(void)
{
    for (;;)
    {
        KeWaitForSingleObject(&m_Work, Executive, KernelMode, FALSE, NULL);
        if (m_Stopping)
        {
            return;
        }
        LONG Named = InterlockedExchange(&m_Named, 0);
        LONG Whole = InterlockedExchange(&m_Whole, 0);
        // Before what is shown is read: a flip that comes later is reported the next time.
        LONG64 Reports[MAX_VIEWS];
        for (UINT SourceId = 0; SourceId < MAX_VIEWS; SourceId++)
        {
            Reports[SourceId] = InterlockedCompareExchange64(&m_PresentId[SourceId], 0, 0);
        }
        RECT Dirty[MAX_VIEWS];
        KIRQL OldIrql;
        KeAcquireSpinLock(&m_Lock, &OldIrql);
        RtlCopyMemory(Dirty, m_Dirty, sizeof(Dirty));
        RtlZeroMemory(m_Dirty, sizeof(m_Dirty));
        KeReleaseSpinLock(&m_Lock, OldIrql);

        KeAcquireGuardedMutex(&m_Mutex);
        UINT Count = m_IsOpen ? m_pAdapter->GetController()->GetSourceCount() : 0;
        for (UINT SourceId = 0; SourceId < MAX_VIEWS; SourceId++)
        {
            LONG64 Address = InterlockedCompareExchange64(&m_Address[SourceId], 0, 0);
            BOOLEAN IsNamed = (Named & (1UL << SourceId)) != 0;
            BOOLEAN IsWhole = (Whole & (1UL << SourceId)) != 0 || (IsNamed && Address != m_Shown[SourceId]);
            if (SourceId < Count && (IsWhole || IsNamed || Dirty[SourceId].left < Dirty[SourceId].right))
            {
                NTSTATUS Status = Show(SourceId, Address, IsWhole, Dirty[SourceId]);
                m_Shown[SourceId] = NT_SUCCESS(Status) ? Address : 0;
            }
            if (IsNamed)
            {
                // Even when the surface has left it since.
                m_pAdapter->GetVSync()->SetSourcePresentId(SourceId, Reports[SourceId]);
            }
        }
        KeReleaseGuardedMutex(&m_Mutex);
    }
}

#pragma code_seg(pop)
