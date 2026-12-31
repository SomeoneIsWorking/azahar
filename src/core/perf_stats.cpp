// Copyright 2017-2026 Citra Emulator Project / Azahar Emulator Project
// Licensed under GPLv3 or any later version
// Refer to the LICENSE.txt file included.

#include <algorithm>
#include <chrono>
#include <iterator>
#include <mutex>
#include <numeric>
#include <sstream>
#include <thread>
#include <fmt/chrono.h>
#include <fmt/format.h>
#include "common/file_util.h"
#include "common/logging/log.h"
#include "common/settings.h"
#include "core/core_timing.h"
#include "core/perf_stats.h"
#include "video_core/gpu.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

using namespace std::chrono_literals;
using DoubleSecs = std::chrono::duration<double, std::chrono::seconds::period>;
using std::chrono::duration_cast;
using std::chrono::microseconds;

constexpr double FRAME_LENGTH = 1.0 / SCREEN_REFRESH_RATE;
// Purposefully ignore the first five frames, as there's a significant amount of overhead in
// booting that we shouldn't account for
constexpr std::size_t IgnoreFrames = 5;

namespace Core {
namespace {

/// The processor time the calling thread has used since it started
PerfStats::Clock::duration ThreadProcessorTime() {
#ifdef _WIN32
    FILETIME created, ended, kernel, user;
    if (!GetThreadTimes(GetCurrentThread(), &created, &ended, &kernel, &user)) {
        return {};
    }
    const auto ticks = [](const FILETIME& time) {
        return (static_cast<u64>(time.dwHighDateTime) << 32) | time.dwLowDateTime;
    };
    return duration_cast<PerfStats::Clock::duration>(
        std::chrono::nanoseconds{(ticks(kernel) + ticks(user)) * 100});
#else
    timespec spent{};
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &spent);
    return duration_cast<PerfStats::Clock::duration>(std::chrono::seconds{spent.tv_sec} +
                                                     std::chrono::nanoseconds{spent.tv_nsec});
#endif
}

} // namespace

bool PerfStats::game_frames_updated = true;

PerfStats::PerfStats(u64 title_id) : title_id(title_id) {}

PerfStats::~PerfStats() {
    if (!Settings::values.record_frame_times || title_id == 0) {
        return;
    }

    const std::time_t t = std::time(nullptr);
    std::ostringstream stream;
    std::copy(perf_history.begin() + IgnoreFrames, perf_history.begin() + current_index,
              std::ostream_iterator<double>(stream, "\n"));
    const std::string& path = FileUtil::GetUserPath(FileUtil::UserPath::LogDir);
    // %F Date format expanded is "%Y-%m-%d"
    const std::string filename =
        fmt::format("{}/{:%F-%H-%M}_{:016X}.csv", path, *std::localtime(&t), title_id);
    FileUtil::IOFile file(filename, "w");
    file.WriteString(stream.str());
}

void PerfStats::BeginSVCProcessing() {
    start_svc_time = Clock::now();
}

void PerfStats::EndSVCProcessing() {
    const auto spent = Clock::now() - start_svc_time;
    accumulated_svc_time += spent;
    phases.svc += spent;
}

void PerfStats::BeginIPCProcessing() {
    start_ipc_time = Clock::now();
}

void PerfStats::EndIPCProcessing() {
    const auto spent = Clock::now() - start_ipc_time;
    accumulated_ipc_time += spent;
    phases.ipc += spent;
}

void PerfStats::BeginGPUProcessing() {
    start_gpu_time = Clock::now();
}

void PerfStats::EndGPUProcessing() {
    const auto spent = Clock::now() - start_gpu_time;
    accumulated_gpu_time += spent;
    phases.gpu += spent;
}

void PerfStats::StartSwap() {
    start_swap_time = Clock::now();
}

void PerfStats::EndSwap() {
    const auto spent = Clock::now() - start_swap_time;
    accumulated_swap_time += spent;
    phases.swap += spent;
}

