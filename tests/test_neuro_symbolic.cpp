/*
 * tests/test_neuro_symbolic.cpp
 *
 * Tests for the dynamical dual-hemisphere neuro-symbolic architecture:
 *   - [world] Differential Truth Field ("consistent physis"):
 *       1. Forward belief propagation over Inheritance / Implication chains
 *       2. Symmetric belief diffusion over Similarity links
 *       3. Contradiction repulsion weighted by evidence authority & inertia
 *       4. Inertia protection of high-mass axioms vs low-mass hypotheses
 *   - (story) Subsymbolic Narrative Logos <-> [world] Complementarity:
 *       5. Free-energy surprise reduction on repeating narrative cycles & spike on anomaly
 *       6. Generative logos next-concept prediction accuracy
 *       7. Abductive ImplicationLink hypothesis generation & top-down resonance coupling
 *       8. Full Agent integration (enableNeuroSymbolic=true automatic cycle coupling)
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/NeuroSymbolicHemisphere.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <map>
#include <string>
#include <thread>
#include <vector>

using namespace cog0;

// =========================================================================
// 1. [world] Differential Truth Field — Forward Support Propagation
// =========================================================================

TEST(truth_dynamics_forward_propagation) {
    AtomStore store;
    auto a = store.addNode(AtomType::CONCEPT, "Rain");
    auto b = store.addNode(AtomType::CONCEPT, "WetGround");
    auto c = store.addNode(AtomType::CONCEPT, "Slippery");

    a->setTV(TruthValue{0.95, 0.95});
    a->setInertia(4.0);
    b->setTV(TruthValue{0.10, 0.20});
    c->setTV(TruthValue{0.10, 0.20});

    auto ab = store.addLink(AtomType::IMPLICATION, {a, b});
    ab->setTV(TruthValue{0.95, 0.95});
    auto bc = store.addLink(AtomType::IMPLICATION, {b, c});
    bc->setTV(TruthValue{0.90, 0.90});

    PhysisMetrics first = store.stepPhysics(0.2);
    ASSERT_GT(first.atomsUpdated, static_cast<size_t>(0));

    PhysisMetrics last = first;
    for (int i = 0; i < 60; ++i) {
        last = store.stepPhysics(0.2);
    }

    // Belief potential propagates cleanly along Rain -> WetGround -> Slippery
    ASSERT_GT(b->tv().strength, 0.70);
    ASSERT_GT(c->tv().strength, 0.50);
    ASSERT_GT(last.coherence, 0.85);
    // Confidence also rises as supporting evidence flows downstream
    ASSERT_GT(b->tv().confidence, 0.25);
}

// =========================================================================
// 2. [world] Differential Truth Field — Similarity Diffusion
// =========================================================================

TEST(truth_dynamics_similarity_diffusion) {
    AtomStore store;
    auto x = store.addNode(AtomType::CONCEPT, "Wolf");
    auto y = store.addNode(AtomType::CONCEPT, "Dog");
    x->setTV(TruthValue{0.90, 0.90});
    y->setTV(TruthValue{0.20, 0.90});

    auto sim = store.addLink(AtomType::SIMILARITY, {x, y});
    sim->setTV(TruthValue{0.90, 0.90});

    for (int i = 0; i < 60; ++i) {
        store.stepPhysics(0.2);
    }

    // Symmetric diffusion equalizes belief potentials toward their midpoint
    ASSERT_LT(std::fabs(x->tv().strength - y->tv().strength), 0.08);
    ASSERT_GT(y->tv().strength, 0.45);
    ASSERT_LT(x->tv().strength, 0.65);
}

// =========================================================================
// 3. [world] Differential Truth Field — Contradiction Repulsion
// =========================================================================

TEST(truth_dynamics_contradiction_repulsion) {
    AtomStore store;
    auto mortal   = store.addNode(AtomType::CONCEPT, "SocratesIsMortal");
    auto immortal = store.addNode(AtomType::CONCEPT, "SocratesIsImmortal");

    // Strong high-inertia axiom vs weaker low-inertia claim
    mortal->setTV(TruthValue{0.95, 0.95});
    mortal->setInertia(3.5);
    immortal->setTV(TruthValue{0.85, 0.50});
    immortal->setInertia(0.5);

    store.assertContradiction(mortal, immortal, 0.95);

    PhysisMetrics initial = store.stepPhysics(0.15);
    ASSERT_GT(initial.contradictionTension, 0.5);

    PhysisMetrics finalM = initial;
    for (int i = 0; i < 60; ++i) {
        finalM = store.stepPhysics(0.15);
    }

    // Consistent physis resolves the contradiction in favor of higher evidence authority
    ASSERT_GT(mortal->tv().strength, 0.85);
    ASSERT_LT(immortal->tv().strength, 0.20);
    ASSERT_LT(finalM.contradictionTension, 0.15);
}

// =========================================================================
// 4. [world] Differential Truth Field — Inertia Protection
// =========================================================================

TEST(truth_dynamics_inertia_protection) {
    AtomStore store;
    auto axiom = store.addNode(AtomType::CONCEPT, "Axiom");
    auto hyp   = store.addNode(AtomType::CONCEPT, "Hypothesis");

    axiom->setTV(TruthValue{0.80, 0.90});
    axiom->setInertia(10.0);
    hyp->setTV(TruthValue{0.80, 0.90});
    hyp->setInertia(0.5);

    // Apply the exact same downward transient perturbation to both
    axiom->applyTruthForce(-2.0, 0.0);
    hyp->applyTruthForce(-2.0, 0.0);
    store.stepPhysics(0.2);

    double dropAxiom = 0.80 - axiom->tv().strength;
    double dropHyp   = 0.80 - hyp->tv().strength;

    ASSERT_GT(dropHyp, dropAxiom * 5.0);
    ASSERT_GT(axiom->tv().strength, 0.75);
}

// =========================================================================
// 5. (story) <-> [world] Narrative Learning, Prediction & Anomaly Detection
// =========================================================================

TEST(hemisphere_narrative_surprise_and_anomaly_detection) {
    auto store = std::make_shared<AtomStore>();
    HemisphereConfig cfg;
    cfg.dim          = 64;
    cfg.numHeads     = 4;
    cfg.windowSize   = 6;
    cfg.learningRate = 0.30;
    cfg.seed         = 1337;

    NeuroSymbolicHemisphere hemi(store, cfg);
    const std::vector<std::string> storyCycle = {"Dawn", "Hunt", "Feast", "Rest"};

    // Train over several narrative epochs
    double epoch1Surprise = 0.0;
    double epoch6Surprise = 0.0;

    for (int epoch = 1; epoch <= 6; ++epoch) {
        double sumSurp = 0.0;
        for (const auto& beat : storyCycle) {
            auto m = hemi.step(beat);
            sumSurp += m.surprise;
        }
        double avg = sumSurp / static_cast<double>(storyCycle.size());
        if (epoch == 1) epoch1Surprise = avg;
        if (epoch == 6) epoch6Surprise = avg;
    }

    // Online generative logos learns the narrative rhythm: surprise drops sharply
    ASSERT_LT(epoch6Surprise, epoch1Surprise * 0.65);
    ASSERT_LT(epoch6Surprise, 0.25);

    // After "Rest", the next expected beat in the story cycle is "Dawn"
    auto preds = hemi.predictNext(3);
    ASSERT_FALSE(preds.empty());
    ASSERT_EQ(preds[0].conceptName, std::string("Dawn"));
    ASSERT_GT(preds[0].similarity, 0.35);

    // Inject an unexpected narrative anomaly ("Meteor") instead of "Dawn"
    auto anomaly = hemi.step("Meteor");
    ASSERT_GT(anomaly.surprise, epoch6Surprise + 0.15);
    ASSERT_GT(anomaly.surprise, 0.35);
}

// =========================================================================
// 6. (story) -> [world] Abductive Logos & Top-Down Resonance Coupling
// =========================================================================

TEST(hemisphere_abductive_logos_and_top_down_resonance) {
    auto store = std::make_shared<AtomStore>();
    HemisphereConfig cfg;
    cfg.dim                = 64;
    cfg.numHeads           = 4;
    cfg.windowSize         = 6;
    cfg.learningRate       = 0.35;
    cfg.resonanceThreshold = 0.15;
    cfg.abductionThreshold = 0.35;
    cfg.enableAbduction    = true;
    cfg.seed               = 777;

    NeuroSymbolicHemisphere hemi(store, cfg);
    const std::vector<std::string> cycle = {"Cloud", "Lightning", "Thunder"};

    for (int epoch = 0; epoch < 6; ++epoch) {
        for (const auto& beat : cycle) {
            hemi.step(beat);
        }
    }

    // (story) should have abduced symbolic ImplicationLinks in [world]
    ASSERT_GT(hemi.totalHypotheses(), static_cast<size_t>(0));
    auto imps = store->getByType(AtomType::IMPLICATION);
    ASSERT_FALSE(imps.empty());

    // After 6 corroborated epochs, abduced links either remain low-inertia HYPOTHESIS
    // or have already graduated via sliding-window promotion to OBSERVED (inertia >= 2.0).
    bool hasValidAbducedState = false;
    for (const auto& l : imps) {
        if ((l->recordKind() == RecordKind::HYPOTHESIS && l->inertia() <= 0.6) ||
            (l->recordKind() == RecordKind::OBSERVED   && l->inertia() >= 2.0)) {
            hasValidAbducedState = true;
        }
    }
    ASSERT_TRUE(hasValidAbducedState);

    // After stepping "Thunder", top-down resonance should illuminate the predicted "Cloud"
    auto cloud = store->getNode(AtomType::CONCEPT, "Cloud");
    ASSERT_TRUE(cloud != nullptr);
    ASSERT_GT(cloud->resonance(), 0.10);
}

// =========================================================================
// 7. Full Agent Dual-Hemisphere Integration
// =========================================================================

TEST(agent_enable_neuro_symbolic_cycle_integration) {
    AgentConfig cfg;
    cfg.name                = "neuro-symbo-agent";
    cfg.cycleInterval       = std::chrono::milliseconds(0);
    cfg.enableNeuroSymbolic = true;

    Agent agent(cfg);
    auto& store = agent.atomStore();
    auto a = store.addNode(AtomType::CONCEPT, "Observe");
    auto b = store.addNode(AtomType::CONCEPT, "Act");
    a->setTV(TruthValue{0.95, 0.95});
    b->setTV(TruthValue{0.20, 0.30});
    store.addLink(AtomType::IMPLICATION, {a, b})->setTV(TruthValue{0.90, 0.90});

    agent.runCycles(12);

    ASSERT_EQ(agent.hemisphere().totalSteps(), static_cast<size_t>(12));
    // Differential physis ran automatically via the reflection hook and propagated belief
    ASSERT_GT(b->tv().strength, 0.25);

    std::string report = agent.statusReport();
    ASSERT_TRUE(report.find("Dual-Hemisphere Neuro-Symbolic Status") != std::string::npos);
}

// =========================================================================
// 8. Concurrent Two-Thread Dual-Hemisphere Integration ([world] || (story))
// =========================================================================

TEST(hemisphere_concurrent_two_thread_coupling) {
    auto store = std::make_shared<AtomStore>();
    auto safe  = store->addNode(AtomType::CONCEPT, "Safe");
    auto crash = store->addNode(AtomType::CONCEPT, "Crash");
    store->setDynamics(safe, TruthValue{0.96, 0.96}, 6.0);
    store->setDynamics(crash, TruthValue{0.75, 0.45}, 0.5);
    store->assertContradiction(safe, crash, 0.95);

    HemisphereConfig cfg;
    cfg.dim          = 64;
    cfg.numHeads     = 4;
    cfg.windowSize   = 6;
    cfg.learningRate = 0.25;
    NeuroSymbolicHemisphere hemi(store, cfg);

    std::atomic<bool> stop{false};
    std::atomic<size_t> worldSteps{0};
    std::atomic<size_t> storySteps{0};

    // Thread 1: Continuous [world] differential physis loop
    std::thread worldThread([&]() {
        while (!stop.load(std::memory_order_relaxed)) {
            store->stepPhysics(0.15);
            worldSteps.fetch_add(1, std::memory_order_relaxed);
        }
    });

    // Thread 2: Continuous (story) narrative logos loop (runPhysis=false -> concurrent coupling)
    const std::vector<std::string> beats = {"Signal", "Check", "Verify", "Safe"};
    std::thread storyThread([&]() {
        for (size_t i = 0; i < 40; ++i) {
            hemi.step(beats[i % beats.size()], /*runPhysis=*/false);
            storySteps.fetch_add(1, std::memory_order_relaxed);
        }
        stop.store(true, std::memory_order_relaxed);
    });

    storyThread.join();
    worldThread.join();

    ASSERT_EQ(storySteps.load(), static_cast<size_t>(40));
    ASSERT_GT(worldSteps.load(), static_cast<size_t>(0));
    // Verify consistent physis still resolved contradiction concurrently
    ASSERT_GT(safe->tv().strength, 0.85);
    ASSERT_LT(crash->tv().strength, 0.25);
}

