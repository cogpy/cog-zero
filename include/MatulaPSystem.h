/*
 * include/MatulaPSystem.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++11, zero-dependency Matula-Goedel Indexed Tree-Tensor Hypergraph,
 * Membrane Computing (P-Systems) Runtime, and Differentiable B-Series /
 * Runge-Kutta Compiler.
 *
 * Unifies:
 *   1. Matula-Goedel bijection (OEIS A000081 rooted trees <-> N+, clustered by
 *      OEIS A000055 free trees) with hybrid Merkle-Matula shape interning.
 *   2. Generational integer handles (uint32_t index + generation, zero shared_ptr)
 *      and TV-free contiguous fp32 SoA tensor slabs bucketed by Matula shape.
 *   3. S-expression nested Membrane Computing (P-Systems) with lock-free sibling
 *      maximal parallelism and differentiable production rule propensities.
 *   4. Planted Butcher B-Series ESN ridge readouts inside P-System membranes:
 *      exact elementary differentials F(tau)(x) via chain/product rules,
 *      adjoint backpropagation into both B-series weights phi(tau) and symbolic
 *      production rule logits theta_r, feeding directly into a live RK compiler.
 */

#ifndef COG0_MATULA_PSYSTEM_H
#define COG0_MATULA_PSYSTEM_H

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace cog0 {
namespace matula {

// =========================================================================
// 1. Matula-Goedel Bijection, A000081 / A000055, Symmetry, Density, Coproduct
// =========================================================================

/// Exact 1-indexed prime table & Matula-Goedel rooted tree algebra.
///   leaf (order 1) <-> 1
///   B+(t_1, ..., t_k) <-> prod_i prime(M(t_i))
/// All 37 rooted trees up to RK order 6 have Matula numbers <= 53.
class MatulaCore {
public:
    /// Return the k-th prime (1-indexed: nthPrime(1) = 2, nthPrime(2) = 3, ...).
    /// Returns 0 if k == 0 or exceeds internal table.
    static uint64_t nthPrime(uint64_t k);

    /// Return 1-based prime index pi(p) for prime p (primeIndex(2) = 1, primeIndex(3) = 2).
    /// Returns 0 if p is not prime.
    static uint64_t primeIndex(uint64_t p);

    /// Compute M(B+(childMatulas)) = prod_i nthPrime(childMatulas[i]).
    /// Returns 0 on uint64_t overflow or invalid child (0).
    static uint64_t graft(const std::vector<uint64_t>& childMatulas);

    /// Factorize m > 0 into sorted child Matula numbers of the root's subtrees.
    /// For leaf m == 1, returns empty vector.
    static std::vector<uint64_t> children(uint64_t m);

    /// Number of vertices |tau| in rooted tree with Matula number m.
    static size_t treeOrder(uint64_t m);

    /// Butcher symmetry factor sigma(tau) = prod_j (r_j! * sigma(tau_j)^{r_j}).
    static uint64_t treeSymmetry(uint64_t m);

    /// Butcher tree density gamma(tau) = |tau| * prod_i gamma(tau_i).
    /// Exact ODE flow B-series coefficient is phi(tau) = 1 / gamma(tau).
    static uint64_t treeDensity(uint64_t m);

    /// Render Matula tree as canonical parenthesized S-expression ("()" for 1).
    static std::string toSExpr(uint64_t m);

    /// Parse canonical parenthesized S-expression back to Matula number (0 on overflow/error).
    static uint64_t fromSExpr(const std::string& sexpr);

    /// Enumerate all rooted trees of exact order n (OEIS A000081: 1,1,2,4,9,20,48,115,...).
    static std::vector<uint64_t> enumerateA000081(size_t order);

    /// Canonical unrooted (free tree) representative Matula ID for clustering into OEIS A000055.
    static uint64_t freeTreeCanonical(uint64_t m);

    /// Connes-Kreimer Hopf algebra coproduct term: Delta(tau) = sum P^c(tau) (x) R^c(tau).
    struct CutTerm {
        std::vector<uint64_t> prunedForest; // sorted Matula IDs of pruned subtrees
        uint64_t              trunk;        // Matula ID of remaining rooted trunk (0 = empty)
    };

    /// Compute all admissible cuts of rooted tree m (including trivial empty/full cuts).
    static std::vector<CutTerm> connesKreimerCoproduct(uint64_t m);
};

// =========================================================================
// 2. Hybrid Merkle-Matula Shape Interner (Zero Overflow at Any Depth)
// =========================================================================

struct ShapeDescriptor {
    uint32_t              shapeId;
    uint16_t              typeTag;
    uint16_t              arity;
    uint64_t              matulaId;      // exact Matula ID if representable, else 0
    uint64_t              canonicalHash; // 64-bit Merkle structural hash
    std::vector<uint32_t> childShapeIds; // sorted canonical child shape IDs
};

/// Maps arbitrary typed rooted trees to dense 32-bit shape IDs.
/// Preserves exact Matula IDs for all shapes fitting in uint64_t and seamlessly
/// falls back to hash-consed Merkle-Matula IDs for arbitrarily deep trees.
class ShapeInterner {
public:
    ShapeInterner();

    /// Intern a leaf shape of given typeTag (matulaId = 1).
    uint32_t internLeaf(uint16_t typeTag);

    /// Intern a branch shape from (typeTag, childShapeIds). Sorts children canonically.
    uint32_t internBranch(uint16_t typeTag, std::vector<uint32_t> childShapeIds);

    const ShapeDescriptor& descriptor(uint32_t shapeId) const;
    size_t shapeCount() const { return _shapes.size(); }

private:
    struct Entry {
        uint64_t hash;
        uint32_t shapeId;
        bool     occupied;
        Entry() : hash(0), shapeId(0), occupied(false) {}
    };

    std::vector<ShapeDescriptor> _shapes;
    std::vector<Entry>           _table;
    size_t                       _used;

    void rehash(size_t newCap);
    uint64_t computeKeyHash(uint16_t typeTag, const std::vector<uint32_t>& sortedChildren) const;
};

// =========================================================================
// 3. Generational Integer Handles & TV-Free SoA Tree-Tensor Hypergraph Arena
// =========================================================================

/// 8-byte generational handle (zero heap control block, zero atomic refcount).
struct Handle {
    uint32_t index;
    uint32_t generation;

    Handle() : index(0xFFFFFFFFu), generation(0) {}
    Handle(uint32_t idx, uint32_t gen) : index(idx), generation(gen) {}

    bool valid() const { return index != 0xFFFFFFFFu; }
    bool operator==(const Handle& o) const { return index == o.index && generation == o.generation; }
    bool operator!=(const Handle& o) const { return !(*this == o); }
};

/// Contiguous Structure-of-Arrays slab holding all hypergraph nodes/edges of one
/// Matula shapeId. Zero TruthValue fields — unified fp32 tensor core [count * dim].
struct ShapeSlab {
    uint32_t              shapeId;
    uint64_t              matulaId;
    uint16_t              arity;
    uint32_t              dim;
    std::vector<uint32_t> slotIds;      // arena slot ID per row
    std::vector<float>    tensors;      // contiguous [count * dim]
    std::vector<uint32_t> childSlots;   // contiguous [count * arity]

    ShapeSlab() : shapeId(0), matulaId(0), arity(0), dim(0) {}
    size_t count() const { return slotIds.size(); }
};

/// TV-free Matula-indexed Typed Hypergraph Arena for Tree Tensor Networks (TTN).
class SoATreeTensorArena {
public:
    explicit SoATreeTensorArena(uint32_t tensorDim = 32);

    /// Add or retrieve a leaf symbol node (flat open-addressed lookup, zero shared_ptr).
    Handle addLeaf(uint16_t typeTag, const std::string& name);

    /// Lookup an existing leaf symbol without inserting.
    Handle findLeaf(uint16_t typeTag, const std::string& name) const;

    /// Add a typed hyperedge over existing child handles (automatically computes Matula shape).
    Handle addBranch(uint16_t typeTag, const std::vector<Handle>& children);

    /// Remove a handle in O(1) via slab swap-and-pop; bumps slot generation (ABA-safe).
    bool remove(Handle h);

    /// Check whether handle is still live (generation matches arena slot).
    bool isAlive(Handle h) const;

    /// Direct pointer into contiguous fp32 SoA tensor core for handle h (nullptr if dead).
    float*       tensorPtr(Handle h);
    const float* tensorPtr(Handle h) const;

    /// Shape ID and Matula number for a live handle.
    uint32_t shapeOf(Handle h) const;
    uint64_t matulaOf(Handle h) const;
    const std::string& nameOf(Handle h) const;

    /// Unified belief projection (subsumes classical TV without storing TVs):
    /// L2 norm of tensor core clamped to [0, 1] via tanh(||T|| / sqrt(D)).
    float beliefNorm(Handle h) const;

    /// Cosine coherence between any two live tensor cores in [-1, 1].
    float coherence(Handle a, Handle b) const;

    /// Batched Tree Tensor Network (TTN) contraction across ALL instances in a Matula slab:
    /// contracts each branch's children tensor cores into its parent tensor core in one
    /// contiguous auto-vectorized fp32 pass. Returns number of contracted instances.
    size_t contractSlab(uint32_t shapeId, float residualBlend = 0.25f);

    /// Contract all branch slabs bottom-up by ascending tree order.
    size_t contractAll(float residualBlend = 0.25f);

    const ShapeSlab* slab(uint32_t shapeId) const;
    const ShapeInterner& interner() const { return _interner; }
    uint32_t tensorDim() const { return _dim; }
    size_t liveCount() const { return _liveCount; }
    size_t memoryBytesEstimate() const;

private:
    struct SlotMeta {
        uint32_t    generation;
        uint32_t    shapeId;
        uint32_t    slabRow;
        uint16_t    typeTag;
        bool        alive;
        uint64_t    nameHash;
        std::string name;

        SlotMeta()
            : generation(1), shapeId(0), slabRow(0), typeTag(0), alive(false), nameHash(0) {}
    };

    struct LeafBucket {
        uint64_t hash;
        uint32_t slotId;
        uint8_t  state; // 0 = empty, 1 = occupied, 2 = tombstone
        LeafBucket() : hash(0), slotId(0), state(0) {}
    };

    uint32_t               _dim;
    size_t                 _liveCount;
    ShapeInterner          _interner;
    std::vector<SlotMeta>  _slots;
    std::vector<uint32_t>  _freeSlots;
    std::vector<ShapeSlab> _slabs;

    // Open-addressed flat hash table for O(1) leaf lookup
    std::vector<LeafBucket> _leafTable;
    size_t                  _leafUsed;

    uint32_t allocSlot();
    ShapeSlab& ensureSlab(uint32_t shapeId);
    void initDeterministicTensor(float* dst, uint64_t seed) const;
    void rehashLeafTable(size_t newCap);
    uint64_t hashLeafKey(uint16_t typeTag, const std::string& name) const;
    uint32_t lookupLeafSlot(uint16_t typeTag, const std::string& name, uint64_t h) const;
    void insertLeafSlot(uint64_t h, uint32_t slotId);
    void eraseLeafSlot(uint64_t h, uint32_t slotId);
};

// =========================================================================
// 4. Planted B-Series ESN Reservoir + RK Butcher Compiler + Membrane P-System
// =========================================================================

/// Explicit s-stage Runge-Kutta Butcher tableau (A, b, c) compiled from B-series weights.
struct ButcherTableau {
    size_t                          stages;
    std::vector<std::vector<double> > A; // strictly lower triangular [stages][stages]
    std::vector<double>             b;   // quadrature weights [stages]
    std::vector<double>             c;   // stage nodes [stages]
    size_t                          verifiedOrder;
    double                          maxOrderResidual;

    ButcherTableau() : stages(0), verifiedOrder(0), maxOrderResidual(0.0) {}

    /// Standard 4-stage 4th-order classical RK4 tableau.
    static ButcherTableau rk4();

    /// Standard 2-stage 2nd-order midpoint RK2 tableau.
    static ButcherTableau rk2Midpoint();

    /// Evaluate the exact B-series elementary weight Phi(tau) of this RK tableau for tree m.
    double elementaryWeight(uint64_t matulaTree) const;

    /// Compute max |Phi(tau) - 1/gamma(tau)| over all trees in A000081 up to maxOrder.
    double verifyOrderResidual(size_t maxOrder) const;
};

/// Differentiable P-System membrane production rule.
enum MembraneRuleKind {
    RULE_GRAFT       = 0, // B+: plant targetMatula inside sourceMembrane
    RULE_PRUNE       = 1, // factorize targetMatula into prime factors in sourceMembrane
    RULE_SYMPORT_IN  = 2, // move targetMatula from sourceMembrane -> destMembrane (child)
    RULE_SYMPORT_OUT = 3, // export targetMatula from sourceMembrane -> destMembrane (parent)
    RULE_ANTIPORT    = 4, // swap targetMatula <-> auxMatula across membrane wall (gate!)
    RULE_DISSOLVE    = 5  // delta: merge sourceMembrane into parent when propensity high
};

struct MembraneRule {
    uint32_t         id;
    MembraneRuleKind kind;
    uint32_t         sourceMembrane;
    uint32_t         destMembrane;
    uint64_t         targetMatula;
    uint64_t         auxMatula;     // used for ANTIPORT exchange
    float            logit;         // theta_r: continuous differentiable gate parameter
    float            deltaPhi;      // contribution to effective B-series weight phi(tau)
    float            lastGrad;      // dL/d(theta_r) from adjoint B-series backprop
    uint32_t         fireCount;

    MembraneRule()
        : id(0), kind(RULE_GRAFT), sourceMembrane(0), destMembrane(0),
          targetMatula(1), auxMatula(1), logit(0.0f), deltaPhi(0.15f),
          lastGrad(0.0f), fireCount(0) {}

    float propensity() const; // sigmoid(logit)
};

/// A single Matula-indexed B-series ridge term planted inside a membrane reservoir.
struct PlantedTreeTerm {
    uint64_t matula;     // Matula number tau in A000081
    uint32_t order;      // |tau|
    uint64_t symmetry;   // sigma(tau)
    uint64_t density;    // gamma(tau)
    float    phi;        // learned B-series ridge weight phi_m(tau)
    float    lastGrad;   // dL/d(phi_m(tau))
    uint32_t multiplicity;

    PlantedTreeTerm()
        : matula(1), order(1), symmetry(1), density(1),
          phi(1.0f), lastGrad(0.0f), multiplicity(1) {}
};

/// A P-System membrane compartment holding nested child membranes, Matula-indexed
/// planted B-series ridge terms, and an inline fp32 ESN ODE vector field f(x).
struct Membrane {
    uint32_t                      id;
    std::string                   label;
    uint32_t                      parentId; // 0xFFFFFFFFu for skin (root) membrane
    bool                          dissolved;
    std::vector<uint32_t>         children;
    std::vector<std::string>      atoms;    // symbolic objects inside membrane
    std::vector<PlantedTreeTerm>  planted;  // planted B-series trees tau -> phi_m(tau)

    // Continuous fp32 ESN ODE reservoir state & vector field f(x) = tanh(W x + b) - leak * x
    uint32_t                      dim;
    float                         leak;
    std::vector<float>            state;    // x_m(t) [dim]
    std::vector<float>            W;        // spectral-bounded dynamics matrix [dim * dim]
    std::vector<float>            bias;     // [dim]
    std::vector<float>            lastStepOut; // x_m(t + h)

    Membrane() : id(0), parentId(0xFFFFFFFFu), dissolved(false), dim(0), leak(0.25f) {}

    /// Evaluate exact elementary differential F(tau)(x) recursively via chain & product rules.
    std::vector<float> evalElementaryDifferential(uint64_t matulaTree,
                                                  const std::vector<float>& x) const;
};

struct MembraneStepReport {
    size_t membranesStepped;
    size_t rulesFired;
    double meanLoss;
    double compiledRkResidual;
    size_t compiledRkOrder;

    MembraneStepReport()
        : membranesStepped(0), rulesFired(0), meanLoss(0.0),
          compiledRkResidual(0.0), compiledRkOrder(0) {}
};

/// Partitioned Membrane Computing P-System with planted B-Series ESN ridges,
/// exact adjoint backprop into production rules, and live RK Butcher compilation.
class MembranePSystem {
public:
    explicit MembranePSystem(uint32_t reservoirDim = 16, uint64_t seed = 42);

    /// Parse an S-expression into nested P-System membranes:
    ///   e.g. "(world (story Dawn Hunt) (axioms Gravity))"
    /// Returns skin (root) membrane ID, or 0xFFFFFFFFu on parse error.
    uint32_t loadFromSExpr(const std::string& sexpr);

    /// Serialize the live membrane hierarchy back into a canonical S-expression.
    std::string toSExpr() const;

    /// Create a membrane programmatically under parentId (0xFFFFFFFFu = root).
    uint32_t createMembrane(const std::string& label, uint32_t parentId);

    /// Plant a Matula tree tau (with initial B-series weight phi0, default 1/gamma(tau))
    /// inside membraneId.
    void plantTree(uint32_t membraneId, uint64_t matulaTree, float phi0 = -1.0f);

    /// Plant all rooted trees in A000081 up to maxOrder (initialized to exact flow 1/gamma(tau)).
    void plantAllUpToOrder(uint32_t membraneId, size_t maxOrder);

    /// Add a differentiable P-System production rule. Returns rule ID.
    uint32_t addRule(MembraneRuleKind kind,
                     uint32_t sourceMembrane,
                     uint32_t destMembrane,
                     uint64_t targetMatula,
                     float initLogit = 0.0f,
                     float deltaPhi  = 0.15f,
                     uint64_t auxMatula = 1);

    /// Execute one B-Series forward step for a single membrane with step size h.
    std::vector<float> forwardMembrane(uint32_t membraneId, float h) const;

    /// Execute forward step + exact adjoint backpropagation of MSE + ridge loss
    /// into BOTH the planted B-series ridge weights phi_m(tau) AND the P-System
    /// production rule logits theta_r, then apply discrete rule rewrites!
    /// Returns scalar loss before update.
    double trainStepMembrane(uint32_t membraneId,
                             const std::vector<float>& targetState,
                             float h,
                             float lrPhi        = 0.10f,
                             float lrRule       = 0.25f,
                             float ridgeLambda  = 1e-4f,
                             bool  applyRewrites = true);

    /// Maximally-parallel evolution step across all active membranes using numThreads
    /// worker threads (lock-free across disjoint membranes + barrier for symport/antiport).
    MembraneStepReport stepAllParallel(float h, size_t numThreads = 2);

    /// Compile an adaptive explicit Runge-Kutta Butcher tableau directly from
    /// membraneId's learned B-series weights phi_m(tau) (closes feedback into RK compiler!).
    ButcherTableau compileAdaptiveRK(uint32_t membraneId) const;

    Membrane*       membrane(uint32_t id);
    const Membrane* membrane(uint32_t id) const;
    MembraneRule*       rule(uint32_t id);
    const MembraneRule* rule(uint32_t id) const;

    size_t membraneCount() const { return _membranes.size(); }
    size_t ruleCount() const { return _rules.size(); }
    uint32_t rootId() const { return _rootId; }

private:
    uint32_t                  _dim;
    uint64_t                  _seed;
    uint32_t                  _rootId;
    std::vector<Membrane>     _membranes;
    std::vector<MembraneRule> _rules;

    void initMembraneDynamics(Membrane& m, uint64_t seed) const;
    float effectivePhi(uint32_t membraneId, const PlantedTreeTerm& term) const;
    void applyTriggeredRules(uint32_t membraneId, size_t& firedOut);
    std::string serializeRec(uint32_t id) const;
};

} // namespace matula
} // namespace cog0

#endif // COG0_MATULA_PSYSTEM_H
