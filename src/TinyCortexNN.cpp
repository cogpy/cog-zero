/*
 * src/TinyCortexNN.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++ zero-dependency in-process Tiny-NN Transformer Cortex with
 * byte+scoped-role tokenizer, pre-RMSNorm, cached RoPE, multi-head causal
 * KV-cached attention, fused SwiGLU FFN, exact reverse-mode backprop + AdamW,
 * and flat binary checkpoint persistence ("COG0TNN1").
 */

#include "cog0/TinyCortexNN.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <random>

namespace cog0 {

namespace {

constexpr float kRmsEps = 1e-5f;

inline float sigmoidf(float x) {
    if (x >= 0.0f) {
        float z = std::exp(-x);
        return 1.0f / (1.0f + z);
    }
    float z = std::exp(x);
    return z / (1.0f + z);
}

inline void matvec(const float* W, const float* x, float* y, size_t outD, size_t inD) {
    for (size_t r = 0; r < outD; ++r) {
        const float* row = W + r * inD;
        float acc = 0.0f;
        for (size_t c = 0; c < inD; ++c) acc += row[c] * x[c];
        y[r] = acc;
    }
}

inline void matvecAddTransposed(const float* W, const float* dy,
                                float* dx, float* dW,
                                const float* x,
                                size_t outD, size_t inD) {
    for (size_t r = 0; r < outD; ++r) {
        const float gyr = dy[r];
        const float* wRow = W + r * inD;
        float* dwRow      = dW + r * inD;
        for (size_t c = 0; c < inD; ++c) {
            dx[c]    += wRow[c] * gyr;
            dwRow[c] += gyr * x[c];
        }
    }
}

inline float rmsNormForward(const float* x, const float* gamma, float* y, size_t D) {
    float meanSq = 0.0f;
    for (size_t i = 0; i < D; ++i) meanSq += x[i] * x[i];
    meanSq /= static_cast<float>(D);
    float invRms = 1.0f / std::sqrt(meanSq + kRmsEps);
    for (size_t i = 0; i < D; ++i) {
        y[i] = gamma[i] * (x[i] * invRms);
    }
    return invRms;
}

inline void rmsNormBackward(const float* x, const float* gamma, float invRms,
                            const float* dy, float* dx, float* dGamma, size_t D) {
    float dotGX = 0.0f;
    for (size_t i = 0; i < D; ++i) {
        dGamma[i] += dy[i] * x[i] * invRms;
        dotGX     += (dy[i] * gamma[i]) * x[i];
    }
    const float scale = (invRms * invRms * dotGX) / static_cast<float>(D);
    for (size_t i = 0; i < D; ++i) {
        dx[i] += invRms * (dy[i] * gamma[i] - scale * x[i]);
    }
}

} // anonymous namespace

// =========================================================================
// 1. ScopedTokenizer
// =========================================================================

std::vector<uint32_t> ScopedTokenizer::encodeBytes(const std::string& text) {
    std::vector<uint32_t> ids;
    ids.reserve(text.size());
    for (unsigned char c : text) {
        ids.push_back(static_cast<uint32_t>(c));
    }
    return ids;
}

std::string ScopedTokenizer::decodeTokens(const std::vector<uint32_t>& ids) {
    std::string out;
    out.reserve(ids.size());
    for (uint32_t id : ids) {
        if (id < 256u) {
            out.push_back(static_cast<char>(id));
        }
    }
    return out;
}

std::vector<uint32_t> ScopedTokenizer::encodeScopedPrompt(
    const std::string& worldSummary,
    const std::vector<std::string>& scope,
    const std::string& userText)
{
    std::vector<uint32_t> out;
    out.reserve(worldSummary.size() + userText.size() + 32u);
    out.push_back(ScopedTokenIds::kBos);

    if (!worldSummary.empty()) {
        out.push_back(ScopedTokenIds::kWorld);
        for (unsigned char c : worldSummary) out.push_back(static_cast<uint32_t>(c));
        out.push_back(ScopedTokenIds::kEndTurn);
    }

    auto appendScope = [&](const std::vector<std::string>& sc) {
        if (sc.empty()) return;
        out.push_back(ScopedTokenIds::kScopeOpen);
        for (size_t i = 0; i < sc.size(); ++i) {
            if (i > 0) out.push_back(static_cast<uint32_t>('/'));
            for (unsigned char c : sc[i]) out.push_back(static_cast<uint32_t>(c));
        }
        out.push_back(ScopedTokenIds::kScopeClose);
    };

    out.push_back(ScopedTokenIds::kUsr);
    appendScope(scope);
    for (unsigned char c : userText) out.push_back(static_cast<uint32_t>(c));
    out.push_back(ScopedTokenIds::kEndTurn);

    out.push_back(ScopedTokenIds::kAst);
    appendScope(scope);
    return out;
}

std::vector<uint32_t> ScopedTokenizer::encodeTrainingPair(
    const std::string& worldSummary,
    const std::vector<std::string>& scope,
    const std::string& userText,
    const std::string& targetReply)
{
    auto seq = encodeScopedPrompt(worldSummary, scope, userText);
    for (unsigned char c : targetReply) seq.push_back(static_cast<uint32_t>(c));
    seq.push_back(ScopedTokenIds::kEndTurn);
    seq.push_back(ScopedTokenIds::kEos);
    return seq;
}

// =========================================================================
// 2. TinyKvCache & TinyCortexNN Layout / RoPE
// =========================================================================

void TinyKvCache::reset(uint32_t numLayers, uint32_t dim, uint32_t maxSeqLen) {
    seqLen = 0u;
    keys.assign(numLayers, std::vector<float>());
    vals.assign(numLayers, std::vector<float>());
    const size_t cap = static_cast<size_t>(maxSeqLen) * dim;
    for (uint32_t l = 0; l < numLayers; ++l) {
        keys[l].reserve(cap);
        vals[l].reserve(cap);
    }
}

TinyCortexNN::TinyCortexNN(TinyCortexConfig cfg) : _cfg(cfg) {
    if (_cfg.vocabSize < ScopedTokenIds::kVocabSize) _cfg.vocabSize = ScopedTokenIds::kVocabSize;
    if (_cfg.numHeads == 0u) _cfg.numHeads = 1u;
    if (_cfg.dim < _cfg.numHeads * 2u) _cfg.dim = _cfg.numHeads * 2u;
    if (_cfg.dim % (_cfg.numHeads * 2u) != 0u) {
        _cfg.dim = ((_cfg.dim / (_cfg.numHeads * 2u)) + 1u) * (_cfg.numHeads * 2u);
    }
    if (_cfg.ffnDim == 0u) _cfg.ffnDim = _cfg.dim * 2u;
    if (_cfg.maxSeqLen < 16u) _cfg.maxSeqLen = 16u;

    _headDim = _cfg.dim / _cfg.numHeads;
    buildLayoutAndInit();
    initRopeTables();
}

void TinyCortexNN::buildLayoutAndInit() {
    const size_t V = _cfg.vocabSize;
    const size_t D = _cfg.dim;
    const size_t F = _cfg.ffnDim;

    size_t off = 0u;
    _tokEmbOff = off; off += V * D;

    _layers.resize(_cfg.numLayers);
    for (uint32_t l = 0; l < _cfg.numLayers; ++l) {
        auto& lo = _layers[l];
        lo.norm1 = off; off += D;
        lo.wq    = off; off += D * D;
        lo.wk    = off; off += D * D;
        lo.wv    = off; off += D * D;
        lo.wo    = off; off += D * D;
        lo.norm2 = off; off += D;
        lo.wGate = off; off += F * D;
        lo.wVal  = off; off += F * D;
        lo.wOut  = off; off += D * F;
    }

    _finalNormOff = off; off += D;
    _lmHeadOff    = off; off += V * D;
    _lmBiasOff    = off; off += V;

    _params.assign(off, 0.0f);
    _adamM.assign(off, 0.0f);
    _adamV.assign(off, 0.0f);
    _adamStep = 0ULL;

    std::mt19937_64 rng(_cfg.seed);
    auto initMat = [&](size_t start, size_t count, float stdDev) {
        std::normal_distribution<float> dist(0.0f, stdDev);
        for (size_t i = 0; i < count; ++i) _params[start + i] = dist(rng);
    };

    const float embStd = 1.0f / std::sqrt(static_cast<float>(D));
    const float linStd = 0.7f / std::sqrt(static_cast<float>(D));
    const float resStd = linStd / std::sqrt(2.0f * static_cast<float>(_cfg.numLayers));

    initMat(_tokEmbOff, V * D, embStd);
    for (uint32_t l = 0; l < _cfg.numLayers; ++l) {
        const auto& lo = _layers[l];
        std::fill_n(_params.data() + lo.norm1, D, 1.0f);
        initMat(lo.wq, D * D, linStd);
        initMat(lo.wk, D * D, linStd);
        initMat(lo.wv, D * D, linStd);
        initMat(lo.wo, D * D, resStd);
        std::fill_n(_params.data() + lo.norm2, D, 1.0f);
        initMat(lo.wGate, F * D, linStd);
        initMat(lo.wVal,  F * D, linStd);
        initMat(lo.wOut,  D * F, resStd);
    }
    std::fill_n(_params.data() + _finalNormOff, D, 1.0f);
    initMat(_lmHeadOff, V * D, embStd * 0.5f);
}

void TinyCortexNN::initRopeTables() {
    const size_t half = _headDim / 2u;
    _ropeCos.resize(static_cast<size_t>(_cfg.maxSeqLen) * half);
    _ropeSin.resize(static_cast<size_t>(_cfg.maxSeqLen) * half);
    for (size_t pos = 0; pos < _cfg.maxSeqLen; ++pos) {
        for (size_t k = 0; k < half; ++k) {
            double freq = std::pow(10000.0, -static_cast<double>(2u * k) / static_cast<double>(_headDim));
            double ang  = static_cast<double>(pos) * freq;
            _ropeCos[pos * half + k] = static_cast<float>(std::cos(ang));
            _ropeSin[pos * half + k] = static_cast<float>(std::sin(ang));
        }
    }
}

void TinyCortexNN::applyRope(float* vec, size_t pos) const {
    const size_t clampedPos = (pos < _cfg.maxSeqLen) ? pos : (_cfg.maxSeqLen - 1u);
    const size_t half = _headDim / 2u;
    const float* cs   = _ropeCos.data() + clampedPos * half;
    const float* sn   = _ropeSin.data() + clampedPos * half;
    for (uint32_t h = 0; h < _cfg.numHeads; ++h) {
        float* hv = vec + static_cast<size_t>(h) * _headDim;
        for (size_t k = 0; k < half; ++k) {
            float x0 = hv[2u * k];
            float x1 = hv[2u * k + 1u];
            hv[2u * k]      = x0 * cs[k] - x1 * sn[k];
            hv[2u * k + 1u] = x0 * sn[k] + x1 * cs[k];
        }
    }
}

void TinyCortexNN::applyRopeTranspose(float* grad, size_t pos) const {
    const size_t clampedPos = (pos < _cfg.maxSeqLen) ? pos : (_cfg.maxSeqLen - 1u);
    const size_t half = _headDim / 2u;
    const float* cs   = _ropeCos.data() + clampedPos * half;
    const float* sn   = _ropeSin.data() + clampedPos * half;
    for (uint32_t h = 0; h < _cfg.numHeads; ++h) {
        float* hv = grad + static_cast<size_t>(h) * _headDim;
        for (size_t k = 0; k < half; ++k) {
            float g0 = hv[2u * k];
            float g1 = hv[2u * k + 1u];
            hv[2u * k]      =  g0 * cs[k] + g1 * sn[k];
            hv[2u * k + 1u] = -g0 * sn[k] + g1 * cs[k];
        }
    }
}

// =========================================================================
// 3. Incremental KV-Cached Forward & Autoregressive Generation
// =========================================================================

std::vector<float> TinyCortexNN::forwardToken(uint32_t tokenId, TinyKvCache& cache) const {
    const size_t V = _cfg.vocabSize;
    const size_t D = _cfg.dim;
    const size_t F = _cfg.ffnDim;
    const uint32_t tok = (tokenId < V) ? tokenId : 0u;

    if (cache.keys.size() != _cfg.numLayers) {
        cache.reset(_cfg.numLayers, _cfg.dim, _cfg.maxSeqLen);
    }
    const size_t pos = cache.seqLen;
    const size_t T   = pos + 1u;

    std::vector<float> x(D);
    std::memcpy(x.data(), _params.data() + _tokEmbOff + static_cast<size_t>(tok) * D, D * sizeof(float));

    std::vector<float> xn(D), q(D), k(D), v(D), attnOut(D), proj(D);
    std::vector<float> scores(T);
    std::vector<float> ffnHid(F);
    const float invSqrtHd = 1.0f / std::sqrt(static_cast<float>(_headDim));

    for (uint32_t l = 0; l < _cfg.numLayers; ++l) {
        const auto& lo = _layers[l];

        // 1. Pre-RMSNorm + Q/K/V + RoPE
        rmsNormForward(x.data(), _params.data() + lo.norm1, xn.data(), D);
        matvec(_params.data() + lo.wq, xn.data(), q.data(), D, D);
        matvec(_params.data() + lo.wk, xn.data(), k.data(), D, D);
        matvec(_params.data() + lo.wv, xn.data(), v.data(), D, D);
        applyRope(q.data(), pos);
        applyRope(k.data(), pos);

        // Append K, V to layer KV-cache
        auto& kCache = cache.keys[l];
        auto& vCache = cache.vals[l];
        kCache.insert(kCache.end(), k.begin(), k.end());
        vCache.insert(vCache.end(), v.begin(), v.end());

        // 2. Multi-head causal attention against cached K/V [0..pos]
        std::fill(attnOut.begin(), attnOut.end(), 0.0f);
        for (uint32_t h = 0; h < _cfg.numHeads; ++h) {
            const size_t hOff = static_cast<size_t>(h) * _headDim;
            const float* qh   = q.data() + hOff;

            float maxS = -std::numeric_limits<float>::infinity();
            for (size_t j = 0; j < T; ++j) {
                const float* kh = kCache.data() + j * D + hOff;
                float s = 0.0f;
                for (size_t d = 0; d < _headDim; ++d) s += qh[d] * kh[d];
                s *= invSqrtHd;
                scores[j] = s;
                if (s > maxS) maxS = s;
            }
            float sumE = 0.0f;
            for (size_t j = 0; j < T; ++j) {
                scores[j] = std::exp(scores[j] - maxS);
                sumE += scores[j];
            }
            const float invSum = 1.0f / sumE;
            float* outH = attnOut.data() + hOff;
            for (size_t j = 0; j < T; ++j) {
                const float p = scores[j] * invSum;
                const float* vh = vCache.data() + j * D + hOff;
                for (size_t d = 0; d < _headDim; ++d) outH[d] += p * vh[d];
            }
        }
        matvec(_params.data() + lo.wo, attnOut.data(), proj.data(), D, D);
        for (size_t i = 0; i < D; ++i) x[i] += proj[i];

        // 3. Pre-RMSNorm + Fused SwiGLU FFN + residual
        rmsNormForward(x.data(), _params.data() + lo.norm2, xn.data(), D);
        const float* Wg = _params.data() + lo.wGate;
        const float* Wv = _params.data() + lo.wVal;
        for (size_t r = 0; r < F; ++r) {
            const float* gr = Wg + r * D;
            const float* vr = Wv + r * D;
            float accG = 0.0f, accV = 0.0f;
            for (size_t c = 0; c < D; ++c) {
                accG += gr[c] * xn[c];
                accV += vr[c] * xn[c];
            }
            ffnHid[r] = (accG * sigmoidf(accG)) * accV;
        }
        matvec(_params.data() + lo.wOut, ffnHid.data(), proj.data(), D, F);
        for (size_t i = 0; i < D; ++i) x[i] += proj[i];
    }

    cache.seqLen = T;

    // Final RMSNorm + LM Head
    rmsNormForward(x.data(), _params.data() + _finalNormOff, xn.data(), D);
    std::vector<float> logits(V);
    matvec(_params.data() + _lmHeadOff, xn.data(), logits.data(), V, D);
    const float* lmBias = _params.data() + _lmBiasOff;
    for (size_t i = 0; i < V; ++i) logits[i] += lmBias[i];
    return logits;
}

std::vector<std::vector<float>> TinyCortexNN::forwardSequence(
    const std::vector<uint32_t>& tokens) const
{
    TinyKvCache cache;
    cache.reset(_cfg.numLayers, _cfg.dim, _cfg.maxSeqLen);
    std::vector<std::vector<float>> out;
    out.reserve(tokens.size());
    for (uint32_t tok : tokens) {
        if (cache.seqLen >= _cfg.maxSeqLen) break;
        out.push_back(forwardToken(tok, cache));
    }
    return out;
}

TinyGenerateResult TinyCortexNN::generate(const std::vector<uint32_t>& promptTokens,
                                          TinyGenerateConfig genCfg) const {
    TinyGenerateResult res;
    if (promptTokens.empty()) return res;

    auto t0 = std::chrono::steady_clock::now();
    TinyKvCache cache;
    cache.reset(_cfg.numLayers, _cfg.dim, _cfg.maxSeqLen);

    std::vector<float> logits;
    const size_t maxPrefill = std::min(promptTokens.size(), static_cast<size_t>(_cfg.maxSeqLen - 1u));
    for (size_t i = 0; i < maxPrefill; ++i) {
        logits = forwardToken(promptTokens[i], cache);
    }

    std::mt19937_64 rng(genCfg.seed);
    for (size_t step = 0; step < genCfg.maxNewTokens && cache.seqLen < _cfg.maxSeqLen; ++step) {
        uint32_t nextTok = ScopedTokenIds::kEos;
        if (genCfg.temperature <= 1e-6f) {
            // Deterministic greedy argmax
            float best = -std::numeric_limits<float>::infinity();
            for (size_t i = 0; i < logits.size(); ++i) {
                if (logits[i] > best) {
                    best = logits[i];
                    nextTok = static_cast<uint32_t>(i);
                }
            }
        } else {
            // Top-K temperature sampling
            std::vector<std::pair<float, uint32_t>> top;
            top.reserve(logits.size());
            for (size_t i = 0; i < logits.size(); ++i) {
                top.emplace_back(logits[i] / genCfg.temperature, static_cast<uint32_t>(i));
            }
            size_t k = std::min(std::max<size_t>(1u, genCfg.topK), top.size());
            std::partial_sort(top.begin(), top.begin() + static_cast<ptrdiff_t>(k), top.end(),
                              [](const std::pair<float, uint32_t>& a, const std::pair<float, uint32_t>& b) {
                                  return a.first > b.first;
                              });
            top.resize(k);
            float maxL = top[0].first;
            std::vector<float> probs(k);
            float sumP = 0.0f;
            for (size_t i = 0; i < k; ++i) {
                probs[i] = std::exp(top[i].first - maxL);
                sumP += probs[i];
            }
            std::uniform_real_distribution<float> u01(0.0f, sumP);
            float r = u01(rng);
            float acc = 0.0f;
            nextTok = top[0].second;
            for (size_t i = 0; i < k; ++i) {
                acc += probs[i];
                if (r <= acc) { nextTok = top[i].second; break; }
            }
        }

        if (nextTok == ScopedTokenIds::kEos || nextTok == ScopedTokenIds::kEndTurn) break;
        res.generatedTokens.push_back(nextTok);
        if (cache.seqLen + 1u < _cfg.maxSeqLen) {
            logits = forwardToken(nextTok, cache);
        }
    }

    auto t1 = std::chrono::steady_clock::now();
    res.text      = ScopedTokenizer::decodeTokens(res.generatedTokens);
    res.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    if (res.elapsedMs > 1e-6 && !res.generatedTokens.empty()) {
        res.tokensPerSec = static_cast<double>(res.generatedTokens.size()) / (res.elapsedMs / 1000.0);
    }
    return res;
}

TinyGenerateResult TinyCortexNN::reply(const std::string& worldSummary,
                                       const std::vector<std::string>& scope,
                                       const std::string& userText,
                                       TinyGenerateConfig genCfg) const {
    auto prompt = ScopedTokenizer::encodeScopedPrompt(worldSummary, scope, userText);
    return generate(prompt, genCfg);
}

// =========================================================================
// 4. Exact Full-Network Reverse-Mode Backprop + AdamW Training
// =========================================================================

double TinyCortexNN::trainStep(const std::vector<uint32_t>& tokens,
                               size_t lossStart,
                               float  lr,
                               float  weightDecay) {
    if (tokens.size() < 2u) return 0.0;
    const size_t T = std::min(tokens.size() - 1u, static_cast<size_t>(_cfg.maxSeqLen));
    if (T == 0u || lossStart >= T) return 0.0;

    const size_t V = _cfg.vocabSize;
    const size_t D = _cfg.dim;
    const size_t F = _cfg.ffnDim;
    const size_t L = _cfg.numLayers;
    const float invSqrtHd = 1.0f / std::sqrt(static_cast<float>(_headDim));

    // Per-layer forward activation caches for exact backprop
    struct LayerActs {
        std::vector<float> xIn;      // [T * D]
        std::vector<float> invRms1;  // [T]
        std::vector<float> xn1;      // [T * D]
        std::vector<float> Q;        // [T * D] (post-RoPE)
        std::vector<float> K;        // [T * D] (post-RoPE)
        std::vector<float> Vmat;     // [T * D]
        std::vector<float> probs;    // [numHeads * T * T]
        std::vector<float> attnOut;  // [T * D]
        std::vector<float> xMid;     // [T * D]
        std::vector<float> invRms2;  // [T]
        std::vector<float> xn2;      // [T * D]
        std::vector<float> gatePre;  // [T * F]
        std::vector<float> valPre;   // [T * F]
        std::vector<float> ffnHid;   // [T * F]
    };

    std::vector<LayerActs> acts(L);
    std::vector<float> x(T * D, 0.0f);
    for (size_t t = 0; t < T; ++t) {
        uint32_t tok = (tokens[t] < V) ? tokens[t] : 0u;
        std::memcpy(x.data() + t * D,
                    _params.data() + _tokEmbOff + static_cast<size_t>(tok) * D,
                    D * sizeof(float));
    }

    // --- FORWARD PASS ---
    for (size_t l = 0; l < L; ++l) {
        const auto& lo = _layers[l];
        auto& la = acts[l];
        la.xIn = x;
        la.invRms1.resize(T);
        la.xn1.resize(T * D);
        la.Q.resize(T * D);
        la.K.resize(T * D);
        la.Vmat.resize(T * D);
        la.probs.assign(static_cast<size_t>(_cfg.numHeads) * T * T, 0.0f);
        la.attnOut.assign(T * D, 0.0f);

        for (size_t t = 0; t < T; ++t) {
            la.invRms1[t] = rmsNormForward(x.data() + t * D, _params.data() + lo.norm1,
                                           la.xn1.data() + t * D, D);
            matvec(_params.data() + lo.wq, la.xn1.data() + t * D, la.Q.data() + t * D, D, D);
            matvec(_params.data() + lo.wk, la.xn1.data() + t * D, la.K.data() + t * D, D, D);
            matvec(_params.data() + lo.wv, la.xn1.data() + t * D, la.Vmat.data() + t * D, D, D);
            applyRope(la.Q.data() + t * D, t);
            applyRope(la.K.data() + t * D, t);
        }

        // Causal multi-head self-attention
        for (uint32_t h = 0; h < _cfg.numHeads; ++h) {
            const size_t hOff = static_cast<size_t>(h) * _headDim;
            for (size_t t = 0; t < T; ++t) {
                const float* qh = la.Q.data() + t * D + hOff;
                float* pRow = la.probs.data() + (static_cast<size_t>(h) * T + t) * T;
                float maxS = -std::numeric_limits<float>::infinity();
                for (size_t j = 0; j <= t; ++j) {
                    const float* kh = la.K.data() + j * D + hOff;
                    float s = 0.0f;
                    for (size_t d = 0; d < _headDim; ++d) s += qh[d] * kh[d];
                    s *= invSqrtHd;
                    pRow[j] = s;
                    if (s > maxS) maxS = s;
                }
                float sumE = 0.0f;
                for (size_t j = 0; j <= t; ++j) {
                    pRow[j] = std::exp(pRow[j] - maxS);
                    sumE += pRow[j];
                }
                float invSum = 1.0f / sumE;
                float* outH = la.attnOut.data() + t * D + hOff;
                for (size_t j = 0; j <= t; ++j) {
                    pRow[j] *= invSum;
                    const float p = pRow[j];
                    const float* vh = la.Vmat.data() + j * D + hOff;
                    for (size_t d = 0; d < _headDim; ++d) outH[d] += p * vh[d];
                }
            }
        }

        std::vector<float> proj(D);
        for (size_t t = 0; t < T; ++t) {
            matvec(_params.data() + lo.wo, la.attnOut.data() + t * D, proj.data(), D, D);
            for (size_t i = 0; i < D; ++i) x[t * D + i] += proj[i];
        }
        la.xMid = x;

        // SwiGLU FFN
        la.invRms2.resize(T);
        la.xn2.resize(T * D);
        la.gatePre.resize(T * F);
        la.valPre.resize(T * F);
        la.ffnHid.resize(T * F);
        for (size_t t = 0; t < T; ++t) {
            la.invRms2[t] = rmsNormForward(x.data() + t * D, _params.data() + lo.norm2,
                                           la.xn2.data() + t * D, D);
            matvec(_params.data() + lo.wGate, la.xn2.data() + t * D, la.gatePre.data() + t * F, F, D);
            matvec(_params.data() + lo.wVal,  la.xn2.data() + t * D, la.valPre.data() + t * F,  F, D);
            for (size_t r = 0; r < F; ++r) {
                float g = la.gatePre[t * F + r];
                la.ffnHid[t * F + r] = (g * sigmoidf(g)) * la.valPre[t * F + r];
            }
            matvec(_params.data() + lo.wOut, la.ffnHid.data() + t * F, proj.data(), D, F);
            for (size_t i = 0; i < D; ++i) x[t * D + i] += proj[i];
        }
    }

    // Final RMSNorm + LM Head + Cross-Entropy Loss
    std::vector<float> finalInvRms(T);
    std::vector<float> xFinalNorm(T * D);
    std::vector<float> grads(_params.size(), 0.0f);
    std::vector<float> dx(T * D, 0.0f);
    std::vector<float> logits(V), dLogits(V);

    const size_t lossCount = T - lossStart;
    const float invLossCount = 1.0f / static_cast<float>(lossCount);
    double totalLoss = 0.0;

    for (size_t t = 0; t < T; ++t) {
        finalInvRms[t] = rmsNormForward(x.data() + t * D, _params.data() + _finalNormOff,
                                        xFinalNorm.data() + t * D, D);
        if (t < lossStart) continue;

        matvec(_params.data() + _lmHeadOff, xFinalNorm.data() + t * D, logits.data(), V, D);
        const float* lmBias = _params.data() + _lmBiasOff;
        float maxL = -std::numeric_limits<float>::infinity();
        for (size_t i = 0; i < V; ++i) {
            logits[i] += lmBias[i];
            if (logits[i] > maxL) maxL = logits[i];
        }
        float sumE = 0.0f;
        for (size_t i = 0; i < V; ++i) {
            dLogits[i] = std::exp(logits[i] - maxL);
            sumE += dLogits[i];
        }
        uint32_t target = (tokens[t + 1u] < V) ? tokens[t + 1u] : 0u;
        float pTarget = dLogits[target] / sumE;
        totalLoss += -std::log(std::max(1e-12f, pTarget));

        float invSum = 1.0f / sumE;
        float* dLmBias = grads.data() + _lmBiasOff;
        for (size_t i = 0; i < V; ++i) {
            float g = (dLogits[i] * invSum - (i == target ? 1.0f : 0.0f)) * invLossCount;
            dLogits[i]  = g;
            dLmBias[i] += g;
        }

        std::vector<float> dxn(D, 0.0f);
        matvecAddTransposed(_params.data() + _lmHeadOff, dLogits.data(),
                            dxn.data(), grads.data() + _lmHeadOff,
                            xFinalNorm.data() + t * D, V, D);
        rmsNormBackward(x.data() + t * D, _params.data() + _finalNormOff, finalInvRms[t],
                        dxn.data(), dx.data() + t * D, grads.data() + _finalNormOff, D);
    }

    // --- BACKWARD PASS THROUGH TRANSFORMER LAYERS ---
    for (size_t li = L; li > 0u; --li) {
        const size_t l = li - 1u;
        const auto& lo = _layers[l];
        const auto& la = acts[l];

        // 1. Backprop SwiGLU FFN + residual
        std::vector<float> dxMid = dx; // residual pass-through
        std::vector<float> dHid(F), dGate(F), dVal(F), dxn(D);
        for (size_t t = 0; t < T; ++t) {
            std::fill(dHid.begin(), dHid.end(), 0.0f);
            matvecAddTransposed(_params.data() + lo.wOut, dx.data() + t * D,
                                dHid.data(), grads.data() + lo.wOut,
                                la.ffnHid.data() + t * F, D, F);
            for (size_t r = 0; r < F; ++r) {
                float g   = la.gatePre[t * F + r];
                float sig = sigmoidf(g);
                float silu = g * sig;
                float dsiluDg = sig * (1.0f + g * (1.0f - sig));
                dVal[r]  = dHid[r] * silu;
                dGate[r] = dHid[r] * la.valPre[t * F + r] * dsiluDg;
            }
            std::fill(dxn.begin(), dxn.end(), 0.0f);
            matvecAddTransposed(_params.data() + lo.wGate, dGate.data(),
                                dxn.data(), grads.data() + lo.wGate,
                                la.xn2.data() + t * D, F, D);
            matvecAddTransposed(_params.data() + lo.wVal, dVal.data(),
                                dxn.data(), grads.data() + lo.wVal,
                                la.xn2.data() + t * D, F, D);
            rmsNormBackward(la.xMid.data() + t * D, _params.data() + lo.norm2, la.invRms2[t],
                            dxn.data(), dxMid.data() + t * D, grads.data() + lo.norm2, D);
        }

        // 2. Backprop Multi-Head Attention + RoPE + residual
        std::vector<float> dxIn = dxMid; // residual pass-through
        std::vector<float> dAttnOut(T * D, 0.0f);
        for (size_t t = 0; t < T; ++t) {
            matvecAddTransposed(_params.data() + lo.wo, dxMid.data() + t * D,
                                dAttnOut.data() + t * D, grads.data() + lo.wo,
                                la.attnOut.data() + t * D, D, D);
        }

        std::vector<float> dQ(T * D, 0.0f), dK(T * D, 0.0f), dV(T * D, 0.0f);
        std::vector<float> dP(T);
        for (uint32_t h = 0; h < _cfg.numHeads; ++h) {
            const size_t hOff = static_cast<size_t>(h) * _headDim;
            for (size_t t = 0; t < T; ++t) {
                const float* pRow = la.probs.data() + (static_cast<size_t>(h) * T + t) * T;
                const float* dOh  = dAttnOut.data() + t * D + hOff;
                float dotPdP = 0.0f;
                for (size_t j = 0; j <= t; ++j) {
                    const float p  = pRow[j];
                    const float* vh = la.Vmat.data() + j * D + hOff;
                    float* dVh      = dV.data() + j * D + hOff;
                    float dpj = 0.0f;
                    for (size_t d = 0; d < _headDim; ++d) {
                        dpj    += dOh[d] * vh[d];
                        dVh[d] += p * dOh[d];
                    }
                    dP[j]   = dpj;
                    dotPdP += p * dpj;
                }
                const float* qh = la.Q.data() + t * D + hOff;
                float* dQh      = dQ.data() + t * D + hOff;
                for (size_t j = 0; j <= t; ++j) {
                    float dS = pRow[j] * (dP[j] - dotPdP) * invSqrtHd;
                    const float* kh = la.K.data() + j * D + hOff;
                    float* dKh      = dK.data() + j * D + hOff;
                    for (size_t d = 0; d < _headDim; ++d) {
                        dQh[d] += dS * kh[d];
                        dKh[d] += dS * qh[d];
                    }
                }
            }
        }

        for (size_t t = 0; t < T; ++t) {
            applyRopeTranspose(dQ.data() + t * D, t);
            applyRopeTranspose(dK.data() + t * D, t);
            std::fill(dxn.begin(), dxn.end(), 0.0f);
            matvecAddTransposed(_params.data() + lo.wq, dQ.data() + t * D,
                                dxn.data(), grads.data() + lo.wq, la.xn1.data() + t * D, D, D);
            matvecAddTransposed(_params.data() + lo.wk, dK.data() + t * D,
                                dxn.data(), grads.data() + lo.wk, la.xn1.data() + t * D, D, D);
            matvecAddTransposed(_params.data() + lo.wv, dV.data() + t * D,
                                dxn.data(), grads.data() + lo.wv, la.xn1.data() + t * D, D, D);
            rmsNormBackward(la.xIn.data() + t * D, _params.data() + lo.norm1, la.invRms1[t],
                            dxn.data(), dxIn.data() + t * D, grads.data() + lo.norm1, D);
        }
        dx.swap(dxIn);
    }

    // Backprop into token embedding table
    for (size_t t = 0; t < T; ++t) {
        uint32_t tok = (tokens[t] < V) ? tokens[t] : 0u;
        float* dEmb = grads.data() + _tokEmbOff + static_cast<size_t>(tok) * D;
        for (size_t d = 0; d < D; ++d) dEmb[d] += dx[t * D + d];
    }

    // --- GLOBAL GRADIENT NORM CLIPPING + ADAMW UPDATE ---
    double gNormSq = 0.0;
    for (float g : grads) gNormSq += static_cast<double>(g) * static_cast<double>(g);
    float clipScale = 1.0f;
    if (gNormSq > 1.0) clipScale = static_cast<float>(1.0 / std::sqrt(gNormSq));

    ++_adamStep;
    const float beta1 = 0.9f, beta2 = 0.999f, eps = 1e-8f;
    const float bc1   = 1.0f - std::pow(beta1, static_cast<float>(_adamStep));
    const float bc2   = 1.0f - std::pow(beta2, static_cast<float>(_adamStep));
    const float stepSize = lr / bc1;
    const float invSqrtBc2 = 1.0f / std::sqrt(bc2);

    for (size_t i = 0; i < _params.size(); ++i) {
        float g = grads[i] * clipScale;
        _adamM[i] = beta1 * _adamM[i] + (1.0f - beta1) * g;
        _adamV[i] = beta2 * _adamV[i] + (1.0f - beta2) * g * g;
        float denom = std::sqrt(_adamV[i]) * invSqrtBc2 + eps;
        _params[i] -= lr * weightDecay * _params[i] + stepSize * (_adamM[i] / denom);
    }

    return totalLoss / static_cast<double>(lossCount);
}

double TinyCortexNN::trainPair(const std::string& worldSummary,
                               const std::vector<std::string>& scope,
                               const std::string& userText,
                               const std::string& targetReply,
                               size_t epochs,
                               float  lr) {
    auto prompt = ScopedTokenizer::encodeScopedPrompt(worldSummary, scope, userText);
    auto full   = ScopedTokenizer::encodeTrainingPair(worldSummary, scope, userText, targetReply);
    // Predict assistant tokens starting right after the prompt's final token
    size_t lossStart = (prompt.size() > 0u) ? (prompt.size() - 1u) : 0u;
    double lastLoss  = 0.0;
    for (size_t ep = 0; ep < epochs; ++ep) {
        lastLoss = trainStep(full, lossStart, lr);
    }
    return lastLoss;
}

double TinyCortexNN::trainPairWithReplay(const std::string& worldSummary,
                                         const std::vector<std::string>& scope,
                                         const std::string& userText,
                                         const std::string& targetReply,
                                         size_t epochs,
                                         float  lr) {
    auto prompt = ScopedTokenizer::encodeScopedPrompt(worldSummary, scope, userText);
    auto full   = ScopedTokenizer::encodeTrainingPair(worldSummary, scope, userText, targetReply);
    size_t lossStart = (prompt.size() > 0u) ? (prompt.size() - 1u) : 0u;

    // Replace existing sample if same prompt prefix, else append (cap at 64 samples)
    bool replaced = false;
    for (auto& ex : _replay) {
        if (ex.lossStart == lossStart && ex.tokens.size() >= prompt.size() &&
            std::equal(prompt.begin(), prompt.end(), ex.tokens.begin())) {
            ex.tokens = full;
            replaced  = true;
            break;
        }
    }
    if (!replaced) {
        if (_replay.size() >= 64u) _replay.erase(_replay.begin());
        _replay.push_back(ReplaySample{std::move(full), lossStart});
    }

    double meanLoss = 0.0;
    for (size_t ep = 0; ep < epochs; ++ep) {
        double epLoss = 0.0;
        for (const auto& ex : _replay) {
            epLoss += trainStep(ex.tokens, ex.lossStart, lr);
        }
        meanLoss = epLoss / static_cast<double>(_replay.size());
    }
    return meanLoss;
}

// =========================================================================
// 5. Flat Binary Checkpoint Persistence ("COG0TNN1", < 1 ms load)
// =========================================================================

bool TinyCortexNN::saveCheckpoint(const std::string& path) const {
    std::ofstream fs(path, std::ios::binary);
    if (!fs.is_open()) return false;

    const char magic[8] = {'C','O','G','0','T','N','N','1'};
    fs.write(magic, 8);
    uint32_t hdr[6] = {
        _cfg.vocabSize, _cfg.dim, _cfg.numLayers,
        _cfg.numHeads, _cfg.ffnDim, _cfg.maxSeqLen
    };
    fs.write(reinterpret_cast<const char*>(hdr), sizeof(hdr));
    uint64_t paramN = static_cast<uint64_t>(_params.size());
    fs.write(reinterpret_cast<const char*>(&paramN), sizeof(paramN));
    fs.write(reinterpret_cast<const char*>(_params.data()),
             static_cast<std::streamsize>(_params.size() * sizeof(float)));
    return fs.good();
}

bool TinyCortexNN::loadCheckpoint(const std::string& path) {
    std::ifstream fs(path, std::ios::binary);
    if (!fs.is_open()) return false;

    char magic[8] = {};
    fs.read(magic, 8);
    if (!fs.good() || std::memcmp(magic, "COG0TNN1", 8) != 0) return false;

    uint32_t hdr[6] = {};
    fs.read(reinterpret_cast<char*>(hdr), sizeof(hdr));
    uint64_t paramN = 0ULL;
    fs.read(reinterpret_cast<char*>(&paramN), sizeof(paramN));
    if (!fs.good()) return false;

    TinyCortexConfig nextCfg;
    nextCfg.vocabSize = hdr[0];
    nextCfg.dim       = hdr[1];
    nextCfg.numLayers = hdr[2];
    nextCfg.numHeads  = hdr[3];
    nextCfg.ffnDim    = hdr[4];
    nextCfg.maxSeqLen = hdr[5];

    _cfg     = nextCfg;
    _headDim = (_cfg.numHeads > 0u) ? (_cfg.dim / _cfg.numHeads) : _cfg.dim;
    buildLayoutAndInit();
    initRopeTables();

    if (paramN != static_cast<uint64_t>(_params.size())) return false;
    fs.read(reinterpret_cast<char*>(_params.data()),
            static_cast<std::streamsize>(_params.size() * sizeof(float)));
    return fs.good();
}

} // namespace cog0