// =========================================================================
// 9. Guarded Physis Transport & Epistemic RecordKind Boundary
// =========================================================================

TEST(guarded_physis_transport_and_epistemic_axiom_boundary) {
    AtomStore store;
    auto src = store.addNode(AtomType::CONCEPT, "Source");
    auto dst = store.addNode(AtomType::CONCEPT, "Target");
    auto ax  = store.addNode(AtomType::CONCEPT, "HardAxiom");

    store.setDynamics(src, TruthValue{0.95, 0.95}, 4.0, RecordKind::OBSERVED);
    store.setDynamics(dst, TruthValue{0.10, 0.20}, 1.0, RecordKind::OBSERVED);
    store.setDynamics(ax,  TruthValue{0.99, 0.99}, 10.0, RecordKind::AXIOM);

    auto link = store.addLink(AtomType::IMPLICATION, {src, dst});
    store.setDynamics(link, TruthValue{0.95, 0.95}, 1.0, RecordKind::OBSERVED);

    // Disable active transport guard: link remains in passive skeleton, conducts NO flow
    store.setTransportEnabled(link, false);
    ASSERT_TRUE(store.getLink(AtomType::IMPLICATION, {src, dst}) != nullptr);
    for (int i = 0; i < 30; ++i) store.stepPhysics(0.2);
    ASSERT_NEAR(dst->tv().strength, 0.10, 1e-6);

    // Enable transport guard: belief now flows immediately
    store.setTransportEnabled(link, true);
    for (int i = 0; i < 40; ++i) store.stepPhysics(0.2);
    ASSERT_GT(dst->tv().strength, 0.65);

    // Epistemic boundary: batched subsymbolic resonance must NOT overwrite AXIOM resonance
    store.applyResonanceBatch({
        AtomStore::ResonanceUpdate{ax,  0.90, 0.10},
        AtomStore::ResonanceUpdate{dst, 0.75, 0.10}
    });
    ASSERT_NEAR(ax->resonance(), 0.0, 1e-9);
    ASSERT_NEAR(dst->resonance(), 0.75, 1e-9);
}

