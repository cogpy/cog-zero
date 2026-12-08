/*
 * include/LinkGrammarNL.h
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 22: Pure-C++11 Zero-Dependency Link Grammar & OpenCog NL Stack:
 *   1. LinkGrammarParser         — Disjunct-connector algebra & exact O(n^3)
 *                                  planar (no-crossing) dynamic-programming
 *                                  chart parser + ASCII arc diagram +
 *                                  Matula-Goedel parse-tree encoding.
 *   2. RelExExtractor            — RelEx / R2L semantic relation extractor
 *                                  & lg-atomese AtomStore ingestion.
 *   3. SuRealGenerator           — Surface Realizer converting AtomStore /
 *                                  RelEx frames back into grammatical English.
 *   4. UnsupervisedGrammarLearner— OpenCog-style Pointwise Mutual Information
 *                                  + planar Maximum Spanning Tree (MST)
 *                                  unsupervised disjunct induction.
 *
 * Strict C++11 core (-std=c++11 -Wall -Wextra -Werror clean), zero external deps.
 */

#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace cog0 {

class AtomStore;
class ReasoningEngine;

// -----------------------------------------------------------------------
// 1. Link Grammar Connector & Disjunct Algebra

enum class LinkDir : uint8_t {
    LEFT  = 0, // '-' connects to a word on the left
    RIGHT = 1  // '+' connects to a word on the right
};

struct Connector {
    std::string label;           // e.g. "Ss", "Os", "Ds", "A", "MVp", "J", "Wd", "Wq"
    LinkDir     dir;
    bool        multi;           // '@' multi-connector (may link >= 1 times)

    Connector() : dir(LinkDir::RIGHT), multi(false) {}
    Connector(const std::string& l, LinkDir d, bool m = false)
        : label(l), dir(d), multi(m) {}

    static Connector parse(const std::string& spec);
    std::string toString() const;

    /// Exact Sleator-Temperley connector matching:
    /// leftConn must point RIGHT ('+'), rightConn must point LEFT ('-'),
    /// uppercase heads must match, lowercase subscripts match via prefix/wildcard.
    static bool matches(const Connector& leftConn, const Connector& rightConn);

    /// Compute canonical matched link label (most specific compatible label).
    static std::string matchLabel(const Connector& leftConn, const Connector& rightConn);
};

struct Disjunct {
    std::vector<Connector> left;  // Ordered nearest-to-word first (left[0] closest to word)
    std::vector<Connector> right; // Ordered nearest-to-word first (right[0] closest to word)
    float                  cost;
    std::string            posTag; // e.g. "N", "V", "A", "D", "P", "E", "WALL"

    Disjunct() : cost(0.0f) {}
    std::string toString() const;
};

struct LinkArc {
    size_t      leftWord;
    size_t      rightWord;
    std::string label;

    LinkArc() : leftWord(0), rightWord(0) {}
    LinkArc(size_t l, size_t r, const std::string& lbl)
        : leftWord(l), rightWord(r), label(lbl) {}
};

struct Linkage {
    std::vector<std::string> words;           // words[0] == "LEFT-WALL"
    std::vector<std::string> lowerWords;
    std::vector<Disjunct>    chosenDisjuncts; // 1 per word
    std::vector<LinkArc>     links;
    float                    totalCost;
    size_t                   nullCount;
    bool                     complete;
    uint64_t                 matulaCode;      // Matula-Goedel encoding of spanning parse tree

    Linkage() : totalCost(0.0f), nullCount(0), complete(false), matulaCode(1ULL) {}

    /// Verify all Link Grammar planarity & index-bound axioms.
    bool verifyPlanarity() const;

    /// Classic ASCII Link Grammar arc diagram.
    std::string renderDiagram() const;
};

// -----------------------------------------------------------------------
// LinkDictionary — English seed lexicon + morphological open-class guesser
//                  + runtime disjunct injection (from UnsupervisedGrammarLearner)

class LinkDictionary {
public:
    LinkDictionary();

    void addDisjunct(const std::string& lowerWord, const Disjunct& d);
    void addWordFormula(const std::string& lowerWord,
                        const std::vector<std::string>& leftSpecs,
                        const std::vector<std::string>& rightSpecs,
                        float cost,
                        const std::string& posTag);

    bool hasExactWord(const std::string& lowerWord) const;
    std::vector<Disjunct> lookup(const std::string& rawWord,
                                 size_t wordIndex,
                                 bool isQuestion) const;
    size_t vocabularySize() const { return _entries.size(); }

private:
    std::unordered_map<std::string, std::vector<Disjunct> > _entries;

    void installSeedEnglishDictionary();
    std::vector<Disjunct> guessOpenClassDisjuncts(const std::string& rawWord,
                                                  const std::string& lowerWord,
                                                  size_t wordIndex) const;
};

// -----------------------------------------------------------------------
// LinkGrammarParser — exact O(n^3) planar dynamic-programming chart parser

class LinkGrammarParser {
public:
    explicit LinkGrammarParser(const LinkDictionary* dict = nullptr);

    void setDictionary(const LinkDictionary* dict) { _dict = dict; }

    /// Tokenize raw sentence into word tokens (prepends "LEFT-WALL", detects '?').
    static std::vector<std::string> tokenize(const std::string& sentence, bool& isQuestion);

    /// Parse sentence into minimum-cost planar Linkage (with Matula-Goedel encoding).
    Linkage parse(const std::string& sentence) const;

private:
    const LinkDictionary* _dict;
};

// -----------------------------------------------------------------------
// 2. RelEx / R2L Semantic Frame Extraction & lg-atomese AtomStore Ingestion

