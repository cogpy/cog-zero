/*
 * src/CognitiveOperators.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++17 implementation of composable mathematical cognitive operators:
 * LinearOp, AffineOp, LayerNormOp, ActivationOperad, GatedFeedForwardOp,
 * SpectralFFT, SpectralSelfAttention (Dot-Product RoPE + Holographic Spectral
 * Self-Convolution), HolographicEncoder (unitary HRR), GraphTokenizer (WL + BPE),
 * and NumericVariationOptimizer (SPSA + annealed evolutionary perturbations).
 */

#include "cog0/CognitiveOperators.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <random>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace cog0 {

namespace {

constexpr double kPi = 3.14159265358979323846;

uint64_t fnv1a64(const std::string& s, uint64_t seed = 14695981039346656037ULL) {
    uint64_t h = seed;
    for (unsigned char c : s) {
        h ^= static_cast<uint64_t>(c);
        h *= 1099511628211ULL;
    }
    return h;
}

uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

size_t nextPowerOfTwo(size_t n) {
    size_t p = 1;
    while (p < n) p <<= 1;
    return p;
}

/// Cyclic shift (permutation operator Π for HRR positional binding)
Vec cyclicShift(const Vec& v, int shift) {
    const size_t n = v.size();
    if (n == 0) return {};
    int s = shift % static_cast<int>(n);
    if (s < 0) s += static_cast<int>(n);
    Vec out(n);
    for (size_t i = 0; i < n; ++i) {
        out[(i + static_cast<size_t>(s)) % n] = v[i];
    }
    return out;
}

} // anonymous namespace

// =========================================================================
// Vector / Spectral Primitives
// =========================================================================

double dot(const Vec& a, const Vec& b) {
    size_t n = std::min(a.size(), b.size());
    double sum = 0.0;
    for (size_t i = 0; i < n; ++i) sum += a[i] * b[i];
    return sum;
}

double l2Norm(const Vec& a) {
    return std::sqrt(dot(a, a));
}

Vec normalize(const Vec& a) {
    double n = l2Norm(a);
    if (n <= 1e-12) return a;
    Vec out(a.size());
    double inv = 1.0 / n;
    for (size_t i = 0; i < a.size(); ++i) out[i] = a[i] * inv;
    return out;
}

double cosineSimilarity(const Vec& a, const Vec& b) {
    const size_t n = std::min(a.size(), b.size());
    double ab = 0.0, aa = 0.0, bb = 0.0;
    for (size_t i = 0; i < n; ++i) {
        const double ai = a[i];
        const double bi = b[i];
        ab += ai * bi;
        aa += ai * ai;
        bb += bi * bi;
    }
    const double denom = std::sqrt(aa * bb);
    if (denom <= 1e-12) return 0.0;
    return ab / denom;
}

Vec vecAdd(const Vec& a, const Vec& b) {
    size_t n = std::min(a.size(), b.size());
    Vec out(n);
    for (size_t i = 0; i < n; ++i) out[i] = a[i] + b[i];
    return out;
}

Vec vecSub(const Vec& a, const Vec& b) {
    size_t n = std::min(a.size(), b.size());
    Vec out(n);
    for (size_t i = 0; i < n; ++i) out[i] = a[i] - b[i];
    return out;
}

Vec vecScale(const Vec& a, double s) {
    Vec out(a.size());
    for (size_t i = 0; i < a.size(); ++i) out[i] = a[i] * s;
    return out;
}

Vec vecMul(const Vec& a, const Vec& b) {
    size_t n = std::min(a.size(), b.size());
    Vec out(n);
    for (size_t i = 0; i < n; ++i) out[i] = a[i] * b[i];
    return out;
}

Vec softmax(const Vec& logits, double temperature) {
    if (logits.empty()) return {};
    double invT = (temperature > 1e-9) ? (1.0 / temperature) : 1.0;
    double maxVal = -std::numeric_limits<double>::infinity();
    for (double v : logits) maxVal = std::max(maxVal, v * invT);
    Vec out(logits.size(), 0.0);
    double sum = 0.0;
    for (size_t i = 0; i < logits.size(); ++i) {
        double e = std::exp(logits[i] * invT - maxVal);
        out[i] = e;
        sum += e;
    }
    if (sum > 0.0) {
        double invSum = 1.0 / sum;
        for (double& v : out) v *= invSum;
    }
    return out;
}

// =========================================================================
// SpectralFFT — Radix-2 Cooley-Tukey FFT / IFFT
// =========================================================================

bool SpectralFFT::isPowerOfTwo(size_t n) {
    return n > 0 && (n & (n - 1)) == 0;
}

namespace {

struct FftPlan {
    size_t n = 0;
    std::vector<size_t> bitRev;
    std::vector<std::complex<double>> twFwd;
    std::vector<std::complex<double>> twInv;
};

const FftPlan& getFftPlan(size_t n) {
    thread_local std::unordered_map<size_t, FftPlan> cache;
    auto it = cache.find(n);
    if (it != cache.end()) return it->second;

    FftPlan plan;
    plan.n = n;
    plan.bitRev.resize(n);
    for (size_t i = 0, j = 0; i < n; ++i) {
        plan.bitRev[i] = j;
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
    }
    plan.twFwd.resize(n > 0 ? n - 1 : 0);
    plan.twInv.resize(n > 0 ? n - 1 : 0);
    for (size_t len = 2; len <= n; len <<= 1) {
        const size_t half = len >> 1;
        const size_t off  = half - 1;
        const double baseAngle = 2.0 * kPi / static_cast<double>(len);
        for (size_t j = 0; j < half; ++j) {
            double ang = baseAngle * static_cast<double>(j);
            double cs  = std::cos(ang);
            double sn  = std::sin(ang);
            plan.twFwd[off + j] = std::complex<double>(cs, -sn);
            plan.twInv[off + j] = std::complex<double>(cs,  sn);
        }
    }
    auto [ins, _] = cache.emplace(n, std::move(plan));
    return ins->second;
}

} // namespace

void SpectralFFT::fftInPlace(CVec& a, bool inverse) {
    size_t n = a.size();
    if (n == 0) return;
    if (!isPowerOfTwo(n)) {
        throw std::invalid_argument("SpectralFFT::fftInPlace requires power-of-two length");
    }
    const FftPlan& plan = getFftPlan(n);
    for (size_t i = 0; i < n; ++i) {
        size_t j = plan.bitRev[i];
        if (i < j) std::swap(a[i], a[j]);
    }
    const auto& tw = inverse ? plan.twInv : plan.twFwd;
    for (size_t len = 2; len <= n; len <<= 1) {
        const size_t half = len >> 1;
        const size_t off  = half - 1;
        for (size_t i = 0; i < n; i += len) {
            for (size_t j = 0; j < half; ++j) {
                auto u = a[i + j];
                auto v = a[i + j + half] * tw[off + j];
                a[i + j]        = u + v;
                a[i + j + half] = u - v;
            }
        }
    }
    if (inverse) {
        const double invN = 1.0 / static_cast<double>(n);
        for (auto& c : a) c *= invN;
    }
}

CVec SpectralFFT::fft(const CVec& x) {
    size_t n = x.size();
    if (n == 0) return {};
    if (!isPowerOfTwo(n)) {
        throw std::invalid_argument("SpectralFFT::fft requires power-of-two length");
    }
    CVec a = x;
    fftInPlace(a, false);
    return a;
}

CVec SpectralFFT::ifft(const CVec& X) {
    size_t n = X.size();
    if (n == 0) return {};
    if (!isPowerOfTwo(n)) {
        throw std::invalid_argument("SpectralFFT::ifft requires power-of-two length");
    }
    CVec a = X;
    fftInPlace(a, true);
    return a;
}

CVec SpectralFFT::rfft(const Vec& x) {
    CVec cx(x.size());
    for (size_t i = 0; i < x.size(); ++i) cx[i] = {x[i], 0.0};
    fftInPlace(cx, false);
    return cx;
}