// =========================================================================
// 10. Sliding-Window Hypothesis Promotion & Echo Complement Probing
// =========================================================================

TEST(sliding_window_hypothesis_promotion_and_echo_probe) {
    auto store = std::make_shared<AtomStore>();
    HemisphereConfig cfg;
    cfg.dim                      = 64;
    cfg.numHeads                 = 4;
    cfg.windowSize               = 6;
    cfg.learningRate             = 0.35;
    cfg.abductionThreshold       = 0.35;
    cfg.promotionWindow          = 3;
    cfg.promotionSurpriseCeiling = 0.25;
    cfg.echoTriggerStreak        = 3;
    cfg.echoSurpriseFloor        = 0.20;
    cfg.seed                     = 909;

    NeuroSymbolicHemisphere hemi(store, cfg);
    const std::vector<std::string> cycle = {"Alpha", "Beta", "Gamma", "Delta"};

    bool sawEcho = false;
    std::string echoConcept;
    for (int ep = 0; ep < 10; ++ep) {
        for (const auto& beat : cycle) {
            auto m = hemi.step(beat);
            if (m.echoActivated && !m.echoCounterpoint.empty()) {
                sawEcho = true;
                echoConcept = m.echoCounterpoint;
            }
        }
    }

    // Repeated stable corroboration must promote at least one HYPOTHESIS -> OBSERVED
    ASSERT_GT(hemi.totalHypotheses(), static_cast<size_t>(0));
    ASSERT_GT(hemi.totalPromotions(), static_cast<size_t>(0));

    bool foundPromoted = false;
    for (const auto& l : store->getByType(AtomType::IMPLICATION)) {
        if (l->recordKind() == RecordKind::OBSERVED && l->inertia() >= 2.0) {
            foundPromoted = true;
        }
    }
    ASSERT_TRUE(foundPromoted);

    // Sustained low-surprise regime must activate Echo opening-divergence probe
    ASSERT_TRUE(sawEcho);
    ASSERT_FALSE(echoConcept.empty());
}

