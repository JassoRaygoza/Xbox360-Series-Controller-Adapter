#ifndef WIRELESS_CORE_H
#define WIRELESS_CORE_H

#include <stdint.h>
#include <string.h>
#include <stdio.h>

namespace Wireless {

const unsigned ControllerCount = 4;
const unsigned ReportBytes = 11;
const unsigned MaxTextBytes = 256;
const unsigned MaxControlBytes = 125;
const unsigned SnapshotAttempts = 8;
const unsigned MaxFrameHeaderBytes = 14;
enum Opcode { Continuation = 0, Text = 1, Close = 8, Ping = 9, Pong = 10 };

struct Message {
    unsigned slot;
    bool remove;
    unsigned char report[ReportBytes];
};

inline int Hex(unsigned char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline bool Decode(const unsigned char* text, unsigned length, Message& result) {
    // Current PC reports (including disconnect) are 20 hex chars. Accept the
    // full 11-byte legacy report and the status/index-only disconnect as well.
    if (length != 20 && length != 22 && length != 2) return false;
    if ((text[0] != '0' && text[0] != '1') || text[1] < '0' || text[1] > '3')
        return false;
    if (length == 2 && text[0] != '1') return false;

    Message next;
    memset(&next, 0, sizeof(next));
    next.slot = text[1] - '0';
    next.remove = text[0] == '1';
    for (unsigned i = 0; i < length; i += 2) {
        int high = Hex(text[i]);
        int low = Hex(text[i + 1]);
        if (high < 0 || low < 0) return false;
        next.report[i / 2] = (unsigned char)((high << 4) | low);
    }
    result = next;
    return true;
}

// Bounded TCP accumulator. No allocation; callbacks only see complete messages.
class Stream {
    unsigned char buffer_[MaxTextBytes + MaxFrameHeaderBytes];
    unsigned char text_[MaxTextBytes];
    unsigned used_;
    unsigned textSize_;
    bool fragmented_;

public:
    typedef bool (*Callback)(void*, unsigned, const unsigned char*, unsigned);

    Stream() { Reset(); }

    void Reset() {
        used_ = 0;
        textSize_ = 0;
        fragmented_ = false;
    }

    bool Feed(const unsigned char* bytes, unsigned length, Callback callback, void* context) {
        for (unsigned input = 0; input < length; ++input) {
            if (used_ == sizeof(buffer_)) return false;
            buffer_[used_++] = bytes[input];
            if (used_ < 2) continue;

            const unsigned opcode = buffer_[0] & 15;
            const bool finalFrame = (buffer_[0] & 128) != 0;
            const bool masked = (buffer_[1] & 128) != 0;
            if ((buffer_[0] & 0x70) || (opcode != Continuation && opcode != Text &&
                opcode != Close && opcode != Ping && opcode != Pong)) return false;

            unsigned payloadLength = buffer_[1] & 127;
            unsigned offset = 2;
            if (payloadLength == 126) {
                if (used_ < 4) continue;
                payloadLength = (buffer_[2] << 8) | buffer_[3];
                offset = 4;
            } else if (payloadLength == 127) {
                if (used_ < 10) continue;
                // Reject high bytes before narrowing the 64-bit wire length.
                for (unsigned i = 2; i < 8; ++i)
                    if (buffer_[i]) return false;
                payloadLength = (buffer_[8] << 8) | buffer_[9];
                offset = 10;
            }
            if (payloadLength > MaxTextBytes ||
                (opcode >= Close && (!finalFrame || payloadLength > MaxControlBytes)))
                return false;
            if (masked) offset += 4;
            if (used_ < offset + payloadLength) continue;

            unsigned char payload[MaxTextBytes];
            for (unsigned i = 0; i < payloadLength; ++i) {
                unsigned char mask = masked ? buffer_[offset - 4 + i % 4] : 0;
                payload[i] = buffer_[offset + i] ^ mask;
            }
            used_ = 0;
            if (opcode == Close) return false;
            if (opcode >= Close) {
                if (!callback(context, opcode, payload, payloadLength)) return false;
                continue;
            }

            if (opcode == Text) {
                if (fragmented_) return false;
                textSize_ = 0;
            } else if (!fragmented_) {
                return false;
            }
            if (textSize_ + payloadLength > sizeof(text_)) return false;
            memcpy(text_ + textSize_, payload, payloadLength);
            textSize_ += payloadLength;
            fragmented_ = !finalFrame;
            if (finalFrame) {
                if (!callback(context, Text, text_, textSize_)) return false;
                textSize_ = 0;
            }
        }
        return true;
    }
};

#ifdef _XBOX
inline int32_t Load(volatile int32_t* address) {
    return InterlockedCompareExchange((volatile LONG*)address, 0, 0);
}
inline void Save(volatile int32_t* address, int32_t value) {
    InterlockedExchange((volatile LONG*)address, value);
}
#else
inline int32_t Load(volatile int32_t* address) {
    return __atomic_load_n(address, __ATOMIC_SEQ_CST);
}
inline void Save(volatile int32_t* address, int32_t value) {
    __atomic_store_n(address, value, __ATOMIC_SEQ_CST);
}
#endif

struct Snapshot {
    bool active;
    unsigned user;
    unsigned generation;
    unsigned char report[ReportBytes];
};

// One network writer. Every data word and the sequence are atomic. A reader
// never waits for a preempted writer or accepts a partially published report.
class Store {
    struct Slot {
        volatile int32_t sequence;
        volatile int32_t metadata;
        volatile int32_t words[3];
    } slots_[ControllerCount];

public:
    Store() { memset(slots_, 0, sizeof(slots_)); }

    bool Publish(unsigned slot, unsigned user, const unsigned char* report, bool active) {
        if (slot >= ControllerCount || (active && user >= ControllerCount)) return false;
        Slot& target = slots_[slot];
        const uint32_t previous = (uint32_t)Load(&target.metadata);
        uint32_t generation = previous >> 9;
        if (active && (!(previous & 0x100) || (previous & 255) != user)) {
            if (generation == 0x7fffff) return false; // Never reuse a binding identity.
            ++generation;
        }
        int32_t sequence = Load(&target.sequence);
        Save(&target.sequence, (int32_t)((uint32_t)sequence + 1));

        unsigned char bytes[12] = {0};
        if (report) memcpy(bytes, report, ReportBytes);
        for (unsigned i = 0; i < 3; ++i) {
            int32_t word;
            memcpy(&word, bytes + 4 * i, 4);
            Save(&target.words[i], word);
        }
        Save(&target.metadata, (int32_t)((generation << 9) | (active ? 0x100 | user : 0)));
        Save(&target.sequence, (int32_t)((uint32_t)sequence + 2));
        return true;
    }

    bool Read(unsigned slot, Snapshot& result) {
        if (slot >= ControllerCount) return false;
        Slot& source = slots_[slot];
        for (unsigned attempt = 0; attempt < SnapshotAttempts; ++attempt) {
            int32_t before = Load(&source.sequence);
            if (before & 1) continue;

            Snapshot next;
            int32_t metadata = Load(&source.metadata);
            unsigned char bytes[12];
            for (unsigned i = 0; i < 3; ++i) {
                int32_t word = Load(&source.words[i]);
                memcpy(bytes + 4 * i, &word, 4);
            }
            if (before != Load(&source.sequence)) continue;
            next.active = (metadata & 0x100) != 0;
            next.user = metadata & 255;
            next.generation = (uint32_t)metadata >> 9;
            memcpy(next.report, bytes, ReportBytes);
            result = next;
            return !next.active || next.user < ControllerCount;
        }
        return false;
    }
};

// Worker-only output cursor. Later values cannot overwrite an unsent tail.
class Outbound {
    unsigned char frame_[MaxControlBytes + 6];
    unsigned length_;
    unsigned offset_;
    uint32_t lastProgress_;

public:
    Outbound() { Reset(); }

    void Reset() {
        length_ = 0;
        offset_ = 0;
        lastProgress_ = 0;
    }
    bool Pending() const { return offset_ < length_; }
    const unsigned char* Data() const { return frame_ + offset_; }
    unsigned Remaining() const { return length_ - offset_; }

    bool Queue(unsigned opcode, const unsigned char* text, unsigned length,
               const unsigned char mask[4], uint32_t now) {
        if (Pending() || length > MaxControlBytes) return false;
        frame_[0] = (unsigned char)(0x80 | opcode);
        frame_[1] = (unsigned char)(0x80 | length);
        memcpy(frame_ + 2, mask, 4);
        for (unsigned i = 0; i < length; ++i)
            frame_[6 + i] = text[i] ^ mask[i % 4];
        length_ = length + 6;
        offset_ = 0;
        lastProgress_ = now;
        return true;
    }

    bool QueueVibration(unsigned user, unsigned short left, unsigned short right,
                        const unsigned char mask[4], uint32_t now) {
        if (user >= ControllerCount) return false;
        char text[32];
        int length = sprintf(text, "V:%u:%u:%u", user, (unsigned)left, (unsigned)right);
        return Queue(Text, (const unsigned char*)text, (unsigned)length, mask, now);
    }

    bool Accept(unsigned length, uint32_t now) {
        if (!length || length > Remaining()) return false;
        offset_ += length;
        lastProgress_ = now;
        return true;
    }

    bool Stalled(uint32_t now, uint32_t limit) const {
        return Pending() && (uint32_t)(now - lastProgress_) >= limit;
    }
};

} // namespace Wireless
#endif