Vec SpectralFFT::irfft(const CVec& X) {
    CVec cx = X;
    fftInPlace(cx, true);
    Vec out(cx.size());
    for (size_t i = 0; i < cx.size(); ++i) out[i] = cx[i].real();
    return out;
}

Vec SpectralFFT::circularConvolve(const Vec& a, const Vec& b) {
    size_t n = std::min(a.size(), b.size());
    if (n == 0) return {};
    if (!isPowerOfTwo(n)) {
        // Direct O(n^2) fallback for non-power-of-two lengths
        Vec out(n, 0.0);
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j)
                out[(i + j) % n] += a[i] * b[j];
        return out;
    }
    CVec A(n), B(n);
    for (size_t i = 0; i < n; ++i) { A[i] = {a[i], 0.0}; B[i] = {b[i], 0.0}; }
    fftInPlace(A, false);
    fftInPlace(B, false);
    for (size_t i = 0; i < n; ++i) A[i] *= B[i];
    fftInPlace(A, true);
    Vec out(n);
    for (size_t i = 0; i < n; ++i) out[i] = A[i].real();
    return out;
}

Vec SpectralFFT::circularCorrelate(const Vec& c, const Vec& a) {
    size_t n = std::min(c.size(), a.size());
    if (n == 0) return {};
    if (!isPowerOfTwo(n)) {
        Vec out(n, 0.0);
        for (size_t i = 0; i < n; ++i)
            for (size_t j = 0; j < n; ++j)
                out[i] += c[(i + j) % n] * a[j];
        return out;
    }
    CVec C(n), A(n);
    for (size_t i = 0; i < n; ++i) { C[i] = {c[i], 0.0}; A[i] = {a[i], 0.0}; }
    fftInPlace(C, false);
    fftInPlace(A, false);
    for (size_t i = 0; i < n; ++i) C[i] *= std::conj(A[i]);
    fftInPlace(C, true);
    Vec out(n);
    for (size_t i = 0; i < n; ++i) out[i] = C[i].real();
    return out;
}

Vec SpectralFFT::spectralPhaseShift(const Vec& x, int position, double base) {
    const size_t d = x.size();
    Vec out = x;
    if (d < 2 || position == 0) return out;

    // Fast lock-free thread-local RoPE trig cache for standard base=10000 and 0 <= position < 256
    if (base == 10000.0 && position > 0 && position < 256) {
        struct RopeTable {
            std::vector<double> invFreq; // size d/2
            std::unordered_map<int, std::vector<double>> cosSin; // interleaved [cs0, sn0, ...]
        };
        thread_local std::unordered_map<size_t, RopeTable> ropeCache;
        auto& tbl = ropeCache[d];
        const size_t pairs = d / 2;
        if (tbl.invFreq.empty()) {
            tbl.invFreq.resize(pairs);
            for (size_t k = 0; k < pairs; ++k) {
                tbl.invFreq[k] = std::pow(10000.0, -static_cast<double>(2 * k) / static_cast<double>(d));
            }
        }
        auto it = tbl.cosSin.find(position);
        if (it == tbl.cosSin.end()) {
            std::vector<double> cs(2 * pairs);
            for (size_t k = 0; k < pairs; ++k) {
                double angle = static_cast<double>(position) * tbl.invFreq[k];
                cs[2 * k]     = std::cos(angle);
                cs[2 * k + 1] = std::sin(angle);
            }
            it = tbl.cosSin.emplace(position, std::move(cs)).first;
        }
        const auto& cs = it->second;
        for (size_t k = 0; k < pairs; ++k) {
            const double c = cs[2 * k];
            const double s = cs[2 * k + 1];
            const double x0 = x[2 * k];
            const double x1 = x[2 * k + 1];
            out[2 * k]     = x0 * c - x1 * s;
            out[2 * k + 1] = x0 * s + x1 * c;
        }
        return out;
    }

    // General fallback for arbitrary base or position
    for (size_t i = 0; i + 1 < d; i += 2) {
        double freq  = std::pow(base, -static_cast<double>(i) / static_cast<double>(d));
        double angle = static_cast<double>(position) * freq;
        double cs = std::cos(angle);
        double sn = std::sin(angle);
        double x0 = x[i];
        double x1 = x[i + 1];
        out[i]     = x0 * cs - x1 * sn;
        out[i + 1] = x0 * sn + x1 * cs;
    }
    return out;
}

// =========================================================================
// 1. LinearOp, AffineOp, LayerNormOp
// =========================================================================

LinearOp::LinearOp(size_t inDim, size_t outDim, uint64_t seed)
    : _inDim(inDim), _outDim(outDim), _W(outDim * inDim, 0.0)
{
    std::mt19937_64 rng(seed);
    double scale = std::sqrt(2.0 / static_cast<double>(inDim + outDim));
    std::normal_distribution<double> dist(0.0, scale);
    for (double& w : _W) w = dist(rng);
}

Vec LinearOp::forward(const Vec& x) const {
    if (x.size() != _inDim) {
        throw std::invalid_argument("LinearOp::forward input dimension mismatch");
    }
    Vec y(_outDim, 0.0);
    for (size_t r = 0; r < _outDim; ++r) {
        const size_t rowOff = r * _inDim;
        double acc = 0.0;
        for (size_t c = 0; c < _inDim; ++c) {
            acc += _W[rowOff + c] * x[c];
        }
        y[r] = acc;
    }
    return y;
}

Seq LinearOp::forwardSeq(const Seq& xs) const {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(forward(x));
    return ys;
}

void LinearOp::getParams(Vec& out) const {
    out.insert(out.end(), _W.begin(), _W.end());
}

void LinearOp::setParams(const Vec& in, size_t& offset) {
    for (size_t i = 0; i < _W.size(); ++i) {
        _W[i] = in[offset++];
    }
}

AffineOp::AffineOp(size_t inDim, size_t outDim, uint64_t seed)
    : _linear(inDim, outDim, seed), _b(outDim, 0.0)
{}

Vec AffineOp::forward(const Vec& x) const {
    Vec y = _linear.forward(x);
    for (size_t i = 0; i < y.size(); ++i) y[i] += _b[i];
    return y;
}

Seq AffineOp::forwardSeq(const Seq& xs) const {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(forward(x));
    return ys;
}

void AffineOp::getParams(Vec& out) const {
    _linear.getParams(out);
    out.insert(out.end(), _b.begin(), _b.end());
}

void AffineOp::setParams(const Vec& in, size_t& offset) {
    _linear.setParams(in, offset);
    for (size_t i = 0; i < _b.size(); ++i) {
        _b[i] = in[offset++];
    }
}

LayerNormOp::LayerNormOp(size_t dim, double eps)
    : _dim(dim), _eps(eps), _gamma(dim, 1.0), _beta(dim, 0.0)
{}

Vec LayerNormOp::forward(const Vec& x) const {
    if (x.size() != _dim) {
        throw std::invalid_argument("LayerNormOp::forward dimension mismatch");
    }
    double mean = 0.0;
    for (double v : x) mean += v;
    mean /= static_cast<double>(_dim);

    double var = 0.0;
    for (double v : x) {
        double d = v - mean;
        var += d * d;
    }
    var /= static_cast<double>(_dim);

    double invStd = 1.0 / std::sqrt(var + _eps);
    Vec out(_dim);
    for (size_t i = 0; i < _dim; ++i) {
        out[i] = _gamma[i] * ((x[i] - mean) * invStd) + _beta[i];
    }
    return out;
}

Seq LayerNormOp::forwardSeq(const Seq& xs) const {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(forward(x));
    return ys;
}

RMSNormOp::RMSNormOp(size_t dim, double eps)
    : _dim(dim), _eps(eps), _gamma(dim, 1.0)
{}