// =========================================================================
// 11. Parallel Async Agent Hemisphere + Full-State Live Migration
// =========================================================================

TEST(agent_parallel_hemisphere_and_full_migration) {
    AgentConfig cfg;
    cfg.name                     = "parallel-migrator";
    cfg.cycleInterval            = std::chrono::milliseconds(0);
    cfg.enableParallelHemisphere = true;

    Agent agent(cfg);
    auto ax = agent.atomStore().addNode(AtomType::CONCEPT, "CoreInvariant");
    agent.atomStore().setDynamics(ax, TruthValue{0.98, 0.98}, 7.0, RecordKind::AXIOM);

    auto guardedLink = agent.atomStore().addLink(
        AtomType::IMPLICATION,
        {agent.atomStore().addNode(AtomType::CONCEPT, "Dawn"),
         agent.atomStore().addNode(AtomType::CONCEPT, "Hunt")});
    agent.atomStore().setTransportEnabled(guardedLink, false);

    // Push narrative beats asynchronously onto background (story) thread while
    // simultaneously running 200 fast symbolic cycles on the main thread!
    const std::vector<std::string> beats = {"Dawn", "Hunt", "Feast", "Rest"};
    for (int ep = 0; ep < 6; ++ep) {
        for (const auto& b : beats) agent.pushStoryBeat(b);
    }
    agent.runCycles(200);
    agent.hemisphere().flushAsync();
    agent.stopParallelHemisphere();

    ASSERT_EQ(agent.hemisphere().totalSteps(), static_cast<size_t>(24));
    auto origPreds = agent.hemisphere().predictNext(3);
    ASSERT_FALSE(origPreds.empty());
    ASSERT_EQ(origPreds[0].conceptName, std::string("Dawn"));

    // Serialize full dual-hemisphere state and migrate into a fresh Agent
    std::string blob = agent.serialize();
    auto migrated = Agent::deserialize(blob);
    ASSERT_TRUE(migrated != nullptr);

    // Verify symbolic epistemic metadata survived migration
    auto mAx = migrated->atomStore().getNode(AtomType::CONCEPT, "CoreInvariant");
    ASSERT_TRUE(mAx != nullptr);
    ASSERT_EQ(static_cast<int>(mAx->recordKind()), static_cast<int>(RecordKind::AXIOM));
    ASSERT_NEAR(mAx->inertia(), 7.0, 1e-6);

    auto mLink = migrated->atomStore().getLink(
        AtomType::IMPLICATION,
        {migrated->atomStore().getNode(AtomType::CONCEPT, "Dawn"),
         migrated->atomStore().getNode(AtomType::CONCEPT, "Hunt")});
    ASSERT_TRUE(mLink != nullptr);
    ASSERT_FALSE(mLink->transportEnabled());

    // Verify learned (story) weights & predictive continuity survived migration
    ASSERT_EQ(migrated->hemisphere().totalSteps(), static_cast<size_t>(24));
    auto migPreds = migrated->hemisphere().predictNext(3);
    ASSERT_FALSE(migPreds.empty());
    ASSERT_EQ(migPreds[0].conceptName, origPreds[0].conceptName);
    ASSERT_NEAR(migPreds[0].similarity, origPreds[0].similarity, 1e-6);
}

