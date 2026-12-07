/*
 * src/OrchestratorSubsystems.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include "cog0/OrchestratorSubsystems.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <random>
#include <sstream>

#ifdef _WIN32
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  define COG0_CLOSE_SOCK closesocket
#else
#  include <arpa/inet.h>
#  include <netdb.h>
#  include <sys/socket.h>
#  include <sys/time.h>
#  include <unistd.h>
#  define COG0_CLOSE_SOCK ::close
#endif

namespace cog0 {

// =========================================================================
// 1. CognitiveBridge
// =========================================================================

size_t CognitiveBridge::subscribe(BridgeChannel channel, Handler handler) {
    std::lock_guard<std::mutex> lk(_mutex);
    size_t id = _nextSubId++;
    _subs.push_back(Subscription{id, channel, std::move(handler)});
    return id;
}

void CognitiveBridge::unsubscribe(size_t subscriptionId) {
    std::lock_guard<std::mutex> lk(_mutex);
    _subs.erase(std::remove_if(_subs.begin(), _subs.end(),
                               [subscriptionId](const Subscription& s) {
                                   return s.id == subscriptionId;
                               }),
                _subs.end());
}

void CognitiveBridge::publish(BridgeChannel channel,
                              const std::string& sender,
                              const std::string& payload,
                              std::map<std::string, std::string> metadata) {
    BridgeMessage msg;
    msg.channel  = channel;
    msg.sender   = sender;
    msg.payload  = payload;
    msg.tick     = _tick.load();
    msg.metadata = std::move(metadata);

    std::vector<Handler> targets;
    {
        std::lock_guard<std::mutex> lk(_mutex);
        _history.push_back(msg);
        while (_history.size() > 256) _history.pop_front();
        for (const auto& s : _subs) {
            if (s.channel == channel && s.handler) targets.push_back(s.handler);
        }
    }
    _publishedCount.fetch_add(1, std::memory_order_relaxed);
    for (const auto& h : targets) {
        h(msg);
    }
}

uint64_t CognitiveBridge::advanceTick() {
    uint64_t t = _tick.fetch_add(1) + 1;
    uint64_t phase12 = ((t - 1) % 12) + 1;
    publish(BridgeChannel::COGNITIVE_STATE, "orchestrator",
            "tick=" + std::to_string(t) + " phase=" + std::to_string(phase12),
            {{"phase12", std::to_string(phase12)}});
    return t;
}

std::vector<BridgeMessage> CognitiveBridge::recentMessages(size_t maxCount) const {
    std::lock_guard<std::mutex> lk(_mutex);
    std::vector<BridgeMessage> out;
    if (_history.empty() || maxCount == 0) return out;
    size_t start = (_history.size() > maxCount) ? (_history.size() - maxCount) : 0;
    for (size_t i = start; i < _history.size(); ++i) out.push_back(_history[i]);
    return out;
}

// =========================================================================
// 2. SymbolicEvolver (MOSES-Style AST Program Synthesis)
// =========================================================================

double ExprNode::eval(const std::vector<double>& vars) const {
    auto safeChild = [&](size_t idx) -> double {
        return (idx < children.size() && children[idx]) ? children[idx]->eval(vars) : 0.0;
    };
    switch (kind) {
        case Kind::CONST: return value;
        case Kind::VAR:   return (varIdx < vars.size()) ? vars[varIdx] : 0.0;
        case Kind::ADD:   return safeChild(0) + safeChild(1);
        case Kind::SUB:   return safeChild(0) - safeChild(1);
        case Kind::MUL:   return safeChild(0) * safeChild(1);
        case Kind::GT:    return (safeChild(0) > safeChild(1)) ? 1.0 : 0.0;
        case Kind::AND:   return (safeChild(0) > 0.5 && safeChild(1) > 0.5) ? 1.0 : 0.0;
        case Kind::OR:    return (safeChild(0) > 0.5 || safeChild(1) > 0.5) ? 1.0 : 0.0;
        case Kind::NOT:   return (safeChild(0) > 0.5) ? 0.0 : 1.0;
        case Kind::IF:    return (safeChild(0) > 0.5) ? safeChild(1) : safeChild(2);
    }
    return 0.0;
}

size_t ExprNode::nodeCount() const {
    size_t total = 1;
    for (const auto& c : children) {
        if (c) total += c->nodeCount();
    }
    return total;
}

std::shared_ptr<ExprNode> ExprNode::clone() const {
    auto cp = std::make_shared<ExprNode>();
    cp->kind   = kind;
    cp->value  = value;
    cp->varIdx = varIdx;
    cp->children.reserve(children.size());
    for (const auto& c : children) cp->children.push_back(c ? c->clone() : nullptr);
    return cp;
}

std::string ExprNode::toSExpr(const std::vector<std::string>& varNames) const {
    auto childStr = [&](size_t idx) -> std::string {
        return (idx < children.size() && children[idx]) ? children[idx]->toSExpr(varNames) : "0";
    };
    switch (kind) {
        case Kind::CONST: {
            std::ostringstream oss;
            oss << value;
            return oss.str();
        }
        case Kind::VAR:
            if (varIdx < varNames.size() && !varNames[varIdx].empty()) return varNames[varIdx];
            return "x" + std::to_string(varIdx);
        case Kind::ADD: return "(+ "   + childStr(0) + " " + childStr(1) + ")";
        case Kind::SUB: return "(- "   + childStr(0) + " " + childStr(1) + ")";
        case Kind::MUL: return "(* "   + childStr(0) + " " + childStr(1) + ")";
        case Kind::GT:  return "(> "   + childStr(0) + " " + childStr(1) + ")";
        case Kind::AND: return "(and " + childStr(0) + " " + childStr(1) + ")";
        case Kind::OR:  return "(or "  + childStr(0) + " " + childStr(1) + ")";
        case Kind::NOT: return "(not " + childStr(0) + ")";
        case Kind::IF:  return "(if "  + childStr(0) + " " + childStr(1) + " " + childStr(2) + ")";
    }
    return "0";
}

namespace {

std::shared_ptr<ExprNode> randomTree(std::mt19937_64& rng, size_t numVars, size_t maxDepth) {
    auto node = std::make_shared<ExprNode>();
    std::uniform_real_distribution<double> u01(0.0, 1.0);

    if (maxDepth == 0 || u01(rng) < 0.30) {
        if (numVars > 0 && u01(rng) < 0.72) {
            node->kind   = ExprNode::Kind::VAR;
            node->varIdx = static_cast<size_t>(rng() % numVars);
        } else {
            node->kind  = ExprNode::Kind::CONST;
            static const double kConsts[] = {0.0, 0.25, 0.5, 0.75, 1.0, -1.0, 2.0};
            node->value = kConsts[rng() % 7];
        }
        return node;
    }

    static const ExprNode::Kind kOps[] = {
        ExprNode::Kind::ADD, ExprNode::Kind::SUB, ExprNode::Kind::MUL,
        ExprNode::Kind::GT,  ExprNode::Kind::AND, ExprNode::Kind::OR,
        ExprNode::Kind::NOT, ExprNode::Kind::IF
    };
    node->kind = kOps[rng() % 8];
    size_t arity = (node->kind == ExprNode::Kind::NOT) ? 1
                 : (node->kind == ExprNode::Kind::IF)  ? 3 : 2;
    node->children.reserve(arity);
    for (size_t i = 0; i < arity; ++i) {
        node->children.push_back(randomTree(rng, numVars, maxDepth - 1));
    }
    return node;
}

void collectSubtrees(std::shared_ptr<ExprNode>& root,
                     std::vector<std::shared_ptr<ExprNode>*>& slots) {
    slots.push_back(&root);
    if (!root) return;
    for (auto& c : root->children) {
        if (c) collectSubtrees(c, slots);
    }
}

double evaluateMse(const ExprNode& prog, const std::vector<EvolutionExample>& ds) {
    if (ds.empty()) return 0.0;
    double mse = 0.0;
    for (const auto& ex : ds) {
        double pred = prog.eval(ex.features);
        if (std::isnan(pred) || std::isinf(pred)) return 1e6;
        double d = pred - ex.target;
        mse += d * d;
    }
    return mse / static_cast<double>(ds.size());
}

} // anonymous namespace

SymbolicEvolver::SymbolicEvolver(EvolutionConfig cfg) : _cfg(cfg) {}

EvolutionResult SymbolicEvolver::evolve(const std::vector<EvolutionExample>& dataset,
                                        const std::vector<std::string>& varNames) const {
    EvolutionResult res;
    if (dataset.empty()) return res;

    const size_t numVars = dataset[0].features.size();
    std::mt19937_64 rng(_cfg.seed);
    std::uniform_real_distribution<double> u01(0.0, 1.0);

    struct Individual {
        std::shared_ptr<ExprNode> prog;
        double mse     = 1e9;
        double fitness = 1e9;
    };

    auto score = [&](Individual& ind) {
        ind.mse     = evaluateMse(*ind.prog, dataset);
        ind.fitness = ind.mse + _cfg.parsimonyPenalty * static_cast<double>(ind.prog->nodeCount());
    };

    std::vector<Individual> pop(_cfg.populationSize);
    for (auto& ind : pop) {
        ind.prog = randomTree(rng, numVars, _cfg.maxDepth);
        score(ind);
    }

    auto tournamentPick = [&]() -> const Individual& {
        size_t bestIdx = static_cast<size_t>(rng() % pop.size());
        for (int k = 0; k < 3; ++k) {
            size_t cand = static_cast<size_t>(rng() % pop.size());
            if (pop[cand].fitness < pop[bestIdx].fitness) bestIdx = cand;
        }
        return pop[bestIdx];
    };

    size_t exactFoundGen = _cfg.generations;
    for (size_t gen = 0; gen < _cfg.generations; ++gen) {
        std::sort(pop.begin(), pop.end(),
                  [](const Individual& a, const Individual& b) { return a.fitness < b.fitness; });
        res.generationsRun = gen + 1;
        if (pop[0].mse < 1e-6) {
            if (exactFoundGen == _cfg.generations) exactFoundGen = gen;
            // Allow up to 10 parsimony-compaction generations so exact trees simplify
            // down to minimal S-expressions; stop immediately once already minimal (<= 3 nodes).
            if (pop[0].prog->nodeCount() <= 3 || gen - exactFoundGen >= 10) break;
        }

        std::vector<Individual> nextPop;
        nextPop.reserve(_cfg.populationSize);
        // Elitism: preserve top 4 programs untouched
        size_t elites = std::min<size_t>(4, pop.size());
        for (size_t e = 0; e < elites; ++e) {
            nextPop.push_back(Individual{pop[e].prog->clone(), pop[e].mse, pop[e].fitness});
        }

        while (nextPop.size() < _cfg.populationSize) {
            auto child = tournamentPick().prog->clone();

            // Subtree crossover
            if (u01(rng) < _cfg.crossoverRate) {
                auto donor = tournamentPick().prog->clone();
                std::vector<std::shared_ptr<ExprNode>*> cSlots, dSlots;
                collectSubtrees(child, cSlots);
                collectSubtrees(donor, dSlots);
                if (!cSlots.empty() && !dSlots.empty()) {
                    auto* dst = cSlots[rng() % cSlots.size()];
                    auto* src = dSlots[rng() % dSlots.size()];
                    if (*src && child->nodeCount() < 32) {
                        *dst = (*src)->clone();
                    }
                }
            }

            // Subtree / hoist / constant mutation
            if (u01(rng) < _cfg.mutationRate) {
                std::vector<std::shared_ptr<ExprNode>*> slots;
                collectSubtrees(child, slots);
                if (!slots.empty()) {
                    auto* slot = slots[rng() % slots.size()];
                    if (*slot && !(*slot)->children.empty() && u01(rng) < 0.35) {
                        // Hoist mutation: promote one child upward to prune redundant wrappers
                        const auto& kids = (*slot)->children;
                        *slot = kids[rng() % kids.size()]->clone();
                    } else if (*slot && (*slot)->kind == ExprNode::Kind::CONST && u01(rng) < 0.5) {
                        (*slot)->value += (u01(rng) - 0.5) * 0.5;
                    } else {
                        *slot = randomTree(rng, numVars, std::min<size_t>(2, _cfg.maxDepth));
                    }
                }
            }

            Individual ind{std::move(child), 1e9, 1e9};
            score(ind);
            nextPop.push_back(std::move(ind));
        }
        pop = std::move(nextPop);
    }

    std::sort(pop.begin(), pop.end(),
              [](const Individual& a, const Individual& b) { return a.fitness < b.fitness; });
    res.bestProgram = pop[0].prog;
    res.bestMse     = pop[0].mse;
    res.bestFitness = pop[0].fitness;
    res.sExpression = res.bestProgram ? res.bestProgram->toSExpr(varNames) : "";
    return res;
}

void SymbolicEvolver::installEvolvedRule(ReasoningEngine& engine,
                                         const std::string& ruleName,
                                         const std::shared_ptr<ExprNode>& program,
                                         const std::vector<std::string>& featureConcepts,
                                         const std::string& conclusionConcept,
                                         double fireThreshold,
                                         double priority) {
    if (!program) return;
    engine.addRule(
        ruleName,
        [program, featureConcepts, fireThreshold](const AtomStore& store) {
            std::vector<double> vars(featureConcepts.size(), 0.0);
            for (size_t i = 0; i < featureConcepts.size(); ++i) {
                auto n = store.getNode(AtomType::CONCEPT, featureConcepts[i]);
                if (n) vars[i] = n->tv().strength;
            }
            return program->eval(vars) >= fireThreshold;
        },
        [conclusionConcept](AtomStore& store) {
            auto c = store.addNode(AtomType::CONCEPT, conclusionConcept);
            store.setDynamics(c, TruthValue{0.90, 0.85}, 1.5, RecordKind::HYPOTHESIS);
        },
        priority);
}

// =========================================================================
// 3. TemporalAttentionEngine (TimeServer + ECAN)
// =========================================================================

TemporalAttentionEngine::TemporalAttentionEngine(std::shared_ptr<AtomStore> store)
    : _store(std::move(store)) {}

void TemporalAttentionEngine::recordEvent(const Handle& atom, int64_t timestampMs) {
    if (!atom) return;
    if (timestampMs < 0) {
        auto now = std::chrono::steady_clock::now().time_since_epoch();
        timestampMs = std::chrono::duration_cast<std::chrono::milliseconds>(now).count();
    }
    std::lock_guard<std::mutex> lk(_timeMutex);
    _events.push_back(TemporalEvent{atom->id(), atom->name(), timestampMs});
    if (_events.size() > 10000) {
        _events.erase(_events.begin(), _events.begin() + 2000);
    }
}

std::vector<TemporalEvent> TemporalAttentionEngine::queryRange(int64_t startMs, int64_t endMs) const {
    std::lock_guard<std::mutex> lk(_timeMutex);
    std::vector<TemporalEvent> out;
    for (const auto& ev : _events) {
        if (ev.timestampMs >= startMs && ev.timestampMs <= endMs) out.push_back(ev);
    }
    return out;
}

bool TemporalAttentionEngine::preceded(const std::string& atomA, const std::string& atomB) const {
    std::lock_guard<std::mutex> lk(_timeMutex);
    bool foundA = false, foundB = false;
    int64_t earliestA = 0, latestB = 0;
    for (const auto& ev : _events) {
        if (ev.atomName == atomA) {
            if (!foundA || ev.timestampMs < earliestA) earliestA = ev.timestampMs;
            foundA = true;
        }
        if (ev.atomName == atomB) {
            if (!foundB || ev.timestampMs > latestB) latestB = ev.timestampMs;
            foundB = true;
        }
    }
    return foundA && foundB && (earliestA < latestB);
}

size_t TemporalAttentionEngine::eventCount() const {
    std::lock_guard<std::mutex> lk(_timeMutex);
    return _events.size();
}

void TemporalAttentionEngine::stimulate(const Handle& atom, double wage) {
    if (!atom || !_store) return;
    double newSti = std::min(1.0, std::max(0.0, atom->sti() + wage));
    _store->boostSTI(atom, newSti);
    if (newSti > 0.6) {
        atom->setLTI(std::min(1.0, atom->lti() + 0.05 * wage));
    }
    recordEvent(atom);
}

EcanStepReport TemporalAttentionEngine::stepECAN(double rentRate, double spreadRate) {
    EcanStepReport rep;
    if (!_store) return rep;

    auto concepts = _store->snapshotConcepts();
    std::unordered_map<size_t, double> stiDelta;
    stiDelta.reserve(concepts.size());
    const double clampedRent = std::max(0.0, std::min(0.5, rentRate));
    for (const auto& c : concepts) {
        if (!c.handle) continue;
        double cur = c.sti;
        rep.totalStiBefore += cur;
        // Collect STI rent (attention tax decays idle atoms)
        double rent = cur * clampedRent;
        stiDelta[c.handle->id()] -= rent;
        rep.rentCollected += rent;
        ++rep.atomsProcessed;
    }

    // Hebbian importance spreading along active transport-enabled links (thread-safe snapshot)
    for (auto lt : {AtomType::INHERITANCE, AtomType::IMPLICATION, AtomType::SIMILARITY}) {
        for (const auto& s : _store->snapshotBinaryLinks(lt)) {
            if (!s.transportEnabled) continue;
            double w = s.strength * s.confidence;
            double transfer = spreadRate * w * s.srcSti;
            if (transfer > 1e-6) {
                stiDelta[s.dst->id()] += transfer;
                stiDelta[s.src->id()] -= 0.5 * transfer; // partial conservation of attention currency
                if (lt == AtomType::SIMILARITY) {
                    double rev = spreadRate * w * s.dstSti;
                    stiDelta[s.src->id()] += rev;
                    stiDelta[s.dst->id()] -= 0.5 * rev;
                }
                ++rep.linksSpread;
            }
        }
    }

    std::vector<AtomStore::AttentionUpdate> updates;
    updates.reserve(concepts.size());
    for (const auto& c : concepts) {
        if (!c.handle) continue;
        double nextSti = std::max(0.0, std::min(1.0, c.sti + stiDelta[c.handle->id()]));
        double nextLti = c.lti;
        // Consolidate persistently high-attention atoms into LTI
        if (nextSti > 0.70) {
            nextLti = std::min(1.0, nextLti + 0.02 * nextSti);
        }
        updates.push_back(AtomStore::AttentionUpdate{c.handle, nextSti, nextLti});
        rep.totalStiAfter += nextSti;
    }
    _store->applyAttentionBatch(updates);
    return rep;
}

// =========================================================================
// 4. LlmCortexClient — Optional Local/Remote LLM Cortex + Epistemic Gate
// =========================================================================

namespace {

std::string jsonEscape(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 16);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:   out += c;      break;
        }
    }
    return out;
}

std::string extractFirstAssistantContent(const std::string& json) {
    // Minimal extraction of choices[0].message.content from OpenAI/llama-server JSON
    const std::string needle = "\"content\":";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return json;
    pos += needle.size();
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    if (pos >= json.size() || json[pos] != '"') return json;
    ++pos;
    std::string out;
    while (pos < json.size()) {
        if (json[pos] == '\\' && pos + 1 < json.size()) {
            char nx = json[++pos];
            if (nx == 'n') out += '\n';
            else if (nx == 't') out += '\t';
            else out += nx;
        } else if (json[pos] == '"') {
            break;
        } else {
            out += json[pos];
        }
        ++pos;
    }
    return out;
}

} // anonymous namespace

std::string messageKindName(MessageKind k) {
    switch (k) {
        case MessageKind::SYSTEM:    return "system";
        case MessageKind::USER:      return "user";
        case MessageKind::ASSISTANT: return "assistant";
    }
    return "user";
}

LlmCortexClient::LlmCortexClient(CortexConfig cfg) : _cfg(std::move(cfg)) {}

std::string LlmCortexClient::httpPostJson(const std::string& jsonBody, std::string& errorOut) const {
#ifdef _WIN32
    WSADATA wsa{};
    WSAStartup(MAKEWORD(2, 2), &wsa);
#endif
    addrinfo hints{}, *res = nullptr;
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    std::string portStr = std::to_string(_cfg.port);
    if (::getaddrinfo(_cfg.host.c_str(), portStr.c_str(), &hints, &res) != 0 || !res) {
        errorOut = "DNS/host resolution failed for " + _cfg.host;
        return "";
    }

    int fd = static_cast<int>(::socket(res->ai_family, res->ai_socktype, res->ai_protocol));
    if (fd < 0) {
        ::freeaddrinfo(res);
        errorOut = "socket() failed";
        return "";
    }

#ifndef _WIN32
    timeval tv{};
    tv.tv_sec  = _cfg.timeoutMs / 1000;
    tv.tv_usec = (_cfg.timeoutMs % 1000) * 1000;
    ::setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    ::setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

    if (::connect(fd, res->ai_addr, static_cast<int>(res->ai_addrlen)) != 0) {
        COG0_CLOSE_SOCK(fd);
        ::freeaddrinfo(res);
        errorOut = "connect() refused for " + _cfg.host + ":" + portStr;
        return "";
    }
    ::freeaddrinfo(res);

    std::ostringstream req;
    req << "POST " << _cfg.path << " HTTP/1.1\r\n"
        << "Host: " << _cfg.host << ":" << _cfg.port << "\r\n"
        << "Content-Type: application/json\r\n"
        << "Connection: close\r\n";
    if (!_cfg.apiKey.empty()) {
        req << "Authorization: Bearer " << _cfg.apiKey << "\r\n";
    }
    req << "Content-Length: " << jsonBody.size() << "\r\n\r\n" << jsonBody;
    std::string reqStr = req.str();

    size_t sent = 0;
    while (sent < reqStr.size()) {
        auto n = ::send(fd, reqStr.data() + sent, reqStr.size() - sent, 0);
        if (n <= 0) break;
        sent += static_cast<size_t>(n);
    }

    std::string response;
    char buf[4096];
    for (;;) {
        auto n = ::recv(fd, buf, sizeof(buf), 0);
        if (n <= 0) break;
        response.append(buf, static_cast<size_t>(n));
    }
    COG0_CLOSE_SOCK(fd);

    auto bodyPos = response.find("\r\n\r\n");
    if (bodyPos == std::string::npos) {
        errorOut = "Malformed HTTP response";
        return "";
    }
    return response.substr(bodyPos + 4);
}

bool LlmCortexClient::validateScopedRole(const std::string& role,
                                         const std::vector<std::string>& scope,
                                         MessageKind& outKind,
                                         std::string& errorOut) {
    if (role.empty()) {
        errorOut = "Role cannot be empty";
        return false;
    }
    if (scope.size() > 64) {
        errorOut = "Scope depth exceeds maximum of 64";
        return false;
    }

    std::string base = role;
    auto lb = role.find('[');
    if (lb != std::string::npos) {
        if (role.back() != ']' || lb + 1 >= role.size() - 1) {
            errorOut = "Malformed bracketed role: " + role;
            return false;
        }
        base = role.substr(0, lb);
        std::string bracketScope = role.substr(lb + 1, role.size() - lb - 2);
        if (scope.empty() || scope.back() != bracketScope) {
            errorOut = "Bracketed role '" + role + "' does not match innermost scope";
            return false;
        }
    }

    if (base == "system" || base == "sys") {
        outKind = MessageKind::SYSTEM;
    } else if (base == "user" || base == "usr") {
        outKind = MessageKind::USER;
    } else if (base == "assistant" || base == "ast") {
        outKind = MessageKind::ASSISTANT;
    } else {
        errorOut = "Unknown leaf role base: " + base;
        return false;
    }
    return true;
}

std::string LlmCortexClient::exportScopedSessionJsonl(
    const std::string& sessionId,
    const std::vector<CortexMessage>& messages,
    const std::string& groupId)
{
    std::string gid = groupId.empty() ? sessionId : groupId;
    std::ostringstream oss;
    oss << "{\"session_id\":\"" << jsonEscape(sessionId)
        << "\",\"group_id\":\"" << jsonEscape(gid)
        << "\",\"messages\":[";
    bool first = true;
    for (const auto& m : messages) {
        MessageKind k = m.kind;
        std::string err;
        if (!validateScopedRole(m.role, m.scope, k, err)) continue;
        if (!first) oss << ",";
        first = false;
        oss << "{\"role\":\"" << jsonEscape(m.role)
            << "\",\"kind\":\"" << messageKindName(k)
            << "\",\"scope\":[";
        for (size_t i = 0; i < m.scope.size(); ++i) {
            if (i) oss << ",";
            oss << "\"" << jsonEscape(m.scope[i]) << "\"";
        }
        oss << "],\"content\":\"" << jsonEscape(m.content) << "\"}";
    }
    oss << "]}";
    return oss.str();
}

CortexProposal LlmCortexClient::parseStructuredDirectives(const std::string& rawText) {
    CortexProposal prop;
    prop.rawText = rawText;
    prop.ok      = true;

    std::istringstream iss(rawText);
    std::string line;
    while (std::getline(iss, line)) {
        std::istringstream ls(line);
        std::string kw;
        ls >> kw;
        if (kw == "FACT") {
            std::string c;
            if (ls >> c) prop.proposedFacts.push_back(c);
        } else if (kw == "IMPLIES") {
            std::string a, b;
            if (ls >> a >> b) prop.proposedImplications.push_back({a, b});
        } else if (kw == "CONTRADICTS") {
            std::string a, b;
            if (ls >> a >> b) prop.proposedContradictions.push_back({a, b});
        } else if (kw == "BEAT") {
            std::string b;
            if (ls >> b) prop.proposedStoryBeats.push_back(b);
        }
    }
    return prop;
}

CortexProposal LlmCortexClient::queryCortex(const std::vector<CortexMessage>& messages) const {
    if (_callback) {
        std::string raw = _callback(messages);
        return parseStructuredDirectives(raw);
    }

    std::ostringstream body;
    body << "{\"model\":\"" << jsonEscape(_cfg.model) << "\",\"messages\":[";
    for (size_t i = 0; i < messages.size(); ++i) {
        if (i) body << ",";
        body << "{\"role\":\"" << jsonEscape(messages[i].role)
             << "\",\"content\":\"" << jsonEscape(messages[i].content) << "\"}";
    }
    body << "],\"temperature\":0.2}";

    std::string err;
    std::string resp = httpPostJson(body.str(), err);
    if (!err.empty() || resp.empty()) {
        CortexProposal fail;
        fail.ok    = false;
        fail.error = err.empty() ? "Empty cortex response" : err;
        return fail;
    }

    std::string content = extractFirstAssistantContent(resp);
    return parseStructuredDirectives(content);
}

ProposalValidationReport LlmCortexClient::admitProposals(
    const CortexProposal& proposal,
    AtomStore& store,
    NeuroSymbolicHemisphere* hemisphere,
    CognitiveBridge* bridge)
{
    ProposalValidationReport rep;
    if (!proposal.ok) return rep;

    // 1. Admit proposed facts as low-inertia HYPOTHESIS; never overwrite AXIOM atoms!
    for (const auto& f : proposal.proposedFacts) {
        auto existing = store.getNode(AtomType::CONCEPT, f);
        if (existing && existing->recordKind() == RecordKind::AXIOM) {
            ++rep.axiomOverridesBlocked;
            continue;
        }
        auto node = store.addNode(AtomType::CONCEPT, f);
        if (!existing) {
            store.setDynamics(node, TruthValue{0.65, 0.45}, 0.5, RecordKind::HYPOTHESIS);
        } else {
            store.applyForce(node, 0.15, 0.10);
        }
        ++rep.factsAccepted;
    }

    // 2. Admit proposed implications as testable HYPOTHESIS links
    for (const auto& kv : proposal.proposedImplications) {
        auto na = store.addNode(AtomType::CONCEPT, kv.first);
        auto nb = store.addNode(AtomType::CONCEPT, kv.second);
        auto existing = store.getLink(AtomType::IMPLICATION, {na, nb});
        if (existing && existing->recordKind() == RecordKind::AXIOM) {
            ++rep.axiomOverridesBlocked;
            continue;
        }
        auto lnk = store.addLink(AtomType::IMPLICATION, {na, nb});
        if (!existing) {
            store.setDynamics(lnk, TruthValue{0.70, 0.40}, 0.5, RecordKind::HYPOTHESIS);
        }
        ++rep.linksAccepted;
    }

    // 3. Admit proposed contradictions (never overwriting an AXIOM's belief directly;
    //    let [world] physis arbitrate via inertia!)
    for (const auto& kv : proposal.proposedContradictions) {
        auto na = store.addNode(AtomType::CONCEPT, kv.first);
        auto nb = store.addNode(AtomType::CONCEPT, kv.second);
        if (na->recordKind() == RecordKind::AXIOM && nb->recordKind() == RecordKind::AXIOM) {
            ++rep.axiomOverridesBlocked;
            continue;
        }
        store.assertContradiction(na, nb, 0.85);
        ++rep.contradictionsAccepted;
    }

    // 4. Feed proposed narrative beats into (story) hemisphere
    if (hemisphere) {
        for (const auto& b : proposal.proposedStoryBeats) {
            hemisphere->step(b);
            ++rep.storyBeatsInjected;
        }
    }

    if (bridge) {
        bridge->publish(BridgeChannel::CONTROL_PROPOSAL, "llm-cortex",
                        "facts=" + std::to_string(rep.factsAccepted)
                        + " links=" + std::to_string(rep.linksAccepted)
                        + " blocked=" + std::to_string(rep.axiomOverridesBlocked));
    }
    return rep;
}

} // namespace cog0