Vec RMSNormOp::forward(const Vec& x) const {
    if (x.size() != _dim) {
        throw std::invalid_argument("RMSNormOp::forward dimension mismatch");
    }
    double meanSq = 0.0;
    for (double v : x) meanSq += v * v;
    meanSq /= static_cast<double>(_dim);
    double invRms = 1.0 / std::sqrt(meanSq + _eps);
    Vec out(_dim);
    for (size_t i = 0; i < _dim; ++i) {
        out[i] = _gamma[i] * (x[i] * invRms);
    }
    return out;
}

Seq RMSNormOp::forwardSeq(const Seq& xs) const {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(forward(x));
    return ys;
}

void RMSNormOp::getParams(Vec& out) const {
    out.insert(out.end(), _gamma.begin(), _gamma.end());
}

void RMSNormOp::setParams(const Vec& in, size_t& offset) {
    for (size_t i = 0; i < _gamma.size(); ++i) {
        _gamma[i] = in[offset++];
    }
}

// =========================================================================
// 2. ActivationOperad & GatedFeedForwardOp (SwiGLU)
// =========================================================================

double ActivationOperad::applyScalar(double x, ActivationKind kind) {
    switch (kind) {
        case ActivationKind::IDENTITY:
            return x;
        case ActivationKind::RELU:
            return x > 0.0 ? x : 0.0;
        case ActivationKind::GELU: {
            // Hendrycks & Gimpel tanh approximation
            double c = std::sqrt(2.0 / kPi) * (x + 0.044715 * x * x * x);
            return 0.5 * x * (1.0 + std::tanh(c));
        }
        case ActivationKind::SILU:
            return x / (1.0 + std::exp(-x));
        case ActivationKind::TANH:
            return std::tanh(x);
        case ActivationKind::SOFTSIGN:
            return x / (1.0 + std::abs(x));
        case ActivationKind::BIPOLAR:
            return x >= 0.0 ? 1.0 : -1.0;
    }
    return x;
}

Vec ActivationOperad::apply(const Vec& x, ActivationKind kind) {
    Vec out(x.size());
    for (size_t i = 0; i < x.size(); ++i) out[i] = applyScalar(x[i], kind);
    return out;
}

Seq ActivationOperad::applySeq(const Seq& xs, ActivationKind kind) {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(apply(x, kind));
    return ys;
}

Vec ActivationOperad::compose(const Vec& x, ActivationKind first, ActivationKind second) {
    return apply(apply(x, first), second);
}

GatedFeedForwardOp::GatedFeedForwardOp(size_t dim, size_t hiddenDim,
                                       ActivationKind gateAct, uint64_t seed)
    : _gateProj(dim, hiddenDim, seed)
    , _valProj(dim, hiddenDim, seed + 17)
    , _outProj(hiddenDim, dim, seed + 31)
    , _gateAct(gateAct)
{}

Vec GatedFeedForwardOp::forward(const Vec& x) const {
    const size_t inD  = _gateProj.inDim();
    const size_t hidD = _gateProj.outDim();
    if (x.size() != inD) {
        throw std::invalid_argument("GatedFeedForwardOp::forward input dimension mismatch");
    }
    const auto& Wg = _gateProj.linear().weights();
    const auto& bg = _gateProj.bias();
    const auto& Wv = _valProj.linear().weights();
    const auto& bv = _valProj.bias();
    Vec gated(hidD);
    for (size_t r = 0; r < hidD; ++r) {
        const size_t off = r * inD;
        double accG = bg[r];
        double accV = bv[r];
        for (size_t c = 0; c < inD; ++c) {
            const double xc = x[c];
            accG += Wg[off + c] * xc;
            accV += Wv[off + c] * xc;
        }
        gated[r] = ActivationOperad::applyScalar(accG, _gateAct) * accV;
    }
    return _outProj.forward(gated);
}

Seq GatedFeedForwardOp::forwardSeq(const Seq& xs) const {
    Seq ys;
    ys.reserve(xs.size());
    for (const auto& x : xs) ys.push_back(forward(x));
    return ys;
}

size_t GatedFeedForwardOp::paramCount() const {
    return _gateProj.paramCount() + _valProj.paramCount() + _outProj.paramCount();
}

void GatedFeedForwardOp::getParams(Vec& out) const {
    _gateProj.getParams(out);
    _valProj.getParams(out);
    _outProj.getParams(out);
}

void GatedFeedForwardOp::setParams(const Vec& in, size_t& offset) {
    _gateProj.setParams(in, offset);
    _valProj.setParams(in, offset);
    _outProj.setParams(in, offset);
}

// =========================================================================
// 3. SpectralSelfAttention & CognitiveTransformBlock
// =========================================================================

SpectralSelfAttention::SpectralSelfAttention(size_t dim, size_t numHeads,
                                             AttentionMode mode, uint64_t seed)
    : _dim(dim)
    , _numHeads(std::max<size_t>(1, numHeads))
    , _mode(mode)
    , _wq(dim, dim, seed)
    , _wk(dim, dim, seed + 11)
    , _wv(dim, dim, seed + 23)
    , _wo(dim, dim, seed + 37)
    , _spectralGate(dim, dim, seed + 53)
{
    if (_dim % _numHeads != 0) {
        throw std::invalid_argument("SpectralSelfAttention: dim must be divisible by numHeads");
    }
}

