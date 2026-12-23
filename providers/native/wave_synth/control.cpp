#include "control.hpp"

#include <algorithm>
#include <limits>

namespace kj::native::wave_synth_detail {

void VoiceAllocator::reset() noexcept {
    slots_.fill(SlotInfo{});
    held_stack_size_ = 0;
    next_seq_ = 1;
    has_last_mono_pitch_ = false;
    sustain_down_ = false;
}

std::uint32_t VoiceAllocator::active_count() const noexcept {
    std::uint32_t n = 0;
    for (const auto& s : slots_)
        if (s.state == SlotState::held || s.state == SlotState::sustained || s.state == SlotState::released) ++n;
    return n;
}

std::uint32_t VoiceAllocator::fading_count() const noexcept {
    std::uint32_t n = 0;
    for (const auto& s : slots_)
        if (s.state == SlotState::fading) ++n;
    return n;
}

std::uint32_t VoiceAllocator::occupied_count() const noexcept {
    std::uint32_t n = 0;
    for (const auto& s : slots_)
        if (s.state != SlotState::free) ++n;
    return n;
}

std::uint32_t VoiceAllocator::lowest_free_slot() const noexcept {
    for (std::uint32_t i = 0; i < total_voice_slots; ++i)
        if (slots_[i].state == SlotState::free) return i;
    return total_voice_slots;
}

std::uint32_t VoiceAllocator::pick_poly_victim() const noexcept {
    // 1. Quietest released voice (tie-break by oldest start_seq).
    std::uint32_t best = total_voice_slots;
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (slots_[i].state != SlotState::released) continue;
        if (best == total_voice_slots ||
            slots_[i].amplitude < slots_[best].amplitude ||
            (slots_[i].amplitude == slots_[best].amplitude && slots_[i].start_seq < slots_[best].start_seq)) {
            best = i;
        }
    }
    if (best != total_voice_slots) return best;

    // 2. Oldest pedal-sustained waiting voice.
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (slots_[i].state != SlotState::sustained) continue;
        if (best == total_voice_slots || slots_[i].start_seq < slots_[best].start_seq) best = i;
    }
    if (best != total_voice_slots) return best;

    // 3. Oldest physically held voice.
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (slots_[i].state != SlotState::held) continue;
        if (best == total_voice_slots || slots_[i].start_seq < slots_[best].start_seq) best = i;
    }
    return best;
}

std::uint32_t VoiceAllocator::pick_fading_spare_to_kill() const noexcept {
    // Reuse the spare closest to silence: fewest remaining fade frames, then lowest amplitude.
    std::uint32_t best = total_voice_slots;
    for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
        if (slots_[i].state != SlotState::fading) continue;
        if (best == total_voice_slots ||
            slots_[i].fade_remaining < slots_[best].fade_remaining ||
            (slots_[i].fade_remaining == slots_[best].fade_remaining &&
             slots_[i].amplitude < slots_[best].amplitude)) {
            best = i;
        }
    }
    return best;
}

std::uint32_t VoiceAllocator::find_mono_slot() const noexcept {
    for (std::uint32_t i = 0; i < total_voice_slots; ++i)
        if (slots_[i].state == SlotState::held || slots_[i].state == SlotState::sustained ||
            slots_[i].state == SlotState::released) return i;
    return total_voice_slots;
}

void VoiceAllocator::transition_to_fade(std::uint32_t victim, VoiceActionList& out) noexcept {
    if (victim >= total_voice_slots) return;
    if (fading_count() >= spare_voice_slots) {
        const std::uint32_t killed = pick_fading_spare_to_kill();
        if (killed < total_voice_slots) {
            slots_[killed] = SlotInfo{};
            out.push(VoiceAction{VoiceActionKind::kill, killed, 0, 0, 0, false});
        }
    }
    slots_[victim].state = SlotState::fading;
    slots_[victim].fade_remaining = steal_fade_frames;
    slots_[victim].occurrence = 0;
    out.push(VoiceAction{VoiceActionKind::fade, victim, slots_[victim].pitch, slots_[victim].velocity, 0, false});
}

