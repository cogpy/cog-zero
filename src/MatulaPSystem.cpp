/*
 * src/MatulaPSystem.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++11 zero-dependency implementation of:
 *   - MatulaCore (primes, A000081, A000055, sigma, gamma, Connes-Kreimer)
 *   - ShapeInterner (hybrid Merkle-Matula canonical shape IDs)
 *   - SoATreeTensorArena (generational uint32_t handles + TV-free fp32 SoA slabs)
 *   - ButcherTableau (exact B-series elementary weights & RK order verification)
 *   - MembranePSystem (S-expr membranes, planted B-series ESN ridges, adjoint
 *     backprop into differentiable production rules, lock-free sibling parallelism,
 *     and live adaptive RK tableau compilation).
 */

#include "cog0/MatulaPSystem.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <sstream>
#include <stdexcept>
#include <thread>

namespace cog0 {
namespace matula {

namespace {

// -------------------------------------------------------------------------
// Fast splitmix64 & FNV-1a (C++11 pure)

uint64_t mix64(uint64_t x) {
    x ^= x >> 30;
    x *= 0xbf58476d1ce4e5b9ULL;
    x ^= x >> 27;
    x *= 0x94d049bb133111ebULL;
    x ^= x >> 31;
    return x;
}

uint64_t fnv1a64(const std::string& s) {
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < s.size(); ++i) {
        h ^= static_cast<uint64_t>(static_cast<unsigned char>(s[i]));
        h *= 1099511628211ULL;
    }
    return h;
}

// -------------------------------------------------------------------------
// Prime table singleton (thread-safe in C++11 via static local init)

struct PrimeTable {
    static const uint32_t kMaxSieve = 120000u; // > 11,300 primes
    std::vector<uint64_t> primes;              // 1-indexed via primes[k - 1]
    std::vector<uint32_t> indexOf;             // indexOf[p] = 1-based prime index, 0 if composite