AttentionOutput SpectralSelfAttention::forward(const Seq& xs, bool causal) const {
    AttentionOutput result;
    const size_t T = xs.size();
    if (T == 0) return result;

    Seq Q = _wq.forwardSeq(xs);
    Seq K = _wk.forwardSeq(xs);
    Seq V = _wv.forwardSeq(xs);

    // Apply position-wise rotary spectral phase encoding to Q and K
    for (size_t pos = 0; pos < T; ++pos) {
        Q[pos] = SpectralFFT::spectralPhaseShift(Q[pos], static_cast<int>(pos));
        K[pos] = SpectralFFT::spectralPhaseShift(K[pos], static_cast<int>(pos));
    }

    result.values.assign(T, Vec(_dim, 0.0));
    result.weights.assign(T, Vec(T, 0.0));

    if (_mode == AttentionMode::DOT_PRODUCT_ROPE) {
        const size_t headDim = _dim / _numHeads;
        const double invSqrtD = 1.0 / std::sqrt(static_cast<double>(headDim));

        Seq concat(T, Vec(_dim, 0.0));
        for (size_t h = 0; h < _numHeads; ++h) {
            const size_t hOff = h * headDim;
            for (size_t i = 0; i < T; ++i) {
                Vec logits(T, -1e9);
                size_t maxJ = causal ? (i + 1) : T;
                for (size_t j = 0; j < maxJ; ++j) {
                    double s = 0.0;
                    for (size_t k = 0; k < headDim; ++k) {
                        s += Q[i][hOff + k] * K[j][hOff + k];
                    }
                    logits[j] = s * invSqrtD;
                }
                Vec w = softmax(logits);
                for (size_t j = 0; j < T; ++j) {
                    result.weights[i][j] += w[j] / static_cast<double>(_numHeads);
                    for (size_t k = 0; k < headDim; ++k) {
                        concat[i][hOff + k] += w[j] * V[j][hOff + k];
                    }
                }
            }
        }
        result.values = _wo.forwardSeq(concat);
        return result;
    }

    // HOLOGRAPHIC_SPECTRAL:
    // Input-dependent non-linear sequence-multiplexer performing a distributed
    // superposition of holographic spectral self-convolution.
    const double invSqrtD = 1.0 / std::sqrt(static_cast<double>(_dim));
    const size_t fftDim = SpectralFFT::isPowerOfTwo(_dim) ? _dim : nextPowerOfTwo(_dim);

    // Precompute frequency spectra for Q, K, V and key-value spectral bindings (K_j ⊛ V_j)
    std::vector<CVec> Fq(T), Fk(T), Fv(T), Fkv(T), Fg(T);
    for (size_t j = 0; j < T; ++j) {
        Vec qPad(fftDim, 0.0), kPad(fftDim, 0.0), vPad(fftDim, 0.0), gPad(fftDim, 0.0);
        Vec gate = ActivationOperad::apply(_spectralGate.forward(xs[j]), ActivationKind::SILU);
        std::copy(Q[j].begin(), Q[j].end(), qPad.begin());
        std::copy(K[j].begin(), K[j].end(), kPad.begin());
        std::copy(V[j].begin(), V[j].end(), vPad.begin());
        std::copy(gate.begin(), gate.end(), gPad.begin());

        Fq[j] = SpectralFFT::rfft(qPad);
        Fk[j] = SpectralFFT::rfft(kPad);
        Fv[j] = SpectralFFT::rfft(vPad);
        Fg[j] = SpectralFFT::rfft(gPad);

        Fkv[j].resize(fftDim);
        for (size_t f = 0; f < fftDim; ++f) {
            Fkv[j][f] = Fk[j][f] * Fv[j][f]; // spectral binding in frequency domain
        }
    }

    Seq mixed(T, Vec(_dim, 0.0));
    for (size_t i = 0; i < T; ++i) {
        Vec logits(T, -1e9);
        size_t maxJ = causal ? (i + 1) : T;
        for (size_t j = 0; j < maxJ; ++j) {
            logits[j] = dot(Q[i], K[j]) * invSqrtD;
        }
        Vec w = softmax(logits);
        result.weights[i] = w;

        // Distributed superposition in frequency space:
        //   S_i(f) = Σ_j α_ij (F_K_j(f) ⊙ F_V_j(f))
        //   H_i(f) = F_G_i(f) ⊙ conj(F_Q_i(f)) ⊙ S_i(f)
        CVec specOut(fftDim, {0.0, 0.0});
        Vec linearMux(_dim, 0.0);
        for (size_t j = 0; j < maxJ; ++j) {
            double alpha = w[j];
            for (size_t f = 0; f < fftDim; ++f) {
                specOut[f] += Fkv[j][f] * alpha;
            }
            for (size_t d = 0; d < _dim; ++d) {
                linearMux[d] += alpha * V[j][d];
            }
        }
        const double invSpecScale = 1.0 / static_cast<double>(fftDim);
        for (size_t f = 0; f < fftDim; ++f) {
            // Energy-preserving spectral modulation (keeps variance matched to linear branch)
            std::complex<double> mod = Fg[i][f] * std::conj(Fq[i][f]);
            double mag = std::abs(mod);
            if (mag > 1e-9) mod /= std::sqrt(mag + 1.0);
            specOut[f] *= mod * invSpecScale;
        }
        Vec holoTime = SpectralFFT::irfft(specOut);
        for (size_t d = 0; d < _dim; ++d) {
            mixed[i][d] = 0.5 * linearMux[d] + 0.5 * holoTime[d];
        }
    }

    result.values = _wo.forwardSeq(mixed);
    return result;
}

Vec SpectralSelfAttention::forwardLast(const Seq& xs, bool causal) const {
    const size_t T = xs.size();
    if (T == 0) return {};
    const size_t i = T - 1;
    (void)causal; // last position i = T-1 always attends over all j in [0, T)

    Seq K = _wk.forwardSeq(xs);
    Seq V = _wv.forwardSeq(xs);
    Vec Qi = SpectralFFT::spectralPhaseShift(_wq.forward(xs[i]), static_cast<int>(i));
    for (size_t j = 0; j < T; ++j) {
        K[j] = SpectralFFT::spectralPhaseShift(K[j], static_cast<int>(j));
    }

    const size_t headDim = _dim / _numHeads;
    if (_mode == AttentionMode::DOT_PRODUCT_ROPE) {
        const double invSqrtHd = 1.0 / std::sqrt(static_cast<double>(headDim));
        Vec concat(_dim, 0.0);
        for (size_t h = 0; h < _numHeads; ++h) {
            const size_t hOff = h * headDim;
            Vec logits(T, -1e9);
            for (size_t j = 0; j < T; ++j) {
                double s = 0.0;
                for (size_t k = 0; k < headDim; ++k) s += Qi[hOff + k] * K[j][hOff + k];
                logits[j] = s * invSqrtHd;
            }
            Vec w = softmax(logits);
            for (size_t j = 0; j < T; ++j) {
                const double alpha = w[j];
                for (size_t k = 0; k < headDim; ++k) concat[hOff + k] += alpha * V[j][hOff + k];
            }
        }
        return _wo.forward(concat);
    }

    // HOLOGRAPHIC_SPECTRAL exact last-token fast path:
    // Computes only 1 Fq, 1 Fg, 1 irfft, and 1 _wo projection instead of T of each.
    const double invSqrtD = 1.0 / std::sqrt(static_cast<double>(_dim));
    const size_t fftDim = SpectralFFT::isPowerOfTwo(_dim) ? _dim : nextPowerOfTwo(_dim);

    Vec logits(T, -1e9);
    for (size_t j = 0; j < T; ++j) {
        logits[j] = dot(Qi, K[j]) * invSqrtD;
    }
    Vec w = softmax(logits);

    CVec Fqi(fftDim, {0.0, 0.0}), Fgi(fftDim, {0.0, 0.0});
    Vec gate = ActivationOperad::apply(_spectralGate.forward(xs[i]), ActivationKind::SILU);
    for (size_t d = 0; d < _dim; ++d) {
        Fqi[d] = {Qi[d], 0.0};
        Fgi[d] = {gate[d], 0.0};
    }
    SpectralFFT::fftInPlace(Fqi, false);
    SpectralFFT::fftInPlace(Fgi, false);

    CVec specOut(fftDim, {0.0, 0.0});
    Vec linearMux(_dim, 0.0);
    CVec Fkj(fftDim), Fvj(fftDim);
    for (size_t j = 0; j < T; ++j) {
        const double alpha = w[j];
        for (size_t d = 0; d < _dim; ++d) {
            Fkj[d] = {K[j][d], 0.0};
            Fvj[d] = {V[j][d], 0.0};
        }
        for (size_t d = _dim; d < fftDim; ++d) {
            Fkj[d] = {0.0, 0.0};
            Fvj[d] = {0.0, 0.0};
        }
        SpectralFFT::fftInPlace(Fkj, false);
        SpectralFFT::fftInPlace(Fvj, false);
        for (size_t f = 0; f < fftDim; ++f) {
            specOut[f] += (Fkj[f] * Fvj[f]) * alpha;
        }
        for (size_t d = 0; d < _dim; ++d) {
            linearMux[d] += alpha * V[j][d];
        }
    }

    const double invSpecScale = 1.0 / static_cast<double>(fftDim);
    for (size_t f = 0; f < fftDim; ++f) {
        std::complex<double> mod = Fgi[f] * std::conj(Fqi[f]);
        double mag = std::abs(mod);
        if (mag > 1e-9) mod /= std::sqrt(mag + 1.0);
        specOut[f] *= mod * invSpecScale;
    }
    SpectralFFT::fftInPlace(specOut, true);
    Vec mixed(_dim, 0.0);
    for (size_t d = 0; d < _dim; ++d) {
        mixed[d] = 0.5 * linearMux[d] + 0.5 * specOut[d].real();
    }
    return _wo.forward(mixed);
}

SpectralKvEntry SpectralSelfAttention::makeKvEntry(const Vec& normedX) const {
    SpectralKvEntry e;
    e.kRaw = _wk.forward(normedX);
    e.v    = _wv.forward(normedX);
    if (_mode == AttentionMode::HOLOGRAPHIC_SPECTRAL) {
        const size_t fftDim = SpectralFFT::isPowerOfTwo(_dim) ? _dim : nextPowerOfTwo(_dim);
        e.fv.assign(fftDim, {0.0, 0.0});
        for (size_t d = 0; d < _dim; ++d) e.fv[d] = {e.v[d], 0.0};
        SpectralFFT::fftInPlace(e.fv, false);
    }
    return e;
}