void PerfStats::BeginSystemFrame() {
    std::scoped_lock lock{object_mutex};

    frame_begin = Clock::now();
}

void PerfStats::EndSystemFrame() {
    std::scoped_lock lock{object_mutex};

    auto frame_end = Clock::now();
    const auto frame_time = frame_end - frame_begin;
    if (current_index < perf_history.size()) {
        perf_history[current_index++] =
            std::chrono::duration<double, std::milli>(frame_time).count();
    }
    accumulated_frametime += frame_time;
    system_frames += 1;

    // TODO: Track previous frame times in a less stupid way. -OS
    previous_previous_frame_length = previous_frame_length;

    previous_frame_length = frame_end - previous_frame_end;
    previous_frame_end = frame_end;
}

void PerfStats::EndGameFrame() {
    std::scoped_lock lock{object_mutex};

    game_frames += 1;
    PerfStats::game_frames_updated = true;
}

void PerfStats::AddWindowPresent(bool in_between) {
    std::scoped_lock lock{object_mutex};

    window_presents += 1;
    in_between_presents += in_between ? 1 : 0;

    const auto now = Clock::now();
    phases.processor = ThreadProcessorTime();
    phases.pipelines = pipeline_wait;
    if (last_present != Clock::time_point{}) {
        const auto interval = now - last_present;
        const double vblanks = duration_cast<DoubleSecs>(interval).count() / FRAME_LENGTH;
        late_presents += vblanks > 1.5 ? 1 : 0;
        const Phases spent = phases - phases_at_present;
        if (interval > longest_present_interval) {
            longest_present_interval = interval;
            longest_present = spent;
        }
        if (vblanks > 2.0) {
            very_late_presents += 1;
            const auto ms = [](Clock::duration time) {
                return std::chrono::duration<double, std::milli>(time).count();
            };
            // Each of the first three holds the next: a service call is an SVC, and the GPU's work
            // an IPC.
            LOG_INFO(Core,
                     "A late frame: {:.1f} ms after the one before, {:.1f} of processor time; "
                     "{:.1f} in the frame limiter, {:.1f} in the in-between, {:.1f} in system "
                     "calls, {:.1f} in services, {:.1f} in drawing, {:.1f} in presenting; draws "
                     "waited {:.1f} for pipelines",
                     ms(interval), ms(spent.processor), ms(spent.limiter), ms(spent.replay),
                     ms(spent.svc), ms(spent.ipc), ms(spent.gpu), ms(spent.swap),
                     ms(spent.pipelines));
        }
    }
    last_present = now;
    phases_at_present = phases;
}

void PerfStats::RestartPresentIntervals() {
    std::scoped_lock lock{object_mutex};

    last_present = {};
    last_shown = {};
}

void PerfStats::AddWindowShown() {
    std::scoped_lock lock{object_mutex};

    const auto now = Clock::now();
    if (last_shown != Clock::time_point{}) {
        const auto interval = now - last_shown;
        const double vblanks = duration_cast<DoubleSecs>(interval).count() / FRAME_LENGTH;
        late_shown += vblanks > 1.5 ? 1 : 0;
        very_late_shown += vblanks > 2.0 ? 1 : 0;
        longest_shown_interval = std::max(longest_shown_interval, interval);
    }
    last_shown = now;
}

void PerfStats::AddLimiterWait(Clock::duration spent) {
    phases.limiter += spent;
}

void PerfStats::AddReplay(Clock::duration spent) {
    phases.replay += spent;
}

void PerfStats::AddPipelineWait(Clock::duration spent) {
    std::scoped_lock lock{object_mutex};

    pipeline_wait += spent;
    pipeline_waits += 1;
    longest_pipeline_wait = std::max(longest_pipeline_wait, spent);
}