// =========================================================================
// 12. WL GraphTokenizer Exact Tree Automorphism Orbit Verification (F4 & F5)
// =========================================================================

TEST(graph_tokenizer_exact_f4_f5_tree_automorphism_orbits) {
    auto orbitMultiset = [](int numVertices, const std::vector<std::pair<int, int>>& edges) {
        AtomStore store;
        std::vector<Handle> verts;
        for (int i = 0; i < numVertices; ++i) {
            verts.push_back(store.addNode(AtomType::CONCEPT, "v" + std::to_string(i)));
        }
        // Represent undirected tree edges as symmetric SIMILARITY pairs
        for (const auto& e : edges) {
            store.addLink(AtomType::SIMILARITY, {verts[e.first], verts[e.second]});
            store.addLink(AtomType::SIMILARITY, {verts[e.second], verts[e.first]});
        }
        GraphTokenizer tok(4, 32);
        auto tg = tok.tokenize(store);
        std::map<uint64_t, int> counts;
        for (const auto& v : verts) {
            counts[tg.atomToToken.at(v->id())]++;
        }
        std::vector<int> multiset;
        for (const auto& kv : counts) multiset.push_back(kv.second);
        std::sort(multiset.begin(), multiset.end(), std::greater<int>());
        return multiset;
    };

    // Exact ground-truth orbit-size multisets from the F4 & F5 tree enumeration tables:
    // F4-001 (5-vertex T-tree: 0-1-2-3, 2-4): {2, 1, 1, 1}
    auto f4_001 = orbitMultiset(5, {{0,1},{1,2},{2,3},{2,4}});
    ASSERT_EQ(f4_001.size(), static_cast<size_t>(4));
    ASSERT_EQ(f4_001[0], 2); ASSERT_EQ(f4_001[1], 1); ASSERT_EQ(f4_001[2], 1); ASSERT_EQ(f4_001[3], 1);

    // F4-002 (5-vertex path P5): {2, 2, 1}
    auto f4_002 = orbitMultiset(5, {{0,1},{1,2},{2,3},{3,4}});
    ASSERT_EQ(f4_002.size(), static_cast<size_t>(3));
    ASSERT_EQ(f4_002[0], 2); ASSERT_EQ(f4_002[1], 2); ASSERT_EQ(f4_002[2], 1);

    // F4-003 (5-vertex star K_{1,4}): {4, 1}
    auto f4_003 = orbitMultiset(5, {{0,1},{0,2},{0,3},{0,4}});
    ASSERT_EQ(f4_003.size(), static_cast<size_t>(2));
    ASSERT_EQ(f4_003[0], 4); ASSERT_EQ(f4_003[1], 1);

    // F5-001 (6-vertex path P6): {2, 2, 2}
    auto f5_001 = orbitMultiset(6, {{0,1},{1,2},{2,3},{3,4},{4,5}});
    ASSERT_EQ(f5_001.size(), static_cast<size_t>(3));
    ASSERT_EQ(f5_001[0], 2); ASSERT_EQ(f5_001[1], 2); ASSERT_EQ(f5_001[2], 2);

    // F5-003 (6-vertex double-star: 0-1, 0-2, 0-3, 3-4, 3-5): {4, 2}
    auto f5_003 = orbitMultiset(6, {{0,1},{0,2},{0,3},{3,4},{3,5}});
    ASSERT_EQ(f5_003.size(), static_cast<size_t>(2));
    ASSERT_EQ(f5_003[0], 4); ASSERT_EQ(f5_003[1], 2);

    // F5-006 (6-vertex star K_{1,5}): {5, 1}
    auto f5_006 = orbitMultiset(6, {{0,1},{0,2},{0,3},{0,4},{0,5}});
    ASSERT_EQ(f5_006.size(), static_cast<size_t>(2));
    ASSERT_EQ(f5_006[0], 5); ASSERT_EQ(f5_006[1], 1);
}

