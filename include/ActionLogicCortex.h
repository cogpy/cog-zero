/*
 * include/ActionLogicCortex.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 20 (Stage 1): Action-Logic ISA + per-subsystem n-m-...-n symmetric
 * bottleneck neural cortexes (BottleneckNet / SubsystemCortexBank) +
 * AtomSpace trace harvester & pretrainer ("Cognitive Cartridges").
 *
 * Zero external dependencies — pure C++17.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "AtomStore.h"
#include "ReasoningEngine.h"

namespace cog0 {

// -----------------------------------------------------------------------
// OpenCog subsystem identifiers

enum class SubsystemId : uint8_t {
    ATOMSPACE = 0,
    PLN       = 1,
    ECAN      = 2,
    MOSES     = 3,
    MEMORY    = 4,
    OPENPSI   = 5,
    GHOST     = 6,
    EVA       = 7,
    COUNT     = 8
};

const char* subsystemName(SubsystemId id);
bool parseSubsystemId(const std::string& name, SubsystemId& out);

// -----------------------------------------------------------------------
// Action-Logic Instruction Set Architecture (ISA) opcodes

enum class ActionOpcode : uint16_t {
    // Universal / Control (0..3)
    NOP                 = 0,
    YIELD               = 1,
    HALT                = 2,
    ROUTE_LATENT        = 3,

    // AtomSpace / Pattern Matcher (4..9)
    AS_QUERY            = 4,
    AS_BIND             = 5,
    AS_INHERIT          = 6,
    AS_EVAL             = 7,
    AS_SIMILARITY       = 8,
    AS_FORGET           = 9,

    // PLN Reasoning (10..14)
    PLN_DEDUCE          = 10,
    PLN_ABDUCE          = 11,
    PLN_INDUCE          = 12,
    PLN_PROVE           = 13,
    PLN_REVISE          = 14,

    // ECAN Attention (15..18)
    ECAN_STIMULATE      = 15,
    ECAN_SPREAD         = 16,
    ECAN_FOCUS          = 17,
    ECAN_DECAY          = 18,

    // MOSES Program Evolution (19..22)
    MOSES_MUTATE        = 19,
    MOSES_CROSSOVER     = 20,
    MOSES_SCORE         = 21,
    MOSES_PROMOTE       = 22,

    // Memory Systems (23..25)
    MEM_RECALL          = 23,
    MEM_CONSOLIDATE     = 24,
    MEM_COMPRESS        = 25,

    // OpenPsi Motivational & Modulator Engine (26..29)
    PSI_MODULATE_AROUSAL = 26,
    PSI_SET_RESOLUTION   = 27,
    PSI_SELECT_DEMAND    = 28,
    PSI_COMMIT_GOAL      = 29,

    // GHOST Conversational Dialogue Engine (30..33)
    GHOST_MATCH_RULE    = 30,
    GHOST_REJOINDER     = 31,
    GHOST_QUERY_KB      = 32,
    GHOST_UTTER         = 33,

    // Eva Embodied Affective Behavior Engine (34..37)
    EVA_GAZE_AT         = 34,
    EVA_EXPRESS         = 35,
    EVA_GESTURE         = 36,
    EVA_SPEAK_SYNC      = 37,

    OPCODE_COUNT        = 38
};

struct ActionInstruction {
    ActionOpcode             op = ActionOpcode::NOP;
    std::vector<std::string> args;
    float                    confidence = 1.0f;
};

// -----------------------------------------------------------------------
// ActionLogicISA — grammar masks, opcode codec, and S-expression tokenizer

class ActionLogicISA {
public:
    static constexpr uint16_t TOK_BOS         = 256;
    static constexpr uint16_t TOK_EOS         = 257;
    static constexpr uint16_t TOK_LPAREN      = 258;
    static constexpr uint16_t TOK_RPAREN      = 259;
    static constexpr uint16_t TOK_ARG_SEP     = 260;
    static constexpr uint16_t TOK_OPCODE_BASE = 264;
    static constexpr uint16_t VOCAB_SIZE =
        TOK_OPCODE_BASE + static_cast<uint16_t>(ActionOpcode::OPCODE_COUNT);

    static const char* opcodeName(ActionOpcode op);
    static bool parseOpcode(const std::string& name, ActionOpcode& out);

    /// Bitmask of legal opcodes for a given subsystem (guarantees zero illegal ops).
    static uint64_t legalMask(SubsystemId sub);
    static bool isLegal(SubsystemId sub, ActionOpcode op);
    static std::vector<ActionOpcode> legalOpcodes(SubsystemId sub);

    /// Lossless token codec: ActionInstruction <-> uint16_t token stream.
    static std::vector<uint16_t> encodeInstruction(const ActionInstruction& inst);
    static bool decodeInstruction(const std::vector<uint16_t>& tokens, ActionInstruction& out);

    /// Human-readable S-expression codec: e.g. "(PLN_PROVE Socrates Mortal)".
    static std::string formatSExpr(const ActionInstruction& inst);
    static bool parseSExpr(const std::string& expr, ActionInstruction& out);
};

// -----------------------------------------------------------------------
// BottleneckNet — configurable symmetric n-m-...-n hourglass neural net
//
// Topology: layerDims = {n, m1, ..., m_bot, ..., m1, n}
//   - Encoder maps state x in R^n -> bottleneck latent z in R^{m_bot}
//   - Decoder maps z -> hidden h_last -> residual next-state x_hat = x + W_out h_last + b_out
//   - Grammar-masked policy head maps h_last -> logits over ActionOpcode
//     (illegal opcodes for `subsystem` are masked to -1e9 at inference & training)
//   - Joint loss: masked cross-entropy + reconWeight * MSE(x_hat, x_next)
//   - Exact analytic reverse-mode backprop + AdamW + episodic replay buffer

struct BottleneckConfig {
    SubsystemId         subsystem   = SubsystemId::ATOMSPACE;
    std::vector<size_t> layerDims   = {32, 24, 12, 24, 32};
    size_t              numOpcodes  = static_cast<size_t>(ActionOpcode::OPCODE_COUNT);
    float               reconWeight = 0.35f;
    float               weightDecay = 1e-4f;
    float               gradClip    = 2.0f;
    uint32_t            seed        = 1337u;
};

struct ActionDecision {
    SubsystemId        subsystem  = SubsystemId::ATOMSPACE;
    ActionOpcode       op         = ActionOpcode::NOP;
    float              confidence = 0.0f;
    float              novelty    = 0.0f; // MSE(x_hat, x_in)
    std::vector<float> latent;            // Bottleneck vector z in R^m
    std::vector<float> predictedNext;     // Reconstructed/predicted state in R^n
    std::vector<float> probs;             // Legal masked probability distribution
};

struct BottleneckStepMetrics {
    float totalLoss  = 0.0f;
    float policyLoss = 0.0f;
    float reconLoss  = 0.0f;
    bool  correct    = false;
};

struct ActionTrace {
    std::vector<float> stateBefore;
    ActionOpcode       op = ActionOpcode::NOP;
    std::vector<float> stateAfter;
    float              reward = 1.0f;
};

class BottleneckNet {
public:
    explicit BottleneckNet(BottleneckConfig cfg = {});

    [[nodiscard]] const BottleneckConfig& config() const { return _cfg; }
    [[nodiscard]] size_t inputDim() const { return _cfg.layerDims.front(); }
    [[nodiscard]] size_t bottleneckDim() const { return _cfg.layerDims[_bottleneckIdx]; }
    [[nodiscard]] size_t bottleneckLayerIndex() const { return _bottleneckIdx; }
    [[nodiscard]] size_t paramCount() const;
    [[nodiscard]] uint64_t trainSteps() const { return _adamStep; }
    [[nodiscard]] float lastAccuracy() const { return _lastAccuracy; }
    [[nodiscard]] float lastReconMse() const { return _lastReconMse; }
    [[nodiscard]] std::string architectureString() const;

    /// Encode input state x in R^n into bottleneck latent z in R^m.
    [[nodiscard]] std::vector<float> encode(const std::vector<float>& x) const;

    /// Full forward pass returning grammar-masked ActionOpcode, confidence, novelty, latent, & next-state.
    [[nodiscard]] ActionDecision decide(const std::vector<float>& x) const;

    /// Compute exact loss without modifying weights (useful for eval & numerical gradient checks).
    [[nodiscard]] BottleneckStepMetrics evaluate(const std::vector<float>& xIn,
                                                 ActionOpcode targetOp,
                                                 const std::vector<float>& xNext) const;

    /// Single exact reverse-mode backprop + AdamW update step.
    BottleneckStepMetrics trainStep(const std::vector<float>& xIn,
                                    ActionOpcode targetOp,
                                    const std::vector<float>& xNext,
                                    float lr = 5e-3f);

    /// Add trace to episodic replay buffer and train over replay mix.
    BottleneckStepMetrics trainWithReplay(const ActionTrace& trace,
                                          size_t replaySamples = 4,
                                          float lr = 5e-3f);

    /// Train for `epochs` passes over a dataset of traces.
    struct BatchStats {
        float initialLoss = 0.0f;
        float finalLoss   = 0.0f;
        float initialAcc  = 0.0f;
        float finalAcc    = 0.0f;
        float finalReconMse = 0.0f;
    };
    BatchStats trainDataset(const std::vector<ActionTrace>& traces,
                            size_t epochs = 30,
                            float lr = 6e-3f);

    /// Raw weight access for numerical gradient verification in unit tests.
    [[nodiscard]] size_t layerCount() const { return _W.size(); }
    std::vector<float>& layerWeights(size_t l) { return _W[l]; }
    std::vector<float>& layerBias(size_t l) { return _b[l]; }
    std::vector<float>& policyWeights() { return _Wpol; }
    std::vector<float>& policyBias() { return _bpol; }

    /// Compute exact gradients into out buffers without stepping Adam (for grad-check tests).
    BottleneckStepMetrics computeGradients(const std::vector<float>& xIn,
                                           ActionOpcode targetOp,
                                           const std::vector<float>& xNext,
                                           std::vector<std::vector<float>>& dW,
                                           std::vector<std::vector<float>>& db,
                                           std::vector<float>& dWpol,
                                           std::vector<float>& dbpol) const;

    /// Portable binary cartridge persistence ("COG0ALC1").
    bool saveCartridge(const std::string& path) const;
    bool loadCartridge(const std::string& path);

private:
    BottleneckConfig _cfg;
    size_t           _bottleneckIdx = 1;
    uint64_t         _adamStep      = 0;
    float            _lastAccuracy  = 0.0f;
    float            _lastReconMse  = 0.0f;

    // Layer weights W[l]: (outDim x inDim), b[l]: (outDim)
    std::vector<std::vector<float>> _W;
    std::vector<std::vector<float>> _b;
    // Policy head from final hidden layer h[L-1] (post-bottleneck) -> numOpcodes
    std::vector<float>              _Wpol;
    std::vector<float>              _bpol;

    // AdamW first & second moments
    std::vector<std::vector<float>> _mW, _vW, _mb, _vb;
    std::vector<float>              _mWpol, _vWpol, _mbpol, _vbpol;

    // Episodic replay ring buffer
    static constexpr size_t         kMaxReplay = 512;
    std::vector<ActionTrace>        _replay;
    size_t                          _replayCursor = 0;

    void initWeights();
    void forwardInternal(const std::vector<float>& x,
                         std::vector<std::vector<float>>& preAct,
                         std::vector<std::vector<float>>& acts,
                         std::vector<float>& xHat,
                         std::vector<float>& maskedLogits,
                         std::vector<float>& probs) const;
    void applyAdamW(std::vector<float>& param,
                    std::vector<float>& m,
                    std::vector<float>& v,
                    const std::vector<float>& grad,
                    float lr, float bc1, float bc2, float clipScale);
};

// -----------------------------------------------------------------------
// SubsystemCortexBank — registry of per-subsystem n-m-...-n specialists

class SubsystemCortexBank {
public:
    explicit SubsystemCortexBank(size_t stateDim = 32);

    [[nodiscard]] size_t stateDim() const { return _stateDim; }

    BottleneckNet&       net(SubsystemId sub);
    const BottleneckNet& net(SubsystemId sub) const;

    /// Reconfigure a subsystem with a custom n-m-...-n topology.
    void configureSubsystem(SubsystemId sub, const std::vector<size_t>& layerDims, uint32_t seed = 0);

    /// Run a subsystem specialist on `stateVec`.
    [[nodiscard]] ActionDecision decide(SubsystemId sub, const std::vector<float>& stateVec) const;

    /// Cross-subsystem bottleneck handoff: encodes `srcState` through `fromSub`'s
    /// bottleneck z and folds it smoothly into `dstState` for `toSub`.
    [[nodiscard]] std::vector<float> routeLatent(SubsystemId fromSub,
                                                 const std::vector<float>& srcState,
                                                 SubsystemId toSub,
                                                 const std::vector<float>& dstState,
                                                 float blend = 0.35f) const;

    bool saveCartridge(SubsystemId sub, const std::string& path) const;
    bool loadCartridge(SubsystemId sub, const std::string& path);

    [[nodiscard]] std::string summaryReport() const;

private:
    size_t                     _stateDim;
    std::vector<BottleneckNet> _nets;
};

// -----------------------------------------------------------------------
// AtomSpaceFeatureEncoder & AtomSpaceTraceHarvester (Cartridge Pretraining)

struct PretrainReport {
    SubsystemId subsystem       = SubsystemId::ATOMSPACE;
    size_t      tracesHarvested = 0;
    size_t      epochs          = 0;
    float       initialLoss     = 0.0f;
    float       finalLoss       = 0.0f;
    float       initialAcc      = 0.0f;
    float       finalAcc        = 0.0f;
    float       finalReconMse   = 0.0f;
    double      elapsedMs       = 0.0;
};

class AtomSpaceTraceHarvester {
public:
    /// Encode live AtomStore + optional focus concept/utterance into fixed-width R^dim vector.
    static std::vector<float> encodeAtomSpace(const AtomStore& store,
                                              const std::string& focusHint = "",
                                              size_t dim = 32);

    /// Fold an arbitrary text cue (utterance, goal, rule name) into an existing state vector.
    static void injectTextSignal(std::vector<float>& state,
                                 const std::string& text,
                                 float weight = 0.45f);

    /// Harvest synthetic, domain-grounded verified traces from a live AtomStore without mutating it.
    static std::vector<ActionTrace> harvestTraces(const AtomStore& store,
                                                  const ReasoningEngine& reasoning,
                                                  SubsystemId sub,
                                                  size_t stateDim = 32,
                                                  size_t tracesPerOpcode = 8);

    /// Harvest + pretrain a single subsystem cartridge on the live AtomSpace.
    static PretrainReport pretrainSubsystem(const AtomStore& store,
                                            const ReasoningEngine& reasoning,
                                            SubsystemCortexBank& bank,
                                            SubsystemId sub,
                                            size_t epochs = 40,
                                            float lr = 6e-3f);

    /// Pretrain all 8 subsystem cartridges from the live AtomSpace.
    static std::vector<PretrainReport> pretrainAll(const AtomStore& store,
                                                   const ReasoningEngine& reasoning,
                                                   SubsystemCortexBank& bank,
                                                   size_t epochs = 40,
                                                   float lr = 6e-3f);
};

} // namespace cog0
