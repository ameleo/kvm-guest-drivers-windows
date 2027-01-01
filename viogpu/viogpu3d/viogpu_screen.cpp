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
    }
    m_Whole = 0;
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
    KeReleaseGuardedMutex(&m_Mutex);
}

void VioGpuScreen::SetPages(_Inout_ VioGpuAllocation *pSurface,
                            PHYSICAL_ADDRESS Address,
                            _In_ PMDL pMdl,
                            ULONG MdlOffset,
                            SIZE_T PageCount)
{
    PAGED_CODE();

    KeAcquireGuardedMutex(&m_Mutex);
    RemoveEntryList(&pSurface->m_Entry);
    pSurface->SetPages(Address, pMdl, MdlOffset, PageCount);
    InsertTailList(&m_Surfaces, &pSurface->m_Entry);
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

void VioGpuScreen::ClearPages(_Inout_ VioGpuAllocation *pSurface)
{
    PAGED_CODE();

    KeAcquireGuardedMutex(&m_Mutex);
    RemoveEntryList(&pSurface->m_Entry);
    InitializeListHead(&pSurface->m_Entry);
    pSurface->ClearPages();
    KeReleaseGuardedMutex(&m_Mutex);
}

void VioGpuScreen::ThreadRoutine(_In_ PVOID Context)
{
    PAGED_CODE();
    reinterpret_cast<VioGpuScreen *>(Context)->Run();
    PsTerminateSystemThread(STATUS_SUCCESS);
}

// Sends what changed on the primary of a source. Under the mutex.
void VioGpuScreen::Show(UINT SourceId, BOOLEAN Whole, RECT Rect)
{
    PAGED_CODE();

    LONG64 Address = InterlockedCompareExchange64(&m_Address[SourceId], 0, 0);
    VioGpuAllocation *pPrimary = NULL;
    for (LIST_ENTRY *pEntry = m_Surfaces.Flink; Address != 0 && pEntry != &m_Surfaces; pEntry = pEntry->Flink)
    {
        VioGpuAllocation *pSurface = CONTAINING_RECORD(pEntry, VioGpuAllocation, m_Entry);
        if (pSurface->GetAddress().QuadPart == Address)
        {
            pPrimary = pSurface;
            break;
        }
    }
    PVOID pPixels = pPrimary != NULL ? pPrimary->Map() : NULL;
    if (pPixels == NULL)
    {
        DbgPrint(TRACE_LEVEL_WARNING, ("3D: %s source %u: nothing at 0x%I64X\n", __FUNCTION__, SourceId, Address));
        return;
    }
    CONST VIOGPU_SURFACE *pSurface = pPrimary->GetSurface();
    if (pSurface->Format != D3DDDIFMT_X8R8G8B8 && pSurface->Format != D3DDDIFMT_A8R8G8B8)
    {
        // Not the order of the colors of the frame buffer, nor of any mode the driver offers.
        DbgPrint(TRACE_LEVEL_ERROR,
                 ("3D: %s source %u: format %d not shown\n", __FUNCTION__, SourceId, pSurface->Format));
        return;
    }
    // The controller cuts it to the mode of the source, which may not be that of the primary for a while.
    Rect.left = Whole ? 0 : max(Rect.left, 0);
    Rect.top = Whole ? 0 : max(Rect.top, 0);
    Rect.right = Whole ? (LONG)pSurface->Width : min(Rect.right, (LONG)pSurface->Width);
    Rect.bottom = Whole ? (LONG)pSurface->Height : min(Rect.bottom, (LONG)pSurface->Height);
    if (Rect.left >= Rect.right || Rect.top >= Rect.bottom)
    {
        return;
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
}

#pragma code_seg(pop)

// Not paged from here: it takes the spin lock, or runs above PASSIVE_LEVEL.
#pragma code_seg(push)
#pragma code_seg()

void VioGpuScreen::Wake(_In_ KDPC *, _In_opt_ PVOID Context, _In_opt_ PVOID, _In_opt_ PVOID)
{
    KeSetEvent(&reinterpret_cast<VioGpuScreen *>(Context)->m_Work, IO_NO_INCREMENT, FALSE);
}

void VioGpuScreen::SetSourceAddress(UINT SourceId, PHYSICAL_ADDRESS Address)
{
    if (SourceId < MAX_VIEWS && InterlockedExchange64(&m_Address[SourceId], Address.QuadPart) != Address.QuadPart)
    {
        Refresh(SourceId);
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

// What changes while the device is closed is not kept: all is shown again when it opens.
void VioGpuScreen::Run(void)
{
    for (;;)
    {
        KeWaitForSingleObject(&m_Work, Executive, KernelMode, FALSE, NULL);
        if (m_Stopping)
        {
            return;
        }
        LONG Whole = InterlockedExchange(&m_Whole, 0);
        RECT Dirty[MAX_VIEWS];
        KIRQL OldIrql;
        KeAcquireSpinLock(&m_Lock, &OldIrql);
        RtlCopyMemory(Dirty, m_Dirty, sizeof(Dirty));
        RtlZeroMemory(m_Dirty, sizeof(m_Dirty));
        KeReleaseSpinLock(&m_Lock, OldIrql);

        KeAcquireGuardedMutex(&m_Mutex);
        UINT Count = m_IsOpen ? m_pAdapter->GetController()->GetSourceCount() : 0;
        for (UINT SourceId = 0; SourceId < Count; SourceId++)
        {
            BOOLEAN IsWhole = (Whole & (1UL << SourceId)) != 0;
            if (IsWhole || Dirty[SourceId].left < Dirty[SourceId].right)
            {
                Show(SourceId, IsWhole, Dirty[SourceId]);
            }
        }
        KeReleaseGuardedMutex(&m_Mutex);
    }
}

#pragma code_seg(pop)
