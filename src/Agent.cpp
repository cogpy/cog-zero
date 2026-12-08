/*
 * standalone/src/Agent.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <algorithm>
#include <sstream>
#include <unordered_map>

#include "cog0/Agent.h"
#include "cog0/Logger.h"

namespace cog0 {

Agent::Agent(AgentConfig cfg)
    : _cfg(std::move(cfg))
    , _store(std::make_shared<AtomStore>())
    , _taskMgr(std::make_shared<TaskManager>(_store))
    , _reasoning(std::make_shared<ReasoningEngine>(_store))
    , _loop(std::make_shared<CognitiveLoop>(_store, _taskMgr, _reasoning))
{
    if (_cfg.verbose) logger().setLevel(LogLevel::DEBUG);

    _loop->setCycleInterval(_cfg.cycleInterval);
    _loop->setMaxCycles(_cfg.maxCycles);
    _loop->setMaxTasksPerCycle(_cfg.maxTasksPerCycle);
    _loop->enablePhase(_cfg.enablePercept,
                       _cfg.enableReasoning,
                       _cfg.enablePlanning,
                       _cfg.enableAction,
                       _cfg.enableReflection);

    buildDefaultRules();

    _actionExec = std::make_shared<ActionExecutor>(_store);
    _scheduler  = std::make_shared<ActionScheduler>(_store, _actionExec);
    _knowledge         = std::make_shared<KnowledgeIntegrator>(_store);
    _episodic          = std::make_shared<EpisodicMemory>(_store);
    _bridge            = std::make_shared<CognitiveBridge>();
    _temporalAttention = std::make_shared<TemporalAttentionEngine>(_store);
    _cortex            = std::make_shared<LlmCortexClient>();

    if (_cfg.enableParallelHemisphere) {
        _hemisphere = std::make_shared<NeuroSymbolicHemisphere>(_store);
        auto st = _store;
        // Symbolic loop stays at native speed: only runs fast microsecond differential physis
        // while (story) executes concurrently on its dedicated OS worker thread.
        _loop->setReflectionHook([st](const CycleStats&) {
            st->stepPhysics(0.15);
        });
    } else if (_cfg.enableNeuroSymbolic) {
        _hemisphere = std::make_shared<NeuroSymbolicHemisphere>(_store);
        auto hemi = _hemisphere;
        _loop->setReflectionHook([hemi](const CycleStats&) {
            hemi->step();
        });
    }

    logger().info("[Agent] Initialized: " + _cfg.name);
}

Agent::~Agent() { stop(); }

Goal::Ptr Agent::setGoal(const std::string& name,
                          const std::string& desc,
                          double priority) {
    return _taskMgr->setGoal(name, desc, priority);
}

Task::Ptr Agent::scheduleTask(const std::string& name,
                               const std::string& desc,
                               Priority prio,
                               std::function<bool()> action) {
    auto t = _taskMgr->createTask(name, desc, prio, std::move(action));
    _taskMgr->enqueue(t);
    return t;
}

void Agent::addPercept(const std::string& source,
                        const std::string& content,
                        double salience) {
    _loop->addPercept(PerceptInput{source, "text", content, salience});
}

void Agent::start() {
    logger().info("[Agent] Starting cognitive loop");
    if (_cfg.enableParallelHemisphere) startParallelHemisphere();
    _loop->start();
}

void Agent::stop() {
    if (_loop->isRunning())
        logger().info("[Agent] Stopping cognitive loop");
    _loop->stop(); // always join the thread, even if the loop stopped itself
    if (_hemisphere) _hemisphere->stopAsync();
}

void Agent::runCycles(size_t n) {
    for (size_t i = 0; i < n; ++i) _loop->runSingleCycle();
}

bool Agent::isRunning() const { return _loop->isRunning(); }

std::string Agent::statusReport() const {
    std::ostringstream oss;
    oss << "=== Agent Status: " << _cfg.name << " ===\n";
    oss << "Cycles run: " << _loop->cycleCount() << "\n";
    oss << "AtomStore size: " << _store->size() << "\n";
    oss << _taskMgr->statusReport();
    oss << _reasoning->statusReport();
    oss << _knowledge->statusReport();
    oss << _episodic->statusReport();
    oss << _actionExec->statusReport();
    if (_hemisphere && _hemisphere->totalSteps() > 0) {
        oss << _hemisphere->narrativeReport();
    }
    return oss.str();
}

std::string Agent::hemisphereMetricsJson() const {
    if (!_hemisphere) {
        return "\"neuro_symbolic\":{\"steps\":0,\"mode\":\"IDLE\"}";
    }
    auto m  = _hemisphere->lastMetrics();
    auto nm = _hemisphere->neuromodulation();
    std::ostringstream oss;
    oss << "\"neuro_symbolic\":{"
        << "\"steps\":" << _hemisphere->totalSteps() << ","
        << "\"mode\":\"" << cognitiveModeName(nm.mode) << "\","
        << "\"surprise\":" << m.surprise << ","
        << "\"narrative_coherence\":" << m.narrativeCoherence << ","
        << "\"world_coherence\":" << m.worldCoherence << ","
        << "\"contradiction_tension\":" << m.contradictionTension << ","
        << "\"abduced\":" << _hemisphere->totalHypotheses() << ","
        << "\"promoted\":" << _hemisphere->totalPromotions() << ","
        << "\"echo_active\":" << (m.echoActivated ? "true" : "false") << ","
        << "\"echo_counterpoint\":\"" << m.echoCounterpoint << "\","
        << "\"top_prediction\":\"" << m.topPrediction << "\","
        << "\"norepinephrine\":" << nm.norepinephrine << ","
        << "\"cortisol\":" << nm.cortisol << ","
        << "\"dopamine\":" << nm.dopamine << ","
        << "\"acetylcholine\":" << nm.acetylcholine
        << "}";
    return oss.str();
}

NeuroSymbolicHemisphere& Agent::hemisphere() {
    if (!_hemisphere) {
        _hemisphere = std::make_shared<NeuroSymbolicHemisphere>(_store);
    }
    return *_hemisphere;
}

HemisphereStepMetrics Agent::stepHemisphere(const std::string& focusConcept) {
    return hemisphere().step(focusConcept);
}

void Agent::startParallelHemisphere() {
    hemisphere().startAsync();
}

void Agent::stopParallelHemisphere() {
    if (_hemisphere) _hemisphere->stopAsync();
}

void Agent::pushStoryBeat(const std::string& focusConcept) {
    auto& h = hemisphere();
    if (!h.isAsyncRunning()) h.startAsync();
    h.enqueueBeat(focusConcept);
}

TinyCortexNN& Agent::tinyCortex() {
    if (!_tinyCortex) {
        _tinyCortex = std::make_shared<TinyCortexNN>();
    }
    return *_tinyCortex;
}

CognitiveOrchestrator& Agent::cognitiveOrchestrator() {
    if (!_orchestrator) {
        _orchestrator = std::make_shared<CognitiveOrchestrator>(32);
        _orchestrator->setPersona(_persona);
    }
    return *_orchestrator;
}

SubsystemCortexBank& Agent::cortexBank() {
    return cognitiveOrchestrator().cortexBank();
}

OpenPsiEngine& Agent::openPsi() {
    return cognitiveOrchestrator().openPsi();
}

GhostEngine& Agent::ghost() {
    return cognitiveOrchestrator().ghost();
}

EvaBehaviorEngine& Agent::eva() {
    return cognitiveOrchestrator().eva();
}

LinkGrammarNL& Agent::linkGrammar() {
    if (!_linkGrammar) {
        _linkGrammar = std::make_shared<LinkGrammarNL>();
    }
    return *_linkGrammar;
}

void Agent::setPersona(CognitivePersona p) {
    _persona = p;
    if (_orchestrator) _orchestrator->setPersona(p);
}

CognitivePersona Agent::persona() const {
    return _persona;
}

CognitiveTurnResult Agent::converseCognitive(const std::string& userText) {
    CognitivePersona effective = (_persona == CognitivePersona::DEFAULT)
                               ? CognitivePersona::FULL
                               : _persona;
    return converseCognitive(userText, effective);
}

CognitiveTurnResult Agent::converseCognitive(const std::string& userText,
                                             CognitivePersona overridePersona) {
    std::string summary = buildWorldSummary(6);
    return cognitiveOrchestrator().converse(
        *_store, *_reasoning, _tinyCortex.get(), summary, userText, overridePersona, &linkGrammar());
}

PretrainReport Agent::pretrainSubsystem(SubsystemId sub, size_t epochs, float lr) {
    return AtomSpaceTraceHarvester::pretrainSubsystem(
        *_store, *_reasoning, cortexBank(), sub, epochs, lr);
}

std::vector<PretrainReport> Agent::pretrainAllSubsystems(size_t epochs, float lr) {
    return AtomSpaceTraceHarvester::pretrainAll(
        *_store, *_reasoning, cortexBank(), epochs, lr);
}

std::string Agent::buildWorldSummary(size_t maxConcepts) const {
    std::ostringstream oss;
    if (_hemisphere) {
        auto nm = _hemisphere->neuromodulation();
        oss << "mode=" << cognitiveModeName(nm.mode);
    } else {
        oss << "mode=EXPLOITATION";
    }
    auto top = _store->snapshotTopConcepts(maxConcepts);
    if (!top.empty()) {
        oss << " top=";
        for (size_t i = 0; i < top.size(); ++i) {
            if (i > 0) oss << ",";
            oss << top[i].name;
        }
    }
    return oss.str();
}

TinyGenerateResult Agent::chatLocal(const std::string& userText,
                                    const std::vector<std::string>& scope,
                                    TinyGenerateConfig genCfg) {
    std::string summary = buildWorldSummary(6);
    auto res = tinyCortex().reply(summary, scope, userText, genCfg);

    // Parse & admit structured FACT / INHERITS / CONTRADICTS / BEAT directives safely
    std::istringstream iss(res.text);
    std::string line;
    bool sawBeat = false;
    while (std::getline(iss, line)) {
        std::istringstream ls(line);
        std::string kw;
        ls >> kw;
        if (kw == "FACT") {
            std::string name;
            if (ls >> name) {
                auto node = _store->addNode(AtomType::CONCEPT, name);
                if (node && node->recordKind() != RecordKind::AXIOM) {
                    _store->setDynamics(node, TruthValue{0.75, 0.50}, 0.8, RecordKind::HYPOTHESIS);
                }
            }
        } else if (kw == "INHERITS") {
            std::string child, parent;
            if (ls >> child >> parent) {
                auto nc = _store->addNode(AtomType::CONCEPT, child);
                auto np = _store->addNode(AtomType::CONCEPT, parent);
                auto lnk = _store->addLink(AtomType::INHERITANCE, {nc, np});
                if (lnk && lnk->recordKind() != RecordKind::AXIOM) {
                    _store->setDynamics(lnk, TruthValue{0.85, 0.65}, 1.0, RecordKind::HYPOTHESIS);
                }
            }
        } else if (kw == "CONTRADICTS") {
            std::string a, b;
            if (ls >> a >> b) {
                auto na = _store->addNode(AtomType::CONCEPT, a);
                auto nb = _store->addNode(AtomType::CONCEPT, b);
                _store->assertContradiction(na, nb, 0.85);
            }
        } else if (kw == "BEAT") {
            std::string beat;
            if (ls >> beat) {
                stepHemisphere(beat);
                sawBeat = true;
            }
        }
    }
    if (!sawBeat) {
        _store->stepPhysics(0.15);
    }
    return res;
}

// -----------------------------------------------------------------------
// Default inference rules

void Agent::buildDefaultRules() {
    // Rule: if a goal atom exists, assert the agent is "goal-driven" (O(1) once asserted)
    _reasoning->addRule(
        "goal-driven-assertion",
        [](const AtomStore& store) {
            if (store.getNode(AtomType::CONCEPT, "AgentProperty:goal-driven") != nullptr)
                return false;
            auto goals = store.getByType(AtomType::CONCEPT);
            for (const auto& g : goals)
                if (g->name().rfind("Goal:", 0) == 0) return true;
            return false;
        },
        [](AtomStore& store) {
            store.addNode(AtomType::CONCEPT, "AgentProperty:goal-driven");
        },
        2.0);

    // Rule: if a percept with salience > 0.8 is received, mark as high-priority (O(1) once asserted)
    _reasoning->addRule(
        "high-salience-attention",
        [](const AtomStore& store) {
            if (store.getNode(AtomType::CONCEPT, "AttentionFlag:high-salience") != nullptr)
                return false;
            auto percepts = store.getByType(AtomType::CONCEPT);
            for (const auto& p : percepts)
                if (p->name().rfind("Percept:", 0) == 0 && p->sti() > 0.8)
                    return true;
            return false;
        },
        [](AtomStore& store) {
            store.addNode(AtomType::CONCEPT, "AttentionFlag:high-salience");
        },
        1.5);

    // Rule: indexed O(E * d_out) inheritance transitivity — if A->B and B->C, infer A->C
    // Uses thread-safe snapshotBinaryLinks & setTV so concurrent readers/physis are race-free.
    _reasoning->addRule(
        "inheritance-transitivity",
        [](const AtomStore& store) {
            auto links = store.snapshotBinaryLinks(AtomType::INHERITANCE);
            if (links.size() < 2) return false;
            std::unordered_map<size_t, std::vector<size_t>> bySource;
            bySource.reserve(links.size());
            for (size_t i = 0; i < links.size(); ++i) {
                if (!links[i].transportEnabled) continue;
                bySource[links[i].src->id()].push_back(i);
            }
            for (const auto& ab : links) {
                if (!ab.transportEnabled) continue;
                auto it = bySource.find(ab.dst->id());
                if (it == bySource.end()) continue;
                for (size_t idx : it->second) {
                    const auto& bc = links[idx];
                    if (ab.src->id() == bc.dst->id()) continue;
                    if (!store.getLink(AtomType::INHERITANCE, {ab.src, bc.dst})) return true;
                }
            }
            return false;
        },
        [](AtomStore& store) {
            auto links = store.snapshotBinaryLinks(AtomType::INHERITANCE);
            if (links.size() < 2) return;
            std::unordered_map<size_t, std::vector<size_t>> bySource;
            bySource.reserve(links.size());
            for (size_t i = 0; i < links.size(); ++i) {
                if (!links[i].transportEnabled) continue;
                bySource[links[i].src->id()].push_back(i);
            }
            for (const auto& ab : links) {
                if (!ab.transportEnabled) continue;
                auto it = bySource.find(ab.dst->id());
                if (it == bySource.end()) continue;
                for (size_t idx : it->second) {
                    const auto& bc = links[idx];
                    if (ab.src->id() == bc.dst->id()) continue;
                    if (!store.getLink(AtomType::INHERITANCE, {ab.src, bc.dst})) {
                        double s = ab.strength * bc.strength;
                        double c = ab.confidence * bc.confidence * 0.9;
                        auto link = store.addLink(AtomType::INHERITANCE, {ab.src, bc.dst});
                        store.setTV(link, TruthValue{s, c});
                    }
                }
            }
        },
        1.0);
}

size_t Agent::addKnowledge(const std::string& content,
                            KnowledgeType type,
                            double strength) {
    return _knowledge->addKnowledge(content, type, strength);
}

size_t Agent::recordEpisode(const std::string& type,
                             const std::string& content,
                             double importance) {
    return _episodic->record(type, content, importance);
}

size_t Agent::scheduleAction(const std::string& actionType,
                              const std::map<std::string, std::string>& params,
                              std::chrono::milliseconds delay) {
    if (delay.count() == 0)
        return _scheduler->scheduleAt(actionType, params,
                                      std::chrono::steady_clock::now());
    return _scheduler->scheduleAfter(actionType, params, delay);
}

// -----------------------------------------------------------------------
// Serialization helpers for JSON-like string formatting (no external deps)

namespace {

std::string escapeJson(const std::string& s) {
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

std::string unescapeJson(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char next = s[++i];
            switch (next) {
                case '"':  out += '"';  break;
                case '\\': out += '\\'; break;
                case 'n':  out += '\n'; break;
                case 'r':  out += '\r'; break;
                case 't':  out += '\t'; break;
                default:   out += next; break;
            }
        } else {
            out += s[i];
        }
    }
    return out;
}

// Simple JSON value extraction (for primitive values)
std::string extractValue(const std::string& json, const std::string& key) {
    std::string needle = "\"" + key + "\":";
    auto pos = json.find(needle);
    if (pos == std::string::npos) return "";
    
    pos += needle.size();
    // Skip whitespace
    while (pos < json.size() && (json[pos] == ' ' || json[pos] == '\t')) ++pos;
    
    if (pos >= json.size()) return "";
    
    if (json[pos] == '"') {
        // String value
        ++pos;
        size_t end = pos;
        while (end < json.size()) {
            if (json[end] == '"' && (end == pos || json[end-1] != '\\')) break;
            ++end;
        }
        return unescapeJson(json.substr(pos, end - pos));
    } else if (json[pos] == '[') {
        // Array value - find matching ]
        int depth = 1;
        size_t start = pos;
        ++pos;
        while (pos < json.size() && depth > 0) {
            if (json[pos] == '[') ++depth;
            else if (json[pos] == ']') --depth;
            else if (json[pos] == '"') {
                // Skip string
                ++pos;
                while (pos < json.size() && json[pos] != '"') {
                    if (json[pos] == '\\' && pos + 1 < json.size()) ++pos;
                    ++pos;
                }
            }
            ++pos;
        }
        return json.substr(start, pos - start);
    } else {
        // Numeric or boolean
        size_t end = pos;
        while (end < json.size() && json[end] != ',' && json[end] != '}' 
               && json[end] != ']' && json[end] != '\n') ++end;
        std::string val = json.substr(pos, end - pos);
        // Trim trailing whitespace
        while (!val.empty() && (val.back() == ' ' || val.back() == '\t')) 
            val.pop_back();
        return val;
    }
}

// Parse a JSON array of objects
std::vector<std::string> parseArray(const std::string& arr) {
    std::vector<std::string> items;
    if (arr.empty() || arr[0] != '[') return items;
    
    size_t pos = 1;
    while (pos < arr.size()) {
        // Skip whitespace
        while (pos < arr.size() && (arr[pos] == ' ' || arr[pos] == '\t' 
               || arr[pos] == '\n' || arr[pos] == ',')) ++pos;
        
        if (pos >= arr.size() || arr[pos] == ']') break;
        
        if (arr[pos] == '{') {
            // Object - find matching }
            int depth = 1;
            size_t start = pos;
            ++pos;
            while (pos < arr.size() && depth > 0) {
                if (arr[pos] == '{') ++depth;
                else if (arr[pos] == '}') --depth;
                else if (arr[pos] == '"') {
                    ++pos;
                    while (pos < arr.size() && arr[pos] != '"') {
                        if (arr[pos] == '\\' && pos + 1 < arr.size()) ++pos;
                        ++pos;
                    }
                }
                ++pos;
            }
            items.push_back(arr.substr(start, pos - start));
        } else {
            ++pos;
        }
    }
    return items;
}

double safeStod(const std::string& s, double fallback) {
    if (s.empty()) return fallback;
    try { return std::stod(s); } catch (...) { return fallback; }
}

size_t safeStoull(const std::string& s, size_t fallback = 0) {
    if (s.empty()) return fallback;
    try { return static_cast<size_t>(std::stoull(s)); } catch (...) { return fallback; }
}

std::vector<size_t> parseIdArray(const std::string& arr) {
    std::vector<size_t> ids;
    if (arr.size() < 2 || arr.front() != '[') return ids;
    std::string inner = arr.substr(1, arr.size() - 2);
    size_t pos = 0;
    while (pos < inner.size()) {
        while (pos < inner.size() && (inner[pos] == ' ' || inner[pos] == '\t' || inner[pos] == ',')) ++pos;
        if (pos >= inner.size()) break;
        size_t end = pos;
        while (end < inner.size() && inner[end] >= '0' && inner[end] <= '9') ++end;
        if (end > pos) {
            ids.push_back(safeStoull(inner.substr(pos, end - pos)));
            pos = end;
        } else {
            ++pos;
        }
    }
    return ids;
}

AtomType parseAtomTypeStr(const std::string& typeStr) {
    if (typeStr == "PREDICATE" || typeStr == "Predicate") return AtomType::PREDICATE;
    if (typeStr == "VARIABLE" || typeStr == "Variable") return AtomType::VARIABLE;
    if (typeStr == "LIST" || typeStr == "List") return AtomType::LIST;
    if (typeStr == "EVALUATION" || typeStr == "Evaluation") return AtomType::EVALUATION;
    if (typeStr == "INHERITANCE" || typeStr == "Inheritance") return AtomType::INHERITANCE;
    if (typeStr == "SIMILARITY" || typeStr == "Similarity") return AtomType::SIMILARITY;
    if (typeStr == "IMPLICATION" || typeStr == "Implication") return AtomType::IMPLICATION;
    if (typeStr == "EXECUTION" || typeStr == "Execution") return AtomType::EXECUTION;
    if (typeStr == "STATE" || typeStr == "State") return AtomType::STATE;
    if (typeStr == "CUSTOM" || typeStr == "Custom") return AtomType::CUSTOM;
    return AtomType::CONCEPT;
}

} // anonymous namespace

// -----------------------------------------------------------------------
// Agent::serialize

std::string Agent::serialize() const {
    std::ostringstream oss;
    oss << "{\n";
    
    // Agent name
    oss << "  \"name\": \"" << escapeJson(_cfg.name) << "\",\n";
    
    // Gather all atoms (nodes and links) sorted by ID for topological link ordering
    std::vector<Handle> allAtoms;
    for (auto t : {AtomType::CONCEPT, AtomType::PREDICATE, AtomType::VARIABLE,
                   AtomType::LIST, AtomType::EVALUATION, AtomType::INHERITANCE,
                   AtomType::SIMILARITY, AtomType::IMPLICATION,
                   AtomType::EXECUTION, AtomType::STATE, AtomType::CUSTOM}) {
        auto batch = _store->getByType(t);
        allAtoms.insert(allAtoms.end(), batch.begin(), batch.end());
    }
    std::sort(allAtoms.begin(), allAtoms.end(),
              [](const Handle& a, const Handle& b) { return a->id() < b->id(); });

    // Nodes from AtomStore
    oss << "  \"atoms\": [\n";
    {
        bool first = true;
        for (const auto& atom : allAtoms) {
            if (!atom->isNode()) continue;
            if (!first) oss << ",\n";
            first = false;
            oss << "    {\"id\": " << atom->id()
                << ", \"name\": \"" << escapeJson(atom->name())
                << "\", \"type\": \"" << atomTypeName(atom->type())
                << "\", \"strength\": " << atom->tv().strength
                << ", \"confidence\": " << atom->tv().confidence
                << ", \"inertia\": " << atom->inertia()
                << ", \"record_kind\": \"" << recordKindName(atom->recordKind())
                << "\", \"transport_enabled\": " << (atom->transportEnabled() ? "true" : "false")
                << ", \"sti\": " << atom->sti()
                << ", \"lti\": " << atom->lti() << "}";
        }
    }
    oss << "\n  ],\n";

    // Links from AtomStore (preserving full hypergraph structure)
    oss << "  \"links\": [\n";
    {
        bool first = true;
        for (const auto& atom : allAtoms) {
            if (!atom->isLink()) continue;
            if (!first) oss << ",\n";
            first = false;
            oss << "    {\"id\": " << atom->id()
                << ", \"type\": \"" << atomTypeName(atom->type())
                << "\", \"out\": [";
            for (size_t i = 0; i < atom->out().size(); ++i) {
                if (i) oss << ", ";
                oss << (atom->out()[i] ? atom->out()[i]->id() : 0);
            }
            oss << "], \"strength\": " << atom->tv().strength
                << ", \"confidence\": " << atom->tv().confidence
                << ", \"inertia\": " << atom->inertia()
                << ", \"record_kind\": \"" << recordKindName(atom->recordKind())
                << "\", \"transport_enabled\": " << (atom->transportEnabled() ? "true" : "false")
                << ", \"sti\": " << atom->sti()
                << ", \"lti\": " << atom->lti() << "}";
        }
    }
    oss << "\n  ],\n";
    
    // Goals from TaskManager
    oss << "  \"goals\": [\n";
    {
        const auto& goals = _taskMgr->goals();
        bool first = true;
        for (const auto& g : goals) {
            if (!first) oss << ",\n";
            first = false;
            oss << "    {\"name\": \"" << escapeJson(g->name)
                << "\", \"description\": \"" << escapeJson(g->description)
                << "\", \"priority\": " << g->priority
                << ", \"achieved\": " << (g->achieved ? "true" : "false") << "}";
        }
    }
    oss << "\n  ],\n";
    
    // Tasks from TaskManager
    oss << "  \"tasks\": [\n";
    {
        auto tasks = _taskMgr->pendingTasks();
        bool first = true;
        for (const auto& t : tasks) {
            if (!first) oss << ",\n";
            first = false;
            std::string status = t->completed ? "completed" : 
                                 (t->failed ? "failed" : "pending");
            oss << "    {\"name\": \"" << escapeJson(t->name)
                << "\", \"description\": \"" << escapeJson(t->description)
                << "\", \"priority\": \"" << priorityName(t->priority)
                << "\", \"status\": \"" << status << "\"}";
        }
    }
    oss << "\n  ],\n";
    
    // Episodes from EpisodicMemory
    oss << "  \"episodes\": [\n";
    {
        auto episodes = _episodic->recentEpisodes(1000); // Get all recent
        bool first = true;
        for (const auto& ep : episodes) {
            if (!first) oss << ",\n";
            first = false;
            // Convert timestamp to Unix-like offset (ms since epoch of type)
            auto dur = ep->timestamp.time_since_epoch();
            auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(dur).count();
            oss << "    {\"type\": \"" << escapeJson(ep->type)
                << "\", \"content\": \"" << escapeJson(ep->content)
                << "\", \"importance\": " << ep->importance
                << ", \"timestamp\": " << ms << "}";
        }
    }
    oss << "\n  ]";
    if (_hemisphere && _hemisphere->totalSteps() > 0) {
        oss << ",\n  \"hemisphere_state\": \"" << escapeJson(_hemisphere->serializeState()) << "\"";
    }
    oss << "\n}";
    return oss.str();
}

// -----------------------------------------------------------------------
// Agent::restoreFromJson & Agent::deserialize

bool Agent::restoreFromJson(const std::string& data) {
    if (data.empty() || data.find('{') == std::string::npos) return false;

    std::string restoredName = extractValue(data, "name");
    if (!restoredName.empty()) _cfg.name = restoredName;

    _store->clear();

    // Restore atoms (nodes)
    std::unordered_map<size_t, Handle> idMap;
    std::string atomsArr = extractValue(data, "atoms");
    for (const auto& atomJson : parseArray(atomsArr)) {
        std::string idStr       = extractValue(atomJson, "id");
        std::string atomName    = extractValue(atomJson, "name");
        std::string typeStr     = extractValue(atomJson, "type");
        std::string strengthStr = extractValue(atomJson, "strength");
        std::string confStr     = extractValue(atomJson, "confidence");
        std::string inertiaStr  = extractValue(atomJson, "inertia");
        std::string kindStr     = extractValue(atomJson, "record_kind");
        std::string transpStr   = extractValue(atomJson, "transport_enabled");
        std::string stiStr      = extractValue(atomJson, "sti");
        std::string ltiStr      = extractValue(atomJson, "lti");

        AtomType type = parseAtomTypeStr(typeStr);

        if (!atomName.empty()) {
            auto atom = _store->addNode(type, atomName);
            if (!strengthStr.empty() && !confStr.empty()) {
                atom->setTV(TruthValue{safeStod(strengthStr, 1.0), safeStod(confStr, 1.0)});
            }
            if (!inertiaStr.empty()) atom->setInertia(safeStod(inertiaStr, 1.0));
            if (!kindStr.empty())    atom->setRecordKind(parseRecordKind(kindStr));
            if (!transpStr.empty())  atom->setTransportEnabled(transpStr != "false");
            if (!stiStr.empty()) atom->setSTI(safeStod(stiStr, 0.0));
            if (!ltiStr.empty()) atom->setLTI(safeStod(ltiStr, 0.0));
            size_t oldId = safeStoull(idStr, 0);
            if (oldId != 0) idMap[oldId] = atom;
        }
    }

    // Restore links (in topological order, referencing restored nodes/links by ID)
    std::string linksArr = extractValue(data, "links");
    for (const auto& linkJson : parseArray(linksArr)) {
        std::string idStr       = extractValue(linkJson, "id");
        std::string typeStr     = extractValue(linkJson, "type");
        std::string outStr      = extractValue(linkJson, "out");
        std::string strengthStr = extractValue(linkJson, "strength");
        std::string confStr     = extractValue(linkJson, "confidence");
        std::string inertiaStr  = extractValue(linkJson, "inertia");
        std::string kindStr     = extractValue(linkJson, "record_kind");
        std::string transpStr   = extractValue(linkJson, "transport_enabled");
        std::string stiStr      = extractValue(linkJson, "sti");
        std::string ltiStr      = extractValue(linkJson, "lti");

        AtomType type = parseAtomTypeStr(typeStr);
        auto outIds = parseIdArray(outStr);
        HandleVec outgoing;
        bool valid = !outIds.empty();
        for (size_t oid : outIds) {
            auto it = idMap.find(oid);
            if (it == idMap.end()) { valid = false; break; }
            outgoing.push_back(it->second);
        }
        if (valid) {
            auto link = _store->addLink(type, std::move(outgoing));
            if (!strengthStr.empty() && !confStr.empty()) {
                link->setTV(TruthValue{safeStod(strengthStr, 1.0), safeStod(confStr, 1.0)});
            }
            if (!inertiaStr.empty()) link->setInertia(safeStod(inertiaStr, 1.0));
            if (!kindStr.empty())    link->setRecordKind(parseRecordKind(kindStr));
            if (!transpStr.empty())  link->setTransportEnabled(transpStr != "false");
            if (!stiStr.empty()) link->setSTI(safeStod(stiStr, 0.0));
            if (!ltiStr.empty()) link->setLTI(safeStod(ltiStr, 0.0));
            size_t oldId = safeStoull(idStr, 0);
            if (oldId != 0) idMap[oldId] = link;
        }
    }

    // Restore goals
    std::string goalsArr = extractValue(data, "goals");
    for (const auto& goalJson : parseArray(goalsArr)) {
        std::string goalName = extractValue(goalJson, "name");
        std::string desc     = extractValue(goalJson, "description");
        std::string prioStr  = extractValue(goalJson, "priority");
        std::string achievedStr = extractValue(goalJson, "achieved");

        double priority = safeStod(prioStr, 1.0);
        bool achieved = (achievedStr == "true");

        if (!goalName.empty()) {
            auto goal = setGoal(goalName, desc, priority);
            if (achieved && goal) {
                goal->achieved = true;
            }
        }
    }

    // Restore tasks
    std::string tasksArr = extractValue(data, "tasks");
    for (const auto& taskJson : parseArray(tasksArr)) {
        std::string taskName = extractValue(taskJson, "name");
        std::string desc     = extractValue(taskJson, "description");
        std::string prioStr  = extractValue(taskJson, "priority");

        Priority prio = Priority::NORMAL;
        if (prioStr == "CRITICAL") prio = Priority::CRITICAL;
        else if (prioStr == "HIGH") prio = Priority::HIGH;
        else if (prioStr == "LOW") prio = Priority::LOW;
        else if (prioStr == "BACKGROUND") prio = Priority::BACKGROUND;

        if (!taskName.empty()) {
            scheduleTask(taskName, desc, prio);
        }
    }

    // Restore episodes
    std::string episodesArr = extractValue(data, "episodes");
    for (const auto& epJson : parseArray(episodesArr)) {
        std::string epType    = extractValue(epJson, "type");
        std::string content   = extractValue(epJson, "content");
        std::string impStr    = extractValue(epJson, "importance");

        double importance = safeStod(impStr, 0.5);

        if (!epType.empty() && !content.empty()) {
            recordEpisode(epType, content, importance);
        }
    }

    // Restore learned dual-hemisphere state if present
    std::string hemiState = extractValue(data, "hemisphere_state");
    if (!hemiState.empty()) {
        hemisphere().deserializeState(hemiState);
    }

    return true;
}

std::unique_ptr<Agent> Agent::deserialize(const std::string& data, AgentConfig cfg) {
    std::string name = extractValue(data, "name");
    if (!name.empty()) {
        cfg.name = name;
    }
    auto agent = std::make_unique<Agent>(cfg);
    agent->restoreFromJson(data);
    return agent;
}

} // namespace cog0
