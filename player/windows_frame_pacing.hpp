// SPDX-License-Identifier: MIT
#pragma once

#include <windows.h>
#include <array>
#include <charconv>
#include <cstddef>
#include <filesystem>
#include <fstream>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>

namespace domiro::player {

// A wall-clock cadence, independent of simulation steps and DWM scanout.
// The one-shot allocation is lazy; an idle Run has no pending frame wake.
class WindowsFramePacer {
public:
    WindowsFramePacer(int fps, UINT wake) : fps_(fps), wake_(wake) {
        LARGE_INTEGER rate{};
        if (!QueryPerformanceFrequency(&rate)) fail("QueryPerformanceFrequency");
        rate_ = rate.QuadPart;
    }
    ~WindowsFramePacer() {
        stop();
        if (wait_) CloseThreadpoolWait(wait_);
        if (timer_) CloseHandle(timer_);
    }
    WindowsFramePacer(const WindowsFramePacer&) = delete;
    WindowsFramePacer& operator=(const WindowsFramePacer&) = delete;

    static LONGLONG now() {
        LARGE_INTEGER time{};
        QueryPerformanceCounter(&time);
        return time.QuadPart;
    }
    LONGLONG frequency() const { return rate_; }
    bool running() const { return running_; }
    bool high_resolution() const { return highResolution_; }
    LONGLONG deadline() const {
        // Round up to a counter tick without accumulating 1/30, 1/60 or 1/120 s rounding error.
        return origin_ + slot_ / fps_ * rate_ + (slot_ % fps_ * rate_ + fps_ - 1) / fps_;
    }
    void start(HWND pump) {
        if (!timer_) {
            pump_ = pump;
            constexpr DWORD highResolutionFlag = 0x00000002; // CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
            constexpr DWORD access = TIMER_MODIFY_STATE | SYNCHRONIZE;
            timer_ = CreateWaitableTimerExW(nullptr, nullptr, highResolutionFlag, access);
            highResolution_ = timer_ != nullptr;
            const auto error = timer_ ? ERROR_SUCCESS : GetLastError();
            if (!timer_ && (error == ERROR_INVALID_PARAMETER || error == ERROR_NOT_SUPPORTED))
                timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0, access);
            if (!timer_) fail("CreateWaitableTimerExW");
            wait_ = CreateThreadpoolWait(woken, this, nullptr);
            if (!wait_) fail("CreateThreadpoolWait");
        }
        origin_ = now();
        slot_ = 1;
        running_ = true;
        arm();
    }
    void arm() {
        constexpr LONGLONG unitsPerSecond = 10'000'000; // relative 100 ns units
        const auto remaining = deadline() - now();
        LARGE_INTEGER due{};
        due.QuadPart = remaining > 0 ? -(remaining * unitsPerSecond + rate_ - 1) / rate_ : -1;
        if (!SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) fail("SetWaitableTimer");
        SetThreadpoolWait(wait_, timer_, nullptr);
    }
    // Process only the most recent due slot, never replay past ticks.
    LONGLONG begin_frame(LONGLONG wake) {
        const auto current = slot_at(wake);
        const auto skipped = current - slot_;
        slot_ = current;
        return skipped;
    }
    LONGLONG complete_frame(LONGLONG wake, LONGLONG done) {
        const auto skipped = slot_at(done) - slot_;
        if (!skipped) {
            ++slot_;
        } else {
            // Work crossed the next deadline. Drop expired slots, then rephase
            // one fresh wake without waiting another whole cadence quantum.
            // Do not start it sooner than one period after the previous wake.
            const auto earliest = wake + (rate_ + fps_ - 1) / fps_;
            origin_ = done >= earliest ? done : earliest;
            slot_ = 0;
        }
        return skipped;
    }
    void stop() {
        if (!running_) return;
        running_ = false;
        SetThreadpoolWait(wait_, nullptr, nullptr);
        // Callback only posts to the stable HWND; it never calls or waits on the GUI thread.
        WaitForThreadpoolWaitCallbacks(wait_, TRUE);
        CancelWaitableTimer(timer_);
    }

private:
    LONGLONG slot_at(LONGLONG time) const {
        const auto elapsed = time - origin_;
        return elapsed / rate_ * fps_ + elapsed % rate_ * fps_ / rate_;
    }
    static void CALLBACK woken(PTP_CALLBACK_INSTANCE, void* context, PTP_WAIT, TP_WAIT_RESULT) {
        auto& pacer = *static_cast<WindowsFramePacer*>(context);
        // Posting to the message pump also allows delivery during native modal move/resize loops.
        PostMessageW(pacer.pump_, pacer.wake_, 0, 0);
    }
    [[noreturn]] static void fail(const char* operation) {
        throw std::system_error(static_cast<int>(GetLastError()), std::system_category(), operation);
    }