    PrimeTable() : indexOf(kMaxSieve + 1u, 0u) {
        std::vector<uint8_t> isComp(kMaxSieve + 1u, 0u);
        primes.reserve(11500u);
        for (uint32_t i = 2u; i <= kMaxSieve; ++i) {
            if (!isComp[i]) {
                primes.push_back(static_cast<uint64_t>(i));
                indexOf[i] = static_cast<uint32_t>(primes.size());
                if (static_cast<uint64_t>(i) * i <= kMaxSieve) {
                    for (uint32_t j = i * i; j <= kMaxSieve; j += i) {
                        isComp[j] = 1u;
                    }
                }
            }
        }
    }
};

const PrimeTable& primeTable() {
    static const PrimeTable tbl;
    return tbl;
}

uint64_t factorial(size_t n) {
    uint64_t f = 1u;
    for (size_t i = 2u; i <= n; ++i) f *= static_cast<uint64_t>(i);
    return f;
}

uint64_t intPow(uint64_t base, size_t exp) {
    uint64_t res = 1u;
    for (size_t i = 0u; i < exp; ++i) res *= base;
    return res;
}

// Reconstruct undirected adjacency list from Matula number m for free-tree canonicalization
void buildUndirectedAdj(uint64_t m, int parentIdx, std::vector<std::vector<int> >& adj) {
    int myIdx = static_cast<int>(adj.size());
    adj.push_back(std::vector<int>());
    if (parentIdx >= 0) {
        adj[myIdx].push_back(parentIdx);
        adj[parentIdx].push_back(myIdx);
    }
    std::vector<uint64_t> ch = MatulaCore::children(m);
    for (size_t i = 0; i < ch.size(); ++i) {
        buildUndirectedAdj(ch[i], myIdx, adj);
    }
}

uint64_t rootedMatulaFromAdj(int u, int parent, const std::vector<std::vector<int> >& adj) {
    std::vector<uint64_t> sub;
    for (size_t i = 0; i < adj[u].size(); ++i) {
        int v = adj[u][i];
        if (v == parent) continue;
        uint64_t mv = rootedMatulaFromAdj(v, u, adj);
        if (mv == 0u) return 0u;
        sub.push_back(mv);
    }
    if (sub.empty()) return 1u;
    return MatulaCore::graft(sub);
}

// Polynomial coefficients of d^k/dz^k tanh(z) in powers of t = tanh(z):
//   P_0(t) = t
//   P_k(t) = (1 - t^2) * P'_{k-1}(t)
float evalTanhDerivK(size_t k, float t) {
    if (k == 0u) return t;
    if (k == 1u) return 1.0f - t * t;
    if (k == 2u) return -2.0f * t * (1.0f - t * t);
    if (k == 3u) return -2.0f * (1.0f - t * t) * (1.0f - 3.0f * t * t);

    // General exact recurrence for arbitrary k >= 4
    std::vector<double> poly(2u, 0.0);
    poly[1] = 1.0; // P_0(t) = t
    for (size_t step = 0u; step < k; ++step) {
        std::vector<double> deriv(poly.size() > 1u ? poly.size() - 1u : 1u, 0.0);
        for (size_t i = 1u; i < poly.size(); ++i) {
            deriv[i - 1u] = static_cast<double>(i) * poly[i];
        }
        std::vector<double> next(deriv.size() + 2u, 0.0);
        for (size_t i = 0u; i < deriv.size(); ++i) {
            next[i]      += deriv[i];
            next[i + 2u] -= deriv[i];
        }
        poly.swap(next);
    }
    double val = 0.0;
    double td = static_cast<double>(t);
    for (size_t i = poly.size(); i > 0u; --i) {
        val = val * td + poly[i - 1u];
    }
    return static_cast<float>(val);
}

float sigmoidf(float x) {
    if (x >= 0.0f) {
        float z = std::exp(-x);
        return 1.0f / (1.0f + z);
    }
    float z = std::exp(x);
    return z / (1.0f + z);
}

} // anonymous namespace

// =========================================================================
// 1. MatulaCore
// =========================================================================

uint64_t MatulaCore::nthPrime(uint64_t k) {
    const PrimeTable& tbl = primeTable();
    if (k == 0u || k > tbl.primes.size()) return 0u;
    return tbl.primes[static_cast<size_t>(k - 1u)];
}

uint64_t MatulaCore::primeIndex(uint64_t p) {
    const PrimeTable& tbl = primeTable();
    if (p <= PrimeTable::kMaxSieve) {
        return static_cast<uint64_t>(tbl.indexOf[static_cast<size_t>(p)]);
    }
    return 0u;
}

uint64_t MatulaCore::graft(const std::vector<uint64_t>& childMatulas) {
    uint64_t prod = 1u;
    const uint64_t kMax = std::numeric_limits<uint64_t>::max();
    for (size_t i = 0; i < childMatulas.size(); ++i) {
        uint64_t p = nthPrime(childMatulas[i]);
        if (p == 0u) return 0u;
        if (prod > kMax / p) return 0u; // overflow guard
        prod *= p;
    }
    return prod;
}

std::vector<uint64_t> MatulaCore::children(uint64_t m) {
    std::vector<uint64_t> out;
    if (m <= 1u) return out;
    const PrimeTable& tbl = primeTable();
    uint64_t rem = m;
    for (size_t i = 0; i < tbl.primes.size(); ++i) {
        uint64_t p = tbl.primes[i];
        if (p * p > rem) break;
        while (rem % p == 0u) {
            out.push_back(static_cast<uint64_t>(i + 1u));
            rem /= p;
        }
    }
    if (rem > 1u) {
        uint64_t idx = primeIndex(rem);
        if (idx > 0u) out.push_back(idx);
    }
    std::sort(out.begin(), out.end());
    return out;
}

size_t MatulaCore::treeOrder(uint64_t m) {
    if (m == 0u) return 0u;
    if (m == 1u) return 1u;
    std::vector<uint64_t> ch = children(m);
    size_t ord = 1u;
    for (size_t i = 0; i < ch.size(); ++i) {
        ord += treeOrder(ch[i]);
    }
    return ord;
}

uint64_t MatulaCore::treeSymmetry(uint64_t m) {
    if (m <= 1u) return 1u;
    std::vector<uint64_t> ch = children(m);
    uint64_t sym = 1u;
    size_t i = 0u;
    while (i < ch.size()) {
        size_t j = i + 1u;
        while (j < ch.size() && ch[j] == ch[i]) ++j;
        size_t mult = j - i;
        uint64_t subSym = treeSymmetry(ch[i]);
        sym *= factorial(mult) * intPow(subSym, mult);
        i = j;
    }
    return sym;
}

uint64_t MatulaCore::treeDensity(uint64_t m) {
    if (m <= 1u) return 1u;
    std::vector<uint64_t> ch = children(m);
    uint64_t dens = static_cast<uint64_t>(treeOrder(m));
    for (size_t i = 0; i < ch.size(); ++i) {
        dens *= treeDensity(ch[i]);
    }
    return dens;
}

std::string MatulaCore::toSExpr(uint64_t m) {
    if (m == 0u) return "";
    if (m == 1u) return "()";
    std::vector<uint64_t> ch = children(m);
    std::string s = "(";
    for (size_t i = 0; i < ch.size(); ++i) {
        s += toSExpr(ch[i]);
    }
    s += ")";
    return s;
}

namespace {
uint64_t parseMatulaRec(const std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r'))
        ++pos;
    if (pos >= s.size() || s[pos] != '(') return 0u;
    ++pos;
    std::vector<uint64_t> ch;
    while (pos < s.size()) {
        while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r'))
            ++pos;
        if (pos >= s.size()) return 0u;
        if (s[pos] == ')') {
            ++pos;
            return ch.empty() ? 1u : MatulaCore::graft(ch);
        }
        uint64_t sub = parseMatulaRec(s, pos);
        if (sub == 0u) return 0u;
        ch.push_back(sub);
    }
    return 0u;
}
} // anonymous namespace

uint64_t MatulaCore::fromSExpr(const std::string& sexpr) {
    size_t pos = 0u;
    return parseMatulaRec(sexpr, pos);
}

namespace {
void genForestPartitions(size_t remOrder,
                         size_t maxChildOrder,
                         size_t minTreeIdxInMaxOrder,
                         const std::vector<std::vector<uint64_t> >& byOrder,
                         std::vector<uint64_t>& cur,
                         std::vector<uint64_t>& out) {
    if (remOrder == 0u) {
        uint64_t m = MatulaCore::graft(cur);
        if (m > 0u) out.push_back(m);
        return;
    }
    size_t topOrd = std::min(remOrder, maxChildOrder);
    for (size_t ord = topOrd; ord >= 1u; --ord) {
        const std::vector<uint64_t>& trees = byOrder[ord];
        size_t startIdx = (ord == maxChildOrder) ? minTreeIdxInMaxOrder : 0u;
        for (size_t idx = startIdx; idx < trees.size(); ++idx) {
            cur.push_back(trees[idx]);
            genForestPartitions(remOrder - ord, ord, idx, byOrder, cur, out);
            cur.pop_back();
        }
    }
}
} // anonymous namespace

std::vector<uint64_t> MatulaCore::enumerateA000081(size_t order) {
    if (order == 0u) return std::vector<uint64_t>();
    std::vector<std::vector<uint64_t> > byOrder(order + 1u);
    byOrder[1].push_back(1u);
    for (size_t n = 2u; n <= order; ++n) {
        std::vector<uint64_t> cur;
        genForestPartitions(n - 1u, n - 1u, 0u, byOrder, cur, byOrder[n]);
        std::sort(byOrder[n].begin(), byOrder[n].end());
    }
    return byOrder[order];
}

uint64_t MatulaCore::freeTreeCanonical(uint64_t m) {
    if (m <= 2u) return m;
    std::vector<std::vector<int> > adj;
    buildUndirectedAdj(m, -1, adj);
    uint64_t best = std::numeric_limits<uint64_t>::max();
    for (size_t r = 0; r < adj.size(); ++r) {
        uint64_t cand = rootedMatulaFromAdj(static_cast<int>(r), -1, adj);
        if (cand > 0u && cand < best) best = cand;
    }
    return (best == std::numeric_limits<uint64_t>::max()) ? m : best;
}

std::vector<MatulaCore::CutTerm> MatulaCore::connesKreimerCoproduct(uint64_t m) {
    std::vector<CutTerm> result;
    if (m == 0u) return result;
    if (m == 1u) {
        CutTerm emptyCut;
        emptyCut.trunk = 1u;
        result.push_back(emptyCut);

        CutTerm fullCut;
        fullCut.prunedForest.push_back(1u);
        fullCut.trunk = 0u;
        result.push_back(fullCut);
        return result;
    }

    // Full cut (prunes entire tree m, leaving empty trunk 0)
    CutTerm fullCut;
    fullCut.prunedForest.push_back(m);
    fullCut.trunk = 0u;
    result.push_back(fullCut);

    // Cartesian product over admissible cuts of each child subtree
    std::vector<uint64_t> ch = children(m);
    std::vector<std::vector<CutTerm> > childCuts(ch.size());
    for (size_t i = 0; i < ch.size(); ++i) {
        childCuts[i] = connesKreimerCoproduct(ch[i]);
    }

    // Accumulate combinations (prunedForest, remainingChildTrunks)
    struct Partial {
        std::vector<uint64_t> pruned;
        std::vector<uint64_t> keptChildren;
    };
    std::vector<Partial> cur(1u);
    for (size_t i = 0; i < childCuts.size(); ++i) {
        std::vector<Partial> next;
        next.reserve(cur.size() * childCuts[i].size());
        for (size_t a = 0; a < cur.size(); ++a) {
            for (size_t b = 0; b < childCuts[i].size(); ++b) {
                Partial p = cur[a];
                const CutTerm& ct = childCuts[i][b];
                for (size_t k = 0; k < ct.prunedForest.size(); ++k) {
                    p.pruned.push_back(ct.prunedForest[k]);
                }
                if (ct.trunk > 0u) {
                    p.keptChildren.push_back(ct.trunk);
                }
                next.push_back(p);
            }
        }
        cur.swap(next);
    }

    for (size_t i = 0; i < cur.size(); ++i) {
        CutTerm term;
        term.prunedForest = cur[i].pruned;
        std::sort(term.prunedForest.begin(), term.prunedForest.end());
        term.trunk = cur[i].keptChildren.empty() ? 1u : graft(cur[i].keptChildren);
        result.push_back(term);
    }
    return result;
}

// =========================================================================
// 2. ShapeInterner (Hybrid Merkle-Matula)
// =========================================================================

ShapeInterner::ShapeInterner() : _table(64u), _used(0u) {}

uint64_t ShapeInterner::computeKeyHash(uint16_t typeTag,
                                       const std::vector<uint32_t>& sortedChildren) const {
    uint64_t h = mix64(static_cast<uint64_t>(typeTag) * 0x9e3779b97f4a7c15ULL ^
                       static_cast<uint64_t>(sortedChildren.size()));
    for (size_t i = 0; i < sortedChildren.size(); ++i) {
        h ^= mix64(static_cast<uint64_t>(sortedChildren[i]) + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2));
    }
    return h ? h : 1u;
}

