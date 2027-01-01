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
#include "viogpu_paging.h"

#if !DBG
#include "viogpu_paging.tmh"
#endif

#pragma code_seg(push)
#pragma code_seg("PAGE")

void VioGpuPagingSpace::Init(void)
{
    PAGED_CODE();
    ExInitializeFastMutex(&m_Lock);
    InitializeListHead(&m_Tables);
}

void VioGpuPagingSpace::Clear(void)
{
    PAGED_CODE();
    ExAcquireFastMutex(&m_Lock);
    while (!IsListEmpty(&m_Tables))
    {
        delete CONTAINING_RECORD(RemoveHeadList(&m_Tables), TABLE, Entry);
    }
    ExReleaseFastMutex(&m_Lock);
}

VioGpuPagingSpace::TABLE *VioGpuPagingSpace::Find(ULONGLONG Number)
{
    PAGED_CODE();
    for (LIST_ENTRY *pEntry = m_Tables.Flink; pEntry != &m_Tables; pEntry = pEntry->Flink)
    {
        TABLE *pTable = CONTAINING_RECORD(pEntry, TABLE, Entry);
        if (pTable->Number == Number)
        {
            return pTable;
        }
    }
    return NULL;
}

void VioGpuPagingSpace::Update(_In_ CONST DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *pUpdate)
{
    PAGED_CODE();

    if (pUpdate->PageTableLevel != 0 || pUpdate->pPageTableEntries == NULL)
    {
        return;
    }
    ExAcquireFastMutex(&m_Lock);
    UpdateLocked(pUpdate);
    ExReleaseFastMutex(&m_Lock);
}

void VioGpuPagingSpace::UpdateLocked(_In_ CONST DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *pUpdate)
{
    PAGED_CODE();

    TABLE *pTable = NULL;
    for (UINT i = 0; i < pUpdate->NumPageTableEntries; i++)
    {
        CONST DXGK_PTE *pFrom = &pUpdate->pPageTableEntries[pUpdate->Flags.Repeat ? 0 : i];
        BOOLEAN IsValid = pFrom->Valid && !pFrom->Zero;
        ULONGLONG Number = (pUpdate->FirstPteVirtualAddress >> PAGE_SHIFT) + i;
        if (pTable == NULL || pTable->Number != Number >> TABLE_BITS)
        {
            pTable = Find(Number >> TABLE_BITS);
        }
        if (pTable == NULL)
        {
            if (!IsValid)
            {
                continue;
            }
            pTable = new (PagedPool) TABLE;
            if (pTable == NULL)
            {
                DbgPrint(TRACE_LEVEL_ERROR, ("3D: %s no memory\n", __FUNCTION__));
                return;
            }
            RtlZeroMemory(pTable, sizeof(*pTable));
            pTable->Number = Number >> TABLE_BITS;
            InsertHeadList(&m_Tables, &pTable->Entry);
        }
        DXGK_PTE *pTo = &pTable->Entries[Number % TABLE_ENTRIES];
        *pTo = *pFrom;
        pTo->Valid = IsValid;
    }
}

_Use_decl_annotations_
BOOLEAN VioGpuPagingSpace::GetPages(D3DGPU_VIRTUAL_ADDRESS Address,
                                    UINT Segment,
                                    UINT Count,
                                    PFN_NUMBER *pPages)
{
    PAGED_CODE();

    BOOLEAN IsKnown = Address % PAGE_SIZE == 0;
    ExAcquireFastMutex(&m_Lock);
    TABLE *pTable = NULL;
    for (UINT i = 0; i < Count && IsKnown; i++)
    {
        ULONGLONG Number = (Address >> PAGE_SHIFT) + i;
        if (pTable == NULL || pTable->Number != Number >> TABLE_BITS)
        {
            pTable = Find(Number >> TABLE_BITS);
        }
        CONST DXGK_PTE *pEntry = pTable != NULL ? &pTable->Entries[Number % TABLE_ENTRIES] : NULL;
        IsKnown = pEntry != NULL && pEntry->Valid && pEntry->Segment == Segment;
        pPages[i] = IsKnown ? (PFN_NUMBER)pEntry->PageAddress : 0;
    }
    ExReleaseFastMutex(&m_Lock);
    return IsKnown;
}

#pragma code_seg(pop)
