/*
 * include/CognitiveSpecializations.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 20 (Stages 2 & 3): Classic OpenCog Cognitive & Chatbot Specializations
 *   - OpenPsiEngine     : Dorner urges, modulators, demand-goal-action loops
 *   - GhostEngine       : AtomSpace-grounded conversational rules, wildcards & rejoinders
 *   - EvaBehaviorEngine : Embodied affective gaze, expression, gesture & prosody synthesis
 *   - CognitiveOrchestrator : Closed vertical loop (OpenPsi -> GHOST -> Eva -> AtomStore)
 *                             driven by per-subsystem n-m-...-n Action-Logic cortexes
 *                             with cross-subsystem bottleneck latent routing.
 *
 * Zero external dependencies — pure C++17.
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "ActionLogicCortex.h"
#include "AtomStore.h"
#include "LinkGrammarNL.h"
#include "ReasoningEngine.h"
#include "TinyCortexNN.h"

namespace cog0 {

// -----------------------------------------------------------------------
// Active cognitive persona / specialization mode

enum class CognitivePersona : uint8_t {
    DEFAULT = 0, // Direct TinyCortexNN grounded chat
    OPENPSI = 1, // Motivational / modulator-driven Psi reasoning
    GHOST   = 2, // OpenCog GHOST rule + AtomSpace dialogue
    EVA     = 3, // Embodied affective behavioral controller
    FULL    = 4  // Full vertical OpenPsi -> GHOST -> Eva -> AtomStore stack
};

const char* personaName(CognitivePersona p);
bool parsePersona(const std::string& s, CognitivePersona& out);

// -----------------------------------------------------------------------
// 1. OpenPsi — Dorner urges, modulators, demand selection & Psi-rules

struct PsiUrges {
    float energy      = 0.82f; // Compute / metabolic headroom [0..1]
    float certainty   = 0.68f; // Epistemic clarity [0..1]
    float competence  = 0.72f; // Goal-achievement mastery [0..1]
    float affiliation = 0.66f; // Social rapport [0..1]
    float integrity   = 0.88f; // Logical consistency (1 - contradiction tension) [0..1]
};

struct PsiModulators {
    float arousal            = 0.38f; // Activation / urgency [0..1]
    float resolutionLevel    = 0.65f; // Cognitive precision vs broad association [0..1]
    float selectionThreshold = 0.55f; // Focus stubbornness vs goal switching [0..1]
    float securingRate       = 0.50f; // Environment checking frequency [0..1]
};

struct PsiStepResult {
    PsiUrges          urges;
    PsiModulators     modulators;
    std::string       dominantDemand;
    float             dominantUrgency = 0.0f;
    float             valence         = 0.0f; // [-1..+1]
    float             arousal         = 0.0f; // [0..1]
    std::string       emotionLabel;
    std::string       selectedGoal;
    ActionDecision    decision;
    ActionInstruction instruction;
    std::vector<float> encodedState;
};

class OpenPsiEngine {
public:
    OpenPsiEngine();

    [[nodiscard]] const PsiUrges&      urges() const { return _urges; }
    [[nodiscard]] const PsiModulators& modulators() const { return _modulators; }
    [[nodiscard]] std::string          emotionLabel() const;
    [[nodiscard]] float                valence() const;

    /// Apply external feedback (e.g., proof succeeded, contradiction detected, social praise).
    void rewardCompetence(float delta);
    void rewardCertainty(float delta);
    void rewardAffiliation(float delta);

    /// Integrate urge ODEs, encode OpenPsi+AtomStore state, query OPENPSI n-m-...-n net,
    /// and execute the chosen Action-Logic Psi opcode.
    PsiStepResult step(const AtomStore& store,
                       SubsystemCortexBank& bank,
                       const std::string& stimulusText = "",
                       float dt = 0.25f);

    [[nodiscard]] std::string statusReport() const;

private:
    PsiUrges      _urges;
    PsiModulators _modulators;
    std::string   _activeGoal = "maintain-coherence";
};

// -----------------------------------------------------------------------
// 2. GHOST — AtomSpace-backed conversational rule, wildcard & rejoinder engine

struct GhostRule {
    std::string            id;
    std::string            topic = "general";
    std::string            pattern;          // Case-insensitive glob with '*' capture slots
    std::string            responseTemplate; // Supports $0, $1, $emotion, $goal, $atoms, $topic
    std::string            goalBias;         // Optional OpenPsi demand cue
    float                  priority = 1.0f;
    std::vector<GhostRule> rejoinders;       // Follow-up rules active on the next turn
};

struct GhostTurnResult {
    std::string        matchedRuleId;
    std::string        activeTopic;
    std::string        reply;
    std::vector<std::string> captures;
    bool               usedRejoinder          = false;
    bool               usedKnowledgeBase      = false;
    bool               usedTinyCortexFallback = false;
    ActionDecision     decision;
    ActionInstruction  instruction;
    std::vector<float> encodedState;
};

class GhostEngine {
public:
    GhostEngine();

    /// Register a custom GHOST rule dynamically (e.g., from CLI `ghost-rule`).
    void addRule(GhostRule rule);
    [[nodiscard]] size_t ruleCount() const { return _rules.size(); }
    [[nodiscard]] const std::string& activeTopic() const { return _activeTopic; }

    /// Case-insensitive wildcard matcher supporting '*' capture groups.
    static bool matchPattern(const std::string& pattern,
                             const std::string& input,
                             std::vector<std::string>& captures);

    /// Execute one GHOST turn conditioned on OpenPsi's state + routed bottleneck latent,
    /// AtomStore + ReasoningEngine KB queries, and optional TinyCortexNN fallback.
    GhostTurnResult respond(AtomStore& store,
                            ReasoningEngine& reasoning,
                            SubsystemCortexBank& bank,
                            const PsiStepResult& psi,
                            const std::string& userText,
                            TinyCortexNN* fallbackCortex = nullptr,
                            const std::string& worldSummary = "",
                            LinkGrammarNL* linkGrammar = nullptr);

private:
    std::vector<GhostRule> _rules;
    std::vector<GhostRule> _pendingRejoinders;
    std::string            _activeTopic = "general";

    void installDefaultRules();
    std::string renderTemplate(const std::string& tpl,
                               const std::vector<std::string>& captures,
                               const AtomStore& store,
                               const PsiStepResult& psi) const;
};

// -----------------------------------------------------------------------
// 3. Eva — Embodied affective behavior engine (gaze, expression, gesture, prosody)

struct EvaBehaviorFrame {
    std::string        expression   = "calm_neutral";
    std::string        gazeTarget   = "user";
    std::string        gesture      = "calm_idle";
    float              valence      = 0.0f;
    float              arousal      = 0.35f;
    float              speechRate   = 1.0f;  // 0.75 .. 1.30
    float              speechPitch  = 1.0f;  // 0.85 .. 1.20
    float              speechEnergy = 0.5f;  // 0.20 .. 1.00
    ActionDecision     decision;
    ActionInstruction  instruction;

    [[nodiscard]] std::string toTelemetryLine() const;
    [[nodiscard]] std::string toJson() const;
};

class EvaBehaviorEngine {
public:
    EvaBehaviorEngine() = default;

    /// Synthesize synchronized affective behavior from OpenPsi state, GHOST turn,
    /// AtomStore salience, and routed GHOST -> EVA bottleneck latent vector.
    EvaBehaviorFrame synthesize(const AtomStore& store,
                                SubsystemCortexBank& bank,
                                const PsiStepResult& psi,
                                const GhostTurnResult& ghost);
};

// -----------------------------------------------------------------------
// 4. CognitiveOrchestrator — unified vertical OpenPsi -> GHOST -> Eva stack

struct CognitiveTurnResult {
    CognitivePersona persona = CognitivePersona::FULL;
    PsiStepResult    psi;
    GhostTurnResult  ghost;
    EvaBehaviorFrame eva;
    std::string      reply;
    std::vector<std::string> actionLogicTrace; // Formatted S-exprs executed this turn
    double           elapsedMs = 0.0;
};

class CognitiveOrchestrator {
public:
    explicit CognitiveOrchestrator(size_t stateDim = 32);

    SubsystemCortexBank&       cortexBank() { return _bank; }
    const SubsystemCortexBank& cortexBank() const { return _bank; }
    OpenPsiEngine&             openPsi()    { return _psi; }
    const OpenPsiEngine&       openPsi()    const { return _psi; }
    GhostEngine&               ghost()      { return _ghost; }
    const GhostEngine&         ghost()      const { return _ghost; }
    EvaBehaviorEngine&         eva()        { return _eva; }
    const EvaBehaviorEngine&   eva()        const { return _eva; }

    void setPersona(CognitivePersona p) { _persona = p; }
    [[nodiscard]] CognitivePersona persona() const { return _persona; }

    /// Execute one integrated cognitive turn with cross-subsystem latent routing.
    CognitiveTurnResult converse(AtomStore& store,
                                 ReasoningEngine& reasoning,
                                 TinyCortexNN* tinyCortex,
                                 const std::string& worldSummary,
                                 const std::string& userText,
                                 CognitivePersona overridePersona,
                                 LinkGrammarNL* linkGrammar = nullptr);

    CognitiveTurnResult converse(AtomStore& store,
                                 ReasoningEngine& reasoning,
                                 TinyCortexNN* tinyCortex,
                                 const std::string& worldSummary,
                                 const std::string& userText) {
        return converse(store, reasoning, tinyCortex, worldSummary, userText, _persona, nullptr);
    }

private:
    SubsystemCortexBank _bank;
    OpenPsiEngine       _psi;
    GhostEngine         _ghost;
    EvaBehaviorEngine   _eva;
    CognitivePersona    _persona = CognitivePersona::FULL;
};

} // namespace cog0
