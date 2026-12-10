// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "../osk_ipc.hpp"

#include <array>
#include <cstddef>
#include <cstdint>

namespace deckglide::osk {

// History side-effect to apply exactly once when a queued command is delivered.
enum class PendingHistory : uint8_t {
    None       = 0,
    RecordKey  = 1, // TypedHistory::record_key(code, shifted, non_shift)
    PopWord    = 2, // TypedHistory::pop_word() (WORD_DELETE)
};

struct PendingCmd {
    deckglide::OskCommand cmd{};
    PendingHistory history = PendingHistory::None;
    bool shifted   = false; // RecordKey only: OSK_MOD_SHIFT was set
    bool non_shift = false; // RecordKey only: Ctrl/Alt/Meta/RAlt was set
};

// Bounded FIFO for OSK->daemon commands that could not be sent immediately
// (daemon busy/restarting/reconnect gap). Drop-oldest on overflow with a
// counter; a dropped entry is never delivered and its history effect is
// discarded with it, so TypedHistory never gains phantom text.
class CmdRetryQueue {
public:
    static constexpr size_t kCapacity = 128;

    // Returns true if an existing entry was dropped to make room.
    bool push(const PendingCmd& p) {
        if (count_ == kCapacity) {
            buf_[head_] = p;
            head_ = (head_ + 1) % kCapacity;
            tail_ = head_;
            ++dropped_;
            return true;
        }
        buf_[tail_] = p;
        tail_ = (tail_ + 1) % kCapacity;
        ++count_;
        return false;
    }

    const PendingCmd& front() const { return buf_[head_]; }
    const PendingCmd& at(size_t i) const { return buf_[(head_ + i) % kCapacity]; }

    void pop_front() {
        if (count_ == 0) return;
        head_ = (head_ + 1) % kCapacity;
        --count_;
    }

    bool empty() const { return count_ == 0; }
    size_t size() const { return count_; }
    uint64_t dropped() const { return dropped_; }
    void clear() { head_ = tail_ = count_ = 0; dropped_ = 0; }

private:
    std::array<PendingCmd, kCapacity> buf_{};
    size_t head_ = 0, tail_ = 0, count_ = 0;
    uint64_t dropped_ = 0;
};

// Deliver queued commands in FIFO order. send_fn(cmd) attempts one bounded
// send; on success apply_fn(entry) runs (history effect) and the entry is
// popped, so each effect fires exactly once at delivery time. Stops at the
// first send failure (head stays queued, preserving order vs newer keys) or
// after max_deliver successes. Returns the number delivered.
template <typename SendFn, typename ApplyFn>
int flush_pending_cmds(CmdRetryQueue& q, SendFn&& send_fn, ApplyFn&& apply_fn,
                       int max_deliver = 16) {
    int delivered = 0;
    while (!q.empty() && delivered < max_deliver) {
        const PendingCmd& front = q.front();
        if (!send_fn(front.cmd)) break;
        apply_fn(front);
        q.pop_front();
        ++delivered;
    }
    return delivered;
}

} // namespace deckglide::osk
