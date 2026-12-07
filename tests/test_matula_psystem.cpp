/*
 * tests/test_matula_psystem.cpp
 *
 * Unit tests for the pure C++11 Matula-Goedel SoA Tree-Tensor Hypergraph,
 * Membrane Computing P-System, and Differentiable B-Series / RK Compiler.
 */

#include "test_runner.h"
#include "cog0/MatulaPSystem.h"

#include <cmath>
#include <set>
#include <vector>

using namespace cog0::matula;

// =========================================================================
// 1. OEIS A000081 (Rooted Trees), A000055 (Free Trees), Matula Algebra
// =========================================================================

TEST(matula_a000081_and_a000055_exact_counts_and_invariants) {
    // OEIS A000081: rooted trees of order n = 1..8
    const size_t expectedA000081[9] = {0u, 1u, 1u, 2u, 4u, 9u, 20u, 48u, 115u};
    // OEIS A000055: unrooted free trees of order n = 1..8
    const size_t expectedA000055[9] = {0u, 1u, 1u, 1u, 2u, 3u, 6u, 11u, 23u};

    for (size_t n = 1u; n <= 8u; ++n) {
        std::vector<uint64_t> rooted = MatulaCore::enumerateA000081(n);
        ASSERT_EQ(rooted.size(), expectedA000081[n]);

        std::set<uint64_t> freeClusters;
        for (size_t i = 0u; i < rooted.size(); ++i) {
            uint64_t m = rooted[i];
            ASSERT_EQ(MatulaCore::treeOrder(m), n);
            // Roundtrip S-expression <-> Matula integer
            std::string sx = MatulaCore::toSExpr(m);
            ASSERT_EQ(MatulaCore::fromSExpr(sx), m);
            // Cluster into unrooted free trees (A000055)
            freeClusters.insert(MatulaCore::freeTreeCanonical(m));
        }
        ASSERT_EQ(freeClusters.size(), expectedA000055[n]);
    }

    // All 37 rooted trees up to RK order 6 have Matula numbers <= 67 (fits in 7 bits!)
    std::vector<uint64_t> ord6 = MatulaCore::enumerateA000081(6u);
    ASSERT_TRUE(ord6.back() <= 67u);

    // Exact Butcher symmetry sigma(tau) & density gamma(tau) for orders 1..4
    // M=1 (leaf): sigma=1, gamma=1
    ASSERT_EQ(MatulaCore::treeSymmetry(1u), 1u);
    ASSERT_EQ(MatulaCore::treeDensity(1u), 1u);
    // M=2 ([leaf]): sigma=1, gamma=2
    ASSERT_EQ(MatulaCore::treeSymmetry(2u), 1u);
    ASSERT_EQ(MatulaCore::treeDensity(2u), 2u);
    // M=3 ([[leaf]]): sigma=1, gamma=6
    ASSERT_EQ(MatulaCore::treeSymmetry(3u), 1u);
    ASSERT_EQ(MatulaCore::treeDensity(3u), 6u);
    // M=4 ([leaf, leaf] cherry): sigma=2, gamma=3
    ASSERT_EQ(MatulaCore::treeSymmetry(4u), 2u);
    ASSERT_EQ(MatulaCore::treeDensity(4u), 3u);
    // M=8 ([leaf, leaf, leaf] 3-star): sigma=6, gamma=4
    ASSERT_EQ(MatulaCore::treeSymmetry(8u), 6u);
    ASSERT_EQ(MatulaCore::treeDensity(8u), 4u);

    // Connes-Kreimer coproduct:
    //   Delta(M=2) has 3 terms; Delta(M=4 cherry) has 5 terms (including multiplicity 2 on ({1}, 2))
    ASSERT_EQ(MatulaCore::connesKreimerCoproduct(2u).size(), 3u);
    ASSERT_EQ(MatulaCore::connesKreimerCoproduct(4u).size(), 5u);
}

// =========================================================================
// 2. Hybrid Merkle-Matula ShapeInterner & TV-Free SoATreeTensorArena
// =========================================================================

