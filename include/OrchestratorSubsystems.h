/*
 * include/OrchestratorSubsystems.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Zero-dependency C++17 orchestrator subsystems for cog0:
 *   1. CognitiveBridge         — Thread-safe in-process pub/sub bus & phase-locked tick emitter
 *   2. SymbolicEvolver         — MOSES-style AST symbolic program & rule synthesis
 *   3. TemporalAttentionEngine — TimeServer temporal index + ECAN attention economics
 *   4. LlmCortexClient         — Optional local/remote LLM cortex adapter (llama-server /
 *                                OpenAI-compatible HTTP or callback) with authoritative
 *                                proposal-only epistemic gate protecting AXIOM atoms.
 */

#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AtomStore.h"
#include "NeuroSymbolicHemisphere.h"
#include "ReasoningEngine.h"

namespace cog0 {

// =========================================================================
// 1. CognitiveBridge — Zero-Network In-Process Pub/Sub Bus
// =========================================================================

enum class BridgeChannel : uint8_t {
    COGNITIVE_STATE  = 0, ///< [world] + (story) live telemetry updates
    SENSORY_INPUT    = 1, ///< Raw/typed percept events arriving from sensors or cortex
    SPEECH_OUTPUT    = 2, ///< Outgoing textual/speech responses
    HYPOTHESIS_EVENT = 3, ///< Abduced or promoted symbolic hypotheses
    CONTROL_PROPOSAL = 4  ///< Proposal-only action requests pending [world] validation
};

struct BridgeMessage {
    BridgeChannel                      channel = BridgeChannel::COGNITIVE_STATE;
    std::string                        sender;
    std::string                        payload;
    uint64_t                           tick = 0;
    std::map<std::string, std::string> metadata;
};

class CognitiveBridge {
public:
    using Handler = std::function<void(const BridgeMessage&)>;

    size_t subscribe(BridgeChannel channel, Handler handler);
    void   unsubscribe(size_t subscriptionId);

    void publish(BridgeChannel channel,
                 const std::string& sender,
                 const std::string& payload,
                 std::map<std::string, std::string> metadata = {});

    /// Advance phase-locked orchestrator clock (1..12 cyclic phase + monotonic tick)
    uint64_t advanceTick();
    [[nodiscard]] uint64_t currentTick() const { return _tick.load(); }
    [[nodiscard]] size_t   publishedCount() const { return _publishedCount.load(); }
    [[nodiscard]] std::vector<BridgeMessage> recentMessages(size_t maxCount = 20) const;

private:
    struct Subscription {
        size_t        id = 0;
        BridgeChannel channel;
        Handler       handler;
    };

    mutable std::mutex         _mutex;
    size_t                     _nextSubId = 1;
    std::vector<Subscription>  _subs;
    std::deque<BridgeMessage>  _history;
    std::atomic<uint64_t>      _tick{0};
    std::atomic<size_t>        _publishedCount{0};
};

// =========================================================================
// 2. SymbolicEvolver — MOSES-Style Evolutionary Symbolic Rule Synthesis
// =========================================================================

struct ExprNode {
    enum class Kind : uint8_t {
        CONST, VAR, ADD, SUB, MUL, GT, AND, OR, NOT, IF
    };

    Kind                              kind   = Kind::CONST;
    double                            value  = 0.0; ///< Used by CONST
    size_t                            varIdx = 0;   ///< Used by VAR
    std::vector<std::shared_ptr<ExprNode>> children;

    [[nodiscard]] double eval(const std::vector<double>& vars) const;
    [[nodiscard]] size_t nodeCount() const;
    [[nodiscard]] std::shared_ptr<ExprNode> clone() const;
    [[nodiscard]] std::string toSExpr(const std::vector<std::string>& varNames = {}) const;
};

struct EvolutionExample {
    std::vector<double> features;
    double              target = 0.0;
};

struct EvolutionConfig {
    size_t   populationSize   = 60;
    size_t   generations      = 40;
    size_t   maxDepth         = 4;
    double   parsimonyPenalty = 0.005; ///< Complexity penalty per AST node
    double   crossoverRate    = 0.70;
    double   mutationRate     = 0.25;
    uint64_t seed             = 4242;
};

struct EvolutionResult {
    std::shared_ptr<ExprNode> bestProgram;
    double                    bestMse        = 1e9;
    double                    bestFitness    = 1e9;
    size_t                    generationsRun = 0;
    std::string               sExpression;
};

class SymbolicEvolver {
public:
    explicit SymbolicEvolver(EvolutionConfig cfg = {});

    /// Evolve a compact symbolic AST fitting (features -> target) examples.
    [[nodiscard]] EvolutionResult evolve(
        const std::vector<EvolutionExample>& dataset,
        const std::vector<std::string>& varNames = {}) const;

    /// Install an evolved predicate AST directly into ReasoningEngine as a symbolic rule:
    /// fires when program->eval(readConceptStrengths(featureConcepts)) >= threshold,
    /// asserting conclusionConcept into AtomStore.
    static void installEvolvedRule(ReasoningEngine& engine,
                                   const std::string& ruleName,
                                   const std::shared_ptr<ExprNode>& program,
                                   const std::vector<std::string>& featureConcepts,
                                   const std::string& conclusionConcept,
                                   double fireThreshold = 0.5,
                                   double priority = 1.2);

private:
    EvolutionConfig _cfg;
};

// =========================================================================
// 3. TemporalAttentionEngine — TimeServer + ECAN Attention Economics
// =========================================================================

struct TemporalEvent {
    size_t      atomId = 0;
    std::string atomName;
    int64_t     timestampMs = 0;
};

struct EcanStepReport {
    size_t atomsProcessed   = 0;
    size_t linksSpread      = 0;
    double totalStiBefore   = 0.0;
    double totalStiAfter    = 0.0;
    double rentCollected    = 0.0;
};

class TemporalAttentionEngine {
public:
    explicit TemporalAttentionEngine(std::shared_ptr<AtomStore> store);