// =========================================================================
// 13. Guarded Auto-Pruning of Refuted HYPOTHESIS Links
// =========================================================================

TEST(refuted_hypothesis_link_auto_prunes_transport) {
    AtomStore store;
    auto a = store.addNode(AtomType::CONCEPT, "Cloud");
    auto b = store.addNode(AtomType::CONCEPT, "GoldCoins");
    auto ax = store.addNode(AtomType::CONCEPT, "PhysicsRefutesGoldRain");
    store.setDynamics(ax, TruthValue{0.98, 0.98}, 8.0, RecordKind::AXIOM);

    auto hyp = store.addLink(AtomType::IMPLICATION, {a, b});
    store.setDynamics(hyp, TruthValue{0.60, 0.35}, 0.5, RecordKind::HYPOTHESIS);
    ASSERT_TRUE(hyp->transportEnabled());

    // Axiom directly contradicts the hypothesis link
    store.assertContradiction(ax, hyp, 0.98);
    for (int i = 0; i < 60; ++i) store.stepPhysics(0.15);

    // Refuted hypothesis drops below 0.15 and auto-disables active transport while
    // remaining in the passive hypergraph for full auditability.
    ASSERT_LT(hyp->tv().strength, 0.15);
    ASSERT_FALSE(hyp->transportEnabled());
    ASSERT_TRUE(store.getLink(AtomType::IMPLICATION, {a, b}) != nullptr);
}