void ShapeInterner::rehash(size_t newCap) {
    std::vector<Entry> nt(newCap);
    size_t mask = newCap - 1u;
    for (size_t i = 0; i < _table.size(); ++i) {
        if (!_table[i].occupied) continue;
        size_t pos = static_cast<size_t>(_table[i].hash) & mask;
        while (nt[pos].occupied) pos = (pos + 1u) & mask;
        nt[pos] = _table[i];
    }
    _table.swap(nt);
}

uint32_t ShapeInterner::internLeaf(uint16_t typeTag) {
    return internBranch(typeTag, std::vector<uint32_t>());
}

uint32_t ShapeInterner::internBranch(uint16_t typeTag, std::vector<uint32_t> childShapeIds) {
    std::sort(childShapeIds.begin(), childShapeIds.end());
    uint64_t h = computeKeyHash(typeTag, childShapeIds);

    if ((_used + 1u) * 10u >= _table.size() * 7u) {
        rehash(_table.size() * 2u);
    }
    size_t mask = _table.size() - 1u;
    size_t pos = static_cast<size_t>(h) & mask;
    while (_table[pos].occupied) {
        if (_table[pos].hash == h) {
            const ShapeDescriptor& d = _shapes[_table[pos].shapeId];
            if (d.typeTag == typeTag && d.childShapeIds == childShapeIds) {
                return d.shapeId;
            }
        }
        pos = (pos + 1u) & mask;
    }

    ShapeDescriptor desc;
    desc.shapeId       = static_cast<uint32_t>(_shapes.size());
    desc.typeTag       = typeTag;
    desc.arity         = static_cast<uint16_t>(childShapeIds.size());
    desc.canonicalHash = h;
    desc.childShapeIds = childShapeIds;

    if (childShapeIds.empty()) {
        desc.matulaId = 1u;
    } else {
        std::vector<uint64_t> childMat;
        childMat.reserve(childShapeIds.size());
        bool exact = true;
        for (size_t i = 0; i < childShapeIds.size(); ++i) {
            uint64_t cm = _shapes[childShapeIds[i]].matulaId;
            if (cm == 0u) { exact = false; break; }
            childMat.push_back(cm);
        }
        desc.matulaId = exact ? MatulaCore::graft(childMat) : 0u;
    }

    _shapes.push_back(desc);
    _table[pos].hash     = h;
    _table[pos].shapeId  = desc.shapeId;
    _table[pos].occupied = true;
    ++_used;
    return desc.shapeId;
}

const ShapeDescriptor& ShapeInterner::descriptor(uint32_t shapeId) const {
    return _shapes[shapeId];
}

// =========================================================================
// 3. SoATreeTensorArena
// =========================================================================

SoATreeTensorArena::SoATreeTensorArena(uint32_t tensorDim)
    : _dim(tensorDim > 0u ? tensorDim : 16u)
    , _liveCount(0u)
    , _leafTable(256u)
    , _leafUsed(0u)
{}

uint64_t SoATreeTensorArena::hashLeafKey(uint16_t typeTag, const std::string& name) const {
    uint64_t h = fnv1a64(name) ^ mix64(static_cast<uint64_t>(typeTag) + 1315423911ULL);
    return h ? h : 1u;
}

void SoATreeTensorArena::rehashLeafTable(size_t newCap) {
    std::vector<LeafBucket> nt(newCap);
    size_t mask = newCap - 1u;
    for (size_t i = 0; i < _leafTable.size(); ++i) {
        if (_leafTable[i].state != 1u) continue;
        size_t pos = static_cast<size_t>(_leafTable[i].hash) & mask;
        while (nt[pos].state == 1u) pos = (pos + 1u) & mask;
        nt[pos] = _leafTable[i];
    }
    _leafTable.swap(nt);
}

uint32_t SoATreeTensorArena::lookupLeafSlot(uint16_t typeTag, const std::string& name, uint64_t h) const {
    size_t mask = _leafTable.size() - 1u;
    size_t pos  = static_cast<size_t>(h) & mask;
    while (_leafTable[pos].state != 0u) {
        if (_leafTable[pos].state == 1u && _leafTable[pos].hash == h) {
            uint32_t sid = _leafTable[pos].slotId;
            if (_slots[sid].alive && _slots[sid].typeTag == typeTag && _slots[sid].name == name) {
                return sid;
            }
        }
        pos = (pos + 1u) & mask;
    }
    return 0xFFFFFFFFu;
}

void SoATreeTensorArena::insertLeafSlot(uint64_t h, uint32_t slotId) {
    if ((_leafUsed + 1u) * 10u >= _leafTable.size() * 6u) {
        rehashLeafTable(_leafTable.size() * 2u);
    }
    size_t mask = _leafTable.size() - 1u;
    size_t pos  = static_cast<size_t>(h) & mask;
    size_t firstTomb = _leafTable.size();
    while (_leafTable[pos].state != 0u) {
        if (_leafTable[pos].state == 2u && firstTomb == _leafTable.size()) {
            firstTomb = pos;
        }
        pos = (pos + 1u) & mask;
    }
    size_t dst = (firstTomb < _leafTable.size()) ? firstTomb : pos;
    _leafTable[dst].hash   = h;
    _leafTable[dst].slotId = slotId;
    _leafTable[dst].state  = 1u;
    ++_leafUsed;
}

void SoATreeTensorArena::eraseLeafSlot(uint64_t h, uint32_t slotId) {
    size_t mask = _leafTable.size() - 1u;
    size_t pos  = static_cast<size_t>(h) & mask;
    while (_leafTable[pos].state != 0u) {
        if (_leafTable[pos].state == 1u && _leafTable[pos].hash == h &&
            _leafTable[pos].slotId == slotId) {
            _leafTable[pos].state = 2u; // tombstone
            if (_leafUsed > 0u) --_leafUsed;
            return;
        }
        pos = (pos + 1u) & mask;
    }
}

uint32_t SoATreeTensorArena::allocSlot() {
    if (!_freeSlots.empty()) {
        uint32_t id = _freeSlots.back();
        _freeSlots.pop_back();
        return id;
    }
    uint32_t id = static_cast<uint32_t>(_slots.size());
    _slots.push_back(SlotMeta());
    return id;
}

ShapeSlab& SoATreeTensorArena::ensureSlab(uint32_t shapeId) {
    if (_slabs.size() <= shapeId) {
        _slabs.resize(static_cast<size_t>(shapeId) + 1u);
    }
    ShapeSlab& sl = _slabs[shapeId];
    if (sl.dim == 0u) {
        const ShapeDescriptor& desc = _interner.descriptor(shapeId);
        sl.shapeId  = shapeId;
        sl.matulaId = desc.matulaId;
        sl.arity    = desc.arity;
        sl.dim      = _dim;
    }
    return sl;
}

void SoATreeTensorArena::initDeterministicTensor(float* dst, uint64_t seed) const {
    uint64_t s = mix64(seed);
    float normSq = 0.0f;
    for (uint32_t i = 0u; i < _dim; ++i) {
        s = mix64(s + 0x9e3779b97f4a7c15ULL);
        // Map to [-1, 1]
        float v = static_cast<float>(static_cast<int32_t>(s >> 33)) / 1073741824.0f;
        dst[i] = v;
        normSq += v * v;
    }
    float invNorm = (normSq > 1e-12f) ? (1.0f / std::sqrt(normSq)) : 1.0f;
    for (uint32_t i = 0u; i < _dim; ++i) dst[i] *= invNorm;
}

