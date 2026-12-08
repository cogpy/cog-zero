/*
 * src/NeuroSymbolicHemisphere.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Complementary neuro-symbolic hemisphere implementation:
 * couples a holographic spectral narrative field "(story)" with the
 * symbolic AtomStore differential physis "[world]" using bounded-salience
 * snapshots, single-lock batched resonance, sliding-window hypothesis
 * promotion, Echo complement probing, full-state serialization, and an
 * optional dedicated parallel worker thread.
 */

#include "cog0/NeuroSymbolicHemisphere.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace cog0 {

namespace {

bool isMetadataConcept(const std::string& name) {
    return name.rfind("Cycle:", 0) == 0
        || name.rfind("Duration:", 0) == 0
        || name.rfind("Source:", 0) == 0
        || name.rfind("Modality:", 0) == 0
        || name.rfind("Priority:", 0) == 0
        || name.rfind("AttentionFlag:", 0) == 0
        || name.rfind("AgentProperty:", 0) == 0;
}

} // anonymous namespace

std::string cognitiveModeName(CognitiveMode m) {
    switch (m) {
        case CognitiveMode::EXPLORATION:   return "EXPLORATION";
        case CognitiveMode::EXPLOITATION:  return "EXPLOITATION";
        case CognitiveMode::CONSOLIDATION: return "CONSOLIDATION";
        case CognitiveMode::ALARM:         return "ALARM";
    }
    return "EXPLOITATION";
}

NeuroSymbolicHemisphere::NeuroSymbolicHemisphere(std::shared_ptr<AtomStore> store,
                                                 HemisphereConfig cfg)
    : _store(std::move(store))
    , _cfg(cfg)
    , _encoder(cfg.dim, cfg.seed)
    , _block(_encoder.dim(), cfg.numHeads, _encoder.dim() * 2,
             AttentionMode::HOLOGRAPHIC_SPECTRAL, cfg.seed + 101)
    , _predictor(_encoder.dim(), _encoder.dim(), cfg.seed + 211)
    , _reservoir(_encoder.dim(), cfg.reservoirDim, _encoder.dim(),
                 cfg.reservoirSpectralRadius, cfg.reservoirLeakRate, 0.20, cfg.seed + 307)
    , _transitionBundle(_encoder.dim(), 0.0)
    , _narrativeState(_encoder.dim(), 0.0)
    , _lastStoryState(_encoder.dim(), 0.0)
    , _lastResState(cfg.reservoirDim, 0.0)
    , _lastPrediction(_encoder.dim(), 0.0)
{
    // Initialize predictor near zero-bias scaled identity for stable online adaptation
    const size_t D = _encoder.dim();
    auto& W = _predictor.linear().weights();
    std::fill(W.begin(), W.end(), 0.0);
    for (size_t i = 0; i < D; ++i) {
        W[i * D + i] = 0.2;
    }
}

NeuroSymbolicHemisphere::~NeuroSymbolicHemisphere() {
    stopAsync();
}

// =========================================================================
// Parallel Async Worker Thread
// =========================================================================

void NeuroSymbolicHemisphere::startAsync() {
    if (_asyncRunning.exchange(true)) return;
    _asyncThread = std::thread([this]() { asyncWorkerLoop(); });
}

void NeuroSymbolicHemisphere::stopAsync() {
    if (!_asyncRunning.exchange(false)) {
        if (_asyncThread.joinable()) _asyncThread.join();
        return;
    }
    _queueCv.notify_all();
    if (_asyncThread.joinable()) _asyncThread.join();
}

void NeuroSymbolicHemisphere::enqueueBeat(const std::string& focusConcept) {
    {
        std::lock_guard<std::mutex> lk(_queueMutex);
        // Bound queue length to avoid unbounded backlog if producer outpaces (story)
        if (_beatQueue.size() >= 1024) _beatQueue.pop_front();
        _beatQueue.push_back(focusConcept);
    }
    _queueCv.notify_one();
}

