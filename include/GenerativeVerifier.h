/*
 * include/GenerativeVerifier.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Pure C++17 Multi-Source Integrity & Genuine-Generativity Verification Gate.
 *
 * Independently verifies four orthogonal invariants without any external tools:
 *   1. Repository Cleanliness : 0 Python/Cython files (.py/.pyx/.pyc) and 0
 *                               silent fake-success/mock/stub patterns in
 *                               active standalone C++ runtime sources.
 *   2. Neural Plasticity      : Finite non-degenerate weights, exact analytic
 *                               vs finite-difference gradients, and strict
 *                               loss reduction under AdamW in TinyCortexNN
 *                               and all 8 n-m-...-n BottleneckNet cartridges.
 *   3. Counterfactual Proof   : Distinct prompts, AtomSpace states, and ODE
 *                               conditions produce strictly distinct logits,
 *                               bottleneck latents, and trajectories across
 *                               TinyCortexNN, BottleneckNet, OpenPsi, GHOST,
 *                               Eva, and MatulaPSystem (rules out mocks/stubs).
 *   4. Epistemic Integrity    : Live AtomStore mutation, multi-hop backward
 *                               chaining soundness, 0% illegal Action-Logic
 *                               opcodes, and strict AXIOM immutability.
 */

#pragma once

#include <cstddef>
#include <string>
#include <vector>

#include "Agent.h"

namespace cog0 {

struct VerificationFinding {
    std::string source;   // Which independent check raised it
    std::string location; // File path or subsystem name
    std::string detail;
};

struct RepoAuditReport {
    bool                             passed            = false;
    size_t                           filesScanned      = 0;
    size_t                           pythonFilesFound  = 0;
    size_t                           forbiddenHits     = 0;
    std::vector<VerificationFinding> findings;
};

struct GenerativeVerificationReport {
    bool                             repoClean         = true;
    bool                             plasticityOk      = false;
    bool                             counterfactualOk  = false;
    bool                             epistemicOk       = false;
    double                           tinyLossBefore    = 0.0;
    double                           tinyLossAfter     = 0.0;
    double                           bottleneckMaxGradErr = 0.0;
    double                           tinyLogitDelta    = 0.0;
    double                           bankLatentDelta   = 0.0;
    double                           matulaTrajDelta   = 0.0;
    RepoAuditReport                  repoAudit;
    std::vector<VerificationFinding> failures;

    [[nodiscard]] bool allPassed() const {
        return repoClean && plasticityOk && counterfactualOk && epistemicOk && failures.empty();
    }

    [[nodiscard]] std::string formatReport() const;
};

class GenerativeVerifier {
public:
    /// Source 1: Pure C++ filesystem & static scan verifying zero Python files
    /// and zero silent fake-success / mock / stub patterns in standalone C++ runtime.
    static RepoAuditReport auditRepository(const std::string& repoRoot);

    /// Run all 4 independent verification sources (skip repo filesystem scan if repoRoot is empty).
    static GenerativeVerificationReport verifyAll(Agent& agent,
                                                  const std::string& repoRoot = "");
};

} // namespace cog0
