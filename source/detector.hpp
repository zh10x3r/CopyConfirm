#pragma once
#include <algorithm>
#include <cstdint>
#include <optional>

namespace copyconfirm {
using Tick = std::uint64_t;

enum class ConfirmationMode { Metadata, Strict };

struct WindowIdentity {
    std::uintptr_t handle{};
    std::uint32_t pid{};
    bool operator==(const WindowIdentity&) const = default;
};

struct CopyEvent {
    std::uint64_t id{};
    Tick time{};
    std::uint32_t baseline{};
    std::uint32_t sourcePid{};
    std::uintptr_t sourceWindow{};

    WindowIdentity Source() const { return {sourceWindow, sourcePid}; }
};

struct Snapshot {
    std::uint32_t sequence{};
    std::uint32_t ownerPid{};
    WindowIdentity foreground{};
    bool valid{};
    bool supported{};
};

// The resident uses this narrow interface even in strict mode. None of these
// operations opens the clipboard or requests delayed rendering.
template <class Metadata>
Snapshot ReadMetadataSnapshot(Metadata& source) {
    const auto foreground = source.Foreground();
    const auto sequence = source.Sequence();
    const auto owner = source.Owner();
    const bool supported = sequence && owner.pid && source.HasSupportedFormat();
    const auto currentOwner = source.Owner();
    const auto currentSequence = source.Sequence();
    const auto currentForeground = source.Foreground();
    return {sequence, owner.pid, currentForeground,
        sequence && sequence == currentSequence && owner == currentOwner && foreground == currentForeground,
        supported};
}

enum class ProbeStatus : std::uint32_t {
    Pending, Ok, Busy, Stale, WrongOwner, NoData, Unsupported,
    Unreadable, Timeout, Canceled, StartFailed, QueueExpired
};

struct ProbeKey {
    std::uint64_t attempt{};
    std::uint32_t requestedSequence{};
    bool operator==(const ProbeKey&) const = default;
};

struct ProbeTask {
    CopyEvent copy;
    std::uint32_t candidateSequence{};
    Tick queuedAt{};
    Tick deadline{};

    ProbeKey Key() const { return {copy.id, candidateSequence}; }
};

struct ProbeResult {
    ProbeKey key;
    ProbeStatus status{ProbeStatus::StartFailed};
    std::uint32_t readSequence{};
    std::uint32_t ownerPid{};
    std::uint32_t error{};
    Tick elapsedMs{};
};

struct Confirmation {
    std::uint64_t attempt{};
    std::uint32_t sequence{};
    std::uintptr_t sourceWindow{};
};

struct CopyStep {
    std::optional<Confirmation> confirmation;
    std::optional<ProbeTask> probe;
};

class ForegroundHistory {
public:
    void Record(std::uintptr_t window, std::uint32_t time) {
        if (!last_ || last_->window != window) previous_ = last_;
        last_ = Change{window, time};
    }
    bool LeftSince(const CopyEvent& copy) const {
        return IsLaterDifferentWindow(last_, copy) || IsLaterDifferentWindow(previous_, copy);
    }
private:
    struct Change { std::uintptr_t window; std::uint32_t time; };
    static bool IsLaterDifferentWindow(const std::optional<Change>& change, const CopyEvent& copy) {
        // WinEvent uses the low 32 bits of the Windows tick counter.
        return change && change->window != copy.sourceWindow &&
            change->time - static_cast<std::uint32_t>(copy.time) < 0x80000000u;
    }
    std::optional<Change> last_, previous_;
};

// Owned by the window thread. A successful observation still needs a fresh
// snapshot and the live keyboard attempt ID just before displaying the toast.
class CopyGate {
public:
    static constexpr Tick DeadlineMs = 1800;
    static constexpr Tick QueueBudgetMs = 200;
    static constexpr Tick ProbeBudgetMs = 750;
    static constexpr Tick CancelBudgetMs = 100;

    void Begin(CopyEvent event, ConfirmationMode mode = ConfirmationMode::Metadata) {
        Cancel();
        if (!event.id || !event.baseline || !event.sourcePid || !event.sourceWindow) return;
        attempt_ = event;
        mode_ = mode;
        sequence_ = event.baseline;
    }

    void Cancel() {
        attempt_.reset();
        inFlight_.reset();
        ResetVersion(0);
    }
    bool Pending() const { return attempt_.has_value(); }
    const std::optional<CopyEvent>& Attempt() const { return attempt_; }