void NeuroSymbolicHemisphere::flushAsync() {
    std::unique_lock<std::mutex> lk(_queueMutex);
    _doneCv.wait(lk, [this]() {
        return (_beatQueue.empty() && !_processingBeat) || !_asyncRunning.load();
    });
}

size_t NeuroSymbolicHemisphere::pendingBeats() const {
    std::lock_guard<std::mutex> lk(const_cast<std::mutex&>(_queueMutex));
    return _beatQueue.size();
}

void NeuroSymbolicHemisphere::asyncWorkerLoop() {
    while (true) {
        std::string beat;
        {
            std::unique_lock<std::mutex> lk(_queueMutex);
            _queueCv.wait(lk, [this]() {
                return !_beatQueue.empty() || !_asyncRunning.load();
            });
            if (_beatQueue.empty() && !_asyncRunning.load()) break;
            beat = std::move(_beatQueue.front());
            _beatQueue.pop_front();
            _processingBeat = true;
        }
        // Async worker runs with runPhysis=false so [world] physis/reasoning keeps full speed
        step(beat, /*runPhysis=*/false);
        {
            std::lock_guard<std::mutex> lk(_queueMutex);
            _processingBeat = false;
            if (_beatQueue.empty()) _doneCv.notify_all();
        }
    }
    _doneCv.notify_all();
}

// =========================================================================
// Core Dual-Hemisphere Operations
// =========================================================================

Vec NeuroSymbolicHemisphere::groundCurrentWorld(
    const std::string& focusConcept,
    const std::vector<AtomStore::ConceptSnapshot>& pool,
    const std::vector<const Vec*>& poolVecs)
{
    const size_t D = _encoder.dim();
    Vec scene(D, 0.0);

    const Vec* focusPtr = nullptr;
    if (!focusConcept.empty()) {
        // Focus node grounding/STI/force already applied atomically by groundAndSnapshot().
        // Reuse its precomputed poolVec pointer when present to avoid re-hashing.
        for (size_t i = 0; i < pool.size(); ++i) {
            if (pool[i].name == focusConcept && poolVecs[i] != nullptr) {
                focusPtr = poolVecs[i];
                break;
            }
        }
        if (!focusPtr) {
            focusPtr = &_encoder.symbolVectorRef("CONCEPT:" + focusConcept);
        }
    }

    // Superpose top-16 most salient symbolic concepts using zero-copy poolVecs
    struct ScoredAtom { size_t idx; double w; };
    std::vector<ScoredAtom> active;
    active.reserve(pool.size());
    for (size_t i = 0; i < pool.size(); ++i) {
        const auto& c = pool[i];
        if (poolVecs[i] == nullptr) continue;
        double weight = c.strength * c.confidence * (0.2 + std::max(0.0, c.sti));
        if (weight > 0.05) {
            active.push_back({i, weight});
        }
    }
    if (active.size() > 16) {
        std::partial_sort(active.begin(), active.begin() + 16, active.end(),
                          [](const ScoredAtom& a, const ScoredAtom& b) { return a.w > b.w; });
        active.resize(16);
    }

    Vec contextVec(D, 0.0);
    for (const auto& sa : active) {
        if (!focusConcept.empty() && pool[sa.idx].name == focusConcept) continue;
        const Vec& pv = *poolVecs[sa.idx];
        const double w = sa.w;
        for (size_t d = 0; d < D; ++d) contextVec[d] += w * pv[d];
    }

    if (focusConcept.empty()) {
        return normalize(contextVec);
    }

    // Scale-invariant blend: 85% explicit beat + 15% normalized ambient [world] context
    const double ctxNorm = l2Norm(contextVec);
    if (ctxNorm > 1e-9) {
        const double invCtx = 0.15 / ctxNorm;
        for (size_t d = 0; d < D; ++d) {
            scene[d] = 0.85 * (*focusPtr)[d] + invCtx * contextVec[d];
        }
        return normalize(scene);
    }
    return normalize(*focusPtr);
}

