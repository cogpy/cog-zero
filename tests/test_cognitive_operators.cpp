/*
 * tests/test_cognitive_operators.cpp
 *
 * Unit and intelligence tests for CognitiveOperators:
 *   - LinearOp vs AffineOp algebraic properties
 *   - ActivationOperad & SwiGLU GatedFeedForwardOp
 *   - SpectralFFT exactness, Parseval energy conservation, unitary HRR bind/unbind
 *   - One-shot holographic relational analogy over AtomStore
 *   - Position-wise input-dependent SpectralSelfAttention (Dot-Product RoPE & Holographic Spectral)
 *   - Weisfeiler-Lehman GraphTokenizer structural isomorphism & motif compression
 *   - NumericVariationOptimizer SPSA learning convergence
 */

#include "test_runner.h"
#include "cog0/CognitiveOperators.h"

#include <cmath>
#include <numeric>

using namespace cog0;

// =========================================================================
// 1. Linear vs Affine Transformations
// =========================================================================

TEST(linear_op_exact_homogeneity_and_superposition) {
    LinearOp lin(8, 6, 42);
    Vec zero(8, 0.0);
    Vec y0 = lin.forward(zero);
    for (double v : y0) ASSERT_NEAR(v, 0.0, 1e-12);

    Vec x = {1.0, -0.5, 0.25, 2.0, -1.0, 0.3, 0.7, -0.2};
    Vec y = {-0.4, 1.2, 0.8, -0.9, 0.5, -0.6, 0.1, 1.5};
    double alpha = 2.5, beta = -1.3;

    Vec comb = vecAdd(vecScale(x, alpha), vecScale(y, beta));
    Vec lhs  = lin.forward(comb);
    Vec rhs  = vecAdd(vecScale(lin.forward(x), alpha), vecScale(lin.forward(y), beta));

    for (size_t i = 0; i < lhs.size(); ++i) {
        ASSERT_NEAR(lhs[i], rhs[i], 1e-11);
    }
}

TEST(affine_op_translation_and_linear_decomposition) {
    AffineOp aff(6, 4, 99);
    aff.bias() = {1.5, -2.0, 0.75, 3.25};

    Vec zero(6, 0.0);
    Vec y0 = aff.forward(zero);
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_NEAR(y0[i], aff.bias()[i], 1e-12);
    }

    Vec x = {0.5, -1.0, 2.0, 0.25, -0.75, 1.5};
    Vec yx = aff.forward(x);
    Vec linOnly = aff.linear().forward(x);
    for (size_t i = 0; i < 4; ++i) {
        ASSERT_NEAR(yx[i] - y0[i], linOnly[i], 1e-12);
    }
}

// =========================================================================
// 2. Non-linear Element-wise Operads & SwiGLU
// =========================================================================

TEST(activation_operad_nonlinearity_and_composition) {
    Vec x = {-2.0, -0.5, 0.0, 0.5, 2.0};
    Vec r = ActivationOperad::apply(x, ActivationKind::RELU);
    ASSERT_NEAR(r[0], 0.0, 1e-12);
    ASSERT_NEAR(r[4], 2.0, 1e-12);

    // Non-linearity check on GELU / SiLU
    Vec a = {1.0, -1.0, 0.5, -0.5};
    Vec b = {-0.5, 1.5, 0.5, 0.5};
    Vec fa_plus_fb = vecAdd(ActivationOperad::apply(a, ActivationKind::SILU),
                            ActivationOperad::apply(b, ActivationKind::SILU));
    Vec fab = ActivationOperad::apply(vecAdd(a, b), ActivationKind::SILU);
    double diff = l2Norm(vecSub(fa_plus_fb, fab));
    ASSERT_GT(diff, 0.1);

    // Operad composition: TANH(RELU(x)) >= 0 and < 1
    Vec comp = ActivationOperad::compose(x, ActivationKind::RELU, ActivationKind::TANH);
    ASSERT_NEAR(comp[0], 0.0, 1e-12);
    ASSERT_GT(comp[4], 0.9);
    ASSERT_LT(comp[4], 1.0);

    // GatedFeedForwardOp (SwiGLU)
    GatedFeedForwardOp ffn(16, 32, ActivationKind::SILU, 101);
    Vec v(16, 0.25);
    Vec out = ffn.forward(v);
    ASSERT_EQ(out.size(), size_t(16));
    ASSERT_GT(l2Norm(out), 0.0);
}

