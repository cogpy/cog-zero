/*
 * include/CognitiveOperators.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Composable mathematical cognitive operators for cog0 (pure C++17, zero deps):
 *   1. LinearOp (y = Wx) vs AffineOp (y = Wx + b) & LayerNormOp
 *   2. ActivationOperad (element-wise non-linearities & SwiGLU gated operad)
 *   3. SpectralFFT & HolographicEncoder (HRR circular convolution binding,
 *      correlation unbinding, distributed superposition, RoPE spectral phase)
 *   4. SpectralSelfAttention (input-dependent position-wise sequence multiplexer:
 *      scaled dot-product multi-head attention + holographic spectral self-convolution)
 *   5. GraphTokenizer (Weisfeiler-Lehman structural hashing + Graph BPE motifs)
 *   6. NumericVariationOptimizer (SPSA / evolutionary weight adaptation)
 */

#pragma once

#include <complex>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "AtomStore.h"

namespace cog0 {

using Vec   = std::vector<double>;
using Seq   = std::vector<Vec>;          // [seq_len][dim]
using CVec  = std::vector<std::complex<double>>;

// =========================================================================
// Vector / Spectral Primitives
// =========================================================================

double dot(const Vec& a, const Vec& b);
double l2Norm(const Vec& a);
Vec    normalize(const Vec& a);
double cosineSimilarity(const Vec& a, const Vec& b);
Vec    vecAdd(const Vec& a, const Vec& b);
Vec    vecSub(const Vec& a, const Vec& b);
Vec    vecScale(const Vec& a, double s);
Vec    vecMul(const Vec& a, const Vec& b);
Vec    softmax(const Vec& logits, double temperature = 1.0);

/// Exact Radix-2 Cooley-Tukey FFT / IFFT (input length must be a power of 2).
class SpectralFFT {
public:
    static bool isPowerOfTwo(size_t n);
    static void fftInPlace(CVec& a, bool inverse = false);
    static CVec fft(const CVec& x);
    static CVec ifft(const CVec& X);
    static CVec rfft(const Vec& x);
    static Vec  irfft(const CVec& X);

    /// Circular convolution: (a ⊛ b) = IFFT(FFT(a) ⊙ FFT(b))
    static Vec circularConvolve(const Vec& a, const Vec& b);

    /// Circular correlation (approximate inverse of binding):
    /// (c ★ a) = IFFT(FFT(c) ⊙ conj(FFT(a)))
    static Vec circularCorrelate(const Vec& c, const Vec& a);

    /// Rotary spectral phase shift (position-dependent frequency rotation)
    static Vec spectralPhaseShift(const Vec& x, int position, double base = 10000.0);
};

// =========================================================================
// 1. Linear & Affine Transformations + LayerNorm
// =========================================================================

/// Pure linear map: y = W * x  (strictly homogeneous: f(0) = 0)
class LinearOp {
public:
    LinearOp(size_t inDim, size_t outDim, uint64_t seed = 42);

    [[nodiscard]] Vec forward(const Vec& x) const;
    [[nodiscard]] Seq forwardSeq(const Seq& xs) const;

    [[nodiscard]] size_t inDim() const { return _inDim; }
    [[nodiscard]] size_t outDim() const { return _outDim; }

    Vec&       weights()       { return _W; }
    const Vec& weights() const { return _W; }

    /// Flatten/unflatten parameter access for numeric variation optimizers
    [[nodiscard]] size_t paramCount() const { return _W.size(); }
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    size_t _inDim;
    size_t _outDim;
    Vec    _W; // row-major [outDim * inDim]
};

/// Affine transformation: y = W * x + b  (translation + linear subspace map)
class AffineOp {
public:
    AffineOp(size_t inDim, size_t outDim, uint64_t seed = 42);

    [[nodiscard]] Vec forward(const Vec& x) const;
    [[nodiscard]] Seq forwardSeq(const Seq& xs) const;

