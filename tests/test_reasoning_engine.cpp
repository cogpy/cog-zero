/*
 * standalone/tests/test_reasoning_engine.cpp
 */
#include "test_runner.h"
#include "cog0/AtomStore.h"
#include "cog0/ReasoningEngine.h"

using namespace cog0;

TEST(rule_fires_when_condition_true) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    bool fired = false;
    re.addRule("always-fire",
               [](const AtomStore&) { return true; },
               [&fired](AtomStore&) { fired = true; });
    re.runCycle();
    ASSERT_TRUE(fired);
}

TEST(rule_does_not_fire_when_condition_false) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    bool fired = false;
    re.addRule("never-fire",
               [](const AtomStore&) { return false; },
               [&fired](AtomStore&) { fired = true; });
    re.runCycle();
    ASSERT_FALSE(fired);
}

TEST(forward_chaining_terminates) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    // Rule fires only first time (adds a node that disables it)
    re.addRule("once",
               [](const AtomStore& s) {
                   return s.getNode(AtomType::CONCEPT, "once-done") == nullptr;
               },
               [](AtomStore& s) {
                   s.addNode(AtomType::CONCEPT, "once-done");
               });
    size_t fired = re.runForwardChaining(10);
    ASSERT_EQ(fired, 1u);
    ASSERT_TRUE(store->getNode(AtomType::CONCEPT, "once-done") != nullptr);
}

TEST(query_exists) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    ASSERT_FALSE(re.queryExists(AtomType::CONCEPT, "X"));
    store->addNode(AtomType::CONCEPT, "X");
    ASSERT_TRUE(re.queryExists(AtomType::CONCEPT, "X"));
}

TEST(query_inherits) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    auto child  = store->addNode(AtomType::CONCEPT, "Dog");
    auto parent = store->addNode(AtomType::CONCEPT, "Animal");
    ASSERT_FALSE(re.queryInherits("Dog", "Animal"));
    auto lnk = store->addLink(AtomType::INHERITANCE, {child, parent});
    lnk->setTV(TruthValue{0.9, 0.9});
    ASSERT_TRUE(re.queryInherits("Dog", "Animal"));
}

TEST(inheritance_transitivity_rule) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    // Add transitivity rule
    re.addRule("transitivity",
               [](const AtomStore& s) {
                   auto links = s.getByType(AtomType::INHERITANCE);
                   for (const auto& ab : links) {
                       if (ab->out().size() < 2) continue;
                       const auto& B = ab->out()[1];
                       for (const auto& bc : s.getByType(AtomType::INHERITANCE)) {
                           if (bc->out().size() < 2) continue;
                           if (bc->out()[0] == B) return true;
                       }
                   }
                   return false;
               },
               [](AtomStore& s) {
                   auto links = s.getByType(AtomType::INHERITANCE);
                   for (const auto& ab : links) {
                       if (ab->out().size() < 2) continue;
                       const auto& A = ab->out()[0];
                       const auto& B = ab->out()[1];
                       for (const auto& bc : s.getByType(AtomType::INHERITANCE)) {
                           if (bc->out().size() < 2) continue;
                           if (bc->out()[0] != B) continue;
                           const auto& C = bc->out()[1];
                           auto existing = s.getLink(AtomType::INHERITANCE, {A, C});
                           if (!existing) {
                               auto link = s.addLink(AtomType::INHERITANCE, {A, C});
                               link->setTV(TruthValue{
                                   ab->tv().strength * bc->tv().strength,
                                   ab->tv().confidence * bc->tv().confidence * 0.9});
                           }
                       }
                   }
               });

    auto A = store->addNode(AtomType::CONCEPT, "Poodle");
    auto B = store->addNode(AtomType::CONCEPT, "Dog");
    auto C = store->addNode(AtomType::CONCEPT, "Animal");
    store->addLink(AtomType::INHERITANCE, {A, B})->setTV({0.9, 0.9});
    store->addLink(AtomType::INHERITANCE, {B, C})->setTV({0.9, 0.9});

    re.runForwardChaining(5);

    ASSERT_TRUE(re.queryInherits("Poodle", "Animal"));
}

TEST(remove_rule) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);
    bool fired = false;
    re.addRule("r", [](const AtomStore&) { return true; },
               [&fired](AtomStore&) { fired = true; });
    re.removeRule("r");
    re.runCycle();
    ASSERT_FALSE(fired);
}

