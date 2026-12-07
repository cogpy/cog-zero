/*
 * tests/test_tiny_cortex_nn.cpp
 *
 * Unit tests for the zero-dependency in-process C++ TinyCortexNN Transformer:
 *   - ScopedTokenizer byte + control-token roundtrip
 *   - Incremental KV-cache bit-exact parity vs full sequence forward
 *   - Full-network AdamW online training & grounded Agent::chatLocal directive admission
 *   - Flat binary checkpoint ("COG0TNN1") save/load roundtrip
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/TinyCortexNN.h"

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

using namespace cog0;

TEST(tiny_cortex_tokenizer_and_kv_cache_parity) {
    auto ids = ScopedTokenizer::encodeScopedPrompt("mode=EXPLOITATION", {"org", "team"}, "Status?");
    ASSERT_TRUE(ids.size() > 15u);
    ASSERT_EQ(ids.front(), ScopedTokenIds::kBos);

    TinyCortexConfig cfg;
    cfg.dim       = 32u;
    cfg.numLayers = 2u;
    cfg.numHeads  = 4u;
    cfg.ffnDim    = 64u;
    cfg.maxSeqLen = 128u;
    cfg.seed      = 42ULL;
    TinyCortexNN nn(cfg);

    // Compare incremental KV-cache decoding step-by-step against full forwardSequence
    auto seqLogits = nn.forwardSequence(ids);
    ASSERT_EQ(seqLogits.size(), ids.size());

    TinyKvCache cache;
    cache.reset(cfg.numLayers, cfg.dim, cfg.maxSeqLen);
    for (size_t t = 0; t < ids.size(); ++t) {
        auto stepLogits = nn.forwardToken(ids[t], cache);
        ASSERT_EQ(stepLogits.size(), seqLogits[t].size());
        for (size_t v = 0; v < stepLogits.size(); ++v) {
            ASSERT_NEAR(stepLogits[v], seqLogits[t][v], 1e-5f);
        }
    }
}

TEST(tiny_cortex_online_training_grounded_chat_and_checkpoint) {
    AgentConfig acfg;
    acfg.name = "tiny-cortex-agent";
    Agent agent(acfg);
    agent.atomStore().addNode(AtomType::CONCEPT, "LunarGrid");

    TinyCortexNN& nn = agent.tinyCortex();
    const std::string ws = agent.buildWorldSummary(6);
    const std::vector<std::string> scope = {"org", "grid"};
    const std::string q1 = "status";
    const std::string a1 = "OK\nFACT ReactorOnline\nINHERITS ReactorOnline PrimaryPower";

    // Train in-process with exact full-network AdamW backprop (zero Python!)
    double loss0 = nn.trainPair(ws, scope, q1, a1, 1u, 1.5e-2f);
    double lossN = nn.trainPair(ws, scope, q1, a1, 80u, 1.5e-2f);

    ASSERT_TRUE(lossN < 0.08);
    ASSERT_TRUE(lossN < loss0 * 0.02);

    // Grounded chatLocal generates the exact reply AND admits FACT/INHERITS into AtomStore!
    TinyGenerateConfig gcfg;
    gcfg.maxNewTokens = 80u;
    gcfg.temperature  = 0.0f; // deterministic greedy
    auto res = agent.chatLocal(q1, scope, gcfg);
    ASSERT_EQ(res.text, a1);
    ASSERT_TRUE(agent.atomStore().getNode(AtomType::CONCEPT, "ReactorOnline") != nullptr);
    ASSERT_TRUE(agent.reasoningEngine().proveInherits("ReactorOnline", "PrimaryPower").proved);

    // Binary checkpoint save/load roundtrip preserves exact greedy output
    const std::string ckpt = "/tmp/test_cog0_tiny_cortex.bin";
    ASSERT_TRUE(nn.saveCheckpoint(ckpt));

    TinyCortexNN loaded;
    ASSERT_TRUE(loaded.loadCheckpoint(ckpt));
    ASSERT_EQ(loaded.paramCount(), nn.paramCount());

    auto rep2 = loaded.reply(ws, scope, q1, gcfg);
    ASSERT_EQ(rep2.text, a1);
    std::remove(ckpt.c_str());
}