void VoiceAllocator::push_held_key(unsigned pitch, unsigned velocity, std::uint64_t occurrence) noexcept {
    // Avoid duplicate occurrence in stack.
    for (std::size_t i = 0; i < held_stack_size_; ++i) {
        if (held_stack_[i].occurrence == occurrence) {
            for (std::size_t j = i + 1; j < held_stack_size_; ++j) held_stack_[j - 1] = held_stack_[j];
            --held_stack_size_;
            break;
        }
    }
    if (held_stack_size_ == held_stack_.size()) {
        for (std::size_t j = 1; j < held_stack_size_; ++j) held_stack_[j - 1] = held_stack_[j];
        --held_stack_size_;
    }
    held_stack_[held_stack_size_++] = HeldKey{pitch, velocity, occurrence};
}

bool VoiceAllocator::remove_held_key(std::uint64_t occurrence) noexcept {
    for (std::size_t i = 0; i < held_stack_size_; ++i) {
        if (held_stack_[i].occurrence == occurrence) {
            for (std::size_t j = i + 1; j < held_stack_size_; ++j) held_stack_[j - 1] = held_stack_[j];
            --held_stack_size_;
            return true;
        }
    }
    return false;
}

VoiceActionList VoiceAllocator::configure(PlayMode mode, std::int32_t voice_limit) noexcept {
    VoiceActionList out{};
    const PlayMode prev_mode = mode_;
    mode_ = mode;
    voice_limit_ = std::clamp(voice_limit, std::int32_t{1}, static_cast<std::int32_t>(max_active_voices));
    const std::uint32_t effective_limit =
        mode_ == PlayMode::poly ? static_cast<std::uint32_t>(voice_limit_) : 1u;

    if (mode_ != PlayMode::poly && prev_mode == PlayMode::poly) {
        // Switching from Poly to Mono/Legato: keep the most recent held voice (or sustained, or loudest released).
        std::uint32_t keeper = total_voice_slots;
        for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
            if (slots_[i].state != SlotState::held) continue;
            if (keeper == total_voice_slots || slots_[i].start_seq > slots_[keeper].start_seq) keeper = i;
        }
        if (keeper == total_voice_slots) {
            for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
                if (slots_[i].state != SlotState::sustained) continue;
                if (keeper == total_voice_slots || slots_[i].start_seq > slots_[keeper].start_seq) keeper = i;
            }
        }
        if (keeper == total_voice_slots) {
            for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
                if (slots_[i].state != SlotState::released) continue;
                if (keeper == total_voice_slots || slots_[i].amplitude > slots_[keeper].amplitude) keeper = i;
            }
        }
        // Rebuild held stack from physically held voices only so waiting keys never take pitch back.
        held_stack_size_ = 0;
        std::array<std::uint32_t, max_active_voices> held_indices{};
        std::size_t held_n = 0;
        for (std::uint32_t i = 0; i < total_voice_slots; ++i)
            if (slots_[i].state == SlotState::held && held_n < held_indices.size()) held_indices[held_n++] = i;
        std::sort(held_indices.begin(), held_indices.begin() + static_cast<std::ptrdiff_t>(held_n),
                  [&](std::uint32_t a, std::uint32_t b) { return slots_[a].start_seq < slots_[b].start_seq; });
        for (std::size_t i = 0; i < held_n; ++i) {
            const auto& s = slots_[held_indices[i]];
            push_held_key(s.pitch, s.velocity, s.occurrence);
        }
        if (keeper < total_voice_slots) has_last_mono_pitch_ = true;

        for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
            if (i != keeper && (slots_[i].state == SlotState::held || slots_[i].state == SlotState::sustained ||
                                slots_[i].state == SlotState::released)) {
                transition_to_fade(i, out);
            }
        }
        return out;
    }

    if (mode_ == PlayMode::poly && prev_mode != PlayMode::poly) {
        held_stack_size_ = 0;
        has_last_mono_pitch_ = false;
    }

    while (active_count() > effective_limit) {
        const std::uint32_t victim = pick_poly_victim();
        if (victim >= total_voice_slots) break;
        transition_to_fade(victim, out);
    }
    return out;
}