    const int fps_;
    const UINT wake_;
    LONGLONG rate_ = 0, origin_ = 0, slot_ = 0;
    HWND pump_ = nullptr;
    HANDLE timer_ = nullptr;
    PTP_WAIT wait_ = nullptr;
    bool highResolution_ = false, running_ = false;
};

// Both formats observe existing work; neither schedules work. File writes
// remain on the GUI thread even when the timestamps came from the worker.
// submit records count only scene HWND uploads, not input uploads or scanout.
class WindowsFrameTrace {
public:
    // Fixed vocabulary; dynamic strings (including surface names) never enter the public trace.
    enum class Kind { Paced, Refresh, Paint, PanelUpdate, Toss, RenderWorker, Present };
    enum class Stage {
        SceneUpdate, DrawReadback, InputPartition, InputUpload, VisualUpload,
        EmbeddedComposite, EmbeddedSnapshot, EmbeddedTransform, PanelUpdate,
        TossClear, TossDrawImage, TossFlush, TossUpload, TossMove,
        EmbeddedClear, EmbeddedDrawImage, EmbeddedFlush,
        WorkerRender, SceneReadback, MaskReadback, GuiPresent, EmbeddedGpuTransform, EmbeddedReadback,
        CoverageReadback
    };

private:
    struct Span {
        Stage stage;
        std::ptrdiff_t surface;
        LONGLONG start, end;
    };
    struct FrameInfo {
        Kind kind{};
        LONGLONG workId = 0, start = 0, end = 0, deadline = 0, skippedBefore = 0, skippedAfter = 0;
    };

public:
    // An immutable finished sample can travel with the frame result. No
    // shared trace state, locks, filesystem access or GUI waits on the worker.
    class WorkerSample {
    public:
        WorkerSample() = default;
        WorkerSample(bool enabled, LONGLONG workId, LONGLONG start = 0) noexcept {
            if (enabled) info_ = {Kind::RenderWorker, workId, start ? start : WindowsFramePacer::now()};
        }
        void record(Stage stage, std::ptrdiff_t surface, LONGLONG start, LONGLONG end) noexcept {
            if (!info_.start) return;
            if (count_ == spans_.size()) { ++dropped_; return; }
            spans_[count_++] = {stage, surface, start, end};
        }
        void finish(LONGLONG end = 0) noexcept {
            if (info_.start) info_.end = end ? end : WindowsFramePacer::now();
        }
    private:
        friend class WindowsFrameTrace;
        FrameInfo info_{};
        std::array<Span, 16> spans_{};
        std::size_t count_ = 0, dropped_ = 0;
    };

    void write_worker(const WorkerSample& sample) noexcept {
        if (sample.info_.start && sample.info_.end)
            write_frame(sample.info_, sample.spans_.data(), sample.count_, sample.dropped_);
    }

    WindowsFrameTrace(int fps, LONGLONG frequency) {
        wchar_t path[32768];
        const auto length = GetEnvironmentVariableW(L"DOMIRO_WIN_PROFILE_FRAMES", path, 32768);
        if (length) {
            if (length >= 32768) throw std::runtime_error("frame profile path is too long");
            public_ = std::make_unique<Public>(std::wstring_view(path, length));
            public_->row = "domiro.frame-profile/2";
            public_->number(fps);
            public_->number(frequency);
            public_->row += '\n';
            if (!public_->write()) throw std::runtime_error("cannot write frame profile header");
            return;
        }
        const auto size = GetEnvironmentVariableW(L"DOMIRO_WIN_FRAME_TRACE", path, 32768);
        if (!size) return;
        if (size >= 32768) throw std::runtime_error("DOMIRO_WIN_FRAME_TRACE path too long");
        out_.open(std::filesystem::path(path), std::ios::trunc);
        if (!out_) throw std::runtime_error("cannot open DOMIRO_WIN_FRAME_TRACE");
        out_ << "meta\t" << fps << '\t' << frequency << '\n';
    }
    explicit operator bool() const { return out_.is_open(); }
    bool profiling() const noexcept { return public_ && public_->file != INVALID_HANDLE_VALUE; }