    // --- TimeServer API ---
    void recordEvent(const Handle& atom, int64_t timestampMs = -1);
    [[nodiscard]] std::vector<TemporalEvent> queryRange(int64_t startMs, int64_t endMs) const;
    /// Returns true if atom A's earliest recorded event strictly precedes atom B's latest event
    [[nodiscard]] bool preceded(const std::string& atomA, const std::string& atomB) const;
    [[nodiscard]] size_t eventCount() const;

    // --- ECAN Attention Economics ---
    /// Stimulate an atom with attention wage (boosts STI and promotes LTI over time)
    void stimulate(const Handle& atom, double wage);

    /// Execute one ECAN importance-spreading & rent-collection cycle over AtomStore:
    ///   - Collects STI rent (decay) proportional to STI above baseline
    ///   - Spreads Hebbian importance across active INHERITANCE / IMPLICATION / SIMILARITY links
    ///   - Gently consolidates high-STI atoms into LTI
    EcanStepReport stepECAN(double rentRate = 0.08, double spreadRate = 0.20);

private:
    std::shared_ptr<AtomStore> _store;
    mutable std::mutex         _timeMutex;
    std::vector<TemporalEvent> _events;
};

// =========================================================================
// 4. LlmCortexClient — Optional Local/Remote LLM Cortex + Epistemic Gate
// =========================================================================

enum class MessageKind : uint8_t {
    SYSTEM    = 0,
    USER      = 1,
    ASSISTANT = 2
};

std::string messageKindName(MessageKind k);

struct CortexMessage {
    std::string              role;    ///< Raw role label: "system", "user", "assistant", "ast[org]", etc.
    std::string              content; ///< Message body (never executed as authorization/tool command)
    MessageKind              kind = MessageKind::USER; ///< Canonical neural target kind
    std::vector<std::string> scope;   ///< Exact hierarchical scope path, e.g. {"org", "team"}
};

struct CortexConfig {
    std::string host      = "127.0.0.1";
    uint16_t    port      = 8080;              ///< Default local llama-server / llama.cog port
    std::string path      = "/v1/chat/completions";
    std::string model     = "local-model";
    std::string apiKey;                        ///< Optional Bearer token
    int         timeoutMs = 5000;
};

struct CortexProposal {
    std::string                                        rawText;
    std::vector<std::string>                           proposedFacts;
    std::vector<std::pair<std::string, std::string>>   proposedImplications;
    std::vector<std::pair<std::string, std::string>>   proposedContradictions;
    std::vector<std::string>                           proposedStoryBeats;
    bool                                               ok = false;
    std::string                                        error;
};

struct ProposalValidationReport {
    size_t factsAccepted          = 0;
    size_t linksAccepted          = 0;
    size_t contradictionsAccepted = 0;
    size_t axiomOverridesBlocked  = 0; ///< Epistemic guardrail rejections
    size_t storyBeatsInjected     = 0;
};

class LlmCortexClient {
public:
    using TransportCallback = std::function<std::string(const std::vector<CortexMessage>&)>;

    explicit LlmCortexClient(CortexConfig cfg = {});

    /// Override network HTTP with an in-process callback (ideal for tests, embedded
    /// libllama bindings, or custom Python bridges).
    void setTransportCallback(TransportCallback cb) { _callback = std::move(cb); }

    /// Send a chat completion request to configured local llama-server / OpenAI endpoint
    /// (or invoke TransportCallback if set).
    [[nodiscard]] CortexProposal queryCortex(const std::vector<CortexMessage>& messages) const;

    /// Validate a dynamic scoped role label against its exact scope path:
    ///   - Recognizes built-ins: system/sys, user/usr, assistant/ast
    ///   - Bracketed suffix role[leaf] MUST match scope.back() (rejects mismatches)
    ///   - Labels are metadata only, never execution permissions.
    [[nodiscard]] static bool validateScopedRole(const std::string& role,
                                                 const std::vector<std::string>& scope,
                                                 MessageKind& outKind,
                                                 std::string& errorOut);

    /// Export a verified conversation session as canonical JSONL compatible with
    /// local from-scratch Transformer trainers (exact scope paths, canonical kind,
    /// deterministic session/group IDs, and JSON escaping).
    [[nodiscard]] static std::string exportScopedSessionJsonl(
        const std::string& sessionId,
        const std::vector<CortexMessage>& messages,
        const std::string& groupId = "");

    /// Parse structured proposal directives from raw cortex text:
    ///   FACT <Concept>
    ///   IMPLIES <A> <B>
    ///   CONTRADICTS <A> <B>
    ///   BEAT <Concept>
    [[nodiscard]] static CortexProposal parseStructuredDirectives(const std::string& rawText);

    /// Authoritative Proposal-Only Epistemic Gate:
    /// Validates LLM proposals against [world] AtomStore before admission.
    /// - New facts/links enter as RecordKind::HYPOTHESIS (low inertia 0.5)
    /// - Existing RecordKind::AXIOM atoms are NEVER downgraded or overwritten
    /// - Optional NeuroSymbolicHemisphere receives validated story beats
    static ProposalValidationReport admitProposals(
        const CortexProposal& proposal,
        AtomStore& store,
        NeuroSymbolicHemisphere* hemisphere = nullptr,
        CognitiveBridge* bridge = nullptr);

private:
    std::string httpPostJson(const std::string& jsonBody, std::string& errorOut) const;

    CortexConfig      _cfg;
    TransportCallback _callback;
};

} // namespace cog0