VoiceActionList VoiceAllocator::note_on(unsigned pitch, unsigned velocity, std::uint64_t occurrence) noexcept {
    VoiceActionList out{};

    if (mode_ == PlayMode::poly) {
        // Re-striking a pitch held only by the sustain pedal releases the waiting voice first.
        for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
            if (slots_[i].state == SlotState::sustained && slots_[i].pitch == pitch) {
                slots_[i].state = SlotState::released;
                out.push(VoiceAction{VoiceActionKind::release, i, slots_[i].pitch, slots_[i].velocity,
                                     slots_[i].occurrence, false});
            }
        }
        const auto limit = static_cast<std::uint32_t>(voice_limit_);
        if (active_count() >= limit) {
            const std::uint32_t victim = pick_poly_victim();
            if (victim < total_voice_slots) transition_to_fade(victim, out);
        }
        std::uint32_t slot_idx = lowest_free_slot();
        if (slot_idx >= total_voice_slots) {
            // Defensive fallback if all 40 slots were somehow busy: kill quietest fading spare.
            slot_idx = pick_fading_spare_to_kill();
            if (slot_idx < total_voice_slots) {
                slots_[slot_idx] = SlotInfo{};
                out.push(VoiceAction{VoiceActionKind::kill, slot_idx, 0, 0, 0, false});
            } else {
                return out;
            }
        }
        slots_[slot_idx] = SlotInfo{SlotState::held, pitch, velocity, occurrence, next_seq_++, 1.0f, 0};
        out.push(VoiceAction{VoiceActionKind::start, slot_idx, pitch, velocity, occurrence, false});
        return out;
    }

    // Mono or Legato mode: one active voice, last-note priority (physically held keys only).
    const bool overlapping = held_stack_size_ > 0u;
    push_held_key(pitch, velocity, occurrence);
    const std::uint32_t mono_slot = find_mono_slot();

    if (mode_ == PlayMode::mono) {
        const bool should_glide = has_last_mono_pitch_;
        has_last_mono_pitch_ = true;
        if (mono_slot < total_voice_slots) {
            slots_[mono_slot].state = SlotState::held;
            slots_[mono_slot].pitch = pitch;
            slots_[mono_slot].velocity = velocity;
            slots_[mono_slot].occurrence = occurrence;
            slots_[mono_slot].start_seq = next_seq_++;
            out.push(VoiceAction{VoiceActionKind::retrigger_mono, mono_slot, pitch, velocity, occurrence, should_glide});
            return out;
        }
        std::uint32_t slot_idx = lowest_free_slot();
        if (slot_idx >= total_voice_slots) {
            slot_idx = pick_fading_spare_to_kill();
            slots_[slot_idx] = SlotInfo{};
            out.push(VoiceAction{VoiceActionKind::kill, slot_idx, 0, 0, 0, false});
        }
        slots_[slot_idx] = SlotInfo{SlotState::held, pitch, velocity, occurrence, next_seq_++, 1.0f, 0};
        out.push(VoiceAction{VoiceActionKind::start, slot_idx, pitch, velocity, occurrence, should_glide});
        return out;
    }

    // Legato mode
    has_last_mono_pitch_ = true;
    if (overlapping && mono_slot < total_voice_slots && slots_[mono_slot].state == SlotState::held) {
        slots_[mono_slot].pitch = pitch;
        slots_[mono_slot].velocity = velocity;
        slots_[mono_slot].occurrence = occurrence;
        slots_[mono_slot].start_seq = next_seq_++;
        out.push(VoiceAction{VoiceActionKind::change_pitch, mono_slot, pitch, velocity, occurrence, true});
        return out;
    }

    // Non-overlapping note in Legato mode (including over a pedal-waiting or released voice): fade old and start fresh.
    if (mono_slot < total_voice_slots) transition_to_fade(mono_slot, out);
    std::uint32_t slot_idx = lowest_free_slot();
    if (slot_idx >= total_voice_slots) {
        slot_idx = pick_fading_spare_to_kill();
        slots_[slot_idx] = SlotInfo{};
        out.push(VoiceAction{VoiceActionKind::kill, slot_idx, 0, 0, 0, false});
    }
    slots_[slot_idx] = SlotInfo{SlotState::held, pitch, velocity, occurrence, next_seq_++, 1.0f, 0};
    out.push(VoiceAction{VoiceActionKind::start, slot_idx, pitch, velocity, occurrence, false});
    return out;
}

