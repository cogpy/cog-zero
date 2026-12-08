/*
 * src/CognitiveSpecializations.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 20 (Stages 2 & 3): OpenPsiEngine, GhostEngine, EvaBehaviorEngine,
 * and CognitiveOrchestrator driven by SubsystemCortexBank (n-m-...-n nets).
 */

#include "cog0/CognitiveSpecializations.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace cog0 {

namespace {

inline float clamp01(float v) {
    return std::max(0.0f, std::min(1.0f, v));
}

inline std::string trimCopy(const std::string& s) {
    size_t b = s.find_first_not_of(" \t\r\n");
    if (b == std::string::npos) return {};
    size_t e = s.find_last_not_of(" \t\r\n");
    return s.substr(b, e - b + 1);
}

inline std::string stripTrailingPunct(std::string s) {
    s = trimCopy(s);
    while (!s.empty() && (s.back() == '?' || s.back() == '!' || s.back() == '.' || s.back() == ',')) {
        s.pop_back();
    }
    return trimCopy(s);
}

inline std::string toLowerAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

inline bool containsAny(const std::string& lower, const std::vector<std::string>& needles) {
    for (const auto& w : needles) {
        if (lower.find(w) != std::string::npos) return true;
    }
    return false;
}

// Find a concept node in AtomStore matching `name` (exact first, then case-insensitive)
Handle findConceptFuzzy(const AtomStore& store, const std::string& rawName) {
    std::string q = stripTrailingPunct(rawName);
    if (q.empty()) return nullptr;
    if (auto exact = store.getNode(AtomType::CONCEPT, q)) return exact;
    std::string ql = toLowerAscii(q);
    for (const auto& a : store.getByType(AtomType::CONCEPT)) {
        if (toLowerAscii(a->name()) == ql) return a;
    }
    return nullptr;
}

size_t countContradictions(const AtomStore& store) {
    size_t cnt = 0;
    for (const auto& ev : store.getByType(AtomType::EVALUATION)) {
        const auto& out = ev->out();
        if (!out.empty() && out[0] && out[0]->type() == AtomType::PREDICATE &&
            out[0]->name() == "contradicts") {
            ++cnt;
        }
    }
    return cnt;
}

std::string jsonEscapeSimple(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 4);
    for (char c : s) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (c == '\n') { out += "\\n"; continue; }
        if (c == '\r') continue;
        out.push_back(c);
    }
    return out;
}

} // namespace

// -----------------------------------------------------------------------
// Persona helpers

const char* personaName(CognitivePersona p) {
    switch (p) {
        case CognitivePersona::DEFAULT: return "default";
        case CognitivePersona::OPENPSI: return "psi";
        case CognitivePersona::GHOST:   return "ghost";
        case CognitivePersona::EVA:     return "eva";
        case CognitivePersona::FULL:    return "full";
        default:                        return "unknown";
    }
}

bool parsePersona(const std::string& s, CognitivePersona& out) {
    std::string l = toLowerAscii(trimCopy(s));
    if (l == "default" || l == "cortex") { out = CognitivePersona::DEFAULT; return true; }
    if (l == "psi" || l == "openpsi")    { out = CognitivePersona::OPENPSI; return true; }
    if (l == "ghost")                    { out = CognitivePersona::GHOST;   return true; }
    if (l == "eva")                      { out = CognitivePersona::EVA;     return true; }
    if (l == "full" || l == "all")       { out = CognitivePersona::FULL;    return true; }
    return false;
}

// -----------------------------------------------------------------------
// 1. OpenPsiEngine

OpenPsiEngine::OpenPsiEngine() = default;

float OpenPsiEngine::valence() const {
    // Weighted positive satisfaction mapped to [-1, +1]
    float satisfaction = 0.25f * _urges.certainty
                       + 0.25f * _urges.competence
                       + 0.20f * _urges.affiliation
                       + 0.20f * _urges.integrity
                       + 0.10f * _urges.energy;
    return std::max(-1.0f, std::min(1.0f, (satisfaction - 0.55f) * 2.4f));
}

std::string OpenPsiEngine::emotionLabel() const {
    const float v = valence();
    const float a = _modulators.arousal;
    if (_urges.integrity < 0.48f) return "concerned";
    if (_urges.certainty < 0.55f && a >= 0.35f) return "curious";
    if (v >= 0.30f && _urges.affiliation >= 0.72f) return "warm";
    if (v >= 0.25f && _modulators.resolutionLevel >= 0.68f) return "focused";
    if (v >= 0.35f) return "confident";
    if (v < -0.15f) return "concerned";
    return "calm";
}

void OpenPsiEngine::rewardCompetence(float delta) {
    _urges.competence = clamp01(_urges.competence + delta);
}

void OpenPsiEngine::rewardCertainty(float delta) {
    _urges.certainty = clamp01(_urges.certainty + delta);
}

