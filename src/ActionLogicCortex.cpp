/*
 * src/ActionLogicCortex.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 20 (Stage 1): Action-Logic ISA, n-m-...-n BottleneckNet,
 * SubsystemCortexBank, and AtomSpaceTraceHarvester.
 */

#include "cog0/ActionLogicCortex.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <numeric>
#include <sstream>

namespace cog0 {

namespace {

inline float sigmoidf_safe(float x) {
    if (x >= 0.0f) {
        float e = std::exp(-x);
        return 1.0f / (1.0f + e);
    } else {
        float e = std::exp(x);
        return e / (1.0f + e);
    }
}

inline float silu_fn(float x) {
    return x * sigmoidf_safe(x);
}

inline float silu_deriv(float x) {
    float s = sigmoidf_safe(x);
    return s * (1.0f + x * (1.0f - s));
}

inline uint32_t fnv1a32(const char* data, size_t len) {
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint8_t>(data[i]);
        h *= 16777619u;
    }
    return h;
}

inline std::string toUpperAscii(std::string s) {
    for (char& c : s) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// Deterministic xorshift32 PRNG (no std::mt19937 overhead or platform variance)
struct FastRng {
    uint32_t state;
    explicit FastRng(uint32_t s) : state(s ? s : 0x9e3779b9u) {}
    uint32_t nextU32() {
        uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        state = x;
        return x;
    }
    float uniform(float lo, float hi) {
        float u = static_cast<float>(nextU32() & 0x00FFFFFFu) / static_cast<float>(0x01000000u);
        return lo + (hi - lo) * u;
    }
};

constexpr char kCartridgeMagic[8] = {'C', 'O', 'G', '0', 'A', 'L', 'C', '1'};

template <typename T>
bool writePod(std::ofstream& out, const T& val) {
    out.write(reinterpret_cast<const char*>(&val), static_cast<std::streamsize>(sizeof(T)));
    return out.good();
}

template <typename T>
bool readPod(std::ifstream& in, T& val) {
    in.read(reinterpret_cast<char*>(&val), static_cast<std::streamsize>(sizeof(T)));
    return in.good();
}

} // namespace

// -----------------------------------------------------------------------
// SubsystemId helpers

const char* subsystemName(SubsystemId id) {
    switch (id) {
        case SubsystemId::ATOMSPACE: return "ATOMSPACE";
        case SubsystemId::PLN:       return "PLN";
        case SubsystemId::ECAN:      return "ECAN";
        case SubsystemId::MOSES:     return "MOSES";
        case SubsystemId::MEMORY:    return "MEMORY";
        case SubsystemId::OPENPSI:   return "OPENPSI";
        case SubsystemId::GHOST:     return "GHOST";
        case SubsystemId::EVA:       return "EVA";
        default:                     return "UNKNOWN";
    }
}

bool parseSubsystemId(const std::string& name, SubsystemId& out) {
    std::string u = toUpperAscii(name);
    if (u == "ATOMSPACE" || u == "AS")    { out = SubsystemId::ATOMSPACE; return true; }
    if (u == "PLN" || u == "REASONING")   { out = SubsystemId::PLN;       return true; }
    if (u == "ECAN" || u == "ATTENTION")  { out = SubsystemId::ECAN;      return true; }
    if (u == "MOSES" || u == "EVOLVE")    { out = SubsystemId::MOSES;     return true; }
    if (u == "MEMORY" || u == "MEM")      { out = SubsystemId::MEMORY;    return true; }
    if (u == "OPENPSI" || u == "PSI")     { out = SubsystemId::OPENPSI;   return true; }
    if (u == "GHOST" || u == "CHAT")      { out = SubsystemId::GHOST;     return true; }
    if (u == "EVA" || u == "BEHAVIOR")    { out = SubsystemId::EVA;       return true; }
    return false;
}

// -----------------------------------------------------------------------
// ActionLogicISA

const char* ActionLogicISA::opcodeName(ActionOpcode op) {
    switch (op) {
        case ActionOpcode::NOP:                  return "NOP";
        case ActionOpcode::YIELD:                return "YIELD";
        case ActionOpcode::HALT:                 return "HALT";
        case ActionOpcode::ROUTE_LATENT:         return "ROUTE_LATENT";
        case ActionOpcode::AS_QUERY:             return "AS_QUERY";
        case ActionOpcode::AS_BIND:              return "AS_BIND";
        case ActionOpcode::AS_INHERIT:           return "AS_INHERIT";
        case ActionOpcode::AS_EVAL:              return "AS_EVAL";
        case ActionOpcode::AS_SIMILARITY:        return "AS_SIMILARITY";
        case ActionOpcode::AS_FORGET:            return "AS_FORGET";
        case ActionOpcode::PLN_DEDUCE:           return "PLN_DEDUCE";
        case ActionOpcode::PLN_ABDUCE:           return "PLN_ABDUCE";
        case ActionOpcode::PLN_INDUCE:           return "PLN_INDUCE";
        case ActionOpcode::PLN_PROVE:            return "PLN_PROVE";
        case ActionOpcode::PLN_REVISE:           return "PLN_REVISE";
        case ActionOpcode::ECAN_STIMULATE:       return "ECAN_STIMULATE";
        case ActionOpcode::ECAN_SPREAD:          return "ECAN_SPREAD";
        case ActionOpcode::ECAN_FOCUS:           return "ECAN_FOCUS";
        case ActionOpcode::ECAN_DECAY:           return "ECAN_DECAY";
        case ActionOpcode::MOSES_MUTATE:         return "MOSES_MUTATE";
        case ActionOpcode::MOSES_CROSSOVER:      return "MOSES_CROSSOVER";
        case ActionOpcode::MOSES_SCORE:          return "MOSES_SCORE";
        case ActionOpcode::MOSES_PROMOTE:        return "MOSES_PROMOTE";
        case ActionOpcode::MEM_RECALL:           return "MEM_RECALL";
        case ActionOpcode::MEM_CONSOLIDATE:      return "MEM_CONSOLIDATE";
        case ActionOpcode::MEM_COMPRESS:         return "MEM_COMPRESS";
        case ActionOpcode::PSI_MODULATE_AROUSAL: return "PSI_MODULATE_AROUSAL";
        case ActionOpcode::PSI_SET_RESOLUTION:   return "PSI_SET_RESOLUTION";
        case ActionOpcode::PSI_SELECT_DEMAND:    return "PSI_SELECT_DEMAND";
        case ActionOpcode::PSI_COMMIT_GOAL:      return "PSI_COMMIT_GOAL";
        case ActionOpcode::GHOST_MATCH_RULE:     return "GHOST_MATCH_RULE";
        case ActionOpcode::GHOST_REJOINDER:      return "GHOST_REJOINDER";
        case ActionOpcode::GHOST_QUERY_KB:       return "GHOST_QUERY_KB";
        case ActionOpcode::GHOST_UTTER:          return "GHOST_UTTER";
        case ActionOpcode::EVA_GAZE_AT:          return "EVA_GAZE_AT";
        case ActionOpcode::EVA_EXPRESS:          return "EVA_EXPRESS";
        case ActionOpcode::EVA_GESTURE:          return "EVA_GESTURE";
        case ActionOpcode::EVA_SPEAK_SYNC:       return "EVA_SPEAK_SYNC";
        default:                                 return "UNKNOWN";
    }
}

bool ActionLogicISA::parseOpcode(const std::string& name, ActionOpcode& out) {
    std::string u = toUpperAscii(name);
    for (uint16_t i = 0; i < static_cast<uint16_t>(ActionOpcode::OPCODE_COUNT); ++i) {
        auto op = static_cast<ActionOpcode>(i);
        if (u == opcodeName(op)) {
            out = op;
            return true;
        }
    }
    return false;
}

uint64_t ActionLogicISA::legalMask(SubsystemId sub) {
    auto bit = [](ActionOpcode op) -> uint64_t {
        return uint64_t(1) << static_cast<uint16_t>(op);
    };
    const uint64_t common = bit(ActionOpcode::NOP) | bit(ActionOpcode::ROUTE_LATENT);
    switch (sub) {
        case SubsystemId::ATOMSPACE:
            return common | bit(ActionOpcode::AS_QUERY) | bit(ActionOpcode::AS_BIND)
                 | bit(ActionOpcode::AS_INHERIT) | bit(ActionOpcode::AS_EVAL)
                 | bit(ActionOpcode::AS_SIMILARITY) | bit(ActionOpcode::AS_FORGET);
        case SubsystemId::PLN:
            return common | bit(ActionOpcode::PLN_DEDUCE) | bit(ActionOpcode::PLN_ABDUCE)
                 | bit(ActionOpcode::PLN_INDUCE) | bit(ActionOpcode::PLN_PROVE)
                 | bit(ActionOpcode::PLN_REVISE);
        case SubsystemId::ECAN:
            return common | bit(ActionOpcode::ECAN_STIMULATE) | bit(ActionOpcode::ECAN_SPREAD)
                 | bit(ActionOpcode::ECAN_FOCUS) | bit(ActionOpcode::ECAN_DECAY);
        case SubsystemId::MOSES:
            return common | bit(ActionOpcode::MOSES_MUTATE) | bit(ActionOpcode::MOSES_CROSSOVER)
                 | bit(ActionOpcode::MOSES_SCORE) | bit(ActionOpcode::MOSES_PROMOTE);
        case SubsystemId::MEMORY:
            return common | bit(ActionOpcode::MEM_RECALL) | bit(ActionOpcode::MEM_CONSOLIDATE)
                 | bit(ActionOpcode::MEM_COMPRESS);
        case SubsystemId::OPENPSI:
            return common | bit(ActionOpcode::PSI_MODULATE_AROUSAL)
                 | bit(ActionOpcode::PSI_SET_RESOLUTION)
                 | bit(ActionOpcode::PSI_SELECT_DEMAND)
                 | bit(ActionOpcode::PSI_COMMIT_GOAL);
        case SubsystemId::GHOST:
            return common | bit(ActionOpcode::GHOST_MATCH_RULE)
                 | bit(ActionOpcode::GHOST_REJOINDER)
                 | bit(ActionOpcode::GHOST_QUERY_KB)
                 | bit(ActionOpcode::GHOST_UTTER);
        case SubsystemId::EVA:
            return common | bit(ActionOpcode::EVA_GAZE_AT)
                 | bit(ActionOpcode::EVA_EXPRESS)
                 | bit(ActionOpcode::EVA_GESTURE)
                 | bit(ActionOpcode::EVA_SPEAK_SYNC);
        default:
            return common;
    }
}

bool ActionLogicISA::isLegal(SubsystemId sub, ActionOpcode op) {
    uint16_t idx = static_cast<uint16_t>(op);
    if (idx >= static_cast<uint16_t>(ActionOpcode::OPCODE_COUNT)) return false;
    return (legalMask(sub) & (uint64_t(1) << idx)) != 0;
}

std::vector<ActionOpcode> ActionLogicISA::legalOpcodes(SubsystemId sub) {
    std::vector<ActionOpcode> ops;
    uint64_t mask = legalMask(sub);
    for (uint16_t i = 0; i < static_cast<uint16_t>(ActionOpcode::OPCODE_COUNT); ++i) {
        if ((mask & (uint64_t(1) << i)) != 0) {
            ops.push_back(static_cast<ActionOpcode>(i));
        }
    }
    return ops;
}

std::vector<uint16_t> ActionLogicISA::encodeInstruction(const ActionInstruction& inst) {
    std::vector<uint16_t> out;
    out.push_back(TOK_BOS);
    out.push_back(TOK_LPAREN);
    out.push_back(static_cast<uint16_t>(TOK_OPCODE_BASE + static_cast<uint16_t>(inst.op)));
    for (const auto& arg : inst.args) {
        out.push_back(TOK_ARG_SEP);
        for (unsigned char c : arg) {
            out.push_back(static_cast<uint16_t>(c));
        }
    }
    out.push_back(TOK_RPAREN);
    out.push_back(TOK_EOS);
    return out;
}

bool ActionLogicISA::decodeInstruction(const std::vector<uint16_t>& tokens,
                                       ActionInstruction& out) {
    out = ActionInstruction{};
    bool foundOp = false;
    bool inArg = false;
    std::string curArg;

    for (uint16_t t : tokens) {
        if (t == TOK_BOS || t == TOK_LPAREN) continue;
        if (t == TOK_RPAREN || t == TOK_EOS) {
            if (inArg) {
                out.args.push_back(curArg);
                curArg.clear();
                inArg = false;
            }
            if (t == TOK_EOS) break;
            continue;
        }
        if (t >= TOK_OPCODE_BASE && t < VOCAB_SIZE) {
            out.op = static_cast<ActionOpcode>(t - TOK_OPCODE_BASE);
            foundOp = true;
            continue;
        }
        if (t == TOK_ARG_SEP) {
            if (inArg) {
                out.args.push_back(curArg);
                curArg.clear();
            }
            inArg = true;
            continue;
        }
        if (t < 256 && inArg) {
            curArg.push_back(static_cast<char>(t));
        }
    }
    if (inArg) {
        out.args.push_back(curArg);
    }
    return foundOp;
}

std::string ActionLogicISA::formatSExpr(const ActionInstruction& inst) {
    std::ostringstream oss;
    oss << "(" << opcodeName(inst.op);
    for (const auto& arg : inst.args) {
        oss << " ";
        bool needsQuotes = arg.empty();
        for (char c : arg) {
            if (std::isspace(static_cast<unsigned char>(c)) || c == '(' || c == ')' || c == '"') {
                needsQuotes = true;
                break;
            }
        }
        if (needsQuotes) {
            oss << '"';
            for (char c : arg) {
                if (c == '"' || c == '\\') oss << '\\';
                oss << c;
            }
            oss << '"';
        } else {
            oss << arg;
        }
    }
    oss << ")";
    return oss.str();
}

bool ActionLogicISA::parseSExpr(const std::string& expr, ActionInstruction& out) {
    out = ActionInstruction{};
    size_t i = 0;
    const size_t n = expr.size();
    while (i < n && std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
    if (i >= n || expr[i] != '(') return false;
    ++i;

    std::vector<std::string> parts;
    while (i < n) {
        while (i < n && std::isspace(static_cast<unsigned char>(expr[i]))) ++i;
        if (i >= n) return false;
        if (expr[i] == ')') {
            ++i;
            break;
        }
        if (expr[i] == '"') {
            ++i;
            std::string tok;
            while (i < n && expr[i] != '"') {
                if (expr[i] == '\\' && i + 1 < n) {
                    ++i;
                }
                tok.push_back(expr[i++]);
            }
            if (i >= n || expr[i] != '"') return false;
            ++i;
            parts.push_back(std::move(tok));
        } else {
            std::string tok;
            while (i < n && !std::isspace(static_cast<unsigned char>(expr[i]))
                   && expr[i] != ')' && expr[i] != '(') {
                tok.push_back(expr[i++]);
            }
            parts.push_back(std::move(tok));
        }
    }

    if (parts.empty()) return false;
    ActionOpcode op{};
    if (!parseOpcode(parts[0], op)) return false;
    out.op = op;
    for (size_t k = 1; k < parts.size(); ++k) {
        out.args.push_back(std::move(parts[k]));
    }
    return true;
}

// -----------------------------------------------------------------------
// BottleneckNet

BottleneckNet::BottleneckNet(BottleneckConfig cfg) : _cfg(std::move(cfg)) {
    if (_cfg.layerDims.size() < 3) {
        _cfg.layerDims = {32, 16, 32};
    }
    if (_cfg.layerDims.front() != _cfg.layerDims.back()) {
        _cfg.layerDims.back() = _cfg.layerDims.front();
    }
    if (_cfg.numOpcodes == 0) {
        _cfg.numOpcodes = static_cast<size_t>(ActionOpcode::OPCODE_COUNT);
    }

    // Identify narrowest hidden layer as the bottleneck index
    _bottleneckIdx = 1;
    size_t minWidth = _cfg.layerDims[1];
    for (size_t i = 1; i + 1 < _cfg.layerDims.size(); ++i) {
        if (_cfg.layerDims[i] < minWidth) {
            minWidth = _cfg.layerDims[i];
            _bottleneckIdx = i;
        }
    }
    initWeights();
}

void BottleneckNet::initWeights() {
    const size_t L = _cfg.layerDims.size() - 1;
    _W.assign(L, {});
    _b.assign(L, {});
    _mW.assign(L, {});
    _vW.assign(L, {});
    _mb.assign(L, {});
    _vb.assign(L, {});

    FastRng rng(_cfg.seed ^ (static_cast<uint32_t>(_cfg.subsystem) * 2654435761u + 17u));

    for (size_t l = 0; l < L; ++l) {
        const size_t inD  = _cfg.layerDims[l];
        const size_t outD = _cfg.layerDims[l + 1];
        const float limit = std::sqrt(6.0f / static_cast<float>(inD + outD))
                          * (l + 1 == L ? 0.25f : 1.0f);
        _W[l].resize(outD * inD);
        _b[l].assign(outD, 0.0f);
        for (float& w : _W[l]) w = rng.uniform(-limit, limit);

        _mW[l].assign(outD * inD, 0.0f);
        _vW[l].assign(outD * inD, 0.0f);
        _mb[l].assign(outD, 0.0f);
        _vb[l].assign(outD, 0.0f);
    }

    const size_t hLast = _cfg.layerDims[L - 1];
    const float polLimit = std::sqrt(6.0f / static_cast<float>(hLast + _cfg.numOpcodes));
    _Wpol.resize(_cfg.numOpcodes * hLast);
    _bpol.assign(_cfg.numOpcodes, 0.0f);
    for (float& w : _Wpol) w = rng.uniform(-polLimit, polLimit);

    _mWpol.assign(_Wpol.size(), 0.0f);
    _vWpol.assign(_Wpol.size(), 0.0f);
    _mbpol.assign(_bpol.size(), 0.0f);
    _vbpol.assign(_bpol.size(), 0.0f);
    _adamStep = 0;
}

size_t BottleneckNet::paramCount() const {
    size_t total = _Wpol.size() + _bpol.size();
    for (size_t l = 0; l < _W.size(); ++l) {
        total += _W[l].size() + _b[l].size();
    }
    return total;
}

std::string BottleneckNet::architectureString() const {
    std::ostringstream oss;
    for (size_t i = 0; i < _cfg.layerDims.size(); ++i) {
        if (i > 0) oss << "-";
        oss << _cfg.layerDims[i];
    }
    return oss.str();
}

void BottleneckNet::forwardInternal(const std::vector<float>& x,
                                    std::vector<std::vector<float>>& preAct,
                                    std::vector<std::vector<float>>& acts,
                                    std::vector<float>& xHat,
                                    std::vector<float>& maskedLogits,
                                    std::vector<float>& probs) const {
    const size_t L = _W.size();
    const size_t n = inputDim();

    acts.resize(L);
    preAct.resize(L - 1);

    acts[0].assign(n, 0.0f);
    const size_t copyN = std::min(n, x.size());
    for (size_t i = 0; i < copyN; ++i) acts[0][i] = x[i];

    // Hidden layers 0 .. L-2 (includes bottleneck layer)
    for (size_t l = 0; l + 1 < L; ++l) {
        const size_t inD  = _cfg.layerDims[l];
        const size_t outD = _cfg.layerDims[l + 1];
        preAct[l].resize(outD);
        acts[l + 1].resize(outD);
        const float* W = _W[l].data();
        const float* b = _b[l].data();
        const float* a = acts[l].data();
        for (size_t o = 0; o < outD; ++o) {
            float sum = b[o];
            const float* row = W + o * inD;
            for (size_t j = 0; j < inD; ++j) sum += row[j] * a[j];
            preAct[l][o] = sum;
            acts[l + 1][o] = silu_fn(sum);
        }
    }

    // Final residual reconstruction layer l = L-1: xHat = x + W_{L-1} * acts[L-1] + b_{L-1}
    const size_t hLast = _cfg.layerDims[L - 1];
    xHat.resize(n);
    {
        const float* W = _W[L - 1].data();
        const float* b = _b[L - 1].data();
        const float* a = acts[L - 1].data();
        for (size_t o = 0; o < n; ++o) {
            float sum = b[o];
            const float* row = W + o * hLast;
            for (size_t j = 0; j < hLast; ++j) sum += row[j] * a[j];
            xHat[o] = acts[0][o] + sum;
        }
    }

    // Grammar-masked policy head: acts[L-1] -> numOpcodes
    maskedLogits.assign(_cfg.numOpcodes, -1e9f);
    probs.assign(_cfg.numOpcodes, 0.0f);
    const uint64_t mask = ActionLogicISA::legalMask(_cfg.subsystem);
    float maxLogit = -1e30f;
    {
        const float* a = acts[L - 1].data();
        for (size_t k = 0; k < _cfg.numOpcodes; ++k) {
            if (k < 64 && ((mask & (uint64_t(1) << k)) != 0)) {
                float sum = _bpol[k];
                const float* row = _Wpol.data() + k * hLast;
                for (size_t j = 0; j < hLast; ++j) sum += row[j] * a[j];
                maskedLogits[k] = sum;
                if (sum > maxLogit) maxLogit = sum;
            }
        }
    }

    float sumExp = 0.0f;
    for (size_t k = 0; k < _cfg.numOpcodes; ++k) {
        if (k < 64 && ((mask & (uint64_t(1) << k)) != 0)) {
            float e = std::exp(maskedLogits[k] - maxLogit);
            probs[k] = e;
            sumExp += e;
        }
    }
    if (sumExp > 0.0f) {
        const float inv = 1.0f / sumExp;
        for (size_t k = 0; k < _cfg.numOpcodes; ++k) probs[k] *= inv;
    }
}

std::vector<float> BottleneckNet::encode(const std::vector<float>& x) const {
    std::vector<std::vector<float>> preAct, acts;
    std::vector<float> xHat, logits, probs;
    forwardInternal(x, preAct, acts, xHat, logits, probs);
    return acts[_bottleneckIdx];
}

ActionDecision BottleneckNet::decide(const std::vector<float>& x) const {
    std::vector<std::vector<float>> preAct, acts;
    std::vector<float> xHat, logits, probs;
    forwardInternal(x, preAct, acts, xHat, logits, probs);

    ActionDecision dec;
    dec.subsystem = _cfg.subsystem;
    dec.latent = acts[_bottleneckIdx];
    dec.predictedNext = xHat;
    dec.probs = probs;

    // Pick argmax strictly over legal opcodes
    size_t bestOp = 0;
    float bestProb = -1.0f;
    const uint64_t mask = ActionLogicISA::legalMask(_cfg.subsystem);
    for (size_t k = 0; k < _cfg.numOpcodes; ++k) {
        if (k < 64 && ((mask & (uint64_t(1) << k)) != 0)) {
            if (probs[k] > bestProb) {
                bestProb = probs[k];
                bestOp = k;
            }
        }
    }
    dec.op = static_cast<ActionOpcode>(bestOp);
    dec.confidence = std::max(0.0f, bestProb);

    // Novelty = MSE(xHat, xIn)
    float mse = 0.0f;
    const size_t n = inputDim();
    for (size_t i = 0; i < n; ++i) {
        float d = xHat[i] - acts[0][i];
        mse += d * d;
    }
    dec.novelty = mse / static_cast<float>(n);
    return dec;
}

BottleneckStepMetrics BottleneckNet::evaluate(const std::vector<float>& xIn,
                                              ActionOpcode targetOp,
                                              const std::vector<float>& xNext) const {
    std::vector<std::vector<float>> preAct, acts;
    std::vector<float> xHat, logits, probs;
    forwardInternal(xIn, preAct, acts, xHat, logits, probs);

    BottleneckStepMetrics m;
    const size_t tIdx = static_cast<size_t>(targetOp);
    if (tIdx < probs.size() && ActionLogicISA::isLegal(_cfg.subsystem, targetOp)) {
        m.policyLoss = -std::log(std::max(probs[tIdx], 1e-12f));
        size_t argmax = static_cast<size_t>(
            std::max_element(probs.begin(), probs.end()) - probs.begin());
        m.correct = (argmax == tIdx);
    }

    const size_t n = inputDim();
    float mse = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        float tgt = (i < xNext.size()) ? xNext[i] : acts[0][i];
        float d = xHat[i] - tgt;
        mse += d * d;
    }
    m.reconLoss = mse / static_cast<float>(n);
    m.totalLoss = m.policyLoss + _cfg.reconWeight * m.reconLoss;
    return m;
}

BottleneckStepMetrics BottleneckNet::computeGradients(
    const std::vector<float>& xIn,
    ActionOpcode targetOp,
    const std::vector<float>& xNext,
    std::vector<std::vector<float>>& dW,
    std::vector<std::vector<float>>& db,
    std::vector<float>& dWpol,
    std::vector<float>& dbpol) const {

    const size_t L = _W.size();
    const size_t n = inputDim();
    const size_t hLast = _cfg.layerDims[L - 1];

    std::vector<std::vector<float>> preAct, acts;
    std::vector<float> xHat, logits, probs;
    forwardInternal(xIn, preAct, acts, xHat, logits, probs);

    dW.resize(L);
    db.resize(L);
    for (size_t l = 0; l < L; ++l) {
        dW[l].assign(_W[l].size(), 0.0f);
        db[l].assign(_b[l].size(), 0.0f);
    }
    dWpol.assign(_Wpol.size(), 0.0f);
    dbpol.assign(_bpol.size(), 0.0f);

    BottleneckStepMetrics m;
    const size_t tIdx = static_cast<size_t>(targetOp);
    const uint64_t mask = ActionLogicISA::legalMask(_cfg.subsystem);
    const bool validTarget = (tIdx < _cfg.numOpcodes) && ActionLogicISA::isLegal(_cfg.subsystem, targetOp);

    // 1. Policy head gradient
    std::vector<float> dActs(hLast, 0.0f);
    if (validTarget) {
        m.policyLoss = -std::log(std::max(probs[tIdx], 1e-12f));
        size_t argmax = static_cast<size_t>(
            std::max_element(probs.begin(), probs.end()) - probs.begin());
        m.correct = (argmax == tIdx);

        const float* aLast = acts[L - 1].data();
        for (size_t k = 0; k < _cfg.numOpcodes; ++k) {
            if (k < 64 && ((mask & (uint64_t(1) << k)) != 0)) {
                float dLogit = probs[k] - (k == tIdx ? 1.0f : 0.0f);
                dbpol[k] = dLogit;
                float* dRow = dWpol.data() + k * hLast;
                const float* wRow = _Wpol.data() + k * hLast;
                for (size_t j = 0; j < hLast; ++j) {
                    dRow[j] = dLogit * aLast[j];
                    dActs[j] += wRow[j] * dLogit;
                }
            }
        }
    }

    // 2. Reconstruction / next-state head gradient (layer L-1)
    {
        float mse = 0.0f;
        const float scale = _cfg.reconWeight * (2.0f / static_cast<float>(n));
        const float* aLast = acts[L - 1].data();
        for (size_t o = 0; o < n; ++o) {
            float tgt = (o < xNext.size()) ? xNext[o] : acts[0][o];
            float diff = xHat[o] - tgt;
            mse += diff * diff;
            float dOut = scale * diff;
            db[L - 1][o] = dOut;
            float* dRow = dW[L - 1].data() + o * hLast;
            const float* wRow = _W[L - 1].data() + o * hLast;
            for (size_t j = 0; j < hLast; ++j) {
                dRow[j] = dOut * aLast[j];
                dActs[j] += wRow[j] * dOut;
            }
        }
        m.reconLoss = mse / static_cast<float>(n);
    }
    m.totalLoss = m.policyLoss + _cfg.reconWeight * m.reconLoss;

    // 3. Backprop through hidden layers L-2 down to 0
    for (size_t l = L - 1; l-- > 0;) {
        const size_t inD  = _cfg.layerDims[l];
        const size_t outD = _cfg.layerDims[l + 1];
        std::vector<float> dPrev(inD, 0.0f);
        const float* aIn = acts[l].data();
        for (size_t o = 0; o < outD; ++o) {
            float dPre = dActs[o] * silu_deriv(preAct[l][o]);
            db[l][o] = dPre;
            float* dRow = dW[l].data() + o * inD;
            const float* wRow = _W[l].data() + o * inD;
            for (size_t j = 0; j < inD; ++j) {
                dRow[j] = dPre * aIn[j];
                dPrev[j] += wRow[j] * dPre;
            }
        }
        dActs = std::move(dPrev);
    }

    return m;
}

void BottleneckNet::applyAdamW(std::vector<float>& param,
                               std::vector<float>& m,
                               std::vector<float>& v,
                               const std::vector<float>& grad,
                               float lr, float bc1, float bc2, float clipScale) {
    constexpr float beta1 = 0.9f;
    constexpr float beta2 = 0.999f;
    constexpr float eps   = 1e-8f;
    const float wd = _cfg.weightDecay;
    const size_t n = param.size();
    for (size_t i = 0; i < n; ++i) {
        float g = grad[i] * clipScale;
        m[i] = beta1 * m[i] + (1.0f - beta1) * g;
        v[i] = beta2 * v[i] + (1.0f - beta2) * g * g;
        float mHat = m[i] / bc1;
        float vHat = v[i] / bc2;
        param[i] -= lr * (mHat / (std::sqrt(vHat) + eps) + wd * param[i]);
    }
}

BottleneckStepMetrics BottleneckNet::trainStep(const std::vector<float>& xIn,
                                               ActionOpcode targetOp,
                                               const std::vector<float>& xNext,
                                               float lr) {
    std::vector<std::vector<float>> dW, db;
    std::vector<float> dWpol, dbpol;
    auto metrics = computeGradients(xIn, targetOp, xNext, dW, db, dWpol, dbpol);

    // Global L2 gradient norm clipping
    double normSq = 0.0;
    for (const auto& g : dW) for (float v : g) normSq += double(v) * double(v);
    for (const auto& g : db) for (float v : g) normSq += double(v) * double(v);
    for (float v : dWpol) normSq += double(v) * double(v);
    for (float v : dbpol) normSq += double(v) * double(v);
    float norm = static_cast<float>(std::sqrt(normSq));
    float clipScale = (norm > _cfg.gradClip && norm > 0.0f) ? (_cfg.gradClip / norm) : 1.0f;

    ++_adamStep;
    const float bc1 = 1.0f - std::pow(0.9f, static_cast<float>(_adamStep));
    const float bc2 = 1.0f - std::pow(0.999f, static_cast<float>(_adamStep));

    for (size_t l = 0; l < _W.size(); ++l) {
        applyAdamW(_W[l], _mW[l], _vW[l], dW[l], lr, bc1, bc2, clipScale);
        applyAdamW(_b[l], _mb[l], _vb[l], db[l], lr, bc1, bc2, clipScale);
    }
    applyAdamW(_Wpol, _mWpol, _vWpol, dWpol, lr, bc1, bc2, clipScale);
    applyAdamW(_bpol, _mbpol, _vbpol, dbpol, lr, bc1, bc2, clipScale);

    _lastReconMse = metrics.reconLoss;
    return metrics;
}

BottleneckStepMetrics BottleneckNet::trainWithReplay(const ActionTrace& trace,
                                                     size_t replaySamples,
                                                     float lr) {
    if (_replay.size() < kMaxReplay) {
        _replay.push_back(trace);
    } else {
        _replay[_replayCursor % kMaxReplay] = trace;
    }
    ++_replayCursor;

    auto primary = trainStep(trace.stateBefore, trace.op, trace.stateAfter, lr);

    FastRng rng(static_cast<uint32_t>(_adamStep * 747796405u + 2891336453u));
    const size_t nRep = std::min(replaySamples, _replay.size());
    for (size_t i = 0; i < nRep; ++i) {
        const auto& sample = _replay[rng.nextU32() % _replay.size()];
        trainStep(sample.stateBefore, sample.op, sample.stateAfter, lr * 0.5f);
    }
    return primary;
}

BottleneckNet::BatchStats BottleneckNet::trainDataset(const std::vector<ActionTrace>& traces,
                                                      size_t epochs,
                                                      float lr) {
    BatchStats stats;
    if (traces.empty()) return stats;

    auto evalAll = [&](float& outLoss, float& outAcc, float& outRecon) {
        float sumLoss = 0.0f, sumRecon = 0.0f;
        size_t correct = 0;
        for (const auto& tr : traces) {
            auto m = evaluate(tr.stateBefore, tr.op, tr.stateAfter);
            sumLoss += m.totalLoss;
            sumRecon += m.reconLoss;
            if (m.correct) ++correct;
        }
        const float inv = 1.0f / static_cast<float>(traces.size());
        outLoss  = sumLoss * inv;
        outRecon = sumRecon * inv;
        outAcc   = static_cast<float>(correct) * inv;
    };

    float dummyRecon = 0.0f;
    evalAll(stats.initialLoss, stats.initialAcc, dummyRecon);

    std::vector<size_t> order(traces.size());
    std::iota(order.begin(), order.end(), 0);
    FastRng rng(_cfg.seed ^ 0x517cc1b7u);

    for (size_t ep = 0; ep < epochs; ++ep) {
        // Fisher-Yates shuffle
        for (size_t i = order.size(); i > 1; --i) {
            size_t j = rng.nextU32() % i;
            std::swap(order[i - 1], order[j]);
        }
        // Cosine decay schedule down to 20% of lr
        float progress = static_cast<float>(ep) / static_cast<float>(std::max<size_t>(1, epochs));
        float curLr = lr * (0.2f + 0.8f * 0.5f * (1.0f + std::cos(3.14159265f * progress)));

        for (size_t idx : order) {
            const auto& tr = traces[idx];
            trainStep(tr.stateBefore, tr.op, tr.stateAfter, curLr);
        }
    }

    // Seed replay buffer with a sample of pretrained traces
    for (size_t i = 0; i < traces.size() && _replay.size() < kMaxReplay; ++i) {
        _replay.push_back(traces[i]);
    }

    evalAll(stats.finalLoss, stats.finalAcc, stats.finalReconMse);
    _lastAccuracy = stats.finalAcc;
    _lastReconMse = stats.finalReconMse;
    return stats;
}

bool BottleneckNet::saveCartridge(const std::string& path) const {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out.is_open()) return false;

