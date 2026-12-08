/*
 * include/TinyCortexNN.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++17 (C++11-clean) zero-dependency in-process Tiny-NN Transformer Cortex:
 *   - Fresh UTF-8 byte + scoped-role control tokenizer (zero external vocab files)
 *   - Pre-RMSNorm + cached RoPE + multi-head causal attention + fused SwiGLU FFN
 *   - Incremental causal KV-cache for fast autoregressive decoding (1,500-6,000+ tok/s CPU)
 *   - Exact full-network reverse-mode backpropagation + AdamW online training
 *   - Flat binary checkpoint persistence ("COG0TNN1", <1 ms load)
 *   - Direct zero-IPC coupling to cog0 [world] AtomStore + NeuroSymbolicHemisphere
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cog0 {

// =========================================================================
// 1. Fresh Byte + Scoped-Role Control Tokenizer (Zero External Vocab Files)
// =========================================================================

struct ScopedTokenIds {
    static constexpr uint32_t kBos        = 256u;
    static constexpr uint32_t kEos        = 257u;
    static constexpr uint32_t kPad        = 258u;
    static constexpr uint32_t kSys        = 259u;
    static constexpr uint32_t kUsr        = 260u;
    static constexpr uint32_t kAst        = 261u;
    static constexpr uint32_t kScopeOpen  = 262u;
    static constexpr uint32_t kScopeClose = 263u;
    static constexpr uint32_t kWorld      = 264u;
    static constexpr uint32_t kEndTurn    = 265u;
    static constexpr uint32_t kFact       = 266u;
    static constexpr uint32_t kInherits   = 267u;
    static constexpr uint32_t kContradict = 268u;
    static constexpr uint32_t kBeat       = 269u;
    static constexpr uint32_t kProve      = 270u;
    static constexpr uint32_t kMode       = 271u;
    static constexpr uint32_t kVocabSize  = 272u;
};

class ScopedTokenizer {
public:
    static std::vector<uint32_t> encodeBytes(const std::string& text);
    static std::string decodeTokens(const std::vector<uint32_t>& ids);

    /// Encode a grounded scoped turn prompt ending with `<ast>[scope]` ready for generation.
    static std::vector<uint32_t> encodeScopedPrompt(
        const std::string& worldSummary,
        const std::vector<std::string>& scope,
        const std::string& userText);

    /// Encode a complete supervised training pair (prompt + target reply + <end_turn><eos>).
    static std::vector<uint32_t> encodeTrainingPair(
        const std::string& worldSummary,
        const std::vector<std::string>& scope,
        const std::string& userText,
        const std::string& targetReply);
};

// =========================================================================
// 2. TinyCortexNN — Compact KV-Cached RMSNorm + RoPE + SwiGLU Transformer
// =========================================================================

struct TinyCortexConfig {
    uint32_t vocabSize = ScopedTokenIds::kVocabSize;
    uint32_t dim       = 64u;
    uint32_t numLayers = 2u;
    uint32_t numHeads  = 4u;
    uint32_t ffnDim    = 128u;
    uint32_t maxSeqLen = 256u;
    uint64_t seed      = 1337ULL;
};

struct TinyKvCache {
    size_t seqLen = 0u;
    // Per layer: contiguous [pos * dim] post-RoPE keys and values
    std::vector<std::vector<float>> keys;
    std::vector<std::vector<float>> vals;

    void reset(uint32_t numLayers, uint32_t dim, uint32_t maxSeqLen);
};

struct TinyGenerateConfig {
    size_t   maxNewTokens = 64u;
    float    temperature  = 0.0f; // <= 0 => deterministic greedy argmax
    size_t   topK         = 16u;
    uint64_t seed         = 42ULL;
};

struct TinyGenerateResult {
    std::string           text;
    std::vector<uint32_t> generatedTokens;
    double                elapsedMs    = 0.0;
    double                tokensPerSec = 0.0;
};

class TinyCortexNN {
public:
    explicit TinyCortexNN(TinyCortexConfig cfg = {});

    const TinyCortexConfig& config() const { return _cfg; }
    size_t paramCount() const { return _params.size(); }
    uint64_t trainSteps() const { return _adamStep; }

    /// Incremental single-token forward pass using causal KV-cache (pos = cache.seqLen).
    /// Returns logits [vocabSize] for predicting token at pos + 1.
    std::vector<float> forwardToken(uint32_t tokenId, TinyKvCache& cache) const;

    /// Full sequence forward pass returning logits [T][vocabSize] (no external cache needed).
    std::vector<std::vector<float>> forwardSequence(const std::vector<uint32_t>& tokens) const;

    /// Autoregressive generation starting from promptTokens (prefills KV-cache once, then decodes).
    TinyGenerateResult generate(const std::vector<uint32_t>& promptTokens,
                                TinyGenerateConfig genCfg = {}) const;

    /// Convenience grounded text chat helper.
    TinyGenerateResult reply(const std::string& worldSummary,
                             const std::vector<std::string>& scope,
                             const std::string& userText,
                             TinyGenerateConfig genCfg = {}) const;

    /// Exact full-network reverse-mode backpropagation + AdamW update on a token sequence
    /// (next-token cross-entropy loss over positions [lossStart .. T-2]).
    /// Returns mean cross-entropy loss before the parameter update.
    double trainStep(const std::vector<uint32_t>& tokens,
                     size_t lossStart = 0u,
                     float  lr = 3e-3f,
                     float  weightDecay = 1e-4f);

    /// Convenience supervised training on a grounded (prompt -> targetReply) pair.
    /// Trains strictly on the assistant reply tokens (masked prompt loss, like prepare.py!).
    double trainPair(const std::string& worldSummary,
                     const std::vector<std::string>& scope,
                     const std::string& userText,
                     const std::string& targetReply,
                     size_t epochs = 1u,
                     float  lr = 5e-3f);

    /// Add (prompt -> targetReply) to an internal episodic replay buffer and interleave-train
    /// across all remembered pairs to prevent catastrophic forgetting during live REPL sessions.
    double trainPairWithReplay(const std::string& worldSummary,
                               const std::vector<std::string>& scope,
                               const std::string& userText,
                               const std::string& targetReply,
                               size_t epochs = 40u,
                               float  lr = 8e-3f);

    /// Save / load flat binary checkpoint ("COG0TNN1", < 1 ms load).
    bool saveCheckpoint(const std::string& path) const;
    bool loadCheckpoint(const std::string& path);

private:
    struct LayerOffsets {
        size_t norm1 = 0u;
        size_t wq    = 0u;
        size_t wk    = 0u;
        size_t wv    = 0u;
        size_t wo    = 0u;
        size_t norm2 = 0u;
        size_t wGate = 0u;
        size_t wVal  = 0u;
        size_t wOut  = 0u;
    };

    TinyCortexConfig          _cfg;
    size_t                    _headDim   = 0u;
    size_t                    _tokEmbOff = 0u;
    size_t                    _finalNormOff = 0u;
    size_t                    _lmHeadOff = 0u;
    size_t                    _lmBiasOff = 0u;
    std::vector<LayerOffsets> _layers;

    // Flat contiguous parameter storage + AdamW moments
    std::vector<float>        _params;
    std::vector<float>        _adamM;
    std::vector<float>        _adamV;
    uint64_t                  _adamStep = 0ULL;

    // Precomputed RoPE cos/sin table [maxSeqLen * (headDim/2)]
    std::vector<float>        _ropeCos;
    std::vector<float>        _ropeSin;

    struct ReplaySample {
        std::vector<uint32_t> tokens;
        size_t                lossStart = 0u;
    };
    std::vector<ReplaySample> _replay;

    void buildLayoutAndInit();
    void initRopeTables();
    void applyRope(float* vec, size_t pos) const;
    void applyRopeTranspose(float* grad, size_t pos) const;
};

} // namespace cog0
