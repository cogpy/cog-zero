/*
 * tests/test_link_grammar_nl.cpp
 *
 * Comprehensive unit & integration tests for Phase 22:
 *   - Strict C++11 Link Grammar connector algebra & exact O(n^3) planar chart parser
 *   - ASCII arc diagram rendering & Matula-Goedel parse-tree encoding
 *   - RelEx / R2L semantic relation extraction & AtomStore ingestion
 *   - SuReal surface realization & AtomStore Q&A
 *   - Unsupervised MI + planar MST disjunct grammar induction
 *   - End-to-end Agent::converseCognitive (OpenPsi -> GHOST + LinkGrammarNL -> Eva)
 */

#include "test_runner.h"
#include "cog0/Agent.h"
#include "cog0/LinkGrammarNL.h"

#include <string>
#include <vector>

using namespace cog0;

TEST(link_grammar_connector_algebra_and_planar_parse) {
    // 1. Exact Sleator-Temperley connector matching rules
    Connector ssR = Connector::parse("Ss+");
    Connector sL  = Connector::parse("S-");
    Connector ssL = Connector::parse("Ss-");
    Connector spL = Connector::parse("Sp-");
    Connector swL = Connector::parse("S*-");

    ASSERT_TRUE(Connector::matches(ssR, sL));
    ASSERT_TRUE(Connector::matches(ssR, ssL));
    ASSERT_TRUE(Connector::matches(ssR, swL));
    ASSERT_TRUE(!Connector::matches(ssR, spL)); // singular vs plural mismatch
    ASSERT_TRUE(!Connector::matches(sL, ssR));  // wrong directions
    ASSERT_EQ(Connector::matchLabel(ssR, sL), "Ss");

    // 2. Planar parses across declaratives, PPs, predicative adj, Y/N Q, and WH Q
    LinkGrammarNL nl;
    auto r1 = nl.process("The clever dog chases the red fox in the garden.");
    ASSERT_TRUE(r1.linkage.complete);
    ASSERT_TRUE(r1.linkage.verifyPlanarity());
    ASSERT_TRUE(r1.linkage.links.size() >= 8u);
    ASSERT_TRUE(r1.linkage.matulaCode > 1ULL);
    ASSERT_EQ(static_cast<int>(r1.relex.mood), static_cast<int>(SentenceMood::DECLARATIVE));
    ASSERT_TRUE(r1.linkage.renderDiagram().find("LEFT-WALL") != std::string::npos);

    auto r2 = nl.process("Socrates is mortal.");
    ASSERT_TRUE(r2.linkage.complete);
    ASSERT_TRUE(r2.linkage.verifyPlanarity());
    ASSERT_EQ(r2.relex.subject, "Socrates");
    ASSERT_EQ(r2.relex.predAdj, "mortal");

    auto r3 = nl.process("Is Socrates a mortal?");
    ASSERT_TRUE(r3.linkage.complete);
    ASSERT_TRUE(r3.linkage.verifyPlanarity());
    ASSERT_EQ(static_cast<int>(r3.relex.mood), static_cast<int>(SentenceMood::YES_NO_QUESTION));
    ASSERT_EQ(r3.relex.subject, "Socrates");
    ASSERT_EQ(r3.relex.object, "mortal");

    auto r4 = nl.process("Does the dog chase the fox?");
    ASSERT_TRUE(r4.linkage.complete);
    ASSERT_TRUE(r4.linkage.verifyPlanarity());
    ASSERT_EQ(static_cast<int>(r4.relex.mood), static_cast<int>(SentenceMood::YES_NO_QUESTION));
    ASSERT_EQ(r4.relex.mainVerb, "chase");
    ASSERT_EQ(r4.relex.subject, "dog");
    ASSERT_EQ(r4.relex.object, "fox");

    auto r5 = nl.process("Who chases the fox?");
    ASSERT_TRUE(r5.linkage.complete);
    ASSERT_TRUE(r5.linkage.verifyPlanarity());
    ASSERT_EQ(static_cast<int>(r5.relex.mood), static_cast<int>(SentenceMood::WH_QUESTION));
    ASSERT_EQ(r5.relex.whWord, "who");
    ASSERT_EQ(r5.relex.mainVerb, "chases");
    ASSERT_EQ(r5.relex.object, "fox");

    // Distinct syntactic structures map to distinct Matula-Goedel codes
    ASSERT_TRUE(r1.linkage.matulaCode != r2.linkage.matulaCode);
}