// =========================================================================
// 3. SpectralFFT & Unitary HRR Algebra
// =========================================================================

TEST(spectral_fft_roundtrip_and_parseval) {
    Vec x(64);
    for (size_t i = 0; i < 64; ++i) {
        x[i] = std::sin(0.3 * static_cast<double>(i)) + 0.5 * std::cos(0.7 * static_cast<double>(i));
    }
    CVec X = SpectralFFT::rfft(x);
    Vec xr = SpectralFFT::irfft(X);
    for (size_t i = 0; i < 64; ++i) {
        ASSERT_NEAR(x[i], xr[i], 1e-11);
    }

    // Parseval's theorem: sum |x_n|^2 == (1/N) sum |X_k|^2
    double timeEnergy = dot(x, x);
    double freqEnergy = 0.0;
    for (const auto& c : X) freqEnergy += std::norm(c);
    freqEnergy /= static_cast<double>(X.size());
    ASSERT_NEAR(timeEnergy, freqEnergy, 1e-10);
}

TEST(holographic_unitary_bind_unbind_and_superposition) {
    HolographicEncoder enc(256, 777);
    Vec a = enc.symbolVector("alpha");
    Vec b = enc.symbolVector("beta");

    // Exact invertibility for unitary spectral vectors: (a ⊛ b) ★ a == b
    Vec bound = enc.bind(a, b);
    Vec rec   = enc.unbind(bound, a);
    ASSERT_GT(cosineSimilarity(rec, b), 0.999999);

    // Distributed superposition of 8 bound key-value pairs in one vector
    Vec bundle(256, 0.0);
    for (int i = 0; i < 8; ++i) {
        Vec k = enc.symbolVector("key_" + std::to_string(i));
        Vec v = enc.symbolVector("val_" + std::to_string(i));
        bundle = vecAdd(bundle, enc.bind(k, v));
    }

    // Unbind key_5 and verify val_5 is highest-similarity match
    Vec probe = enc.unbind(bundle, enc.symbolVector("key_5"));
    double simTarget = cosineSimilarity(probe, enc.symbolVector("val_5"));
    ASSERT_GT(simTarget, 0.25);
    for (int i = 0; i < 8; ++i) {
        if (i == 5) continue;
        double simOther = cosineSimilarity(probe, enc.symbolVector("val_" + std::to_string(i)));
        ASSERT_GT(simTarget, simOther + 0.1);
    }
}

// =========================================================================
// 4. One-Shot Holographic Analogy over AtomStore
// =========================================================================

TEST(holographic_analogy_over_atom_store) {
    AtomStore store;
    auto cap  = store.addNode(AtomType::PREDICATE, "capital-of");
    auto curr = store.addNode(AtomType::PREDICATE, "currency-of");

    auto addEval = [&](const Handle& pred, const std::string& a, const std::string& b) {
        auto na = store.addNode(AtomType::CONCEPT, a);
        auto nb = store.addNode(AtomType::CONCEPT, b);
        auto ls = store.addLink(AtomType::LIST, {na, nb});
        auto ev = store.addLink(AtomType::EVALUATION, {pred, ls});
        ev->setTV({0.95, 0.95});
    };

    addEval(cap,  "Paris",  "France");
    addEval(cap,  "Tokyo",  "Japan");
    addEval(cap,  "Berlin", "Germany");
    addEval(curr, "Euro",   "France");
    addEval(curr, "Yen",    "Japan");

    HolographicEncoder enc(256, 42);

    // Paris : France :: Tokyo : ?  -> Japan
    auto m1 = enc.solveAnalogy(store, "Paris", "France", "Tokyo", 3);
    ASSERT_FALSE(m1.empty());
    ASSERT_EQ(m1[0].conceptName, std::string("Japan"));

    // Paris : France :: Berlin : ? -> Germany
    auto m2 = enc.solveAnalogy(store, "Paris", "France", "Berlin", 3);
    ASSERT_FALSE(m2.empty());
    ASSERT_EQ(m2[0].conceptName, std::string("Germany"));

    // Euro : France :: Yen : ? -> Japan
    auto m3 = enc.solveAnalogy(store, "Euro", "France", "Yen", 3);
    ASSERT_FALSE(m3.empty());
    ASSERT_EQ(m3[0].conceptName, std::string("Japan"));
}