    bool Expired(Tick now) const {
        return attempt_ && (now < attempt_->time || now >= attempt_->time + DeadlineMs);
    }
    std::optional<Tick> WakeAt() const {
        if (!attempt_) return {};
        const auto deadline = attempt_->time + DeadlineMs;
        return retryAt_ ? std::min(*retryAt_, deadline) : deadline;
    }

    CopyStep Observe(Tick now, const Snapshot& snapshot) {
        if (!CheckContext(now, snapshot)) return {};
        TrackVersion(snapshot);
        if (retryAt_ && now >= *retryAt_) retryAt_.reset();
        if (!IsCandidate(snapshot)) return {};
        if (mode_ == ConfirmationMode::Metadata) return Ready(snapshot.sequence);

        // A read may render delayed data and advance the sequence. Let that
        // bounded read report the sequence it actually read before rescheduling.
        if (inFlight_ || blocked_ || retryAt_) return {};
        const ProbeTask task{*attempt_, snapshot.sequence, now, attempt_->time + DeadlineMs};
        inFlight_ = task.Key();
        return {{}, task};
    }

    CopyStep Complete(Tick now, const ProbeResult& result, const Snapshot& snapshot) {
        if (!inFlight_ || result.key != *inFlight_ || !CheckContext(now, snapshot)) return {};
        inFlight_.reset();
        TrackVersion(snapshot);
        if (result.status == ProbeStatus::Ok && IsCandidate(snapshot) &&
            result.readSequence == snapshot.sequence && result.ownerPid == attempt_->sourcePid) {
            return Ready(result.readSequence);
        }
        if (sequence_ == result.key.requestedSequence) {
            if (result.status == ProbeStatus::Busy || result.status == ProbeStatus::QueueExpired) {
                retryAt_ = now + retryDelay_;
                retryDelay_ = std::min(retryDelay_ * 2, Tick{160});
            } else {
                // A failure belongs to the requested version, regardless of
                // what the clipboard contains when this message reaches us.
                blocked_ = true;
            }
        }
        return Observe(now, snapshot);
    }

    bool Confirm(Tick now, const Confirmation& confirmation, std::uint64_t liveAttempt,
                 const Snapshot& snapshot) {
        if (!attempt_ || confirmation.attempt != attempt_->id || liveAttempt != attempt_->id ||
            !CheckContext(now, snapshot) || !IsCandidate(snapshot) ||
            confirmation.sourceWindow != attempt_->sourceWindow || confirmation.sequence != readySequence_ ||
            confirmation.sequence != snapshot.sequence) return false;
        Cancel();
        return true;
    }

private:
    bool CheckContext(Tick now, const Snapshot& snapshot) {
        if (!attempt_) return false;
        if (Expired(now) || snapshot.foreground != attempt_->Source()) {
            Cancel();
            return false;
        }
        return true;
    }
    bool IsCandidate(const Snapshot& snapshot) const {
        return snapshot.valid && snapshot.sequence && snapshot.sequence != attempt_->baseline &&
            snapshot.ownerPid == attempt_->sourcePid && snapshot.supported;
    }
    CopyStep Ready(std::uint32_t sequence) {
        readySequence_ = sequence;
        return {Confirmation{attempt_->id, sequence, attempt_->sourceWindow}, {}};
    }
    void TrackVersion(const Snapshot& snapshot) {
        if (snapshot.valid && snapshot.sequence != sequence_) ResetVersion(snapshot.sequence);
    }
    void ResetVersion(std::uint32_t sequence) {
        sequence_ = sequence;
        readySequence_ = 0;
        blocked_ = false;
        retryAt_.reset();
        retryDelay_ = 20;
    }

    std::optional<CopyEvent> attempt_;
    ConfirmationMode mode_{ConfirmationMode::Metadata};
    std::optional<ProbeKey> inFlight_;
    std::uint32_t sequence_{}, readySequence_{};
    bool blocked_{};
    std::optional<Tick> retryAt_;
    Tick retryDelay_{20};
};

enum class Shortcut { None, Copy, Cut };

class KeyChord {
public:
    // Recover missed releases without accepting auto-repeat as another copy.
    void Synchronize(bool cDown) { cDown_ = cDown; }
    Shortcut Feed(std::uint32_t key, bool down, bool ctrl, bool shift, bool alt, bool win,
                  bool injected, bool enabled) {
        if (injected || (key != 'C' && key != 'X')) return Shortcut::None;
        if (key == 'C') {
            const bool repeating = down && cDown_;
            cDown_ = down;
            if (repeating) return Shortcut::None;
        }
        if (!down || !enabled || !ctrl || shift || alt || win) return Shortcut::None;
        return key == 'C' ? Shortcut::Copy : Shortcut::Cut;
    }
private:
    bool cDown_{};
};
}