    out.write(kCartridgeMagic, 8);
    uint8_t sub = static_cast<uint8_t>(_cfg.subsystem);
    uint32_t numDims = static_cast<uint32_t>(_cfg.layerDims.size());
    uint32_t numOps  = static_cast<uint32_t>(_cfg.numOpcodes);

    if (!writePod(out, sub)) return false;
    if (!writePod(out, numDims)) return false;
    for (size_t d : _cfg.layerDims) {
        uint32_t d32 = static_cast<uint32_t>(d);
        if (!writePod(out, d32)) return false;
    }
    if (!writePod(out, numOps)) return false;
    if (!writePod(out, _cfg.reconWeight)) return false;
    if (!writePod(out, _cfg.weightDecay)) return false;
    if (!writePod(out, _cfg.gradClip)) return false;
    if (!writePod(out, _cfg.seed)) return false;
    if (!writePod(out, _adamStep)) return false;
    if (!writePod(out, _lastAccuracy)) return false;
    if (!writePod(out, _lastReconMse)) return false;

    for (size_t l = 0; l < _W.size(); ++l) {
        out.write(reinterpret_cast<const char*>(_W[l].data()),
                  static_cast<std::streamsize>(_W[l].size() * sizeof(float)));
        out.write(reinterpret_cast<const char*>(_b[l].data()),
                  static_cast<std::streamsize>(_b[l].size() * sizeof(float)));
    }
    out.write(reinterpret_cast<const char*>(_Wpol.data()),
              static_cast<std::streamsize>(_Wpol.size() * sizeof(float)));
    out.write(reinterpret_cast<const char*>(_bpol.data()),
              static_cast<std::streamsize>(_bpol.size() * sizeof(float)));
    return out.good();
}

