/*
 * include/NeuroSymbolicHemisphere.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Dual-hemisphere neuro-symbolic complementarity engine for cog0:
 *   - [world] (Symbolic Hemisphere): AtomStore differential physis (consistent
 *     belief propagation, inertia, guarded transport, contradiction repulsion).
 *   - (story) (Subsymbolic Hemisphere): Holographic spectral narrative field
 *     with CognitiveTransformBlock (HOLOGRAPHIC_SPECTRAL), online predictive
 *     adaptation, free-energy surprise detection, batched top-down resonance,
 *     sliding-window abductive hypothesis promotion, Echo complement probing,
 *     full-state serialization, and optional dedicated async worker thread.
 */

#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AtomStore.h"
#include "CognitiveOperators.h"

namespace cog0 {

// -----------------------------------------------------------------------
// NeuromodulationBus — dynamic affective self-regulation across hemispheres
// Modulates learning rate, resonance gain, physis coupling, and Echo probing
// from live surprise, contradiction tension, and low-surprise streaks.

enum class CognitiveMode : uint8_t {
    EXPLORATION   = 0, // high novelty drive / Echo probing
    EXPLOITATION  = 1, // steady predictive tracking
    CONSOLIDATION = 2, // low surprise + high coherence -> hypothesis promotion
    ALARM         = 3  // high surprise or contradiction stress -> rapid adaptation + defensive physis
};

std::string cognitiveModeName(CognitiveMode m);

struct NeuromodulationState {
    double        norepinephrine = 0.25; ///< Arousal / surprise gain [0, 1]
    double        cortisol       = 0.05; ///< Contradiction / conflict stress [0, 1]
    double        dopamine       = 0.50; ///< Prediction coherence / reward [0, 1]
    double        acetylcholine  = 0.25; ///< Novelty / exploration drive [0, 1]
    CognitiveMode mode           = CognitiveMode::EXPLOITATION;
};

struct HemisphereConfig {
    size_t   dim                      = 64;     ///< Holographic spectral dimension (power of 2)
    size_t   numHeads                 = 4;      ///< Attention heads in CognitiveTransformBlock
    size_t   windowSize               = 8;      ///< Narrative trajectory sliding window length
    size_t   reservoirDim             = 128;    ///< Echo State Reservoir units (fading infinite memory)
    double   reservoirSpectralRadius  = 0.88;   ///< Spectral radius < 1 (Echo State Property)
    double   reservoirLeakRate        = 0.45;   ///< Leaky integrator rate alpha in (0, 1]
    double   reservoirBlend           = 0.35;   ///< Blend weight for ESN long-horizon readout
    size_t   maxActiveConcepts        = 64;     ///< Salience-capped concept pool for O(1) scaling
    double   learningRate             = 0.25;   ///< Base online predictor adaptation rate
    double   physicsDt                = 0.15;   ///< Differential physis integration timestep
    double   resonanceThreshold       = 0.20;   ///< Min similarity to inject top-down resonance
    double   abductionThreshold       = 0.45;   ///< Min resonance for proposing abductive links
    size_t   promotionWindow          = 3;      ///< Consecutive stable beats to promote HYPOTHESIS -> OBSERVED
    double   promotionSurpriseCeiling = 0.25;   ///< Max surprise allowed during promotion window
    size_t   echoTriggerStreak        = 4;      ///< Consecutive low-surprise steps to activate Echo probe
    double   echoSurpriseFloor        = 0.12;   ///< Surprise threshold below which Echo monitors for closure
    bool     enableAbduction          = true;   ///< Allow (story) to propose symbolic hypotheses
    uint64_t seed                     = 2026;
};

struct HemisphereStepMetrics {
    size_t               stepNumber           = 0;
    double               surprise             = 0.0; ///< Prediction error in [0, 1]
    double               narrativeCoherence   = 1.0; ///< Alignment between (story) and [world]
    double               worldCoherence       = 1.0; ///< Symbolic physis link coherence
    double               contradictionTension = 0.0; ///< Unresolved symbolic contradiction energy
    double               kineticEnergy        = 0.0; ///< Belief-field differential kinetic energy
    size_t               hypothesesProposed   = 0;   ///< New abductive links proposed this step
    size_t               hypothesesPromoted   = 0;   ///< Hypotheses promoted to OBSERVED via stability window
    bool                 echoActivated        = false;///< True when Echo probed an antipodal counterpoint
    std::string          echoCounterpoint;           ///< Suppressed-fibre concept surfaced by Echo
    std::string          dominantTheme;              ///< Top concept resonating with current story
    std::string          topPrediction;              ///< Top concept predicted next by generative logos
    NeuromodulationState neuromodulation;            ///< Live affective/mode state
};

/// Integrated dual-hemisphere engine coupling the subsymbolic (story) field
/// with the symbolic [world] differential physis engine.
class NeuroSymbolicHemisphere {
public:
    explicit NeuroSymbolicHemisphere(std::shared_ptr<AtomStore> store,
                                     HemisphereConfig cfg = {});
    ~NeuroSymbolicHemisphere();