TEST(pattern_matching_with_variable_unification) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);

    auto socrates = store->addNode(AtomType::CONCEPT, "Socrates");
    auto plato    = store->addNode(AtomType::CONCEPT, "Plato");
    auto mortal   = store->addNode(AtomType::CONCEPT, "Mortal");
    store->addLink(AtomType::INHERITANCE, {socrates, mortal})->setTV({0.95, 0.9});
    store->addLink(AtomType::INHERITANCE, {plato, mortal})->setTV({0.95, 0.9});

    // 1. Simple variable pattern: Inheritance(?X, Mortal)
    auto varX = std::make_shared<Atom>(AtomType::VARIABLE, "?X");
    auto pat1 = std::make_shared<Atom>(AtomType::INHERITANCE, HandleVec{varX, mortal});
    auto m1   = re.matchPattern(pat1);
    ASSERT_EQ(m1.size(), 2u);
    bool sawSocrates = false, sawPlato = false;
    for (const auto& b : m1) {
        ASSERT_TRUE(b.count("?X") == 1u);
        if (b.at("?X")->name() == "Socrates") sawSocrates = true;
        if (b.at("?X")->name() == "Plato")    sawPlato    = true;
    }
    ASSERT_TRUE(sawSocrates && sawPlato);

    // 2. Nested link pattern: Evaluation(CapitalOf, List(?City, ?Country))
    auto capOf  = store->addNode(AtomType::PREDICATE, "CapitalOf");
    auto paris  = store->addNode(AtomType::CONCEPT, "Paris");
    auto france = store->addNode(AtomType::CONCEPT, "France");
    auto tokyo  = store->addNode(AtomType::CONCEPT, "Tokyo");
    auto japan  = store->addNode(AtomType::CONCEPT, "Japan");
    store->addLink(AtomType::EVALUATION, {capOf, store->addLink(AtomType::LIST, {paris, france})});
    store->addLink(AtomType::EVALUATION, {capOf, store->addLink(AtomType::LIST, {tokyo, japan})});

    auto varCity    = std::make_shared<Atom>(AtomType::VARIABLE, "?City");
    auto varCountry = std::make_shared<Atom>(AtomType::VARIABLE, "?Country");
    auto pat2 = std::make_shared<Atom>(
        AtomType::EVALUATION,
        HandleVec{capOf, std::make_shared<Atom>(AtomType::LIST, HandleVec{varCity, varCountry})});
    auto m2 = re.matchPattern(pat2);
    ASSERT_EQ(m2.size(), 2u);
    bool matchedParisFrance = false;
    for (const auto& b : m2) {
        if (b.at("?City")->name() == "Paris" && b.at("?Country")->name() == "France")
            matchedParisFrance = true;
    }
    ASSERT_TRUE(matchedParisFrance);

    // 3. Repeated variable consistency: Similarity(?X, ?X) matches self-loop only
    store->addLink(AtomType::SIMILARITY, {paris, tokyo});
    store->addLink(AtomType::SIMILARITY, {paris, paris});
    auto pat3 = std::make_shared<Atom>(AtomType::SIMILARITY, HandleVec{varX, varX});
    auto m3   = re.matchPattern(pat3);
    ASSERT_EQ(m3.size(), 1u);
    ASSERT_EQ(m3[0].at("?X")->name(), "Paris");
}

TEST(backward_chaining_prove_inherits_multi_hop_and_cycle_safe) {
    auto store = std::make_shared<AtomStore>();
    ReasoningEngine re(store);

    // Build a 10-hop chain C0 -> C1 -> ... -> C10 plus a cycle C3 -> C1
    std::vector<Handle> nodes;
    for (int i = 0; i <= 10; ++i) {
        nodes.push_back(store->addNode(AtomType::CONCEPT, "Chain_" + std::to_string(i)));
    }
    for (int i = 0; i < 10; ++i) {
        store->addLink(AtomType::INHERITANCE, {nodes[i], nodes[i + 1]})->setTV({0.95, 0.95});
    }
    // Add cycle and unreachable island
    store->addLink(AtomType::INHERITANCE, {nodes[3], nodes[1]})->setTV({0.9, 0.9});
    auto island = store->addNode(AtomType::CONCEPT, "UnreachableIsland");
    (void)island;

    // Direct query is false before forward chaining; transitive query & proveInherits succeed!
    ASSERT_FALSE(re.queryInherits("Chain_0", "Chain_10", /*transitive=*/false));
    ASSERT_TRUE(re.queryInherits("Chain_0", "Chain_10", /*transitive=*/true));

    auto proof = re.proveInherits("Chain_0", "Chain_10");
    ASSERT_TRUE(proof.proved);
    ASSERT_EQ(proof.steps.size(), 10u);
    ASSERT_TRUE(proof.strength > 0.5 && proof.strength < 0.7);
    ASSERT_TRUE(proof.confidence > 0.1);

    // Unreachable target must terminate cleanly despite cycle
    auto failed = re.proveInherits("Chain_0", "UnreachableIsland");
    ASSERT_FALSE(failed.proved);
    ASSERT_TRUE(failed.steps.empty());

    // Disabling transport on an intermediate link blocks the proof (epistemic guard!)
    auto midLink = store->getLink(AtomType::INHERITANCE, {nodes[5], nodes[6]});
    ASSERT_TRUE(midLink != nullptr);
    store->setTransportEnabled(midLink, false);
    auto blocked = re.proveInherits("Chain_0", "Chain_10");
    ASSERT_FALSE(blocked.proved);
}