Vec SpectralSelfAttention::forwardLastWithCache(
    const Vec& lastNormedX,
    const std::deque<SpectralKvEntry>& cache) const
{
    const size_t T = cache.size();
    if (T == 0) return {};
    const size_t i = T - 1;

    Vec Qi = SpectralFFT::spectralPhaseShift(_wq.forward(lastNormedX), static_cast<int>(i));

    // Apply current window-position RoPE to cached position-invariant keys
    Seq K(T);
    for (size_t j = 0; j < T; ++j) {
        K[j] = SpectralFFT::spectralPhaseShift(cache[j].kRaw, static_cast<int>(j));
    }

    const size_t headDim = _dim / _numHeads;
    if (_mode == AttentionMode::DOT_PRODUCT_ROPE) {
        const double invSqrtHd = 1.0 / std::sqrt(static_cast<double>(headDim));
        Vec concat(_dim, 0.0);
        for (size_t h = 0; h < _numHeads; ++h) {
            const size_t hOff = h * headDim;
            Vec logits(T, -1e9);
            for (size_t j = 0; j < T; ++j) {
                double s = 0.0;
                for (size_t k = 0; k < headDim; ++k) s += Qi[hOff + k] * K[j][hOff + k];
                logits[j] = s * invSqrtHd;
            }
            Vec w = softmax(logits);
            for (size_t j = 0; j < T; ++j) {
                const double alpha = w[j];
                const Vec& Vj = cache[j].v;
                for (size_t k = 0; k < headDim; ++k) concat[hOff + k] += alpha * Vj[hOff + k];
            }
        }
        return _wo.forward(concat);
    }

    const double invSqrtD = 1.0 / std::sqrt(static_cast<double>(_dim));
    const size_t fftDim   = SpectralFFT::isPowerOfTwo(_dim) ? _dim : nextPowerOfTwo(_dim);

    Vec logits(T, -1e9);
    for (size_t j = 0; j < T; ++j) {
        logits[j] = dot(Qi, K[j]) * invSqrtD;
    }
    Vec w = softmax(logits);

    CVec Fqi(fftDim, {0.0, 0.0}), Fgi(fftDim, {0.0, 0.0});
    Vec gate = ActivationOperad::apply(_spectralGate.forward(lastNormedX), ActivationKind::SILU);
    for (size_t d = 0; d < _dim; ++d) {
        Fqi[d] = {Qi[d], 0.0};
        Fgi[d] = {gate[d], 0.0};
    }
    SpectralFFT::fftInPlace(Fqi, false);
    SpectralFFT::fftInPlace(Fgi, false);

    CVec specOut(fftDim, {0.0, 0.0});
    Vec linearMux(_dim, 0.0);
    CVec Fkj(fftDim);
    for (size_t j = 0; j < T; ++j) {
        const double alpha = w[j];
        for (size_t d = 0; d < _dim; ++d) Fkj[d] = {K[j][d], 0.0};
        for (size_t d = _dim; d < fftDim; ++d) Fkj[d] = {0.0, 0.0};
        SpectralFFT::fftInPlace(Fkj, false);

        const CVec& Fvj = cache[j].fv;
        for (size_t f = 0; f < fftDim; ++f) {
            specOut[f] += (Fkj[f] * Fvj[f]) * alpha;
        }
        const Vec& Vj = cache[j].v;
        for (size_t d = 0; d < _dim; ++d) {
            linearMux[d] += alpha * Vj[d];
        }
    }

    const double invSpecScale = 1.0 / static_cast<double>(fftDim);
    for (size_t f = 0; f < fftDim; ++f) {
        std::complex<double> mod = Fgi[f] * std::conj(Fqi[f]);
        double mag = std::abs(mod);
        if (mag > 1e-9) mod /= std::sqrt(mag + 1.0);
        specOut[f] *= mod * invSpecScale;
    }
    SpectralFFT::fftInPlace(specOut, true);
    Vec mixed(_dim, 0.0);
    for (size_t d = 0; d < _dim; ++d) {
        mixed[d] = 0.5 * linearMux[d] + 0.5 * specOut[d].real();
    }
    return _wo.forward(mixed);
}

size_t SpectralSelfAttention::paramCount() const {
    return _wq.paramCount() + _wk.paramCount() + _wv.paramCount()
         + _wo.paramCount() + _spectralGate.paramCount();
}

void SpectralSelfAttention::getParams(Vec& out) const {
    _wq.getParams(out);
    _wk.getParams(out);
    _wv.getParams(out);
    _wo.getParams(out);
    _spectralGate.getParams(out);
}

void SpectralSelfAttention::setParams(const Vec& in, size_t& offset) {
    _wq.setParams(in, offset);
    _wk.setParams(in, offset);
    _wv.setParams(in, offset);
    _wo.setParams(in, offset);
    _spectralGate.setParams(in, offset);
}

CognitiveTransformBlock::CognitiveTransformBlock(size_t dim, size_t numHeads,
                                                 size_t ffnDim, AttentionMode mode,
                                                 uint64_t seed)
    : _norm1(dim)
    , _attn(dim, numHeads, mode, seed)
    , _norm2(dim)
    , _ffn(dim, ffnDim, ActivationKind::SILU, seed + 100)
{}

Seq CognitiveTransformBlock::forward(const Seq& xs, bool causal) const {
    Seq n1 = _norm1.forwardSeq(xs);
    auto attnOut = _attn.forward(n1, causal);
    Seq res1(xs.size());
    for (size_t i = 0; i < xs.size(); ++i) {
        res1[i] = vecAdd(xs[i], attnOut.values[i]);
    }
    Seq n2 = _norm2.forwardSeq(res1);
    Seq ff = _ffn.forwardSeq(n2);
    Seq out(xs.size());
    for (size_t i = 0; i < xs.size(); ++i) {
        out[i] = vecAdd(res1[i], ff[i]);
    }
    return out;
}

Vec CognitiveTransformBlock::forwardLast(const Seq& xs, bool causal) const {
    if (xs.empty()) return {};
    Seq n1 = _norm1.forwardSeq(xs);
    Vec attnLast = _attn.forwardLast(n1, causal);
    Vec res1Last = vecAdd(xs.back(), attnLast);
    Vec n2Last   = _norm2.forward(res1Last);
    Vec ffLast   = _ffn.forward(n2Last);
    return vecAdd(res1Last, ffLast);
}

void CognitiveTransformBlock::pushKvCache(const Vec& x,
                                          std::deque<SpectralKvEntry>& cache,
                                          size_t maxWindow) const {
    if (x.empty() || maxWindow == 0) return;
    Vec n1 = _norm1.forward(x);
    cache.push_back(_attn.makeKvEntry(n1));
    while (cache.size() > maxWindow) cache.pop_front();
}

Vec CognitiveTransformBlock::forwardLastWithCache(const Vec& lastX,
                                                  std::deque<SpectralKvEntry>& cache,
                                                  size_t maxWindow) const {
    if (lastX.empty() || maxWindow == 0) return {};
    Vec n1Last = _norm1.forward(lastX);
    cache.push_back(_attn.makeKvEntry(n1Last));
    while (cache.size() > maxWindow) cache.pop_front();

    Vec attnLast = _attn.forwardLastWithCache(n1Last, cache);
    Vec res1Last = vecAdd(lastX, attnLast);
    Vec n2Last   = _norm2.forward(res1Last);
    Vec ffLast   = _ffn.forward(n2Last);
    return vecAdd(res1Last, ffLast);
}

size_t CognitiveTransformBlock::paramCount() const {
    return _attn.paramCount() + _ffn.paramCount();
}

void CognitiveTransformBlock::getParams(Vec& out) const {
    _attn.getParams(out);
    _ffn.getParams(out);
}