void OpenPsiEngine::rewardAffiliation(float delta) {
    _urges.affiliation = clamp01(_urges.affiliation + delta);
}

PsiStepResult OpenPsiEngine::step(const AtomStore& store,
                                  SubsystemCortexBank& bank,
                                  const std::string& stimulusText,
                                  float dt) {
    const std::string lower = toLowerAscii(stimulusText);
    const size_t contradictions = countContradictions(store);
    const size_t atomCount = store.size();

    // 1. Coupled Dorner urge ODE integration
    // Homeostatic drift + environmental perturbations
    _urges.energy = clamp01(_urges.energy - 0.015f * dt + 0.02f * (0.85f - _urges.energy) * dt);

    float integrityTarget = (contradictions == 0)
                          ? 0.92f
                          : clamp01(0.90f - 0.18f * static_cast<float>(contradictions));
    _urges.integrity = clamp01(_urges.integrity + 0.55f * (integrityTarget - _urges.integrity) * dt);

    if (!stimulusText.empty()) {
        // Social interaction gently lifts affiliation
        _urges.affiliation = clamp01(_urges.affiliation + 0.06f);
        if (stimulusText.find('?') != std::string::npos ||
            containsAny(lower, {"why", "how", "what", "prove", "is ", "unknown"})) {
            // Questions open an epistemic gap -> lowers certainty slightly -> drives curiosity
            _urges.certainty = clamp01(_urges.certainty - 0.08f);
        }
        if (containsAny(lower, {"urgent", "alert", "error", "warning", "fail", "critical", "flare"})) {
            _modulators.arousal = clamp01(_modulators.arousal + 0.18f);
            _urges.certainty = clamp01(_urges.certainty - 0.06f);
        }
        if (containsAny(lower, {"thank", "great", "awesome", "good", "hello", "hi"})) {
            _urges.affiliation = clamp01(_urges.affiliation + 0.08f);
            _urges.competence  = clamp01(_urges.competence + 0.04f);
        }
    }

    // Natural homeostatic recovery
    _urges.certainty   = clamp01(_urges.certainty   + 0.04f * (0.72f - _urges.certainty) * dt);
    _urges.competence  = clamp01(_urges.competence  + 0.04f * (0.75f - _urges.competence) * dt);
    _urges.affiliation = clamp01(_urges.affiliation + 0.03f * (0.68f - _urges.affiliation) * dt);

    // 2. Dominant demand identification (highest urgency = 1 - satisfaction)
    struct DemandEntry { const char* name; float val; const char* goal; };
    const DemandEntry entries[5] = {
        {"integrity",   _urges.integrity,   "resolve-contradictions"},
        {"certainty",   _urges.certainty,   "increase-epistemic-clarity"},
        {"competence",  _urges.competence,  "achieve-active-goal"},
        {"affiliation", _urges.affiliation, "strengthen-rapport"},
        {"energy",      _urges.energy,      "conserve-compute"}
    };
    size_t bestIdx = 0;
    float bestUrg = 1.0f - entries[0].val;
    for (size_t i = 1; i < 5; ++i) {
        float urg = 1.0f - entries[i].val;
        if (urg > bestUrg) {
            bestUrg = urg;
            bestIdx = i;
        }
    }

    // 3. Encode live AtomStore + OpenPsi state for OPENPSI n-m-...-n specialist
    auto stateVec = AtomSpaceTraceHarvester::encodeAtomSpace(store, stimulusText, bank.stateDim());
    if (stateVec.size() >= 14) {
        stateVec[8]  = _urges.energy;
        stateVec[9]  = _modulators.arousal;
        stateVec[10] = _urges.affiliation;
        stateVec[11] = _urges.competence;
        stateVec[12] = _urges.certainty;
        stateVec[13] = 1.0f - _urges.integrity;
    }

    auto decision = bank.decide(SubsystemId::OPENPSI, stateVec);

    // 4. Execute chosen Action-Logic Psi opcode on modulators & active goal
    ActionInstruction inst;
    inst.op = decision.op;
    inst.confidence = decision.confidence;

    switch (decision.op) {
        case ActionOpcode::PSI_MODULATE_AROUSAL: {
            float targetArousal = clamp01(0.28f + 0.65f * bestUrg + 0.15f * (1.0f - _urges.integrity));
            _modulators.arousal = clamp01(0.55f * _modulators.arousal + 0.45f * targetArousal);
            _modulators.securingRate = clamp01(0.35f + 0.55f * _modulators.arousal);
            inst.args = {std::to_string(static_cast<int>(_modulators.arousal * 100.0f)) + "%"};
            break;
        }
        case ActionOpcode::PSI_SET_RESOLUTION: {
            float targetRes = clamp01(0.50f + 0.45f * (1.0f - _urges.certainty) + 0.15f * (1.0f - _modulators.arousal));
            _modulators.resolutionLevel = clamp01(0.5f * _modulators.resolutionLevel + 0.5f * targetRes);
            inst.args = {std::to_string(static_cast<int>(_modulators.resolutionLevel * 100.0f)) + "%"};
            break;
        }
        case ActionOpcode::PSI_SELECT_DEMAND: {
            _activeGoal = entries[bestIdx].goal;
            _modulators.selectionThreshold = clamp01(0.40f + 0.45f * bestUrg);
            inst.args = {entries[bestIdx].name};
            break;
        }
        case ActionOpcode::PSI_COMMIT_GOAL: {
            _activeGoal = entries[bestIdx].goal;
            _modulators.selectionThreshold = clamp01(_modulators.selectionThreshold + 0.10f);
            _modulators.resolutionLevel    = clamp01(_modulators.resolutionLevel + 0.05f);
            inst.args = {_activeGoal};
            break;
        }
        default: {
            // ROUTE_LATENT / NOP still updates gentle baseline modulators
            _modulators.arousal = clamp01(0.75f * _modulators.arousal + 0.25f * (0.30f + 0.45f * bestUrg));
            _activeGoal = entries[bestIdx].goal;
            inst.args = {"GHOST", entries[bestIdx].name};
            break;
        }
    }

    (void)atomCount;

    PsiStepResult res;
    res.urges           = _urges;
    res.modulators      = _modulators;
    res.dominantDemand  = entries[bestIdx].name;
    res.dominantUrgency = bestUrg;
    res.valence         = valence();
    res.arousal         = _modulators.arousal;
    res.emotionLabel    = emotionLabel();
    res.selectedGoal    = _activeGoal;
    res.decision        = std::move(decision);
    res.instruction     = std::move(inst);
    res.encodedState    = std::move(stateVec);
    return res;
}

