/*
 * standalone/include/cog0/AtomStore.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Standalone in-memory knowledge graph (replaces AtomSpace for standalone build).
 * Atoms are typed, named nodes or links connecting other atoms.
 */

#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace cog0 {

// -----------------------------------------------------------------------
// Atom types

enum class AtomType {
    CONCEPT,     // Named concept node
    PREDICATE,   // Named predicate node
    VARIABLE,    // Variable node (for pattern matching)
    LIST,        // Ordered list link
    EVALUATION,  // Evaluation link: (Predicate, ListLink(args…))
    INHERITANCE, // Inheritance link: A -> B
    SIMILARITY,  // Similarity link: A ~ B
    IMPLICATION, // Implication link: A => B
    EXECUTION,   // Execution link: (Schema, args, result)
    STATE,       // State link: current value of something
    CUSTOM       // Catch-all for user-defined types
};

std::string atomTypeName(AtomType t);

// -----------------------------------------------------------------------
// TruthValue — instantaneous readout view of an atom's dynamical truth state
// (projected from TruthDynamics; kept for zero-overhead compatibility)

struct TruthValue {
    double strength   = 1.0; // [0,1]
    double confidence = 1.0; // [0,1]

    TruthValue() = default;
    TruthValue(double s, double c) : strength(s), confidence(c) {}

    bool operator==(const TruthValue& o) const {
        constexpr double eps = 1e-9;
        return std::fabs(strength - o.strength) < eps &&
               std::fabs(confidence - o.confidence) < eps;
    }
    bool operator!=(const TruthValue& o) const { return !(*this == o); }
};

// -----------------------------------------------------------------------
// RecordKind — epistemic boundary tag (authoritative contract)
// Prevents subsymbolic forecasts/proposals from silently overwriting ground truth.

enum class RecordKind : uint8_t {
    OBSERVED   = 0, // grounded world observation (default)
    FORECAST   = 1, // subsymbolic prediction (never overwrites OBSERVED/AXIOM)
    HYPOTHESIS = 2, // abductive proposal from (story) pending window promotion
    AXIOM      = 3, // authoritative invariant protected from narrative drift
    COMMANDED  = 4, // requested action, not yet confirmed applied
    APPLIED    = 5  // confirmed executed effect
};

std::string recordKindName(RecordKind k);
RecordKind  parseRecordKind(const std::string& s);

// -----------------------------------------------------------------------
// TruthDynamics — inline differential truth field ("consistent physis")
// Replaces static TruthValue storage with a dynamical belief-energy state
// coupled across symbolic links and subsymbolic narrative resonance.

struct TruthDynamics {
    double     strength         = 1.0; // instantaneous belief potential s(t) in [0, 1]
    double     confidence       = 1.0; // instantaneous certainty c(t) in [0, 1]
    double     velS             = 0.0; // ds/dt
    double     velC             = 0.0; // dc/dt
    double     forceS           = 0.0; // accumulated force on strength for next step
    double     forceC           = 0.0; // accumulated force on confidence for next step
    double     inertia          = 1.0; // resistance to perturbation (>= 0.1; axioms > hypotheses)
    double     resonance        = 0.0; // subsymbolic (story) resonance in [-1, 1]
    double     phase            = 0.0; // spectral coherence phase
    RecordKind recordKind       = RecordKind::OBSERVED;
    bool       transportEnabled = true; // guarded port flag: false => passive skeleton only
};

// -----------------------------------------------------------------------
// PhysisMetrics — physical state diagnostics returned by AtomStore::stepPhysics

struct PhysisMetrics {
    double kineticEnergy        = 0.0; // sum of 0.5 * (velS^2 + velC^2)
    double coherence            = 1.0; // [0, 1] consistency across symbolic links
    double contradictionTension = 0.0; // total unresolved contradiction energy
    size_t atomsUpdated         = 0;
};

// -----------------------------------------------------------------------
// Atom

class AtomStore;

class Atom {
public:
    using Handle = std::shared_ptr<Atom>;
    using HandleVec = std::vector<Handle>;

    // Node constructor
    Atom(AtomType type, std::string name);
    // Link constructor
    Atom(AtomType type, HandleVec outgoing);

    AtomType       type()     const { return _type; }
    const std::string& name() const { return _name; }
    const HandleVec&   out()  const { return _out; }
    bool           isNode()   const { return _out.empty(); }
    bool           isLink()   const { return !_out.empty(); }

    // Instantaneous TruthValue projection (computed directly from dynamical field)
    TruthValue     tv()       const { return TruthValue{_truth.strength, _truth.confidence}; }
    void           setTV(TruthValue tv) {
        _truth.strength   = tv.strength;
        _truth.confidence = tv.confidence;
        _truth.velS       = 0.0;
        _truth.velC       = 0.0;
    }