Handle SoATreeTensorArena::addLeaf(uint16_t typeTag, const std::string& name) {
    uint64_t h = hashLeafKey(typeTag, name);
    uint32_t existing = lookupLeafSlot(typeTag, name, h);
    if (existing != 0xFFFFFFFFu) {
        return Handle(existing, _slots[existing].generation);
    }

    uint32_t shapeId = _interner.internLeaf(typeTag);
    uint32_t slotId  = allocSlot();
    ShapeSlab& sl    = ensureSlab(shapeId);
    uint32_t row     = static_cast<uint32_t>(sl.slotIds.size());

    sl.slotIds.push_back(slotId);
    sl.tensors.resize(static_cast<size_t>(row + 1u) * _dim, 0.0f);
    initDeterministicTensor(&sl.tensors[static_cast<size_t>(row) * _dim], h);

    SlotMeta& sm = _slots[slotId];
    sm.shapeId   = shapeId;
    sm.slabRow   = row;
    sm.typeTag   = typeTag;
    sm.alive     = true;
    sm.nameHash  = h;
    sm.name      = name;

    insertLeafSlot(h, slotId);
    ++_liveCount;
    return Handle(slotId, sm.generation);
}

Handle SoATreeTensorArena::findLeaf(uint16_t typeTag, const std::string& name) const {
    uint64_t h = hashLeafKey(typeTag, name);
    uint32_t sid = lookupLeafSlot(typeTag, name, h);
    if (sid == 0xFFFFFFFFu) return Handle();
    return Handle(sid, _slots[sid].generation);
}

Handle SoATreeTensorArena::addBranch(uint16_t typeTag, const std::vector<Handle>& children) {
    if (children.empty()) return Handle();
    std::vector<uint32_t> childShapes;
    childShapes.reserve(children.size());
    for (size_t i = 0; i < children.size(); ++i) {
        if (!isAlive(children[i])) return Handle();
        childShapes.push_back(_slots[children[i].index].shapeId);
    }

    uint32_t shapeId = _interner.internBranch(typeTag, childShapes);
    uint32_t slotId  = allocSlot();
    ShapeSlab& sl    = ensureSlab(shapeId);
    uint32_t row     = static_cast<uint32_t>(sl.slotIds.size());

    sl.slotIds.push_back(slotId);
    sl.tensors.resize(static_cast<size_t>(row + 1u) * _dim, 0.0f);
    for (size_t i = 0; i < children.size(); ++i) {
        sl.childSlots.push_back(children[i].index);
    }

    // Initialize branch tensor from initial contraction of its children
    float* dst = &sl.tensors[static_cast<size_t>(row) * _dim];
    for (uint32_t d = 0u; d < _dim; ++d) dst[d] = 1.0f;
    for (size_t c = 0; c < children.size(); ++c) {
        const float* cp = tensorPtr(children[c]);
        if (!cp) continue;
        for (uint32_t d = 0u; d < _dim; ++d) {
            dst[d] *= (0.5f + cp[d]);
        }
    }
    float normSq = 0.0f;
    for (uint32_t d = 0u; d < _dim; ++d) normSq += dst[d] * dst[d];
    float invN = (normSq > 1e-12f) ? (1.0f / std::sqrt(normSq)) : 1.0f;
    for (uint32_t d = 0u; d < _dim; ++d) dst[d] *= invN;

    SlotMeta& sm = _slots[slotId];
    sm.shapeId   = shapeId;
    sm.slabRow   = row;
    sm.typeTag   = typeTag;
    sm.alive     = true;
    sm.nameHash  = 0u;
    sm.name.clear();

    ++_liveCount;
    return Handle(slotId, sm.generation);
}

bool SoATreeTensorArena::remove(Handle h) {
    if (!isAlive(h)) return false;
    SlotMeta& sm = _slots[h.index];
    ShapeSlab& sl = _slabs[sm.shapeId];

    if (sl.arity == 0u && sm.nameHash != 0u) {
        eraseLeafSlot(sm.nameHash, h.index);
    }

    // O(1) swap-and-pop inside SoA slab
    uint32_t row     = sm.slabRow;
    uint32_t lastRow = static_cast<uint32_t>(sl.slotIds.size() - 1u);
    if (row != lastRow) {
        uint32_t movedSlot = sl.slotIds[lastRow];
        sl.slotIds[row] = movedSlot;
        std::memcpy(&sl.tensors[static_cast<size_t>(row) * _dim],
                    &sl.tensors[static_cast<size_t>(lastRow) * _dim],
                    static_cast<size_t>(_dim) * sizeof(float));
        if (sl.arity > 0u) {
            std::memcpy(&sl.childSlots[static_cast<size_t>(row) * sl.arity],
                        &sl.childSlots[static_cast<size_t>(lastRow) * sl.arity],
                        static_cast<size_t>(sl.arity) * sizeof(uint32_t));
        }
        _slots[movedSlot].slabRow = row;
    }
    sl.slotIds.pop_back();
    sl.tensors.resize(sl.slotIds.size() * _dim);
    if (sl.arity > 0u) {
        sl.childSlots.resize(sl.slotIds.size() * sl.arity);
    }

    sm.alive = false;
    ++sm.generation; // invalidates all stale copies of handle h (ABA-safe!)
    sm.name.clear();
    _freeSlots.push_back(h.index);
    --_liveCount;
    return true;
}

bool SoATreeTensorArena::isAlive(Handle h) const {
    return h.index < _slots.size() &&
           _slots[h.index].alive &&
           _slots[h.index].generation == h.generation;
}

float* SoATreeTensorArena::tensorPtr(Handle h) {
    if (!isAlive(h)) return NULL;
    const SlotMeta& sm = _slots[h.index];
    ShapeSlab& sl = _slabs[sm.shapeId];
    return &sl.tensors[static_cast<size_t>(sm.slabRow) * _dim];
}

const float* SoATreeTensorArena::tensorPtr(Handle h) const {
    if (!isAlive(h)) return NULL;
    const SlotMeta& sm = _slots[h.index];
    const ShapeSlab& sl = _slabs[sm.shapeId];
    return &sl.tensors[static_cast<size_t>(sm.slabRow) * _dim];
}

uint32_t SoATreeTensorArena::shapeOf(Handle h) const {
    return isAlive(h) ? _slots[h.index].shapeId : 0xFFFFFFFFu;
}

uint64_t SoATreeTensorArena::matulaOf(Handle h) const {
    return isAlive(h) ? _interner.descriptor(_slots[h.index].shapeId).matulaId : 0u;
}

const std::string& SoATreeTensorArena::nameOf(Handle h) const {
    static const std::string kEmpty;
    return isAlive(h) ? _slots[h.index].name : kEmpty;
}

float SoATreeTensorArena::beliefNorm(Handle h) const {
    const float* p = tensorPtr(h);
    if (!p) return 0.0f;
    float ss = 0.0f;
    for (uint32_t d = 0u; d < _dim; ++d) ss += p[d] * p[d];
    return std::tanh(std::sqrt(ss));
}

float SoATreeTensorArena::coherence(Handle a, Handle b) const {
    const float* pa = tensorPtr(a);
    const float* pb = tensorPtr(b);
    if (!pa || !pb) return 0.0f;
    float ab = 0.0f, aa = 0.0f, bb = 0.0f;
    for (uint32_t d = 0u; d < _dim; ++d) {
        ab += pa[d] * pb[d];
        aa += pa[d] * pa[d];
        bb += pb[d] * pb[d];
    }
    float denom = std::sqrt(aa * bb);
    return (denom > 1e-12f) ? (ab / denom) : 0.0f;
}