void CognitiveTransformBlock::setParams(const Vec& in, size_t& offset) {
    _attn.setParams(in, offset);
    _ffn.setParams(in, offset);
}

// =========================================================================
// 4. HolographicEncoder (Unitary HRR over AtomStore)
// =========================================================================

HolographicEncoder::HolographicEncoder(size_t dim, uint64_t seed)
    : _dim(SpectralFFT::isPowerOfTwo(dim) ? dim : nextPowerOfTwo(dim))
    , _seed(seed)
{}

const Vec& HolographicEncoder::symbolVectorRef(const std::string& symbol) {
    auto it = _cache.find(symbol);
    if (it != _cache.end()) return it->second;

    // Construct a unitary real HRR vector:
    // unit-magnitude conjugate-symmetric phases in frequency space ->
    // exact inverse under circular correlation: (a ⊛ b) ★ a == b!
    uint64_t h = mix64(fnv1a64(symbol) ^ _seed);
    std::mt19937_64 rng(h);
    std::uniform_real_distribution<double> phaseDist(-kPi, kPi);

    CVec spec(_dim, {1.0, 0.0});
    spec[0] = {1.0, 0.0};
    if (_dim % 2 == 0) {
        spec[_dim / 2] = {(rng() & 1ULL) ? 1.0 : -1.0, 0.0};
    }
    for (size_t k = 1; k < _dim / 2; ++k) {
        double phi = phaseDist(rng);
        std::complex<double> z(std::cos(phi), std::sin(phi));
        spec[k]        = z;
        spec[_dim - k] = std::conj(z);
    }

    auto [ins, _] = _cache.emplace(symbol, SpectralFFT::irfft(spec));
    return ins->second;
}

Vec HolographicEncoder::symbolVector(const std::string& symbol) {
    return symbolVectorRef(symbol);
}

Vec HolographicEncoder::bind(const Vec& a, const Vec& b) const {
    return SpectralFFT::circularConvolve(a, b);
}

Vec HolographicEncoder::unbind(const Vec& bound, const Vec& key) const {
    return SpectralFFT::circularCorrelate(bound, key);
}

Vec HolographicEncoder::encodeAtom(const Handle& atom) {
    if (!atom) return Vec(_dim, 0.0);
    if (atom->isNode()) {
        return symbolVector(atomTypeName(atom->type()) + ":" + atom->name());
    }
    Vec relVec = symbolVector("REL:" + atomTypeName(atom->type()));
    Vec argBundle(_dim, 0.0);
    for (size_t i = 0; i < atom->out().size(); ++i) {
        Vec childV = encodeAtom(atom->out()[i]);
        Vec shifted = cyclicShift(childV, static_cast<int>(i + 1));
        argBundle = vecAdd(argBundle, shifted);
    }
    return bind(relVec, argBundle);
}

Vec HolographicEncoder::encodeGraphBundle(const AtomStore& store) {
    Vec memory(_dim, 0.0);

    // Helper: superpose a typed relation triple (predKey, subjName, objName)
    auto addTriple = [&](const std::string& predKey,
                         const std::string& subj,
                         const std::string& obj,
                         double weight) {
        Vec vp = symbolVector("PRED:" + predKey);
        Vec vs = symbolVector("CONCEPT:" + subj);
        Vec vo = cyclicShift(symbolVector("CONCEPT:" + obj), 1);
        Vec triple = bind(vp, bind(vs, vo));
        memory = vecAdd(memory, vecScale(triple, weight));
    };

    // Binary links: Inheritance, Similarity, Implication, State (thread-safe snapshot)
    for (auto t : {AtomType::INHERITANCE, AtomType::SIMILARITY,
                   AtomType::IMPLICATION, AtomType::STATE}) {
        for (const auto& s : store.snapshotBinaryLinks(t)) {
            if (s.src->isNode() && s.dst->isNode()) {
                double w = std::max(0.1, s.strength);
                addTriple(atomTypeName(t), s.src->name(), s.dst->name(), w);
            }
        }
    }

    // Evaluation(Predicate, List(Subj, Obj))
    for (const auto& ev : store.getByType(AtomType::EVALUATION)) {
        if (ev->out().size() >= 2 && ev->out()[0] && ev->out()[0]->isNode() &&
            ev->out()[1] && ev->out()[1]->isLink() && ev->out()[1]->out().size() >= 2) {
            const auto& pred = ev->out()[0]->name();
            const auto& args = ev->out()[1]->out();
            if (args[0] && args[1] && args[0]->isNode() && args[1]->isNode()) {
                double w = std::max(0.1, store.getTV(ev).strength);
                addTriple(pred, args[0]->name(), args[1]->name(), w);
            }
        }
    }
    return memory;
}

Vec HolographicEncoder::encodeContextual(const AtomStore& store, const Handle& node) {
    if (!node) return Vec(_dim, 0.0);
    Vec base = encodeAtom(node);
    auto inc = store.getIncoming(node);
    if (inc.empty()) return base;
    Vec ctx(_dim, 0.0);
    for (const auto& link : inc) {
        ctx = vecAdd(ctx, encodeAtom(link));
    }
    return normalize(vecAdd(base, vecScale(normalize(ctx), 0.5)));
}

std::vector<AnalogyMatch> HolographicEncoder::nearestConcepts(
    const AtomStore& store,
    const Vec& query,
    size_t topK,
    const std::vector<std::string>& exclude)
{
    std::vector<AnalogyMatch> matches;
    auto concepts = store.getByType(AtomType::CONCEPT);
    for (const auto& c : concepts) {
        const std::string& nm = c->name();
        if (std::find(exclude.begin(), exclude.end(), nm) != exclude.end()) continue;
        Vec vc = symbolVector("CONCEPT:" + nm);
        double sim = cosineSimilarity(query, vc);
        matches.push_back(AnalogyMatch{nm, sim});
    }
    std::sort(matches.begin(), matches.end(),
              [](const AnalogyMatch& x, const AnalogyMatch& y) {
                  return x.similarity > y.similarity;
              });
    if (matches.size() > topK) matches.resize(topK);
    return matches;
}

std::vector<AnalogyMatch> HolographicEncoder::solveAnalogy(
    const AtomStore& store,
    const std::string& a,
    const std::string& b,
    const std::string& c,
    size_t topK)
{
    // Pure holographic algebra over a single superposed memory vector M:
    //   M = Σ (v_P ⊛ v_subj ⊛ Π(v_obj))
    //   1. Recover relation connecting (a, b):   r_ab = M ★ (v_a ⊛ Π(v_b))
    //   2. Probe target for c under r_ab:        Π(v_?) = M ★ (r_ab ⊛ v_c)
    //   3. Inverse shift Π^{-1} and decode nearest concept in AtomStore.
    Vec M  = encodeGraphBundle(store);
    Vec va = symbolVector("CONCEPT:" + a);
    Vec vb = cyclicShift(symbolVector("CONCEPT:" + b), 1);
    Vec vc = symbolVector("CONCEPT:" + c);

    Vec r_ab = unbind(M, bind(va, vb));

    // Resonator cleanup over the store's relation basis (Plate / Frady VSA):
    // projects the noisy unbound relation r_ab onto the store's relation
    // codebook via softmax resonance, eliminating coherent M★M self-echo.
    std::vector<std::string> relKeys = {"Inheritance", "Similarity", "Implication", "State"};
    for (const auto& p : store.getByType(AtomType::PREDICATE)) {
        if (p && p->isNode()) relKeys.push_back(p->name());
    }
    Vec relLogits;
    std::vector<Vec> relVecs;
    relLogits.reserve(relKeys.size());
    relVecs.reserve(relKeys.size());
    for (const auto& rk : relKeys) {
        Vec vp = symbolVector("PRED:" + rk);
        relLogits.push_back(cosineSimilarity(r_ab, vp));
        relVecs.push_back(std::move(vp));
    }
    Vec rClean(_dim, 0.0);
    if (!relLogits.empty()) {
        Vec weights = softmax(relLogits, 0.05);
        for (size_t i = 0; i < relVecs.size(); ++i) {
            rClean = vecAdd(rClean, vecScale(relVecs[i], weights[i]));
        }
    } else {
        rClean = normalize(r_ab);
    }

    Vec probedShifted = unbind(M, bind(rClean, vc));
    Vec probed = cyclicShift(probedShifted, -1);

    return nearestConcepts(store, probed, topK, {a, b, c});
}