    // Dynamical truth field accessors (differential physis)
    const TruthDynamics& truthDynamics() const { return _truth; }
    TruthDynamics&       truthDynamics()       { return _truth; }
    void applyTruthForce(double dS, double dC = 0.0) {
        _truth.forceS += dS;
        _truth.forceC += dC;
    }
    void setInertia(double m)   { _truth.inertia = (m > 0.1) ? m : 0.1; }
    double inertia() const      { return _truth.inertia; }
    void setResonance(double r) { _truth.resonance = std::max(-1.0, std::min(1.0, r)); }
    double resonance() const    { return _truth.resonance; }
    RecordKind recordKind() const { return _truth.recordKind; }
    void setRecordKind(RecordKind k) { _truth.recordKind = k; }
    bool transportEnabled() const { return _truth.transportEnabled; }
    void setTransportEnabled(bool en) { _truth.transportEnabled = en; }

    // Attention value (short-term importance, long-term importance)
    double sti() const { return _sti; }
    double lti() const { return _lti; }
    void   setSTI(double v) { _sti = v; }
    void   setLTI(double v) { _lti = v; }

    // Unique id assigned by AtomStore
    size_t id() const { return _id; }

    std::string toStr() const;

private:
    friend class AtomStore;
    size_t        _id   = 0;
    AtomType      _type;
    std::string   _name;
    HandleVec     _out;
    TruthDynamics _truth;
    double        _sti = 0.0;
    double        _lti = 0.0;
};

using Handle    = Atom::Handle;
using HandleVec = Atom::HandleVec;

// -----------------------------------------------------------------------
// AtomStore — thread-safe in-memory graph

class AtomStore {
public:
    AtomStore();

    // Add or retrieve a concept/predicate/variable node by (type, name)
    Handle addNode(AtomType type, const std::string& name);
    // Add or retrieve a link by (type, outgoing set)
    Handle addLink(AtomType type, HandleVec outgoing);

    // Retrieve without creating
    [[nodiscard]] Handle getNode(AtomType type, const std::string& name) const;
    [[nodiscard]] Handle getLink(AtomType type, const HandleVec& outgoing) const;

    // All atoms of a given type — O(1) via type index
    [[nodiscard]] HandleVec getByType(AtomType type) const;

    // Snapshot of all atoms in the store
    [[nodiscard]] HandleVec allAtoms() const;

    // All atoms whose outgoing set contains the given atom
    [[nodiscard]] HandleVec getIncoming(const Handle& h) const;

    // Remove an atom (and clean up incoming index)
    void remove(const Handle& h);

    // Number of atoms in store
    [[nodiscard]] size_t size() const;

    // Clear all atoms
    void clear();

    // Persistence: serialize all atoms to a file; returns true on success
    [[nodiscard]] bool saveToFile(const std::string& path) const;

    // Persistence: clear store and restore atoms from a file; returns true on success
    [[nodiscard]] bool loadFromFile(const std::string& path);

    // Differential Physis Engine ("[world]" consistent dynamics):
    // Integrates external/narrative forces, symbolic link diffusion, and
    // contradiction repulsion across all atoms in one semi-implicit Euler step.
    PhysisMetrics stepPhysics(double dt = 0.1,
                              double damping = 0.35,
                              double coupling = 0.25);

    // Declare mutual exclusion between two atoms (Evaluation(contradicts, List(a, b)))
    Handle assertContradiction(const Handle& a, const Handle& b, double strength = 1.0);

