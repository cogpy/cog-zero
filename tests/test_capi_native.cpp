/*
 * tests/test_capi_native.cpp
 *
 * Pure C++17 tests for the native C API (include/cog0/cog0_capi.h),
 * preserving 100% of the C-API lifecycle, goal, percept, background thread,
 * backward-chaining proof, and state migration coverage with zero Python.
 */

#include "test_runner.h"
#include "cog0/cog0_capi.h"

#include <chrono>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

TEST(capi_native_lifecycle_goals_percepts_cycles) {
    cog0_agent_t agent = cog0_agent_create("capi-agent", 20, 3);
    ASSERT_TRUE(agent != nullptr);

    const char* ver = cog0_version();
    ASSERT_TRUE(ver != nullptr && std::strlen(ver) > 0);

    ASSERT_TRUE(cog0_agent_set_goal(agent, "explore", "Explore environment", 0.9) != 0);
    cog0_agent_add_concept(agent, "OpenCog");
    ASSERT_TRUE(cog0_agent_has_concept(agent, "OpenCog") != 0);
    ASSERT_TRUE(cog0_agent_has_concept(agent, "NonExistent") == 0);

    cog0_agent_add_percept(agent, "sensor", "sky is blue", 0.95);
    cog0_agent_run_cycles(agent, 3);

    ASSERT_EQ(cog0_agent_cycle_count(agent), 3u);
    ASSERT_TRUE(cog0_agent_atom_count(agent) > 0u);
    ASSERT_TRUE(cog0_agent_has_concept(agent, "AgentProperty:goal-driven") != 0);
    ASSERT_TRUE(cog0_agent_has_concept(agent, "AttentionFlag:high-salience") != 0);

    char* reportRaw = cog0_agent_status_report(agent);
    ASSERT_TRUE(reportRaw != nullptr);
    std::string report(reportRaw);
    std::free(reportRaw);
    ASSERT_TRUE(report.find("capi-agent") != std::string::npos);
    ASSERT_TRUE(report.find("Cycles run: 3") != std::string::npos);

    cog0_agent_free(agent);
}

TEST(capi_native_background_start_stop) {
    cog0_agent_t agent = cog0_agent_create("capi-bg", 10, 3);
    ASSERT_TRUE(agent != nullptr);
    ASSERT_EQ(cog0_agent_is_running(agent), 0);

    cog0_agent_start(agent);
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    ASSERT_TRUE(cog0_agent_is_running(agent) != 0);

    cog0_agent_stop(agent);
    ASSERT_EQ(cog0_agent_is_running(agent), 0);
    ASSERT_TRUE(cog0_agent_cycle_count(agent) >= 1u);

    cog0_agent_free(agent);
}

TEST(capi_native_backward_chaining_proof_and_state_migration) {
    cog0_agent_t src = cog0_agent_create("capi-proof-src", 10, 3);
    ASSERT_TRUE(src != nullptr);

    ASSERT_TRUE(cog0_agent_add_inheritance(src, "Poodle", "Dog", 0.95, 0.95) != 0);
    ASSERT_TRUE(cog0_agent_add_inheritance(src, "Dog", "Mammal", 0.95, 0.95) != 0);
    ASSERT_TRUE(cog0_agent_add_inheritance(src, "Mammal", "Animal", 0.95, 0.95) != 0);

    char* proofRaw = cog0_agent_prove_inherits(src, "Poodle", "Animal", 16);
    ASSERT_TRUE(proofRaw != nullptr);
    std::string proofJson(proofRaw);
    std::free(proofRaw);
    ASSERT_TRUE(proofJson.find("\"proved\":true") != std::string::npos);
    ASSERT_TRUE(proofJson.find("Poodle -> Dog") != std::string::npos);

    char* missRaw = cog0_agent_prove_inherits(src, "Poodle", "Mineral", 16);
    ASSERT_TRUE(missRaw != nullptr);
    std::string missJson(missRaw);
    std::free(missRaw);
    ASSERT_TRUE(missJson.find("\"proved\":false") != std::string::npos);

    char* blobRaw = cog0_agent_export_state(src);
    ASSERT_TRUE(blobRaw != nullptr);
    std::string blob(blobRaw);
    std::free(blobRaw);
    ASSERT_TRUE(blob.find("Poodle") != std::string::npos);
    cog0_agent_free(src);

    cog0_agent_t dst = cog0_agent_create("capi-proof-dst", 10, 3);
    ASSERT_TRUE(dst != nullptr);
    ASSERT_TRUE(cog0_agent_import_state(dst, blob.c_str()) != 0);

    char* migRaw = cog0_agent_prove_inherits(dst, "Poodle", "Animal", 16);
    ASSERT_TRUE(migRaw != nullptr);
    std::string migJson(migRaw);
    std::free(migRaw);
    ASSERT_TRUE(migJson.find("\"proved\":true") != std::string::npos);

    cog0_agent_free(dst);
}