enum class SentenceMood : uint8_t {
    DECLARATIVE = 0,
    YES_NO_QUESTION,
    WH_QUESTION,
    IMPERATIVE
};

const char* sentenceMoodName(SentenceMood m);

struct RelExRelation {
    std::string name; // "_subj", "_obj", "_isa", "_predadj", "_amod", "_nn", "_advmod", "_prep_<p>"
    std::string head;
    std::string dep;

    RelExRelation() {}
    RelExRelation(const std::string& n, const std::string& h, const std::string& d)
        : name(n), head(h), dep(d) {}
};

struct RelExFrame {
    SentenceMood               mood;
    std::string                whWord;       // e.g. "what", "who", "where"
    std::string                mainVerb;     // surface verb
    std::string                subject;
    std::string                object;
    std::string                predAdj;
    std::vector<RelExRelation> relations;
    std::vector<std::string>   atomeseForms; // Canonical OpenCog Scheme Atomese strings

    RelExFrame() : mood(SentenceMood::DECLARATIVE) {}
    std::string summary() const;
};

class RelExExtractor {
public:
    /// Extract typed RelEx / R2L semantic relations and Atomese from a Link Grammar Linkage.
    static RelExFrame extract(const Linkage& linkage);

    /// Ingest extracted RelEx / Atomese relations safely into AtomStore (HYPOTHESIS, protects AXIOMs).
    /// Returns number of atoms created/updated.
    static size_t ingestToAtomStore(const RelExFrame& frame, AtomStore& store);
};

// -----------------------------------------------------------------------
// 3. SuReal — Surface Realizer (AtomStore / RelEx -> Grammatical English)

class SuRealGenerator {
public:
    /// Realize a single RelExFrame back into grammatical English.
    static std::string realizeFrame(const RelExFrame& frame);

    /// Realize AtomStore knowledge centered on `conceptName` into fluent English sentences.
    static std::string realizeConcept(const AtomStore& store,
                                      const std::string& conceptName,
                                      size_t maxSentences = 5);
};

// -----------------------------------------------------------------------
// 4. UnsupervisedGrammarLearner — MI + Planar MST Disjunct Induction

struct InducedDisjunctRecord {
    std::string word;
    Disjunct    disjunct;
    size_t      count;
    double      meanMI;

    InducedDisjunctRecord() : count(0), meanMI(0.0) {}
};

struct GrammarInductionReport {
    size_t sentencesProcessed;
    size_t tokensObserved;
    size_t linksInduced;
    size_t disjunctsInstalled;
    std::vector<InducedDisjunctRecord> topDisjuncts;

    GrammarInductionReport()
        : sentencesProcessed(0), tokensObserved(0), linksInduced(0), disjunctsInstalled(0) {}
};

class UnsupervisedGrammarLearner {
public:
    UnsupervisedGrammarLearner() : _totalTokens(0), _totalPairWeight(0.0) {}

    /// Observe raw unlabeled sentences, compute pairwise directional Pointwise Mutual
    /// Information (MI), run exact O(n^3) planar Maximum Spanning Tree (MST) parsing
    /// on each sentence, extract induced disjuncts, and install them into `dict`.
    GrammarInductionReport learnFromCorpus(const std::vector<std::string>& sentences,
                                           LinkDictionary& dict,
                                           size_t minCount = 1);

    double pairwiseMI(const std::string& w1, const std::string& w2) const;
    size_t totalTokens() const { return _totalTokens; }

private:
    size_t _totalTokens;
    std::unordered_map<std::string, size_t> _unigramCounts;
    std::map<std::pair<std::string, std::string>, double> _pairWeights;
    double _totalPairWeight;

    /// Exact O(n^3) planar (projective) maximum-weight spanning tree over token sequence.
    std::vector<std::pair<size_t, size_t> > parsePlanarMST(
        const std::vector<std::string>& lowerTokens) const;
};

// -----------------------------------------------------------------------
// 5. LinkGrammarNL — Top-level facade owned lazily by Agent

struct NLProcessResult {
    Linkage     linkage;
    RelExFrame  relex;
    std::string realizedParaphrase;
    size_t      atomsIngested;
    double      elapsedMs;

    NLProcessResult() : atomsIngested(0), elapsedMs(0.0) {}
};

class LinkGrammarNL {
public:
    LinkGrammarNL();

    LinkDictionary&             dictionary() { return _dict; }
    const LinkDictionary&       dictionary() const { return _dict; }
    LinkGrammarParser&          parser()     { return _parser; }
    const LinkGrammarParser&    parser()     const { return _parser; }
    UnsupervisedGrammarLearner& learner()    { return _learner; }

    /// Full NL pipeline: Link Grammar parse -> RelEx/R2L -> optional AtomStore ingest -> SuReal.
    NLProcessResult process(const std::string& sentence,
                            AtomStore* storeToIngest = nullptr) const;

    /// Answer a parsed question (YES_NO or WH) against live AtomStore + ReasoningEngine.
    /// Returns empty string if no grounded answer could be derived.
    std::string answerQuestion(const RelExFrame& frame,
                               const AtomStore& store,
                               const ReasoningEngine& reasoning) const;

    /// Unsupervised grammar induction into the live LinkDictionary.
    GrammarInductionReport learnCorpus(const std::vector<std::string>& sentences,
                                       size_t minCount = 1);

private:
    LinkDictionary             _dict;
    LinkGrammarParser          _parser;
    UnsupervisedGrammarLearner _learner;
};

} // namespace cog0