    [[nodiscard]] size_t inDim() const { return _linear.inDim(); }
    [[nodiscard]] size_t outDim() const { return _linear.outDim(); }

    LinearOp&       linear()       { return _linear; }
    const LinearOp& linear() const { return _linear; }
    Vec&            bias()         { return _b; }
    const Vec&      bias() const   { return _b; }

    [[nodiscard]] size_t paramCount() const { return _linear.paramCount() + _b.size(); }
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    LinearOp _linear;
    Vec      _b;
};

/// Layer normalization across feature dimension: gamma * (x - mu) / sqrt(var + eps) + beta
class LayerNormOp {
public:
    explicit LayerNormOp(size_t dim, double eps = 1e-5);
    [[nodiscard]] Vec forward(const Vec& x) const;
    [[nodiscard]] Seq forwardSeq(const Seq& xs) const;

private:
    size_t _dim;
    double _eps;
    Vec    _gamma;
    Vec    _beta;
};

/// Root-Mean-Square normalization (mean-free, bias-free, scale-invariant):
///   y = gamma * x / sqrt(mean(x^2) + eps)
class RMSNormOp {
public:
    explicit RMSNormOp(size_t dim, double eps = 1e-6);
    [[nodiscard]] Vec forward(const Vec& x) const;
    [[nodiscard]] Seq forwardSeq(const Seq& xs) const;

    [[nodiscard]] size_t dim() const { return _dim; }
    Vec&       gamma()       { return _gamma; }
    const Vec& gamma() const { return _gamma; }

    [[nodiscard]] size_t paramCount() const { return _gamma.size(); }
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    size_t _dim;
    double _eps;
    Vec    _gamma;
};

// =========================================================================
// 2. Non-linear Element-wise Operads & Gated FFN (SwiGLU)
// =========================================================================

enum class ActivationKind {
    IDENTITY,
    RELU,
    GELU,
    SILU,      // x * sigmoid(x)
    TANH,
    SOFTSIGN,  // x / (1 + |x|)
    BIPOLAR    // smooth/hard sign for hypervectors
};

class ActivationOperad {
public:
    static double applyScalar(double x, ActivationKind kind);
    static Vec    apply(const Vec& x, ActivationKind kind);
    static Seq    applySeq(const Seq& xs, ActivationKind kind);

    /// Compose two element-wise operads: (g ∘ f)(x)
    static Vec compose(const Vec& x, ActivationKind first, ActivationKind second);
};

/// Gated Feed-Forward Block (SwiGLU / Affine-Linear hybrid):
///   FFN(x) = W_out * (SiLU(W_gate * x + b_gate) ⊙ (W_val * x + b_val))
/// Uses Affine gates + pure Linear output projection.
class GatedFeedForwardOp {
public:
    GatedFeedForwardOp(size_t dim, size_t hiddenDim,
                       ActivationKind gateAct = ActivationKind::SILU,
                       uint64_t seed = 101);

    [[nodiscard]] Vec forward(const Vec& x) const;
    [[nodiscard]] Seq forwardSeq(const Seq& xs) const;

