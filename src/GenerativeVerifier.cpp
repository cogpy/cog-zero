/*
 * src/GenerativeVerifier.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++17 Multi-Source Integrity & Genuine-Generativity Verification Gate.
 */

#include "cog0/GenerativeVerifier.h"
#include "cog0/MatulaPSystem.h"

#include <algorithm>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <sstream>

namespace cog0 {

namespace fs = std::filesystem;

namespace {

bool isSkippedDirName(const std::string& name) {
    return name == ".git" || name == ".expo" || name == "node_modules" ||
           name.rfind("build", 0) == 0;
}

bool isActiveStandaloneRuntimeFile(const std::string& relUnix) {
    if (relUnix == "main.cpp") return true;
    if (relUnix == "bridge/cog0_atomspace_bridge.cpp") return true;
    if (relUnix == "src/GenerativeVerifier.cpp" || relUnix == "include/GenerativeVerifier.h") {
        return false; // Exclude the scanner's own pattern table
    }
    static const char* const kActiveSrc[] = {
        "src/AtomStore.cpp", "src/TaskManager.cpp", "src/ReasoningEngine.cpp",
        "src/CognitiveLoop.cpp", "src/Agent.cpp", "src/cog0_capi.cpp",
        "src/MultiModalSensor.cpp", "src/PerceptualProcessor.cpp",
        "src/AttentionManager.cpp", "src/TextualSensor.cpp",
        "src/ActionExecutor.cpp", "src/ActionScheduler.cpp",
        "src/KnowledgeIntegrator.cpp", "src/EpisodicMemory.cpp",
        "src/RaftConsensus.cpp", "src/RaftLogStore.cpp",
        "src/ConflictResolver.cpp", "src/MonitoringServer.cpp",
        "src/WebSocketHandler.cpp", "src/DashboardAssets.cpp",
        "src/CognitiveOperators.cpp", "src/NeuroSymbolicHemisphere.cpp",
        "src/OrchestratorSubsystems.cpp", "src/MatulaPSystem.cpp",
        "src/TinyCortexNN.cpp", "src/ActionLogicCortex.cpp",
        "src/CognitiveSpecializations.cpp", "src/LinkGrammarNL.cpp"
    };
    for (const char* s : kActiveSrc) {
        if (relUnix == s) return true;
    }
    return false;
}

float l1Diff(const std::vector<float>& a, const std::vector<float>& b) {
    const size_t n = std::min(a.size(), b.size());
    float acc = 0.0f;
    for (size_t i = 0; i < n; ++i) acc += std::fabs(a[i] - b[i]);
    return acc;
}

} // namespace

std::string GenerativeVerificationReport::formatReport() const {
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(4);
    oss << "=== Pure-C++ Multi-Source Generative Verification Report ===\n"
        << "  [1] Repo Zero-Python & Anti-Stub Audit : "
        << (repoClean ? "PASS" : "FAIL")
        << " (scanned=" << repoAudit.filesScanned
        << ", py_files=" << repoAudit.pythonFilesFound
        << ", forbidden_hits=" << repoAudit.forbiddenHits << ")\n"
        << "  [2] Neural Plasticity & Exact Backprop : "
        << (plasticityOk ? "PASS" : "FAIL")
        << " (tiny_loss=" << tinyLossBefore << " -> " << tinyLossAfter
        << ", max_grad_err=" << bottleneckMaxGradErr << ")\n"
        << "  [3] Counterfactual Input Sensitivity   : "
        << (counterfactualOk ? "PASS" : "FAIL")
        << " (tiny_logit_L1=" << tinyLogitDelta
        << ", bank_latent_L1=" << bankLatentDelta
        << ", matula_traj_L1=" << matulaTrajDelta << ")\n"
        << "  [4] Symbolic & Epistemic Provenance    : "
        << (epistemicOk ? "PASS" : "FAIL") << "\n"
        << "  OVERALL VERDICT                        : "
        << (allPassed() ? "VERIFIED GENUINE" : "VERIFICATION FAILED") << "\n";
    for (const auto& f : failures) {
        oss << "  [FAIL][" << f.source << "] " << f.location << ": " << f.detail << "\n";
    }
    return oss.str();
}

RepoAuditReport GenerativeVerifier::auditRepository(const std::string& repoRoot) {
    RepoAuditReport rep;
    if (repoRoot.empty() || !fs::exists(repoRoot)) {
        rep.passed = false;
        rep.findings.push_back({"RepoAudit", repoRoot, "Repository root does not exist"});
        return rep;
    }

    // Patterns representing silent fake-success stubs or mock shortcuts that must NEVER
    // appear inside active standalone C++ runtime code.
    static const std::vector<std::string> kForbiddenPatterns = {
        "simulated - no network",
        "simulated - DNS failed",
        "simulated - connection failed",
        "simulated - platform not supported",
        "stub mode - C++ library not linked",
        "mock_cortex",
        "MagicMock",
        "unittest.mock",
        "returning stub",
        "Base complexity on component name length"
    };

    std::error_code ec;
    fs::path rootPath(repoRoot);
    fs::recursive_directory_iterator it(rootPath, fs::directory_options::skip_permission_denied, ec);
    fs::recursive_directory_iterator end;

    while (it != end && !ec) {
        const auto& entry = *it;
        std::string fname = entry.path().filename().string();
        if (entry.is_directory(ec)) {
            if (isSkippedDirName(fname)) {
                it.disable_recursion_pending();
            }
            it.increment(ec);
            continue;
        }
        if (!entry.is_regular_file(ec)) {
            it.increment(ec);
            continue;
        }

        std::string ext = entry.path().extension().string();
        std::string rel = fs::relative(entry.path(), rootPath, ec).generic_string();
        ++rep.filesScanned;

        // 1. Zero-Python enforcement (.py, .pyx, .pyc)
        if (ext == ".py" || ext == ".pyx" || ext == ".pyc") {
            ++rep.pythonFilesFound;
            rep.findings.push_back({"ZeroPython", rel, "Forbidden Python/Cython artifact present in repo"});
        }

        // 2. Active standalone C++ runtime anti-stub/anti-mock line scan
        if (isActiveStandaloneRuntimeFile(rel)) {
            std::ifstream fsIn(entry.path());
            std::string line;
            size_t lineNo = 0;
            while (std::getline(fsIn, line)) {
                ++lineNo;
                for (const auto& pat : kForbiddenPatterns) {
                    if (line.find(pat) != std::string::npos) {
                        ++rep.forbiddenHits;
                        rep.findings.push_back({
                            "AntiStubScan",
                            rel + ":" + std::to_string(lineNo),
                            "Matched forbidden stub/mock pattern: '" + pat + "'"
                        });
                    }
                }
            }
        }

        it.increment(ec);
    }

    rep.passed = (rep.pythonFilesFound == 0 && rep.forbiddenHits == 0 && rep.findings.empty());
    return rep;
}

GenerativeVerificationReport GenerativeVerifier::verifyAll(Agent& agent,
                                                           const std::string& repoRoot) {
    GenerativeVerificationReport rep;

    // -------------------------------------------------------------------
    // Source 1: Repository Zero-Python & Anti-Stub Audit
    if (!repoRoot.empty()) {
        rep.repoAudit = auditRepository(repoRoot);
        rep.repoClean = rep.repoAudit.passed;
        if (!rep.repoClean) {
            for (const auto& f : rep.repoAudit.findings) rep.failures.push_back(f);
        }
    } else {
        rep.repoClean = true;
    }

    // -------------------------------------------------------------------
    // Source 2: Neural Plasticity & Analytic-vs-Numeric Gradient Verification
    {
        bool ok = true;

        // 2a. Verify TinyCortexNN genuine loss drop via AdamW on fresh isolated config
        TinyCortexConfig tcfg;
        tcfg.dim       = 32u;
        tcfg.numLayers = 2u;
        tcfg.numHeads  = 4u;
        tcfg.ffnDim    = 64u;
        tcfg.maxSeqLen = 128u;
        tcfg.seed      = 9001ULL;
        TinyCortexNN probeCortex(tcfg);

        auto toks = ScopedTokenizer::encodeScopedPrompt("mode=VERIFY", {"audit"}, "probe alpha");
        auto tgt  = ScopedTokenizer::encodeBytes("confirmed");
        size_t lossStart = toks.size();
        toks.insert(toks.end(), tgt.begin(), tgt.end());
        toks.push_back(ScopedTokenIds::kEos);

        rep.tinyLossBefore = probeCortex.trainStep(toks, lossStart, 8e-3f);
        double lastLoss = rep.tinyLossBefore;
        for (int ep = 0; ep < 12; ++ep) {
            lastLoss = probeCortex.trainStep(toks, lossStart, 8e-3f);
        }
        rep.tinyLossAfter = lastLoss;

        if (!std::isfinite(rep.tinyLossBefore) || !std::isfinite(rep.tinyLossAfter) ||
            !(rep.tinyLossAfter < rep.tinyLossBefore * 0.85)) {
            ok = false;
            rep.failures.push_back({"NeuralPlasticity", "TinyCortexNN",
                                    "AdamW backprop failed to reduce cross-entropy loss"});
        }

        // 2b. Verify BottleneckNet analytic vs central finite-difference gradient exactness
        BottleneckConfig bcfg;
        bcfg.subsystem   = SubsystemId::PLN;
        bcfg.layerDims   = {12, 8, 4, 8, 12};
        bcfg.reconWeight = 0.5f;
        bcfg.seed        = 2026u;
        BottleneckNet bnet(bcfg);

        std::vector<float> xIn(12), xNext(12);
        for (size_t i = 0; i < 12; ++i) {
            xIn[i]   = 0.14f * static_cast<float>(i) - 0.75f;
            xNext[i] = xIn[i] + ((i & 1u) ? -0.06f : 0.06f);
        }
        std::vector<std::vector<float>> dW, db;
        std::vector<float> dWpol, dbpol;
        bnet.computeGradients(xIn, ActionOpcode::PLN_PROVE, xNext, dW, db, dWpol, dbpol);

        const float eps = 1e-3f;
        double maxErr = 0.0;
        auto checkGrad = [&](float& param, float analytic) {
            float orig = param;
            param = orig + eps;
            float lp = bnet.evaluate(xIn, ActionOpcode::PLN_PROVE, xNext).totalLoss;
            param = orig - eps;
            float lm = bnet.evaluate(xIn, ActionOpcode::PLN_PROVE, xNext).totalLoss;
            param = orig;
            double err = std::fabs(static_cast<double>(analytic) - static_cast<double>(lp - lm) / (2.0 * eps));
            if (err > maxErr) maxErr = err;
        };
        checkGrad(bnet.layerWeights(0)[2], dW[0][2]);
        checkGrad(bnet.layerWeights(1)[3], dW[1][3]);
        checkGrad(bnet.layerWeights(3)[5], dW[3][5]);
        checkGrad(bnet.policyBias()[static_cast<size_t>(ActionOpcode::PLN_PROVE)],
                  dbpol[static_cast<size_t>(ActionOpcode::PLN_PROVE)]);
        rep.bottleneckMaxGradErr = maxErr;
        if (!std::isfinite(maxErr) || maxErr > 2e-3) {
            ok = false;
            rep.failures.push_back({"NeuralPlasticity", "BottleneckNet",
                                    "Analytic gradient diverged from finite difference"});
        }

        rep.plasticityOk = ok;
    }

    // -------------------------------------------------------------------
    // Source 3: Counterfactual Input-Sensitivity Proof (Rules out Mocks/Stubs)
    {
        bool ok = true;

        // 3a. TinyCortexNN must produce distinct logit distributions for distinct prompts
        auto& cortex = agent.tinyCortex();
        auto pA = ScopedTokenizer::encodeScopedPrompt("mode=EXPLOITATION", {}, "alpha reactor status");
        auto pB = ScopedTokenizer::encodeScopedPrompt("mode=ALARM", {}, "quantum nebula drift");
        auto lA = cortex.forwardSequence(pA);
        auto lB = cortex.forwardSequence(pB);
        rep.tinyLogitDelta = (!lA.empty() && !lB.empty()) ? l1Diff(lA.back(), lB.back()) : 0.0;
        if (!std::isfinite(rep.tinyLogitDelta) || rep.tinyLogitDelta < 1e-2) {
            ok = false;
            rep.failures.push_back({"Counterfactual", "TinyCortexNN",
                                    "Output logits invariant across counterfactual prompts"});
        }

        // 3b. Every one of the 8 SubsystemCortexBank n-m-...-n nets must respond distinctly
        auto& bank = agent.cortexBank();
        std::vector<float> sA(bank.stateDim(), 0.0f), sB(bank.stateDim(), 0.0f);
        for (size_t i = 0; i < bank.stateDim(); ++i) {
            sA[i] = (i % 2 == 0) ? 0.75f : -0.25f;
            sB[i] = (i % 2 == 0) ? -0.35f : 0.85f;
        }
        double minBankDelta = 1e9;
        for (size_t i = 0; i < static_cast<size_t>(SubsystemId::COUNT); ++i) {
            auto sub = static_cast<SubsystemId>(i);
            auto dA = bank.decide(sub, sA);
            auto dB = bank.decide(sub, sB);
            double delta = l1Diff(dA.latent, dB.latent);
            if (delta < minBankDelta) minBankDelta = delta;
            if (!ActionLogicISA::isLegal(sub, dA.op) || !ActionLogicISA::isLegal(sub, dB.op)) {
                ok = false;
                rep.failures.push_back({"Counterfactual", subsystemName(sub),
                                        "Emitted illegal opcode outside grammar mask"});
            }
        }
        rep.bankLatentDelta = (minBankDelta < 1e8) ? minBankDelta : 0.0;
        if (rep.bankLatentDelta < 1e-3) {
            ok = false;
            rep.failures.push_back({"Counterfactual", "SubsystemCortexBank",
                                    "Bottleneck latents collapsed across counterfactual states"});
        }

        // 3c. MatulaPSystem B-Series membrane evolution must respond distinctly to distinct states
        cog0::matula::MembranePSystem ps1(8, 17ULL);
        cog0::matula::MembranePSystem ps2(8, 17ULL);
        uint32_t r1 = ps1.loadFromSExpr("(root (leaf a))");
        uint32_t r2 = ps2.loadFromSExpr("(root (leaf a))");
        ps1.plantAllUpToOrder(r1, 3);
        ps2.plantAllUpToOrder(r2, 3);
        if (auto* m1 = ps1.membrane(r1)) {
            for (size_t i = 0; i < m1->state.size(); ++i) m1->state[i] = 0.6f;
        }
        if (auto* m2 = ps2.membrane(r2)) {
            for (size_t i = 0; i < m2->state.size(); ++i) m2->state[i] = -0.6f;
        }
        auto out1 = ps1.forwardMembrane(r1, 0.05f);
        auto out2 = ps2.forwardMembrane(r2, 0.05f);
        rep.matulaTrajDelta = l1Diff(out1, out2);
        if (!std::isfinite(rep.matulaTrajDelta) || rep.matulaTrajDelta < 1e-4) {
            ok = false;
            rep.failures.push_back({"Counterfactual", "MatulaPSystem",
                                    "Membrane readout invariant across counterfactual forcing"});
        }

        // 3d. LinkGrammarNL must produce distinct planar parse trees & Matula codes
        auto& lg = agent.linkGrammar();
        auto lgA = lg.process("The clever dog chases the red fox.");
        auto lgB = lg.process("Is Socrates a mortal?");
        if (!lgA.linkage.complete || !lgB.linkage.complete ||
            !lgA.linkage.verifyPlanarity() || !lgB.linkage.verifyPlanarity() ||
            lgA.linkage.matulaCode == lgB.linkage.matulaCode ||
            lgA.relex.mood == lgB.relex.mood) {
            ok = false;
            rep.failures.push_back({"Counterfactual", "LinkGrammarNL",
                                    "Planar parse trees or Matula encodings collapsed across counterfactual sentences"});
        }

        rep.counterfactualOk = ok;
    }

    // -------------------------------------------------------------------
    // Source 4: Symbolic Provenance & Epistemic Boundary Proof
    {
        bool ok = true;
        auto sb = std::make_shared<AtomStore>();
        ReasoningEngine sbRe(sb);

        auto nA = sb->addNode(AtomType::CONCEPT, "VerifierAxiom");
        sb->setDynamics(nA, TruthValue{0.99, 0.99}, 10.0, RecordKind::AXIOM);
        auto nB = sb->addNode(AtomType::CONCEPT, "VerifiedEntity");
        auto nC = sb->addNode(AtomType::CONCEPT, "ProvenCategory");
        sb->addLink(AtomType::INHERITANCE, {nA, nB});
        sb->addLink(AtomType::INHERITANCE, {nB, nC});

        auto pr = sbRe.proveInherits("VerifierAxiom", "ProvenCategory");
        if (!pr.proved || pr.steps.size() != 2u) {
            ok = false;
            rep.failures.push_back({"Epistemic", "ReasoningEngine",
                                    "Multi-hop backward chaining proof failed"});
        }

        // Epistemic gate MUST protect AXIOM nodes against hostile overwrite proposals
        CortexProposal hostile = LlmCortexClient::parseStructuredDirectives(
            "FACT VerifierAxiom\nIMPLIES VerifierAxiom CorruptedNode\n");
        LlmCortexClient::admitProposals(hostile, *sb);
        auto axAfter = sb->getNode(AtomType::CONCEPT, "VerifierAxiom");
        if (!axAfter || axAfter->recordKind() != RecordKind::AXIOM ||
            sb->getTV(axAfter).strength < 0.95) {
            ok = false;
            rep.failures.push_back({"Epistemic", "AtomStore",
                                    "AXIOM boundary was breached by external proposal"});
        }

        rep.epistemicOk = ok;
    }

    return rep;
}

} // namespace cog0