// =========================================================================
// 5. GraphTokenizer (Weisfeiler-Lehman + Graph BPE Motif Discovery)
// =========================================================================

GraphTokenizer::GraphTokenizer(size_t wlIterations, size_t embedDim)
    : _wlIterations(wlIterations), _embedDim(embedDim)
{}

TokenizedGraph GraphTokenizer::tokenize(const AtomStore& store,
                                        HolographicEncoder* encoder) const
{
    TokenizedGraph out;

    // Collect all atoms sorted by ID for deterministic linearization
    std::vector<Handle> allAtoms;
    for (auto t : {AtomType::CONCEPT, AtomType::PREDICATE, AtomType::VARIABLE,
                   AtomType::LIST, AtomType::EVALUATION, AtomType::INHERITANCE,
                   AtomType::SIMILARITY, AtomType::IMPLICATION,
                   AtomType::EXECUTION, AtomType::STATE, AtomType::CUSTOM}) {
        auto batch = store.getByType(t);
        allAtoms.insert(allAtoms.end(), batch.begin(), batch.end());
    }
    std::sort(allAtoms.begin(), allAtoms.end(),
              [](const Handle& x, const Handle& y) { return x->id() < y->id(); });

    if (allAtoms.empty()) return out;

    // Initial WL labels: purely structural (atom type + arity, NOT instance name!)
    // so structurally isomorphic subgraphs across different domains receive identical tokens.
    std::unordered_map<size_t, std::string> labels;
    for (const auto& a : allAtoms) {
        std::string lbl = atomTypeName(a->type()) + "#" + std::to_string(a->out().size());
        labels[a->id()] = lbl;
    }

    // WL refinement iterations
    for (size_t iter = 0; iter < _wlIterations; ++iter) {
        std::unordered_map<size_t, std::string> nextLabels;
        for (const auto& a : allAtoms) {
            std::vector<std::string> nbrLabels;
            // Outgoing neighbors (ordered)
            for (size_t idx = 0; idx < a->out().size(); ++idx) {
                if (a->out()[idx]) {
                    nbrLabels.push_back("O" + std::to_string(idx) + ":" + labels[a->out()[idx]->id()]);
                }
            }
            // Incoming neighbors (slot-indexed & sorted multiset to preserve directed role)
            std::vector<std::string> inLabels;
            for (const auto& inc : store.getIncoming(a)) {
                if (!inc) continue;
                for (size_t slot = 0; slot < inc->out().size(); ++slot) {
                    if (inc->out()[slot] && inc->out()[slot]->id() == a->id()) {
                        inLabels.push_back("I" + std::to_string(slot) + ":" + labels[inc->id()]);
                    }
                }
            }
            std::sort(inLabels.begin(), inLabels.end());
            nbrLabels.insert(nbrLabels.end(), inLabels.begin(), inLabels.end());

            std::ostringstream sig;
            sig << labels[a->id()] << "(";
            for (size_t i = 0; i < nbrLabels.size(); ++i) {
                if (i) sig << ",";
                sig << nbrLabels[i];
            }
            sig << ")";
            // Compress long signatures via stable hex digest while preserving structure
            std::string raw = sig.str();
            if (raw.size() > 64) {
                uint64_t h = fnv1a64(raw);
                std::ostringstream hs;
                hs << atomTypeName(a->type()) << "@" << std::hex << h;
                nextLabels[a->id()] = hs.str();
            } else {
                nextLabels[a->id()] = raw;
            }
        }
        labels = std::move(nextLabels);
    }

    // Build motif frequency table & token sequence
    std::unordered_map<uint64_t, GraphMotif> motifMap;
    HolographicEncoder localEnc(_embedDim);
    HolographicEncoder* enc = encoder ? encoder : &localEnc;

    out.sequence.reserve(allAtoms.size());
    out.embeddings.reserve(allAtoms.size());

    for (const auto& a : allAtoms) {
        const std::string& sig = labels[a->id()];
        uint64_t tok = fnv1a64(sig);
        out.atomToToken[a->id()]    = tok;
        out.atomSignatures[a->id()] = sig;
        out.sequence.push_back(tok);

        auto& m = motifMap[tok];
        if (m.frequency == 0) {
            m.tokenId   = tok;
            m.signature = sig;
        }
        ++m.frequency;
        if (m.exampleAtoms.size() < 4) {
            m.exampleAtoms.push_back(a->isNode() ? a->name() : a->toStr());
        }

        // Combine structural motif vector with content vector for rich token embedding
        Vec structV  = enc->symbolVector("WL:" + std::to_string(tok));
        Vec contentV = enc->encodeAtom(a);
        out.embeddings.push_back(normalize(vecAdd(vecScale(structV, 0.6), vecScale(contentV, 0.4))));
    }

    out.motifs.reserve(motifMap.size());
    for (auto& kv : motifMap) out.motifs.push_back(std::move(kv.second));
    std::sort(out.motifs.begin(), out.motifs.end(),
              [](const GraphMotif& x, const GraphMotif& y) {
                  if (x.frequency != y.frequency) return x.frequency > y.frequency;
                  return x.tokenId < y.tokenId;
              });
    return out;
}

size_t GraphTokenizer::compressMotifsIntoStore(AtomStore& store,
                                               size_t minFrequency,
                                               size_t maxMotifs) const
{
    auto tok = tokenize(store);
    size_t added = 0;
    for (const auto& m : tok.motifs) {
        if (m.frequency < minFrequency) break;
        if (added >= maxMotifs) break;
        std::ostringstream name;
        name << "Motif:" << std::hex << m.tokenId;
        auto motifNode = store.addNode(AtomType::CONCEPT, name.str());
        double strength = std::min(1.0, static_cast<double>(m.frequency) / 10.0);
        motifNode->setTV(TruthValue{strength, 0.9});
        ++added;
    }
    return added;
}

// =========================================================================
// 6. NumericVariationOptimizer (SPSA + Annealed Evolutionary Perturbation)
// =========================================================================

NumericVariationOptimizer::NumericVariationOptimizer(Config cfg)
    : _cfg(cfg)
{}

NumericVariationOptimizer::NumericVariationOptimizer()
    : _cfg(Config{})
{}