    /// Ground an explicit narrative beat (concept or event) and execute one full
    /// complementary cycle:
    ///   [world] -> (story) spectral transform & surprise -> online adaptation
    ///   -> (story) -> [world] batched top-down resonance + sliding-window abduction
    ///   -> Echo check -> optional stepPhysics(dt).
    /// Set runPhysis=false when a dedicated concurrent [world] thread advances physis.
    HemisphereStepMetrics step(const std::string& focusConcept = "", bool runPhysis = true);

    /// Parallel background worker lifecycle: processes enqueued narrative beats on a
    /// dedicated OS thread with runPhysis=false so [world] keeps full symbolic speed.
    void startAsync();
    void stopAsync();
    void enqueueBeat(const std::string& focusConcept);
    void flushAsync();
    [[nodiscard]] bool   isAsyncRunning() const { return _asyncRunning.load(); }
    [[nodiscard]] size_t pendingBeats() const;

    /// Generative logos readout: top-K concepts predicted next by the unfolding story.
    [[nodiscard]] std::vector<AnalogyMatch> predictNext(size_t topK = 5);

    /// Read out top-K concepts currently most resonant with the active narrative field.
    [[nodiscard]] std::vector<AnalogyMatch> activeThemes(size_t topK = 5);

    /// Human-readable narrative + physis status report.
    [[nodiscard]] std::string narrativeReport();

    /// Full-state serialization for live agent migration (weights, transition bundle,
    /// sliding trajectory, recent concepts, and hypothesis window state).
    [[nodiscard]] std::string serializeState() const;
    bool deserializeState(const std::string& data);

    [[nodiscard]] const HemisphereStepMetrics& lastMetrics() const;
    [[nodiscard]] size_t totalSteps() const;
    [[nodiscard]] size_t totalHypotheses() const;
    [[nodiscard]] size_t totalPromotions() const;
    [[nodiscard]] NeuromodulationState neuromodulation() const;
    [[nodiscard]] const Vec& narrativeState() const { return _narrativeState; }

    HolographicEncoder&       encoder()       { return _encoder; }
    CognitiveTransformBlock&  transformer()   { return _block; }
    EchoStateReservoir&       reservoir()     { return _reservoir; }

private:
    Vec groundCurrentWorld(const std::string& focusConcept,
                           const std::vector<AtomStore::ConceptSnapshot>& pool,
                           const std::vector<const Vec*>& poolVecs);
    Vec predictFromHistory(const Vec& actualScene);
    void adaptPredictor(const Vec& prevStoryState,
                        const Vec& prevReservoirState,
                        const Vec& actualScene,
                        double effectiveLr);
    void updateNeuromodulation(double surprise, double contradictionTension);
    void injectTopDownLogos(const Vec& prediction,
                            const std::string& focusConcept,
                            double currentSurprise,
                            double resonanceGain,
                            const std::vector<AtomStore::ConceptSnapshot>& pool,
                            const std::vector<const Vec*>& poolVecs,
                            size_t& proposedOut,
                            size_t& promotedOut);
    void asyncWorkerLoop();

    std::shared_ptr<AtomStore> _store;
    HemisphereConfig           _cfg;
    HolographicEncoder         _encoder;
    CognitiveTransformBlock    _block;
    AffineOp                   _predictor;       ///< Online-adapted generative logos head
    EchoStateReservoir         _reservoir;       ///< Fading infinite-horizon ESN memory
    Vec                        _transitionBundle;///< Holographic 1-shot transition memory
    std::deque<Vec>            _trajectory;      ///< Recent grounded scene vectors
    std::deque<SpectralKvEntry> _kvCache;        ///< Sliding KV cache aligned with _trajectory
    std::deque<std::string>    _recentConcepts;  ///< Recent focus concepts for abduction
    Vec                        _narrativeState;  ///< Current contextual (story) vector
    Vec                        _lastStoryState;  ///< Previous contextual (story) vector
    Vec                        _lastResState;    ///< Previous ESN reservoir state
    Vec                        _lastPrediction;  ///< Predicted vector for current step
    bool                       _hasPrevPred = false;

    // Sliding-window stability counters per abduced link id
    std::unordered_map<size_t, size_t> _hypothesisWindow;
    size_t                     _lowSurpriseStreak = 0;
    NeuromodulationState       _neuro;

    size_t                     _stepCount       = 0;
    size_t                     _totalHypotheses = 0;
    size_t                     _totalPromotions = 0;
    HemisphereStepMetrics      _lastMetrics;
    mutable std::mutex         _hemiMutex;

    // Dedicated async parallel worker state
    std::atomic<bool>          _asyncRunning{false};
    std::mutex                 _queueMutex;
    std::condition_variable    _queueCv;
    std::condition_variable    _doneCv;
    std::deque<std::string>    _beatQueue;
    bool                       _processingBeat = false;
    std::thread                _asyncThread;
};

} // namespace cog0