std::string OpenPsiEngine::statusReport() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "=== OpenPsi Cognitive State ===\n"
        << "  Emotion  : " << emotionLabel()
        << "  (valence=" << valence() << ", arousal=" << _modulators.arousal << ")\n"
        << "  Goal     : " << _activeGoal << "\n"
        << "  Urges    : energy=" << _urges.energy
        << "  certainty=" << _urges.certainty
        << "  competence=" << _urges.competence
        << "  affiliation=" << _urges.affiliation
        << "  integrity=" << _urges.integrity << "\n"
        << "  Modulate : arousal=" << _modulators.arousal
        << "  resolution=" << _modulators.resolutionLevel
        << "  threshold=" << _modulators.selectionThreshold
        << "  securing=" << _modulators.securingRate << "\n";
    return oss.str();
}

// -----------------------------------------------------------------------
// 2. GhostEngine

GhostEngine::GhostEngine() {
    installDefaultRules();
}

void GhostEngine::addRule(GhostRule rule) {
    if (rule.id.empty()) {
        rule.id = "custom_" + std::to_string(_rules.size() + 1);
    }
    // Custom rules go to the front so user rules take precedence over defaults
    _rules.insert(_rules.begin(), std::move(rule));
}

bool GhostEngine::matchPattern(const std::string& pattern,
                               const std::string& input,
                               std::vector<std::string>& captures) {
    captures.clear();
    const std::string p = toLowerAscii(trimCopy(pattern));
    const std::string s = toLowerAscii(stripTrailingPunct(input));

    // Split pattern on '*'
    std::vector<std::string> parts;
    size_t start = 0;
    while (true) {
        size_t pos = p.find('*', start);
        if (pos == std::string::npos) {
            parts.push_back(p.substr(start));
            break;
        }
        parts.push_back(p.substr(start, pos - start));
        start = pos + 1;
    }

    if (parts.size() == 1) {
        return s == parts[0];
    }

    // Must start with parts[0]
    size_t cur = 0;
    if (!parts[0].empty()) {
        if (s.rfind(parts[0], 0) != 0) return false;
        cur = parts[0].size();
    }

    // Must end with parts.back()
    const std::string& tail = parts.back();
    size_t endLimit = s.size();
    if (!tail.empty()) {
        if (s.size() < cur + tail.size()) return false;
        if (s.compare(s.size() - tail.size(), tail.size(), tail) != 0) return false;
        endLimit = s.size() - tail.size();
    }

    // Match middle literal segments left-to-right and record captured spans
    for (size_t i = 1; i + 1 < parts.size(); ++i) {
        const std::string& lit = parts[i];
        if (lit.empty()) {
            captures.emplace_back();
            continue;
        }
        size_t found = s.find(lit, cur);
        if (found == std::string::npos || found + lit.size() > endLimit) return false;
        captures.push_back(trimCopy(input.substr(cur, found - cur)));
        cur = found + lit.size();
    }

    // Capture the final wildcard span before tail
    if (cur <= endLimit) {
        std::string lastCap = (cur < input.size())
                            ? stripTrailingPunct(input.substr(cur, std::min(endLimit, input.size()) - cur))
                            : std::string();
        captures.push_back(std::move(lastCap));
    }
    return true;
}