TEST(hemisphere_migration_preserves_kv_cache_parity) {
    auto s1 = std::make_shared<AtomStore>();
    auto s2 = std::make_shared<AtomStore>();
    HemisphereConfig hc;
    hc.windowSize = 6;
    NeuroSymbolicHemisphere h1(s1, hc);
    NeuroSymbolicHemisphere h2(s2, hc);

    std::vector<std::string> beats = {"Dawn", "Hunt", "Feast", "Rest", "Dawn", "Hunt", "Feast", "Rest"};
    for (const auto& b : beats) {
        s2->addNode(AtomType::CONCEPT, b);
        (void)h1.step(b, /*runPhysis=*/false);
    }

    // Serialize h1 and restore into h2; sync concept states identically
    std::string blob = h1.serializeState();
    ASSERT_TRUE(h2.deserializeState(blob));

    // Stepping both with identical focus concepts must yield identical predictions & surprise
    auto m1 = h1.step("Dawn", /*runPhysis=*/false);
    auto m2 = h2.step("Dawn", /*runPhysis=*/false);
    ASSERT_NEAR(m1.surprise, m2.surprise, 1e-5);
    ASSERT_NEAR(m1.narrativeCoherence, m2.narrativeCoherence, 1e-5);
    ASSERT_EQ(m1.topPrediction, m2.topPrediction);
}
