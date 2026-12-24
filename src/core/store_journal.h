// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>
#include <tsl/robin_map.h>
#include "common/common_types.h"
#include "core/memory.h"

namespace Kernel {
class Process;
}

namespace Memory {

// Copy-on-first-store record of a process's writable memory. While armed, the page table holds no
// pointer for the writable pages it has not saved yet, so every store reaches the memory system's
// slow path, which saves the page once and gives it its pointer back. Rollback puts every saved
// page back as it was before its first store. Stores through pointers taken before arming (shared
// memory blocks the HLE services write) are not seen.
class StoreJournal {
public:
    using PageBytes = std::array<u8, CITRA_PAGE_SIZE>;
    struct Page {
        u8* host;
        VAddr vaddr;
        bool cached;
        std::unique_ptr<PageBytes> bytes;
    };

    explicit StoreJournal(MemorySystem& memory);

    void Arm(const Kernel::Process& process);
    void Disarm();
    [[nodiscard]] bool Armed() const {
        return table != nullptr;
    }
    // Whether the journal wants page_index's pointer kept null.
    [[nodiscard]] bool Holds(const PageTable& page_table, std::size_t page_index) const;

    // Saves the page behind page_index before its first store, and restores its pointer.
    void Touch(PageTable& page_table, std::size_t page_index, u8* host_page);
    // Saves a page before a store that does not come from the CPU (the GPU writing physical
    // memory); `vaddr` is where the process sees it, invalidated in the rasterizer on restore.
    void Save(u8* host_page, VAddr vaddr);

    [[nodiscard]] const std::vector<Page>& Pages() const {
        return pages;
    }
    // Loads that took the slow path because their page was held: the journal's cost.
    void CountRead() {
        ++held_reads;
    }
    [[nodiscard]] u64 HeldReads() const {
        return held_reads;
    }
    // Puts every saved page back and forgets them; disarmed first.
    void Rollback();
    // Swaps every saved page with memory: twice is no change; disarmed first.
    void Exchange();
    // The saved bytes of the page behind host_page, or null when it was not stored to.
    [[nodiscard]] const u8* SavedBytes(const u8* host_page) const;
    // Forgets every saved page, keeping memory as it is.
    void Clear();

private:
    void SavePage(u8* host_page, VAddr vaddr, bool cached);

    MemorySystem& memory;
    PageTable* table = nullptr;
    std::vector<std::size_t> armed;
    std::vector<bool> held;
    // Pages are aligned, so the low bits of their addresses are all the same.
    struct PageHash {
        std::size_t operator()(const u8* page) const {
            return reinterpret_cast<std::uintptr_t>(page) >> CITRA_PAGE_BITS;
        }
    };
    tsl::robin_map<u8*, std::size_t, PageHash> saved;
    std::vector<Page> pages;
    // Buffers of pages forgotten, for the next ones saved.
    std::vector<std::unique_ptr<PageBytes>> spare;
    u64 held_reads = 0;
};

} // namespace Memory