void GhostEngine::installDefaultRules() {
    // 1. Social greeting with stateful rejoinders
    {
        GhostRule r;
        r.id = "ghost_greet";
        r.topic = "social";
        r.pattern = "hello*";
        r.responseTemplate = "Hello! I am feeling $emotion with $atoms atoms active. Want to explore knowledge or run a proof?";
        r.goalBias = "affiliation";
        r.priority = 2.0f;

        GhostRule rj1;
        rj1.id = "ghost_greet_rejoinder_proof";
        rj1.topic = "knowledge";
        rj1.pattern = "*proof*";
        rj1.responseTemplate = "Great — ask me 'is <A> a <B>?' or teach me '<A> is a <B>' and I will chain it in AtomStore!";
        rj1.priority = 3.0f;

        GhostRule rj2;
        rj2.id = "ghost_greet_rejoinder_yes";
        rj2.topic = "knowledge";
        rj2.pattern = "yes*";
        rj2.responseTemplate = "Ready! Try asking 'what is <concept>?' or teaching me a new inheritance relation.";
        rj2.priority = 2.5f;

        r.rejoinders = {rj1, rj2};
        _rules.push_back(std::move(r));
    }
    {
        GhostRule r;
        r.id = "ghost_hi";
        r.topic = "social";
        r.pattern = "hi*";
        r.responseTemplate = "Hi there! My OpenPsi state is $emotion and my active goal is '$goal'. How can I help?";
        r.goalBias = "affiliation";
        r.priority = 1.8f;
        _rules.push_back(std::move(r));
    }
    // 2. Emotional / OpenPsi introspection
    {
        GhostRule r;
        r.id = "ghost_feel";
        r.topic = "psi";
        r.pattern = "how are you*";
        r.responseTemplate = "I am $emotion right now — focused on '$goal' with $atoms atoms in memory.";
        r.goalBias = "affiliation";
        r.priority = 2.2f;
        _rules.push_back(std::move(r));
    }
    {
        GhostRule r;
        r.id = "ghost_feel2";
        r.topic = "psi";
        r.pattern = "how do you feel*";
        r.responseTemplate = "My OpenPsi modulators read $emotion (active goal: '$goal').";
        r.goalBias = "certainty";
        r.priority = 2.2f;
        _rules.push_back(std::move(r));
    }
    {
        GhostRule r;
        r.id = "ghost_goal";
        r.topic = "psi";
        r.pattern = "what is your goal*";
        r.responseTemplate = "My dominant OpenPsi goal is '$goal' (mood: $emotion, topic: $topic).";
        r.goalBias = "competence";
        r.priority = 2.2f;
        _rules.push_back(std::move(r));
    }
}

std::string GhostEngine::renderTemplate(const std::string& tpl,
                                        const std::vector<std::string>& captures,
                                        const AtomStore& store,
                                        const PsiStepResult& psi) const {
    std::string out = tpl;
    auto replaceAll = [&](const std::string& key, const std::string& val) {
        size_t pos = 0;
        while ((pos = out.find(key, pos)) != std::string::npos) {
            out.replace(pos, key.size(), val);
            pos += val.size();
        }
    };
    for (size_t i = 0; i < captures.size(); ++i) {
        replaceAll("$" + std::to_string(i), captures[i]);
    }
    replaceAll("$emotion", psi.emotionLabel);
    replaceAll("$goal",    psi.selectedGoal);
    replaceAll("$atoms",   std::to_string(store.size()));
    replaceAll("$topic",   _activeTopic);
    return out;
}