bool BottleneckNet::loadCartridge(const std::string& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) return false;

    char magic[8] = {};
    in.read(magic, 8);
    if (!in.good() || std::memcmp(magic, kCartridgeMagic, 8) != 0) return false;

    uint8_t sub = 0;
    uint32_t numDims = 0;
    if (!readPod(in, sub) || !readPod(in, numDims)) return false;
    if (sub >= static_cast<uint8_t>(SubsystemId::COUNT) || numDims < 3 || numDims > 32) return false;

    BottleneckConfig cfg;
    cfg.subsystem = static_cast<SubsystemId>(sub);
    cfg.layerDims.resize(numDims);
    for (uint32_t i = 0; i < numDims; ++i) {
        uint32_t d32 = 0;
        if (!readPod(in, d32) || d32 == 0 || d32 > 4096) return false;
        cfg.layerDims[i] = d32;
    }
    uint32_t numOps = 0;
    if (!readPod(in, numOps) || numOps == 0 || numOps > 256) return false;
    cfg.numOpcodes = numOps;
    if (!readPod(in, cfg.reconWeight)) return false;
    if (!readPod(in, cfg.weightDecay)) return false;
    if (!readPod(in, cfg.gradClip)) return false;
    if (!readPod(in, cfg.seed)) return false;

    uint64_t savedSteps = 0;
    float savedAcc = 0.0f, savedRecon = 0.0f;
    if (!readPod(in, savedSteps) || !readPod(in, savedAcc) || !readPod(in, savedRecon)) return false;

    BottleneckNet tmp(cfg);
    for (size_t l = 0; l < tmp._W.size(); ++l) {
        in.read(reinterpret_cast<char*>(tmp._W[l].data()),
                static_cast<std::streamsize>(tmp._W[l].size() * sizeof(float)));
        in.read(reinterpret_cast<char*>(tmp._b[l].data()),
                static_cast<std::streamsize>(tmp._b[l].size() * sizeof(float)));
    }
    in.read(reinterpret_cast<char*>(tmp._Wpol.data()),
            static_cast<std::streamsize>(tmp._Wpol.size() * sizeof(float)));
    in.read(reinterpret_cast<char*>(tmp._bpol.data()),
            static_cast<std::streamsize>(tmp._bpol.size() * sizeof(float)));
    if (!in.good()) return false;

    tmp._adamStep     = savedSteps;
    tmp._lastAccuracy = savedAcc;
    tmp._lastReconMse = savedRecon;
    *this = std::move(tmp);
    return true;
}

