/*
 * standalone/src/AtomStore.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <sstream>
#include <stdexcept>

#include "cog0/AtomStore.h"
#include "cog0/Logger.h"

namespace cog0 {

// -----------------------------------------------------------------------
// Helpers

std::string atomTypeName(AtomType t) {
    switch (t) {
        case AtomType::CONCEPT:     return "Concept";
        case AtomType::PREDICATE:   return "Predicate";
        case AtomType::VARIABLE:    return "Variable";
        case AtomType::LIST:        return "List";
        case AtomType::EVALUATION:  return "Evaluation";
        case AtomType::INHERITANCE: return "Inheritance";
        case AtomType::SIMILARITY:  return "Similarity";
        case AtomType::IMPLICATION: return "Implication";
        case AtomType::EXECUTION:   return "Execution";
        case AtomType::STATE:       return "State";
        case AtomType::CUSTOM:      return "Custom";
    }
    return "Unknown";
}

std::string recordKindName(RecordKind k) {
    switch (k) {
        case RecordKind::OBSERVED:   return "OBSERVED";
        case RecordKind::FORECAST:   return "FORECAST";
        case RecordKind::HYPOTHESIS: return "HYPOTHESIS";
        case RecordKind::AXIOM:      return "AXIOM";
        case RecordKind::COMMANDED:  return "COMMANDED";
        case RecordKind::APPLIED:    return "APPLIED";
    }
    return "OBSERVED";
}

RecordKind parseRecordKind(const std::string& s) {
    if (s == "FORECAST")   return RecordKind::FORECAST;
    if (s == "HYPOTHESIS") return RecordKind::HYPOTHESIS;
    if (s == "AXIOM")      return RecordKind::AXIOM;
    if (s == "COMMANDED")  return RecordKind::COMMANDED;
    if (s == "APPLIED")    return RecordKind::APPLIED;
    return RecordKind::OBSERVED;
}

// -----------------------------------------------------------------------
// Atom

Atom::Atom(AtomType type, std::string name)
    : _type(type), _name(std::move(name)) {}

Atom::Atom(AtomType type, HandleVec outgoing)
    : _type(type), _out(std::move(outgoing)) {}

std::string Atom::toStr() const {
    std::ostringstream oss;
    oss << atomTypeName(_type) << "(";
    if (isNode()) {
        oss << '"' << _name << '"';
    } else {
        for (size_t i = 0; i < _out.size(); ++i) {
            if (i) oss << ", ";
            oss << (_out[i] ? _out[i]->toStr() : "NULL");
        }
    }
    oss << ")[" << _truth.strength << "," << _truth.confidence << "]";
    return oss.str();
}

// -----------------------------------------------------------------------
// AtomStore

AtomStore::AtomStore() = default;

AtomStore::LinkKey AtomStore::makeLinkKey(AtomType t, const HandleVec& out) {
    LinkKey k;
    k.type = static_cast<uint8_t>(t);
    const size_t n = out.size();
    k.arity = static_cast<uint8_t>(n < 255 ? n : 255);
    const size_t inlineN = (n <= 4) ? n : 4;
    for (size_t i = 0; i < inlineN; ++i) {
        k.inlineIds[i] = out[i] ? out[i]->id() : 0;
    }
    if (n > 4) {
        k.extraIds.reserve(n - 4);
        for (size_t i = 4; i < n; ++i) {
            k.extraIds.push_back(out[i] ? out[i]->id() : 0);
        }
    }
    return k;
}

Handle AtomStore::addNode(AtomType type, const std::string& name) {
    const size_t ti = typeSlotIdx(type);
    {
        std::shared_lock<std::shared_mutex> rlk(_mutex);
        const auto& nmap = _nodeIndex[ti];
        auto it = nmap.find(name);
        if (it != nmap.end()) return it->second;
    }
    std::unique_lock<std::shared_mutex> lk(_mutex);
    auto& nmap = _nodeIndex[ti];
    auto it = nmap.find(name);
    if (it != nmap.end()) return it->second;

    auto atom  = std::make_shared<Atom>(type, name);
    atom->_id  = _nextId++;
    _byId[atom->_id]     = atom;
    _atomSlot[atom->_id] = _allAtoms.size();
    _allAtoms.push_back(atom);
    nmap[name]           = atom;
    auto& tvec = _typeIndex[ti];
    _typeSlot[atom->_id] = tvec.size();
    tvec.push_back(atom);
    return atom;
}

Handle AtomStore::addLink(AtomType type, HandleVec outgoing) {
    const size_t ti = typeSlotIdx(type);
    LinkKey key = makeLinkKey(type, outgoing);
    {
        std::shared_lock<std::shared_mutex> rlk(_mutex);
        auto it = _linkIndex.find(key);
        if (it != _linkIndex.end()) return it->second;
    }
    std::unique_lock<std::shared_mutex> lk(_mutex);
    auto it = _linkIndex.find(key);
    if (it != _linkIndex.end()) return it->second;

    auto atom  = std::make_shared<Atom>(type, std::move(outgoing));
    atom->_id  = _nextId++;
    _byId[atom->_id]     = atom;
    _atomSlot[atom->_id] = _allAtoms.size();
    _allAtoms.push_back(atom);
    _linkIndex.emplace(std::move(key), atom);
    auto& tvec = _typeIndex[ti];
    _typeSlot[atom->_id] = tvec.size();
    tvec.push_back(atom);
    registerIncoming(atom);
    return atom;
}

Handle AtomStore::getNode(AtomType type, const std::string& name) const {
    const size_t ti = typeSlotIdx(type);
    std::shared_lock<std::shared_mutex> lk(_mutex);
    const auto& nmap = _nodeIndex[ti];
    auto it = nmap.find(name);
    return (it != nmap.end()) ? it->second : nullptr;
}

Handle AtomStore::getLink(AtomType type, const HandleVec& out) const {
    LinkKey key = makeLinkKey(type, out);
    std::shared_lock<std::shared_mutex> lk(_mutex);
    auto it = _linkIndex.find(key);
    return (it != _linkIndex.end()) ? it->second : nullptr;
}

HandleVec AtomStore::getByType(AtomType type) const {
    const size_t ti = typeSlotIdx(type);
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return _typeIndex[ti];
}

HandleVec AtomStore::getIncoming(const Handle& h) const {
    if (!h) return {};
    std::shared_lock<std::shared_mutex> lk(_mutex);
    HandleVec result;
    auto it = _incoming.find(h->id());
    if (it != _incoming.end()) {
        result.reserve(it->second.size());
        for (size_t lid : it->second) {
            auto jt = _byId.find(lid);
            if (jt != _byId.end()) result.push_back(jt->second);
        }
    }
    return result;
}

void AtomStore::remove(const Handle& h) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    if (h->isLink()) unregisterIncoming(h);
    _byId.erase(h->id());
    auto slotIt = _atomSlot.find(h->id());
    if (slotIt != _atomSlot.end()) {
        size_t idx = slotIt->second;
        size_t lastIdx = _allAtoms.size() - 1;
        if (idx != lastIdx) {
            _allAtoms[idx] = _allAtoms[lastIdx];
            _atomSlot[_allAtoms[idx]->id()] = idx;
        }
        _allAtoms.pop_back();
        _atomSlot.erase(slotIt);
    }
    const size_t ti = typeSlotIdx(h->type());
    if (h->isNode())
        _nodeIndex[ti].erase(h->name());
    else
        _linkIndex.erase(makeLinkKey(h->type(), h->out()));

    // O(1) swap-and-pop removal from flat type array
    auto tslotIt = _typeSlot.find(h->id());
    if (tslotIt != _typeSlot.end()) {
        auto& vec = _typeIndex[ti];
        size_t idx = tslotIt->second;
        size_t lastIdx = vec.size() - 1;
        if (idx != lastIdx) {
            vec[idx] = vec[lastIdx];
            _typeSlot[vec[idx]->id()] = idx;
        }
        vec.pop_back();
        _typeSlot.erase(tslotIt);
    }
}

HandleVec AtomStore::allAtoms() const {
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return _allAtoms;
}

size_t AtomStore::size() const {
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return _byId.size();
}

void AtomStore::clear() {
    std::unique_lock<std::shared_mutex> lk(_mutex);
    _byId.clear();
    _allAtoms.clear();
    _atomSlot.clear();
    _typeSlot.clear();
    for (auto& m : _nodeIndex) m.clear();
    _linkIndex.clear();
    _incoming.clear();
    for (auto& v : _typeIndex) v.clear();
    _nextId = 1;
}

// -----------------------------------------------------------------------
// Persistence helpers (private static)

namespace {

// Escape a string for the snapshot format (backslash-escapes " and \)
std::string quoteAtomName(const std::string& s) {
    std::string r;
    r.reserve(s.size() + 2);
    r += '"';
    for (char c : s) {
        if (c == '"')       { r += '\\'; r += '"'; }
        else if (c == '\\') { r += '\\'; r += '\\'; }
        else if (c == '\n') { r += '\\'; r += 'n'; }
        else                 { r += c; }
    }
    r += '"';
    return r;
}

// Read a quoted string starting after the opening '"' is consumed.
// Caller must position the stream just before the opening '"'.
// Returns empty string if the opening quote is not found or the stream fails.
std::string readQuotedAtomName(std::istream& is) {
    char c;
    // Skip whitespace and find the opening quote
    while (is.get(c) && c != '"') {}
    if (!is) return ""; // opening quote not found
    std::string result;
    while (is.get(c) && c != '"') {
        if (c == '\\') {
            char esc;
            if (is.get(esc)) {
                switch (esc) {
                    case '"':  result += '"';  break;
                    case '\\': result += '\\'; break;
                    case 'n':  result += '\n'; break;
                    default:   result += esc;  break;
                }
            }
        } else {
            result += c;
        }
    }
    return result;
}

} // anonymous namespace

bool AtomStore::saveToFile(const std::string& path) const {
    std::shared_lock<std::shared_mutex> lk(_mutex);

    std::ofstream fs(path);
    if (!fs.is_open()) return false;

    // Collect all atoms sorted by id (topological order: lower ids come first)
    std::vector<Handle> sorted;
    sorted.reserve(_byId.size());
    for (const auto& kv : _byId) sorted.push_back(kv.second);
    std::sort(sorted.begin(), sorted.end(),
              [](const Handle& a, const Handle& b) { return a->id() < b->id(); });

    fs << "# cog0-atomstore-snapshot v1\n";
    fs << "next_id " << _nextId << "\n";

    for (const auto& atom : sorted) {
        if (atom->isNode()) {
            fs << "node "
               << atom->id() << " "
               << static_cast<int>(atom->type()) << " "
               << quoteAtomName(atom->name()) << " "
               << atom->tv().strength << " "
               << atom->tv().confidence << " "
               << atom->sti() << " "
               << atom->lti() << "\n";
        } else {
            fs << "link "
               << atom->id() << " "
               << static_cast<int>(atom->type()) << " "
               << atom->out().size();
            for (const auto& out : atom->out())
                fs << " " << (out ? out->id() : 0);
            fs << " "
               << atom->tv().strength << " "
               << atom->tv().confidence << " "
               << atom->sti() << " "
               << atom->lti() << "\n";
        }
    }
    return fs.good();
}

bool AtomStore::loadFromFile(const std::string& path) {
    std::ifstream fs(path);
    if (!fs.is_open()) return false;

    // Parse into temporary containers so a malformed file never wipes or
    // partially corrupts an existing AtomStore.
    std::unordered_map<size_t, Handle>                                   newById;
    std::array<std::unordered_map<std::string, Handle>, kAtomTypeCount>  newNodeIndex;
    std::unordered_map<LinkKey, Handle, LinkKeyHash>                     newLinkIndex;
    std::unordered_map<size_t, std::vector<size_t>>                      newIncoming;
    std::array<HandleVec, kAtomTypeCount>                                newTypeIndex;
    std::unordered_map<size_t, size_t>                                   newTypeSlot;
    size_t                                                               newNextId = 1;
    std::unordered_map<size_t, Handle>                                   idMap;

    std::string line;
    while (std::getline(fs, line)) {
        if (line.empty() || line[0] == '#') continue;

        std::istringstream iss(line);
        std::string kind;
        iss >> kind;

        if (kind == "next_id") {
            if (!(iss >> newNextId)) return false;

        } else if (kind == "node") {
            size_t id = 0; int typeInt = 0;
            if (!(iss >> id >> typeInt)) return false;
            std::string name = readQuotedAtomName(iss);
            double tvs = 1.0, tvc = 1.0, sti = 0.0, lti = 0.0;
            iss >> tvs >> tvc >> sti >> lti;

            auto atom = std::make_shared<Atom>(static_cast<AtomType>(typeInt), name);
            atom->_id = id;
            atom->setTV({tvs, tvc});
            atom->setSTI(sti);
            atom->setLTI(lti);

            newById[id] = atom;
            const size_t ti = typeSlotIdx(static_cast<AtomType>(typeInt));
            newNodeIndex[ti][name] = atom;
            newTypeSlot[id] = newTypeIndex[ti].size();
            newTypeIndex[ti].push_back(atom);
            idMap[id] = atom;
            if (id >= newNextId) newNextId = id + 1;

        } else if (kind == "link") {
            size_t id = 0; int typeInt = 0; size_t nOut = 0;
            if (!(iss >> id >> typeInt >> nOut)) return false;

            HandleVec outgoing;
            outgoing.reserve(nOut);
            for (size_t i = 0; i < nOut; ++i) {
                size_t outId = 0;
                if (!(iss >> outId)) return false;
                auto it = idMap.find(outId);
                if (it == idMap.end()) {
                    // Snapshot references an id that hasn't been created yet —
                    // this indicates a malformed or out-of-order snapshot file.
                    logger().error("[AtomStore] loadFromFile: missing atom id="
                                   + std::to_string(outId));
                    return false;
                }
                outgoing.push_back(it->second);
            }
            double tvs = 1.0, tvc = 1.0, sti = 0.0, lti = 0.0;
            iss >> tvs >> tvc >> sti >> lti;

            auto atom = std::make_shared<Atom>(static_cast<AtomType>(typeInt), outgoing);
            atom->_id = id;
            atom->setTV({tvs, tvc});
            atom->setSTI(sti);
            atom->setLTI(lti);

            newById[id] = atom;
            const size_t ti = typeSlotIdx(static_cast<AtomType>(typeInt));
            newLinkIndex[makeLinkKey(static_cast<AtomType>(typeInt), outgoing)] = atom;
            newTypeSlot[id] = newTypeIndex[ti].size();
            newTypeIndex[ti].push_back(atom);
            for (const auto& out : outgoing) {
                if (out) newIncoming[out->id()].push_back(id);
            }
            idMap[id] = atom;
            if (id >= newNextId) newNextId = id + 1;
        }
    }

    std::unique_lock<std::shared_mutex> lk(_mutex);
    _byId      = std::move(newById);
    _allAtoms.clear();
    _atomSlot.clear();
    _allAtoms.reserve(_byId.size());
    for (const auto& kv : _byId) {
        _atomSlot[kv.first] = _allAtoms.size();
        _allAtoms.push_back(kv.second);
    }
    _nodeIndex = std::move(newNodeIndex);
    _linkIndex = std::move(newLinkIndex);
    _incoming  = std::move(newIncoming);
    _typeIndex = std::move(newTypeIndex);
    _typeSlot  = std::move(newTypeSlot);
    _nextId    = newNextId;
    return true;
}

void AtomStore::registerIncoming(const Handle& link) {
    // _mutex already held by caller
    for (const auto& out : link->out()) {
        if (out) _incoming[out->id()].push_back(link->id());
    }
}

void AtomStore::unregisterIncoming(const Handle& link) {
    // _mutex already held by caller
    for (const auto& out : link->out()) {
        if (!out) continue;
        auto it = _incoming.find(out->id());
        if (it == _incoming.end()) continue;
        auto& vec = it->second;
        vec.erase(std::remove(vec.begin(), vec.end(), link->id()), vec.end());
        if (vec.empty()) _incoming.erase(it);
    }
}

Handle AtomStore::assertContradiction(const Handle& a, const Handle& b, double strength) {
    if (!a || !b) return nullptr;
    auto pred = addNode(AtomType::PREDICATE, "contradicts");
    auto list = addLink(AtomType::LIST, {a, b});
    auto eval = addLink(AtomType::EVALUATION, {pred, list});
    {
        std::unique_lock<std::shared_mutex> lk(_mutex);
        eval->setTV(TruthValue{strength, 1.0});
        eval->setInertia(5.0);
        eval->setRecordKind(RecordKind::AXIOM);
    }
    return eval;
}

std::vector<AtomStore::ConceptSnapshot> AtomStore::snapshotConcepts() const {
    std::shared_lock<std::shared_mutex> lk(_mutex);
    const auto& vec = _typeIndex[typeSlotIdx(AtomType::CONCEPT)];
    std::vector<ConceptSnapshot> out;
    out.reserve(vec.size());
    for (const auto& c : vec) {
        if (!c) continue;
        out.push_back(ConceptSnapshot{
            c, c->_name, c->_truth.strength, c->_truth.confidence, c->_sti, c->_truth.recordKind, c->_lti
        });
    }
    return out;
}

std::vector<AtomStore::ConceptSnapshot> AtomStore::snapshotTopConceptsLocked(size_t maxCount) const {
    std::vector<ConceptSnapshot> out;
    const auto& vec = _typeIndex[typeSlotIdx(AtomType::CONCEPT)];
    if (vec.empty() || maxCount == 0) return out;
    if (vec.size() <= maxCount) {
        out.reserve(vec.size());
        for (const auto& c : vec) {
            if (!c) continue;
            out.push_back(ConceptSnapshot{
                c, c->_name, c->_truth.strength, c->_truth.confidence, c->_sti, c->_truth.recordKind
            });
        }
        return out;
    }

    struct Ranked { size_t idx; double score; };
    std::vector<Ranked> ranked;
    ranked.reserve(vec.size());
    for (size_t i = 0; i < vec.size(); ++i) {
        const auto& c = vec[i];
        if (!c) continue;
        double score = c->_sti * 2.0 + c->_truth.strength * c->_truth.confidence * 0.5
                     + std::fabs(c->_truth.resonance);
        ranked.push_back({i, score});
    }
    if (ranked.size() > maxCount) {
        std::nth_element(ranked.begin(), ranked.begin() + static_cast<ptrdiff_t>(maxCount), ranked.end(),
                         [](const Ranked& a, const Ranked& b) { return a.score > b.score; });
        ranked.resize(maxCount);
    }
    out.reserve(ranked.size());
    for (const auto& r : ranked) {
        const auto& c = vec[r.idx];
        out.push_back(ConceptSnapshot{
            c, c->_name, c->_truth.strength, c->_truth.confidence, c->_sti, c->_truth.recordKind, c->_lti
        });
    }
    return out;
}

std::vector<AtomStore::ConceptSnapshot> AtomStore::snapshotTopConcepts(size_t maxCount) const {
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return snapshotTopConceptsLocked(maxCount);
}

std::vector<AtomStore::ConceptSnapshot> AtomStore::groundAndSnapshot(
    const std::string& focusConcept,
    size_t maxCount,
    double minSTI,
    double forceS,
    double forceC)
{
    if (focusConcept.empty()) {
        std::shared_lock<std::shared_mutex> lk(_mutex);
        return snapshotTopConceptsLocked(maxCount);
    }
    std::unique_lock<std::shared_mutex> lk(_mutex);
    const size_t ti = typeSlotIdx(AtomType::CONCEPT);
    auto& nmap = _nodeIndex[ti];
    Handle node;
    auto it = nmap.find(focusConcept);
    if (it != nmap.end()) {
        node = it->second;
    } else {
        node = std::make_shared<Atom>(AtomType::CONCEPT, focusConcept);
        node->_id = _nextId++;
        _byId[node->_id]     = node;
        _atomSlot[node->_id] = _allAtoms.size();
        _allAtoms.push_back(node);
        nmap[focusConcept]   = node;
        auto& tvec = _typeIndex[ti];
        _typeSlot[node->_id] = tvec.size();
        tvec.push_back(node);
    }
    if (node->_sti < minSTI) node->_sti = minSTI;
    node->_truth.forceS += forceS;
    node->_truth.forceC += forceC;
    return snapshotTopConceptsLocked(maxCount);
}

void AtomStore::applyForce(const Handle& h, double dS, double dC) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    h->_truth.forceS += dS;
    h->_truth.forceC += dC;
}

void AtomStore::applyResonance(const Handle& h, double resonance, double stiBoost) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    if (h->_truth.recordKind != RecordKind::AXIOM) {
        h->_truth.resonance = std::max(-1.0, std::min(1.0, resonance));
    }
    if (stiBoost != 0.0) {
        h->_sti = std::min(1.0, h->_sti + stiBoost);
    }
}

void AtomStore::applyResonanceBatch(const std::vector<ResonanceUpdate>& updates) {
    if (updates.empty()) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    for (const auto& u : updates) {
        if (!u.atom) continue;
        // Authoritative boundary: subsymbolic resonance never overrides AXIOM truth dynamics
        if (u.atom->_truth.recordKind != RecordKind::AXIOM) {
            u.atom->_truth.resonance = std::max(-1.0, std::min(1.0, u.resonance));
        }
        if (u.stiBoost != 0.0) {
            u.atom->_sti = std::min(1.0, u.atom->_sti + u.stiBoost);
        }
    }
}

void AtomStore::applyAttentionBatch(const std::vector<AttentionUpdate>& updates) {
    if (updates.empty()) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    for (const auto& u : updates) {
        if (!u.atom) continue;
        u.atom->_sti = u.sti;
        u.atom->_lti = u.lti;
    }
}

void AtomStore::boostSTI(const Handle& h, double minSTI) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    if (h->_sti < minSTI) h->_sti = minSTI;
}

void AtomStore::setDynamics(const Handle& h, TruthValue tv, double inertia, RecordKind kind) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    h->setTV(tv);
    h->setInertia(inertia);
    h->setRecordKind(kind);
}

void AtomStore::setTransportEnabled(const Handle& h, bool enabled) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    h->_truth.transportEnabled = enabled;
}

void AtomStore::setRecordKind(const Handle& h, RecordKind kind) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    h->_truth.recordKind = kind;
}

std::vector<AtomStore::LinkSnapshot> AtomStore::snapshotBinaryLinks(AtomType type) const {
    std::shared_lock<std::shared_mutex> lk(_mutex);
    const auto& vec = _typeIndex[typeSlotIdx(type)];
    std::vector<LinkSnapshot> out;
    out.reserve(vec.size());
    for (const auto& lnk : vec) {
        if (!lnk || lnk->out().size() < 2) continue;
        const auto& src = lnk->out()[0];
        const auto& dst = lnk->out()[1];
        if (!src || !dst) continue;
        out.push_back(LinkSnapshot{
            lnk, src, dst,
            lnk->_truth.strength,
            lnk->_truth.confidence,
            lnk->_truth.transportEnabled,
            src->_sti,
            dst->_sti
        });
    }
    return out;
}

TruthValue AtomStore::getTV(const Handle& h) const {
    if (!h) return TruthValue{0.0, 0.0};
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return TruthValue{h->_truth.strength, h->_truth.confidence};
}

bool AtomStore::isTransportEnabled(const Handle& h) const {
    if (!h) return false;
    std::shared_lock<std::shared_mutex> lk(_mutex);
    return h->_truth.transportEnabled;
}

void AtomStore::setTV(const Handle& h, TruthValue tv) {
    if (!h) return;
    std::unique_lock<std::shared_mutex> lk(_mutex);
    h->setTV(tv);
}

PhysisMetrics AtomStore::stepPhysics(double dt, double damping, double coupling) {
    PhysisMetrics metrics;
    if (dt <= 0.0) return metrics;

    std::unique_lock<std::shared_mutex> lk(_mutex);
    if (_byId.empty()) return metrics;

    double coherenceSum = 0.0;
    size_t coherenceCount = 0;

    // 1. Symbolic forward support: INHERITANCE & IMPLICATION (A -> B)
    //    Guarded port separation: links with transportEnabled=false stay in the passive
    //    hypergraph skeleton without conducting active belief flow.
    for (AtomType lt : {AtomType::INHERITANCE, AtomType::IMPLICATION}) {
        const auto& links = _typeIndex[typeSlotIdx(lt)];
        for (const auto& link : links) {
            if (!link || !link->_truth.transportEnabled || link->out().size() < 2) continue;
            const auto& A = link->out()[0];
            const auto& B = link->out()[1];
            if (!A || !B) continue;

            double w = link->_truth.strength * link->_truth.confidence;
            double targetB = w * A->_truth.strength;
            double diff = targetB - B->_truth.strength;
            if (diff > 0.0) {
                double f = coupling * A->_truth.confidence * diff;
                B->_truth.forceS += f;
                B->_truth.forceC += 0.25 * f;
            }
            coherenceSum += 1.0 - std::min(1.0, std::max(0.0, diff));
            ++coherenceCount;
        }
    }

    // 2. Symmetric coherence diffusion: SIMILARITY (A ~ B)
    {
        const auto& simLinks = _typeIndex[typeSlotIdx(AtomType::SIMILARITY)];
        for (const auto& link : simLinks) {
            if (!link || !link->_truth.transportEnabled || link->out().size() < 2) continue;
            const auto& A = link->out()[0];
            const auto& B = link->out()[1];
            if (!A || !B) continue;

            double w = link->_truth.strength * link->_truth.confidence;
            double delta = B->_truth.strength - A->_truth.strength;
            double f = 0.5 * coupling * w * delta;
            A->_truth.forceS += f;
            B->_truth.forceS -= f;
            coherenceSum += 1.0 - std::min(1.0, std::fabs(delta) * w);
            ++coherenceCount;
        }
    }

    // 3. Contradiction repulsion: Evaluation(Predicate("contradicts"), List(A, B))
    //    Consistent physis forbids simultaneous high belief in mutually exclusive atoms.
    {
        const auto& evalLinks = _typeIndex[typeSlotIdx(AtomType::EVALUATION)];
        for (const auto& ev : evalLinks) {
            if (!ev || !ev->_truth.transportEnabled || ev->out().size() < 2) continue;
            const auto& pred = ev->out()[0];
            const auto& argL = ev->out()[1];
            if (!pred || !pred->isNode() || pred->name() != "contradicts") continue;
            if (!argL || !argL->isLink() || argL->out().size() < 2) continue;
            const auto& A = argL->out()[0];
            const auto& B = argL->out()[1];
            if (!A || !B) continue;

            double w  = ev->_truth.strength;
            double sA = A->_truth.strength;
            double sB = B->_truth.strength;
            double overlap = std::max(0.0, sA + sB - 1.0);
            if (overlap > 0.0) {
                metrics.contradictionTension += overlap * w;
                // Weighted evidence authority determines which belief yields
                double authA = sA * A->_truth.confidence * A->_truth.inertia;
                double authB = sB * B->_truth.confidence * B->_truth.inertia;
                double repel = 2.5 * coupling * w * overlap;
                if (authA > authB + 1e-6) {
                    B->_truth.forceS -= repel;
                    B->_truth.forceC -= 0.3 * repel;
                    A->_truth.forceS += 0.2 * repel;
                } else if (authB > authA + 1e-6) {
                    A->_truth.forceS -= repel;
                    A->_truth.forceC -= 0.3 * repel;
                    B->_truth.forceS += 0.2 * repel;
                } else {
                    // Equal authority -> symmetrical uncertainty reduction
                    A->_truth.forceS -= 0.5 * repel;
                    B->_truth.forceS -= 0.5 * repel;
                }
            }
            coherenceSum += 1.0 - std::min(1.0, overlap);
            ++coherenceCount;
        }
    }

    // 4. Semi-implicit Euler integration over contiguous _allAtoms array (cache-friendly)
    double dampFactor = std::max(0.0, 1.0 - damping * dt);
    for (const auto& atom : _allAtoms) {
        auto& td   = atom->_truth;

        // Effective mass: explicit inertia + stability from LTI, softened by active STI attention
        double effectiveMass = std::max(0.2, td.inertia + 0.5 * std::max(0.0, atom->_lti));
        double attentionGain = 1.0 + 0.5 * std::max(0.0, atom->_sti);

        // Narrative resonance gently couples subsymbolic (story) coherence into [world]
        double totalForceS = (td.forceS + 0.15 * td.resonance) * attentionGain;
        double totalForceC = td.forceC * attentionGain;

        td.velS = td.velS * dampFactor + (totalForceS / effectiveMass) * dt;
        td.velC = td.velC * dampFactor + (totalForceC / effectiveMass) * dt;

        td.strength   = std::max(0.0, std::min(1.0, td.strength + td.velS * dt));
        td.confidence = std::max(0.0, std::min(1.0, td.confidence + td.velC * dt));

        // Reset boundary velocities so clamped atoms don't carry ghost momentum
        if ((td.strength <= 0.0 && td.velS < 0.0) || (td.strength >= 1.0 && td.velS > 0.0))
            td.velS = 0.0;
        if ((td.confidence <= 0.0 && td.velC < 0.0) || (td.confidence >= 1.0 && td.velC > 0.0))
            td.velC = 0.0;

        // Guarded pruning: refuted HYPOTHESIS links stop conducting belief flow while
        // remaining in the passive hypergraph skeleton for audit provenance.
        if (atom->isLink() && td.recordKind == RecordKind::HYPOTHESIS && td.strength < 0.15) {
            td.transportEnabled = false;
        }

        // Clear per-step impulse accumulators & gently decay resonance
        td.forceS    = 0.0;
        td.forceC    = 0.0;
        td.resonance *= 0.85;

        metrics.kineticEnergy += 0.5 * (td.velS * td.velS + td.velC * td.velC);
        ++metrics.atomsUpdated;
    }

    metrics.coherence = (coherenceCount > 0)
        ? (coherenceSum / static_cast<double>(coherenceCount))
        : 1.0;
    return metrics;
}

} // namespace cog0
