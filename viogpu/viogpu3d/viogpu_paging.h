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

// Where the virtual addresses of the process that Windows does its paging in lead. A copy names its two ends by such
// addresses, and the page tables are all that tells the pages of the guest and the place in a segment behind them
// (DXGK_BUILDPAGINGBUFFER_TRANSFERVIRTUAL). Windows writes them as it builds, before the copy that needs them, and
// maps something else there later: what a copy needs is read while it is built.
class VioGpuPagingSpace
{
  public:
    void Init(void);
    void Clear(void);

    // Windows changes entries of the last level.
    void Update(_In_ CONST DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *pUpdate);
    // The numbers of the Count pages from this address, in the memory of the guest (segment 0), or in a segment, from
    // its start. FALSE when one of them is not known to be there.
    _Success_(return) BOOLEAN GetPages(D3DGPU_VIRTUAL_ADDRESS Address,
                                       UINT Segment,
                                       UINT Count,
                                       _Out_writes_(Count) PFN_NUMBER *pPages);

  private:
    enum : UINT
    {
        TABLE_BITS = 9,
        TABLE_ENTRIES = 1 << TABLE_BITS,
    };
    struct TABLE
    {
        LIST_ENTRY Entry;
        // The address of its first page, over the size of what it covers.
        ULONGLONG Number;
        // As Windows gives them. Valid also means that there is memory behind (not DXGK_PTE::Zero).
        DXGK_PTE Entries[TABLE_ENTRIES];
    };
    // Under the lock. NULL when there is none.
    TABLE *Find(ULONGLONG Number);
    void UpdateLocked(_In_ CONST DXGK_BUILDPAGINGBUFFER_UPDATEPAGETABLE *pUpdate);

    FAST_MUTEX m_Lock;
    LIST_ENTRY m_Tables;
};