    [[nodiscard]] size_t paramCount() const;
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    AffineOp       _gateProj; // affine: weights + bias
    AffineOp       _valProj;  // affine: weights + bias
    LinearOp       _outProj;  // linear: weights only
    ActivationKind _gateAct;
};

// =========================================================================
// 3. Position-wise Input-Dependent Self-Attention & Spectral Self-Convolution
// =========================================================================

enum class AttentionMode {
    DOT_PRODUCT_ROPE,       ///< Multi-head scaled dot-product attention with spectral phase RoPE
    HOLOGRAPHIC_SPECTRAL    ///< Input-dependent distributed superposition of spectral self-convolution
};

struct AttentionOutput {
    Seq                 values;   ///< Output sequence [seq_len][dim]
    std::vector<Vec>    weights;  ///< Averaged position-wise attention weights [seq_len][seq_len]
};

/// Position-invariant cached key/value projection + precomputed V spectrum for
/// bit-exact O(1)-projection causal sliding-window inference.
struct SpectralKvEntry {
    Vec  kRaw; ///< Pre-RoPE key projection W_K * LayerNorm(x)
    Vec  v;    ///< Value projection W_V * LayerNorm(x)
    CVec fv;   ///< Precomputed FFT(pad(v)) (only populated for HOLOGRAPHIC_SPECTRAL)
};

/// Position-wise sequence multiplexer:
///   - DOT_PRODUCT_ROPE: Q=W_Q X, K=W_K X, V=W_V X (weight-only Linear projections),
///     spectral phase rotation, softmax(QK^T / sqrt(d_k)) V, Linear W_O.
///   - HOLOGRAPHIC_SPECTRAL: Input-dependent spectral self-convolution where each
///     position forms a query-gated holographic superposition over spectral bindings
///     of all sequence positions via FFT circular convolution & correlation.
class SpectralSelfAttention {
public:
    SpectralSelfAttention(size_t dim, size_t numHeads = 4,
                          AttentionMode mode = AttentionMode::HOLOGRAPHIC_SPECTRAL,
                          uint64_t seed = 202);

    [[nodiscard]] AttentionOutput forward(const Seq& xs, bool causal = false) const;

    /// Exact single-position fast path returning only the final token's attended output
    /// (bit-identical to forward(xs, causal).values.back() at ~4-6x lower cost).
    [[nodiscard]] Vec forwardLast(const Seq& xs, bool causal = false) const;

    /// Build a single position-invariant KV cache entry for a normalized token.
    [[nodiscard]] SpectralKvEntry makeKvEntry(const Vec& normedX) const;

    /// Bit-exact causal last-token attention using a sliding KV cache whose final entry
    /// corresponds to lastNormedX (avoids re-computing W_K, W_V, and FFT(V) for past tokens).
    [[nodiscard]] Vec forwardLastWithCache(const Vec& lastNormedX,
                                           const std::deque<SpectralKvEntry>& cache) const;

    void setMode(AttentionMode m) { _mode = m; }
    [[nodiscard]] AttentionMode mode() const { return _mode; }

    [[nodiscard]] size_t paramCount() const;
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    size_t        _dim;
    size_t        _numHeads;
    AttentionMode _mode;
    LinearOp      _wq;
    LinearOp      _wk;
    LinearOp      _wv;
    LinearOp      _wo;
    AffineOp      _spectralGate; // input-dependent frequency-domain modulator
};

/// Single composable Cognitive Transformer-style Block:
///   x' = x + Attention(LayerNorm(x))
///   y  = x' + GatedFFN(LayerNorm(x'))
class CognitiveTransformBlock {
public:
    CognitiveTransformBlock(size_t dim, size_t numHeads, size_t ffnDim,
                            AttentionMode mode = AttentionMode::HOLOGRAPHIC_SPECTRAL,
                            uint64_t seed = 303);

    [[nodiscard]] Seq forward(const Seq& xs, bool causal = false) const;

    /// Exact last-token fast path (bit-identical to forward(xs, causal).back()).
    [[nodiscard]] Vec forwardLast(const Seq& xs, bool causal = false) const;

    /// Append one token to the sliding KV cache (evicting oldest past maxWindow)
    /// without running the output attention/FFN path (used for cache warm-up/restore).
    void pushKvCache(const Vec& x,
                     std::deque<SpectralKvEntry>& cache,
                     size_t maxWindow) const;

    /// Bit-exact causal sliding-window last-token forward pass using incremental KV cache.
    /// Appends lastX to cache (clamped to maxWindow) and returns the final token's output.
    [[nodiscard]] Vec forwardLastWithCache(const Vec& lastX,
                                           std::deque<SpectralKvEntry>& cache,
                                           size_t maxWindow) const;

    SpectralSelfAttention&       attention()       { return _attn; }
    const SpectralSelfAttention& attention() const { return _attn; }
    GatedFeedForwardOp&          ffn()             { return _ffn; }

