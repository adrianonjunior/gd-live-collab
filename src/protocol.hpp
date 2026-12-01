// Live Collab protocol. Plain C++ (no GD/Geode) so it can be tested on its own.
//
// TCP frame: [u32 length LE][1 byte type][payload]
// Ops (one per line):  "A <hex id> <object>"  "M <hex id> <object>"  "R <hex id>"  "S 1 <settings>"
#pragma once
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lc {

constexpr uint32_t kProtoVersion = 3; // 3: live settings, status/ping, play without leaving the room
constexpr size_t kMaxFrame = 32 * 1024 * 1024;
constexpr size_t kMaxObjectString = 64 * 1024;
constexpr int kMaxPlayers = 5;

namespace msg {
    constexpr char Hello = 'H';    // C->S  "proto\nname\npassword"
    constexpr char Welcome = 'W';  // S->C  "myId"
    constexpr char Reject = 'J';   // S->C  reason
    constexpr char Snapshot = 'L'; // S->C  ops (S + A): the whole level
    constexpr char Ops = 'O';      // C->S ops | S->C "origin\n" + ops
    constexpr char Hash = 'X';     // S->C  "hash"
    constexpr char Resync = 'Q';   // C->S  (empty)
    constexpr char Peers = 'P';    // S->C  "id state ping name\n..."
    constexpr char Cursor = 'C';   // C->S "x y" | S->C "id x y"
    constexpr char Ghost = 'G';    // C->S "x y rot icon color1 color2" | S->C "id ..." (while playing)
    constexpr char State = 'T';    // C->S state: E editing, T testing (playtest), J playing (Save and Play)
    constexpr char Ping = 'Z';     // S->C "ms" | C->S echo of the same value
}

// Level settings (mode, speed, mini, music, colors...) travel as an "object" with a fixed id:
// same ordering, same hash and same resync as objects.
constexpr uint64_t kSettingsId = 1;

struct Op {
    char kind = 0; // 'A' add, 'M' modify, 'R' remove, 'S' level settings (id always kSettingsId)
    uint64_t id = 0;
    std::string data;
};

inline std::vector<std::string_view> split(std::string_view s, char sep) {
    std::vector<std::string_view> out;
    size_t start = 0;
    while (true) {
        auto pos = s.find(sep, start);
        out.push_back(s.substr(start, pos == std::string_view::npos ? std::string_view::npos : pos - start));
        if (pos == std::string_view::npos) break;
        start = pos + 1;
    }
    return out;
}

template <class T>
inline bool parseNum(std::string_view s, T& out, int base = 10) {
    if (s.empty()) return false;
    auto [p, ec] = std::from_chars(s.data(), s.data() + s.size(), out, base);
    return ec == std::errc() && p == s.data() + s.size();
}

// "a b c ..." integers; false if the count or any number is invalid
inline bool parseInts(std::string_view s, std::vector<int>& out, size_t count) {
    out.clear();
    for (auto part : split(s, ' ')) {
        int v;
        if (!parseNum(part, v)) return false;
        out.push_back(v);
    }
    return out.size() == count;
}

inline uint64_t fnv1a(std::string_view s, uint64_t h = 1469598103934665603ull) {
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}

// Per-object hash for the level hash (commutative sum: order does not matter).
inline uint64_t objectHash(uint64_t id, std::string_view str) {
    return fnv1a(str, fnv1a(std::string_view(reinterpret_cast<char const*>(&id), sizeof id)));
}

// GD object string: "1,<id>,2,<x>,...". Rejects whatever could break the game's parser
// or the protocol; does not validate each value (some GD fields have their own formats).
inline bool validObjectString(std::string_view s) {
    if (s.size() < 3 || s.size() > kMaxObjectString) return false;
    if (s.find_first_of(";\n\r") != std::string_view::npos) return false;
    for (unsigned char c : s) if (c < 0x20) return false; // UTF-8 (text objects) is allowed
    if (!s.starts_with("1,")) return false;
    auto rest = s.substr(2);
    int objId;
    return parseNum(rest.substr(0, rest.find(',')), objId) && objId >= 1 && objId <= 9999;
}

// Settings: "header<TAB>songID,audioTrack<TAB>songIDs<TAB>sfxIDs". They just must not break the protocol.
inline bool validSettings(std::string_view s) {
    if (s.size() > kMaxFrame / 2 || s.find_first_of(";\n\r") != std::string_view::npos) return false;
    return split(s, '\t').size() == 4;
}

inline void appendOp(std::string& out, Op const& op) {
    char buf[32];
    auto [p, ec] = std::to_chars(buf, buf + sizeof buf, op.id, 16);
    out += op.kind;
    out += ' ';
    out.append(buf, p);
    if (op.kind != 'R') { out += ' '; out += op.data; }
    out += '\n';
}

inline std::string encodeOps(std::vector<Op> const& ops) {
    std::string out;
    for (auto& op : ops) appendOp(out, op);
    return out;
}

// Decodes and validates. Any invalid line invalidates the whole batch (untrusted data).
inline bool decodeOps(std::string_view text, std::vector<Op>& out) {
    for (auto line : split(text, '\n')) {
        if (line.empty()) continue;
        if (line.size() < 3 || line[1] != ' ') return false;
        Op op;
        op.kind = line[0];
        auto rest = line.substr(2);
        auto sp = rest.find(' ');
        auto idText = rest.substr(0, sp);
        if (!parseNum(idText, op.id, 16) || op.id == 0) return false;
        if (op.kind == 'R') {
            if (sp != std::string_view::npos) return false;
        } else if (op.kind == 'S') {
            if (sp == std::string_view::npos || op.id != kSettingsId) return false;
            auto data = rest.substr(sp + 1);
            if (!validSettings(data)) return false;
            op.data = data;
        } else if (op.kind == 'A' || op.kind == 'M') {
            if (sp == std::string_view::npos) return false;
            auto data = rest.substr(sp + 1);
            if (!validObjectString(data)) return false;
            op.data = data;
        } else {
            return false;
        }
        out.push_back(std::move(op));
    }
    return true;
}

inline uint32_t creatorOf(uint64_t id) { return static_cast<uint32_t>(id >> 32); }

// Display name: up to 20 printable characters, never breaking the protocol.
inline std::string sanitizeName(std::string_view s) {
    std::string out;
    for (unsigned char c : s) {
        if (out.size() >= 20) break;
        if (c >= 0x20 && c <= 0x7e) out += static_cast<char>(c);
    }
    return out.empty() ? "Player" : out;
}

} // namespace lc