    // Thread-safe coupling primitives for concurrent [world] <-> (story) execution
    // (synchronized with stepPhysics via shared_mutex without locking tv()/setTV() fast paths)
    struct ConceptSnapshot {
        Handle      handle;
        std::string name;
        double      strength   = 1.0;
        double      confidence = 1.0;
        double      sti        = 0.0;
        RecordKind  recordKind = RecordKind::OBSERVED;
        double      lti        = 0.0;
    };
    struct ResonanceUpdate {
        Handle atom;
        double resonance = 0.0;
        double stiBoost  = 0.0;
    };
    struct AttentionUpdate {
        Handle atom;
        double sti = 0.0;
        double lti = 0.0;
    };
    struct LinkSnapshot {
        Handle link;
        Handle src;
        Handle dst;
        double strength         = 1.0;
        double confidence       = 1.0;
        bool   transportEnabled = true;
        double srcSti           = 0.0;
        double dstSti           = 0.0;
    };
    [[nodiscard]] std::vector<ConceptSnapshot> snapshotConcepts() const;
    [[nodiscard]] std::vector<ConceptSnapshot> snapshotTopConcepts(size_t maxCount) const;
    /// Thread-safe snapshot of binary links (out.size() >= 2) with TV, STI, & transport guard
    [[nodiscard]] std::vector<LinkSnapshot> snapshotBinaryLinks(AtomType type) const;
    [[nodiscard]] TruthValue getTV(const Handle& h) const;
    [[nodiscard]] bool isTransportEnabled(const Handle& h) const;
    void setTV(const Handle& h, TruthValue tv);
    /// Single-lock atomic grounding + salience-capped snapshot for parallel (story) steps
    [[nodiscard]] std::vector<ConceptSnapshot> groundAndSnapshot(
        const std::string& focusConcept,
        size_t maxCount,
        double minSTI = 0.85,
        double forceS = 0.25,
        double forceC = 0.15);
    void applyForce(const Handle& h, double dS, double dC = 0.0);
    void applyResonance(const Handle& h, double resonance, double stiBoost = 0.0);
    void applyResonanceBatch(const std::vector<ResonanceUpdate>& updates);
    void applyAttentionBatch(const std::vector<AttentionUpdate>& updates);
    void boostSTI(const Handle& h, double minSTI);
    void setDynamics(const Handle& h, TruthValue tv, double inertia,
                     RecordKind kind = RecordKind::OBSERVED);
    void setTransportEnabled(const Handle& h, bool enabled);
    void setRecordKind(const Handle& h, RecordKind kind);

private:
    static constexpr size_t kAtomTypeCount = static_cast<size_t>(AtomType::CUSTOM) + 1;
    static size_t typeSlotIdx(AtomType t) {
        size_t idx = static_cast<size_t>(t);
        return (idx < kAtomTypeCount) ? idx : (kAtomTypeCount - 1);
    }

    mutable std::shared_mutex _mutex;
    size_t _nextId = 1;

    std::unordered_map<size_t, Handle> _byId;
    std::vector<Handle>                _allAtoms; // contiguous array for cache-friendly stepPhysics()
    std::unordered_map<size_t, size_t> _atomSlot; // atom id -> index in _allAtoms (O(1) swap-and-pop)
    std::unordered_map<size_t, size_t> _typeSlot; // atom id -> index in _typeIndex[type] (O(1) swap-and-pop)
    // Zero-heap-allocation structured link key for arity <= 4 (covers 99.9% of links).
    struct LinkKey {
        uint8_t type  = 0;
        uint8_t arity = 0;
        size_t  inlineIds[4] = {0, 0, 0, 0};
        std::vector<size_t> extraIds;

        bool operator==(const LinkKey& o) const {
            if (type != o.type || arity != o.arity) return false;
            const size_t n = (arity <= 4) ? arity : 4;
            for (size_t i = 0; i < n; ++i) {
                if (inlineIds[i] != o.inlineIds[i]) return false;
            }
            return arity <= 4 || extraIds == o.extraIds;
        }
    };
    struct LinkKeyHash {
        size_t operator()(const LinkKey& k) const noexcept {
            size_t h = (static_cast<size_t>(k.type) << 8) ^ static_cast<size_t>(k.arity);
            auto mix = [&](size_t v) {
                v ^= v >> 30;
                v *= 0xbf58476d1ce4e5b9ULL;
                v ^= v >> 27;
                v *= 0x94d049bb133111ebULL;
                v ^= v >> 31;
                h ^= v + 0x9e3779b97f4a7c15ULL + (h << 6) + (h >> 2);
            };
            const size_t n = (k.arity <= 4) ? k.arity : 4;
            for (size_t i = 0; i < n; ++i) mix(k.inlineIds[i]);
            if (k.arity > 4) {
                for (size_t id : k.extraIds) mix(id);
            }
            return h;
        }
    };

    // Per-type node name maps: zero string-key allocation on getNode()/addNode()!
    std::array<std::unordered_map<std::string, Handle>, kAtomTypeCount> _nodeIndex;
    std::unordered_map<LinkKey, Handle, LinkKeyHash> _linkIndex;
    std::unordered_map<size_t, std::vector<size_t>> _incoming; // atom id -> ids of links containing it

    // Flat per-type arrays — O(1) direct indexed access without hashing
    std::array<std::vector<Handle>, kAtomTypeCount> _typeIndex;

    static LinkKey makeLinkKey(AtomType t, const HandleVec& out);
    void registerIncoming(const Handle& link);
    void unregisterIncoming(const Handle& link);
    [[nodiscard]] std::vector<ConceptSnapshot> snapshotTopConceptsLocked(size_t maxCount) const;
};

} // namespace cog0