    [[nodiscard]] size_t paramCount() const;
    void getParams(Vec& out) const;
    void setParams(const Vec& in, size_t& offset);

private:
    LayerNormOp           _norm1;
    SpectralSelfAttention _attn;
    LayerNormOp           _norm2;
    GatedFeedForwardOp    _ffn;
};

// =========================================================================
// 4. Holographic Algebraic Encoder for AtomStore
// =========================================================================

struct AnalogyMatch {
    std::string conceptName;
    double      similarity = 0.0;
};

/// Encodes AtomStore nodes, typed links, and entire relational neighborhoods
/// into power-of-2 holographic vectors using HRR spectral circular convolution.
class HolographicEncoder {
public:
    explicit HolographicEncoder(size_t dim = 128, uint64_t seed = 777);

    [[nodiscard]] size_t dim() const { return _dim; }

    /// Deterministic unit-norm random vector for a symbol (cached).
    [[nodiscard]] Vec symbolVector(const std::string& symbol);

    /// Zero-copy const reference into symbol vector cache (valid until cache rehash).
    [[nodiscard]] const Vec& symbolVectorRef(const std::string& symbol);

    /// Encode a typed binary/n-ary relation: R_type ⊛ (Σ_i shift(v_i, i))
    [[nodiscard]] Vec encodeAtom(const Handle& atom);

    /// Build a distributed holographic memory bundle of all links in an AtomStore.
    [[nodiscard]] Vec encodeGraphBundle(const AtomStore& store);

    /// Encode a single concept with its local relational context (superposition of incident links).
    [[nodiscard]] Vec encodeContextual(const AtomStore& store, const Handle& node);

    /// Bind and unbind helpers
    [[nodiscard]] Vec bind(const Vec& a, const Vec& b) const;
    [[nodiscard]] Vec unbind(const Vec& bound, const Vec& key) const;

    /// One-shot algebraic analogy query:  "a is to b as c is to ?"
    /// Uses both direct relation unbinding (b ★ a ⊛ c) and graph-context probing.
    [[nodiscard]] std::vector<AnalogyMatch> solveAnalogy(
        const AtomStore& store,
        const std::string& a,
        const std::string& b,
        const std::string& c,
        size_t topK = 5);

    /// Find nearest concepts in AtomStore to a query vector.
    [[nodiscard]] std::vector<AnalogyMatch> nearestConcepts(
        const AtomStore& store,
        const Vec& query,
        size_t topK = 5,
        const std::vector<std::string>& exclude = {});

private:
    size_t                               _dim;
    uint64_t                             _seed;
    std::unordered_map<std::string, Vec> _cache;
};

// =========================================================================
// 5. Relational Graph Tokenizer (Weisfeiler-Lehman + Graph BPE Motifs)
// =========================================================================

struct GraphMotif {
    uint64_t                 tokenId = 0;
    std::string              signature;
    size_t                   frequency = 0;
    std::vector<std::string> exampleAtoms;
};

struct TokenizedGraph {
    std::unordered_map<size_t, uint64_t> atomToToken;      // atom id -> WL structural token
    std::unordered_map<size_t, std::string> atomSignatures; // atom id -> readable motif signature
    std::vector<GraphMotif>              motifs;            // sorted by frequency desc
    std::vector<uint64_t>                sequence;          // linearized token sequence
    Seq                                  embeddings;        // holographic embeddings of sequence
};

class GraphTokenizer {
public:
    explicit GraphTokenizer(size_t wlIterations = 2, size_t embedDim = 64);

    /// Tokenize an AtomStore via Weisfeiler-Lehman neighborhood refinement
    /// and extract frequent relational motifs (Graph BPE compression).
    [[nodiscard]] TokenizedGraph tokenize(const AtomStore& store,
                                          HolographicEncoder* encoder = nullptr) const;