// =========================================================================
// 5. Position-wise Input-Dependent Self-Attention & Spectral Self-Convolution
// =========================================================================

TEST(spectral_self_attention_position_wise_and_causal) {
    HolographicEncoder enc(32, 123);
    Seq seq = {
        enc.symbolVector("tok0"),
        enc.symbolVector("tok1"),
        enc.symbolVector("tok2"),
        enc.symbolVector("tok3")
    };

    for (auto mode : {AttentionMode::DOT_PRODUCT_ROPE, AttentionMode::HOLOGRAPHIC_SPECTRAL}) {
        SpectralSelfAttention attn(32, 4, mode, 202);
        auto out = attn.forward(seq, false);
        ASSERT_EQ(out.values.size(), size_t(4));
        ASSERT_EQ(out.weights.size(), size_t(4));

        // Each row's multiplexing weights sum to 1.0
        for (const auto& row : out.weights) {
            double s = std::accumulate(row.begin(), row.end(), 0.0);
            ASSERT_NEAR(s, 1.0, 1e-6);
        }

        // Position-wise check: swapping positions 0 and 1 changes outputs
        Seq swapped = seq;
        std::swap(swapped[0], swapped[1]);
        auto outSwap = attn.forward(swapped, false);
        ASSERT_GT(l2Norm(vecSub(out.values[0], outSwap.values[1])), 1e-4);

        // Input-dependent non-causal vs causal multiplexing:
        // Perturbing future token seq[3] must change out[0] when causal=false,
        // and MUST NOT change out[0] when causal=true.
        Seq perturbed = seq;
        perturbed[3] = vecScale(enc.symbolVector("tok_new"), 3.0);

        auto nonCausalOrig = attn.forward(seq, false);
        auto nonCausalPert = attn.forward(perturbed, false);
        ASSERT_GT(l2Norm(vecSub(nonCausalOrig.values[0], nonCausalPert.values[0])), 1e-5);

        auto causalOrig = attn.forward(seq, true);
        auto causalPert = attn.forward(perturbed, true);
        ASSERT_NEAR(l2Norm(vecSub(causalOrig.values[0], causalPert.values[0])), 0.0, 1e-11);
    }

    // Full CognitiveTransformBlock end-to-end
    CognitiveTransformBlock block(32, 4, 64, AttentionMode::HOLOGRAPHIC_SPECTRAL, 303);
    Seq blockOut = block.forward(seq, false);
    ASSERT_EQ(blockOut.size(), size_t(4));
    ASSERT_GT(l2Norm(blockOut[0]), 0.0);
}

// =========================================================================
// 6. Relational Graph Tokenizer (WL Structural Isomorphism & Motifs)
// =========================================================================