// -----------------------------------------------------------------------
// SubsystemCortexBank

SubsystemCortexBank::SubsystemCortexBank(size_t stateDim) : _stateDim(stateDim) {
    const size_t count = static_cast<size_t>(SubsystemId::COUNT);
    _nets.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        auto sub = static_cast<SubsystemId>(i);
        BottleneckConfig cfg;
        cfg.subsystem = sub;
        cfg.seed = 1009u + static_cast<uint32_t>(i) * 97u;
        // Tailored n-m-...-n hourglass topologies per cognitive subsystem
        const size_t n = _stateDim;
        const size_t h = std::max<size_t>(8, (n * 3) / 4);
        const size_t b = (sub == SubsystemId::GHOST || sub == SubsystemId::EVA)
                       ? std::max<size_t>(8, n / 2)
                       : std::max<size_t>(6, (n * 3) / 8);
        cfg.layerDims = {n, h, b, h, n};
        _nets.emplace_back(std::move(cfg));
    }
}

BottleneckNet& SubsystemCortexBank::net(SubsystemId sub) {
    return _nets[static_cast<size_t>(sub)];
}

const BottleneckNet& SubsystemCortexBank::net(SubsystemId sub) const {
    return _nets[static_cast<size_t>(sub)];
}

void SubsystemCortexBank::configureSubsystem(SubsystemId sub,
                                             const std::vector<size_t>& layerDims,
                                             uint32_t seed) {
    BottleneckConfig cfg;
    cfg.subsystem = sub;
    cfg.layerDims = layerDims;
    cfg.seed = (seed == 0) ? (1009u + static_cast<uint32_t>(sub) * 97u) : seed;
    _nets[static_cast<size_t>(sub)] = BottleneckNet(std::move(cfg));
}