size_t SoATreeTensorArena::contractSlab(uint32_t shapeId, float residualBlend) {
    if (shapeId >= _slabs.size()) return 0u;
    ShapeSlab& sl = _slabs[shapeId];
    const size_t N = sl.count();
    if (N == 0u || sl.arity == 0u) return 0u;

    const uint32_t D = _dim;
    const uint16_t K = sl.arity;
    std::vector<float> acc(D, 0.0f);

    for (size_t row = 0u; row < N; ++row) {
        float* dst = &sl.tensors[row * D];
        for (uint32_t d = 0u; d < D; ++d) acc[d] = 1.0f;

        const uint32_t* chSlots = &sl.childSlots[row * K];
        for (uint16_t c = 0u; c < K; ++c) {
            uint32_t cSlot = chSlots[c];
            if (cSlot >= _slots.size() || !_slots[cSlot].alive) continue;
            const SlotMeta& csm = _slots[cSlot];
            const float* cp = &_slabs[csm.shapeId].tensors[static_cast<size_t>(csm.slabRow) * D];
            // Position-cyclic bilinear contraction (auto-vectorizable fp32 loop)
            const uint32_t shift = static_cast<uint32_t>(c) % D;
            for (uint32_t d = 0u; d < D; ++d) {
                uint32_t sd = (d + shift < D) ? (d + shift) : (d + shift - D);
                acc[d] *= (0.5f + cp[sd]);
            }
        }

        float normSq = 0.0f;
        const float keep = 1.0f - residualBlend;
        for (uint32_t d = 0u; d < D; ++d) {
            float v = keep * dst[d] + residualBlend * acc[d];
            dst[d] = v;
            normSq += v * v;
        }
        float invN = (normSq > 1e-12f) ? (1.0f / std::sqrt(normSq)) : 1.0f;
        for (uint32_t d = 0u; d < D; ++d) dst[d] *= invN;
    }
    return N;
}

size_t SoATreeTensorArena::contractAll(float residualBlend) {
    // Sort branch slabs by ascending tree order so children contract before parents
    std::vector<std::pair<size_t, uint32_t> > orderSlabs;
    for (size_t s = 0u; s < _slabs.size(); ++s) {
        if (_slabs[s].count() > 0u && _slabs[s].arity > 0u) {
            size_t ord = (_slabs[s].matulaId > 0u)
                ? MatulaCore::treeOrder(_slabs[s].matulaId)
                : static_cast<size_t>(_slabs[s].arity + 1u);
            orderSlabs.push_back(std::make_pair(ord, static_cast<uint32_t>(s)));
        }
    }
    std::sort(orderSlabs.begin(), orderSlabs.end());
    size_t total = 0u;
    for (size_t i = 0u; i < orderSlabs.size(); ++i) {
        total += contractSlab(orderSlabs[i].second, residualBlend);
    }
    return total;
}

const ShapeSlab* SoATreeTensorArena::slab(uint32_t shapeId) const {
    return (shapeId < _slabs.size() && _slabs[shapeId].dim > 0u) ? &_slabs[shapeId] : NULL;
}

size_t SoATreeTensorArena::memoryBytesEstimate() const {
    size_t bytes = _slots.size() * sizeof(SlotMeta) +
                   _leafTable.size() * sizeof(LeafBucket);
    for (size_t i = 0u; i < _slabs.size(); ++i) {
        bytes += _slabs[i].slotIds.size() * sizeof(uint32_t)
               + _slabs[i].tensors.size() * sizeof(float)
               + _slabs[i].childSlots.size() * sizeof(uint32_t);
    }
    return bytes;
}

// =========================================================================
// 4. ButcherTableau — Exact B-Series Weights & Order Verification
// =========================================================================

ButcherTableau ButcherTableau::rk4() {
    ButcherTableau t;
    t.stages = 4u;
    t.A.assign(4u, std::vector<double>(4u, 0.0));
    t.A[1][0] = 0.5;
    t.A[2][1] = 0.5;
    t.A[3][2] = 1.0;
    t.b.resize(4u);
    t.b[0] = 1.0 / 6.0; t.b[1] = 1.0 / 3.0; t.b[2] = 1.0 / 3.0; t.b[3] = 1.0 / 6.0;
    t.c.resize(4u);
    t.c[0] = 0.0; t.c[1] = 0.5; t.c[2] = 0.5; t.c[3] = 1.0;
    t.maxOrderResidual = t.verifyOrderResidual(4u);
    t.verifiedOrder    = (t.maxOrderResidual < 1e-9) ? 4u : 0u;
    return t;
}

ButcherTableau ButcherTableau::rk2Midpoint() {
    ButcherTableau t;
    t.stages = 2u;
    t.A.assign(2u, std::vector<double>(2u, 0.0));
    t.A[1][0] = 0.5;
    t.b.resize(2u);
    t.b[0] = 0.0; t.b[1] = 1.0;
    t.c.resize(2u);
    t.c[0] = 0.0; t.c[1] = 0.5;
    t.maxOrderResidual = t.verifyOrderResidual(2u);
    t.verifiedOrder    = (t.maxOrderResidual < 1e-9) ? 2u : 0u;
    return t;
}

namespace {
std::vector<double> stageWeightRec(const ButcherTableau& tab, uint64_t m) {
    const size_t s = tab.stages;
    if (m <= 1u) return std::vector<double>(s, 1.0);
    std::vector<uint64_t> ch = MatulaCore::children(m);
    std::vector<double> w(s, 1.0);
    for (size_t r = 0u; r < ch.size(); ++r) {
        std::vector<double> sub = stageWeightRec(tab, ch[r]);
        for (size_t i = 0u; i < s; ++i) {
            double acc = 0.0;
            for (size_t j = 0u; j < s; ++j) {
                acc += tab.A[i][j] * sub[j];
            }
            w[i] *= acc;
        }
    }
    return w;
}
} // anonymous namespace

double ButcherTableau::elementaryWeight(uint64_t matulaTree) const {
    if (stages == 0u || matulaTree == 0u) return 0.0;
    std::vector<double> sw = stageWeightRec(*this, matulaTree);
    double sum = 0.0;
    for (size_t i = 0u; i < stages; ++i) sum += b[i] * sw[i];
    return sum;
}

double ButcherTableau::verifyOrderResidual(size_t maxOrder) const {
    double maxRes = 0.0;
    for (size_t ord = 1u; ord <= maxOrder; ++ord) {
        std::vector<uint64_t> trees = MatulaCore::enumerateA000081(ord);
        for (size_t i = 0u; i < trees.size(); ++i) {
            double phi   = elementaryWeight(trees[i]);
            double exact = 1.0 / static_cast<double>(MatulaCore::treeDensity(trees[i]));
            double diff  = std::fabs(phi - exact);
            if (diff > maxRes) maxRes = diff;
        }
    }
    return maxRes;
}

// =========================================================================
// 5. MembraneRule, Membrane Elementary Differentials & MembranePSystem
// =========================================================================

float MembraneRule::propensity() const {
    return sigmoidf(logit);
}

