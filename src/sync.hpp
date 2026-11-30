// Motor de sincronizacao. C++ puro: o GD entra so pela interface World.
//
// Regras (garantem que todos terminam com a mesma fase):
//  - O host define UMA ordem global. Tudo que ele aceita vai para todos, inclusive para quem enviou.
//  - "canon" = estado da fase segundo essa ordem. Todo mundo atualiza o canon na mesma ordem,
//    entao o hash do canon tem que bater; se nao bater, o cliente pede um snapshot (resync).
//  - Edicao local aparece na hora (otimista). Enquanto uma edicao minha nao voltou do host
//    (pending), ignoro edicoes alheias no mesmo objeto: a minha foi ordenada depois e vence.
//  - Delete sempre vence. M/R de objeto que o host nao tem sao descartados.
#pragma once
#include "protocol.hpp"

#include <deque>
#include <functional>
#include <unordered_map>

namespace lc {

struct World {
    virtual ~World() = default;
    // A/M criam ou substituem, R remove. false = o jogo nao conseguiu aplicar.
    virtual bool apply(Op const& op) = 0;
    virtual void clearAll() = 0;
    virtual size_t count() const = 0;
};

class SyncEngine {
public:
    static constexpr uint32_t kHostId = 1;
    // to = id do cliente, ou 0 para todos (host) / para o host (cliente)
    using SendFn = std::function<void(uint32_t to, char type, std::string payload)>;

    explicit SyncEngine(SendFn send) : m_send(std::move(send)) {}

    void startHost() { m_host = true; m_myId = kHostId; }
    void startClient(uint32_t myId) { m_host = false; m_myId = myId; }
    bool isHost() const { return m_host; }
    uint32_t myId() const { return m_myId; }
    uint64_t newId() { return (uint64_t(m_myId) << 32) | ++m_counter; }

    // Host: registra objetos que ja existiam na fase.
    void seed(uint64_t id, std::string data) { setCanon(id, std::move(data)); }

    // Edicoes feitas aqui (ja aplicadas no World).
    void localOps(std::vector<Op> ops) {
        if (ops.empty()) return;
        if (m_host) {
            for (auto& op : ops) updateCanon(op);
            broadcastOps(kHostId, ops);
        } else {
            for (auto& op : ops) ++m_pending[op.id];
            m_send(0, msg::Ops, encodeOps(ops));
        }
    }

    // Host: ops recebidas de um cliente.
    void clientOps(uint32_t clientId, std::vector<Op> ops) {
        std::vector<Op> accepted, dropped;
        for (auto& op : ops) {
            bool exists = m_canon.contains(op.id);
            bool ok = op.kind == 'S' ? true : op.kind == 'A' ? (!exists && creatorOf(op.id) == clientId) : exists;
            if (!ok) {
                // objeto ja nao existe aqui: avisa so quem enviou, para ele remover e limpar o pending
                if (op.kind != 'A') dropped.push_back({'R', op.id, {}});
                continue;
            }
            updateCanon(op);
            m_queue.push_back({Item::Apply, clientId, op});
            accepted.push_back(std::move(op));
        }
        if (!accepted.empty()) broadcastOps(clientId, accepted);
        if (!dropped.empty()) m_send(clientId, msg::Ops, "0\n" + encodeOps(dropped));
    }

    // Cliente: mensagens do host, na ordem em que chegaram.
    void hostOps(uint32_t origin, std::vector<Op> ops) {
        for (auto& op : ops) m_queue.push_back({Item::Apply, origin, std::move(op)});
    }
    void hostSnapshot(std::vector<Op> ops) {
        m_queue.push_back({Item::Reset});
        for (auto& op : ops) m_queue.push_back({Item::Apply, 0, std::move(op)});
        m_resyncRequested = false;
    }
    void hostHash(uint64_t h) { m_queue.push_back({Item::Hash, 0, {}, h}); }

    // Host
    std::string snapshotOps() const {
        std::string out;
        for (auto& [id, data] : m_canon) appendOp(out, {id == kSettingsId ? 'S' : 'A', id, data});
        return out;
    }
    uint64_t hash() const { return m_hash; }
    size_t objectCount() const { return m_canon.size() - m_canon.contains(kSettingsId); }
    std::string const* settings() const {
        auto it = m_canon.find(kSettingsId);
        return it == m_canon.end() ? nullptr : &it->second;
    }

    // Host voltando ao editor (Save and Play): refaz o mundo inteiro a partir do canon.
    // A lista de objetos e montada so quando o Reset e processado: o que o host criar enquanto isso tambem volta.
    void hostReload() {
        m_queue.clear();
        m_queue.push_back({Item::Reset});
    }
    // Cliente voltando ao editor: descarta a fila e espera o snapshot que a sessao vai pedir.
    void clientReload() {
        m_queue.clear();
        m_awaitSnapshot = true;
        m_resyncRequested = true;
    }