ActionDecision SubsystemCortexBank::decide(SubsystemId sub,
                                           const std::vector<float>& stateVec) const {
    return _nets[static_cast<size_t>(sub)].decide(stateVec);
}

std::vector<float> SubsystemCortexBank::routeLatent(SubsystemId fromSub,
                                                    const std::vector<float>& srcState,
                                                    SubsystemId toSub,
                                                    const std::vector<float>& dstState,
                                                    float blend) const {
    auto z = _nets[static_cast<size_t>(fromSub)].encode(srcState);
    const size_t targetDim = _nets[static_cast<size_t>(toSub)].inputDim();
    std::vector<float> out(targetDim, 0.0f);
    for (size_t i = 0; i < std::min(targetDim, dstState.size()); ++i) out[i] = dstState[i];

    // Fold compressed bottleneck latent z into upper semantic slots [targetDim/2 .. targetDim-1]
    if (!z.empty() && targetDim >= 2) {
        const size_t start = targetDim / 2;
        const size_t span  = targetDim - start;
        for (size_t i = 0; i < span; ++i) {
            float zv = std::tanh(z[i % z.size()]);
            out[start + i] = (1.0f - blend) * out[start + i] + blend * zv;
        }
    }
    return out;
}

bool SubsystemCortexBank::saveCartridge(SubsystemId sub, const std::string& path) const {
    return _nets[static_cast<size_t>(sub)].saveCartridge(path);
}