namespace {
std::vector<float> evalDiffRec(const Membrane& m,
                               uint64_t matulaTree,
                               const std::vector<float>& x,
                               const std::vector<float>& tanhZ) {
    const uint32_t D = m.dim;
    std::vector<float> out(D, 0.0f);
    if (matulaTree == 0u || D == 0u) return out;

    if (matulaTree == 1u) {
        // Order 1 leaf: F(1)(x) = f(x) = tanh(W x + b) - leak * x
        for (uint32_t i = 0u; i < D; ++i) {
            out[i] = tanhZ[i] - m.leak * x[i];
        }
        return out;
    }

    std::vector<uint64_t> ch = MatulaCore::children(matulaTree);
    const size_t K = ch.size();
    std::vector<std::vector<float> > childDiffs(K);
    for (size_t c = 0u; c < K; ++c) {
        childDiffs[c] = evalDiffRec(m, ch[c], x, tanhZ);
    }

    // Compute W * childDiffs[c] for each child c
    std::vector<std::vector<float> > Wu(K, std::vector<float>(D, 0.0f));
    for (size_t c = 0u; c < K; ++c) {
        const std::vector<float>& u = childDiffs[c];
        std::vector<float>& dst     = Wu[c];
        for (uint32_t r = 0u; r < D; ++r) {
            const size_t off = static_cast<size_t>(r) * D;
            float acc = 0.0f;
            for (uint32_t j = 0u; j < D; ++j) acc += m.W[off + j] * u[j];
            dst[r] = acc;
        }
    }

    if (K == 1u) {
        // Chain rule (prime planted tree): f'(x) u = sech^2(z) * (W u) - leak * u
        const std::vector<float>& u  = childDiffs[0];
        const std::vector<float>& w0 = Wu[0];
        for (uint32_t i = 0u; i < D; ++i) {
            float d1 = 1.0f - tanhZ[i] * tanhZ[i];
            out[i] = d1 * w0[i] - m.leak * u[i];
        }
        return out;
    }

    // Product rule (composite forest): f^{(K)}(x)(u_1,...,u_K) = tanh^{(K)}(z) * prod_c (W u_c)
    for (uint32_t i = 0u; i < D; ++i) {
        float dk = evalTanhDerivK(K, tanhZ[i]);
        float prod = dk;
        for (size_t c = 0u; c < K; ++c) prod *= Wu[c][i];
        out[i] = prod;
    }
    return out;
}
} // anonymous namespace

std::vector<float> Membrane::evalElementaryDifferential(uint64_t matulaTree,
                                                        const std::vector<float>& x) const {
    if (dim == 0u || x.size() != dim) return std::vector<float>();
    std::vector<float> tanhZ(dim, 0.0f);
    for (uint32_t r = 0u; r < dim; ++r) {
        const size_t off = static_cast<size_t>(r) * dim;
        float z = bias[r];
        for (uint32_t c = 0u; c < dim; ++c) z += W[off + c] * x[c];
        tanhZ[r] = std::tanh(z);
    }
    return evalDiffRec(*this, matulaTree, x, tanhZ);
}

MembranePSystem::MembranePSystem(uint32_t reservoirDim, uint64_t seed)
    : _dim(reservoirDim > 0u ? reservoirDim : 16u)
    , _seed(seed)
    , _rootId(0xFFFFFFFFu)
{}

void MembranePSystem::initMembraneDynamics(Membrane& m, uint64_t seed) const {
    m.dim  = _dim;
    m.leak = 0.25f;
    m.state.assign(_dim, 0.0f);
    m.lastStepOut.assign(_dim, 0.0f);
    m.W.assign(static_cast<size_t>(_dim) * _dim, 0.0f);
    m.bias.assign(_dim, 0.0f);

    uint64_t s = mix64(seed);
    const float scale = 0.75f / std::sqrt(static_cast<float>(_dim));
    for (uint32_t r = 0u; r < _dim; ++r) {
        s = mix64(s + 0x9e3779b97f4a7c15ULL);
        m.state[r] = 0.35f * static_cast<float>(static_cast<int32_t>(s >> 33)) / 1073741824.0f;
        s = mix64(s + 0xbf58476d1ce4e5b9ULL);
        m.bias[r]  = 0.15f * static_cast<float>(static_cast<int32_t>(s >> 33)) / 1073741824.0f;
        for (uint32_t c = 0u; c < _dim; ++c) {
            s = mix64(s + 0x94d049bb133111ebULL);
            m.W[static_cast<size_t>(r) * _dim + c] =
                scale * static_cast<float>(static_cast<int32_t>(s >> 33)) / 1073741824.0f;
        }
    }
}

uint32_t MembranePSystem::createMembrane(const std::string& label, uint32_t parentId) {
    Membrane m;
    m.id       = static_cast<uint32_t>(_membranes.size());
    m.label    = label;
    m.parentId = parentId;
    initMembraneDynamics(m, _seed ^ mix64(static_cast<uint64_t>(m.id + 1u)) ^ fnv1a64(label));

    _membranes.push_back(m);
    if (parentId == 0xFFFFFFFFu) {
        if (_rootId == 0xFFFFFFFFu) _rootId = m.id;
    } else if (parentId < _membranes.size()) {
        _membranes[parentId].children.push_back(m.id);
    }
    return m.id;
}

namespace {
void skipWs(const std::string& s, size_t& pos) {
    while (pos < s.size() && (s[pos] == ' ' || s[pos] == '\t' || s[pos] == '\n' || s[pos] == '\r'))
        ++pos;
}

std::string readToken(const std::string& s, size_t& pos) {
    skipWs(s, pos);
    size_t start = pos;
    while (pos < s.size() && s[pos] != '(' && s[pos] != ')' &&
           s[pos] != ' ' && s[pos] != '\t' && s[pos] != '\n' && s[pos] != '\r') {
        ++pos;
    }
    return s.substr(start, pos - start);
}

uint32_t parseSExprMembrane(MembranePSystem& ps,
                            const std::string& s,
                            size_t& pos,
                            uint32_t parentId) {
    skipWs(s, pos);
    if (pos >= s.size() || s[pos] != '(') return 0xFFFFFFFFu;
    ++pos; // consume '('

    std::string label = readToken(s, pos);
    if (label.empty()) label = "membrane";
    uint32_t mid = ps.createMembrane(label, parentId);

    while (pos < s.size()) {
        skipWs(s, pos);
        if (pos >= s.size()) return 0xFFFFFFFFu;
        if (s[pos] == ')') {
            ++pos;
            return mid;
        }
        if (s[pos] == '(') {
            uint32_t childId = parseSExprMembrane(ps, s, pos, mid);
            if (childId == 0xFFFFFFFFu) return 0xFFFFFFFFu;
        } else {
            std::string tok = readToken(s, pos);
            if (!tok.empty()) {
                ps.membrane(mid)->atoms.push_back(tok);
            }
        }
    }
    return 0xFFFFFFFFu;
}
} // anonymous namespace

uint32_t MembranePSystem::loadFromSExpr(const std::string& sexpr) {
    _membranes.clear();
    _rules.clear();
    _rootId = 0xFFFFFFFFu;
    size_t pos = 0u;
    uint32_t r = parseSExprMembrane(*this, sexpr, pos, 0xFFFFFFFFu);
    _rootId = r;
    return r;
}

std::string MembranePSystem::serializeRec(uint32_t id) const {
    if (id >= _membranes.size() || _membranes[id].dissolved) return "";
    const Membrane& m = _membranes[id];
    std::string out = "(" + m.label;
    for (size_t i = 0u; i < m.atoms.size(); ++i) {
        out += " " + m.atoms[i];
    }
    for (size_t i = 0u; i < m.children.size(); ++i) {
        std::string ch = serializeRec(m.children[i]);
        if (!ch.empty()) out += " " + ch;
    }
    out += ")";
    return out;
}

std::string MembranePSystem::toSExpr() const {
    if (_rootId == 0xFFFFFFFFu) return "";
    return serializeRec(_rootId);
}