Vec NeuroSymbolicHemisphere::predictFromHistory(const Vec& actualScene) {
    if (_trajectory.empty()) return Vec(_encoder.dim(), 0.0);

    // Bit-exact incremental causal KV-cache fast path (avoids recomputing
    // LayerNorm, W_K, W_V, and FFT(V) for the previous T-1 window positions).
    _narrativeState = normalize(
        _block.forwardLastWithCache(actualScene, _kvCache, _cfg.windowSize));

    // Advance fading infinite-horizon Echo State Reservoir
    _reservoir.update(actualScene);
    Vec yEsn = _reservoir.predict();
    double esnNorm = l2Norm(yEsn);
    if (esnNorm > 1e-6) yEsn = normalize(yEsn);

    // Blend three complementary predictive pathways:
    //   1. Spectral self-attention + online AffineOp (local structural context)
    //   2. Echo State Reservoir (fading infinite-horizon temporal memory)
    //   3. Holographic 1-shot transition memory (rapid associative recall)
    Vec yAffine = _predictor.forward(_narrativeState);
    double affNorm = l2Norm(yAffine);
    if (affNorm > 1e-6) yAffine = normalize(yAffine);

    Vec yHolo = _encoder.unbind(_transitionBundle, _narrativeState);
    double holoNorm = l2Norm(yHolo);
    if (holoNorm > 1e-6) yHolo = normalize(yHolo);

    const double wEsn    = (esnNorm > 1e-6) ? std::max(0.0, std::min(0.8, _cfg.reservoirBlend)) : 0.0;
    const double wHolo   = 0.20 * (1.0 - 0.5 * wEsn);
    const double wAffine = std::max(0.15, 1.0 - wEsn - wHolo);

    Vec blended = vecAdd(vecScale(yAffine, wAffine), vecScale(yHolo, wHolo));
    if (wEsn > 0.0) blended = vecAdd(blended, vecScale(yEsn, wEsn));
    return normalize(blended);
}

void NeuroSymbolicHemisphere::adaptPredictor(const Vec& prevStoryState,
                                             const Vec& prevReservoirState,
                                             const Vec& actualScene,
                                             double effectiveLr) {
    const size_t D = _encoder.dim();
    if (prevStoryState.size() != D || actualScene.size() != D) return;
    if (l2Norm(prevStoryState) <= 1e-9 || l2Norm(actualScene) <= 1e-9) return;

    // 1. Online exact gradient descent on AffineOp predictor: min 0.5 ||(W*h + b) - y||^2
    Vec predAffine = _predictor.forward(prevStoryState);
    Vec err = vecSub(actualScene, predAffine);

    auto& W = _predictor.linear().weights();
    auto& b = _predictor.bias();
    const double decay = 0.995; // mild L2 weight regularization prevents unbounded drift

    for (size_t r = 0; r < D; ++r) {
        const size_t rowOff = r * D;
        const double er = effectiveLr * err[r];
        b[r] = b[r] * decay + 0.5 * er;
        for (size_t c = 0; c < D; ++c) {
            W[rowOff + c] = W[rowOff + c] * decay + er * prevStoryState[c];
        }
    }

    // 2. Online ridge-damped adaptation of Echo State Reservoir readout
    _reservoir.adapt(prevReservoirState, actualScene, std::min(0.85, effectiveLr * 1.4), 0.997);

    // 3. Update distributed holographic transition memory with exponential forgetting:
    //    M_trans(t) = 0.92 * M_trans(t-1) + (actualScene ⊛ prevStoryState)
    Vec transition = _encoder.bind(actualScene, prevStoryState);
    _transitionBundle = vecAdd(vecScale(_transitionBundle, 0.92), transition);
}