TEST(matula_soa_arena_generational_handles_and_ttn_contraction) {
    SoATreeTensorArena arena(32u);

    Handle a = arena.addLeaf(1u, "Alpha");
    Handle b = arena.addLeaf(1u, "Beta");
    Handle c = arena.addLeaf(1u, "Gamma");
    Handle d = arena.addLeaf(1u, "Delta");
    ASSERT_TRUE(a.valid());
    ASSERT_EQ(arena.findLeaf(1u, "Alpha"), a);
    ASSERT_EQ(arena.matulaOf(a), 1u);

    // Two structurally isomorphic binary branches share the EXACT same Matula shapeId & SoA slab!
    std::vector<Handle> pair1; pair1.push_back(a); pair1.push_back(b);
    std::vector<Handle> pair2; pair2.push_back(c); pair2.push_back(d);
    Handle e1 = arena.addBranch(2u, pair1);
    Handle e2 = arena.addBranch(2u, pair2);
    ASSERT_EQ(arena.shapeOf(e1), arena.shapeOf(e2));
    ASSERT_EQ(arena.matulaOf(e1), 4u); // cherry [1, 1] -> p_1 * p_1 = 2 * 2 = 4

    const ShapeSlab* sl = arena.slab(arena.shapeOf(e1));
    ASSERT_TRUE(sl != NULL);
    ASSERT_EQ(sl->count(), 2u);

    // Build a deep chain (depth 18) to verify hybrid Merkle-Matula fallback never overflows!
    Handle cur = a;
    for (int depth = 0; depth < 18; ++depth) {
        std::vector<Handle> ch; ch.push_back(cur);
        cur = arena.addBranch(3u, ch);
        ASSERT_TRUE(cur.valid());
    }
    ASSERT_TRUE(arena.isAlive(cur));

    // Batched TTN contraction updates all branch slabs bottom-up cleanly
    size_t contracted = arena.contractAll(0.35f);
    ASSERT_TRUE(contracted >= 20u);
    ASSERT_TRUE(arena.beliefNorm(e1) > 0.1f);
    ASSERT_NEAR(arena.coherence(a, a), 1.0f, 1e-5f);

    // Generational handle ABA safety: removing e1 invalidates stale copies immediately
    ASSERT_TRUE(arena.remove(e1));
    ASSERT_FALSE(arena.isAlive(e1));
    ASSERT_TRUE(arena.tensorPtr(e1) == NULL);
    ASSERT_TRUE(arena.isAlive(e2)); // swap-and-pop kept sibling e2 intact!
}

// =========================================================================
// 3. Exact Analytical Elementary Differentials F(tau)(x) vs Finite Diffs
// =========================================================================