bool SubsystemCortexBank::loadCartridge(SubsystemId sub, const std::string& path) {
    return _nets[static_cast<size_t>(sub)].loadCartridge(path);
}

std::string SubsystemCortexBank::summaryReport() const {
    std::ostringstream oss;
    oss << "=== SubsystemCortexBank (Action-Logic n-m-...-n Specialists) ===\n";
    oss << std::left << std::setw(12) << "Subsystem"
        << std::setw(20) << "Topology"
        << std::setw(10) << "Params"
        << std::setw(10) << "Steps"
        << std::setw(10) << "Acc"
        << "ReconMSE\n";
    for (size_t i = 0; i < static_cast<size_t>(SubsystemId::COUNT); ++i) {
        const auto sub = static_cast<SubsystemId>(i);
        const auto& n  = _nets[i];
        oss << std::left << std::setw(12) << subsystemName(sub)
            << std::setw(20) << n.architectureString()
            << std::setw(10) << n.paramCount()
            << std::setw(10) << n.trainSteps()
            << std::fixed << std::setprecision(1) << std::setw(9) << (n.lastAccuracy() * 100.0f) << "%"
            << " " << std::setprecision(4) << n.lastReconMse() << "\n";
    }
    return oss.str();
}

// -----------------------------------------------------------------------
// AtomSpaceTraceHarvester

void AtomSpaceTraceHarvester::injectTextSignal(std::vector<float>& state,
                                               const std::string& text,
                                               float weight) {
    if (state.size() < 4 || text.empty()) return;
    const size_t start = state.size() / 2;
    const size_t span  = state.size() - start;

    std::vector<float> bag(span, 0.0f);
    std::string tok;
    auto flushTok = [&]() {
        if (tok.empty()) return;
        std::string lower;
        lower.reserve(tok.size());
        for (char c : tok) lower.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        uint32_t h = fnv1a32(lower.data(), lower.size());
        size_t idx1 = h % span;
        size_t idx2 = (h >> 8) % span;
        float sign1 = (h & 1u) ? 1.0f : -1.0f;
        float sign2 = (h & 2u) ? 1.0f : -1.0f;
        bag[idx1] += sign1;
        bag[idx2] += 0.5f * sign2;
        tok.clear();
    };
    for (char c : text) {
        if (std::isalnum(static_cast<unsigned char>(c)) || c == '_' || c == ':') {
            tok.push_back(c);
        } else {
            flushTok();
        }
    }
    flushTok();

    float normSq = 0.0f;
    for (float v : bag) normSq += v * v;
    if (normSq > 1e-8f) {
        float inv = 1.0f / std::sqrt(normSq);
        for (size_t i = 0; i < span; ++i) {
            state[start + i] = std::tanh(state[start + i] + weight * bag[i] * inv);
        }
    }
}

std::vector<float> AtomSpaceTraceHarvester::encodeAtomSpace(const AtomStore& store,
                                                            const std::string& focusHint,
                                                            size_t dim) {
    std::vector<float> feat(dim, 0.0f);
    if (dim == 0) return feat;

    auto logNorm = [](size_t c) -> float {
        return std::min(1.0f, std::log1p(static_cast<float>(c)) / 5.0f);
    };

    const auto concepts     = store.getByType(AtomType::CONCEPT);
    const auto predicates   = store.getByType(AtomType::PREDICATE);
    const auto inheritances = store.getByType(AtomType::INHERITANCE);
    const auto similarities = store.getByType(AtomType::SIMILARITY);
    const auto implications = store.getByType(AtomType::IMPLICATION);
    const auto evaluations  = store.getByType(AtomType::EVALUATION);
    const auto states       = store.getByType(AtomType::STATE);

    if (dim > 0) feat[0] = logNorm(concepts.size());
    if (dim > 1) feat[1] = logNorm(predicates.size());
    if (dim > 2) feat[2] = logNorm(inheritances.size());
    if (dim > 3) feat[3] = logNorm(similarities.size());
    if (dim > 4) feat[4] = logNorm(implications.size());
    if (dim > 5) feat[5] = logNorm(evaluations.size());
    if (dim > 6) feat[6] = logNorm(states.size());
    if (dim > 7) feat[7] = logNorm(store.size());

    double sumSti = 0.0, maxSti = 0.0, sumStr = 0.0, sumConf = 0.0;
    size_t highSti = 0, goalCnt = 0, perceptCnt = 0;
    for (const auto& a : concepts) {
        double sti = a->sti();
        sumSti += sti;
        if (sti > maxSti) maxSti = sti;
        if (sti > 0.6) ++highSti;
        auto tv = store.getTV(a);
        sumStr += tv.strength;
        sumConf += tv.confidence;
        if (a->name().rfind("Goal:", 0) == 0) ++goalCnt;
        if (a->name().rfind("Percept:", 0) == 0) ++perceptCnt;
    }

    const double denom = std::max<double>(1.0, static_cast<double>(concepts.size()));
    if (dim > 8)  feat[8]  = static_cast<float>(std::tanh(sumSti / denom));
    if (dim > 9)  feat[9]  = static_cast<float>(std::tanh(maxSti));
    if (dim > 10) feat[10] = static_cast<float>(highSti / denom);
    if (dim > 11) feat[11] = static_cast<float>(sumStr / denom);
    if (dim > 12) feat[12] = static_cast<float>(sumConf / denom);
    size_t contradictionCnt = 0;
    for (const auto& ev : evaluations) {
        const auto& out = ev->out();
        if (!out.empty() && out[0] && out[0]->type() == AtomType::PREDICATE &&
            out[0]->name() == "contradicts") {
            ++contradictionCnt;
        }
    }
    if (dim > 13) feat[13] = logNorm(contradictionCnt);
    if (dim > 14) feat[14] = static_cast<float>(goalCnt / denom);
    if (dim > 15) feat[15] = static_cast<float>(perceptCnt / denom);

    // Semantic hash-projection of top concepts into upper half of vector
    auto top = store.snapshotTopConcepts(12);
    std::ostringstream cue;
    for (const auto& tc : top) cue << tc.name << " ";
    if (!focusHint.empty()) cue << focusHint;
    injectTextSignal(feat, cue.str(), 0.7f);

    return feat;
}