void NeuroSymbolicHemisphere::updateNeuromodulation(double surprise,
                                                    double contradictionTension) {
    double clampedTension = std::max(0.0, std::min(1.0, contradictionTension));
    _neuro.norepinephrine = 0.65 * _neuro.norepinephrine + 0.35 * surprise;
    _neuro.cortisol       = 0.70 * _neuro.cortisol       + 0.30 * clampedTension;
    _neuro.dopamine       = 0.75 * _neuro.dopamine       + 0.25 * (1.0 - surprise);
    double noveltyDrive   = (_lowSurpriseStreak >= 2) ? 0.90 : 0.20;
    _neuro.acetylcholine  = 0.75 * _neuro.acetylcholine  + 0.25 * noveltyDrive;

    if (_neuro.cortisol > 0.30 || clampedTension > 0.50 || surprise > 0.35 || _neuro.norepinephrine > 0.42) {
        _neuro.mode = CognitiveMode::ALARM;
    } else if (_neuro.acetylcholine > 0.52 && _lowSurpriseStreak >= 3) {
        _neuro.mode = CognitiveMode::EXPLORATION;
    } else if (_neuro.dopamine > 0.70 && surprise < 0.18) {
        _neuro.mode = CognitiveMode::CONSOLIDATION;
    } else {
        _neuro.mode = CognitiveMode::EXPLOITATION;
    }
}

void NeuroSymbolicHemisphere::injectTopDownLogos(
    const Vec& prediction,
    const std::string& focusConcept,
    double currentSurprise,
    double resonanceGain,
    const std::vector<AtomStore::ConceptSnapshot>& pool,
    const std::vector<const Vec*>& poolVecs,
    size_t& proposedOut,
    size_t& promotedOut)
{
    proposedOut = 0;
    promotedOut = 0;
    if (!_store || l2Norm(prediction) <= 1e-9) return;

    // Single-lock batched resonance modulated by cortisol-attenuated resonanceGain
    std::vector<AtomStore::ResonanceUpdate> updates;
    updates.reserve(pool.size());
    for (size_t i = 0; i < pool.size(); ++i) {
        const auto& c = pool[i];
        if (!c.handle || poolVecs[i] == nullptr) continue;
        double sim = cosineSimilarity(prediction, *poolVecs[i]);
        if (sim > _cfg.resonanceThreshold) {
            updates.push_back(AtomStore::ResonanceUpdate{
                c.handle, sim * resonanceGain, 0.1 * sim * resonanceGain
            });
        }
    }
    _store->applyResonanceBatch(updates);

    // Abductive Logos + Sliding-Window Stability Promotion:
    //   1. Propose new low-inertia HYPOTHESIS links when transition alignment >= abductionThreshold.
    //   2. Track consecutive stable corroborations; promote HYPOTHESIS -> OBSERVED (inertia=2.5)
    //      only after promotionWindow consecutive beats below promotionSurpriseCeiling.
    if (_cfg.enableAbduction && !focusConcept.empty()) {
        if (!_recentConcepts.empty() && _recentConcepts.back() != focusConcept) {
            const std::string& prevName = _recentConcepts.back();
            auto prevNode = _store->getNode(AtomType::CONCEPT, prevName);
            auto currNode = _store->getNode(AtomType::CONCEPT, focusConcept);
            if (prevNode && currNode) {
                double alignment = cosineSimilarity(_lastPrediction,
                                                    _encoder.symbolVectorRef("CONCEPT:" + focusConcept));
                if (_hasPrevPred && alignment >= _cfg.abductionThreshold) {
                    auto existing = _store->getLink(AtomType::IMPLICATION, {prevNode, currNode});
                    if (!existing) {
                        auto hyp = _store->addLink(AtomType::IMPLICATION, {prevNode, currNode});
                        _store->setDynamics(hyp,
                            TruthValue{std::min(0.95, 0.5 + 0.5 * alignment), 0.35},
                            0.5,
                            RecordKind::HYPOTHESIS);
                        _hypothesisWindow[hyp->id()] = 1;
                        ++proposedOut;
                        ++_totalHypotheses;
                    } else {
                        // Reinforce existing implication via differential truth force
                        _store->applyForce(existing, 0.2 * alignment, 0.15 * alignment);

                        // Sliding-window promotion check for HYPOTHESIS links
                        if (existing->recordKind() == RecordKind::HYPOTHESIS) {
                            if (currentSurprise <= _cfg.promotionSurpriseCeiling) {
                                size_t streak = ++_hypothesisWindow[existing->id()];
                                if (streak >= _cfg.promotionWindow) {
                                    auto curTv = existing->tv();
                                    _store->setDynamics(existing,
                                        TruthValue{std::min(0.95, std::max(0.75, curTv.strength)),
                                                   std::min(0.90, std::max(0.70, curTv.confidence + 0.3))},
                                        2.5,
                                        RecordKind::OBSERVED);
                                    _store->setTransportEnabled(existing, true);
                                    ++promotedOut;
                                    ++_totalPromotions;
                                }
                            } else {
                                _hypothesisWindow[existing->id()] = 0;
                            }
                        }
                    }
                }
            }
        }
    }
}

