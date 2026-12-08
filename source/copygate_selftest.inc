void CheckCopyGate(std::vector<TestCase>& tests) {
    const auto check = [&](const char* name, bool verified) { tests.push_back({name, verified, 0}); };
    const CopyEvent copy{1, 1000, 10, 42, 1};
    const Snapshot baseline{10, 42, {1, 42}, true, true};
    const Snapshot updated{11, 42, {1, 42}, true, true};
    const Snapshot newer{12, 42, {1, 42}, true, true};
    const ProbeResult firstOk{{1, 11}, ProbeStatus::Ok, 11, 42};
    const auto beginStrict = [&](CopyGate& gate) {
        gate.Begin(copy, ConfirmationMode::Strict);
        return gate.Observe(1010, updated).probe;
    };

    {
        // Deliberately only implements the metadata API. A content read or
        // lock in the production snapshot path cannot compile with this fake.
        struct MetadataFake {
            unsigned reads{};
            unsigned formats{};
            bool tear{};
            WindowIdentity Foreground() const { return {1, 42}; }
            WindowIdentity Owner() const { return {99, 42}; }
            std::uint32_t Sequence() { return 11 + (tear ? reads++ : 0); }
            bool HasSupportedFormat() { ++formats; return true; }
        } metadata;
        CopyGate gate;
        check("clipboard_update_without_copy_is_ignored", !gate.Observe(1010, updated).confirmation);
        gate.Begin(copy);
        const auto waiting = gate.Observe(1001, baseline);
        check("unchanged_clipboard_waits_for_event_or_deadline",
            !waiting.confirmation && !waiting.probe && gate.WakeAt() == 2800);
        const auto step = gate.Observe(1010, ReadMetadataSnapshot(metadata));
        check("default_confirms_metadata_without_scheduling_a_probe",
            step.confirmation && !step.probe && metadata.formats == 1 &&
            gate.Confirm(1011, *step.confirmation, 1, ReadMetadataSnapshot(metadata)));
        check("one_confirmation_per_copy", step.confirmation &&
            !gate.Confirm(1012, *step.confirmation, 1, updated) && !gate.Pending());
        gate.Begin(copy);
        metadata.tear = true;
        const auto inconsistent = gate.Observe(1020, ReadMetadataSnapshot(metadata));
        check("sequence_changed_during_snapshot_is_not_confirmed", !inconsistent.confirmation && !inconsistent.probe);
    }
    {
        CopyGate gate;
        gate.Begin(copy);
        auto changed = updated;
        changed.ownerPid = 43;
        check("different_clipboard_owner_is_ignored", !gate.Observe(1010, changed).confirmation);
        changed = updated;
        changed.supported = false;
        check("metadata_requires_a_supported_format", !gate.Observe(1012, changed).confirmation);
        changed = updated;
        changed.sequence = 0;
        check("invalid_sequence_is_ignored", !gate.Observe(1013, changed).confirmation);
        check("deadline_cancels_an_unconfirmed_copy", !gate.Observe(2800, updated).confirmation && !gate.Pending());
    }
    {
        CopyGate gate;
        gate.Begin(copy);
        const auto ready = gate.Observe(1010, updated).confirmation;
        check("clipboard_change_between_decision_and_display_rejects_old_version",
            ready && !gate.Confirm(1011, *ready, 1, newer));
        check("a_new_input_generation_invalidates_a_ready_confirmation",
            ready && !gate.Confirm(1012, *ready, 2, updated));
        const auto next = gate.Observe(1013, newer).confirmation;
        check("fresh_version_can_follow_a_stale_display_decision",
            next && gate.Confirm(1014, *next, 1, newer));
    }
    {
        CopyGate gate;
        gate.Begin(copy);
        auto otherWindow = updated;
        otherWindow.foreground = {2, 42};
        check("another_window_on_a_second_screen_with_the_same_pid_cancels",
            !gate.Observe(1010, otherWindow).confirmation && !gate.Pending());
        ForegroundHistory timeline;
        timeline.Record(2, 999);
        timeline.Record(1, 999);
        check("queued_foreground_events_before_ctrl_c_do_not_cancel", !timeline.LeftSince(copy));
        timeline.Record(2, 1001);
        timeline.Record(1, 1002);
        check("switching_away_and_back_during_copy_still_invalidates_it", timeline.LeftSince(copy));
        const CopyEvent wrap{1, 0xfffffff8ULL, 10, 42, 1};
        ForegroundHistory wrapTimeline;
        wrapTimeline.Record(2, 4);
        check("foreground_timestamps_cross_the_win32_tick_wrap", wrapTimeline.LeftSince(wrap));
    }
    {
        CopyGate gate;
        const auto request = beginStrict(gate);
        check("strict_enqueues_checked_sequence_with_a_total_deadline", request &&
            request->Key() == ProbeKey{1, 11} && request->queuedAt == 1010 && request->deadline == 2800);
        const auto busy = gate.Complete(1013, {{1, 11}, ProbeStatus::Busy, 0, 0, ERROR_ACCESS_DENIED}, updated);
        check("busy_retries_with_delay", !busy.probe && !busy.confirmation && gate.WakeAt() == 1033 &&
            !gate.Observe(1032, updated).probe);
        const auto retry = gate.Observe(1033, updated).probe;
        const auto read = gate.Complete(1037, firstOk, updated).confirmation;
        check("read_succeeds_after_temporary_busy", retry && read && gate.Confirm(1038, *read, 1, updated));
    }
    {
        CopyGate gate;
        beginStrict(gate);
        gate.Complete(1012, {{1, 11}, ProbeStatus::Busy}, updated);
        check("new_version_does_not_inherit_busy_backoff", gate.Observe(1013, newer).probe.has_value());
        check("busy_retry_cannot_extend_total_deadline", !gate.Observe(2800, newer).probe && !gate.Pending());
    }
    for (const auto failure : {ProbeStatus::NoData, ProbeStatus::Unsupported}) {
        CopyGate gate;
        beginStrict(gate);
        const auto handlingNewVersion = gate.Complete(1012, {{1, 11}, failure, 11, 42}, newer);
        check(failure == ProbeStatus::NoData ? "old_no_data_does_not_suppress_new_sequence" :
            "old_unsupported_does_not_suppress_new_sequence",
            handlingNewVersion.probe && handlingNewVersion.probe->Key() == ProbeKey{1, 12});
        // Wrong candidate, same attempt. Its arrival must leave the real
        // request in flight, which will later deliver the only valid result.
        check(failure == ProbeStatus::NoData ? "late_failed_candidate_cannot_clear_in_flight_request" :
            "late_unsupported_cannot_clear_in_flight_request",
            !gate.Complete(1013, {{1, 11}, failure}, newer).probe && !gate.Observe(1014, newer).probe);
        const auto accepted = gate.Complete(1016, {{1, 12}, ProbeStatus::Ok, 12, 42}, newer).confirmation;
        check(failure == ProbeStatus::NoData ? "new_sequence_confirms_after_old_no_data" :
            "new_sequence_confirms_after_old_unsupported",
            accepted && gate.Confirm(1017, *accepted, 1, newer));
    }
    {
        CopyGate gate;
        beginStrict(gate);
        gate.Complete(1013, {{1, 11}, ProbeStatus::NoData, 11, 42}, updated);
        check("checked_no_data_version_is_not_retried",
            !gate.Observe(1050, updated).probe && gate.Observe(1051, newer).probe.has_value());
        const auto newCopy = CopyEvent{2, 1060, 11, 42, 1};
        gate.Begin(newCopy, ConfirmationMode::Strict);
        check("old_attempt_result_is_not_used_after_another_ctrl_c",
            gate.Observe(1062, newer).probe && !gate.Complete(1063, firstOk, newer).confirmation);
        gate.Cancel();
        check("result_after_cancellation_does_not_restart_work",
            !gate.Complete(1064, {{2, 12}, ProbeStatus::Ok, 12, 42}, newer).confirmation && !gate.Pending());
    }
    {
        CopyGate gate;
        beginStrict(gate);
        const auto whileRendering = gate.Observe(1011, newer);
        const auto rendered = gate.Complete(1013, {{1, 11}, ProbeStatus::Ok, 12, 42}, newer).confirmation;
        check("delayed_read_reports_request_and_rendered_sequence",
            !whileRendering.probe && rendered && rendered->sequence == 12 && gate.Confirm(1014, *rendered, 1, newer));
        beginStrict(gate);
        const auto replaced = gate.Complete(1013, firstOk, newer);
        check("readable_old_sequence_cannot_confirm_replaced_data",
            !replaced.confirmation && replaced.probe && replaced.probe->candidateSequence == 12);
    }
    {
        KeyChord keys;
        const auto feed = [&](unsigned key, bool down, bool ctrl, bool shift = false, bool alt = false,
                              bool win = false, bool injected = false, bool enabled = true) {
            return keys.Feed(key, down, ctrl, shift, alt, win, injected, enabled);
        };
        check("plain_c_is_not_a_copy", feed('C', true, false) == Shortcut::None);
        feed('C', false, false);
        check("ctrl_c_is_detected_without_suppressing_other_shortcuts", feed('C', true, true) == Shortcut::Copy);
        check("holding_c_does_not_repeat", feed('C', true, true) == Shortcut::None);
        keys.Synchronize(false);
        check("missed_key_up_recovers_on_hook_renewal", feed('C', true, true) == Shortcut::Copy);
        keys.Synchronize(true);
        check("hook_refresh_does_not_repeat_held_c", feed('C', true, true) == Shortcut::None);
        feed('C', false, true);
        check("ctrl_shift_c_is_ignored", feed('C', true, true, true) == Shortcut::None);
        feed('C', false, true);
        check("ctrl_alt_c_is_ignored", feed('C', true, true, false, true) == Shortcut::None);
        feed('C', false, true);
        check("ctrl_win_c_is_ignored", feed('C', true, true, false, false, true) == Shortcut::None);
        feed('C', false, true);
        check("injected_copy_or_cut_is_ignored",
            feed('C', true, true, false, false, false, true) == Shortcut::None &&
            feed('X', true, true, false, false, false, true) == Shortcut::None);
        check("paused_monitor_does_not_create_a_copy",
            feed('C', true, true, false, false, false, false, false) == Shortcut::None);
        check("ctrl_x_even_when_held_invalidates_copy", feed('X', true, true) == Shortcut::Cut &&
            feed('X', true, true) == Shortcut::Cut && feed('X', false, true) == Shortcut::None);
    }
}