std::vector<ActionTrace> AtomSpaceTraceHarvester::harvestTraces(
    const AtomStore& store,
    const ReasoningEngine& reasoning,
    SubsystemId sub,
    size_t stateDim,
    size_t tracesPerOpcode) {

    std::vector<ActionTrace> traces;
    auto legal = ActionLogicISA::legalOpcodes(sub);
    // Focus training on the subsystem's domain opcodes (skip NOP unless empty)
    std::vector<ActionOpcode> domainOps;
    for (auto op : legal) {
        if (op != ActionOpcode::NOP) domainOps.push_back(op);
    }
    if (domainOps.empty()) domainOps = legal;

    // Collect live concept names & inheritance links from the user's AtomStore
    std::vector<std::string> conceptNames;
    auto top = store.snapshotTopConcepts(24);
    for (const auto& tc : top) conceptNames.push_back(tc.name);
    if (conceptNames.size() < 4) {
        const char* seedNames[] = {"Entity", "Agent", "Knowledge", "World", "Target", "Signal"};
        for (const char* sn : seedNames) {
            if (std::find(conceptNames.begin(), conceptNames.end(), sn) == conceptNames.end()) {
                conceptNames.emplace_back(sn);
            }
        }
    }
    const auto liveInh = store.snapshotBinaryLinks(AtomType::INHERITANCE);

    // Clone live AtomStore snapshot into a fresh isolated sandbox so every trace
    // executes real AtomStore / ReasoningEngine operations without mutating `store`.
    auto cloneSandbox = [&]() -> std::shared_ptr<AtomStore> {
        auto sb = std::make_shared<AtomStore>();
        for (const auto& tc : top) {
            auto n = sb->addNode(AtomType::CONCEPT, tc.name);
            sb->setDynamics(n, TruthValue{tc.strength, tc.confidence}, 1.0, tc.recordKind);
            n->setSTI(tc.sti);
            n->setLTI(tc.lti);
        }
        for (const auto& e : liveInh) {
            if (e.src && e.dst) {
                auto a = sb->addNode(AtomType::CONCEPT, e.src->name());
                auto b = sb->addNode(AtomType::CONCEPT, e.dst->name());
                auto lnk = sb->addLink(AtomType::INHERITANCE, {a, b});
                sb->setTV(lnk, TruthValue{e.strength, e.confidence});
            }
        }
        return sb;
    };

    const size_t ruleCount = reasoning.rules().size();
    (void)ruleCount;

    traces.reserve(domainOps.size() * tracesPerOpcode);

    for (size_t opIdx = 0; opIdx < domainOps.size(); ++opIdx) {
        const ActionOpcode op = domainOps[opIdx];
        const std::string opTag = ActionLogicISA::opcodeName(op);

        for (size_t k = 0; k < tracesPerOpcode; ++k) {
            auto sb = cloneSandbox();
            ReasoningEngine sbReason(sb);

            const std::string& cA = conceptNames[(opIdx * 3 + k) % conceptNames.size()];
            const std::string& cB = conceptNames[(opIdx * 3 + k + 1) % conceptNames.size()];
            const std::string& cC = conceptNames[(opIdx * 3 + k + 2) % conceptNames.size()];
            auto nA = sb->addNode(AtomType::CONCEPT, cA);
            auto nB = sb->addNode(AtomType::CONCEPT, cB);
            auto nC = sb->addNode(AtomType::CONCEPT, cC);

            // 1. Construct real domain precondition state inside the sandbox AtomStore
            std::string beforeCue = opTag + " " + cA;
            switch (op) {
                case ActionOpcode::AS_QUERY:
                    sb->setDynamics(nA, TruthValue{0.45, 0.35}, 1.0);
                    beforeCue = "query lookup " + cA;
                    break;
                case ActionOpcode::AS_BIND: {
                    auto p = sb->addNode(AtomType::PREDICATE, "relates");
                    auto l = sb->addLink(AtomType::LIST, {nA, nB});
                    sb->addLink(AtomType::EVALUATION, {p, l});
                    beforeCue = "bind variable match " + cA;
                    break;
                }
                case ActionOpcode::AS_INHERIT:
                    sb->addLink(AtomType::INHERITANCE, {nA, nB});
                    beforeCue = "inherits taxonomy " + cA + " " + cB;
                    break;
                case ActionOpcode::AS_EVAL:
                    sb->addNode(AtomType::PREDICATE, "observes");
                    beforeCue = "predicate eval " + cA + " " + cB;
                    break;
                case ActionOpcode::AS_SIMILARITY:
                    sb->addLink(AtomType::SIMILARITY, {nA, nB});
                    beforeCue = "similar analogy " + cA + " " + cB;
                    break;
                case ActionOpcode::AS_FORGET: {
                    auto stale = sb->addNode(AtomType::CONCEPT, "StaleNoise:" + std::to_string(k));
                    stale->setSTI(0.01);
                    beforeCue = "forget prune low_sti " + cA;
                    break;
                }
                case ActionOpcode::PLN_DEDUCE:
                    sb->addLink(AtomType::INHERITANCE, {nA, nB});
                    sb->addLink(AtomType::INHERITANCE, {nB, nC});
                    beforeCue = "deduce transitive " + cA + " " + cC;
                    break;
                case ActionOpcode::PLN_ABDUCE:
                    sb->addNode(AtomType::CONCEPT, "Percept:" + cA)->setSTI(0.85);
                    sb->setDynamics(nA, TruthValue{0.50, 0.25}, 1.0);
                    beforeCue = "abduce hypothesis " + cA;
                    break;
                case ActionOpcode::PLN_INDUCE:
                    sb->addLink(AtomType::SIMILARITY, {nA, nB});
                    sb->addLink(AtomType::SIMILARITY, {nB, nC});
                    beforeCue = "induce generalize " + cA + " " + cB;
                    break;
                case ActionOpcode::PLN_PROVE:
                    sb->addNode(AtomType::CONCEPT, "Goal:prove_" + cC)->setSTI(0.90);
                    sb->addLink(AtomType::INHERITANCE, {nA, nB});
                    sb->addLink(AtomType::INHERITANCE, {nB, nC});
                    beforeCue = "prove goal backward " + cA + " " + cC;
                    break;
                case ActionOpcode::PLN_REVISE:
                    sb->assertContradiction(nA, nB, 0.90);
                    beforeCue = "revise contradiction conflict " + cA + " " + cB;
                    break;
                case ActionOpcode::ECAN_STIMULATE:
                    sb->addNode(AtomType::CONCEPT, "Percept:" + cA)->setSTI(0.92);
                    nA->setSTI(0.15);
                    beforeCue = "stimulate salient " + cA;
                    break;
                case ActionOpcode::ECAN_SPREAD:
                    nA->setSTI(0.95);
                    nB->setSTI(0.10);
                    sb->addLink(AtomType::INHERITANCE, {nA, nB});
                    beforeCue = "spread hebbian " + cA + " " + cB;
                    break;
                case ActionOpcode::ECAN_FOCUS:
                    sb->addNode(AtomType::CONCEPT, "Goal:" + cA)->setSTI(0.85);
                    nA->setSTI(0.80);
                    beforeCue = "focus attention " + cA;
                    break;
                case ActionOpcode::ECAN_DECAY:
                    nA->setSTI(0.95);
                    nB->setSTI(0.92);
                    nC->setSTI(0.90);
                    beforeCue = "decay rent cool_down " + cA;
                    break;
                case ActionOpcode::MOSES_MUTATE:
                    sb->setDynamics(nA, TruthValue{0.40, 0.25}, 1.0);
                    beforeCue = "mutate explore rule " + cA;
                    break;
                case ActionOpcode::MOSES_CROSSOVER:
                    sb->addLink(AtomType::IMPLICATION, {nA, nB});
                    sb->addLink(AtomType::IMPLICATION, {nB, nC});
                    beforeCue = "crossover combine deme " + cA;
                    break;
                case ActionOpcode::MOSES_SCORE:
                    sb->addLink(AtomType::IMPLICATION, {nA, nB});
                    beforeCue = "score fitness evaluate " + cA;
                    break;
                case ActionOpcode::MOSES_PROMOTE:
                    sb->setDynamics(nA, TruthValue{0.94, 0.92}, 1.0);
                    sb->addLink(AtomType::IMPLICATION, {nA, nB});
                    beforeCue = "promote verified rule " + cA;
                    break;
                case ActionOpcode::MEM_RECALL:
                    sb->addNode(AtomType::CONCEPT, "Percept:cue_" + cA)->setSTI(0.82);
                    beforeCue = "recall episode " + cA;
                    break;
                case ActionOpcode::MEM_CONSOLIDATE:
                    nA->setSTI(0.88);
                    beforeCue = "consolidate longterm " + cA;
                    break;
                case ActionOpcode::MEM_COMPRESS:
                    sb->addNode(AtomType::CONCEPT, "Episode:e1_" + cA);
                    sb->addNode(AtomType::CONCEPT, "Episode:e2_" + cB);
                    beforeCue = "compress episodes " + cA;
                    break;
                case ActionOpcode::PSI_MODULATE_AROUSAL:
                    sb->assertContradiction(nA, nB, 0.88);
                    nA->setSTI(0.92);
                    beforeCue = "psi arousal alert " + cA;
                    break;
                case ActionOpcode::PSI_SET_RESOLUTION:
                    sb->setDynamics(nA, TruthValue{0.50, 0.22}, 1.0);
                    beforeCue = "psi certainty resolution " + cA;
                    break;
                case ActionOpcode::PSI_SELECT_DEMAND:
                    sb->addNode(AtomType::CONCEPT, "Percept:social_" + cA)->setSTI(0.82);
                    beforeCue = "psi demand urge " + cA;
                    break;
                case ActionOpcode::PSI_COMMIT_GOAL:
                    sb->addNode(AtomType::CONCEPT, "Goal:" + cA)->setSTI(0.92);
                    sb->setDynamics(nA, TruthValue{0.88, 0.85}, 1.0);
                    beforeCue = "psi commit goal " + cA;
                    break;
                case ActionOpcode::GHOST_MATCH_RULE:
                    sb->addNode(AtomType::CONCEPT, "Percept:hello_" + cA)->setSTI(0.85);
                    beforeCue = "ghost greeting rule " + cA;
                    break;
                case ActionOpcode::GHOST_REJOINDER:
                    sb->addNode(AtomType::STATE, "GhostRejoinder:" + cA);
                    beforeCue = "ghost followup rejoinder " + cA;
                    break;
                case ActionOpcode::GHOST_QUERY_KB:
                    sb->addLink(AtomType::INHERITANCE, {nA, nB});
                    beforeCue = "ghost query kb inherits " + cA + " " + cB;
                    break;
                case ActionOpcode::GHOST_UTTER:
                    sb->setDynamics(nA, TruthValue{0.90, 0.88}, 1.0);
                    beforeCue = "ghost respond utter " + cA;
                    break;
                case ActionOpcode::EVA_GAZE_AT:
                    sb->addNode(AtomType::CONCEPT, "Percept:target_" + cA)->setSTI(0.92);
                    beforeCue = "eva gaze attend " + cA;
                    break;
                case ActionOpcode::EVA_EXPRESS:
                    sb->assertContradiction(nA, nB, 0.70);
                    beforeCue = "eva express affect " + cA;
                    break;
                case ActionOpcode::EVA_GESTURE:
                    sb->addNode(AtomType::CONCEPT, "Goal:greet_" + cA)->setSTI(0.88);
                    beforeCue = "eva gesture wave nod " + cA;
                    break;
                case ActionOpcode::EVA_SPEAK_SYNC:
                    sb->addNode(AtomType::STATE, "SpeechTurn:" + cA);
                    sb->setDynamics(nA, TruthValue{0.90, 0.86}, 1.0);
                    beforeCue = "eva speak prosody sync " + cA;
                    break;
                default:
                    beforeCue = "route handoff " + opTag + " " + cA;
                    break;
            }

            // Encode genuine pre-action AtomStore state
            std::vector<float> sBefore = encodeAtomSpace(*sb, beforeCue, stateDim);

            // 2. Execute the ACTUAL symbolic operation inside the sandbox AtomStore
            switch (op) {
                case ActionOpcode::AS_QUERY:
                    if (auto found = sb->getNode(AtomType::CONCEPT, cA)) sb->boostSTI(found, 0.75);
                    break;
                case ActionOpcode::AS_BIND: {
                    auto varX = sb->addNode(AtomType::VARIABLE, "?X");
                    auto pat = sb->addLink(AtomType::INHERITANCE, {varX, nB});
                    auto bindings = sbReason.matchPattern(pat);
                    sb->boostSTI(nA, 0.65 + 0.05 * static_cast<double>(bindings.size()));
                    break;
                }
                case ActionOpcode::AS_INHERIT:
                    sb->addLink(AtomType::INHERITANCE, {nB, nC});
                    break;
                case ActionOpcode::AS_EVAL: {
                    auto p = sb->addNode(AtomType::PREDICATE, "observes");
                    auto l = sb->addLink(AtomType::LIST, {nA, nB});
                    sb->addLink(AtomType::EVALUATION, {p, l});
                    break;
                }
                case ActionOpcode::AS_SIMILARITY:
                    sb->addLink(AtomType::SIMILARITY, {nB, nC});
                    break;
                case ActionOpcode::AS_FORGET:
                    if (auto stale = sb->getNode(AtomType::CONCEPT, "StaleNoise:" + std::to_string(k))) {
                        sb->remove(stale);
                    }
                    break;
                case ActionOpcode::PLN_DEDUCE:
                case ActionOpcode::PLN_PROVE: {
                    auto pr = sbReason.proveInherits(cA, cC);
                    if (pr.proved) {
                        auto lnk = sb->addLink(AtomType::INHERITANCE, {nA, nC});
                        sb->setTV(lnk, TruthValue{pr.strength, pr.confidence});
                    }
                    break;
                }
                case ActionOpcode::PLN_ABDUCE: {
                    auto hyp = sb->addLink(AtomType::IMPLICATION, {nA, nB});
                    sb->setDynamics(hyp, TruthValue{0.72, 0.55}, 0.8, RecordKind::HYPOTHESIS);
                    break;
                }
                case ActionOpcode::PLN_INDUCE: {
                    auto gen = sb->addLink(AtomType::IMPLICATION, {nA, nC});
                    sb->setDynamics(gen, TruthValue{0.80, 0.65}, 0.9, RecordKind::HYPOTHESIS);
                    break;
                }
                case ActionOpcode::PLN_REVISE:
                    sb->stepPhysics(0.25);
                    break;
                case ActionOpcode::ECAN_STIMULATE:
                    sb->boostSTI(nA, 0.90);
                    break;
                case ActionOpcode::ECAN_SPREAD:
                    sb->boostSTI(nB, std::min(1.0, nB->sti() + 0.45 * nA->sti()));
                    nA->setSTI(nA->sti() * 0.78);
                    break;
                case ActionOpcode::ECAN_FOCUS:
                    sb->boostSTI(nA, 0.96);
                    sb->stepPhysics(0.10);
                    break;
                case ActionOpcode::ECAN_DECAY:
                    nA->setSTI(nA->sti() * 0.65);
                    nB->setSTI(nB->sti() * 0.65);
                    nC->setSTI(nC->sti() * 0.65);
                    break;
                case ActionOpcode::MOSES_MUTATE:
                case ActionOpcode::MOSES_CROSSOVER:
                case ActionOpcode::MOSES_SCORE:
                case ActionOpcode::MOSES_PROMOTE: {
                    auto ruleLnk = sb->addLink(AtomType::IMPLICATION, {nA, nC});
                    sb->setDynamics(ruleLnk, TruthValue{0.88, 0.80}, 1.0, RecordKind::HYPOTHESIS);
                    sb->stepPhysics(0.10);
                    break;
                }
                case ActionOpcode::MEM_RECALL:
                case ActionOpcode::MEM_CONSOLIDATE:
                    nA->setLTI(std::min(1.0, nA->lti() + 0.25));
                    sb->boostSTI(nA, 0.85);
                    break;
                case ActionOpcode::MEM_COMPRESS:
                    if (auto e2 = sb->getNode(AtomType::CONCEPT, "Episode:e2_" + cB)) {
                        sb->remove(e2);
                    }
                    sb->addNode(AtomType::STATE, "Summary:" + cA);
                    break;
                default:
                    // OpenPsi / GHOST / Eva / ROUTE_LATENT real state transitions
                    sb->addNode(AtomType::STATE, opTag + ":" + cA);
                    sb->stepPhysics(0.15);
                    break;
            }

            // 3. Encode genuine post-action AtomStore state (zero fabricated deltas)
            std::vector<float> sAfter = encodeAtomSpace(*sb, beforeCue, stateDim);

            ActionTrace tr;
            tr.stateBefore = std::move(sBefore);
            tr.op          = op;
            tr.stateAfter  = std::move(sAfter);
            tr.reward      = 1.0f;
            traces.push_back(std::move(tr));
        }
    }

    return traces;
}