HemisphereStepMetrics NeuroSymbolicHemisphere::step(const std::string& focusConcept,
                                                    bool runPhysis) {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    HemisphereStepMetrics m;
    m.stepNumber = ++_stepCount;
    if (!_store) return m;

    // 0. Atomically ground focus concept (addNode + boostSTI + applyForce) and grab
    // ONE salience-capped snapshot under a single AtomStore lock acquisition, then
    // warm symbolVector cache ONCE and store zero-copy pointers (no per-concept Vec copies).
    auto pool = _store->groundAndSnapshot(focusConcept, _cfg.maxActiveConcepts, 0.85, 0.25, 0.15);
    if (!focusConcept.empty()) {
        (void)_encoder.symbolVectorRef("CONCEPT:" + focusConcept);
    }
    for (const auto& c : pool) {
        if (!isMetadataConcept(c.name)) {
            (void)_encoder.symbolVectorRef("CONCEPT:" + c.name);
        }
    }
    // Capture stable pointers AFTER all cache insertions (immune to unordered_map rehash)
    std::vector<const Vec*> poolVecs(pool.size(), nullptr);
    for (size_t i = 0; i < pool.size(); ++i) {
        if (!isMetadataConcept(pool[i].name)) {
            poolVecs[i] = &_encoder.symbolVectorRef("CONCEPT:" + pool[i].name);
        }
    }

    // 1. Ground current symbolic [world] state into holographic scene vector x(t)
    Vec actualScene = groundCurrentWorld(focusConcept, pool, poolVecs);

    // 2. Measure free-energy surprise against previous narrative prediction
    if (_hasPrevPred && l2Norm(actualScene) > 1e-9 && l2Norm(_lastPrediction) > 1e-9) {
        double cosAlign = cosineSimilarity(actualScene, _lastPrediction);
        m.surprise           = std::max(0.0, std::min(1.0, 0.5 * (1.0 - cosAlign)));
        m.narrativeCoherence = std::max(0.0, std::min(1.0, 0.5 * (1.0 + cosAlign)));

        // Neuromodulated effective learning rate: faster adaptation under surprise/arousal
        double effectiveLr = _cfg.learningRate * (0.75 + 0.85 * _neuro.norepinephrine);
        adaptPredictor(_lastStoryState, _lastResState, actualScene, effectiveLr);
    } else {
        m.surprise           = 0.5;
        m.narrativeCoherence = 0.5;
    }

    // 3. Advance sliding narrative trajectory window
    _trajectory.push_back(actualScene);
    while (_trajectory.size() > _cfg.windowSize) {
        _trajectory.pop_front();
    }

    // 4. Run spectral self-attention + Echo State Reservoir to form new (story) prediction
    Vec nextPred = predictFromHistory(actualScene);

    // 5. Feed cortisol-gated top-down resonance & sliding-window abductive logos into [world]
    double resonanceGain = std::max(0.25, 1.0 - 0.75 * _neuro.cortisol);
    injectTopDownLogos(nextPred, focusConcept, m.surprise, resonanceGain, pool, poolVecs,
                       m.hypothesesProposed, m.hypothesesPromoted);

    // 6. Advance [world] differential physis (with cortisol-boosted conflict resolution)
    if (runPhysis) {
        double physCoupling = 0.25 * (1.0 + 1.2 * _neuro.cortisol);
        auto phys = _store->stepPhysics(_cfg.physicsDt, 0.35, physCoupling);
        m.worldCoherence       = phys.coherence;
        m.contradictionTension = phys.contradictionTension;
        m.kineticEnergy        = phys.kineticEnergy;
    }

    // Record history for next beat
    _lastStoryState = _narrativeState;
    _lastResState   = _reservoir.state();
    _lastPrediction = nextPred;
    _hasPrevPred    = true;
    if (!focusConcept.empty()) {
        _recentConcepts.push_back(focusConcept);
        while (_recentConcepts.size() > _cfg.windowSize) _recentConcepts.pop_front();
    }

    // 7. Decode readable theme, top prediction, and Echo complement fibre in ONE pass over pool
    double bestThemeSim  = -2.0;
    double bestPredSim   = -2.0;
    double worstThemeSim =  2.0;
    std::string antipodeName;

    for (size_t i = 0; i < pool.size(); ++i) {
        if (poolVecs[i] == nullptr) continue;
        const auto& c = pool[i];
        const Vec& vc = *poolVecs[i];
        double ts = cosineSimilarity(_narrativeState, vc);
        if (ts > bestThemeSim) { bestThemeSim = ts; m.dominantTheme = c.name; }
        if (ts < worstThemeSim && c.name != focusConcept) {
            worstThemeSim = ts;
            antipodeName  = c.name;
        }
        double ps = cosineSimilarity(_lastPrediction, vc);
        if (ps > bestPredSim)  { bestPredSim  = ps; m.topPrediction = c.name; }
    }

    // Echo opening-divergence check: when surprise flatlines for echoTriggerStreak steps,
    // surface the antipodal/suppressed concept without overwriting [world] facts.
    if (m.surprise < _cfg.echoSurpriseFloor) {
        ++_lowSurpriseStreak;
        if (_lowSurpriseStreak >= _cfg.echoTriggerStreak && !antipodeName.empty()) {
            m.echoActivated    = true;
            m.echoCounterpoint = antipodeName;
        }
    } else {
        _lowSurpriseStreak = 0;
    }

    // Update affective neuromodulation state from live surprise & contradiction tension
    updateNeuromodulation(m.surprise, m.contradictionTension);
    m.neuromodulation = _neuro;

    _lastMetrics = m;
    return m;
}

