/*
 * tests/test_action_logic_specializations.cpp
 *
 * Comprehensive tests for Phase 20:
 *   - Stage 1: Action-Logic ISA codec, grammar masking, n-m-...-n BottleneckNet
 *              exact gradient check, binary cartridge persistence, and
 *              AtomSpace trace harvesting & pretraining across all 8 subsystems
 *   - Stage 2: OpenPsi urges/modulators, GHOST wildcards/rejoinders/KB grounding,
 *              and Eva embodied affective behavior synthesis
 *   - Stage 3: Integrated vertical loop (OpenPsi -> GHOST -> Eva -> AtomStore)
 *              with cross-subsystem latent routing & TinyCortexNN fallback
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/ActionLogicCortex.h"
#include "cog0/CognitiveSpecializations.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace cog0;

TEST(action_logic_isa_and_grammar_mask) {
    // 1. Lossless token encode/decode + S-expression round-trip (with spaces)
    ActionInstruction orig;
    orig.op   = ActionOpcode::PLN_PROVE;
    orig.args = {"Socrates", "Mortal Being"};

    auto toks = ActionLogicISA::encodeInstruction(orig);
    ActionInstruction decoded;
    ASSERT_TRUE(ActionLogicISA::decodeInstruction(toks, decoded));
    ASSERT_EQ(static_cast<int>(decoded.op), static_cast<int>(orig.op));
    ASSERT_EQ(decoded.args.size(), 2u);
    ASSERT_EQ(decoded.args[0], "Socrates");
    ASSERT_EQ(decoded.args[1], "Mortal Being");

    std::string sexpr = ActionLogicISA::formatSExpr(orig);
    ASSERT_EQ(sexpr, "(PLN_PROVE Socrates \"Mortal Being\")");
    ActionInstruction parsed;
    ASSERT_TRUE(ActionLogicISA::parseSExpr(sexpr, parsed));
    ASSERT_EQ(static_cast<int>(parsed.op), static_cast<int>(orig.op));
    ASSERT_EQ(parsed.args.size(), 2u);
    ASSERT_EQ(parsed.args[0], "Socrates");
    ASSERT_EQ(parsed.args[1], "Mortal Being");

    // 2. Grammar-mask enforcement: every subsystem strictly emits legal opcodes
    SubsystemCortexBank bank(32);
    std::vector<float> probe(32, 0.25f);
    for (size_t i = 0; i < static_cast<size_t>(SubsystemId::COUNT); ++i) {
        auto sub = static_cast<SubsystemId>(i);
        auto dec = bank.decide(sub, probe);
        ASSERT_TRUE(ActionLogicISA::isLegal(sub, dec.op));
        ASSERT_TRUE(dec.confidence > 0.0f && dec.confidence <= 1.0001f);
        for (size_t k = 0; k < dec.probs.size(); ++k) {
            if (!ActionLogicISA::isLegal(sub, static_cast<ActionOpcode>(k))) {
                ASSERT_NEAR(dec.probs[k], 0.0f, 1e-9f);
            }
        }
    }
}

TEST(bottleneck_net_exact_gradients_and_cartridge) {
    BottleneckConfig cfg;
    cfg.subsystem   = SubsystemId::PLN;
    cfg.layerDims   = {12, 8, 4, 8, 12}; // n-m1-m2-m1-n hourglass
    cfg.reconWeight = 0.5f;
    cfg.seed        = 77u;

    BottleneckNet net(cfg);
    ASSERT_EQ(net.architectureString(), "12-8-4-8-12");
    ASSERT_EQ(net.inputDim(), 12u);
    ASSERT_EQ(net.bottleneckDim(), 4u);

    std::vector<float> xIn(12), xNext(12);
    for (size_t i = 0; i < 12; ++i) {
        xIn[i]   = 0.15f * static_cast<float>(i) - 0.8f;
        xNext[i] = xIn[i] + 0.05f * ((i % 2 == 0) ? 1.0f : -1.0f);
    }

    std::vector<std::vector<float>> dW, db;
    std::vector<float> dWpol, dbpol;
    net.computeGradients(xIn, ActionOpcode::PLN_PROVE, xNext, dW, db, dWpol, dbpol);

    // Central finite-difference check across encoder, bottleneck, decoder, and policy head
    const float eps = 1e-3f;
    auto checkParam = [&](float& wRef, float analytic) {
        float orig = wRef;
        wRef = orig + eps;
        float lp = net.evaluate(xIn, ActionOpcode::PLN_PROVE, xNext).totalLoss;
        wRef = orig - eps;
        float lm = net.evaluate(xIn, ActionOpcode::PLN_PROVE, xNext).totalLoss;
        wRef = orig;
        float numeric = (lp - lm) / (2.0f * eps);
        ASSERT_NEAR(analytic, numeric, 2e-3f);
    };

    checkParam(net.layerWeights(0)[3], dW[0][3]);
    checkParam(net.layerBias(0)[2], db[0][2]);
    checkParam(net.layerWeights(1)[5], dW[1][5]); // into bottleneck
    checkParam(net.layerWeights(2)[4], dW[2][4]); // out of bottleneck
    checkParam(net.layerWeights(3)[7], dW[3][7]); // reconstruction head
    const size_t opRow = static_cast<size_t>(ActionOpcode::PLN_PROVE) * 8u;
    checkParam(net.policyWeights()[opRow + 2], dWpol[opRow + 2]);
    checkParam(net.policyBias()[static_cast<size_t>(ActionOpcode::PLN_PROVE)],
               dbpol[static_cast<size_t>(ActionOpcode::PLN_PROVE)]);

    // Take a few training steps and verify binary cartridge save/load bit-exactness
    for (int s = 0; s < 10; ++s) {
        net.trainStep(xIn, ActionOpcode::PLN_PROVE, xNext, 8e-3f);
    }
    auto decBefore = net.decide(xIn);

    const std::string path = "/tmp/cog0_test_pln_cartridge.alc";
    ASSERT_TRUE(net.saveCartridge(path));

    BottleneckNet loaded;
    ASSERT_TRUE(loaded.loadCartridge(path));
    std::remove(path.c_str());

    ASSERT_EQ(loaded.architectureString(), "12-8-4-8-12");
    ASSERT_EQ(loaded.paramCount(), net.paramCount());
    ASSERT_EQ(loaded.trainSteps(), net.trainSteps());

    auto decAfter = loaded.decide(xIn);
    ASSERT_EQ(static_cast<int>(decAfter.op), static_cast<int>(decBefore.op));
    ASSERT_EQ(decAfter.latent.size(), decBefore.latent.size());
    for (size_t i = 0; i < decBefore.latent.size(); ++i) {
        ASSERT_NEAR(decAfter.latent[i], decBefore.latent[i], 1e-6f);
    }
    for (size_t i = 0; i < decBefore.probs.size(); ++i) {
        ASSERT_NEAR(decAfter.probs[i], decBefore.probs[i], 1e-6f);
    }
}

TEST(atomspace_trace_harvester_pretrains_all_subsystems) {
    Agent agent;
    auto& store = agent.atomStore();
    auto socrates = store.addNode(AtomType::CONCEPT, "Socrates");
    auto human    = store.addNode(AtomType::CONCEPT, "Human");
    auto mortal   = store.addNode(AtomType::CONCEPT, "Mortal");
    store.addLink(AtomType::INHERITANCE, {socrates, human});
    store.addLink(AtomType::INHERITANCE, {human, mortal});
    agent.setGoal("prove-mortality", "Verify Socrates is Mortal");

    auto reports = agent.pretrainAllSubsystems(40, 8e-3f);
    ASSERT_EQ(reports.size(), static_cast<size_t>(SubsystemId::COUNT));

    for (const auto& r : reports) {
        ASSERT_TRUE(r.tracesHarvested >= 16u);
        ASSERT_TRUE(r.finalLoss < r.initialLoss);
        ASSERT_TRUE(r.finalAcc >= 0.85f);
        ASSERT_TRUE(std::isfinite(r.finalReconMse));
    }

    // Cross-subsystem bottleneck latent routing OPENPSI -> GHOST
    auto s0 = AtomSpaceTraceHarvester::encodeAtomSpace(store, "Socrates", 32);
    auto routed = agent.cortexBank().routeLatent(
        SubsystemId::OPENPSI, s0, SubsystemId::GHOST, s0, 0.5f);
    ASSERT_EQ(routed.size(), 32u);
    float diffSum = 0.0f;
    for (size_t i = 0; i < 32; ++i) {
        ASSERT_TRUE(std::isfinite(routed[i]));
        diffSum += std::fabs(routed[i] - s0[i]);
    }
    ASSERT_TRUE(diffSum > 1e-4f);
}

TEST(openpsi_ghost_eva_integrated_vertical_loop) {
    Agent agent;
    agent.setPersona(CognitivePersona::FULL);
    agent.pretrainSubsystem(SubsystemId::OPENPSI, 25);
    agent.pretrainSubsystem(SubsystemId::GHOST, 25);
    agent.pretrainSubsystem(SubsystemId::EVA, 25);

    // 1. Greeting + stateful rejoinder in GHOST, driven by OpenPsi & Eva
    auto t1 = agent.converseCognitive("hello cog0");
    ASSERT_EQ(t1.ghost.matchedRuleId, "ghost_greet");
    ASSERT_EQ(t1.actionLogicTrace.size(), 3u);
    ASSERT_EQ(t1.eva.gesture, "open_hand_wave");
    ASSERT_TRUE(t1.eva.toJson().find("\"expression\"") != std::string::npos);

    auto t2 = agent.converseCognitive("yes please");
    ASSERT_TRUE(t2.ghost.usedRejoinder);
    ASSERT_EQ(t2.ghost.matchedRuleId, "ghost_greet_rejoinder_yes");

    // 2. Teach live AtomStore facts via GHOST and prove multi-hop inheritance!
    auto t3 = agent.converseCognitive("Socrates is a Human");
    ASSERT_TRUE(t3.ghost.usedKnowledgeBase);
    auto t4 = agent.converseCognitive("Human is a Mortal");
    ASSERT_TRUE(t4.ghost.usedKnowledgeBase);

    auto t5 = agent.converseCognitive("is Socrates a Mortal?");
    ASSERT_TRUE(t5.ghost.usedKnowledgeBase);
    ASSERT_TRUE(t5.reply.find("Yes") != std::string::npos);
    ASSERT_TRUE(t5.reply.find("Socrates -> Human") != std::string::npos);
    ASSERT_TRUE(t5.reply.find("Human -> Mortal") != std::string::npos);
    ASSERT_EQ(t5.eva.gesture, "pointing_emphasis");

    // 3. Contradiction lowers OpenPsi integrity -> shifts emotion toward concerned
    auto a = agent.atomStore().addNode(AtomType::CONCEPT, "Light");
    auto b = agent.atomStore().addNode(AtomType::CONCEPT, "Dark");
    agent.atomStore().assertContradiction(a, b, 0.95);
    agent.atomStore().assertContradiction(a, agent.atomStore().addNode(AtomType::CONCEPT, "Shadow"), 0.95);
    agent.atomStore().assertContradiction(a, agent.atomStore().addNode(AtomType::CONCEPT, "Void"), 0.95);
    float integrityBefore = agent.openPsi().urges().integrity;
    auto t6 = agent.converseCognitive("urgent alert contradiction?");
    ASSERT_TRUE(t6.psi.urges.integrity < integrityBefore);

    // 4. Custom GHOST rule with wildcard capture
    GhostRule custom;
    custom.topic            = "robotics";
    custom.pattern          = "navigate to *";
    custom.responseTemplate = "Planning trajectory to $0 (mood=$emotion).";
    custom.priority         = 5.0f;
    agent.ghost().addRule(custom);

    auto t7 = agent.converseCognitive("navigate to MarsBase");
    ASSERT_TRUE(t7.reply.find("Planning trajectory to MarsBase") != std::string::npos);

    // 5. Fallback to trained TinyCortexNN when no GHOST rule matches
    std::string ws = agent.buildWorldSummary(6);
    agent.tinyCortex().trainPairWithReplay(ws, {"robotics", agent.openPsi().emotionLabel()},
                                           "warp core status", "Warp core nominal.", 35, 8e-3f);
    auto t8 = agent.converseCognitive("warp core status");
    ASSERT_TRUE(t8.ghost.usedTinyCortexFallback);
    ASSERT_TRUE(!t8.reply.empty());
}