TEST(graph_tokenizer_wl_isomorphism_and_motif_compression) {
    AtomStore store;

    // Two disjoint domains with identical 2-hop inheritance topology:
    //   Cat -> Mammal -> Animal
    //   Sedan -> Car -> Vehicle
    auto cat    = store.addNode(AtomType::CONCEPT, "Cat");
    auto mammal = store.addNode(AtomType::CONCEPT, "Mammal");
    auto animal = store.addNode(AtomType::CONCEPT, "Animal");
    store.addLink(AtomType::INHERITANCE, {cat, mammal});
    store.addLink(AtomType::INHERITANCE, {mammal, animal});

    auto sedan   = store.addNode(AtomType::CONCEPT, "Sedan");
    auto car     = store.addNode(AtomType::CONCEPT, "Car");
    auto vehicle = store.addNode(AtomType::CONCEPT, "Vehicle");
    store.addLink(AtomType::INHERITANCE, {sedan, car});
    store.addLink(AtomType::INHERITANCE, {car, vehicle});

    GraphTokenizer tokenizer(2, 64);
    auto tg = tokenizer.tokenize(store);

    ASSERT_EQ(tg.sequence.size(), store.size());
    ASSERT_EQ(tg.embeddings.size(), store.size());

    // Structurally isomorphic roles across domains MUST map to identical WL tokens!
    ASSERT_EQ(tg.atomToToken.at(cat->id()),    tg.atomToToken.at(sedan->id()));
    ASSERT_EQ(tg.atomToToken.at(mammal->id()), tg.atomToToken.at(car->id()));
    ASSERT_EQ(tg.atomToToken.at(animal->id()), tg.atomToToken.at(vehicle->id()));
    // Distinct structural roles MUST have distinct WL tokens
    ASSERT_TRUE(tg.atomToToken.at(cat->id()) != tg.atomToToken.at(animal->id()));

    // Motif compression promotes recurring structural patterns into AtomStore
    size_t promoted = tokenizer.compressMotifsIntoStore(store, 2, 5);
    ASSERT_GE(promoted, size_t(3));
}

// =========================================================================
// 7. Numeric Variation Optimizer (SPSA Learning on Affine + Non-linear Operad)
// =========================================================================

TEST(numeric_variation_optimizer_learns_nonlinear_mapping) {
    // Learn a 2-layer Affine + Tanh operator on XOR truth table via SPSA numeric variation
    AffineOp layer1(2, 4, 17);
    AffineOp layer2(4, 1, 29);

    const std::vector<std::pair<Vec, double>> dataset = {
        {{0.0, 0.0}, 0.0},
        {{0.0, 1.0}, 1.0},
        {{1.0, 0.0}, 1.0},
        {{1.0, 1.0}, 0.0},
    };

    auto evalModel = [&](const Vec& p) -> double {
        AffineOp l1 = layer1;
        AffineOp l2 = layer2;
        size_t off = 0;
        l1.setParams(p, off);
        l2.setParams(p, off);
        double mse = 0.0;
        for (const auto& [x, target] : dataset) {
            Vec h = ActivationOperad::apply(l1.forward(x), ActivationKind::TANH);
            double pred = l2.forward(h)[0];
            double err = pred - target;
            mse += err * err;
        }
        return mse / static_cast<double>(dataset.size());
    };

    Vec params;
    layer1.getParams(params);
    layer2.getParams(params);

    NumericVariationOptimizer::Config cfg;
    cfg.maxSteps     = 800;
    cfg.initialScale = 0.15;
    cfg.minScale     = 0.005;
    cfg.learningRate = 0.12;
    cfg.useSPSA      = true;
    cfg.seed         = 42;

    NumericVariationOptimizer opt(cfg);
    auto rep = opt.optimize(params, evalModel);

    ASSERT_GT(rep.improvements, size_t(10));
    ASSERT_LT(rep.finalLoss, rep.initialLoss * 0.1);
    ASSERT_LT(rep.finalLoss, 0.02);
}

// =========================================================================
// 7. RMSNormOp Scale Invariance & Causal forwardLast() Bit-Exactness
// =========================================================================

