// Protocolo do Live Collab. C++ puro (sem GD/Geode) para poder ser testado sozinho.
//
// Frame TCP: [u32 tamanho LE][1 byte tipo][payload]
// Ops (uma por linha):  "A <id hex> <objeto>"  "M <id hex> <objeto>"  "R <id hex>"  "S 1 <configuracoes>"
#pragma once
#include <charconv>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace lc {

constexpr uint32_t kProtoVersion = 3; // 3: configuracoes ao vivo, status/ping, jogar sem sair da sala
constexpr size_t kMaxFrame = 32 * 1024 * 1024;
constexpr size_t kMaxObjectString = 64 * 1024;
constexpr int kMaxPlayers = 5;

namespace msg {
    constexpr char Hello = 'H';    // C->S  "proto\nnome\nsenha"
    constexpr char Welcome = 'W';  // S->C  "meuId"
    constexpr char Reject = 'J';   // S->C  motivo
    constexpr char Snapshot = 'L'; // S->C  ops (S + A): a fase inteira
    constexpr char Ops = 'O';      // C->S ops | S->C "origem\n" + ops
    constexpr char Hash = 'X';     // S->C  "hash"
    constexpr char Resync = 'Q';   // C->S  (vazio)
    constexpr char Peers = 'P';    // S->C  "id estado ping nome\n..."
    constexpr char Cursor = 'C';   // C->S "x y" | S->C "id x y"
    constexpr char Ghost = 'G';    // C->S "x y rot icone cor1 cor2" | S->C "id ..." (jogando o playtest)
    constexpr char State = 'T';    // C->S estado: E editando, T testando (playtest), J jogando (Save and Play)
    constexpr char Ping = 'Z';     // S->C "ms" | C->S eco do mesmo valor
}

// As configuracoes da fase (modo, velocidade, mini, musica, cores...) viajam como um "objeto"
// com id fixo: mesma ordem, mesmo hash e mesmo resync dos objetos.
constexpr uint64_t kSettingsId = 1;

struct Op {
    char kind = 0; // 'A' add, 'M' modify, 'R' remove, 'S' configuracoes da fase (id sempre kSettingsId)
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

// "a b c ..." de inteiros; false se a quantidade ou algum numero for invalido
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

// Hash de um objeto para o hash da fase (soma comutativa: ordem nao importa).
inline uint64_t objectHash(uint64_t id, std::string_view str) {
    return fnv1a(str, fnv1a(std::string_view(reinterpret_cast<char const*>(&id), sizeof id)));
}

// String de objeto do GD: "1,<id>,2,<x>,...". Rejeita o que poderia quebrar o parser do jogo
// ou o protocolo; nao valida cada valor (alguns campos do GD tem formatos proprios).
inline bool validObjectString(std::string_view s) {
    if (s.size() < 3 || s.size() > kMaxObjectString) return false;
    if (s.find_first_of(";\n\r") != std::string_view::npos) return false;
    for (unsigned char c : s) if (c < 0x20) return false; // UTF-8 (textos) e permitido
    if (!s.starts_with("1,")) return false;
    auto rest = s.substr(2);
    int objId;
    return parseNum(rest.substr(0, rest.find(',')), objId) && objId >= 1 && objId <= 9999;
}

// Configuracoes: "header<TAB>songID,audioTrack<TAB>songIDs<TAB>sfxIDs". So nao podem quebrar o protocolo.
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

// Decodifica e valida. Qualquer linha invalida invalida o lote inteiro (dado nao confiavel).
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

// Nome exibido: ate 20 caracteres imprimiveis, sem quebrar o protocolo.
inline std::string sanitizeName(std::string_view s) {
    std::string out;
    for (unsigned char c : s) {
        if (out.size() >= 20) break;
        if (c >= 0x20 && c <= 0x7e) out += static_cast<char>(c);
    }
    return out.empty() ? "Jogador" : out;
}

} // namespace lc