    class FrameScope {
    public:
        FrameScope(WindowsFrameTrace& trace, Kind kind, LONGLONG start = 0,
                   LONGLONG deadline = 0, LONGLONG skippedBefore = 0, LONGLONG workId = 0) noexcept
            : trace_(trace.profiling() && !trace.public_->active ? &trace : nullptr) {
            if (!trace_) return;
            auto& p = *trace_->public_;
            p.active = true;
            p.info = {kind, workId, start ? start : WindowsFramePacer::now(), 0, deadline, skippedBefore};
            p.count = p.dropped = 0;
        }
        ~FrameScope() { finish(); }
        FrameScope(const FrameScope&) = delete;
        FrameScope& operator=(const FrameScope&) = delete;
        void finish(LONGLONG end = 0, LONGLONG skippedAfter = 0) noexcept {
            if (!trace_) return;
            trace_->finish_frame(end ? end : WindowsFramePacer::now(), skippedAfter);
            trace_ = nullptr;
        }
    private:
        WindowsFrameTrace* trace_;
    };

    class SpanScope {
    public:
        SpanScope(WindowsFrameTrace& trace, Stage stage, std::ptrdiff_t surface = -1) noexcept
            : trace_(trace.profiling() && trace.public_->active ? &trace : nullptr), stage_(stage), surface_(surface),
              start_(trace_ ? WindowsFramePacer::now() : 0) {}
        ~SpanScope() { finish(); }
        SpanScope(const SpanScope&) = delete;
        SpanScope& operator=(const SpanScope&) = delete;
        void finish() noexcept {
            if (!trace_) return;
            trace_->record(stage_, surface_, start_, WindowsFramePacer::now());
            trace_ = nullptr;
        }
    private:
        WindowsFrameTrace* trace_;
        Stage stage_;
        std::ptrdiff_t surface_;
        LONGLONG start_;
    };

    void record(Stage stage, std::ptrdiff_t surface, LONGLONG start, LONGLONG end) noexcept {
        if (!profiling() || !public_->active) return;
        auto& p = *public_;
        if (p.count == p.spans.size()) { ++p.dropped; return; }
        p.spans[p.count++] = {stage, surface, start, end};
    }
    void start(LONGLONG time, bool highResolution) {
        if (*this) out_ << "start\t" << time << '\t' << highResolution << '\n';
    }
    void stop(LONGLONG time) {
        if (*this) out_ << "stop\t" << time << '\n';
    }
    void submit(std::ptrdiff_t surface, LONGLONG result, bool visible, LONGLONG deadline,
                LONGLONG drawStart, LONGLONG drawEnd, LONGLONG partitionEnd) {
        out_ << "submit\t" << surface << '\t' << result << '\t' << visible << '\t' << deadline << '\t'
             << drawStart << '\t' << drawEnd << '\t' << partitionEnd << '\n';
    }
    void transfer(std::uint64_t serial, int width, int height, RECT sent) {
        if (*this) out_ << "transfer\t" << serial << '\t' << width << '\t' << height
                        << '\t' << sent.right-sent.left << '\t' << sent.bottom-sent.top << '\n';
    }
    void tick(LONGLONG deadline, LONGLONG wake, LONGLONG done, LONGLONG skippedBefore, LONGLONG skippedAfter) {
        if (*this) out_ << "tick\t" << deadline << '\t' << wake << '\t' << done << '\t'
                        << skippedBefore << '\t' << skippedAfter << '\n';
    }
private:
    struct Public {
        static constexpr std::size_t fileLimit = 8 * 1024 * 1024;
        static constexpr std::size_t frameLimit = 12'000;
        std::array<Span, 256> spans;
        FrameInfo info{};
        std::size_t count = 0, dropped = 0, frames = 0, bytes = 0;
        bool active = false;
        HANDLE file = INVALID_HANDLE_VALUE;
        std::string row;