TEST(rmsnorm_scale_invariance_and_forward_last_exactness) {
    RMSNormOp rms(8, 1e-12);
    Vec x = {1.5, -0.5, 2.0, -1.0, 0.25, 0.75, -1.25, 0.5};
    Vec y1 = rms.forward(x);
    Vec y2 = rms.forward(vecScale(x, 7.3));

    // RMSNorm is strictly scale-invariant for positive scaling alpha > 0
    double rmsSq = 0.0;
    for (size_t i = 0; i < 8; ++i) {
        ASSERT_NEAR(y1[i], y2[i], 1e-9);
        rmsSq += y1[i] * y1[i];
    }
    ASSERT_NEAR(std::sqrt(rmsSq / 8.0), 1.0, 1e-9);

    // Bit-exact equivalence between forwardLast() and forward().back() in BOTH modes
    HolographicEncoder enc(32, 99);
    Seq seq = {
        enc.symbolVector("T0"), enc.symbolVector("T1"),
        enc.symbolVector("T2"), enc.symbolVector("T3"),
        enc.symbolVector("T4"), enc.symbolVector("T5")
    };
    for (auto mode : {AttentionMode::HOLOGRAPHIC_SPECTRAL, AttentionMode::DOT_PRODUCT_ROPE}) {
        CognitiveTransformBlock blk(32, 4, 64, mode, 555);
        Vec fullLast = blk.forward(seq, /*causal=*/true).back();
        Vec fastLast = blk.forwardLast(seq, /*causal=*/true);
        ASSERT_EQ(fullLast.size(), fastLast.size());
        for (size_t i = 0; i < fullLast.size(); ++i) {
            ASSERT_NEAR(fullLast[i], fastLast[i], 1e-11);
        }
    }
}

// =========================================================================
// 8. EchoStateReservoir CSR Fading-Memory Property (Echo State Property)
// =========================================================================

TEST(echo_state_reservoir_csr_fading_memory_property) {
    EchoStateReservoir esn1(16, 64, 16, 0.80, 0.45, 0.20, 777);
    EchoStateReservoir esn2(16, 64, 16, 0.80, 0.45, 0.20, 777);

    // Initialize with completely opposite initial reservoir states (+0.8 vs -0.8)
    esn1.setState(Vec(64,  0.8));
    esn2.setState(Vec(64, -0.8));

    HolographicEncoder enc(16, 123);
    for (int t = 0; t < 140; ++t) {
        Vec x = enc.symbolVector("Beat:" + std::to_string(t % 5));
        esn1.update(x);
        esn2.update(x);
    }

    // Strict Echo State Property (||W_res||_2 < 1) guarantees exponential state convergence
    double diffNorm = l2Norm(vecSub(esn1.state(), esn2.state()));
    ASSERT_LT(diffNorm, 1e-4);
}

TEST(cognitive_transform_block_kv_cache_bit_exact_parity) {
    HolographicEncoder enc(32, 4242);
    const size_t windowSize = 8;

    for (auto mode : {AttentionMode::HOLOGRAPHIC_SPECTRAL, AttentionMode::DOT_PRODUCT_ROPE}) {
        CognitiveTransformBlock blk(32, 4, 64, mode, 777);
        std::deque<SpectralKvEntry> kvCache;
        Seq sliding;

        // Run 20 steps (well past windowSize=8 to exercise eviction + sliding RoPE)
        for (int t = 0; t < 20; ++t) {
            Vec tok = enc.symbolVector("Tok:" + std::to_string(t));
            sliding.push_back(tok);
            if (sliding.size() > windowSize) sliding.erase(sliding.begin());

            Vec refOut    = blk.forward(sliding, /*causal=*/true).back();
            Vec cachedOut = blk.forwardLastWithCache(tok, kvCache, windowSize);
            ASSERT_EQ(refOut.size(), cachedOut.size());
            ASSERT_EQ(kvCache.size(), sliding.size());
            for (size_t d = 0; d < refOut.size(); ++d) {
                ASSERT_NEAR(refOut[d], cachedOut[d], 1e-11);
            }
        }
    }
}