GhostTurnResult GhostEngine::respond(AtomStore& store,
                                     ReasoningEngine& reasoning,
                                     SubsystemCortexBank& bank,
                                     const PsiStepResult& psi,
                                     const std::string& userText,
                                     TinyCortexNN* fallbackCortex,
                                     const std::string& worldSummary,
                                     LinkGrammarNL* linkGrammar) {
    GhostTurnResult res;

    // 1. Build GHOST state vector + fold in OpenPsi bottleneck latent!
    auto baseState = AtomSpaceTraceHarvester::encodeAtomSpace(store, userText, bank.stateDim());
    if (!psi.encodedState.empty()) {
        baseState = bank.routeLatent(SubsystemId::OPENPSI, psi.encodedState,
                                     SubsystemId::GHOST, baseState, 0.35f);
    }
    res.encodedState = baseState;
    res.decision     = bank.decide(SubsystemId::GHOST, baseState);
    res.instruction.op         = res.decision.op;
    res.instruction.confidence = res.decision.confidence;

    std::vector<std::string> caps;

    // 2. Check pending rejoinders first (classic GHOST stateful turn chaining)
    for (const auto& rj : _pendingRejoinders) {
        if (matchPattern(rj.pattern, userText, caps)) {
            _activeTopic         = rj.topic;
            res.matchedRuleId    = rj.id;
            res.activeTopic      = _activeTopic;
            res.captures         = caps;
            res.usedRejoinder    = true;
            res.reply            = renderTemplate(rj.responseTemplate, caps, store, psi);
            res.instruction.op   = ActionOpcode::GHOST_REJOINDER;
            res.instruction.args = {rj.id};
            _pendingRejoinders   = rj.rejoinders;
            return res;
        }
    }
    _pendingRejoinders.clear();

    // 3. Built-in AtomSpace KB queries & live fact teaching (GHOST <-> AtomStore grounding)
    // 3a. "is <A> a <B>" or "does <A> inherit <B>" -> ReasoningEngine::proveInherits
    if (matchPattern("is * a *", userText, caps) ||
        matchPattern("is * an *", userText, caps) ||
        matchPattern("does * inherit *", userText, caps)) {
        if (caps.size() >= 2 && !caps[0].empty() && !caps[1].empty()) {
            auto na = findConceptFuzzy(store, caps[0]);
            auto nb = findConceptFuzzy(store, caps[1]);
            std::string aName = na ? na->name() : stripTrailingPunct(caps[0]);
            std::string bName = nb ? nb->name() : stripTrailingPunct(caps[1]);

            auto proof = reasoning.proveInherits(aName, bName);
            _activeTopic          = "knowledge";
            res.matchedRuleId     = "ghost_kb_prove_inherits";
            res.activeTopic       = _activeTopic;
            res.captures          = {aName, bName};
            res.usedKnowledgeBase = true;
            res.instruction.op    = ActionOpcode::GHOST_QUERY_KB;
            res.instruction.args  = {aName, bName};

            if (proof.proved) {
                std::ostringstream oss;
                oss << "Yes — proved in AtomStore (";
                for (size_t i = 0; i < proof.steps.size(); ++i) {
                    if (i > 0) oss << "; ";
                    oss << proof.steps[i];
                }
                oss << ", strength=" << std::fixed << std::setprecision(2) << proof.strength << ").";
                res.reply = oss.str();
            } else {
                res.reply = "I cannot currently prove that '" + aName + "' inherits '" + bName
                          + "' in my AtomStore. You can teach me with '" + aName + " is a " + bName + "'.";
            }
            return res;
        }
    }

    // 3b. "what is *" or "tell me about *" -> AtomStore neighborhood lookup
    if (matchPattern("what is *", userText, caps) ||
        matchPattern("tell me about *", userText, caps)) {
        if (!caps.empty() && !caps[0].empty()) {
            auto node = findConceptFuzzy(store, caps[0]);
            _activeTopic          = "knowledge";
            res.matchedRuleId     = "ghost_kb_describe";
            res.activeTopic       = _activeTopic;
            res.captures          = caps;
            res.usedKnowledgeBase = true;
            res.instruction.op    = ActionOpcode::GHOST_QUERY_KB;
            res.instruction.args  = {stripTrailingPunct(caps[0])};

            if (node) {
                auto inh = store.snapshotBinaryLinks(AtomType::INHERITANCE);
                std::vector<std::string> parents, children;
                for (const auto& e : inh) {
                    if (e.src->id() == node->id()) parents.push_back(e.dst->name());
                    if (e.dst->id() == node->id()) children.push_back(e.src->name());
                }
                std::ostringstream oss;
                auto tv = store.getTV(node);
                oss << node->name() << " is in my AtomStore (strength="
                    << std::fixed << std::setprecision(2) << tv.strength
                    << ", sti=" << node->sti() << ")";
                if (!parents.empty()) {
                    oss << "; inherits: ";
                    for (size_t i = 0; i < parents.size(); ++i) {
                        if (i > 0) oss << ", ";
                        oss << parents[i];
                    }
                }
                if (!children.empty()) {
                    oss << "; specialized by: ";
                    for (size_t i = 0; i < children.size(); ++i) {
                        if (i > 0) oss << ", ";
                        oss << children[i];
                    }
                }
                oss << ".";
                res.reply = oss.str();
            } else {
                res.reply = "I don't have a concept for '" + stripTrailingPunct(caps[0])
                          + "' yet. Teach me via '" + stripTrailingPunct(caps[0]) + " is a <Category>'.";
            }
            return res;
        }
    }

    // 3c. Link Grammar + RelEx/R2L deep grammatical understanding (preferred over naive "* is a *" string splitting)
    if (linkGrammar != nullptr) {
        auto nl = linkGrammar->process(userText, nullptr);
        const bool knownVerb = !nl.relex.mainVerb.empty() &&
                               linkGrammar->dictionary().hasExactWord(toLowerAscii(nl.relex.mainVerb));
        if (nl.linkage.complete && !nl.relex.relations.empty() &&
            (knownVerb || nl.linkage.totalCost < 0.35f)) {
            if (nl.relex.mood == SentenceMood::YES_NO_QUESTION ||
                nl.relex.mood == SentenceMood::WH_QUESTION) {
                std::string ans = linkGrammar->answerQuestion(nl.relex, store, reasoning);
                if (!ans.empty()) {
                    _activeTopic          = "knowledge";
                    res.matchedRuleId     = "ghost_lg_relex_qa";
                    res.activeTopic       = _activeTopic;
                    res.usedKnowledgeBase = true;
                    if (!nl.relex.subject.empty()) res.captures.push_back(nl.relex.subject);
                    res.instruction.op    = ActionOpcode::GHOST_QUERY_KB;
                    res.instruction.args  = {"LG", nl.relex.subject.empty() ? nl.relex.mainVerb : nl.relex.subject};
                    res.reply             = ans;
                    return res;
                }
            } else if (nl.relex.mood == SentenceMood::DECLARATIVE && !nl.relex.atomeseForms.empty()) {
                // Only intercept declarative ingestion if no custom user rule explicitly matches
                bool customRuleMatch = false;
                for (const auto& rule : _rules) {
                    if (rule.id.rfind("ghost_", 0) == 0) continue; // skip built-in seeds
                    std::vector<std::string> tmpCaps;
                    if (matchPattern(rule.pattern, userText, tmpCaps)) {
                        customRuleMatch = true;
                        break;
                    }
                }
                if (!customRuleMatch) {
                    size_t ingested = RelExExtractor::ingestToAtomStore(nl.relex, store);
                    if (ingested > 0) {
                        _activeTopic          = "knowledge";
                        res.matchedRuleId     = "ghost_lg_relex_ingest";
                        res.activeTopic       = _activeTopic;
                        res.usedKnowledgeBase = true;
                        if (!nl.relex.subject.empty()) res.captures.push_back(nl.relex.subject);
                        res.instruction.op    = ActionOpcode::GHOST_UTTER;
                        res.instruction.args  = {"LG_INGEST", std::to_string(ingested)};
                        std::ostringstream oss;
                        oss << "Parsed via Link Grammar (Matula=" << nl.linkage.matulaCode
                            << ", " << ingested << " AtomStore relation(s)): ";
                        if (!nl.realizedParaphrase.empty()) oss << nl.realizedParaphrase;
                        else oss << nl.relex.summary();
                        res.reply = oss.str();
                        return res;
                    }
                }
            }
        }
    }

    // 3d. Fallback fact assertion "<A> is a <B>" when Link Grammar wasn't attached or parse was partial
    if (userText.find('?') == std::string::npos &&
        (matchPattern("* is a *", userText, caps) || matchPattern("* is an *", userText, caps))) {
        if (caps.size() >= 2 && !caps[0].empty() && !caps[1].empty() &&
            toLowerAscii(caps[0]) != "what" && toLowerAscii(caps[0]) != "how") {
            std::string a = stripTrailingPunct(caps[0]);
            std::string b = stripTrailingPunct(caps[1]);
            auto na = store.addNode(AtomType::CONCEPT, a);
            auto nb = store.addNode(AtomType::CONCEPT, b);
            auto lnk = store.addLink(AtomType::INHERITANCE, {na, nb});
            if (lnk && lnk->recordKind() != RecordKind::AXIOM) {
                store.setDynamics(lnk, TruthValue{0.90, 0.75}, 1.0, RecordKind::HYPOTHESIS);
            }
            _activeTopic          = "knowledge";
            res.matchedRuleId     = "ghost_kb_assert_inherits";
            res.activeTopic       = _activeTopic;
            res.captures          = {a, b};
            res.usedKnowledgeBase = true;
            res.instruction.op    = ActionOpcode::GHOST_UTTER;
            res.instruction.args  = {"asserted", a, b};
            res.reply = "Learned: (" + a + " -> " + b + ") recorded as an AtomStore inheritance hypothesis.";
            return res;
        }
    }

    // 4. Match custom & built-in GHOST rules (scored by priority + topic stickiness + OpenPsi goal bias)
    const GhostRule* bestRule = nullptr;
    float bestScore = -1e9f;
    std::vector<std::string> bestCaps;
    for (const auto& rule : _rules) {
        std::vector<std::string> c;
        if (matchPattern(rule.pattern, userText, c)) {
            float score = rule.priority;
            if (rule.topic == _activeTopic) score += 0.35f;
            if (!rule.goalBias.empty() && rule.goalBias == psi.dominantDemand) score += 0.40f;
            if (score > bestScore) {
                bestScore = score;
                bestRule  = &rule;
                bestCaps  = std::move(c);
            }
        }
    }

    if (bestRule) {
        _activeTopic         = bestRule->topic;
        res.matchedRuleId    = bestRule->id;
        res.activeTopic      = _activeTopic;
        res.captures         = bestCaps;
        res.reply            = renderTemplate(bestRule->responseTemplate, bestCaps, store, psi);
        res.instruction.op   = ActionOpcode::GHOST_MATCH_RULE;
        res.instruction.args = {bestRule->id};
        _pendingRejoinders   = bestRule->rejoinders;
        return res;
    }

    // 5. Fallback to TinyCortexNN if available, else grounded introspective reply
    res.activeTopic = _activeTopic;
    if (fallbackCortex != nullptr && fallbackCortex->trainSteps() > 0) {
        auto gen = fallbackCortex->reply(worldSummary, {_activeTopic, psi.emotionLabel}, userText);
        res.matchedRuleId          = "tiny_cortex_fallback";
        res.usedTinyCortexFallback = true;
        res.reply                  = gen.text;
        res.instruction.op         = ActionOpcode::GHOST_UTTER;
        res.instruction.args       = {"tiny_cortex"};
        return res;
    }

    res.matchedRuleId    = "ghost_grounded_fallback";
    res.instruction.op   = ActionOpcode::GHOST_UTTER;
    res.instruction.args = {"fallback"};
    auto top = store.snapshotTopConcepts(3);
    std::ostringstream oss;
    oss << "Noted (mood=" << psi.emotionLabel << ", goal=" << psi.selectedGoal << "). ";
    if (!top.empty()) {
        oss << "Top active concepts: ";
        for (size_t i = 0; i < top.size(); ++i) {
            if (i > 0) oss << ", ";
            oss << top[i].name;
        }
        oss << ".";
    } else {
        oss << "Teach me a fact with '<A> is a <B>' or add a GHOST rule via 'ghost-rule'.";
    }
    res.reply = oss.str();
    return res;
}