std::vector<AnalogyMatch> NeuroSymbolicHemisphere::predictNext(size_t topK) {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    if (!_store || !_hasPrevPred || l2Norm(_lastPrediction) <= 1e-9) return {};
    std::vector<AnalogyMatch> matches;
    for (const auto& c : _store->snapshotTopConcepts(_cfg.maxActiveConcepts)) {
        if (isMetadataConcept(c.name)) continue;
        const Vec& vc = _encoder.symbolVectorRef("CONCEPT:" + c.name);
        matches.push_back(AnalogyMatch{c.name, cosineSimilarity(_lastPrediction, vc)});
    }
    std::sort(matches.begin(), matches.end(),
              [](const AnalogyMatch& a, const AnalogyMatch& b) {
                  return a.similarity > b.similarity;
              });
    if (matches.size() > topK) matches.resize(topK);
    return matches;
}

std::vector<AnalogyMatch> NeuroSymbolicHemisphere::activeThemes(size_t topK) {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    if (!_store || l2Norm(_narrativeState) <= 1e-9) return {};
    std::vector<AnalogyMatch> matches;
    for (const auto& c : _store->snapshotTopConcepts(_cfg.maxActiveConcepts)) {
        if (isMetadataConcept(c.name)) continue;
        const Vec& vc = _encoder.symbolVectorRef("CONCEPT:" + c.name);
        matches.push_back(AnalogyMatch{c.name, cosineSimilarity(_narrativeState, vc)});
    }
    std::sort(matches.begin(), matches.end(),
              [](const AnalogyMatch& a, const AnalogyMatch& b) {
                  return a.similarity > b.similarity;
              });
    if (matches.size() > topK) matches.resize(topK);
    return matches;
}