void MembranePSystem::plantTree(uint32_t membraneId, uint64_t matulaTree, float phi0) {
    if (membraneId >= _membranes.size() || matulaTree == 0u) return;
    Membrane& m = _membranes[membraneId];
    for (size_t i = 0u; i < m.planted.size(); ++i) {
        if (m.planted[i].matula == matulaTree) {
            ++m.planted[i].multiplicity;
            if (phi0 >= 0.0f) m.planted[i].phi = phi0;
            return;
        }
    }
    PlantedTreeTerm term;
    term.matula       = matulaTree;
    term.order        = static_cast<uint32_t>(MatulaCore::treeOrder(matulaTree));
    term.symmetry     = MatulaCore::treeSymmetry(matulaTree);
    term.density      = MatulaCore::treeDensity(matulaTree);
    term.phi          = (phi0 >= 0.0f) ? phi0 : (1.0f / static_cast<float>(term.density));
    term.multiplicity = 1u;
    m.planted.push_back(term);
}

void MembranePSystem::plantAllUpToOrder(uint32_t membraneId, size_t maxOrder) {
    for (size_t ord = 1u; ord <= maxOrder; ++ord) {
        std::vector<uint64_t> trees = MatulaCore::enumerateA000081(ord);
        for (size_t i = 0u; i < trees.size(); ++i) {
            plantTree(membraneId, trees[i], -1.0f);
        }
    }
}

uint32_t MembranePSystem::addRule(MembraneRuleKind kind,
                                  uint32_t sourceMembrane,
                                  uint32_t destMembrane,
                                  uint64_t targetMatula,
                                  float initLogit,
                                  float deltaPhi,
                                  uint64_t auxMatula) {
    MembraneRule r;
    r.id             = static_cast<uint32_t>(_rules.size());
    r.kind           = kind;
    r.sourceMembrane = sourceMembrane;
    r.destMembrane   = destMembrane;
    r.targetMatula   = targetMatula;
    r.auxMatula      = auxMatula;
    r.logit          = initLogit;
    r.deltaPhi       = deltaPhi;
    _rules.push_back(r);
    return r.id;
}

float MembranePSystem::effectivePhi(uint32_t membraneId, const PlantedTreeTerm& term) const {
    float phi = term.phi;
    for (size_t i = 0u; i < _rules.size(); ++i) {
        const MembraneRule& r = _rules[i];
        if (r.sourceMembrane == membraneId && r.targetMatula == term.matula) {
            phi += r.propensity() * r.deltaPhi;
        }
    }
    return phi;
}

std::vector<float> MembranePSystem::forwardMembrane(uint32_t membraneId, float h) const {
    if (membraneId >= _membranes.size() || _membranes[membraneId].dissolved) {
        return std::vector<float>();
    }
    const Membrane& m = _membranes[membraneId];
    const uint32_t D  = m.dim;
    std::vector<float> y = m.state;

    // Precompute tanh(W x + b) once for all planted Matula trees in this membrane
    std::vector<float> tanhZ(D, 0.0f);
    for (uint32_t r = 0u; r < D; ++r) {
        const size_t off = static_cast<size_t>(r) * D;
        float z = m.bias[r];
        for (uint32_t c = 0u; c < D; ++c) z += m.W[off + c] * m.state[c];
        tanhZ[r] = std::tanh(z);
    }

    for (size_t i = 0u; i < m.planted.size(); ++i) {
        const PlantedTreeTerm& term = m.planted[i];
        if (term.multiplicity == 0u) continue;
        std::vector<float> fTau = evalDiffRec(m, term.matula, m.state, tanhZ);
        float hPow  = std::pow(h, static_cast<float>(term.order));
        float coeff = (hPow / static_cast<float>(term.symmetry)) * effectivePhi(membraneId, term);
        for (uint32_t d = 0u; d < D; ++d) {
            y[d] += coeff * fTau[d];
        }
    }
    return y;
}

void MembranePSystem::applyTriggeredRules(uint32_t membraneId, size_t& firedOut) {
    if (membraneId >= _membranes.size() || _membranes[membraneId].dissolved) return;
    for (size_t i = 0u; i < _rules.size(); ++i) {
        MembraneRule& r = _rules[i];
        if (r.sourceMembrane != membraneId) continue;
        float p = r.propensity();
        if (p < 0.75f) continue; // discrete structural rewrite fires when propensity >= 0.75

        if (r.kind == RULE_GRAFT) {
            uint64_t plantedPrime = MatulaCore::nthPrime(r.targetMatula);
            if (plantedPrime > 0u) {
                plantTree(membraneId, plantedPrime, -1.0f);
                ++r.fireCount;
                ++firedOut;
            }
        } else if (r.kind == RULE_PRUNE) {
            std::vector<uint64_t> factors = MatulaCore::children(r.targetMatula);
            for (size_t k = 0u; k < factors.size(); ++k) {
                plantTree(membraneId, factors[k], -1.0f);
            }
            ++r.fireCount;
            ++firedOut;
        } else if (r.kind == RULE_SYMPORT_IN || r.kind == RULE_SYMPORT_OUT) {
            if (r.destMembrane < _membranes.size() && !_membranes[r.destMembrane].dissolved) {
                plantTree(r.destMembrane, r.targetMatula, -1.0f);
                ++r.fireCount;
                ++firedOut;
            }
        } else if (r.kind == RULE_ANTIPORT) {
            if (r.destMembrane < _membranes.size() && !_membranes[r.destMembrane].dissolved) {
                plantTree(r.destMembrane, r.targetMatula, -1.0f);
                plantTree(membraneId, r.auxMatula, -1.0f);
                ++r.fireCount;
                ++firedOut;
            }
        } else if (r.kind == RULE_DISSOLVE) {
            uint32_t pid = _membranes[membraneId].parentId;
            if (pid != 0xFFFFFFFFu && pid < _membranes.size() && !_membranes[pid].dissolved) {
                Membrane& src = _membranes[membraneId];
                Membrane& par = _membranes[pid];
                for (size_t k = 0u; k < src.atoms.size(); ++k) par.atoms.push_back(src.atoms[k]);
                for (size_t k = 0u; k < src.planted.size(); ++k) {
                    plantTree(pid, src.planted[k].matula, src.planted[k].phi);
                }
                src.dissolved = true;
                ++r.fireCount;
                ++firedOut;
                break;
            }
        }
    }
}

