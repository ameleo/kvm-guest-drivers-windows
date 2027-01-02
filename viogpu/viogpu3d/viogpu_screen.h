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

class VioGpuAdapter;
class VioGpuAllocation;

// Shows on each source what Windows draws itself: the surface that it made and that the source scans out, its primary.
// The pixels are in the memory of the guest. What changes is copied to the frame buffer of the source, which the host
// has, as viogpudo does with what Windows presents to it (VioGpuDisplayController::Present). When the primary is the
// image of a program, the host has it already, and shows it itself, without a copy.
//
// A component of its adapter, with a thread: Windows names the primary at interrupt level, where nothing can be sent.
// The changes that come while the thread is at work are shown together.
class VioGpuScreen : public VioGpuComponent
{
  public:
    void Init(_In_ VioGpuAdapter *pAdapter);
    NTSTATUS Start(void) override;
    void Stop(void) override;
    void Open(void) override;
    void Close(void) override;

    // The surfaces Windows has in the segment, from VioGpuAllocation::SetPages to ClearPages, which these call: none
    // goes away while it is read. An address that Windows named as a primary stands for the surface that is there: when
    // the surface leaves it, the source forgets it, or it would show whatever Windows puts there next, and takes the
    // surface up again where Windows maps it back, unless it is destroyed.
    void SetPages(_Inout_ VioGpuAllocation *pSurface, PHYSICAL_ADDRESS Address, _In_opt_ PMDL pOwnMdl);
    void ClearPages(_Inout_ VioGpuAllocation *pSurface, BOOLEAN Destroyed);

    // The address, in the segment, of the primary a source scans out from now on, 0 for the one it has, and the number
    // of the flip, 0 for none: VSync reports it once the host shows that primary. At any IRQL.
    void SetSourceAddress(UINT SourceId, PHYSICAL_ADDRESS Address, ULONGLONG PresentId);
    // The same for a primary that Windows has not mapped yet: from when it does. At PASSIVE_LEVEL.
    void SetSourcePrimary(UINT SourceId, _In_ CONST VioGpuAllocation *pPrimary);
    // To be shown whole again, a source or all (D3DDDI_ID_ALL). At any IRQL.
    void Refresh(UINT SourceId);
    // A number for a change of the link of a display, never 0 and never the same.
    ULONGLONG GetNextChange(void)
    {
        return (ULONGLONG)InterlockedIncrement64(&m_Change);
    }
    // The pixels of the surface at this address changed in Rect. At DISPATCH_LEVEL or below.
    void Changed(PHYSICAL_ADDRESS Address, _In_ CONST RECT *pRect);

    // For a report when the screen stays black: what a source is to show and what it shows, 0 for nothing, and its last
    // flip. Read without the mutex, whose owner may be the one that is stuck. FALSE when the device is closed.
    BOOLEAN GetState(UINT SourceId, _Out_ LONG64 *pAddress, _Out_ LONG64 *pShown, _Out_ LONG64 *pPresentId) const
    {
        *pAddress = m_Address[SourceId];
        *pShown = m_Shown[SourceId];
        *pPresentId = m_PresentId[SourceId];
        return m_IsOpen;
    }

  private:
    static KSTART_ROUTINE ThreadRoutine;
    static KDEFERRED_ROUTINE Wake;
    void Run(void);
    NTSTATUS Show(UINT SourceId, LONG64 Address, BOOLEAN Whole, RECT Rect);
    NTSTATUS ShowMemory(UINT SourceId, _In_ VioGpuAllocation *pImage);
    VioGpuAllocation *Find(LONG64 Address);
    void Leave(_In_ VioGpuAllocation *pSurface);

    VioGpuAdapter *m_pAdapter;
    HANDLE m_hThread;
    volatile BOOLEAN m_Stopping;
    // There is something to show, or the thread is to end. Set through the DPC from above DISPATCH_LEVEL.
    KEVENT m_Work;
    KDPC m_WakeDpc;
    // Per source, its primary, 0 for none, the number of the last flip, and a bit when VSync is to report that one, and
    // when the source is to be shown whole.
    volatile LONG64 m_Address[MAX_VIEWS];
    volatile LONG64 m_PresentId[MAX_VIEWS];
    volatile LONG m_Named;
    volatile LONG m_Whole;
    volatile LONG64 m_Change;
    // Per source, what changed, empty for nothing, under the lock.
    KSPIN_LOCK m_Lock;
    RECT m_Dirty[MAX_VIEWS];
    // Held while a surface is read and sent. The surfaces that have pages (VioGpuAllocation::m_Entry), and whether the
    // device is open.
    KGUARDED_MUTEX m_Mutex;
    LIST_ENTRY m_Surfaces;
    BOOLEAN m_IsOpen;
    // Per source, the address of what it shows, 0 for nothing. Under the mutex.
    LONG64 m_Shown[MAX_VIEWS];
    // Per source, its primary while it has no pages: only to be compared, NULL for none. Under the mutex.
    CONST VioGpuAllocation *m_pLeft[MAX_VIEWS];
};