const HemisphereStepMetrics& NeuroSymbolicHemisphere::lastMetrics() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    return _lastMetrics;
}

size_t NeuroSymbolicHemisphere::totalSteps() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    return _stepCount;
}

size_t NeuroSymbolicHemisphere::totalHypotheses() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    return _totalHypotheses;
}

size_t NeuroSymbolicHemisphere::totalPromotions() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    return _totalPromotions;
}

NeuromodulationState NeuroSymbolicHemisphere::neuromodulation() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    return _neuro;
}

std::string NeuroSymbolicHemisphere::narrativeReport() {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    std::ostringstream oss;
    oss << "=== Dual-Hemisphere Neuro-Symbolic Status ===\n";
    oss << "Steps: " << _stepCount
        << " | Mode: " << cognitiveModeName(_neuro.mode)
        << " | Window: " << _trajectory.size() << "/" << _cfg.windowSize
        << " | ESN: " << _reservoir.reservoirDim() << "u"
        << " | Abduced: " << _totalHypotheses
        << " | Promoted: " << _totalPromotions
        << " | Async: " << (_asyncRunning.load() ? "ON" : "OFF") << "\n";
    oss << "[world] Physis: coherence=" << _lastMetrics.worldCoherence
        << " | contradiction_tension=" << _lastMetrics.contradictionTension
        << " | kinetic_energy=" << _lastMetrics.kineticEnergy << "\n";
    oss << "(story) Logos:  coherence=" << _lastMetrics.narrativeCoherence
        << " | surprise=" << _lastMetrics.surprise
        << " | NE=" << _neuro.norepinephrine
        << " CORT=" << _neuro.cortisol
        << " DA=" << _neuro.dopamine
        << " ACh=" << _neuro.acetylcholine << "\n";
    if (!_lastMetrics.dominantTheme.empty())
        oss << "  Dominant theme:  " << _lastMetrics.dominantTheme << "\n";
    if (!_lastMetrics.topPrediction.empty())
        oss << "  Next prediction: " << _lastMetrics.topPrediction << "\n";
    if (_lastMetrics.echoActivated && !_lastMetrics.echoCounterpoint.empty())
        oss << "  Echo counterpoint: " << _lastMetrics.echoCounterpoint << "\n";
    return oss.str();
}

// =========================================================================
// Full-State Serialization / Deserialization (Live Agent Migration)
// =========================================================================

std::string NeuroSymbolicHemisphere::serializeState() const {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    std::ostringstream oss;
    oss << std::setprecision(17);
    oss << "COG0_HEMI_V1 " << _encoder.dim() << " " << _stepCount << " "
        << _totalHypotheses << " " << _totalPromotions << " "
        << (_hasPrevPred ? 1 : 0) << " " << _lowSurpriseStreak << "\n";

    auto writeVec = [&](const char* tag, const Vec& v) {
        oss << tag << " " << v.size();
        for (double x : v) oss << " " << x;
        oss << "\n";
    };

    writeVec("W", _predictor.linear().weights());
    writeVec("B", _predictor.bias());
    writeVec("TB", _transitionBundle);
    writeVec("NS", _narrativeState);
    writeVec("LS", _lastStoryState);
    writeVec("LP", _lastPrediction);
    writeVec("RS", _reservoir.state());
    writeVec("LR", _lastResState);
    writeVec("RW", _reservoir.readoutWeights());
    writeVec("RB", _reservoir.readoutBias());
    oss << "NM " << _neuro.norepinephrine << " " << _neuro.cortisol << " "
        << _neuro.dopamine << " " << _neuro.acetylcholine << " "
        << static_cast<int>(_neuro.mode) << "\n";

    oss << "TRAJ " << _trajectory.size() << "\n";
    for (const auto& t : _trajectory) writeVec("TV", t);

    oss << "RECENT " << _recentConcepts.size() << "\n";
    for (const auto& c : _recentConcepts) oss << c << "\n";

    return oss.str();
}

