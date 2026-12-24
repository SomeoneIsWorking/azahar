// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#include <array>
#include <cstring>
#include <utility>
#include "core/hle/kernel/process.h"
#include "core/hle/kernel/vm_manager.h"
#include "core/store_journal.h"

namespace Memory {
namespace {

// Both pages are read and written once, a cache line at a time.
void SwapPage(u8* a, u8* b) {
    constexpr std::size_t Line = 64;
    static_assert(CITRA_PAGE_SIZE % Line == 0);
    for (std::size_t at = 0; at < CITRA_PAGE_SIZE; at += Line) {
        std::array<u8, Line> from_a;
        std::array<u8, Line> from_b;
        std::memcpy(from_a.data(), a + at, Line);
        std::memcpy(from_b.data(), b + at, Line);
        std::memcpy(a + at, from_b.data(), Line);
        std::memcpy(b + at, from_a.data(), Line);
    }
}

} // namespace

StoreJournal::StoreJournal(MemorySystem& memory_) : memory(memory_) {}

void StoreJournal::Arm(const Kernel::Process& process) {
    Disarm();
    table = process.vm_manager.page_table.get();
    if (held.empty()) {
        held.assign(PAGE_TABLE_NUM_ENTRIES, false);
    }
    auto& raw = table->GetPointerArray();
    for (const auto& [base, vma] : process.vm_manager.vma_map) {
        if (vma.type != Kernel::VMAType::BackingMemory ||
            (static_cast<u32>(vma.permissions) & static_cast<u32>(Kernel::VMAPermission::Write)) ==
                0) {
            continue;
        }
        const std::size_t first = base >> CITRA_PAGE_BITS;
        const std::size_t end = first + (vma.size >> CITRA_PAGE_BITS);
        for (std::size_t index = first; index < end; ++index) {
            if (table->attributes[index] != PageType::Memory || raw[index] == nullptr ||
                saved.contains(raw[index])) {
                continue;
            }
            raw[index] = nullptr;
            held[index] = true;
            armed.push_back(index);
        }
    }
}

void StoreJournal::Disarm() {
    if (table == nullptr) {
        return;
    }
    auto& raw = table->GetPointerArray();
    for (const std::size_t index : armed) {
        if (!held[index]) {
            continue;
        }
        held[index] = false;
        if (table->attributes[index] == PageType::Memory) {
            raw[index] = table->pointers.Backing(index);
        }
    }
    armed.clear();
    table = nullptr;
}

bool StoreJournal::Holds(const PageTable& page_table, std::size_t page_index) const {
    return &page_table == table && held[page_index];
}

void StoreJournal::Touch(PageTable& page_table, std::size_t page_index, u8* host_page) {
    if (host_page != nullptr) {
        const bool cached =
            page_table.attributes[page_index] == PageType::RasterizerCachedMemory ||
            page_table.attributes[page_index] == PageType::RasterizerCachedMemoryWatchpoint;
        SavePage(host_page, static_cast<VAddr>(page_index << CITRA_PAGE_BITS), cached);
    }
    if (Holds(page_table, page_index)) {
        held[page_index] = false;
        if (page_table.attributes[page_index] == PageType::Memory) {
            page_table.GetPointerArray()[page_index] = page_table.pointers.Backing(page_index);
        }
    }
}

void StoreJournal::Save(u8* host_page, VAddr vaddr) {
    SavePage(host_page, vaddr, true);
}

void StoreJournal::SavePage(u8* host_page, VAddr vaddr, bool cached) {
    if (saved.contains(host_page)) {
        return;
    }
    std::unique_ptr<PageBytes> bytes;
    if (spare.empty()) {
        bytes = std::make_unique_for_overwrite<PageBytes>();
    } else {
        bytes = std::move(spare.back());
        spare.pop_back();
    }
    std::memcpy(bytes->data(), host_page, CITRA_PAGE_SIZE);
    saved.emplace(host_page, pages.size());
    pages.push_back({host_page, vaddr, cached, std::move(bytes)});
}

void StoreJournal::Rollback() {
    for (const Page& page : pages) {
        std::memcpy(page.host, page.bytes->data(), CITRA_PAGE_SIZE);
        if (page.cached) {
            memory.RasterizerFlushVirtualRegion(page.vaddr, CITRA_PAGE_SIZE, FlushMode::Invalidate);
        }
    }
    Clear();
}

void StoreJournal::Exchange() {
    for (const Page& page : pages) {
        SwapPage(page.host, page.bytes->data());
        if (page.cached) {
            memory.RasterizerFlushVirtualRegion(page.vaddr, CITRA_PAGE_SIZE, FlushMode::Invalidate);
        }
    }
}

const u8* StoreJournal::SavedBytes(const u8* host_page) const {
    const auto it = saved.find(const_cast<u8*>(host_page));
    return it == saved.end() ? nullptr : pages[it->second].bytes->data();
}

void StoreJournal::Clear() {
    // The buffers are kept: a frame saves hundreds of pages, and an allocator that gives freed
    // memory back to the system (Android's) spends more on that than the copies cost.
    for (Page& page : pages) {
        spare.push_back(std::move(page.bytes));
    }
    pages.clear();
    saved.clear();
    held_reads = 0;
}

} // namespace Memory