TEST(matula_elementary_differentials_match_finite_differences) {
    MembranePSystem ps(8u, 777u);
    uint32_t root = ps.createMembrane("ode", 0xFFFFFFFFu);
    const Membrane* m = ps.membrane(root);
    ASSERT_TRUE(m != NULL);

    std::vector<float> x = m->state;
    // Order 1: F(1)(x) = f(x)
    std::vector<float> f1 = m->evalElementaryDifferential(1u, x);

    // Order 2: F(2)(x) = f'(x) f(x)  ~= (f(x + eps*f(x)) - f(x - eps*f(x))) / (2*eps)
    std::vector<float> f2 = m->evalElementaryDifferential(2u, x);
    const float eps = 1e-3f;
    std::vector<float> xp(x.size()), xm(x.size());
    for (size_t i = 0u; i < x.size(); ++i) {
        xp[i] = x[i] + eps * f1[i];
        xm[i] = x[i] - eps * f1[i];
    }
    std::vector<float> fp = m->evalElementaryDifferential(1u, xp);
    std::vector<float> fm = m->evalElementaryDifferential(1u, xm);
    for (size_t i = 0u; i < x.size(); ++i) {
        float fd2 = (fp[i] - fm[i]) / (2.0f * eps);
        ASSERT_NEAR(f2[i], fd2, 1e-3f);
    }

    // Order 3 cherry M=4: F(4)(x) = f''(x)(f(x), f(x)) ~= (f(x + eps2*f) - 2*f(x) + f(x - eps2*f)) / eps2^2
    // Use fp32-optimal 2nd-derivative step size eps2 = eps_mach^(1/4) ~= 2e-2f to avoid catastrophic cancellation
    std::vector<float> f4 = m->evalElementaryDifferential(4u, x);
    const float eps2 = 2e-2f;
    std::vector<float> xp2(x.size()), xm2(x.size());
    for (size_t i = 0u; i < x.size(); ++i) {
        xp2[i] = x[i] + eps2 * f1[i];
        xm2[i] = x[i] - eps2 * f1[i];
    }
    std::vector<float> fp_c = m->evalElementaryDifferential(1u, xp2);
    std::vector<float> fm_c = m->evalElementaryDifferential(1u, xm2);
    for (size_t i = 0u; i < x.size(); ++i) {
        float fd4 = (fp_c[i] - 2.0f * f1[i] + fm_c[i]) / (eps2 * eps2);
        ASSERT_NEAR(f4[i], fd4, 5e-3f);
    }

    // Order 3 chain M=3: F(3)(x) = f'(x) (f'(x) f(x))
    std::vector<float> f3 = m->evalElementaryDifferential(3u, x);
    for (size_t i = 0u; i < x.size(); ++i) {
        xp[i] = x[i] + eps * f2[i];
        xm[i] = x[i] - eps * f2[i];
    }
    std::vector<float> fp2 = m->evalElementaryDifferential(1u, xp);
    std::vector<float> fm2 = m->evalElementaryDifferential(1u, xm);
    for (size_t i = 0u; i < x.size(); ++i) {
        float fd3 = (fp2[i] - fm2[i]) / (2.0f * eps);
        ASSERT_NEAR(f3[i], fd3, 1e-3f);
    }
}

// =========================================================================
// 4. Butcher RK Order Verification Across A000081
// =========================================================================

TEST(butcher_tableau_exact_rk4_and_rk2_order_conditions) {
    ButcherTableau rk4 = ButcherTableau::rk4();
    ASSERT_EQ(rk4.verifiedOrder, 4u);
    ASSERT_TRUE(rk4.verifyOrderResidual(4u) < 1e-12);

    ButcherTableau rk2 = ButcherTableau::rk2Midpoint();
    ASSERT_EQ(rk2.verifiedOrder, 2u);
    ASSERT_TRUE(rk2.verifyOrderResidual(2u) < 1e-12);
    ASSERT_TRUE(rk2.verifyOrderResidual(3u) > 0.05);
}

// =========================================================================
// 5. Planted B-Series P-System: Backprop Production Rules -> RK Compiler
// =========================================================================