        explicit Public(std::wstring_view path) {
            // Plain drive paths only; use extended-length syntax to avoid DOS
            // device aliases and Win32 normalization of the file leaf.
            if (path.size() < 4 || !((path[0] >= L'A' && path[0] <= L'Z') ||
                (path[0] >= L'a' && path[0] <= L'z')) || path.substr(1, 2) != L":\\" ||
                path.find_first_of(L":/<>\"|?*", 3) != std::wstring_view::npos)
                throw std::runtime_error("frame profile requires an absolute drive path");
            std::wstring extended = L"\\\\?\\";
            extended += path;
            row.reserve(160 + spans.size() * 96);
            file = CreateFileW(extended.c_str(), GENERIC_WRITE, FILE_SHARE_READ,
                               nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (file == INVALID_HANDLE_VALUE)
                throw std::system_error(static_cast<int>(GetLastError()), std::system_category(),
                                        "cannot exclusively create frame profile");
        }
        ~Public() { close("complete"); }
        void number(LONGLONG value) {
            char data[24];
            const auto result = std::to_chars(data, data + sizeof(data), value);
            row += '\t';
            row.append(data, result.ptr);
        }
        bool write() noexcept {
            const auto size = static_cast<DWORD>(row.size());
            DWORD wrote{};
            if (!WriteFile(file, row.data(), size, &wrote, nullptr) || wrote != size) {
                CloseHandle(file);
                file = INVALID_HANDLE_VALUE;
                return false;
            }
            bytes += size;
            return true;
        }
        void close(std::string_view why) noexcept {
            if (file == INVALID_HANDLE_VALUE) return;
            row = "end\t";
            row += why;
            row += '\n';
            if (write()) {
                CloseHandle(file);
                file = INVALID_HANDLE_VALUE;
            }
        }
    };
    void finish_frame(LONGLONG end, LONGLONG skippedAfter) noexcept {
        auto& p = *public_;
        p.active = false;
        p.info.end = end;
        p.info.skippedAfter = skippedAfter;
        write_frame(p.info, p.spans.data(), p.count, p.dropped);
    }
    void write_frame(const FrameInfo& info, const Span* spans, std::size_t count, std::size_t dropped) noexcept {
        if (!profiling()) return;
        static constexpr std::string_view kinds[]{
            "paced", "refresh", "paint", "panel_update", "toss", "render_worker", "present"
        };
        static constexpr std::string_view stages[]{
            "scene_update", "draw_readback", "input_partition", "input_upload", "visual_upload",
            "embedded_composite", "embedded_snapshot", "embedded_transform", "panel_update",
            "toss_clear", "toss_draw_image", "toss_flush", "toss_upload", "toss_move",
            "embedded_clear", "embedded_draw_image", "embedded_flush",
            "worker_render", "scene_readback", "mask_readback", "gui_present", "embedded_gpu_transform",
            "embedded_readback", "coverage_readback"
        };
        auto& p = *public_;
        p.row = "frame\t";
        p.row += kinds[static_cast<std::size_t>(info.kind)];
        p.row += info.kind == Kind::RenderWorker ? "\tworker" : "\tgui";
        p.number(info.workId);
        p.number(info.start);
        p.number(info.end);
        p.number(info.deadline);
        p.number(info.skippedBefore);
        p.number(info.skippedAfter);
        p.number(dropped);
        p.number(count);
        p.row += '\n';
        for (std::size_t i = 0; i < count; ++i) {
            const auto& span = spans[i];
            p.row += "span\t";
            p.row += stages[static_cast<std::size_t>(span.stage)];
            p.number(span.surface);
            p.number(span.start);
            p.number(span.end);
            p.row += '\n';
        }
        if (p.bytes + p.row.size() + 16 > Public::fileLimit) { p.close("limit"); return; }
        if (p.write() && ++p.frames == Public::frameLimit) p.close("limit");
    }
    std::unique_ptr<Public> public_;
    std::ofstream out_;
};

} // namespace domiro::player