    /// Promote top frequent motifs into explicit ConceptNode abstractions in AtomStore.
    size_t compressMotifsIntoStore(AtomStore& store,
                                   size_t minFrequency = 2,
                                   size_t maxMotifs = 10) const;

private:
    size_t _wlIterations;
    size_t _embedDim;
};

// =========================================================================
// 6. Numeric Variation Optimizer (SPSA + Evolutionary Perturbation)
// =========================================================================

struct OptimizationReport {
    double initialLoss = 0.0;
    double finalLoss   = 0.0;
    size_t stepsRun    = 0;
    size_t improvements = 0;
};

/// Derivative-free numeric variation optimizer (hill-climbing with Gaussian /
/// Rademacher perturbations & annealed step size + SPSA gradient estimation).
/// Optimizes any parameterized cognitive operator (LinearOp, AffineOp,
/// GatedFeedForwardOp, SpectralSelfAttention, CognitiveTransformBlock).
class NumericVariationOptimizer {
public:
    using LossFn = std::function<double(const Vec& params)>;

    struct Config {
        size_t   maxSteps      = 200;
        double   initialScale  = 0.15;
        double   minScale      = 0.005;
        double   learningRate  = 0.08;
        bool     useSPSA       = true;
        uint64_t seed          = 1337;
    };

    explicit NumericVariationOptimizer(Config cfg);
    NumericVariationOptimizer();

    [[nodiscard]] OptimizationReport optimize(Vec& params, const LossFn& lossFn) const;

private:
    Config _cfg;
};

// =========================================================================
// 7. Echo State Reservoir (Fading Infinite-Horizon Temporal Memory)
// =========================================================================

/// Compositional Echo State Network (ESN) reservoir with guaranteed Echo State
/// Property (spectral radius < 1) and online ridge-damped readout adaptation.
/// Complements finite-window spectral self-attention with O(D_res^2) fading
/// infinite-horizon temporal dynamics (~15 us/step on CPU, zero external deps).
class EchoStateReservoir {
public:
    EchoStateReservoir(size_t inputDim,
                       size_t reservoirDim,
                       size_t outputDim,
                       double spectralRadius = 0.88,
                       double leakRate = 0.35,
                       double sparsity = 0.20,
                       uint64_t seed = 31415);

    /// Advance reservoir state r(t) = (1 - alpha) r(t-1) + alpha tanh(W_in x + W_res r(t-1))
    const Vec& update(const Vec& input);

    /// Linear readout y = W_out * r(t) + b_out
    [[nodiscard]] Vec predict() const;

    /// Online normalized LMS + ridge-damped readout update against observed target
    void adapt(const Vec& prevState, const Vec& target,
               double learningRate = 0.35, double ridgeDecay = 0.997);

    void reset();

    [[nodiscard]] size_t inputDim()     const { return _inDim; }
    [[nodiscard]] size_t reservoirDim() const { return _resDim; }
    [[nodiscard]] size_t outputDim()    const { return _outDim; }
    [[nodiscard]] const Vec& state()    const { return _state; }
    void setState(Vec s) { if (s.size() == _resDim) _state = std::move(s); }

    Vec&       readoutWeights()       { return _wOut; }
    const Vec& readoutWeights() const { return _wOut; }
    Vec&       readoutBias()          { return _bOut; }
    const Vec& readoutBias()    const { return _bOut; }

private:
    size_t              _inDim;
    size_t              _resDim;
    size_t              _outDim;
    double              _leak;
    Vec                 _wIn;       // _resDim x _inDim
    // Compressed Sparse Row (CSR) storage for _wRes (~5x faster sparse recurrence)
    std::vector<size_t> _resRowPtr; // _resDim + 1
    std::vector<size_t> _resColIdx; // nnz
    Vec                 _resVal;    // nnz (scaled to spectralRadius < 1)
    Vec                 _wOut;      // _outDim x _resDim
    Vec                 _bOut;      // _outDim
    Vec                 _state;     // _resDim
};

} // namespace cog0