// -----------------------------------------------------------------------
// 3. EvaBehaviorEngine

std::string EvaBehaviorFrame::toTelemetryLine() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(2);
    oss << "[Eva] expr=" << expression
        << " gaze=" << gazeTarget
        << " gesture=" << gesture
        << " prosody=(rate=" << speechRate
        << ", pitch=" << speechPitch
        << ", energy=" << speechEnergy << ")"
        << " op=" << ActionLogicISA::formatSExpr(instruction);
    return oss.str();
}

std::string EvaBehaviorFrame::toJson() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(3);
    oss << "{"
        << "\"expression\":\"" << jsonEscapeSimple(expression) << "\","
        << "\"gaze_target\":\"" << jsonEscapeSimple(gazeTarget) << "\","
        << "\"gesture\":\"" << jsonEscapeSimple(gesture) << "\","
        << "\"valence\":" << valence << ","
        << "\"arousal\":" << arousal << ","
        << "\"speech_rate\":" << speechRate << ","
        << "\"speech_pitch\":" << speechPitch << ","
        << "\"speech_energy\":" << speechEnergy << ","
        << "\"action_logic\":\"" << jsonEscapeSimple(ActionLogicISA::formatSExpr(instruction)) << "\""
        << "}";
    return oss.str();
}

EvaBehaviorFrame EvaBehaviorEngine::synthesize(const AtomStore& store,
                                               SubsystemCortexBank& bank,
                                               const PsiStepResult& psi,
                                               const GhostTurnResult& ghost) {
    EvaBehaviorFrame frame;
    frame.valence = psi.valence;
    frame.arousal = psi.arousal;

    // 1. Build Eva state + route GHOST bottleneck latent -> EVA
    auto evaState = AtomSpaceTraceHarvester::encodeAtomSpace(store, ghost.reply, bank.stateDim());
    if (!ghost.encodedState.empty()) {
        evaState = bank.routeLatent(SubsystemId::GHOST, ghost.encodedState,
                                    SubsystemId::EVA, evaState, 0.40f);
    }
    if (evaState.size() >= 14) {
        evaState[11] = clamp01(0.5f + 0.5f * psi.valence);
        evaState[12] = psi.urges.certainty;
        evaState[13] = psi.arousal;
    }

    frame.decision = bank.decide(SubsystemId::EVA, evaState);
    frame.instruction.op         = frame.decision.op;
    frame.instruction.confidence = frame.decision.confidence;

    // 2. Map OpenPsi affect to facial expression
    if (psi.emotionLabel == "warm" || psi.emotionLabel == "confident") {
        frame.expression = "warm_smile";
    } else if (psi.emotionLabel == "curious") {
        frame.expression = "curious_brow";
    } else if (psi.emotionLabel == "focused") {
        frame.expression = "focused_gaze";
    } else if (psi.emotionLabel == "concerned") {
        frame.expression = "concerned_tilt";
    } else {
        frame.expression = "calm_neutral";
    }

    // 3. Select gaze target (captured concept > salient AtomStore concept > user)
    if (!ghost.captures.empty() && !ghost.captures[0].empty()) {
        frame.gazeTarget = "concept:" + ghost.captures[0];
    } else {
        auto top = store.snapshotTopConcepts(1);
        frame.gazeTarget = (!top.empty() && top[0].sti > 0.7) ? ("concept:" + top[0].name) : "user";
    }

    // 4. Synchronize gesture & Action-Logic args with EVA opcode + dialogue context
    if (ghost.matchedRuleId == "ghost_greet" || ghost.matchedRuleId == "ghost_hi") {
        frame.gesture = "open_hand_wave";
    } else if (ghost.usedKnowledgeBase) {
        frame.gesture = "pointing_emphasis";
    } else if (psi.emotionLabel == "curious") {
        frame.gesture = "thoughtful_tilt";
    } else if (psi.valence > 0.15f) {
        frame.gesture = "subtle_nod";
    } else {
        frame.gesture = "calm_idle";
    }

    // 5. Continuous prosody curves driven by OpenPsi arousal & valence
    frame.speechRate   = std::max(0.75f, std::min(1.30f, 0.90f + 0.35f * psi.arousal));
    frame.speechPitch  = std::max(0.85f, std::min(1.20f, 0.98f + 0.14f * psi.valence + 0.06f * psi.arousal));
    frame.speechEnergy = clamp01(0.38f + 0.45f * psi.arousal + 0.15f * std::max(0.0f, psi.valence));

    switch (frame.decision.op) {
        case ActionOpcode::EVA_GAZE_AT:
            frame.instruction.args = {frame.gazeTarget};
            break;
        case ActionOpcode::EVA_EXPRESS:
            frame.instruction.args = {frame.expression, std::to_string(static_cast<int>(frame.speechEnergy * 100.0f)) + "%"};
            break;
        case ActionOpcode::EVA_GESTURE:
            frame.instruction.args = {frame.gesture};
            break;
        case ActionOpcode::EVA_SPEAK_SYNC:
            frame.instruction.args = {frame.expression, frame.gazeTarget};
            break;
        default:
            frame.instruction.args = {frame.expression};
            break;
    }

    return frame;
}