double MembranePSystem::trainStepMembrane(uint32_t membraneId,
                                          const std::vector<float>& targetState,
                                          float h,
                                          float lrPhi,
                                          float lrRule,
                                          float ridgeLambda,
                                          bool  applyRewrites) {
    if (membraneId >= _membranes.size() || _membranes[membraneId].dissolved) return 0.0;
    Membrane& m = _membranes[membraneId];
    const uint32_t D = m.dim;
    if (targetState.size() != D) return 0.0;

    // 1. Precompute tanh(W x + b) & evaluate all planted elementary differentials F(tau)(x)
    std::vector<float> tanhZ(D, 0.0f);
    for (uint32_t r = 0u; r < D; ++r) {
        const size_t off = static_cast<size_t>(r) * D;
        float z = m.bias[r];
        for (uint32_t c = 0u; c < D; ++c) z += m.W[off + c] * m.state[c];
        tanhZ[r] = std::tanh(z);
    }

    const size_t T = m.planted.size();
    std::vector<std::vector<float> > basis(T);
    std::vector<float> scales(T, 0.0f);
    std::vector<float> y = m.state;

    for (size_t i = 0u; i < T; ++i) {
        const PlantedTreeTerm& term = m.planted[i];
        basis[i]  = evalDiffRec(m, term.matula, m.state, tanhZ);
        scales[i] = std::pow(h, static_cast<float>(term.order)) / static_cast<float>(term.symmetry);
        float coeff = scales[i] * effectivePhi(membraneId, term);
        for (uint32_t d = 0u; d < D; ++d) {
            y[d] += coeff * basis[i][d];
        }
    }
    m.lastStepOut = y;

    // 2. Loss L = 0.5 * ||y - target||^2 + 0.5 * ridgeLambda * ||phi||^2
    std::vector<float> err(D, 0.0f);
    double loss = 0.0;
    for (uint32_t d = 0u; d < D; ++d) {
        err[d] = y[d] - targetState[d];
        loss += 0.5 * static_cast<double>(err[d]) * static_cast<double>(err[d]);
    }
    for (size_t i = 0u; i < T; ++i) {
        loss += 0.5 * static_cast<double>(ridgeLambda) *
                static_cast<double>(m.planted[i].phi) * static_cast<double>(m.planted[i].phi);
    }

    // 3. Exact adjoint backprop into planted B-series ridge weights phi_m(tau)
    //    AND directly into P-System production rule logits theta_r!
    for (size_t i = 0u; i < T; ++i) {
        PlantedTreeTerm& term = m.planted[i];
        float dotEF = 0.0f;
        for (uint32_t d = 0u; d < D; ++d) dotEF += err[d] * basis[i][d];

        float gradEffPhi = scales[i] * dotEF;
        float gradPhi    = gradEffPhi + ridgeLambda * term.phi;
        term.lastGrad    = gradPhi;
        term.phi        -= lrPhi * gradPhi;

        // Backprop straight through sigmoid gate into matching P-System production rules
        for (size_t ri = 0u; ri < _rules.size(); ++ri) {
            MembraneRule& r = _rules[ri];
            if (r.sourceMembrane == membraneId && r.targetMatula == term.matula) {
                float p     = r.propensity();
                float gRule = gradEffPhi * r.deltaPhi * p * (1.0f - p);
                r.lastGrad  = gRule;
                r.logit    -= lrRule * gRule;
                if (r.logit >  8.0f) r.logit =  8.0f;
                if (r.logit < -8.0f) r.logit = -8.0f;
            }
        }
    }

    if (applyRewrites) {
        size_t dummyFired = 0u;
        applyTriggeredRules(membraneId, dummyFired);
    }
    return loss;
}

MembraneStepReport MembranePSystem::stepAllParallel(float h, size_t numThreads) {
    MembraneStepReport rep;
    std::vector<uint32_t> activeIds;
    for (size_t i = 0u; i < _membranes.size(); ++i) {
        if (!_membranes[i].dissolved) activeIds.push_back(static_cast<uint32_t>(i));
    }
    if (activeIds.empty()) return rep;

    const size_t N = activeIds.size();
    std::vector<std::vector<float> > nextStates(N);

    size_t workers = std::min(std::max<size_t>(1u, numThreads), N);
    if (workers <= 1u) {
        for (size_t idx = 0u; idx < N; ++idx) {
            nextStates[idx] = forwardMembrane(activeIds[idx], h);
        }
    } else {
        // Lock-free maximal parallelism across disjoint membranes (each worker writes
        // exclusively to its own slice of nextStates; _membranes and _rules are read-only)
        std::vector<std::thread> threads;
        threads.reserve(workers);
        size_t chunk = (N + workers - 1u) / workers;
        for (size_t w = 0u; w < workers; ++w) {
            size_t begin = w * chunk;
            size_t end   = std::min(N, begin + chunk);
            if (begin >= end) break;
            threads.push_back(std::thread([this, &activeIds, &nextStates, h, begin, end]() {
                for (size_t idx = begin; idx < end; ++idx) {
                    nextStates[idx] = this->forwardMembrane(activeIds[idx], h);
                }
            }));
        }
        for (size_t w = 0u; w < threads.size(); ++w) threads[w].join();
    }

    // Deterministic barrier phase: commit continuous states + cross-membrane symport/antiport
    for (size_t idx = 0u; idx < N; ++idx) {
        uint32_t mid = activeIds[idx];
        _membranes[mid].lastStepOut = nextStates[idx];
        _membranes[mid].state       = nextStates[idx];
        applyTriggeredRules(mid, rep.rulesFired);
        ++rep.membranesStepped;
    }

    // Compile live RK tableau from root membrane's learned B-series weights
    if (_rootId != 0xFFFFFFFFu && _rootId < _membranes.size()) {
        ButcherTableau tab = compileAdaptiveRK(_rootId);
        rep.compiledRkOrder    = tab.verifiedOrder;
        rep.compiledRkResidual = tab.maxOrderResidual;
    }
    return rep;
}

ButcherTableau MembranePSystem::compileAdaptiveRK(uint32_t membraneId) const {
    ButcherTableau tab = ButcherTableau::rk4();
    if (membraneId >= _membranes.size()) return tab;
    const Membrane& m = _membranes[membraneId];

    // Extract membrane's learned effective B-series weights for orders 1..4 (M = 1..8)
    double phi1 = 1.0, phi2 = 0.5, phi3 = 1.0 / 6.0, phi4 = 1.0 / 3.0;
    bool has1 = false, has2 = false, has3 = false, has4 = false;
    for (size_t i = 0u; i < m.planted.size(); ++i) {
        double v = static_cast<double>(effectivePhi(membraneId, m.planted[i]));
        if (m.planted[i].matula == 1u) { phi1 = v; has1 = true; }
        if (m.planted[i].matula == 2u) { phi2 = v; has2 = true; }
        if (m.planted[i].matula == 3u) { phi3 = v; has3 = true; }
        if (m.planted[i].matula == 4u) { phi4 = v; has4 = true; }
    }

    // Solve exact 4x4 linear system M * b = [phi1, phi2, phi4, phi3]^T for quadrature
    // weights b = [b0, b1, b2, b3] on the 4-stage RK4 node/stage scaffold:
    //   M=1: b0 +     b1 +     b2 + b3 = phi1
    //   M=2:      0.5*b1 + 0.5*b2 + b3 = phi2
    //   M=4:     0.25*b1 +0.25*b2 + b3 = phi4
    //   M=3:              0.25*b2 + 0.5*b3 = phi3
    if (has1 && has2 && has3 && has4) {
        double b3 = 2.0 * phi4 - phi2;
        double b2 = 4.0 * phi3 - 2.0 * b3;
        double b1 = 2.0 * (phi2 - b3) - b2;
        double b0 = phi1 - (b1 + b2 + b3);
        tab.b[0] = b0;
        tab.b[1] = b1;
        tab.b[2] = b2;
        tab.b[3] = b3;
    }

    // Verify achieved exact ODE order against exact 1/gamma(tau) across A000081
    tab.verifiedOrder    = 0u;
    tab.maxOrderResidual = tab.verifyOrderResidual(4u);
    for (size_t ord = 1u; ord <= 4u; ++ord) {
        if (tab.verifyOrderResidual(ord) < 1e-2) {
            tab.verifiedOrder = ord;
        } else {
            break;
        }
    }
    return tab;
}

Membrane* MembranePSystem::membrane(uint32_t id) {
    return (id < _membranes.size()) ? &_membranes[id] : NULL;
}

const Membrane* MembranePSystem::membrane(uint32_t id) const {
    return (id < _membranes.size()) ? &_membranes[id] : NULL;
}

MembraneRule* MembranePSystem::rule(uint32_t id) {
    return (id < _rules.size()) ? &_rules[id] : NULL;
}

const MembraneRule* MembranePSystem::rule(uint32_t id) const {
    return (id < _rules.size()) ? &_rules[id] : NULL;
}

} // namespace matula
} // namespace cog0