PretrainReport AtomSpaceTraceHarvester::pretrainSubsystem(const AtomStore& store,
                                                          const ReasoningEngine& reasoning,
                                                          SubsystemCortexBank& bank,
                                                          SubsystemId sub,
                                                          size_t epochs,
                                                          float lr) {
    auto t0 = std::chrono::steady_clock::now();
    auto& specialist = bank.net(sub);
    auto traces = harvestTraces(store, reasoning, sub, specialist.inputDim(), 8);
    auto stats  = specialist.trainDataset(traces, epochs, lr);
    auto t1 = std::chrono::steady_clock::now();

    PretrainReport rep;
    rep.subsystem       = sub;
    rep.tracesHarvested = traces.size();
    rep.epochs          = epochs;
    rep.initialLoss     = stats.initialLoss;
    rep.finalLoss       = stats.finalLoss;
    rep.initialAcc      = stats.initialAcc;
    rep.finalAcc        = stats.finalAcc;
    rep.finalReconMse   = stats.finalReconMse;
    rep.elapsedMs       = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return rep;
}

std::vector<PretrainReport> AtomSpaceTraceHarvester::pretrainAll(
    const AtomStore& store,
    const ReasoningEngine& reasoning,
    SubsystemCortexBank& bank,
    size_t epochs,
    float lr) {

    std::vector<PretrainReport> reports;
    reports.reserve(static_cast<size_t>(SubsystemId::COUNT));
    for (size_t i = 0; i < static_cast<size_t>(SubsystemId::COUNT); ++i) {
        reports.push_back(pretrainSubsystem(store, reasoning, bank,
                                            static_cast<SubsystemId>(i), epochs, lr));
    }
    return reports;
}

} // namespace cog0