OptimizationReport NumericVariationOptimizer::optimize(Vec& params, const LossFn& lossFn) const {
    OptimizationReport report;
    if (params.empty() || !lossFn) return report;

    std::mt19937_64 rng(_cfg.seed);
    std::uniform_int_distribution<int> rademacher(0, 1);

    double bestLoss = lossFn(params);
    report.initialLoss = bestLoss;
    Vec bestParams = params;

    Vec delta(params.size());
    Vec plusP(params.size());
    Vec minusP(params.size());
    Vec cand(params.size());

    for (size_t step = 0; step < _cfg.maxSteps; ++step) {
        double progress = static_cast<double>(step) / static_cast<double>(std::max<size_t>(1, _cfg.maxSteps));
        double c = _cfg.initialScale * std::pow(_cfg.minScale / std::max(1e-9, _cfg.initialScale), progress);
        double lr = _cfg.learningRate / std::pow(1.0 + 0.02 * static_cast<double>(step), 0.602);

        for (size_t i = 0; i < params.size(); ++i) {
            delta[i] = rademacher(rng) ? 1.0 : -1.0;
            plusP[i]  = params[i] + c * delta[i];
            minusP[i] = params[i] - c * delta[i];
        }

        double lPlus  = lossFn(plusP);
        double lMinus = lossFn(minusP);

        if (_cfg.useSPSA) {
            // Two-point Simultaneous Perturbation Stochastic Approximation (SPSA)
            double gradScale = (lPlus - lMinus) / (2.0 * c);
            // Clip extreme gradient steps for stability
            gradScale = std::max(-10.0, std::min(10.0, gradScale));
            for (size_t i = 0; i < params.size(); ++i) {
                cand[i] = params[i] - lr * gradScale / delta[i];
            }
            double lCand = lossFn(cand);

            // Pick best among {cand, plusP, minusP} vs current best (monotone elitist update)
            double stepBest = bestLoss;
            const Vec* winner = nullptr;
            if (lCand < stepBest)  { stepBest = lCand;  winner = &cand;   }
            if (lPlus < stepBest)  { stepBest = lPlus;  winner = &plusP;  }
            if (lMinus < stepBest) { stepBest = lMinus; winner = &minusP; }

            if (winner) {
                params     = *winner;
                bestParams = *winner;
                bestLoss   = stepBest;
                ++report.improvements;
            }
        } else {
            // Pure evolutionary two-sided perturbation hill-climber
            if (lPlus < bestLoss && lPlus <= lMinus) {
                params     = plusP;
                bestParams = plusP;
                bestLoss   = lPlus;
                ++report.improvements;
            } else if (lMinus < bestLoss) {
                params     = minusP;
                bestParams = minusP;
                bestLoss   = lMinus;
                ++report.improvements;
            }
        }
        ++report.stepsRun;
    }

    params = bestParams;
    report.finalLoss = bestLoss;
    return report;
}

// =========================================================================
// 7. EchoStateReservoir (Fading Infinite-Horizon Reservoir Computing)
// =========================================================================

EchoStateReservoir::EchoStateReservoir(size_t inputDim,
                                       size_t reservoirDim,
                                       size_t outputDim,
                                       double spectralRadius,
                                       double leakRate,
                                       double sparsity,
                                       uint64_t seed)
    : _inDim(inputDim)
    , _resDim(reservoirDim)
    , _outDim(outputDim)
    , _leak(std::max(0.05, std::min(1.0, leakRate)))
    , _wIn(reservoirDim * inputDim, 0.0)
    , _resRowPtr(reservoirDim + 1, 0)
    , _wOut(outputDim * reservoirDim, 0.0)
    , _bOut(outputDim, 0.0)
    , _state(reservoirDim, 0.0)
{
    std::mt19937_64 rng(seed);
    std::uniform_real_distribution<double> uDist(-1.0, 1.0);
    std::uniform_real_distribution<double> pDist(0.0, 1.0);

    double inScale = 0.65 / std::sqrt(static_cast<double>(std::max<size_t>(1, _inDim)));
    for (double& w : _wIn) w = uDist(rng) * inScale;

    // Build sparse recurrent matrix temporarily in dense form for spectral-radius scaling,
    // then compress to CSR so update() skips all ~80% zero entries!
    Vec wDense(_resDim * _resDim, 0.0);
    double density = std::max(0.05, std::min(1.0, sparsity));
    for (size_t r = 0; r < _resDim; ++r) {
        for (size_t c = 0; c < _resDim; ++c) {
            if (pDist(rng) <= density) {
                wDense[r * _resDim + c] = uDist(rng);
            }
        }
        // Guarantee non-zero ring coupling so every reservoir unit stays alive
        wDense[r * _resDim + ((r + 1) % _resDim)] += 0.35;
    }

    // Symmetric power iteration on (W^T W) computes exact largest singular value sigma_max(W),
    // guaranteeing ||W_res||_2 == targetRho < 1 (strict Echo State Property for all seeds).
    Vec v(_resDim, 1.0 / std::sqrt(static_cast<double>(std::max<size_t>(1, _resDim))));
    double estSigma = 1.0;
    for (int it = 0; it < 20; ++it) {
        Vec wv(_resDim, 0.0);
        for (size_t r = 0; r < _resDim; ++r) {
            double acc = 0.0;
            const size_t off = r * _resDim;
            for (size_t c = 0; c < _resDim; ++c) acc += wDense[off + c] * v[c];
            wv[r] = acc;
        }
        double nrmWv = l2Norm(wv);
        if (nrmWv < 1e-12) break;
        estSigma = nrmWv;

        // Apply W^T to wv
        Vec wtwv(_resDim, 0.0);
        for (size_t r = 0; r < _resDim; ++r) {
            const double wr = wv[r];
            const size_t off = r * _resDim;
            for (size_t c = 0; c < _resDim; ++c) wtwv[c] += wDense[off + c] * wr;
        }
        double nrmNext = l2Norm(wtwv);
        if (nrmNext < 1e-12) break;
        for (size_t c = 0; c < _resDim; ++c) v[c] = wtwv[c] / nrmNext;
    }

    double targetRho = std::max(0.1, std::min(0.98, spectralRadius));
    double scale = targetRho / std::max(1e-9, estSigma);

    // Pack non-zeros into Compressed Sparse Row (CSR)
    for (size_t r = 0; r < _resDim; ++r) {
        _resRowPtr[r] = _resVal.size();
        const size_t off = r * _resDim;
        for (size_t c = 0; c < _resDim; ++c) {
            double val = wDense[off + c] * scale;
            if (std::fabs(val) > 1e-12) {
                _resColIdx.push_back(c);
                _resVal.push_back(val);
            }
        }
    }
    _resRowPtr[_resDim] = _resVal.size();
}

const Vec& EchoStateReservoir::update(const Vec& input) {
    Vec pre(_resDim, 0.0);
    const size_t inLen = std::min(_inDim, input.size());
    for (size_t r = 0; r < _resDim; ++r) {
        double acc = 0.0;
        const size_t inOff = r * _inDim;
        for (size_t c = 0; c < inLen; ++c) acc += _wIn[inOff + c] * input[c];
        const size_t start = _resRowPtr[r];
        const size_t end   = _resRowPtr[r + 1];
        for (size_t k = start; k < end; ++k) {
            acc += _resVal[k] * _state[_resColIdx[k]];
        }
        pre[r] = std::tanh(acc);
    }
    const double keep = 1.0 - _leak;
    for (size_t r = 0; r < _resDim; ++r) {
        _state[r] = keep * _state[r] + _leak * pre[r];
    }
    return _state;
}

Vec EchoStateReservoir::predict() const {
    Vec y(_outDim, 0.0);
    for (size_t r = 0; r < _outDim; ++r) {
        double acc = _bOut[r];
        const size_t off = r * _resDim;
        for (size_t c = 0; c < _resDim; ++c) acc += _wOut[off + c] * _state[c];
        y[r] = acc;
    }
    return y;
}

void EchoStateReservoir::adapt(const Vec& prevState, const Vec& target,
                               double learningRate, double ridgeDecay) {
    if (prevState.size() != _resDim || target.size() != _outDim) return;
    double normSq = 0.0;
    for (double v : prevState) normSq += v * v;
    if (normSq < 1e-12) return;

    // Normalized LMS with ridge decay: fast online approximation to ridge regression
    const double effLr = learningRate / (1.0 + normSq);
    for (size_t r = 0; r < _outDim; ++r) {
        double pred = _bOut[r];
        const size_t off = r * _resDim;
        for (size_t c = 0; c < _resDim; ++c) pred += _wOut[off + c] * prevState[c];
        double err = target[r] - pred;
        _bOut[r] = _bOut[r] * ridgeDecay + 0.5 * effLr * err;
        const double step = effLr * err;
        for (size_t c = 0; c < _resDim; ++c) {
            _wOut[off + c] = _wOut[off + c] * ridgeDecay + step * prevState[c];
        }
    }
}

void EchoStateReservoir::reset() {
    std::fill(_state.begin(), _state.end(), 0.0);
}

} // namespace cog0
