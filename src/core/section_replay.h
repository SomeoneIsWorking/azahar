// Copyright Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv2 or any later version
// Refer to the license.txt file included.

#pragma once

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>
#include "common/common_types.h"
#include "core/arm/arm_interface.h"

namespace Kernel {
class Thread;
}

namespace Memory {
class StoreJournal;
}

namespace Core {

class System;

// Runs a title's draw section again inside a sandbox. The section runs from a branch (an ARM B, BL
// or BLX register, the open site) up to another (the close site, which it does not run). While it
// runs for real a store journal saves every page written. When it ends, outside the JIT, the
// handler may replay the section any number of times from the state it started in, with inputs
// written over that state; each replay's stores are journalled and rolled back and guest time is
// held. A replay may first run calls the tick made before the section (leads), so that state the
// section only reads is derived again from the inputs. In a replay an ArbitrateAddress signal and
// SleepThread do nothing, gsp::Gpu's FlushDataCache is answered without the GSP, and any other SVC
// or a CPU exception refuses it.
class SectionReplay {
public:
    // A hook is the instruction run as `svc` with an immediate this far above the kernel's.
    static constexpr u32 HookSvcBase = 0xFFFF00;

    struct Input {
        VAddr address;
        std::vector<u8> bytes;
    };
    struct Result {
        bool done = false;
        std::string refusal;
        u64 instructions = 0;
        std::size_t pages = 0;
        u64 held_reads = 0;
        s64 host_microseconds = 0;
    };
    // An SVC the real section made; for SendSyncRequest the session's name and the request's
    // header, for ArbitrateAddress the address and the arbitration type.
    struct Svc {
        u32 number;
        VAddr pc;
        // The return address of the call that reached it.
        VAddr lr;
        std::string service;
        u32 detail = 0;
        VAddr address = 0;
        // Made by another thread while the section's thread waited.
        bool other_thread = false;
    };
    // A call through an observed branch site, where it went and its first four arguments.
    struct Call {
        VAddr site;
        VAddr target;
        std::array<u32, 4> args;
    };
    // What the real section reached besides memory: each SVC it made, in order.
    struct Census {
        std::vector<Svc> svcs;
        std::vector<Call> calls;
        // The calls the section's thread made through a lead site since the section before.
        std::vector<Call> lead_calls;
        std::size_t pages = 0;
        u64 held_reads = 0;
        // Host time from the call to the return, other threads' slices included.
        s64 host_microseconds = 0;
    };
    using Handler = std::function<void(SectionReplay&)>;

    explicit SectionReplay(System& system);
    ~SectionReplay();
    SectionReplay(const SectionReplay&) = delete;
    SectionReplay& operator=(const SectionReplay&) = delete;

    // Hooks the section's sites; the handler runs after each real section returns.
    bool Install(VAddr open_site, VAddr close_site, Handler handler);
    // Records the calls the real section makes through a branch site (SectionCensus().calls).
    bool Observe(VAddr site);
    // Records the calls the section's thread makes through a branch site before the section
    // (SectionCensus().lead_calls): work of the tick that a replay may need to run again.
    bool ObserveLead(VAddr site);
    void Uninstall();

    // Inside the handler. Replays the section from its starting state with `inputs` written, calls
    // `capture` while the replay's memory is in place, and puts everything back. Each of `leads`
    // is called first, in order, from the section's starting state, each returning to the open
    // site; the section then starts with the registers it started with.
    Result Replay(std::span<const Input> inputs, std::span<const Call> leads,
                  const std::function<void()>& capture);
    [[nodiscard]] const Census& SectionCensus() const {
        return census;
    }
    // Whether the process has memory all the way there: a pointer read from freed memory leads
    // nowhere.
    [[nodiscard]] bool Mapped(VAddr address, u32 size) const;
    // Reads memory as the section found it.
    void ReadStart(VAddr address, std::span<u8> out);
    // Inside a replay's capture: each page where memory differs from what the real section left.
    struct Difference {
        VAddr page;
        u32 first;
        u32 bytes;
        // The replay stored to the page; otherwise only the real window did (the section or
        // another writer while it ran).
        bool replayed;
    };
    [[nodiscard]] std::vector<Difference> DiffWithSection() const;
    // The pages the real section stored to (and other threads while it ran), by address.
    [[nodiscard]] std::vector<VAddr> SectionPages() const;

    // The CPU's side.
    [[nodiscard]] std::optional<u32> CodeAt(VAddr vaddr) const;
    bool OnSvc(ARM_Interface& cpu, u32 immediate);
    void OnException(ARM_Interface& cpu, VAddr pc);
    void AfterRun(ARM_Interface& cpu);
    [[nodiscard]] bool Replaying() const {
        return replaying;
    }
    // A state saved while the section runs could not return from it: saving waits for the close.
    [[nodiscard]] bool WindowOpen() const {
        return window_open;
    }
    void CountTicks(u64 ticks);

    // A new memory system (boot or load state): no window is open.
    void Reset();

private:
    enum class Hook : u32 { Open, Close, Observe, ObserveLead };
    // About 75 ms of the 3DS's processor; a section takes a few million ticks.
    static constexpr u64 ReplayTickLimit = 20'000'000;
    // A section that sleeps this often is waiting for another thread, and none runs in a replay.
    static constexpr u32 ReplaySleepLimit = 32;

    void AtSite(ARM_Interface& cpu, Hook hook);
    bool OpenWindow(ARM_Interface& cpu);
    bool AddHook(VAddr site, Hook hook);
    // In a replay: calls the next lead, or starts the section once they have all returned.
    void NextLead(ARM_Interface& cpu);
    void CloseWindow(ARM_Interface& cpu);
    [[nodiscard]] bool OnWindowThread(ARM_Interface& cpu) const;
    void Stop(ARM_Interface& cpu, std::string refusal);
    Svc DescribeSvc(ARM_Interface& cpu, const Kernel::Thread& thread, u32 immediate);
    bool AnswerFlushDataCache(ARM_Interface& cpu);
    void SetJournal(Memory::StoreJournal* journal);

    System& system;
    std::map<VAddr, Hook> hooks;
    VAddr open_site = 0;
    VAddr close_site = 0;
    std::vector<VAddr> observed_sites;
    Handler handler;

    std::unique_ptr<Memory::StoreJournal> section;
    std::unique_ptr<Memory::StoreJournal> replay;
    Census census;
    // Lead calls not yet claimed by a section, with the thread that made each.
    std::vector<std::pair<Call, u32>> pending_leads;
    bool window_open = false;
    bool pending = false;
    u32 window_thread = 0;
    ARM_Interface* window_cpu = nullptr;
    ARM_Interface::ThreadContext start_context{};
    std::chrono::steady_clock::time_point opened;

    bool replaying = false;
    bool stopped = false;
    std::span<const Call> leads;
    std::size_t next_lead = 0;
    std::string refusal;
    u64 replay_ticks = 0;
    u32 replay_sleeps = 0;
};

} // namespace Core
