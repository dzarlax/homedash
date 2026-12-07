#pragma once

// Voice-gateway notice cards, as served by Bridge GET /api/notice/v1/current.
// Pure C++ (no LVGL, no ESP-IDF) so the host tests can exercise it.
// Notice text is family calendar data: never log it.

#include <stddef.h>
#include <stdint.h>

namespace notice {

constexpr int kMaxCards = 4;
constexpr int kMaxDismissed = 8;
constexpr size_t kIdCap = 21;      // 20 chars + NUL
constexpr size_t kTitleCap = 201;  // 200 bytes + NUL
constexpr size_t kBodyCap = 1001;  // 1000 bytes + NUL

enum Urgency : uint8_t { Info = 0, Normal = 1, Urgent = 2 };

struct Card {
    char id[kIdCap];
    uint64_t rev;
    Urgency urgency;
    bool truncated;
    char title[kTitleCap];
    char body[kBodyCap];
    uint64_t deadline_ms; // local monotonic time at which the card hides
};

struct List {
    Card cards[kMaxCards];
    int count;
};

// Parses a Bridge response. Cards are sorted most urgent first; the Bridge's
// order (newest first) breaks ties. Invalid cards are skipped; a malformed
// document returns false and leaves *out empty.
bool parse(const char *json, uint64_t now_ms, List *out);

struct Dismissed {
    char id[kIdCap];
    uint64_t rev;
    uint64_t deadline_ms;
};

// Display-side state: the latest list plus local touch dismissals. A dismissed
// card stays hidden until it expires or the Bridge sends a newer revision.
class Model {
public:
    void clear();
    // Replaces the list. Returns true when the visible card changed.
    bool replace(const List &list, uint64_t now_ms);
    // Drops expired cards. Returns true when the visible card changed.
    bool expire(uint64_t now_ms);
    // The card to show, or nullptr.
    const Card *current(uint64_t now_ms) const;
    // Visible cards, including the current one.
    int visible_count(uint64_t now_ms) const;
    bool dismiss_current(uint64_t now_ms);

private:
    bool hidden(const Card &card, uint64_t now_ms) const;
    const Card *current_locked(uint64_t now_ms) const;
    List list_{};
    Dismissed dismissed_[kMaxDismissed]{};
    int dismissed_count_ = 0;
};

// Identity of what is on screen; used to avoid redundant redraws.
bool same_card(const Card *a, const Card *b);

} // namespace notice
