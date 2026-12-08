/*
 * standalone/src/ReasoningEngine.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 */

#include <algorithm>
#include <iomanip>
#include <queue>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#include "cog0/Logger.h"
#include "cog0/ReasoningEngine.h"

namespace cog0 {

namespace {

bool containsVariable(const Handle& h) {
    if (!h) return false;
    if (h->type() == AtomType::VARIABLE) return true;
    for (const auto& c : h->out()) {
        if (containsVariable(c)) return true;
    }
    return false;
}

bool unifyAtom(const Handle& pat, const Handle& cand, VariableBinding& bindings) {
    if (!pat || !cand) return false;
    if (pat->type() == AtomType::VARIABLE) {
        auto it = bindings.find(pat->name());
        if (it != bindings.end()) {
            return it->second && it->second->id() == cand->id();
        }
        bindings.emplace(pat->name(), cand);
        return true;
    }
    if (pat->type() != cand->type()) return false;
    if (pat->isNode()) {
        return cand->isNode() && pat->name() == cand->name();
    }
    if (!cand->isLink() || pat->out().size() != cand->out().size()) return false;
    for (size_t i = 0; i < pat->out().size(); ++i) {
        if (!unifyAtom(pat->out()[i], cand->out()[i], bindings)) return false;
    }
    return true;
}

} // namespace

ReasoningEngine::ReasoningEngine(std::shared_ptr<AtomStore> store)
    : _store(std::move(store)) {}

void ReasoningEngine::addRule(InferenceRule::Ptr rule) {
    _rules.push_back(std::move(rule));
    // Keep sorted by descending priority
    std::stable_sort(_rules.begin(), _rules.end(),
        [](const InferenceRule::Ptr& a, const InferenceRule::Ptr& b) {
            return a->priority > b->priority;
        });
}

void ReasoningEngine::addRule(std::string name,
                               InferenceRule::Condition cond,
                               InferenceRule::Action act,
                               double priority) {
    addRule(std::make_shared<InferenceRule>(
        std::move(name), std::move(cond), std::move(act), priority));
}

void ReasoningEngine::removeRule(const std::string& name) {
    _rules.erase(
        std::remove_if(_rules.begin(), _rules.end(),
            [&name](const InferenceRule::Ptr& r) { return r->name == name; }),
        _rules.end());
}

std::vector<InferenceResult> ReasoningEngine::runCycle() {
    std::vector<InferenceResult> results;
    for (auto& rule : _rules) {
        InferenceResult res;
        res.ruleName = rule->name;
        if (rule->condition && rule->condition(*_store)) {
            res.fired = true;
            if (rule->action) rule->action(*_store);
            ++rule->fireCount;
            ++_totalFirings;
            res.notes = "fired (total=" + std::to_string(rule->fireCount) + ")";
            if (logger().level() <= LogLevel::DEBUG) {
                logger().debug("[ReasoningEngine] Rule fired: " + rule->name);
            }
        }
        results.push_back(std::move(res));
    }
    return results;
}

size_t ReasoningEngine::runForwardChaining(size_t maxCycles) {
    size_t totalFired = 0;
    for (size_t cycle = 0; cycle < maxCycles || maxCycles == 0; ++cycle) {
        auto results = runCycle();
        size_t firedThisCycle = 0;
        for (const auto& r : results)
            if (r.fired) ++firedThisCycle;
        totalFired += firedThisCycle;
        if (firedThisCycle == 0) break; // fixed point
        if (maxCycles > 0 && cycle + 1 >= maxCycles) break;
    }
    return totalFired;
}

bool ReasoningEngine::queryExists(AtomType t, const std::string& name) const {
    return _store->getNode(t, name) != nullptr;
}

bool ReasoningEngine::queryInherits(const std::string& child,
                                    const std::string& parent,
                                    bool transitive) const {
    auto childAtom  = _store->getNode(AtomType::CONCEPT, child);
    auto parentAtom = _store->getNode(AtomType::CONCEPT, parent);
    if (!childAtom || !parentAtom) return false;
    auto link = _store->getLink(AtomType::INHERITANCE, {childAtom, parentAtom});
    if (link && _store->isTransportEnabled(link) && _store->getTV(link).strength >= 0.5) return true;
    if (transitive) {
        return proveInherits(child, parent).proved;
    }
    return false;
}

std::vector<VariableBinding> ReasoningEngine::matchPattern(const Handle& pattern) const {
    std::vector<VariableBinding> matches;
    if (!pattern || !_store) return matches;

    HandleVec candidates = (pattern->type() == AtomType::VARIABLE)
        ? _store->allAtoms()
        : _store->getByType(pattern->type());

    for (const auto& cand : candidates) {
        if (!cand || containsVariable(cand)) continue;
        VariableBinding bindings;
        if (unifyAtom(pattern, cand, bindings)) {
            matches.push_back(std::move(bindings));
        }
    }
    return matches;
}

ProofResult ReasoningEngine::proveInherits(const std::string& child,
                                           const std::string& parent,
                                           size_t maxDepth,
                                           double minStrength) const {
    ProofResult res;
    if (!_store) return res;
    auto startAtom = _store->getNode(AtomType::CONCEPT, child);
    auto goalAtom  = _store->getNode(AtomType::CONCEPT, parent);
    if (!startAtom || !goalAtom) return res;

    if (startAtom->id() == goalAtom->id()) {
        res.proved     = true;
        res.strength   = 1.0;
        res.confidence = 1.0;
        res.steps.push_back(child + " == " + parent + " (reflexive)");
        return res;
    }

    struct Edge {
        Handle target;
        double strength;
        double confidence;
        bool   isImplication;
    };

    std::unordered_map<size_t, std::vector<Edge>> adj;
    auto addLinks = [&](AtomType lt, bool isImp) {
        for (const auto& s : _store->snapshotBinaryLinks(lt)) {
            if (!s.transportEnabled || s.strength < minStrength) continue;
            adj[s.src->id()].push_back(Edge{s.dst, s.strength, s.confidence, isImp});
        }
    };
    addLinks(AtomType::INHERITANCE, false);
    addLinks(AtomType::IMPLICATION, true);

    struct PrevStep {
        size_t      prevId = 0;
        std::string prevName;
        std::string currName;
        double      strength   = 1.0;
        double      confidence = 1.0;
        bool        isImplication = false;
    };

    std::unordered_set<size_t> visited;
    std::unordered_map<size_t, PrevStep> cameFrom;
    std::queue<std::pair<Handle, size_t>> q;

    visited.insert(startAtom->id());
    q.push({startAtom, 0});

    bool found = false;
    while (!q.empty()) {
        auto [curr, depth] = q.front();
        q.pop();
        if (depth >= maxDepth) continue;

        auto it = adj.find(curr->id());
        if (it == adj.end()) continue;

        for (const auto& e : it->second) {
            size_t nextId = e.target->id();
            if (visited.count(nextId)) continue;
            visited.insert(nextId);

            cameFrom[nextId] = PrevStep{
                curr->id(), curr->name(), e.target->name(),
                e.strength, e.confidence, e.isImplication
            };

            if (nextId == goalAtom->id()) {
                found = true;
                break;
            }
            q.push({e.target, depth + 1});
        }
        if (found) break;
    }

    if (!found) return res;

    // Reconstruct path from goal back to start
    std::vector<PrevStep> chain;
    size_t curId = goalAtom->id();
    while (curId != startAtom->id()) {
        auto it = cameFrom.find(curId);
        if (it == cameFrom.end()) return res;
        chain.push_back(it->second);
        curId = it->second.prevId;
    }
    std::reverse(chain.begin(), chain.end());

    res.proved     = true;
    res.strength   = 1.0;
    res.confidence = 1.0;
    for (size_t i = 0; i < chain.size(); ++i) {
        const auto& st = chain[i];
        res.strength   *= st.strength;
        res.confidence *= st.confidence * (i > 0 ? 0.9 : 1.0);
        std::ostringstream oss;
        oss << st.prevName << (st.isImplication ? " => " : " -> ") << st.currName
            << " (s=" << std::fixed << std::setprecision(2) << st.strength
            << ", c=" << st.confidence << ")";
        res.steps.push_back(oss.str());
    }
    return res;
}

bool ReasoningEngine::queryEval(const std::string& pred,
                                 const std::string& arg,
                                 double threshold) const {
    auto predAtom = _store->getNode(AtomType::PREDICATE, pred);
    auto argAtom  = _store->getNode(AtomType::CONCEPT, arg);
    if (!predAtom || !argAtom) return false;
    auto listLink = _store->getLink(AtomType::LIST, {argAtom});
    if (!listLink) return false;
    auto evalLink = _store->getLink(AtomType::EVALUATION, {predAtom, listLink});
    if (!evalLink) return false;
    return _store->getTV(evalLink).strength >= threshold;
}

std::string ReasoningEngine::statusReport() const {
    std::ostringstream oss;
    oss << "=== ReasoningEngine Status ===\n";
    oss << "Rules (" << _rules.size() << "):\n";
    for (const auto& r : _rules) {
        oss << "  [" << r->name << "] prio=" << r->priority
            << " fired=" << r->fireCount << "\n";
    }
    oss << "Total firings: " << _totalFirings << "\n";
    oss << "AtomStore size: " << _store->size() << "\n";
    return oss.str();
}

} // namespace cog0
