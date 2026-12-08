/*
 * tests/test_generative_verifier.cpp
 *
 * Pure C++17 CTest gate executing all 4 independent verification sources:
 *   1. Zero-Python & Anti-Stub static audit across the live repository
 *   2. Neural plasticity & exact finite-difference gradient check
 *   3. Counterfactual input-sensitivity across TinyCortexNN, all 8 BottleneckNets,
 *      and MatulaPSystem
 *   4. Symbolic provenance & AXIOM epistemic boundary check
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/GenerativeVerifier.h"
#include "cog0/TextualSensor.h"

#include <iostream>
#include <string>

using namespace cog0;

TEST(generative_verifier_four_source_gate) {
    Agent agent;
    std::string repoRoot;
#ifdef COG0_REPO_ROOT_STR
    repoRoot = COG0_REPO_ROOT_STR;
#endif
    auto rep = GenerativeVerifier::verifyAll(agent, repoRoot);
    if (!rep.allPassed()) {
        std::cerr << rep.formatReport();
    }
    ASSERT_TRUE(rep.repoClean);
    ASSERT_TRUE(rep.plasticityOk);
    ASSERT_TRUE(rep.counterfactualOk);
    ASSERT_TRUE(rep.epistemicOk);
    ASSERT_TRUE(rep.allPassed());
}

TEST(textual_sensor_dynamic_atomstore_salience) {
    AtomStore store;
    auto reactor = store.addNode(AtomType::CONCEPT, "FusionCore");
    reactor->setSTI(0.95);

    TextualSensor sensor("dynamic-sensor");
    double baseline = sensor.computeSalience("FusionCore telemetry steady");
    double grounded = sensor.computeSalience("FusionCore telemetry steady", store);
    ASSERT_TRUE(grounded > baseline + 0.15);
}
