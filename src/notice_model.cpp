#include "notice_model.h"

#include <cJSON.h>
#include <math.h>
#include <string.h>

namespace notice {
namespace {

// Copies at most cap-1 bytes without splitting a UTF-8 sequence.
void copy_utf8(char *dst, size_t cap, const char *src) {
    size_t n = strlen(src);
    if (n >= cap) {
        n = cap - 1;
        while (n > 0 && (static_cast<unsigned char>(src[n]) & 0xC0) == 0x80) --n;
    }
    memcpy(dst, src, n);
    dst[n] = '\0';
}

bool valid_id(const char *id) {
    size_t n = strlen(id);
    if (n == 0 || n >= kIdCap) return false;
    for (size_t i = 0; i < n; ++i) {
        if ((id[i] < '0' || id[i] > '9') && !(i == 0 && id[i] == '-' && n > 1)) return false;
    }
    return true;
}

bool parse_urgency(const char *s, Urgency *out) {
    if (!strcmp(s, "urgent")) *out = Urgent;
    else if (!strcmp(s, "normal")) *out = Normal;
    else if (!strcmp(s, "info")) *out = Info;
    else return false;
    return true;
}

} // namespace

bool parse(const char *json, uint64_t now_ms, List *out) {
    memset(out, 0, sizeof(*out));
    if (!json) return false;
    cJSON *root = cJSON_Parse(json);
    if (!cJSON_IsObject(root)) {
        if (root) cJSON_Delete(root);
        return false;
    }
    cJSON *v = cJSON_GetObjectItem(root, "v");
    cJSON *items = cJSON_GetObjectItem(root, "notices");
    if (!cJSON_IsNumber(v) || v->valuedouble != 1 || !cJSON_IsArray(items)) {
        cJSON_Delete(root);
        return false;
    }
    cJSON *item = nullptr;
    cJSON_ArrayForEach(item, items) {
        if (out->count >= kMaxCards) break;
        cJSON *id = cJSON_GetObjectItem(item, "notice_id");
        cJSON *rev = cJSON_GetObjectItem(item, "rev");
        cJSON *urgency = cJSON_GetObjectItem(item, "urgency");
        cJSON *title = cJSON_GetObjectItem(item, "title");
        cJSON *body = cJSON_GetObjectItem(item, "body");
        cJSON *truncated = cJSON_GetObjectItem(item, "truncated");
        cJSON *expires = cJSON_GetObjectItem(item, "expires_in_ms");
        if (!cJSON_IsString(id) || !valid_id(id->valuestring) || !cJSON_IsNumber(rev) || rev->valuedouble < 0 ||
            !cJSON_IsString(urgency) || !cJSON_IsString(title) || !title->valuestring[0] ||
            !cJSON_IsNumber(expires) || !isfinite(expires->valuedouble) || expires->valuedouble < 1)
            continue;
        Card &c = out->cards[out->count];
        if (!parse_urgency(urgency->valuestring, &c.urgency)) continue;
        copy_utf8(c.id, sizeof(c.id), id->valuestring);
        c.rev = static_cast<uint64_t>(rev->valuedouble);
        copy_utf8(c.title, sizeof(c.title), title->valuestring);
        copy_utf8(c.body, sizeof(c.body), cJSON_IsString(body) ? body->valuestring : "");
        c.truncated = cJSON_IsTrue(truncated);
        // Bridge caps lifetime at 48 h; clamp defensively anyway.
        double ms = expires->valuedouble;
        if (ms > 48.0 * 3600 * 1000) ms = 48.0 * 3600 * 1000;
        c.deadline_ms = now_ms + static_cast<uint64_t>(ms);
        ++out->count;
    }
    cJSON_Delete(root);
    // Stable insertion sort by urgency; keeps the Bridge's newest-first order.
    for (int i = 1; i < out->count; ++i) {
        Card tmp = out->cards[i];
        int j = i - 1;
        while (j >= 0 && out->cards[j].urgency < tmp.urgency) {
            out->cards[j + 1] = out->cards[j];
            --j;
        }
        out->cards[j + 1] = tmp;
    }
    return true;
}

bool same_card(const Card *a, const Card *b) {
    if (!a || !b) return a == b;
    return !strcmp(a->id, b->id) && a->rev == b->rev;
}

void Model::clear() {
    memset(&list_, 0, sizeof(list_));
    memset(dismissed_, 0, sizeof(dismissed_));
    dismissed_count_ = 0;
}

bool Model::hidden(const Card &card, uint64_t now_ms) const {
    if (card.deadline_ms <= now_ms) return true;
    for (int i = 0; i < dismissed_count_; ++i) {
        if (!strcmp(dismissed_[i].id, card.id) && dismissed_[i].rev >= card.rev) return true;
    }
    return false;
}

const Card *Model::current_locked(uint64_t now_ms) const {
    for (int i = 0; i < list_.count; ++i) {
        if (!hidden(list_.cards[i], now_ms)) return &list_.cards[i];
    }
    return nullptr;
}

const Card *Model::current(uint64_t now_ms) const { return current_locked(now_ms); }

int Model::visible_count(uint64_t now_ms) const {
    int n = 0;
    for (int i = 0; i < list_.count; ++i) n += hidden(list_.cards[i], now_ms) ? 0 : 1;
    return n;
}

bool Model::replace(const List &list, uint64_t now_ms) {
    const Card *before = current_locked(now_ms);
    char id[kIdCap] = {};
    uint64_t rev = 0;
    bool had = before != nullptr;
    if (had) { memcpy(id, before->id, sizeof(id)); rev = before->rev; }
    list_ = list;
    expire(now_ms);
    const Card *after = current_locked(now_ms);
    if (!had || !after) return had != (after != nullptr);
    return strcmp(id, after->id) || rev != after->rev;
}

bool Model::expire(uint64_t now_ms) {
    bool changed = false;
    int w = 0;
    for (int i = 0; i < list_.count; ++i) {
        if (list_.cards[i].deadline_ms > now_ms) {
            if (w != i) list_.cards[w] = list_.cards[i];
            ++w;
        } else {
            changed = true;
        }
    }
    if (changed) {
        memset(&list_.cards[w], 0, sizeof(Card) * static_cast<size_t>(list_.count - w)); // wipe expired text
        list_.count = w;
    }
    int d = 0;
    for (int i = 0; i < dismissed_count_; ++i) {
        if (dismissed_[i].deadline_ms > now_ms) dismissed_[d++] = dismissed_[i];
    }
    dismissed_count_ = d;
    return changed;
}

bool Model::dismiss_current(uint64_t now_ms) {
    const Card *c = current_locked(now_ms);
    if (!c) return false;
    int slot = -1;
    for (int i = 0; i < dismissed_count_; ++i) {
        if (!strcmp(dismissed_[i].id, c->id)) { slot = i; break; }
    }
    if (slot < 0) {
        if (dismissed_count_ < kMaxDismissed) {
            slot = dismissed_count_++;
        } else {
            slot = 0; // evict the entry that expires first
            for (int i = 1; i < dismissed_count_; ++i)
                if (dismissed_[i].deadline_ms < dismissed_[slot].deadline_ms) slot = i;
        }
    }
    memcpy(dismissed_[slot].id, c->id, kIdCap);
    dismissed_[slot].rev = c->rev;
    dismissed_[slot].deadline_ms = c->deadline_ms;
    return true;
}

} // namespace notice