TEST(membrane_psystem_bseries_backprop_production_rules_into_rk_compiler) {
    MembranePSystem ps(12u, 2025u);
    uint32_t root = ps.loadFromSExpr("(world (story Dawn Hunt) (axioms Gravity))");
    ASSERT_TRUE(root != 0xFFFFFFFFu);
    ASSERT_EQ(ps.membraneCount(), 3u);
    ASSERT_EQ(ps.toSExpr(), "(world (story Dawn Hunt) (axioms Gravity))");

    // Plant all A000081 trees up to order 4 (8 trees) with deliberately perturbed weights
    ps.plantAllUpToOrder(root, 4u);
    Membrane* rm = ps.membrane(root);
    ASSERT_TRUE(rm != NULL);
    for (size_t i = 0u; i < rm->planted.size(); ++i) {
        rm->planted[i].phi *= 0.4f; // start far from exact ODE flow 1/gamma(tau)
    }

    // Add two competing P-system production rules on M=1 (order-1 drift):
    //   - goodRule: positive deltaPhi (+0.35) pushes phi(1) UP toward exact 1.0
    //   - badRule:  negative deltaPhi (-0.35) pulls phi(1) DOWN away from exact 1.0
    uint32_t goodRule = ps.addRule(RULE_GRAFT, root, root, 1u, 0.0f,  0.35f);
    uint32_t badRule  = ps.addRule(RULE_PRUNE, root, root, 1u, 0.0f, -0.35f);

    // Compute exact reference target x(t + h) using true classical RK4 integration!
    const float h = 0.20f;
    std::vector<float> x0 = rm->state;
    std::vector<float> k1 = rm->evalElementaryDifferential(1u, x0);
    std::vector<float> x1(x0.size()), x2(x0.size()), x3(x0.size());
    for (size_t i = 0u; i < x0.size(); ++i) x1[i] = x0[i] + 0.5f * h * k1[i];
    std::vector<float> k2 = rm->evalElementaryDifferential(1u, x1);
    for (size_t i = 0u; i < x0.size(); ++i) x2[i] = x0[i] + 0.5f * h * k2[i];
    std::vector<float> k3 = rm->evalElementaryDifferential(1u, x2);
    for (size_t i = 0u; i < x0.size(); ++i) x3[i] = x0[i] + h * k3[i];
    std::vector<float> k4 = rm->evalElementaryDifferential(1u, x3);

    std::vector<float> target(x0.size());
    for (size_t i = 0u; i < x0.size(); ++i) {
        target[i] = x0[i] + (h / 6.0f) * (k1[i] + 2.0f * k2[i] + 2.0f * k3[i] + k4[i]);
    }

    // Train planted B-series ridge + backprop straight into production rule logits!
    double firstLoss = ps.trainStepMembrane(root, target, h, 0.8f, 30.0f, 1e-7f, false);
    double lastLoss  = firstLoss;
    for (int step = 0; step < 400; ++step) {
        lastLoss = ps.trainStepMembrane(root, target, h, 0.8f, 30.0f, 1e-7f, false);
    }

    // Loss must collapse by >100x
    ASSERT_TRUE(lastLoss < firstLoss * 0.01);
    // Gradient feedback must amplify beneficial rule and suppress opposing rule!
    ASSERT_TRUE(ps.rule(goodRule)->propensity() > 0.55f);
    ASSERT_TRUE(ps.rule(badRule)->propensity()  < 0.45f);

    // Live RK Butcher compiler produces an adaptive tableau from learned B-series weights
    ButcherTableau compiled = ps.compileAdaptiveRK(root);
    ASSERT_EQ(compiled.stages, 4u);
    ASSERT_TRUE(compiled.verifiedOrder >= 1u);
}

// =========================================================================
// 6. Lock-Free Sibling Maximal Parallelism & Membrane Dissolution/Symport
// =========================================================================

TEST(membrane_psystem_parallel_evolution_and_dissolution) {
    MembranePSystem ps(16u, 99u);
    uint32_t root = ps.createMembrane("skin", 0xFFFFFFFFu);
    ps.plantAllUpToOrder(root, 3u);

    std::vector<uint32_t> subs;
    for (int i = 0; i < 12; ++i) {
        uint32_t mid = ps.createMembrane("cell_" + std::to_string(i), root);
        ps.plantAllUpToOrder(mid, 3u);
        ps.membrane(mid)->atoms.push_back("Token_" + std::to_string(i));
        subs.push_back(mid);
    }

    // Add high-propensity symport rule & dissolution rule on last cell
    ps.addRule(RULE_SYMPORT_IN, root, subs[0], 5u, 2.5f, 0.1f);
    ps.addRule(RULE_DISSOLVE, subs.back(), root, 1u, 2.5f, 0.0f);

    MembraneStepReport rep = ps.stepAllParallel(0.05f, 4u);
    ASSERT_EQ(rep.membranesStepped, 13u);
    ASSERT_TRUE(rep.rulesFired >= 2u);
    ASSERT_TRUE(ps.membrane(subs.back())->dissolved);
    // Dissolved cell's token migrated cleanly into skin membrane!
    std::string sx = ps.toSExpr();
    ASSERT_TRUE(sx.find("Token_11") != std::string::npos);
    ASSERT_TRUE(sx.find("cell_11") == std::string::npos);
}