// -----------------------------------------------------------------------
// 4. CognitiveOrchestrator

CognitiveOrchestrator::CognitiveOrchestrator(size_t stateDim)
    : _bank(stateDim) {}

CognitiveTurnResult CognitiveOrchestrator::converse(AtomStore& store,
                                                    ReasoningEngine& reasoning,
                                                    TinyCortexNN* tinyCortex,
                                                    const std::string& worldSummary,
                                                    const std::string& userText,
                                                    CognitivePersona overridePersona,
                                                    LinkGrammarNL* linkGrammar) {
    auto t0 = std::chrono::steady_clock::now();

    CognitiveTurnResult out;
    out.persona = overridePersona;

    // 1. OpenPsi motivational & modulator step
    out.psi = _psi.step(store, _bank, userText, 0.25f);
    out.actionLogicTrace.push_back(ActionLogicISA::formatSExpr(out.psi.instruction));

    // 2. GHOST dialogue & AtomSpace grounding step (with OPENPSI -> GHOST latent handoff + LinkGrammarNL)
    out.ghost = _ghost.respond(store, reasoning, _bank, out.psi, userText, tinyCortex, worldSummary, linkGrammar);
    out.actionLogicTrace.push_back(ActionLogicISA::formatSExpr(out.ghost.instruction));

    // Feed competence / certainty reward back into OpenPsi
    if (out.ghost.usedKnowledgeBase) {
        _psi.rewardCompetence(0.06f);
        _psi.rewardCertainty(0.08f);
    } else if (out.ghost.usedRejoinder || out.ghost.matchedRuleId != "ghost_grounded_fallback") {
        _psi.rewardAffiliation(0.04f);
    }

    // 3. Eva affective behavioral synthesis (with GHOST -> EVA latent handoff)
    out.eva = _eva.synthesize(store, _bank, out.psi, out.ghost);
    out.actionLogicTrace.push_back(ActionLogicISA::formatSExpr(out.eva.instruction));

    // 4. Format persona-appropriate primary reply
    switch (overridePersona) {
        case CognitivePersona::OPENPSI: {
            std::ostringstream oss;
            oss << "[OpenPsi:" << out.psi.emotionLabel
                << " demand=" << out.psi.dominantDemand
                << " goal=" << out.psi.selectedGoal << "] " << out.ghost.reply;
            out.reply = oss.str();
            break;
        }
        case CognitivePersona::EVA: {
            out.reply = out.ghost.reply + "\n  " + out.eva.toTelemetryLine();
            break;
        }
        case CognitivePersona::GHOST: {
            out.reply = out.ghost.reply;
            break;
        }
        case CognitivePersona::FULL:
        case CognitivePersona::DEFAULT:
        default: {
            out.reply = out.ghost.reply;
            break;
        }
    }

    // 5. Gentle physics step on AtomStore
    store.stepPhysics(0.10);

    auto t1 = std::chrono::steady_clock::now();
    out.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return out;
}

} // namespace cog0