bool NeuroSymbolicHemisphere::deserializeState(const std::string& data) {
    std::lock_guard<std::mutex> lk(_hemiMutex);
    std::istringstream iss(data);
    std::string header;
    size_t dim = 0, steps = 0, hyps = 0, proms = 0, lowStreak = 0;
    int hasPrev = 0;
    if (!(iss >> header >> dim >> steps >> hyps >> proms >> hasPrev >> lowStreak))
        return false;
    if (header != "COG0_HEMI_V1" || dim != _encoder.dim())
        return false;

    auto readVec = [&](const char* expectedTag, Vec& out) -> bool {
        std::string tag;
        size_t n = 0;
        if (!(iss >> tag >> n) || tag != expectedTag) return false;
        out.resize(n);
        for (size_t i = 0; i < n; ++i) {
            if (!(iss >> out[i])) return false;
        }
        return true;
    };

    Vec W, B, TB, NS, LS, LP;
    if (!readVec("W", W) || W.size() != _predictor.linear().weights().size()) return false;
    if (!readVec("B", B) || B.size() != _predictor.bias().size()) return false;
    if (!readVec("TB", TB) || TB.size() != dim) return false;
    if (!readVec("NS", NS) || NS.size() != dim) return false;
    if (!readVec("LS", LS) || LS.size() != dim) return false;
    if (!readVec("LP", LP) || LP.size() != dim) return false;

    Vec RS, LR, RW, RB;
    NeuromodulationState nm = _neuro;
    // Backward-compatible optional ESN + Neuromodulation fields
    if (readVec("RS", RS) && RS.size() == _reservoir.reservoirDim() &&
        readVec("LR", LR) && LR.size() == _reservoir.reservoirDim() &&
        readVec("RW", RW) && RW.size() == _reservoir.readoutWeights().size() &&
        readVec("RB", RB) && RB.size() == _reservoir.readoutBias().size()) {
        std::string nmTag;
        int modeInt = 1;
        if (iss >> nmTag >> nm.norepinephrine >> nm.cortisol >> nm.dopamine >> nm.acetylcholine >> modeInt
            && nmTag == "NM") {
            nm.mode = static_cast<CognitiveMode>(modeInt);
        }
    } else {
        return false;
    }

    std::string trajTag;
    size_t trajCount = 0;
    if (!(iss >> trajTag >> trajCount) || trajTag != "TRAJ") return false;
    std::deque<Vec> traj;
    for (size_t i = 0; i < trajCount; ++i) {
        Vec tv;
        if (!readVec("TV", tv) || tv.size() != dim) return false;
        traj.push_back(std::move(tv));
    }

    std::string recTag;
    size_t recCount = 0;
    if (!(iss >> recTag >> recCount) || recTag != "RECENT") return false;
    std::string dummy;
    std::getline(iss, dummy); // consume trailing newline
    std::deque<std::string> recents;
    for (size_t i = 0; i < recCount; ++i) {
        std::string line;
        if (!std::getline(iss, line)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        recents.push_back(std::move(line));
    }

    _predictor.linear().weights() = std::move(W);
    _predictor.bias()             = std::move(B);
    _transitionBundle             = std::move(TB);
    _narrativeState               = std::move(NS);
    _lastStoryState               = std::move(LS);
    _lastPrediction               = std::move(LP);
    _reservoir.setState(std::move(RS));
    _lastResState                 = std::move(LR);
    _reservoir.readoutWeights()   = std::move(RW);
    _reservoir.readoutBias()      = std::move(RB);
    _neuro                        = nm;
    _trajectory                   = std::move(traj);
    _kvCache.clear();
    for (const auto& sceneVec : _trajectory) {
        _block.pushKvCache(sceneVec, _kvCache, _cfg.windowSize);
    }
    _recentConcepts               = std::move(recents);
    _stepCount                    = steps;
    _totalHypotheses              = hyps;
    _totalPromotions              = proms;
    _hasPrevPred                  = (hasPrev != 0);
    _lowSurpriseStreak            = lowStreak;
    return true;
}

} // namespace cog0
