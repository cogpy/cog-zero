/*
 * src/LinkGrammarNL.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * Phase 22: Strict C++11 Zero-Dependency Link Grammar Parser, RelEx/R2L
 * Semantic Extractor, SuReal Surface Realizer, and Unsupervised MI +
 * Planar-MST Grammar Induction Learner.
 */

#include "cog0/LinkGrammarNL.h"
#include "cog0/MatulaPSystem.h"

#if __cplusplus >= 201703L
#  include "cog0/AtomStore.h"
#  include "cog0/ReasoningEngine.h"
#endif

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <limits>
#include <queue>
#include <set>
#include <sstream>

namespace cog0 {

namespace {

std::string toLowerStr(const std::string& s) {
    std::string out = s;
    for (size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string trimStr(const std::string& s) {
    size_t b = 0;
    while (b < s.size() && std::isspace(static_cast<unsigned char>(s[b]))) ++b;
    size_t e = s.size();
    while (e > b && std::isspace(static_cast<unsigned char>(s[e - 1]))) --e;
    return s.substr(b, e - b);
}

bool endsWithStr(const std::string& s, const std::string& suffix) {
    return s.size() >= suffix.size() &&
           s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

bool startsWithVowel(const std::string& s) {
    if (s.empty()) return false;
    char c = static_cast<char>(std::tolower(static_cast<unsigned char>(s[0])));
    return c == 'a' || c == 'e' || c == 'i' || c == 'o' || c == 'u';
}

std::string escapeAtomese(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        char c = s[i];
        if (c == '"' || c == '\\') out.push_back('\\');
        out.push_back(c);
    }
    return out;
}

std::string capitalizeFirst(std::string s) {
    if (!s.empty()) {
        s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    }
    return s;
}

bool isCopulaWord(const std::string& lw) {
    return lw == "is" || lw == "are" || lw == "was" || lw == "were" || lw == "am" || lw == "be";
}

bool isWhWord(const std::string& lw) {
    return lw == "what" || lw == "who" || lw == "where" || lw == "which" || lw == "why" || lw == "how";
}

// Extract uppercase head and lowercase subscript of a Link Grammar connector label
void splitConnectorLabel(const std::string& label, std::string& head, std::string& sub) {
    size_t i = 0;
    while (i < label.size() && std::isupper(static_cast<unsigned char>(label[i]))) {
        ++i;
    }
    head = label.substr(0, i);
    sub  = label.substr(i);
}

// Compute Matula-Goedel number of the spanning tree of a Linkage rooted at word 0
uint64_t computeLinkageMatula(size_t nWords, const std::vector<LinkArc>& links) {
    if (nWords <= 1) return 1ULL;
    std::vector<std::vector<size_t> > adj(nWords);
    for (size_t i = 0; i < links.size(); ++i) {
        if (links[i].leftWord < nWords && links[i].rightWord < nWords) {
            adj[links[i].leftWord].push_back(links[i].rightWord);
            adj[links[i].rightWord].push_back(links[i].leftWord);
        }
    }
    for (size_t i = 0; i < nWords; ++i) {
        std::sort(adj[i].begin(), adj[i].end());
    }

    std::vector<bool> visited(nWords, false);
    std::vector<std::vector<size_t> > children(nWords);
    std::queue<size_t> q;
    visited[0] = true;
    q.push(0);
    while (!q.empty()) {
        size_t u = q.front();
        q.pop();
        for (size_t j = 0; j < adj[u].size(); ++j) {
            size_t v = adj[u][j];
            if (!visited[v]) {
                visited[v] = true;
                children[u].push_back(v);
                q.push(v);
            }
        }
    }

    // Bottom-up Matula encoding using MatulaCore::nthPrime (safe 64-bit multiplication)
    std::vector<size_t> order;
    order.reserve(nWords);
    std::vector<size_t> st;
    st.push_back(0);
    while (!st.empty()) {
        size_t u = st.back();
        st.pop_back();
        order.push_back(u);
        for (size_t j = 0; j < children[u].size(); ++j) {
            st.push_back(children[u][j]);
        }
    }

    std::vector<uint64_t> matula(nWords, 1ULL);
    for (size_t idx = order.size(); idx-- > 0;) {
        size_t u = order[idx];
        uint64_t prod = 1ULL;
        for (size_t j = 0; j < children[u].size(); ++j) {
            uint64_t cm = matula[children[u][j]];
            // Cap prime index to keep Matula number fast & 64-bit overflow-safe
            uint32_t pIdx = (cm <= 2000ULL) ? static_cast<uint32_t>(cm) : static_cast<uint32_t>(1 + (cm % 1999ULL));
            uint64_t p = cog0::matula::MatulaCore::nthPrime(pIdx);
            if (p > 0ULL && prod <= (std::numeric_limits<uint64_t>::max() / p)) {
                prod *= p;
            } else {
                // Fold deterministically without overflow
                prod = (prod ^ (p * 0x9e3779b97f4a7c15ULL)) | 1ULL;
            }
        }
        matula[u] = prod;
    }
    return matula[0];
}

// -----------------------------------------------------------------------
// DP Memoization Key for exact O(n^3) Sleator-Temperley planar parser

struct SpanKey {
    uint16_t L;
    uint16_t R;
    uint16_t dL;
    uint8_t  lRem;
    uint16_t dR;
    uint8_t  rRem;
    uint8_t  canLinkLR;

    bool operator==(const SpanKey& o) const {
        return L == o.L && R == o.R && dL == o.dL && lRem == o.lRem &&
               dR == o.dR && rRem == o.rRem && canLinkLR == o.canLinkLR;
    }
};

struct SpanKeyHash {
    size_t operator()(const SpanKey& k) const {
        uint64_t h = (static_cast<uint64_t>(k.L) << 48)
                   ^ (static_cast<uint64_t>(k.R) << 36)
                   ^ (static_cast<uint64_t>(k.dL) << 24)
                   ^ (static_cast<uint64_t>(k.dR) << 12)
                   ^ (static_cast<uint64_t>(k.lRem) << 6)
                   ^ (static_cast<uint64_t>(k.rRem) << 1)
                   ^ static_cast<uint64_t>(k.canLinkLR);
        h ^= h >> 33;
        h *= 0xff51afd7ed558ccdULL;
        h ^= h >> 33;
        return static_cast<size_t>(h);
    }
};

enum class ChoiceKind : uint8_t {
    NONE     = 0,
    BASE_OK  = 1,
    LINK_LR  = 2,
    LINK_LW  = 3,
    LINK_WR  = 4,
    NULL_SKIP = 5
};

struct SpanChoice {
    float       cost;
    ChoiceKind  kind;
    uint16_t    w;
    uint16_t    dw;
    std::string arcLabel;
    SpanKey     sub1;
    SpanKey     sub2;

    SpanChoice() : cost(1e20f), kind(ChoiceKind::NONE), w(0), dw(0) {
        sub1 = SpanKey{0, 0, 0, 0, 0, 0, 0};
        sub2 = SpanKey{0, 0, 0, 0, 0, 0, 0};
    }
};

} // namespace

// -----------------------------------------------------------------------
// 1. Connector & Disjunct

Connector Connector::parse(const std::string& spec) {
    Connector c;
    std::string s = trimStr(spec);
    if (s.empty()) return c;

    if (s[0] == '@') {
        c.multi = true;
        s.erase(0, 1);
    }
    if (!s.empty() && (s[s.size() - 1] == '+' || s[s.size() - 1] == '-')) {
        c.dir = (s[s.size() - 1] == '+') ? LinkDir::RIGHT : LinkDir::LEFT;
        s.erase(s.size() - 1, 1);
    }
    c.label = s;
    return c;
}

std::string Connector::toString() const {
    std::string out;
    if (multi) out.push_back('@');
    out += label;
    out.push_back(dir == LinkDir::RIGHT ? '+' : '-');
    return out;
}

bool Connector::matches(const Connector& leftConn, const Connector& rightConn) {
    if (leftConn.dir != LinkDir::RIGHT || rightConn.dir != LinkDir::LEFT) return false;
    if (leftConn.label.empty() || rightConn.label.empty()) return false;

    std::string h1, s1, h2, s2;
    splitConnectorLabel(leftConn.label, h1, s1);
    splitConnectorLabel(rightConn.label, h2, s2);
    if (h1 != h2 || h1.empty()) return false;

    // Exact Link Grammar subscript prefix/wildcard rule
    const size_t minSub = std::min(s1.size(), s2.size());
    for (size_t i = 0; i < minSub; ++i) {
        if (s1[i] == '*' || s2[i] == '*') continue;
        if (s1[i] != s2[i]) return false;
    }
    return true;
}

std::string Connector::matchLabel(const Connector& leftConn, const Connector& rightConn) {
    std::string h1, s1, h2, s2;
    splitConnectorLabel(leftConn.label, h1, s1);
    splitConnectorLabel(rightConn.label, h2, s2);
    std::string sub = (s1.size() >= s2.size()) ? s1 : s2;
    for (size_t i = 0; i < sub.size(); ++i) {
        if (sub[i] == '*') {
            if (i < s1.size() && s1[i] != '*') sub[i] = s1[i];
            else if (i < s2.size() && s2[i] != '*') sub[i] = s2[i];
        }
    }
    return h1 + sub;
}

std::string Disjunct::toString() const {
    std::ostringstream oss;
    for (size_t i = left.size(); i-- > 0;) {
        if (i + 1 < left.size()) oss << " & ";
        oss << left[i].toString();
    }
    if (!left.empty() && !right.empty()) oss << " & ";
    for (size_t i = 0; i < right.size(); ++i) {
        if (i > 0) oss << " & ";
        oss << right[i].toString();
    }
    if (left.empty() && right.empty()) oss << "()";
    return oss.str();
}

// -----------------------------------------------------------------------
// Linkage planarity verifier & ASCII arc diagram renderer

bool Linkage::verifyPlanarity() const {
    const size_t n = words.size();
    for (size_t i = 0; i < links.size(); ++i) {
        if (links[i].leftWord >= links[i].rightWord || links[i].rightWord >= n) {
            return false;
        }
        for (size_t j = i + 1; j < links.size(); ++j) {
            size_t a = links[i].leftWord;
            size_t b = links[i].rightWord;
            size_t c = links[j].leftWord;
            size_t d = links[j].rightWord;
            // Crossing iff (a < c < b < d) or (c < a < d < b)
            if ((a < c && c < b && b < d) || (c < a && a < d && d < b)) {
                return false;
            }
        }
    }
    return true;
}

std::string Linkage::renderDiagram() const {
    if (words.empty()) return "";

    // Compute horizontal column centers for each word
    std::vector<size_t> colStart(words.size(), 0);
    std::vector<size_t> colMid(words.size(), 0);
    size_t cursor = 0;
    for (size_t i = 0; i < words.size(); ++i) {
        colStart[i] = cursor;
        size_t wlen = std::max<size_t>(words[i].size(), 3);
        colMid[i]   = cursor + wlen / 2;
        cursor += wlen + 3;
    }
    const size_t width = cursor + 2;

    // Sort arcs by span length ascending so shorter arcs sit on lower rows
    std::vector<LinkArc> sorted = links;
    std::sort(sorted.begin(), sorted.end(), [](const LinkArc& a, const LinkArc& b) {
        size_t sa = a.rightWord - a.leftWord;
        size_t sb = b.rightWord - b.leftWord;
        if (sa != sb) return sa < sb;
        return a.leftWord < b.leftWord;
    });

    // Assign each arc to the lowest non-overlapping row
    std::vector<size_t> arcRow(sorted.size(), 0);
    size_t maxRow = 0;
    for (size_t i = 0; i < sorted.size(); ++i) {
        size_t r = 0;
        while (true) {
            bool conflict = false;
            for (size_t j = 0; j < i; ++j) {
                if (arcRow[j] != r) continue;
                size_t l1 = colMid[sorted[i].leftWord];
                size_t r1 = colMid[sorted[i].rightWord];
                size_t l2 = colMid[sorted[j].leftWord];
                size_t r2 = colMid[sorted[j].rightWord];
                if (!(r1 < l2 || r2 < l1)) {
                    conflict = true;
                    break;
                }
            }
            if (!conflict) break;
            ++r;
        }
        arcRow[i] = r;
        if (r > maxRow) maxRow = r;
    }

    const size_t numRows = sorted.empty() ? 0 : (maxRow + 1);
    std::vector<std::string> canvas(numRows, std::string(width, ' '));

    // Draw vertical stems first, then horizontal bars & labels
    for (size_t i = 0; i < sorted.size(); ++i) {
        size_t r  = arcRow[i];
        size_t x1 = colMid[sorted[i].leftWord];
        size_t x2 = colMid[sorted[i].rightWord];
        for (size_t below = 0; below < r; ++below) {
            if (canvas[below][x1] == ' ') canvas[below][x1] = '|';
            if (canvas[below][x2] == ' ') canvas[below][x2] = '|';
        }
    }
    for (size_t i = 0; i < sorted.size(); ++i) {
        size_t r  = arcRow[i];
        size_t x1 = colMid[sorted[i].leftWord];
        size_t x2 = colMid[sorted[i].rightWord];
        canvas[r][x1] = '+';
        canvas[r][x2] = '+';
        for (size_t x = x1 + 1; x < x2; ++x) canvas[r][x] = '-';
        const std::string& lbl = sorted[i].label;
        if (x2 > x1 + 1 && lbl.size() <= (x2 - x1 - 1)) {
            size_t lx = x1 + 1 + ((x2 - x1 - 1) - lbl.size()) / 2;
            for (size_t k = 0; k < lbl.size(); ++k) {
                canvas[r][lx + k] = lbl[k];
            }
        }
    }

    std::ostringstream oss;
    for (size_t r = numRows; r-- > 0;) {
        std::string line = canvas[r];
        while (!line.empty() && line[line.size() - 1] == ' ') line.erase(line.size() - 1, 1);
        oss << line << "\n";
    }
    std::string wordLine(width, ' ');
    for (size_t i = 0; i < words.size(); ++i) {
        for (size_t k = 0; k < words[i].size(); ++k) {
            wordLine[colStart[i] + k] = words[i][k];
        }
    }
    while (!wordLine.empty() && wordLine[wordLine.size() - 1] == ' ') {
        wordLine.erase(wordLine.size() - 1, 1);
    }
    oss << wordLine << "\n";
    return oss.str();
}

// -----------------------------------------------------------------------
// LinkDictionary

LinkDictionary::LinkDictionary() {
    installSeedEnglishDictionary();
}

void LinkDictionary::addDisjunct(const std::string& lowerWord, const Disjunct& d) {
    std::vector<Disjunct>& vec = _entries[lowerWord];
    std::string sig = d.toString() + "|" + d.posTag;
    for (size_t i = 0; i < vec.size(); ++i) {
        if (vec[i].toString() + "|" + vec[i].posTag == sig) {
            if (d.cost < vec[i].cost) vec[i].cost = d.cost;
            return;
        }
    }
    vec.push_back(d);
}

void LinkDictionary::addWordFormula(const std::string& lowerWord,
                                    const std::vector<std::string>& leftSpecs,
                                    const std::vector<std::string>& rightSpecs,
                                    float cost,
                                    const std::string& posTag) {
    Disjunct d;
    d.cost = cost;
    d.posTag = posTag;
    for (size_t i = 0; i < leftSpecs.size(); ++i) {
        d.left.push_back(Connector::parse(leftSpecs[i]));
    }
    for (size_t i = 0; i < rightSpecs.size(); ++i) {
        d.right.push_back(Connector::parse(rightSpecs[i]));
    }
    addDisjunct(lowerWord, d);
}

bool LinkDictionary::hasExactWord(const std::string& lowerWord) const {
    return _entries.find(lowerWord) != _entries.end();
}

void LinkDictionary::installSeedEnglishDictionary() {
    // Helper to install full noun disjunct bundle (singular/plural/unmarked)
    auto addNounSet = [&](const std::string& w, const std::string& sSub, float baseCost) {
        const std::string S = "S" + sSub + "+";
        const std::string SI = "SI" + sSub + "-";
        const std::string O = "O" + sSub + "-";
        const std::string Os = "Os" + sSub + "-";
        const std::string D = "D" + sSub + "-";
        // Bare noun roles: subject, object, copula complement, prep object, inverted subj, compound mod
        addWordFormula(w, {}, {S}, baseCost + 0.05f, "N");
        addWordFormula(w, {D}, {S}, baseCost, "N");
        addWordFormula(w, {"A-"}, {S}, baseCost + 0.02f, "N");
        addWordFormula(w, {"A-", D}, {S}, baseCost, "N");
        addWordFormula(w, {"AN-"}, {S}, baseCost + 0.05f, "N");
        addWordFormula(w, {D}, {"Mp+", S}, baseCost + 0.05f, "N");
        addWordFormula(w, {}, {"Mp+", S}, baseCost + 0.08f, "N");

        // Object / copula-complement / prep-object roles (with optional Det, Adj, PP)
        const std::string objRoles[4] = {O, Os, "J-", SI};
        for (int r = 0; r < 4; ++r) {
            const std::string& role = objRoles[r];
            addWordFormula(w, {role}, {}, baseCost + 0.05f, "N");
            addWordFormula(w, {D, role}, {}, baseCost, "N");
            addWordFormula(w, {"A-", role}, {}, baseCost + 0.02f, "N");
            addWordFormula(w, {"A-", D, role}, {}, baseCost, "N");
            addWordFormula(w, {"AN-", role}, {}, baseCost + 0.04f, "N");
            addWordFormula(w, {"AN-", D, role}, {}, baseCost + 0.03f, "N");
            addWordFormula(w, {role}, {"Mp+"}, baseCost + 0.08f, "N");
            addWordFormula(w, {D, role}, {"Mp+"}, baseCost + 0.04f, "N");
            addWordFormula(w, {"A-", D, role}, {"Mp+"}, baseCost + 0.04f, "N");
        }
        // Noun-noun compound modifier (e.g. "solar flare", "quantum computer")
        addWordFormula(w, {}, {"AN+"}, baseCost + 0.15f, "N");
    };

    // Helper for transitive / intransitive verbs
    auto addVerbSet = [&](const std::string& w, const std::string& sSub, bool isBase, float baseCost) {
        const std::string Sm = "S" + sSub + "-";
        // Declarative finite verb (connected to LEFT-WALL via Wd-)
        addWordFormula(w, {Sm, "Wd-"}, {"O+"}, baseCost, "V");
        addWordFormula(w, {"E-", Sm, "Wd-"}, {"O+"}, baseCost + 0.02f, "V");
        addWordFormula(w, {Sm, "Wd-"}, {"O+", "MVp+"}, baseCost + 0.02f, "V");
        addWordFormula(w, {Sm, "Wd-"}, {"O+", "MV+"}, baseCost + 0.03f, "V");
        addWordFormula(w, {Sm, "Wd-"}, {}, baseCost + 0.08f, "V");
        addWordFormula(w, {"E-", Sm, "Wd-"}, {}, baseCost + 0.08f, "V");
        addWordFormula(w, {Sm, "Wd-"}, {"MVp+"}, baseCost + 0.04f, "V");
        addWordFormula(w, {Sm, "Wd-"}, {"MV+"}, baseCost + 0.05f, "V");
        // Wh-subject question verb ("who chases the fox?")
        addWordFormula(w, {"S-"}, {"O+"}, baseCost + 0.05f, "V");
        addWordFormula(w, {"S-"}, {"O+", "MVp+"}, baseCost + 0.06f, "V");
        addWordFormula(w, {"S-"}, {}, baseCost + 0.10f, "V");
        addWordFormula(w, {"S-"}, {"MVp+"}, baseCost + 0.08f, "V");
        // Infinitive / post-auxiliary ("does the dog chase the fox?")
        if (isBase) {
            addWordFormula(w, {"I-"}, {"O+"}, baseCost, "V");
            addWordFormula(w, {"I-"}, {"O+", "MVp+"}, baseCost + 0.02f, "V");
            addWordFormula(w, {"I-"}, {}, baseCost + 0.06f, "V");
            addWordFormula(w, {"I-"}, {"MVp+"}, baseCost + 0.04f, "V");
            // Imperative ("scan sector")
            addWordFormula(w, {"Wd-"}, {"O+"}, baseCost + 0.12f, "V");
            addWordFormula(w, {"Wd-"}, {"O+", "MVp+"}, baseCost + 0.14f, "V");
        }
    };

    // Determiners
    const char* detS[] = {"a", "an", "this", "that", "every", "each", "one"};
    for (size_t i = 0; i < sizeof(detS) / sizeof(detS[0]); ++i) {
        addWordFormula(detS[i], {}, {"Ds+"}, 0.0f, "D");
    }
    const char* detAny[] = {"the", "my", "our", "your", "his", "her", "its", "their", "some", "no", "all", "many", "these", "those"};
    for (size_t i = 0; i < sizeof(detAny) / sizeof(detAny[0]); ++i) {
        addWordFormula(detAny[i], {}, {"D+"}, 0.0f, "D");
    }

    // Copula verbs ("is", "are", "was", "were", "am")
    const char* copS[] = {"is", "was", "am"};
    for (size_t i = 0; i < sizeof(copS) / sizeof(copS[0]); ++i) {
        const std::string w = copS[i];
        // Declarative: X is a Y / X is mortal / X is in Y
        addWordFormula(w, {"Ss-", "Wd-"}, {"Os+"}, 0.0f, "V");
        addWordFormula(w, {"Ss-", "Wd-"}, {"Pa+"}, 0.0f, "V");
        addWordFormula(w, {"Ss-", "Wd-"}, {"MVp+"}, 0.02f, "V");
        addWordFormula(w, {"Ss-", "Wd-"}, {"Os+", "MVp+"}, 0.03f, "V");
        // Yes/No inverted question: "is Socrates a mortal?" / "is Socrates mortal?"
        addWordFormula(w, {"Wq-"}, {"SIs+", "Os+"}, 0.0f, "V");
        addWordFormula(w, {"Wq-"}, {"SIs+", "Pa+"}, 0.0f, "V");
        addWordFormula(w, {"Wq-"}, {"SIs+", "MVp+"}, 0.02f, "V");
        // Wh-question: "what is Socrates?"
        addWordFormula(w, {"B-"}, {"Os+"}, 0.0f, "V");
        addWordFormula(w, {"S-"}, {"Os+"}, 0.03f, "V");
        addWordFormula(w, {"S-"}, {"Pa+"}, 0.03f, "V");
    }
    const char* copP[] = {"are", "were"};
    for (size_t i = 0; i < sizeof(copP) / sizeof(copP[0]); ++i) {
        const std::string w = copP[i];
        addWordFormula(w, {"Sp-", "Wd-"}, {"Op+"}, 0.0f, "V");
        addWordFormula(w, {"Sp-", "Wd-"}, {"Os+"}, 0.05f, "V");
        addWordFormula(w, {"Sp-", "Wd-"}, {"Pa+"}, 0.0f, "V");
        addWordFormula(w, {"Sp-", "Wd-"}, {"MVp+"}, 0.02f, "V");
        addWordFormula(w, {"Wq-"}, {"SIp+", "Op+"}, 0.0f, "V");
        addWordFormula(w, {"Wq-"}, {"SIp+", "Pa+"}, 0.0f, "V");
        addWordFormula(w, {"B-"}, {"O+"}, 0.0f, "V");
    }

    // Auxiliaries & Modals ("does", "do", "did", "can", "will", "should", "could")
    const char* auxWords[] = {"does", "do", "did", "can", "will", "should", "could", "would", "may"};
    for (size_t i = 0; i < sizeof(auxWords) / sizeof(auxWords[0]); ++i) {
        const std::string w = auxWords[i];
        // Inverted Yes/No question: "does the dog chase the fox?"
        addWordFormula(w, {"Wq-"}, {"SI+", "I+"}, 0.0f, "AUX");
        // Declarative modal: "the rover can scan Mars"
        addWordFormula(w, {"S-", "Wd-"}, {"I+"}, 0.0f, "AUX");
    }

    // Wh-words ("who", "what", "where", "which")
    const char* whList[] = {"what", "who", "where", "which"};
    for (size_t i = 0; i < sizeof(whList) / sizeof(whList[0]); ++i) {
        const std::string w = whList[i];
        // "what is Socrates?" -> Wq- & B+
        addWordFormula(w, {"Wq-"}, {"B+"}, 0.0f, "WH");
        // "who chases the fox?" -> Wq- & S+
        addWordFormula(w, {"Wq-"}, {"S+"}, 0.0f, "WH");
    }

    // Prepositions
    const char* preps[] = {
        "in", "on", "to", "from", "with", "of", "under", "over",
        "near", "by", "about", "for", "at", "into", "through", "across", "beyond"
    };
    for (size_t i = 0; i < sizeof(preps) / sizeof(preps[0]); ++i) {
        addWordFormula(preps[i], {"MVp-"}, {"J+"}, 0.0f, "P");
        addWordFormula(preps[i], {"Mp-"},  {"J+"}, 0.20f, "P");
    }

    // Adverbs
    const char* advs[] = {
        "quickly", "slowly", "always", "never", "safely", "deeply",
        "quietly", "rapidly", "carefully", "calmly", "brightly", "well", "now", "here"
    };
    for (size_t i = 0; i < sizeof(advs) / sizeof(advs[0]); ++i) {
        addWordFormula(advs[i], {}, {"E+"}, 0.0f, "E");
        addWordFormula(advs[i], {"MV-"}, {}, 0.02f, "E");
    }

    // Common Adjectives
    const char* adjs[] = {
        "mortal", "immortal", "red", "blue", "green", "fast", "slow", "clever", "smart",
        "small", "large", "big", "swift", "nocturnal", "active", "online", "nominal",
        "critical", "safe", "quantum", "neural", "symbolic", "human", "ancient", "modern",
        "warm", "cold", "bright", "dark", "curious", "calm", "happy", "autonomous", "valid"
    };
    for (size_t i = 0; i < sizeof(adjs) / sizeof(adjs[0]); ++i) {
        addWordFormula(adjs[i], {}, {"A+"}, 0.0f, "A");
        addWordFormula(adjs[i], {"Pa-"}, {}, 0.0f, "A");
    }

    // Common Verbs (base + 3sg + past)
    const char* baseVerbs[] = {
        "chase", "see", "know", "learn", "prove", "activate", "drive", "control",
        "detect", "love", "like", "create", "read", "eat", "have", "inherit", "resemble",
        "scan", "explore", "build", "parse", "understand", "remember", "teach", "find",
        "run", "sleep", "fly", "work", "exist", "glow", "sit", "move", "think", "speak"
    };
    for (size_t i = 0; i < sizeof(baseVerbs) / sizeof(baseVerbs[0]); ++i) {
        addVerbSet(baseVerbs[i], "p", true, 0.0f);
        // Also allow singular agreement when preceded by I/you
        addVerbSet(baseVerbs[i], "", true, 0.06f);
    }
    const char* sgVerbs[] = {
        "chases", "sees", "knows", "learns", "proves", "activates", "drives", "controls",
        "detects", "loves", "likes", "creates", "reads", "eats", "has", "inherits", "resembles",
        "scans", "explores", "builds", "parses", "understands", "remembers", "teaches", "finds",
        "runs", "sleeps", "flies", "works", "exists", "glows", "sits", "moves", "thinks", "speaks",
        "chased", "saw", "knew", "learned", "proved", "activated", "drove", "controlled",
        "detected", "loved", "liked", "created", "ate", "had", "sat", "ran", "flew", "built", "found"
    };
    for (size_t i = 0; i < sizeof(sgVerbs) / sizeof(sgVerbs[0]); ++i) {
        addVerbSet(sgVerbs[i], "s", false, 0.0f);
        addVerbSet(sgVerbs[i], "", false, 0.04f);
    }

    // Common Pronouns
    const char* pronS[] = {"i", "he", "she", "it"};
    for (size_t i = 0; i < sizeof(pronS) / sizeof(pronS[0]); ++i) {
        addWordFormula(pronS[i], {}, {"S+"}, 0.0f, "N");
        addWordFormula(pronS[i], {"SI-"}, {}, 0.0f, "N");
    }
    const char* pronP[] = {"we", "they", "you"};
    for (size_t i = 0; i < sizeof(pronP) / sizeof(pronP[0]); ++i) {
        addWordFormula(pronP[i], {}, {"Sp+"}, 0.0f, "N");
        addWordFormula(pronP[i], {"O-"}, {}, 0.0f, "N");
        addWordFormula(pronP[i], {"SIp-"}, {}, 0.0f, "N");
    }
    const char* pronObj[] = {"me", "him", "her", "us", "them"};
    for (size_t i = 0; i < sizeof(pronObj) / sizeof(pronObj[0]); ++i) {
        addWordFormula(pronObj[i], {"O-"}, {}, 0.0f, "N");
        addWordFormula(pronObj[i], {"J-"}, {}, 0.0f, "N");
    }

    // Seed common nouns (open-class guesser handles any unseen noun/proper-noun too!)
    const char* commonNouns[] = {
        "human", "mortal", "animal", "mammal", "dog", "cat", "fox", "mouse", "bird",
        "falcon", "rabbit", "mat", "garden", "forest", "rover", "reactor", "shield",
        "sensor", "agent", "concept", "graph", "tree", "planet", "star", "world",
        "knowledge", "rule", "grammar", "sentence", "language", "system", "robot", "sector"
    };
    for (size_t i = 0; i < sizeof(commonNouns) / sizeof(commonNouns[0]); ++i) {
        addNounSet(commonNouns[i], "s", 0.0f);
    }
}

std::vector<Disjunct> LinkDictionary::guessOpenClassDisjuncts(const std::string& rawWord,
                                                              const std::string& lowerWord,
                                                              size_t /*wordIndex*/) const {
    std::vector<Disjunct> out;
    auto pushF = [&](const std::vector<std::string>& l,
                     const std::vector<std::string>& r,
                     float cost,
                     const std::string& pos) {
        Disjunct d;
        d.cost = cost;
        d.posTag = pos;
        for (size_t i = 0; i < l.size(); ++i) d.left.push_back(Connector::parse(l[i]));
        for (size_t i = 0; i < r.size(); ++i) d.right.push_back(Connector::parse(r[i]));
        out.push_back(d);
    };

    const bool capitalized = !rawWord.empty() && std::isupper(static_cast<unsigned char>(rawWord[0]));
    const bool pluralLike  = (lowerWord.size() > 3 && endsWithStr(lowerWord, "s") && !endsWithStr(lowerWord, "ss") && !capitalized);
    const std::string sub  = pluralLike ? "p" : "s";
    const float nounCost   = capitalized ? 0.05f : 0.12f;

    // 1. Open-class Noun (proper noun, technical term, entity)
    const std::string S  = "S" + sub + "+";
    const std::string SI = "SI" + sub + "-";
    const std::string O  = "O" + sub + "-";
    const std::string Os = "Os" + sub + "-";
    const std::string D  = "D" + sub + "-";

    pushF({}, {S}, nounCost, "N");
    pushF({D}, {S}, nounCost, "N");
    pushF({"A-"}, {S}, nounCost + 0.02f, "N");
    pushF({"A-", D}, {S}, nounCost, "N");
    pushF({"AN-"}, {S}, nounCost + 0.04f, "N");
    pushF({D}, {"Mp+", S}, nounCost + 0.05f, "N");
    pushF({}, {"Mp+", S}, nounCost + 0.08f, "N");

    const std::string roles[4] = {O, Os, "J-", SI};
    for (int r = 0; r < 4; ++r) {
        pushF({roles[r]}, {}, nounCost, "N");
        pushF({D, roles[r]}, {}, nounCost, "N");
        pushF({"A-", roles[r]}, {}, nounCost + 0.02f, "N");
        pushF({"A-", D, roles[r]}, {}, nounCost, "N");
        pushF({"AN-", roles[r]}, {}, nounCost + 0.04f, "N");
        pushF({"AN-", D, roles[r]}, {}, nounCost + 0.03f, "N");
        pushF({roles[r]}, {"Mp+"}, nounCost + 0.06f, "N");
        pushF({D, roles[r]}, {"Mp+"}, nounCost + 0.04f, "N");
    }
    pushF({}, {"AN+"}, nounCost + 0.18f, "N");

    // 2. Morphological Adverb (-ly)
    if (lowerWord.size() > 4 && endsWithStr(lowerWord, "ly")) {
        pushF({}, {"E+"}, 0.08f, "E");
        pushF({"MV-"}, {}, 0.10f, "E");
    }

    // 3. Morphological Adjective (-al, -ic, -ive, -ous, -ful, -able, -ary) or general pre-nom adj
    const bool adjMorph = endsWithStr(lowerWord, "al") || endsWithStr(lowerWord, "ic") ||
                          endsWithStr(lowerWord, "ive") || endsWithStr(lowerWord, "ous") ||
                          endsWithStr(lowerWord, "ful") || endsWithStr(lowerWord, "able") ||
                          endsWithStr(lowerWord, "less") || endsWithStr(lowerWord, "ish");
    const float adjCost = adjMorph ? 0.10f : 0.30f;
    pushF({}, {"A+"}, adjCost, "A");
    pushF({"Pa-"}, {}, adjCost, "A");

    // 4. Open-class Verb guesser (for unseen verbs like "teleports", "optimizes", "compiled")
    const bool verbMorph = endsWithStr(lowerWord, "ed") || endsWithStr(lowerWord, "es") ||
                           endsWithStr(lowerWord, "ize") || endsWithStr(lowerWord, "izes") ||
                           endsWithStr(lowerWord, "ate") || endsWithStr(lowerWord, "ates");
    const float verbCost = verbMorph ? 0.14f : 0.35f;
    pushF({"S-", "Wd-"}, {"O+"}, verbCost, "V");
    pushF({"S-", "Wd-"}, {"O+", "MVp+"}, verbCost + 0.02f, "V");
    pushF({"S-", "Wd-"}, {}, verbCost + 0.06f, "V");
    pushF({"S-", "Wd-"}, {"MVp+"}, verbCost + 0.04f, "V");
    pushF({"I-"}, {"O+"}, verbCost + 0.04f, "V");
    pushF({"I-"}, {}, verbCost + 0.08f, "V");

    return out;
}

std::vector<Disjunct> LinkDictionary::lookup(const std::string& rawWord,
                                             size_t wordIndex,
                                             bool isQuestion) const {
    if (wordIndex == 0 && rawWord == "LEFT-WALL") {
        std::vector<Disjunct> wall;
        Disjunct dDecl;
        dDecl.posTag = "WALL";
        dDecl.right.push_back(Connector::parse("Wd+"));
        dDecl.cost = isQuestion ? 0.50f : 0.0f;
        wall.push_back(dDecl);

        Disjunct dQ;
        dQ.posTag = "WALL";
        dQ.right.push_back(Connector::parse("Wq+"));
        dQ.cost = isQuestion ? 0.0f : 0.40f;
        wall.push_back(dQ);
        return wall;
    }

    const std::string lw = toLowerStr(rawWord);
    std::unordered_map<std::string, std::vector<Disjunct> >::const_iterator it = _entries.find(lw);
    if (it != _entries.end()) {
        std::vector<Disjunct> res = it->second;
        // If capitalized mid-sentence or proper noun, also allow proper-noun roles
        if (!rawWord.empty() && std::isupper(static_cast<unsigned char>(rawWord[0]))) {
            std::vector<Disjunct> guessed = guessOpenClassDisjuncts(rawWord, lw, wordIndex);
            for (size_t i = 0; i < guessed.size(); ++i) {
                if (guessed[i].posTag == "N") {
                    guessed[i].cost += 0.25f;
                    res.push_back(guessed[i]);
                }
            }
        }
        return res;
    }
    return guessOpenClassDisjuncts(rawWord, lw, wordIndex);
}

// -----------------------------------------------------------------------
// LinkGrammarParser — exact O(n^3) Sleator-Temperley Planar Chart Parser

LinkGrammarParser::LinkGrammarParser(const LinkDictionary* dict) : _dict(dict) {}

std::vector<std::string> LinkGrammarParser::tokenize(const std::string& sentence, bool& isQuestion) {
    isQuestion = (sentence.find('?') != std::string::npos);
    std::vector<std::string> tokens;
    tokens.push_back("LEFT-WALL");

    std::string cur;
    for (size_t i = 0; i < sentence.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(sentence[i]);
        if (std::isalnum(c) || c == '_' || c == '-' || c == '\'') {
            cur.push_back(static_cast<char>(c));
        } else {
            if (!cur.empty()) {
                // Trim stray outer hyphens/apostrophes
                while (!cur.empty() && (cur[0] == '-' || cur[0] == '\'')) cur.erase(0, 1);
                while (!cur.empty() && (cur[cur.size() - 1] == '-' || cur[cur.size() - 1] == '\'')) {
                    cur.erase(cur.size() - 1, 1);
                }
                if (!cur.empty()) tokens.push_back(cur);
                cur.clear();
            }
        }
    }
    if (!cur.empty()) {
        while (!cur.empty() && (cur[0] == '-' || cur[0] == '\'')) cur.erase(0, 1);
        while (!cur.empty() && (cur[cur.size() - 1] == '-' || cur[cur.size() - 1] == '\'')) {
            cur.erase(cur.size() - 1, 1);
        }
        if (!cur.empty()) tokens.push_back(cur);
    }
    return tokens;
}

Linkage LinkGrammarParser::parse(const std::string& sentence) const {
    Linkage result;
    if (!_dict) return result;

    bool isQuestion = false;
    result.words = tokenize(sentence, isQuestion);
    const size_t N = result.words.size();
    result.lowerWords.resize(N);
    for (size_t i = 0; i < N; ++i) {
        result.lowerWords[i] = toLowerStr(result.words[i]);
    }
    if (N <= 1) {
        result.complete = true;
        result.matulaCode = 1ULL;
        return result;
    }

    // Sentinel word at index N (empty disjunct) so the whole sentence is interval [0, N]
    std::vector<std::vector<Disjunct> > dictTable(N + 1);
    for (size_t i = 0; i < N; ++i) {
        dictTable[i] = _dict->lookup(result.words[i], i, isQuestion);
    }
    Disjunct sentinel;
    sentinel.posTag = "SENTINEL";
    dictTable[N].push_back(sentinel);

    // Exact memoized planar interval DP solver (first try allowNull=false; if unparseable, allowNull=true)
    const float kInf = 1e18f;
    const float kNullPenalty = 50.0f;

    struct Solver {
        const std::vector<std::vector<Disjunct> >& table;
        bool allowNull;
        std::unordered_map<SpanKey, SpanChoice, SpanKeyHash> memo;

        Solver(const std::vector<std::vector<Disjunct> >& t, bool allowN)
            : table(t), allowNull(allowN) {}

        SpanChoice solve(const SpanKey& key) {
            std::unordered_map<SpanKey, SpanChoice, SpanKeyHash>::const_iterator it = memo.find(key);
            if (it != memo.end()) return it->second;

            SpanChoice best;
            best.cost = 1e18f;

            // Base case: adjacent indices
            if (key.L + 1 == key.R) {
                if (key.lRem == 0 && key.rRem == 0) {
                    best.cost = 0.0f;
                    best.kind = ChoiceKind::BASE_OK;
                }
                memo[key] = best;
                return best;
            }

            const Disjunct& dispL = table[key.L][key.dL];
            const Disjunct& dispR = table[key.R][key.dR];

            if (key.lRem > 0) {
                const Connector& cL = dispL.right[key.lRem - 1];

                // Subcase 1a: direct link L <-> R (if permitted & compatible)
                if (key.canLinkLR && key.rRem > 0) {
                    const Connector& cR = dispR.left[key.rRem - 1];
                    if (Connector::matches(cL, cR)) {
                        SpanKey nxt = {key.L, key.R, key.dL, static_cast<uint8_t>(key.lRem - 1),
                                       key.dR, static_cast<uint8_t>(key.rRem - 1), 0};
                        SpanChoice sub = solve(nxt);
                        float lenPen = 0.04f * static_cast<float>(key.R - key.L - 1);
                        float cand = sub.cost + lenPen;
                        if (cand < best.cost) {
                            best.cost     = cand;
                            best.kind     = ChoiceKind::LINK_LR;
                            best.arcLabel = Connector::matchLabel(cL, cR);
                            best.sub1     = nxt;
                        }
                    }
                }

                // Subcase 1b: L's farthest remaining right connector links to w in (L, R)
                for (uint16_t w = static_cast<uint16_t>(key.L + 1); w < key.R; ++w) {
                    const std::vector<Disjunct>& dwList = table[w];
                    for (uint16_t dw = 0; dw < static_cast<uint16_t>(dwList.size()); ++dw) {
                        const Disjunct& candD = dwList[dw];
                        if (candD.left.empty()) continue;
                        const Connector& cW = candD.left[candD.left.size() - 1];
                        if (!Connector::matches(cL, cW)) continue;

                        SpanKey leftKey = {key.L, w, key.dL, static_cast<uint8_t>(key.lRem - 1),
                                           dw, static_cast<uint8_t>(candD.left.size() - 1), 0};
                        SpanChoice s1 = solve(leftKey);
                        if (s1.cost >= 1e17f) continue;

                        SpanKey rightKey = {w, key.R, dw, static_cast<uint8_t>(candD.right.size()),
                                            key.dR, key.rRem, 1};
                        SpanChoice s2 = solve(rightKey);
                        if (s2.cost >= 1e17f) continue;

                        float lenPen = 0.04f * static_cast<float>(w - key.L - 1);
                        float total  = candD.cost + lenPen + s1.cost + s2.cost;
                        if (total < best.cost) {
                            best.cost     = total;
                            best.kind     = ChoiceKind::LINK_LW;
                            best.w        = w;
                            best.dw       = dw;
                            best.arcLabel = Connector::matchLabel(cL, cW);
                            best.sub1     = leftKey;
                            best.sub2     = rightKey;
                        }
                    }
                }
            } else if (key.rRem > 0) {
                // Case 2: L has 0 remaining connectors; R's farthest remaining left links to w in (L, R)
                const Connector& cR = dispR.left[key.rRem - 1];
                for (uint16_t w = static_cast<uint16_t>(key.L + 1); w < key.R; ++w) {
                    const std::vector<Disjunct>& dwList = table[w];
                    for (uint16_t dw = 0; dw < static_cast<uint16_t>(dwList.size()); ++dw) {
                        const Disjunct& candD = dwList[dw];
                        if (candD.right.empty()) continue;
                        const Connector& cW = candD.right[candD.right.size() - 1];
                        if (!Connector::matches(cW, cR)) continue;

                        SpanKey leftKey = {key.L, w, key.dL, 0,
                                           dw, static_cast<uint8_t>(candD.left.size()), 0};
                        SpanChoice s1 = solve(leftKey);
                        if (s1.cost >= 1e17f) continue;

                        SpanKey rightKey = {w, key.R, dw, static_cast<uint8_t>(candD.right.size() - 1),
                                            key.dR, static_cast<uint8_t>(key.rRem - 1), 0};
                        SpanChoice s2 = solve(rightKey);
                        if (s2.cost >= 1e17f) continue;

                        float lenPen = 0.04f * static_cast<float>(key.R - w - 1);
                        float total  = candD.cost + lenPen + s1.cost + s2.cost;
                        if (total < best.cost) {
                            best.cost     = total;
                            best.kind     = ChoiceKind::LINK_WR;
                            best.w        = w;
                            best.dw       = dw;
                            best.arcLabel = Connector::matchLabel(cW, cR);
                            best.sub1     = leftKey;
                            best.sub2     = rightKey;
                        }
                    }
                }
            }

            // Partial-parse null-link fallback ONLY if enabled on 2nd pass
            if (allowNull && best.cost >= 1e17f) {
                uint16_t w = static_cast<uint16_t>(key.L + 1);
                SpanKey nxt = {w, key.R, 0, 0, key.dR, key.rRem, 0};
                if (key.lRem == 0) {
                    SpanChoice s = solve(nxt);
                    if (s.cost + 50.0f < best.cost) {
                        best.cost = s.cost + 50.0f;
                        best.kind = ChoiceKind::NULL_SKIP;
                        best.w    = w;
                        best.sub1 = nxt;
                    }
                }
            }

            memo[key] = best;
            return best;
        }

        void reconstruct(const SpanKey& key,
                         std::vector<Disjunct>& chosen,
                         std::vector<LinkArc>& arcs,
                         size_t& nulls) {
            std::unordered_map<SpanKey, SpanChoice, SpanKeyHash>::const_iterator it = memo.find(key);
            if (it == memo.end()) return;
            const SpanChoice& ch = it->second;
            switch (ch.kind) {
                case ChoiceKind::BASE_OK:
                case ChoiceKind::NONE:
                    return;
                case ChoiceKind::LINK_LR:
                    arcs.push_back(LinkArc(key.L, key.R, ch.arcLabel));
                    reconstruct(ch.sub1, chosen, arcs, nulls);
                    return;
                case ChoiceKind::LINK_LW:
                    chosen[ch.w] = table[ch.w][ch.dw];
                    arcs.push_back(LinkArc(key.L, ch.w, ch.arcLabel));
                    reconstruct(ch.sub1, chosen, arcs, nulls);
                    reconstruct(ch.sub2, chosen, arcs, nulls);
                    return;
                case ChoiceKind::LINK_WR:
                    chosen[ch.w] = table[ch.w][ch.dw];
                    arcs.push_back(LinkArc(ch.w, key.R, ch.arcLabel));
                    reconstruct(ch.sub1, chosen, arcs, nulls);
                    reconstruct(ch.sub2, chosen, arcs, nulls);
                    return;
                case ChoiceKind::NULL_SKIP:
                    ++nulls;
                    reconstruct(ch.sub1, chosen, arcs, nulls);
                    return;
            }
        }
    };

    (void)kNullPenalty;

    for (int pass = 0; pass < 2; ++pass) {
        const bool allowNull = (pass == 1);
        Solver solver(dictTable, allowNull);

        float bestRootCost = kInf;
        uint16_t bestWallD = 0;
        SpanKey bestRootKey = {0, 0, 0, 0, 0, 0, 0};

        for (uint16_t wd = 0; wd < static_cast<uint16_t>(dictTable[0].size()); ++wd) {
            SpanKey rootKey = {0, static_cast<uint16_t>(N), wd,
                               static_cast<uint8_t>(dictTable[0][wd].right.size()),
                               0, 0, 0};
            SpanChoice ch = solver.solve(rootKey);
            float tot = dictTable[0][wd].cost + ch.cost;
            if (tot < bestRootCost) {
                bestRootCost = tot;
                bestWallD    = wd;
                bestRootKey  = rootKey;
            }
        }

        if (bestRootCost < 1e17f) {
            result.chosenDisjuncts.assign(N, Disjunct());
            result.chosenDisjuncts[0] = dictTable[0][bestWallD];
            result.links.clear();
            result.nullCount = 0;
            solver.reconstruct(bestRootKey, result.chosenDisjuncts, result.links, result.nullCount);
            std::sort(result.links.begin(), result.links.end(),
                      [](const LinkArc& a, const LinkArc& b) {
                          if (a.leftWord != b.leftWord) return a.leftWord < b.leftWord;
                          return a.rightWord < b.rightWord;
                      });
            result.totalCost  = bestRootCost;
            result.complete   = (result.nullCount == 0);
            result.matulaCode = computeLinkageMatula(N, result.links);
            return result;
        }
    }

    return result;
}

// -----------------------------------------------------------------------
// 2. RelEx / R2L Semantic Frame Extraction & lg-atomese

const char* sentenceMoodName(SentenceMood m) {
    switch (m) {
        case SentenceMood::DECLARATIVE:     return "DECLARATIVE";
        case SentenceMood::YES_NO_QUESTION: return "YES_NO_QUESTION";
        case SentenceMood::WH_QUESTION:     return "WH_QUESTION";
        case SentenceMood::IMPERATIVE:      return "IMPERATIVE";
        default:                            return "UNKNOWN";
    }
}

std::string RelExFrame::summary() const {
    std::ostringstream oss;
    oss << "Mood=" << sentenceMoodName(mood);
    if (!whWord.empty()) oss << " wh=" << whWord;
    if (!mainVerb.empty()) oss << " verb=" << mainVerb;
    if (!subject.empty()) oss << " subj=" << subject;
    if (!object.empty()) oss << " obj=" << object;
    if (!predAdj.empty()) oss << " predadj=" << predAdj;
    oss << " | RelEx(";
    for (size_t i = 0; i < relations.size(); ++i) {
        if (i > 0) oss << ", ";
        oss << relations[i].name << "(" << relations[i].head << ", " << relations[i].dep << ")";
    }
    oss << ")";
    return oss.str();
}

RelExFrame RelExExtractor::extract(const Linkage& linkage) {
    RelExFrame frame;
    if (linkage.words.size() <= 1 || linkage.links.empty()) return frame;

    const std::vector<std::string>& W = linkage.words;
    const std::vector<std::string>& L = linkage.lowerWords;

    // 1. Determine sentence mood structurally from LEFT-WALL links (Wd vs Wq) & auxiliary links
    bool hasWq = false;
    bool hasSI = false;
    bool hasB  = false;
    size_t wallTarget = 0;
    for (size_t i = 0; i < linkage.links.size(); ++i) {
        const LinkArc& a = linkage.links[i];
        std::string head, sub;
        splitConnectorLabel(a.label, head, sub);
        if (a.leftWord == 0) {
            wallTarget = a.rightWord;
            if (a.label == "Wq") hasWq = true;
        }
        if (head == "SI") hasSI = true;
        if (head == "B")  hasB  = true;
    }

    if (hasWq) {
        if (wallTarget < L.size() && isWhWord(L[wallTarget])) {
            frame.mood   = SentenceMood::WH_QUESTION;
            frame.whWord = L[wallTarget];
        } else if (hasSI) {
            frame.mood = SentenceMood::YES_NO_QUESTION;
        } else {
            frame.mood = SentenceMood::WH_QUESTION;
        }
    } else {
        // Check imperative: wall links directly to base verb without subject S-link
        bool hasSubjLink = false;
        for (size_t i = 0; i < linkage.links.size(); ++i) {
            std::string h, s;
            splitConnectorLabel(linkage.links[i].label, h, s);
            if (h == "S") hasSubjLink = true;
        }
        if (!hasSubjLink && wallTarget > 0 && wallTarget < linkage.chosenDisjuncts.size() &&
            linkage.chosenDisjuncts[wallTarget].posTag == "V") {
            frame.mood = SentenceMood::IMPERATIVE;
            frame.mainVerb = W[wallTarget];
        } else {
            frame.mood = SentenceMood::DECLARATIVE;
        }
    }

    // Track auxiliary -> main infinitive verb mapping (via I link: aux -> infVerb)
    std::map<size_t, size_t> auxToInf;
    for (size_t i = 0; i < linkage.links.size(); ++i) {
        std::string h, s;
        splitConnectorLabel(linkage.links[i].label, h, s);
        if (h == "I") {
            auxToInf[linkage.links[i].leftWord] = linkage.links[i].rightWord;
        }
    }

    // Track preposition -> prep-object mapping (J: prep -> pobj)
    std::map<size_t, size_t> prepToObj;
    for (size_t i = 0; i < linkage.links.size(); ++i) {
        std::string h, s;
        splitConnectorLabel(linkage.links[i].label, h, s);
        if (h == "J") {
            prepToObj[linkage.links[i].leftWord] = linkage.links[i].rightWord;
        }
    }

    // 2. Walk every syntactic link and emit RelEx semantic relations
    size_t mainVerbIdx = 0;
    size_t subjIdx = 0;
    size_t objIdx  = 0;

    for (size_t i = 0; i < linkage.links.size(); ++i) {
        const LinkArc& a = linkage.links[i];
        std::string h, s;
        splitConnectorLabel(a.label, h, s);

        if (h == "S") {
            // Subject (left) -> Verb/Aux (right)
            size_t vIdx = a.rightWord;
            if (auxToInf.find(vIdx) != auxToInf.end()) vIdx = auxToInf[vIdx];
            mainVerbIdx = vIdx;
            frame.mainVerb = W[vIdx];
            if (!isWhWord(L[a.leftWord])) {
                subjIdx = a.leftWord;
                frame.subject = W[subjIdx];
                frame.relations.push_back(RelExRelation("_subj", W[vIdx], W[subjIdx]));
            }
        } else if (h == "SI") {
            // Inverted question: Verb/Aux (left) -> Subject (right)
            size_t vIdx = a.leftWord;
            if (auxToInf.find(vIdx) != auxToInf.end()) vIdx = auxToInf[vIdx];
            mainVerbIdx = vIdx;
            frame.mainVerb = W[vIdx];
            subjIdx = a.rightWord;
            frame.subject = W[subjIdx];
            frame.relations.push_back(RelExRelation("_subj", W[vIdx], W[subjIdx]));
        } else if (h == "B") {
            // Wh-copula: "what is Socrates?" -> whWord (left) -> copula (right)
            mainVerbIdx = a.rightWord;
            frame.mainVerb = W[mainVerbIdx];
        } else if (h == "O") {
            // Verb (left) -> Object / Copula Complement (right)
            size_t vIdx = a.leftWord;
            if (mainVerbIdx == 0) {
                mainVerbIdx = vIdx;
                frame.mainVerb = W[vIdx];
            }
            objIdx = a.rightWord;
            frame.object = W[objIdx];
            if (isCopulaWord(L[vIdx])) {
                if (!frame.subject.empty()) {
                    frame.relations.push_back(RelExRelation("_isa", frame.subject, W[objIdx]));
                } else if (hasB) {
                    // "what is Socrates?" -> object is actually the queried subject!
                    frame.subject = W[objIdx];
                }
            } else {
                frame.relations.push_back(RelExRelation("_obj", W[vIdx], W[objIdx]));
            }
        } else if (h == "P" && s == "a") {
            // Predicative adjective: copula (left) -> adj (right)
            frame.predAdj = W[a.rightWord];
            if (!frame.subject.empty()) {
                frame.relations.push_back(RelExRelation("_predadj", frame.subject, W[a.rightWord]));
            }
        } else if (h == "A") {
            // Pre-nominal adjective: adj (left) -> noun (right)
            frame.relations.push_back(RelExRelation("_amod", W[a.rightWord], W[a.leftWord]));
        } else if (h == "AN") {
            // Compound noun modifier: mod (left) -> head noun (right)
            frame.relations.push_back(RelExRelation("_nn", W[a.rightWord], W[a.leftWord]));
        } else if (h == "E") {
            // Pre-verb adverb: adv (left) -> verb (right)
            frame.relations.push_back(RelExRelation("_advmod", W[a.rightWord], W[a.leftWord]));
        } else if (h == "MV" && s.empty()) {
            // Post-verb adverb: verb (left) -> adv (right)
            frame.relations.push_back(RelExRelation("_advmod", W[a.leftWord], W[a.rightWord]));
        } else if ((h == "MV" && s == "p") || (h == "M" && s == "p")) {
            // Prepositional attachment: head (left) -> prep (right), prep -> J -> pobj
            std::map<size_t, size_t>::const_iterator pit = prepToObj.find(a.rightWord);
            if (pit != prepToObj.end()) {
                std::string relName = "_prep_" + L[a.rightWord];
                frame.relations.push_back(RelExRelation(relName, W[a.leftWord], W[pit->second]));
            }
        }
    }

    // Resolve deferred copula _isa / _predadj if O or Pa came before S/SI
    if (mainVerbIdx > 0 && isCopulaWord(L[mainVerbIdx]) && !frame.subject.empty()) {
        if (!frame.object.empty() && frame.object != frame.subject) {
            bool hasIsa = false;
            for (size_t i = 0; i < frame.relations.size(); ++i) {
                if (frame.relations[i].name == "_isa") { hasIsa = true; break; }
            }
            if (!hasIsa) {
                frame.relations.push_back(RelExRelation("_isa", frame.subject, frame.object));
            }
        }
        if (!frame.predAdj.empty()) {
            bool hasPa = false;
            for (size_t i = 0; i < frame.relations.size(); ++i) {
                if (frame.relations[i].name == "_predadj") { hasPa = true; break; }
            }
            if (!hasPa) {
                frame.relations.push_back(RelExRelation("_predadj", frame.subject, frame.predAdj));
            }
        }
    }

    // 3. Compile OpenCog Scheme Atomese representations (R2L)
    if (frame.mood == SentenceMood::DECLARATIVE) {
        for (size_t i = 0; i < frame.relations.size(); ++i) {
            const RelExRelation& r = frame.relations[i];
            if (r.name == "_isa" || r.name == "_predadj") {
                frame.atomeseForms.push_back(
                    "(InheritanceLink (ConceptNode \"" + escapeAtomese(r.head) +
                    "\") (ConceptNode \"" + escapeAtomese(r.dep) + "\"))");
            } else if (r.name == "_amod" || r.name == "_nn") {
                frame.atomeseForms.push_back(
                    "(EvaluationLink (PredicateNode \"" + r.name + "\") (ListLink (ConceptNode \"" +
                    escapeAtomese(r.head) + "\") (ConceptNode \"" + escapeAtomese(r.dep) + "\")))");
            } else if (r.name == "_advmod" || r.name.compare(0, 6, "_prep_") == 0) {
                frame.atomeseForms.push_back(
                    "(EvaluationLink (PredicateNode \"" + escapeAtomese(r.name) + "\") (ListLink (ConceptNode \"" +
                    escapeAtomese(r.head) + "\") (ConceptNode \"" + escapeAtomese(r.dep) + "\")))");
            }
        }
        // Main SVO or SV predicate EvaluationLink
        if (!frame.mainVerb.empty() && !isCopulaWord(toLowerStr(frame.mainVerb)) && !frame.subject.empty()) {
            std::string vl = toLowerStr(frame.mainVerb);
            if ((vl == "resembles" || vl == "resemble") && !frame.object.empty()) {
                frame.atomeseForms.push_back(
                    "(SimilarityLink (ConceptNode \"" + escapeAtomese(frame.subject) +
                    "\") (ConceptNode \"" + escapeAtomese(frame.object) + "\"))");
            } else if ((vl == "inherits" || vl == "inherit") && !frame.object.empty()) {
                frame.atomeseForms.push_back(
                    "(InheritanceLink (ConceptNode \"" + escapeAtomese(frame.subject) +
                    "\") (ConceptNode \"" + escapeAtomese(frame.object) + "\"))");
            } else if (!frame.object.empty()) {
                frame.atomeseForms.push_back(
                    "(EvaluationLink (PredicateNode \"" + escapeAtomese(frame.mainVerb) +
                    "\") (ListLink (ConceptNode \"" + escapeAtomese(frame.subject) +
                    "\") (ConceptNode \"" + escapeAtomese(frame.object) + "\")))");
            } else {
                frame.atomeseForms.push_back(
                    "(EvaluationLink (PredicateNode \"" + escapeAtomese(frame.mainVerb) +
                    "\") (ListLink (ConceptNode \"" + escapeAtomese(frame.subject) + "\")))");
            }
        }
    }

    (void)subjIdx;
    (void)objIdx;
    return frame;
}

#if __cplusplus >= 201703L
size_t RelExExtractor::ingestToAtomStore(const RelExFrame& frame, AtomStore& store) {
    if (frame.mood != SentenceMood::DECLARATIVE) return 0;

    size_t count = 0;
    auto admitLink = [&](const Handle& lnk, double s, double c) {
        if (!lnk) return;
        if (lnk->recordKind() != RecordKind::AXIOM) {
            store.setDynamics(lnk, TruthValue{s, c}, 1.0, RecordKind::HYPOTHESIS);
        }
        ++count;
    };

    for (size_t i = 0; i < frame.relations.size(); ++i) {
        const RelExRelation& r = frame.relations[i];
        if (r.name == "_isa" || r.name == "_predadj") {
            Handle a = store.addNode(AtomType::CONCEPT, r.head);
            Handle b = store.addNode(AtomType::CONCEPT, r.dep);
            Handle lnk = store.addLink(AtomType::INHERITANCE, {a, b});
            admitLink(lnk, 0.90, 0.75);
        } else if (r.name == "_amod" || r.name == "_nn" || r.name == "_advmod" ||
                   r.name.compare(0, 6, "_prep_") == 0) {
            Handle p = store.addNode(AtomType::PREDICATE, r.name);
            Handle a = store.addNode(AtomType::CONCEPT, r.head);
            Handle b = store.addNode(AtomType::CONCEPT, r.dep);
            Handle lst = store.addLink(AtomType::LIST, {a, b});
            Handle ev  = store.addLink(AtomType::EVALUATION, {p, lst});
            admitLink(ev, 0.85, 0.70);
        }
    }

    if (!frame.mainVerb.empty() && !isCopulaWord(toLowerStr(frame.mainVerb)) && !frame.subject.empty()) {
        std::string vl = toLowerStr(frame.mainVerb);
        Handle sNode = store.addNode(AtomType::CONCEPT, frame.subject);
        if ((vl == "resembles" || vl == "resemble") && !frame.object.empty()) {
            Handle oNode = store.addNode(AtomType::CONCEPT, frame.object);
            admitLink(store.addLink(AtomType::SIMILARITY, {sNode, oNode}), 0.88, 0.72);
        } else if ((vl == "inherits" || vl == "inherit") && !frame.object.empty()) {
            Handle oNode = store.addNode(AtomType::CONCEPT, frame.object);
            admitLink(store.addLink(AtomType::INHERITANCE, {sNode, oNode}), 0.90, 0.75);
        } else if (!frame.object.empty()) {
            Handle pNode = store.addNode(AtomType::PREDICATE, frame.mainVerb);
            Handle oNode = store.addNode(AtomType::CONCEPT, frame.object);
            Handle lst   = store.addLink(AtomType::LIST, {sNode, oNode});
            admitLink(store.addLink(AtomType::EVALUATION, {pNode, lst}), 0.88, 0.74);
        } else {
            Handle pNode = store.addNode(AtomType::PREDICATE, frame.mainVerb);
            Handle lst   = store.addLink(AtomType::LIST, {sNode});
            admitLink(store.addLink(AtomType::EVALUATION, {pNode, lst}), 0.85, 0.70);
        }
    }

    return count;
}
#else
size_t RelExExtractor::ingestToAtomStore(const RelExFrame&, AtomStore&) {
    return 0;
}
#endif

// -----------------------------------------------------------------------
// 3. SuReal — Surface Realizer

std::string SuRealGenerator::realizeFrame(const RelExFrame& frame) {
    // Collect modifiers attached to nouns and verbs
    std::map<std::string, std::vector<std::string> > nounMods;
    std::vector<std::string> verbAdvs;
    std::vector<std::pair<std::string, std::string> > preps;

    for (size_t i = 0; i < frame.relations.size(); ++i) {
        const RelExRelation& r = frame.relations[i];
        if (r.name == "_amod" || r.name == "_nn") {
            nounMods[r.head].push_back(r.dep);
        } else if (r.name == "_advmod") {
            verbAdvs.push_back(r.dep);
        } else if (r.name.compare(0, 6, "_prep_") == 0) {
            preps.push_back(std::make_pair(r.name.substr(6), r.dep));
        }
    }

    auto formatNP = [&](const std::string& head, bool withArticle) -> std::string {
        std::string phrase;
        std::map<std::string, std::vector<std::string> >::const_iterator it = nounMods.find(head);
        if (it != nounMods.end()) {
            for (size_t k = 0; k < it->second.size(); ++k) {
                if (!phrase.empty()) phrase += " ";
                phrase += it->second[k];
            }
        }
        if (!phrase.empty()) phrase += " ";
        phrase += head;

        bool isProper = !head.empty() && std::isupper(static_cast<unsigned char>(head[0])) && (it == nounMods.end());
        if (withArticle && !isProper) {
            return (startsWithVowel(phrase) ? "an " : "a ") + phrase;
        }
        return phrase;
    };

    std::ostringstream oss;
    if (frame.mood == SentenceMood::YES_NO_QUESTION) {
        if (!frame.subject.empty() && !frame.object.empty() && isCopulaWord(toLowerStr(frame.mainVerb))) {
            oss << "Is " << formatNP(frame.subject, false) << " " << formatNP(frame.object, true) << "?";
        } else if (!frame.subject.empty() && !frame.predAdj.empty()) {
            oss << "Is " << formatNP(frame.subject, false) << " " << frame.predAdj << "?";
        } else if (!frame.subject.empty() && !frame.mainVerb.empty()) {
            oss << "Does " << formatNP(frame.subject, false) << " " << frame.mainVerb;
            if (!frame.object.empty()) oss << " " << formatNP(frame.object, false);
            oss << "?";
        }
        return oss.str();
    }

    if (frame.mood == SentenceMood::WH_QUESTION) {
        std::string wh = frame.whWord.empty() ? "What" : capitalizeFirst(frame.whWord);
        oss << wh;
        if (!frame.mainVerb.empty()) oss << " " << frame.mainVerb;
        if (!frame.subject.empty())  oss << " " << formatNP(frame.subject, false);
        else if (!frame.object.empty()) oss << " " << formatNP(frame.object, false);
        oss << "?";
        return oss.str();
    }

    // Declarative / Imperative realization
    if (!frame.subject.empty() && !frame.predAdj.empty()) {
        oss << capitalizeFirst(formatNP(frame.subject, false)) << " is " << frame.predAdj;
    } else if (!frame.subject.empty() && !frame.object.empty() &&
               (frame.mainVerb.empty() || isCopulaWord(toLowerStr(frame.mainVerb)))) {
        oss << capitalizeFirst(formatNP(frame.subject, false)) << " is " << formatNP(frame.object, true);
    } else if (!frame.subject.empty() && !frame.mainVerb.empty()) {
        oss << capitalizeFirst(formatNP(frame.subject, false));
        for (size_t k = 0; k < verbAdvs.size(); ++k) oss << " " << verbAdvs[k];
        oss << " " << frame.mainVerb;
        if (!frame.object.empty()) oss << " " << formatNP(frame.object, false);
    } else if (!frame.mainVerb.empty()) {
        oss << capitalizeFirst(frame.mainVerb);
        if (!frame.object.empty()) oss << " " << formatNP(frame.object, false);
    } else {
        return "";
    }

    for (size_t k = 0; k < preps.size(); ++k) {
        oss << " " << preps[k].first << " " << formatNP(preps[k].second, false);
    }
    oss << ".";
    return oss.str();
}

#if __cplusplus >= 201703L
std::string SuRealGenerator::realizeConcept(const AtomStore& store,
                                            const std::string& conceptName,
                                            size_t maxSentences) {
    Handle node = store.getNode(AtomType::CONCEPT, conceptName);
    if (!node) {
        std::string ql = toLowerStr(conceptName);
        std::vector<Handle> allC = store.getByType(AtomType::CONCEPT);
        for (size_t i = 0; i < allC.size(); ++i) {
            if (toLowerStr(allC[i]->name()) == ql) {
                node = allC[i];
                break;
            }
        }
    }
    if (!node) return "";

    // Gather attached _amod adjectives from EvaluationLink(_amod, List(concept, adj))
    std::map<std::string, std::vector<std::string> > mods;
    std::vector<Handle> evals = store.getByType(AtomType::EVALUATION);
    for (size_t i = 0; i < evals.size(); ++i) {
        const Atom::HandleVec& out = evals[i]->out();
        if (out.size() == 2 && out[0] && out[1] &&
            (out[0]->name() == "_amod" || out[0]->name() == "_nn")) {
            const Atom::HandleVec& args = out[1]->out();
            if (args.size() == 2 && args[0] && args[1]) {
                mods[args[0]->name()].push_back(args[1]->name());
            }
        }
    }

    std::vector<std::string> sentences;
    const std::string cname = node->name();

    // 1. Inheritance relations
    std::vector<AtomStore::LinkSnapshot> inh = store.snapshotBinaryLinks(AtomType::INHERITANCE);
    for (size_t i = 0; i < inh.size() && sentences.size() < maxSentences; ++i) {
        if (inh[i].src && inh[i].dst && inh[i].src->id() == node->id()) {
            RelExFrame f;
            f.mood    = SentenceMood::DECLARATIVE;
            f.subject = cname;
            f.object  = inh[i].dst->name();
            f.mainVerb = "is";
            if (mods.count(cname)) {
                for (size_t k = 0; k < mods[cname].size(); ++k)
                    f.relations.push_back(RelExRelation("_amod", cname, mods[cname][k]));
            }
            if (mods.count(f.object)) {
                for (size_t k = 0; k < mods[f.object].size(); ++k)
                    f.relations.push_back(RelExRelation("_amod", f.object, mods[f.object][k]));
            }
            sentences.push_back(realizeFrame(f));
        }
    }

    // 2. Similarity relations
    std::vector<AtomStore::LinkSnapshot> sim = store.snapshotBinaryLinks(AtomType::SIMILARITY);
    for (size_t i = 0; i < sim.size() && sentences.size() < maxSentences; ++i) {
        if (sim[i].src && sim[i].dst && sim[i].src->id() == node->id()) {
            RelExFrame f;
            f.mood     = SentenceMood::DECLARATIVE;
            f.subject  = cname;
            f.mainVerb = "resembles";
            f.object   = sim[i].dst->name();
            sentences.push_back(realizeFrame(f));
        }
    }

    // 3. Predicate EvaluationLinks involving this concept
    for (size_t i = 0; i < evals.size() && sentences.size() < maxSentences; ++i) {
        const Atom::HandleVec& out = evals[i]->out();
        if (out.size() != 2 || !out[0] || !out[1]) continue;
        std::string pred = out[0]->name();
        if (pred == "_amod" || pred == "_nn" || pred == "_advmod" ||
            pred == "contradicts" || pred.compare(0, 6, "_prep_") == 0) {
            continue;
        }
        const Atom::HandleVec& args = out[1]->out();
        if (args.size() >= 1 && args[0] && args[0]->id() == node->id()) {
            RelExFrame f;
            f.mood     = SentenceMood::DECLARATIVE;
            f.subject  = cname;
            f.mainVerb = pred;
            if (mods.count(cname)) {
                for (size_t k = 0; k < mods[cname].size(); ++k)
                    f.relations.push_back(RelExRelation("_amod", cname, mods[cname][k]));
            }
            if (args.size() >= 2 && args[1]) {
                f.object = args[1]->name();
                if (mods.count(f.object)) {
                    for (size_t k = 0; k < mods[f.object].size(); ++k)
                        f.relations.push_back(RelExRelation("_amod", f.object, mods[f.object][k]));
                }
            }
            sentences.push_back(realizeFrame(f));
        }
    }

    std::ostringstream oss;
    for (size_t i = 0; i < sentences.size(); ++i) {
        if (i > 0) oss << " ";
        oss << sentences[i];
    }
    return oss.str();
}
#else
std::string SuRealGenerator::realizeConcept(const AtomStore&, const std::string&, size_t) {
    return "";
}
#endif

// -----------------------------------------------------------------------
// 4. UnsupervisedGrammarLearner — MI + Exact O(n^3) Planar MST Disjunct Induction

double UnsupervisedGrammarLearner::pairwiseMI(const std::string& w1, const std::string& w2) const {
    if (_totalTokens == 0 || _totalPairWeight <= 0.0) return 0.0;
    std::unordered_map<std::string, size_t>::const_iterator it1 = _unigramCounts.find(w1);
    std::unordered_map<std::string, size_t>::const_iterator it2 = _unigramCounts.find(w2);
    if (it1 == _unigramCounts.end() || it2 == _unigramCounts.end()) return 0.0;

    std::map<std::pair<std::string, std::string>, double>::const_iterator pit =
        _pairWeights.find(std::make_pair(w1, w2));
    if (pit == _pairWeights.end() || pit->second <= 0.0) return -2.0;

    double p1  = static_cast<double>(it1->second) / static_cast<double>(_totalTokens);
    double p2  = static_cast<double>(it2->second) / static_cast<double>(_totalTokens);
    double p12 = pit->second / _totalPairWeight;
    double denom = p1 * p2;
    if (denom <= 1e-12) return 0.0;
    return std::log2(p12 / denom);
}

std::vector<std::pair<size_t, size_t> > UnsupervisedGrammarLearner::parsePlanarMST(
    const std::vector<std::string>& lowerTokens) const {
    const size_t n = lowerTokens.size();
    std::vector<std::pair<size_t, size_t> > arcs;
    if (n <= 1) return arcs;

    // Pairwise edge score matrix w[i][j] = MI(i, j) - mild distance penalty
    std::vector<std::vector<double> > score(n, std::vector<double>(n, -1e9));
    for (size_t i = 0; i < n; ++i) {
        for (size_t j = i + 1; j < n; ++j) {
            double mi = pairwiseMI(lowerTokens[i], lowerTokens[j]);
            double distPen = 0.08 * static_cast<double>(j - i - 1);
            score[i][j] = mi - distPen;
        }
    }

    // Exact O(n^3) projective/planar Maximum Spanning Tree DP (Eisner / Sleator-Temperley MST):
    //   dpOpen[i][j]   : max weight of planar forest on [i..j] where i and j are NOT connected to each other
    //                    (i connects rightward, j connects leftward, meeting at split m in [i..j-1])
    //   dpClosed[i][j] : max weight of planar spanning tree on [i..j] with arc (i, j) or connected component
    // Actually textbook undirected planar MST uses:
    //   T[i][j] = max weight planar tree spanning [i..j] where (i, j) IS connected (path inside [i..j])
    //   F[i][j] = max weight planar 2-tree forest on [i..j] (one tree rooted at i, one rooted at j)
    // Recurrence:
    //   Base: T[i][i] = 0
    //   For len = 1 .. n-1, i = 0 .. n-1-len, j = i + len:
    //     F[i][j] = max_{m in [i..j-1]} ( T[i][m] + T[m+1][j] )
    //     T[i][j] = max(
    //       score[i][j] + F[i][j],                         // add planar edge (i, j) joining the 2 trees!
    //       max_{k in (i..j)} ( T[i][k] + T[k][j] )        // join two trees sharing vertex k!
    //     )
    const double kNegInf = -1e15;
    std::vector<std::vector<double> > T(n, std::vector<double>(n, kNegInf));
    std::vector<std::vector<double> > F(n, std::vector<double>(n, kNegInf));
    std::vector<std::vector<int> >    splitF(n, std::vector<int>(n, -1));
    std::vector<std::vector<int> >    choiceT(n, std::vector<int>(n, -1)); // -2 => edge(i,j)+F, >=0 => vertex k

    for (size_t i = 0; i < n; ++i) T[i][i] = 0.0;

    for (size_t len = 1; len < n; ++len) {
        for (size_t i = 0; i + len < n; ++i) {
            size_t j = i + len;
            // Compute F[i][j]
            double bestF = kNegInf;
            int bestM = -1;
            for (size_t m = i; m < j; ++m) {
                double cand = T[i][m] + T[m + 1][j];
                if (cand > bestF) {
                    bestF = cand;
                    bestM = static_cast<int>(m);
                }
            }
            F[i][j] = bestF;
            splitF[i][j] = bestM;

            // Compute T[i][j]
            double bestT = score[i][j] + F[i][j];
            int bestChoice = -2;
            for (size_t k = i + 1; k < j; ++k) {
                double cand = T[i][k] + T[k][j];
                if (cand > bestT) {
                    bestT = cand;
                    bestChoice = static_cast<int>(k);
                }
            }
            T[i][j] = bestT;
            choiceT[i][j] = bestChoice;
        }
    }

    // Backtrack planar MST arcs
    struct Task { bool isTree; size_t i; size_t j; };
    std::vector<Task> st;
    st.push_back(Task{true, 0, n - 1});
    while (!st.empty()) {
        Task cur = st.back();
        st.pop_back();
        if (cur.i >= cur.j) continue;
        if (cur.isTree) {
            int ch = choiceT[cur.i][cur.j];
            if (ch == -2) {
                arcs.push_back(std::make_pair(cur.i, cur.j));
                st.push_back(Task{false, cur.i, cur.j});
            } else if (ch >= 0) {
                size_t k = static_cast<size_t>(ch);
                st.push_back(Task{true, cur.i, k});
                st.push_back(Task{true, k, cur.j});
            }
        } else {
            int m = splitF[cur.i][cur.j];
            if (m >= 0) {
                size_t sm = static_cast<size_t>(m);
                st.push_back(Task{true, cur.i, sm});
                st.push_back(Task{true, sm + 1, cur.j});
            }
        }
    }

    std::sort(arcs.begin(), arcs.end());
    return arcs;
}

GrammarInductionReport UnsupervisedGrammarLearner::learnFromCorpus(
    const std::vector<std::string>& sentences,
    LinkDictionary& dict,
    size_t minCount) {

    GrammarInductionReport rep;
    std::vector<std::vector<std::string> > tokenized;
    tokenized.reserve(sentences.size());

    // 1. Accumulate unigrams & distance-decayed directional word-pair counts
    for (size_t s = 0; s < sentences.size(); ++s) {
        bool isQ = false;
        std::vector<std::string> toks = LinkGrammarParser::tokenize(sentences[s], isQ);
        if (toks.size() <= 2) continue;
        std::vector<std::string> lowers;
        lowers.reserve(toks.size());
        for (size_t i = 0; i < toks.size(); ++i) {
            std::string lw = toLowerStr(toks[i]);
            lowers.push_back(lw);
            ++_unigramCounts[lw];
            ++_totalTokens;
        }
        for (size_t i = 0; i < lowers.size(); ++i) {
            size_t maxJ = std::min(lowers.size(), i + 6);
            for (size_t j = i + 1; j < maxJ; ++j) {
                double w = 1.0 / static_cast<double>(j - i);
                _pairWeights[std::make_pair(lowers[i], lowers[j])] += w;
                _totalPairWeight += w;
            }
        }
        tokenized.push_back(lowers);
        ++rep.sentencesProcessed;
        rep.tokensObserved += lowers.size();
    }

    // 2. Parse each sentence with exact planar MST & extract induced word disjuncts
    struct AccRec {
        std::string word;
        Disjunct    disj;
        size_t      count;
        double      miSum;
        AccRec() : count(0), miSum(0.0) {}
    };
    std::map<std::string, AccRec> induced;

    for (size_t s = 0; s < tokenized.size(); ++s) {
        const std::vector<std::string>& toks = tokenized[s];
        std::vector<std::pair<size_t, size_t> > mst = parsePlanarMST(toks);
        rep.linksInduced += mst.size();

        // Build nearest-first left & right connector lists per word from the MST
        std::vector<std::vector<size_t> > leftNbrs(toks.size());
        std::vector<std::vector<size_t> > rightNbrs(toks.size());
        for (size_t e = 0; e < mst.size(); ++e) {
            size_t l = mst[e].first;
            size_t r = mst[e].second;
            rightNbrs[l].push_back(r);
            leftNbrs[r].push_back(l);
        }

        for (size_t i = 1; i < toks.size(); ++i) {
            // Sort left neighbors descending (nearest to i first), right ascending (nearest first)
            std::sort(leftNbrs[i].begin(), leftNbrs[i].end(), std::greater<size_t>());
            std::sort(rightNbrs[i].begin(), rightNbrs[i].end());

            Disjunct d;
            d.posTag = "INDUCED";
            double miAcc = 0.0;
            size_t deg = 0;

            for (size_t k = 0; k < leftNbrs[i].size(); ++k) {
                size_t nb = leftNbrs[i][k];
                std::string lbl = (nb == 0) ? "Wd" : "U";
                d.left.push_back(Connector(lbl, LinkDir::LEFT, false));
                miAcc += pairwiseMI(toks[nb], toks[i]);
                ++deg;
            }
            for (size_t k = 0; k < rightNbrs[i].size(); ++k) {
                size_t nb = rightNbrs[i][k];
                d.right.push_back(Connector("U", LinkDir::RIGHT, false));
                miAcc += pairwiseMI(toks[i], toks[nb]);
                ++deg;
            }
            if (deg == 0) continue;

            double meanMi = miAcc / static_cast<double>(deg);
            std::string key = toks[i] + " :: " + d.toString();
            AccRec& rec = induced[key];
            if (rec.count == 0) {
                rec.word = toks[i];
                rec.disj = d;
            }
            ++rec.count;
            rec.miSum += meanMi;
        }
    }

    // 3. Install induced disjuncts meeting minCount into LinkDictionary (cost inversely proportional to count/MI)
    for (std::map<std::string, AccRec>::iterator it = induced.begin(); it != induced.end(); ++it) {
        if (it->second.count < minCount) continue;
        double avgMi = it->second.miSum / static_cast<double>(it->second.count);
        // Slightly higher cost than hand-typed syntactic connectors so induced rules enrich unseen patterns cleanly
        it->second.disj.cost = static_cast<float>(std::max(0.25, 1.25 - 0.15 * std::log1p(static_cast<double>(it->second.count)) - 0.05 * std::max(0.0, avgMi)));
        dict.addDisjunct(it->second.word, it->second.disj);
        ++rep.disjunctsInstalled;

        InducedDisjunctRecord out;
        out.word     = it->second.word;
        out.disjunct = it->second.disj;
        out.count    = it->second.count;
        out.meanMI   = avgMi;
        rep.topDisjuncts.push_back(out);
    }

    std::sort(rep.topDisjuncts.begin(), rep.topDisjuncts.end(),
              [](const InducedDisjunctRecord& a, const InducedDisjunctRecord& b) {
                  if (a.count != b.count) return a.count > b.count;
                  return a.meanMI > b.meanMI;
              });
    if (rep.topDisjuncts.size() > 16) rep.topDisjuncts.resize(16);

    return rep;
}

// -----------------------------------------------------------------------
// 5. LinkGrammarNL Facade

LinkGrammarNL::LinkGrammarNL() : _dict(), _parser(&_dict), _learner() {}

NLProcessResult LinkGrammarNL::process(const std::string& sentence,
                                       AtomStore* storeToIngest) const {
    std::chrono::steady_clock::time_point t0 = std::chrono::steady_clock::now();
    NLProcessResult res;
    res.linkage = _parser.parse(sentence);
    res.relex   = RelExExtractor::extract(res.linkage);
    if (storeToIngest != nullptr && res.linkage.complete) {
        res.atomsIngested = RelExExtractor::ingestToAtomStore(res.relex, *storeToIngest);
    }
    res.realizedParaphrase = SuRealGenerator::realizeFrame(res.relex);
    std::chrono::steady_clock::time_point t1 = std::chrono::steady_clock::now();
    res.elapsedMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
    return res;
}

#if __cplusplus >= 201703L
std::string LinkGrammarNL::answerQuestion(const RelExFrame& frame,
                                          const AtomStore& store,
                                          const ReasoningEngine& reasoning) const {
    if (frame.mood != SentenceMood::YES_NO_QUESTION && frame.mood != SentenceMood::WH_QUESTION) {
        return "";
    }

    auto findConcept = [&](const std::string& name) -> Handle {
        if (name.empty()) return nullptr;
        if (Handle h = store.getNode(AtomType::CONCEPT, name)) return h;
        std::string nl = toLowerStr(name);
        std::vector<Handle> cs = store.getByType(AtomType::CONCEPT);
        for (size_t i = 0; i < cs.size(); ++i) {
            if (toLowerStr(cs[i]->name()) == nl) return cs[i];
        }
        return nullptr;
    };

    // 1. Yes/No Question: "is Socrates mortal?" / "is Socrates a human?" / "does the dog chase the fox?"
    if (frame.mood == SentenceMood::YES_NO_QUESTION) {
        std::string target = !frame.object.empty() ? frame.object : frame.predAdj;
        if (!frame.subject.empty() && !target.empty() &&
            (frame.mainVerb.empty() || isCopulaWord(toLowerStr(frame.mainVerb)))) {
            Handle sa = findConcept(frame.subject);
            Handle sb = findConcept(target);
            std::string aName = sa ? sa->name() : frame.subject;
            std::string bName = sb ? sb->name() : target;
            ProofResult pr = reasoning.proveInherits(aName, bName);
            if (pr.proved) {
                std::ostringstream oss;
                oss << "Yes — proved via Link Grammar + AtomStore (";
                for (size_t i = 0; i < pr.steps.size(); ++i) {
                    if (i > 0) oss << "; ";
                    oss << pr.steps[i];
                }
                oss << ", strength=" << std::fixed << std::setprecision(2) << pr.strength << ").";
                return oss.str();
            }
            return "";
        }

        // Action predicate Yes/No: "does the dog chase the fox?"
        if (!frame.subject.empty() && !frame.mainVerb.empty()) {
            std::string vl = toLowerStr(frame.mainVerb);
            std::string sl = toLowerStr(frame.subject);
            std::string ol = toLowerStr(frame.object);
            std::vector<Handle> evals = store.getByType(AtomType::EVALUATION);
            for (size_t i = 0; i < evals.size(); ++i) {
                const Atom::HandleVec& out = evals[i]->out();
                if (out.size() != 2 || !out[0] || !out[1]) continue;
                std::string pl = toLowerStr(out[0]->name());
                // Match inflectional stem ("chase" <-> "chases"/"chased")
                bool verbMatch = (pl == vl) ||
                                 (pl.size() > vl.size() && pl.compare(0, vl.size(), vl) == 0) ||
                                 (vl.size() > pl.size() && vl.compare(0, pl.size(), pl) == 0);
                if (!verbMatch) continue;
                const Atom::HandleVec& args = out[1]->out();
                if (args.size() >= 1 && args[0] && toLowerStr(args[0]->name()) == sl) {
                    if (ol.empty() || (args.size() >= 2 && args[1] && toLowerStr(args[1]->name()) == ol)) {
                        std::ostringstream oss;
                        oss << "Yes — AtomStore records: " << args[0]->name() << " " << out[0]->name();
                        if (args.size() >= 2 && args[1]) oss << " " << args[1]->name();
                        oss << ".";
                        return oss.str();
                    }
                }
            }
        }
        return "";
    }

    // 2. WH-Question: "what is <X>?" or "who <verb> <object>?"
    if (frame.mood == SentenceMood::WH_QUESTION) {
        if ((frame.whWord == "what" || frame.whWord == "who") &&
            isCopulaWord(toLowerStr(frame.mainVerb)) && !frame.subject.empty()) {
            std::string realized = SuRealGenerator::realizeConcept(store, frame.subject, 4);
            if (!realized.empty()) return realized;
        }
        if ((frame.whWord == "who" || frame.whWord == "what") && !frame.mainVerb.empty()) {
            std::string vl = toLowerStr(frame.mainVerb);
            std::string ol = toLowerStr(frame.object);
            std::vector<Handle> evals = store.getByType(AtomType::EVALUATION);
            for (size_t i = 0; i < evals.size(); ++i) {
                const Atom::HandleVec& out = evals[i]->out();
                if (out.size() != 2 || !out[0] || !out[1]) continue;
                std::string pl = toLowerStr(out[0]->name());
                bool verbMatch = (pl == vl) ||
                                 (pl.size() > vl.size() && pl.compare(0, vl.size(), vl) == 0) ||
                                 (vl.size() > pl.size() && vl.compare(0, pl.size(), pl) == 0);
                if (!verbMatch) continue;
                const Atom::HandleVec& args = out[1]->out();
                if (args.size() >= 2 && args[0] && args[1] &&
                    (ol.empty() || toLowerStr(args[1]->name()) == ol)) {
                    return capitalizeFirst(args[0]->name()) + " " + out[0]->name() + " " + args[1]->name() + ".";
                }
            }
        }
    }

    return "";
}
#else
std::string LinkGrammarNL::answerQuestion(const RelExFrame&, const AtomStore&, const ReasoningEngine&) const {
    return "";
}
#endif

GrammarInductionReport LinkGrammarNL::learnCorpus(const std::vector<std::string>& sentences,
                                                  size_t minCount) {
    return _learner.learnFromCorpus(sentences, _dict, minCount);
}

} // namespace cog0