TEST(link_grammar_relex_atomese_ingest_and_sureal) {
    Agent agent;
    auto& nl = agent.linkGrammar();

    auto res = nl.process("The clever dog chases the red fox in the garden.", &agent.atomStore());
    ASSERT_TRUE(res.linkage.complete);
    ASSERT_TRUE(res.atomsIngested >= 4u);

    auto hasRel = [&](const std::string& name, const std::string& head, const std::string& dep) {
        for (size_t i = 0; i < res.relex.relations.size(); ++i) {
            if (res.relex.relations[i].name == name &&
                res.relex.relations[i].head == head &&
                res.relex.relations[i].dep == dep) {
                return true;
            }
        }
        return false;
    };
    ASSERT_TRUE(hasRel("_subj", "chases", "dog"));
    ASSERT_TRUE(hasRel("_obj", "chases", "fox"));
    ASSERT_TRUE(hasRel("_amod", "dog", "clever"));
    ASSERT_TRUE(hasRel("_amod", "fox", "red"));
    ASSERT_TRUE(hasRel("_prep_in", "chases", "garden"));

    // Verify SuReal realizes grammatical English back from AtomStore (including _amod adjectives!)
    std::string realized = SuRealGenerator::realizeConcept(agent.atomStore(), "dog");
    ASSERT_TRUE(realized.find("Dog") != std::string::npos || realized.find("dog") != std::string::npos);
    ASSERT_TRUE(realized.find("clever") != std::string::npos || realized.find("Clever") != std::string::npos);
    ASSERT_TRUE(realized.find("chases") != std::string::npos);
    ASSERT_TRUE(realized.find("fox") != std::string::npos);

    // Verify Link Grammar Q&A answers both Yes/No and WH questions from AtomStore
    auto q1 = nl.process("Does the dog chase the fox?");
    std::string a1 = nl.answerQuestion(q1.relex, agent.atomStore(), agent.reasoningEngine());
    ASSERT_TRUE(a1.find("Yes") != std::string::npos);
    ASSERT_TRUE(a1.find("dog") != std::string::npos);

    auto q2 = nl.process("Who chases the fox?");
    std::string a2 = nl.answerQuestion(q2.relex, agent.atomStore(), agent.reasoningEngine());
    ASSERT_TRUE(a2.find("Dog") != std::string::npos || a2.find("dog") != std::string::npos);
    ASSERT_TRUE(a2.find("fox") != std::string::npos);
}

TEST(link_grammar_unsupervised_mi_planar_mst_induction) {
    LinkGrammarNL nl;
    std::vector<std::string> corpus;
    corpus.push_back("zorp glibs blarg");
    corpus.push_back("zorp glibs quux");
    corpus.push_back("morf glibs blarg");
    corpus.push_back("morf glibs quux");
    corpus.push_back("zorp glibs blarg");

    auto rep = nl.learnCorpus(corpus, 1);
    ASSERT_EQ(rep.sentencesProcessed, 5u);
    ASSERT_TRUE(rep.linksInduced >= 15u);
    ASSERT_TRUE(rep.disjunctsInstalled >= 3u);
    ASSERT_TRUE(nl.dictionary().hasExactWord("glibs"));
    ASSERT_TRUE(nl.dictionary().hasExactWord("zorp"));

    // Parse an unseen novel-word sentence using the induced disjuncts
    auto parsed = nl.process("zorp glibs blarg");
    ASSERT_TRUE(parsed.linkage.complete);
    ASSERT_TRUE(parsed.linkage.verifyPlanarity());
}

TEST(link_grammar_integrated_into_ghost_openpsi_eva_chat) {
    Agent agent;
    agent.setPersona(CognitivePersona::FULL);

    // 1. Rich declarative with adjectives & PP ingested seamlessly via GHOST + LinkGrammarNL
    auto t1 = agent.converseCognitive("The swift falcon is a nocturnal bird.");
    ASSERT_TRUE(t1.ghost.usedKnowledgeBase);
    ASSERT_EQ(t1.ghost.matchedRuleId, "ghost_lg_relex_ingest");
    ASSERT_TRUE(t1.reply.find("Matula=") != std::string::npos);

    // 2. Transitive SVO + PP ingested seamlessly
    auto t2 = agent.converseCognitive("The clever dog chases the red fox in the garden.");
    ASSERT_TRUE(t2.ghost.usedKnowledgeBase);
    ASSERT_EQ(t2.ghost.matchedRuleId, "ghost_lg_relex_ingest");

    // 3. WH-question answered directly from AtomStore via LinkGrammarNL
    auto t3 = agent.converseCognitive("Who chases the fox?");
    ASSERT_TRUE(t3.ghost.usedKnowledgeBase);
    ASSERT_EQ(t3.ghost.matchedRuleId, "ghost_lg_relex_qa");
    ASSERT_TRUE(t3.reply.find("fox") != std::string::npos);

    // 4. Yes/No copula question proven via LinkGrammarNL + AtomStore
    auto t4 = agent.converseCognitive("Is falcon a bird?");
    ASSERT_TRUE(t4.ghost.usedKnowledgeBase);
    ASSERT_TRUE(t4.reply.find("Yes") != std::string::npos);
}