    // Aplica a fila no World, no maximo `budget` itens por chamada (evita travar o frame).
    void process(World& world, size_t budget) {
        while (budget-- && !m_queue.empty()) {
            auto item = std::move(m_queue.front());
            m_queue.pop_front();
            if (m_awaitSnapshot && item.kind != Item::Reset) continue;
            switch (item.kind) {
            case Item::Reset:
                world.clearAll();
                m_awaitSnapshot = false;
                ++m_resets;
                if (m_host) { // host: o canon e a verdade, so o mundo e refeito a partir dele
                    std::vector<Item> rebuild;
                    for (auto& [id, data] : m_canon) rebuild.push_back({Item::Apply, 0, {id == kSettingsId ? 'S' : 'M', id, {}}});
                    m_queue.insert(m_queue.begin(), rebuild.begin(), rebuild.end());
                    break;
                }
                m_canon.clear();
                m_pending.clear();
                m_hash = 0;
                break;
            case Item::Hash:
                // canon divergiu, ou o jogo perdeu/ganhou objetos sem passar pelo protocolo
                if (item.hash != m_hash || (m_pending.empty() && world.count() != objectCount()))
                    requestResync();
                break;
            case Item::Apply:
                if (m_host) {
                    // o host aplica o valor ATUAL do canon, nao o da op: se ele mesmo editou ou
                    // apagou o objeto depois que a op entrou na fila, o canon ja reflete isso
                    auto it = m_canon.find(item.op.id);
                    if (it == m_canon.end()) applyTo(world, {'R', item.op.id, {}});
                    else applyTo(world, {item.op.id == kSettingsId ? 'S' : 'M', item.op.id, it->second});
                    break;
                }
                updateCanon(item.op);
                if (shouldApply(item)) applyTo(world, item.op);
                break;
            }
        }
    }

    bool idle() const { return m_queue.empty(); }
    // quantos mundos ja foram refeitos (snapshot/reload): a sessao espera esse numero subir
    uint64_t resets() const { return m_resets; }
    bool awaitingSnapshot() const { return m_awaitSnapshot; }
    size_t queued() const { return m_queue.size(); }

    // Cliente: true uma vez quando precisa pedir snapshot ao host.
    bool takeResyncRequest() { return std::exchange(m_resyncWanted, false); }

private:
    struct Item {
        enum Kind { Apply, Reset, Hash } kind;
        uint32_t origin = 0;
        Op op;
        uint64_t hash = 0;
    };

    bool shouldApply(Item const& item) {
        auto it = m_pending.find(item.op.id);
        bool mine = item.origin == m_myId;
        if (item.op.kind == 'R' && !mine) {
            if (it != m_pending.end()) m_pending.erase(it);
            return true;
        }
        if (it == m_pending.end()) return true; // sem versao local pendente: aplica (inclusive meu eco apos resync)
        if (mine && --it->second == 0) m_pending.erase(it);
        return false;
    }

    void applyTo(World& world, Op const& op) {
        if (!world.apply(op)) requestResync();
    }

    void requestResync() {
        if (m_host || m_resyncRequested) return;
        m_resyncRequested = true;
        m_resyncWanted = true;
    }

    void broadcastOps(uint32_t origin, std::vector<Op> const& ops) {
        m_send(0, msg::Ops, std::to_string(origin) + "\n" + encodeOps(ops));
    }

    void updateCanon(Op const& op) {
        if (op.kind == 'R') eraseCanon(op.id);
        else setCanon(op.id, op.data);
    }
    void setCanon(uint64_t id, std::string data) {
        eraseCanon(id);
        m_hash += objectHash(id, data);
        m_canon.emplace(id, std::move(data));
    }
    void eraseCanon(uint64_t id) {
        if (auto it = m_canon.find(id); it != m_canon.end()) {
            m_hash -= objectHash(id, it->second);
            m_canon.erase(it);
        }
    }

    SendFn m_send;
    bool m_host = false;
    uint32_t m_myId = 0;
    uint32_t m_counter = 0;
    std::unordered_map<uint64_t, std::string> m_canon;
    std::unordered_map<uint64_t, int> m_pending;
    std::deque<Item> m_queue;
    uint64_t m_hash = 0;
    bool m_resyncRequested = false;
    bool m_resyncWanted = false;
    bool m_awaitSnapshot = false;
    uint64_t m_resets = 0;
};

} // namespace lc
