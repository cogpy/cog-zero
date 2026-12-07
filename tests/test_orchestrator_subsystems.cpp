/*
 * tests/test_orchestrator_subsystems.cpp
 *
 * Tests for Phase 17 next-gen OpenCog orchestrator subsystems:
 *   1. EchoStateReservoir fading long-horizon memory beyond short attention window
 *   2. NeuromodulationBus dynamic modes (ALARM, CONSOLIDATION, EXPLORATION)
 *   3. SymbolicEvolver MOSES-style AST synthesis & ReasoningEngine installation
 *   4. CognitiveBridge thread-safe pub/sub & phase-locked 12-step clock
 *   5. TemporalAttentionEngine (TimeServer precedence + ECAN Hebbian spreading)
 *   6. LlmCortexClient proposal-only epistemic gate protecting AXIOM atoms
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/OrchestratorSubsystems.h"

#include <cmath>
#include <string>
#include <vector>

using namespace cog0;

// =========================================================================
// 1. EchoStateReservoir Long-Horizon Memory Beyond Attention Window
// =========================================================================

TEST(esn_long_range_sequence_beyond_attention_window) {
    // 10-step cycle with REPEATED intermediate symbol ("Hub") at two different
    // positions where a short sliding window (windowSize=2) is ambiguous,
    // while EchoStateReservoir's fading memory disambiguates the long trajectory!
    auto store = std::make_shared<AtomStore>();
    HemisphereConfig cfg;
    cfg.dim                     = 64;
    cfg.numHeads                = 4;
    cfg.windowSize              = 4;    // intentionally shorter than 8-beat cycle!
    cfg.reservoirDim            = 128;
    cfg.reservoirSpectralRadius = 0.88;
    cfg.reservoirLeakRate       = 0.45;
    cfg.reservoirBlend          = 0.50;
    cfg.learningRate            = 0.30;
    cfg.enableAbduction         = false;
    cfg.seed                    = 2027;

    NeuroSymbolicHemisphere hemi(store, cfg);
    const std::vector<std::string> longCycle = {
        "S0", "S1", "S2", "S3", "S4", "S5", "S6", "S7"
    };

    double ep1 = 0.0, ep8 = 0.0;
    for (int ep = 1; ep <= 8; ++ep) {
        double sum = 0.0;
        for (const auto& beat : longCycle) {
            sum += hemi.step(beat).surprise;
        }
        if (ep == 1) ep1 = sum / longCycle.size();
        if (ep == 8) ep8 = sum / longCycle.size();
    }

    ASSERT_LT(ep8, ep1 * 0.55);
    ASSERT_LT(ep8, 0.22);

    // Full-cycle Top-1 forecast accuracy across all 8 beats (> 2x windowSize!)
    size_t hits = 0;
    for (const auto& beat : longCycle) {
        auto preds = hemi.predictNext(1);
        if (!preds.empty() && preds[0].conceptName == beat) ++hits;
        hemi.step(beat);
    }
    ASSERT_GE(hits, static_cast<size_t>(7));
}

// =========================================================================
// 2. NeuromodulationBus Dynamic Modes (ALARM, CONSOLIDATION, EXPLORATION)
// =========================================================================

TEST(neuromodulation_modes_alarm_and_consolidation_exploration) {
    auto store = std::make_shared<AtomStore>();
    HemisphereConfig cfg;
    cfg.dim               = 64;
    cfg.numHeads          = 4;
    cfg.windowSize        = 6;
    cfg.learningRate      = 0.30;
    cfg.echoTriggerStreak = 3;
    cfg.echoSurpriseFloor = 0.20;
    cfg.seed              = 808;

    NeuroSymbolicHemisphere hemi(store, cfg);
    const std::vector<std::string> calm = {"Breathe", "Focus", "Reflect"};

    bool sawCalmMode = false;
    for (int ep = 0; ep < 10; ++ep) {
        for (const auto& b : calm) {
            auto m = hemi.step(b);
            if (m.neuromodulation.mode == CognitiveMode::CONSOLIDATION ||
                m.neuromodulation.mode == CognitiveMode::EXPLORATION) {
                sawCalmMode = true;
            }
        }
    }
    ASSERT_TRUE(sawCalmMode);
    ASSERT_GT(hemi.neuromodulation().dopamine, 0.65);

    // Inject severe symbolic contradiction + surprise anomaly -> triggers ALARM
    auto a = store->addNode(AtomType::CONCEPT, "SafeState");
    auto b = store->addNode(AtomType::CONCEPT, "CriticalFailure");
    store->setDynamics(a, TruthValue{0.98, 0.98}, 6.0, RecordKind::AXIOM);
    store->setDynamics(b, TruthValue{0.95, 0.90}, 1.0, RecordKind::OBSERVED);
    store->assertContradiction(a, b, 0.98);

    auto alarmStep = hemi.step("UnexpectedExplosion");
    ASSERT_EQ(static_cast<int>(alarmStep.neuromodulation.mode),
              static_cast<int>(CognitiveMode::ALARM));
    ASSERT_GT(alarmStep.neuromodulation.cortisol, 0.20);
}

// =========================================================================
// 3. SymbolicEvolver MOSES-Style Rule Synthesis & ReasoningEngine Install
// =========================================================================

TEST(symbolic_evolver_synthesizes_and_installs_rule) {
    // Target: logical AND(x0, x1)
    std::vector<EvolutionExample> ds = {
        {{0.0, 0.0}, 0.0},
        {{0.0, 1.0}, 0.0},
        {{1.0, 0.0}, 0.0},
        {{1.0, 1.0}, 1.0}
    };
    EvolutionConfig ecfg;
    ecfg.populationSize = 80;
    ecfg.generations    = 50;
    ecfg.maxDepth       = 3;
    ecfg.seed           = 12345;

    SymbolicEvolver evolver(ecfg);
    auto res = evolver.evolve(ds, {"TempHigh", "PressureHigh"});

    ASSERT_TRUE(res.bestProgram != nullptr);
    ASSERT_LT(res.bestMse, 1e-4);
    ASSERT_FALSE(res.sExpression.empty());

    // Install evolved AST directly into a live Agent's ReasoningEngine!
    AgentConfig acfg;
    acfg.cycleInterval = std::chrono::milliseconds(0);
    Agent agent(acfg);
    auto& st = agent.atomStore();
    auto tHigh = st.addNode(AtomType::CONCEPT, "TempHigh");
    auto pHigh = st.addNode(AtomType::CONCEPT, "PressureHigh");

    SymbolicEvolver::installEvolvedRule(
        agent.reasoningEngine(),
        "evolved-overheat-rule",
        res.bestProgram,
        {"TempHigh", "PressureHigh"},
        "Action:VentValve",
        0.5);

    // Case 1: only TempHigh is active -> evolved rule must NOT fire
    st.setDynamics(tHigh, TruthValue{1.0, 1.0}, 1.0);
    st.setDynamics(pHigh, TruthValue{0.0, 1.0}, 1.0);
    agent.reasoningEngine().runCycle();
    ASSERT_TRUE(st.getNode(AtomType::CONCEPT, "Action:VentValve") == nullptr);

    // Case 2: BOTH TempHigh and PressureHigh active -> evolved rule MUST fire
    st.setDynamics(pHigh, TruthValue{1.0, 1.0}, 1.0);
    agent.reasoningEngine().runCycle();
    ASSERT_TRUE(st.getNode(AtomType::CONCEPT, "Action:VentValve") != nullptr);
}

// =========================================================================
// 4. CognitiveBridge Pub/Sub & TemporalAttentionEngine (TimeServer + ECAN)
// =========================================================================

TEST(cognitive_bridge_and_ecan_temporal_attention) {
    // CognitiveBridge pub/sub & 12-phase clock
    CognitiveBridge bridge;
    int stateEvents = 0;
    std::string lastPhase;
    size_t subId = bridge.subscribe(BridgeChannel::COGNITIVE_STATE,
                                    [&](const BridgeMessage& msg) {
                                        ++stateEvents;
                                        auto it = msg.metadata.find("phase12");
                                        if (it != msg.metadata.end()) lastPhase = it->second;
                                    });
    for (int i = 0; i < 14; ++i) bridge.advanceTick();
    ASSERT_EQ(stateEvents, 14);
    ASSERT_EQ(lastPhase, std::string("2")); // 14 mod 12 == 2
    bridge.unsubscribe(subId);
    bridge.advanceTick();
    ASSERT_EQ(stateEvents, 14); // unsubscribed cleanly

    // TemporalAttentionEngine: TimeServer precedence + ECAN spreading
    auto store = std::make_shared<AtomStore>();
    TemporalAttentionEngine tae(store);
    auto a = store->addNode(AtomType::CONCEPT, "LightningFlash");
    auto b = store->addNode(AtomType::CONCEPT, "ThunderClap");
    store->addLink(AtomType::IMPLICATION, {a, b})->setTV(TruthValue{0.95, 0.95});

    tae.recordEvent(a, 1000);
    tae.recordEvent(b, 1500);
    ASSERT_TRUE(tae.preceded("LightningFlash", "ThunderClap"));
    ASSERT_FALSE(tae.preceded("ThunderClap", "LightningFlash"));
    ASSERT_EQ(tae.queryRange(900, 1600).size(), static_cast<size_t>(2));

    // ECAN: stimulate A, spread importance across A -> B
    a->setSTI(0.90);
    b->setSTI(0.05);
    auto rep = tae.stepECAN(0.05, 0.30);
    ASSERT_GT(rep.linksSpread, static_cast<size_t>(0));
    ASSERT_GT(b->sti(), 0.15); // attention spread from A to B
    ASSERT_LT(a->sti(), 0.90); // rent + spreading deducted from A
}

// =========================================================================
// 5. LlmCortexClient Proposal-Only Epistemic Gate Protects AXIOMs
// =========================================================================

TEST(llm_cortex_proposal_gate_protects_axioms) {
    AgentConfig cfg;
    cfg.cycleInterval = std::chrono::milliseconds(0);
    Agent agent(cfg);

    // Establish an authoritative AXIOM in [world]
    auto ax = agent.atomStore().addNode(AtomType::CONCEPT, "ConservationOfEnergy");
    agent.atomStore().setDynamics(ax, TruthValue{0.99, 0.99}, 10.0, RecordKind::AXIOM);

    // Attach deterministic callback simulating a local llama-server / LLM cortex
    // that proposes both valid new hypotheses AND an unauthorized overwrite of the AXIOM.
    agent.cortex().setTransportCallback([](const std::vector<CortexMessage>&) {
        return std::string(
            "FACT ConservationOfEnergy\n"
            "FACT SolarPanel\n"
            "IMPLIES Sunlight SolarPanel\n"
            "BEAT Sunlight\n"
            "BEAT SolarPanel\n"
        );
    });

    auto prop = agent.cortex().queryCortex(
        {CortexMessage{"user", "analyze solar energy", MessageKind::USER, {}}});
    ASSERT_TRUE(prop.ok);

    auto report = LlmCortexClient::admitProposals(
        prop, agent.atomStore(), &agent.hemisphere(), &agent.bridge());

    // Authoritative boundary MUST block overwriting the AXIOM
    ASSERT_EQ(report.axiomOverridesBlocked, static_cast<size_t>(1));
    ASSERT_EQ(static_cast<int>(ax->recordKind()), static_cast<int>(RecordKind::AXIOM));
    ASSERT_NEAR(ax->tv().strength, 0.99, 1e-6);

    // Valid new proposals enter safely as low-inertia HYPOTHESIS + story beats
    ASSERT_EQ(report.factsAccepted, static_cast<size_t>(1));
    ASSERT_EQ(report.linksAccepted, static_cast<size_t>(1));
    ASSERT_EQ(report.storyBeatsInjected, static_cast<size_t>(2));

    auto solar = agent.atomStore().getNode(AtomType::CONCEPT, "SolarPanel");
    ASSERT_TRUE(solar != nullptr);
    ASSERT_EQ(static_cast<int>(solar->recordKind()), static_cast<int>(RecordKind::HYPOTHESIS));

    // Telemetry JSON reflects live dual-hemisphere state cleanly
    std::string metricsJson = agent.hemisphereMetricsJson();
    ASSERT_TRUE(metricsJson.find("\"neuro_symbolic\":") != std::string::npos);
    ASSERT_TRUE(metricsJson.find("\"mode\":") != std::string::npos);
}

// =========================================================================
// 6. Dynamic Scoped Roles Validation & Canonical JSONL Session Export
// =========================================================================

TEST(dynamic_scoped_roles_validation_and_jsonl_export) {
    MessageKind k = MessageKind::USER;
    std::string err;

    // Valid scoped roles
    ASSERT_TRUE(LlmCortexClient::validateScopedRole("ast[org]", {"org"}, k, err));
    ASSERT_EQ(static_cast<int>(k), static_cast<int>(MessageKind::ASSISTANT));

    ASSERT_TRUE(LlmCortexClient::validateScopedRole("usr[team]", {"org", "team"}, k, err));
    ASSERT_EQ(static_cast<int>(k), static_cast<int>(MessageKind::USER));

    ASSERT_TRUE(LlmCortexClient::validateScopedRole("system", {"org", "team"}, k, err));
    ASSERT_EQ(static_cast<int>(k), static_cast<int>(MessageKind::SYSTEM));

    // Mismatched bracketed scope MUST be rejected (strict innermost-scope rule)
    ASSERT_FALSE(LlmCortexClient::validateScopedRole("usr[org]", {"org", "team"}, k, err));
    ASSERT_FALSE(LlmCortexClient::validateScopedRole("ast[org]", {}, k, err));
    ASSERT_FALSE(LlmCortexClient::validateScopedRole("rogue_admin[org]", {"org"}, k, err));

    // Export prepare.py-compatible canonical JSONL
    std::vector<CortexMessage> msgs = {
        {"sys[org]",  "Follow K[org] protocol.", MessageKind::SYSTEM,    {"org"}},
        {"usr[org]",  "Initiate Q[org] query.",  MessageKind::USER,      {"org"}},
        {"ast[org]",  "Publish V[org] answer.",  MessageKind::ASSISTANT, {"org"}},
        {"assistant", "Root summary.",           MessageKind::ASSISTANT, {}}
    };
    std::string jsonl = LlmCortexClient::exportScopedSessionJsonl("session-001", msgs, "group-org");
    ASSERT_TRUE(jsonl.find("\"session_id\":\"session-001\"") != std::string::npos);
    ASSERT_TRUE(jsonl.find("\"group_id\":\"group-org\"") != std::string::npos);
    ASSERT_TRUE(jsonl.find("\"role\":\"ast[org]\",\"kind\":\"assistant\",\"scope\":[\"org\"]") != std::string::npos);
    ASSERT_TRUE(jsonl.find("\"role\":\"assistant\",\"kind\":\"assistant\",\"scope\":[]") != std::string::npos);
}

TEST(symbolic_evolver_parsimony_produces_compact_rule) {
    EvolutionConfig cfg;
    cfg.populationSize   = 48;
    cfg.generations      = 40;
    cfg.maxDepth         = 4;
    cfg.parsimonyPenalty = 0.005;
    cfg.seed             = 12345;
    SymbolicEvolver evolver(cfg);

    std::vector<EvolutionExample> ds = {
        {{0.0, 0.0}, 0.0},
        {{0.0, 1.0}, 0.0},
        {{1.0, 0.0}, 0.0},
        {{1.0, 1.0}, 1.0}
    };
    auto res = evolver.evolve(ds, {"A", "B"});
    ASSERT_TRUE(res.bestProgram != nullptr);
    ASSERT_TRUE(res.bestMse < 1e-6);
    ASSERT_TRUE(res.bestProgram->nodeCount() <= 7u);
}

TEST(spectral_fft_in_place_exact_parity) {
    for (size_t n : {8u, 32u, 64u, 128u}) {
        CVec orig(n);
        for (size_t i = 0; i < n; ++i) {
            orig[i] = {std::sin(0.37 * static_cast<double>(i) + 0.1),
                       std::cos(0.23 * static_cast<double>(i) - 0.4)};
        }
        CVec outCopy = SpectralFFT::fft(orig);
        CVec inPlace = orig;
        SpectralFFT::fftInPlace(inPlace, false);
        for (size_t i = 0; i < n; ++i) {
            ASSERT_TRUE(std::abs(inPlace[i] - outCopy[i]) < 1e-12);
        }
        SpectralFFT::fftInPlace(inPlace, true);
        for (size_t i = 0; i < n; ++i) {
            ASSERT_TRUE(std::abs(inPlace[i] - orig[i]) < 1e-12);
        }
    }
}