double PerfStats::GetMeanFrametime() const {
    std::scoped_lock lock{object_mutex};

    if (current_index <= IgnoreFrames) {
        return 0;
    }

    const double sum = std::accumulate(perf_history.begin() + IgnoreFrames,
                                       perf_history.begin() + current_index, 0.0);
    return sum / static_cast<double>(current_index - IgnoreFrames);
}

PerfStats::Results PerfStats::GetAndResetStats(microseconds current_system_time_us) {
    std::scoped_lock lock{object_mutex};

    const auto now = Clock::now();
    // Walltime elapsed since stats were reset
    const auto interval = duration_cast<DoubleSecs>(now - reset_point).count();

    const auto system_us_per_second = (current_system_time_us - reset_point_system_us) / interval;

    last_stats.system_fps = static_cast<double>(system_frames) / interval;
    last_stats.game_fps = static_cast<double>(game_frames) / interval;
    last_stats.window_present_fps = static_cast<double>(window_presents) / interval;
    last_stats.in_between_present_fps = static_cast<double>(in_between_presents) / interval;
    last_stats.late_presents = late_presents;
    last_stats.very_late_presents = very_late_presents;
    last_stats.longest_present_interval =
        duration_cast<DoubleSecs>(longest_present_interval).count();
    last_stats.longest_present = longest_present;
    last_stats.pipeline_waits = pipeline_waits;
    last_stats.longest_pipeline_wait = duration_cast<DoubleSecs>(longest_pipeline_wait).count();
    last_stats.late_shown = late_shown;
    last_stats.very_late_shown = very_late_shown;
    last_stats.longest_shown_interval = duration_cast<DoubleSecs>(longest_shown_interval).count();
    last_stats.time_vblank_interval =
        system_frames ? (duration_cast<DoubleSecs>(accumulated_frametime).count() /
                         static_cast<double>(system_frames))
                      : 0;
    last_stats.time_hle_svc =
        system_frames
            ? (duration_cast<DoubleSecs>(accumulated_svc_time - accumulated_ipc_time).count() /
               static_cast<double>(system_frames))
            : 0;
    last_stats.time_hle_ipc =
        system_frames
            ? (duration_cast<DoubleSecs>(accumulated_ipc_time - accumulated_gpu_time).count() /
               static_cast<double>(system_frames))
            : 0;
    last_stats.time_gpu = system_frames ? (duration_cast<DoubleSecs>(accumulated_gpu_time).count() /
                                           static_cast<double>(system_frames))
                                        : 0;
    last_stats.time_swap = system_frames
                               ? (duration_cast<DoubleSecs>(accumulated_swap_time).count() /
                                  static_cast<double>(system_frames))
                               : 0;

    last_stats.time_remaining =
        system_frames ? (duration_cast<DoubleSecs>((accumulated_frametime - accumulated_svc_time) -
                                                   accumulated_swap_time)
                             .count() /
                         static_cast<double>(system_frames))
                      : 0;
    last_stats.emulation_speed = system_us_per_second.count() / 1'000'000.0;
    last_stats.artic_transmitted = static_cast<double>(artic_transmitted) / interval;
    last_stats.artic_events.raw = artic_events.raw | prev_artic_event.raw;

    // Reset counters
    reset_point = now;
    reset_point_system_us = current_system_time_us;
    accumulated_frametime = Clock::duration::zero();
    system_frames = 0;
    accumulated_svc_time = Clock::duration::zero();
    accumulated_ipc_time = Clock::duration::zero();
    accumulated_gpu_time = Clock::duration::zero();
    accumulated_swap_time = Clock::duration::zero();
    game_frames = 0;
    window_presents = 0;
    in_between_presents = 0;
    late_presents = 0;
    very_late_presents = 0;
    longest_present_interval = Clock::duration::zero();
    longest_present = {};
    pipeline_waits = 0;
    longest_pipeline_wait = Clock::duration::zero();
    late_shown = 0;
    very_late_shown = 0;
    longest_shown_interval = Clock::duration::zero();
    artic_transmitted = 0;
    prev_artic_event.raw &= artic_events.raw;

    return last_stats;
}