VoiceActionList VoiceAllocator::note_off(unsigned /*pitch*/, std::uint64_t occurrence) noexcept {
    VoiceActionList out{};

    if (mode_ == PlayMode::poly) {
        for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
            if (slots_[i].state == SlotState::held && slots_[i].occurrence == occurrence) {
                if (sustain_down_) {
                    slots_[i].state = SlotState::sustained;
                } else {
                    slots_[i].state = SlotState::released;
                    out.push(VoiceAction{VoiceActionKind::release, i, slots_[i].pitch, slots_[i].velocity, occurrence, false});
                }
                return out;
            }
        }
        return out; // Unmatched note-off ignored (normal after reset()).
    }

    // Mono / Legato
    const bool was_top = held_stack_size_ > 0u && held_stack_[held_stack_size_ - 1u].occurrence == occurrence;
    if (!remove_held_key(occurrence)) return out; // Unmatched note-off ignored.

    if (!was_top) return out; // Released an older key beneath the active top key.

    const std::uint32_t mono_slot = find_mono_slot();
    if (mono_slot >= total_voice_slots) return out;

    if (held_stack_size_ == 0u) {
        if (sustain_down_) {
            slots_[mono_slot].state = SlotState::sustained;
        } else {
            slots_[mono_slot].state = SlotState::released;
            out.push(VoiceAction{VoiceActionKind::release, mono_slot, slots_[mono_slot].pitch, slots_[mono_slot].velocity,
                                 occurrence, false});
        }
        return out;
    }

    // Return to the most recent still-physically-held note.
    const HeldKey& next = held_stack_[held_stack_size_ - 1u];
    slots_[mono_slot].state = SlotState::held;
    slots_[mono_slot].pitch = next.pitch;
    slots_[mono_slot].velocity = next.velocity;
    slots_[mono_slot].occurrence = next.occurrence;
    slots_[mono_slot].start_seq = next_seq_++;
    const auto kind = mode_ == PlayMode::mono ? VoiceActionKind::retrigger_mono : VoiceActionKind::change_pitch;
    out.push(VoiceAction{kind, mono_slot, next.pitch, next.velocity, next.occurrence, true});
    return out;
}

VoiceActionList VoiceAllocator::set_sustain(bool down) noexcept {
    VoiceActionList out{};
    if (down == sustain_down_) return out;
    sustain_down_ = down;
    if (!down) {
        for (std::uint32_t i = 0; i < total_voice_slots; ++i) {
            if (slots_[i].state == SlotState::sustained) {
                slots_[i].state = SlotState::released;
                out.push(VoiceAction{VoiceActionKind::release, i, slots_[i].pitch, slots_[i].velocity,
                                     slots_[i].occurrence, false});
            }
        }
    }
    return out;
}

void VoiceAllocator::set_amplitude(std::uint32_t slot, float amplitude) noexcept {
    if (slot < total_voice_slots) slots_[slot].amplitude = amplitude;
}

void VoiceAllocator::finish_slot(std::uint32_t slot) noexcept {
    if (slot < total_voice_slots) slots_[slot] = SlotInfo{};
}

void VoiceAllocator::advance_fades(std::uint32_t frames) noexcept {
    for (auto& s : slots_) {
        if (s.state != SlotState::fading) continue;
        if (frames >= s.fade_remaining) s = SlotInfo{};
        else s.fade_remaining -= frames;
    }
}

} // namespace kj::native::wave_synth_detail