PerfStats::Results PerfStats::GetLastStats() {
    std::scoped_lock lock{object_mutex};

    return last_stats;
}

double PerfStats::GetLastFrameTimeScale() const {
    std::scoped_lock lock{object_mutex};

    return duration_cast<DoubleSecs>(previous_frame_length).count() / FRAME_LENGTH;
}

double PerfStats::GetStableFrameTimeScale() const {
    std::scoped_lock lock{object_mutex};

    const double stable_previous_frame_length =
        (duration_cast<DoubleSecs>(previous_frame_length).count() +
         duration_cast<DoubleSecs>(previous_previous_frame_length).count()) /
        2;
    return stable_previous_frame_length / FRAME_LENGTH;
}

void FrameLimiter::WaitForFrameAdvance() {
    if (wait_callback) {
        // Let the callback wait in short steps, checking for the frame advance in between
        constexpr auto check_interval = std::chrono::milliseconds(2);
        while (!frame_advance_event.IsSet()) {
            wait_callback(std::chrono::steady_clock::now() + check_interval);
        }
    }
    frame_advance_event.Wait();
    frame_advance_event.Reset();
}

void FrameLimiter::SetWaitCallback(WaitCallback callback) {
    wait_callback = std::move(callback);
}

void FrameLimiter::WaitOnce() {
    if (frame_advancing_enabled) {
        // Frame advancing is enabled: wait on event instead of doing framelimiting
        WaitForFrameAdvance();
    }
}

void FrameLimiter::DoFrameLimiting(microseconds current_system_time_us) {
    if (frame_advancing_enabled) {
        // Frame advancing is enabled: wait on event instead of doing framelimiting
        WaitForFrameAdvance();
        return;
    }

    auto now = Clock::now();
    double sleep_scale = Settings::GetFrameLimit() / 100.0;

    if (Settings::GetFrameLimit() == 0) {
        return;
    }

    // Max lag caused by slow frames. Shouldn't be more than the length of a frame at the current
    // speed percent or it will clamp too much and prevent this from properly limiting to that
    // percent. High values means it'll take longer after a slow frame to recover and start limiting
    const microseconds max_lag_time_us = duration_cast<microseconds>(
        std::chrono::duration<double, std::chrono::microseconds::period>(25ms / sleep_scale));
    frame_limiting_delta_err += duration_cast<microseconds>(
        std::chrono::duration<double, std::chrono::microseconds::period>(
            (current_system_time_us - previous_system_time_us) / sleep_scale));
    frame_limiting_delta_err -= duration_cast<microseconds>(now - previous_walltime);
    frame_limiting_delta_err =
        std::clamp(frame_limiting_delta_err, -max_lag_time_us, max_lag_time_us);

    if (frame_limiting_delta_err > microseconds::zero()) {
        if (wait_callback) {
            wait_callback(std::chrono::steady_clock::now() + frame_limiting_delta_err);
        } else {
            std::this_thread::sleep_for(frame_limiting_delta_err);
        }
        auto now_after_sleep = Clock::now();
        frame_limiting_delta_err -= duration_cast<microseconds>(now_after_sleep - now);
        now = now_after_sleep;
    }

    previous_system_time_us = current_system_time_us;
    previous_walltime = now;
}

bool FrameLimiter::IsFrameAdvancing() const {
    return frame_advancing_enabled;
}

void FrameLimiter::SetFrameAdvancing(bool value) {
    const bool was_enabled = frame_advancing_enabled.exchange(value);
    if (was_enabled && !value) {
        // Set the event to let emulation continue
        frame_advance_event.Set();
    }
}

void FrameLimiter::AdvanceFrame() {
    frame_advance_event.Set();
}

} // namespace Core
