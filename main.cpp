/*
 * standalone/main.cpp
 *
 * Copyright (C) 2024 OpenCog Foundation
 * SPDX-License-Identifier: AGPL-3.0-or-later
 *
 * cog0 — Standalone C++ Agent-Zero application.
 *
 * Usage:
 *   cog0 [--verbose] [--demo] [--cycles N]
 *   cog0 --script <file> [--batch]
 *   cog0 --eval  "<command>" [--batch]
 *
 * Interactive mode (default):
 *   Commands: goal, task, percept, run, status, atoms, save, load, rule, help, quit
 */

#include <algorithm>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Portable TTY detection
#ifdef _WIN32
#  include <io.h>
static inline bool _cog0_stdout_is_tty() { return _isatty(_fileno(stdout)) != 0; }
#else
#  include <unistd.h>
static inline bool _cog0_stdout_is_tty() { return isatty(fileno(stdout)) != 0; }
#endif

// Optional readline for tab-completion — enabled at build time when
// libreadline-dev is present and USE_READLINE=ON (the cmake default).
#ifdef COG0_HAVE_READLINE
#  include <cstring>
#  include <readline/readline.h>
#  include <readline/history.h>
#endif

#include "cog0/Agent.h"
#include "cog0/GenerativeVerifier.h"
#include "cog0/CognitiveOperators.h"
#include "cog0/Logger.h"
#include "cog0/MonitoringServer.h"

using namespace cog0;

// -----------------------------------------------------------------------
// Argument parsing helpers

struct CliArgs {
    bool     verbose     = false;
    bool     demo        = false;
    bool     chatMode    = false;   // direct conversational chat shell (--chat)
    bool     noPretrain  = false;   // skip startup cartridge pretraining in --chat mode
    bool     batch       = false;   // emit JSON status after script/eval; no interactive output
    bool     noColor     = false;   // disable ANSI colour output
    size_t   cycles      = 0;       // 0 = interactive
    int      monitorPort = -1;      // >= 0 enables MonitoringServer + WebSocket dashboard
    std::string name     = "cog0";
    std::string persona;            // optional initial persona (default|psi|ghost|eva|full)
    std::string script;             // path to an rc-style script file
    std::string eval;               // single command string to execute
};

CliArgs parseArgs(int argc, char** argv) {
    CliArgs a;
    for (int i = 1; i < argc; ++i) {
        std::string arg = argv[i];
        if (arg == "--verbose" || arg == "-v") { a.verbose = true; }
        else if (arg == "--demo" || arg == "-d") { a.demo = true; }
        else if (arg == "--chat" || arg == "-C") { a.chatMode = true; }
        else if (arg == "--no-pretrain") { a.noPretrain = true; }
        else if (arg == "--batch" || arg == "-b") { a.batch = true; }
        else if (arg == "--no-color") { a.noColor = true; }
        else if ((arg == "--persona" || arg == "-p") && i + 1 < argc) {
            a.persona = argv[++i];
        } else if ((arg == "--cycles" || arg == "-c") && i + 1 < argc) {
            a.cycles = static_cast<size_t>(std::stoul(argv[++i]));
        } else if ((arg == "--name" || arg == "-n") && i + 1 < argc) {
            a.name = argv[++i];
        } else if ((arg == "--script" || arg == "-s") && i + 1 < argc) {
            a.script = argv[++i];
        } else if ((arg == "--eval" || arg == "-e") && i + 1 < argc) {
            a.eval = argv[++i];
        } else if ((arg == "--monitor" || arg == "-m") && i + 1 < argc) {
            a.monitorPort = std::stoi(argv[++i]);
        } else if (arg == "--version" || arg == "-V") {
#ifndef COG0_VERSION
#define COG0_VERSION "3.2.0"
#endif
            std::cout << "cog0 " << COG0_VERSION << "\n";
            std::exit(0);
        } else if (arg == "--help" || arg == "-h") {
            std::cout <<
                "cog0 — Standalone Agent-Zero C++ application\n"
                "\n"
                "Usage: cog0 [options]\n"
                "\n"
                "Options:\n"
                "  -v, --verbose          Enable debug logging\n"
                "  -d, --demo             Run built-in demo and exit\n"
                "  -C, --chat             Launch direct natural-language chat shell (OpenPsi/GHOST/Eva)\n"
                "  -p, --persona <mode>   Set initial persona (default|psi|ghost|eva|full)\n"
                "      --no-pretrain      Skip startup cartridge pretraining in --chat mode\n"
                "  -c, --cycles <N>       Run N cognitive cycles then exit\n"
                "  -n, --name <name>      Set agent name (default: cog0)\n"
                "  -s, --script <file>    Execute commands from a script file\n"
                "  -e, --eval <cmd>       Execute a single command and exit\n"
                "  -b, --batch            Emit JSON status after --script/--eval (no prompts)\n"
                "  -m, --monitor <port>   Start HTTP/WebSocket monitoring dashboard on <port>\n"
                "      --no-color         Disable ANSI colour output\n"
                "  -h, --help             Show this help\n"
                "\n"
                "Interactive commands:\n"
                "  goal <name> [desc]     Set a new goal\n"
                "  goals                  List all goals with priority and status\n"
                "  achieve <id|name>      Mark a goal as achieved\n"
                "  task <name> [desc]     Schedule a task (always succeeds)\n"
                "  percept <text>         Inject a text percept\n"
                "  knowledge <text>       Add factual knowledge to KnowledgeIntegrator\n"
                "  episode <type> <text>  Record an episodic memory\n"
                "  episodes [N]           List recent episodes (default: 10)\n"
                "  query <a> inherits <b> Query inheritance relation in AtomStore\n"
                "  prove <a> <b>          Backward-chain shortest inheritance/implication proof\n"
                "  link <inherits|similar|eval> ... Add a typed relational link\n"
                "  contradict <a> <b>     Assert a symbolic contradiction between concepts\n"
                "  physis [steps] [dt]    Advance differential truth-field physics engine\n"
                "  story [concept]        Step dual-hemisphere (story) <-> [world] logos\n"
                "  predict [K]            Read out top-K next concepts from generative logos\n"
                "  mode                   Show neuromodulation bus & active cognitive mode\n"
                "  ecan [steps]           Run ECAN attention rent & Hebbian importance spreading\n"
                "  evolve                 Run MOSES-style symbolic rule evolution demo\n"
                "  chat <message>         Run in-process C++ TinyCortexNN (or active persona) turn\n"
                "  converse <message>     Run vertical OpenPsi -> GHOST -> Eva -> AtomStore turn\n"
                "  persona [mode]         Show/set cognitive persona (default|psi|ghost|eva|full)\n"
                "  pretrain <sub|all> [E] Harvest AtomSpace traces & pretrain n-m-...-n cartridges\n"
                "  cortex-bank            Inspect per-subsystem n-m-...-n topologies & metrics\n"
                "  save-cartridge <s> <f> Save subsystem Action-Logic binary cartridge\n"
                "  load-cartridge <s> <f> Load subsystem Action-Logic binary cartridge\n"
                "  psi-status             Show OpenPsi urges, modulators, emotion & active goal\n"
                "  ghost-rule <t>|<p>=><r> Register a live GHOST dialogue rule\n"
                "  parse <sentence>       Link Grammar planar parse + ASCII arcs + RelEx/Atomese\n"
                "  ingest <sentence>      Link Grammar parse + RelEx AtomStore ingestion + SuReal\n"
                "  realize <concept>      SuReal English realization from AtomStore knowledge\n"
                "  learn-grammar <s1|s2>  Unsupervised MI + planar MST disjunct induction\n"
                "  verify-gen [repo_root] Run 4-source pure-C++ anti-mock & generativity audit\n"
                "  train-cortex <q> => <a> Online-train TinyCortexNN in-process\n"
                "  save-cortex <file>     Save TinyCortexNN binary checkpoint\n"
                "  load-cortex <file>     Load TinyCortexNN binary checkpoint\n"
                "  analogy <a> <b> <c>    Holographic HRR analogy: a is to b as c is to ?\n"
                "  tokenize [iters]       WL-tokenize AtomStore & discover relational motifs\n"
                "  attend [spectral|dot]  Run position-wise spectral/dot self-attention pass\n"
                "  run [N]                Run N cognitive cycles (default: 1)\n"
                "  infer                  Run one forward-chaining inference pass\n"
                "  status                 Print agent status\n"
                "  atoms                  List all atoms in the store\n"
                "  save <file>            Save AtomStore snapshot to file\n"
                "  load <file>            Load AtomStore snapshot from file\n"
                "  export <file>          Export full agent state JSON (migration format)\n"
                "  import <file>          Import full agent state JSON (migration format)\n"
                "  monitor start [port]   Start monitoring server + /dashboard (default 8080)\n"
                "  monitor stop|status    Stop or inspect monitoring server\n"
                "  rule <name> if-exists <concept> then-add <concept>\n"
                "                         Add an inference rule\n"
                "  help                   Show this help\n"
                "  quit / exit            Exit the application\n"
                "\n"
                "Script file format (rc-style):\n"
                "  One command per line; lines starting with '#' are comments.\n"
                "  Example:\n"
                "    # My cog0 script\n"
                "    goal explore-world Explore the environment\n"
                "    percept sky is blue\n"
                "    task analyse-sky Analyse sky colour\n"
                "    run 5\n"
                "    status\n";
            std::exit(0);
        }
    }
    return a;
}

// -----------------------------------------------------------------------
// ANSI colour helpers — disabled when stdout is not a TTY or --no-color is set.
// All functions return plain strings when colour is off.

namespace col {
    static bool on = false;

    // Call once after argument parsing; forceOff=true from --no-color or --batch.
    inline void init(bool forceOff) {
        on = !forceOff && _cog0_stdout_is_tty();
    }

    inline std::string c(const char* code, const std::string& s) {
        if (!on) return s;
        return std::string(code) + s + "\033[0m";
    }

    inline std::string green     (const std::string& s) { return c("\033[0;32m", s); }
    inline std::string yellow    (const std::string& s) { return c("\033[0;33m", s); }
    inline std::string boldYellow(const std::string& s) { return c("\033[1;33m", s); }
    inline std::string boldCyan  (const std::string& s) { return c("\033[1;36m", s); }
    inline std::string red       (const std::string& s) { return c("\033[0;31m", s); }

    // The interactive REPL prompt string.
    inline std::string prompt() { return boldCyan("cog0>") + " "; }
} // namespace col

// -----------------------------------------------------------------------
// Optional readline tab-completion (compiled in when COG0_HAVE_READLINE=1).

#ifdef COG0_HAVE_READLINE
static const char* const s_rlWords[] = {
    "achieve", "analogy", "atoms", "attend", "chat", "contradict", "converse", "cortex-bank",
    "ecan", "episode", "episodes", "evolve", "exit", "export", "ghost-rule", "goal", "goals",
    "help", "import", "infer", "ingest", "knowledge", "learn-grammar", "link", "load",
    "load-cartridge", "load-cortex", "mode", "monitor", "parse", "percept", "persona",
    "physis", "predict", "pretrain", "prove", "psi-status", "query", "quit", "realize",
    "rule", "run", "save", "save-cartridge", "save-cortex", "status", "story", "task",
    "tokenize", "train-cortex", "verify-gen", nullptr
};

static char* rl_generator(const char* text, int state) {
    static int    idx = 0;
    static size_t len = 0;
    if (state == 0) { idx = 0; len = std::strlen(text); }
    for (; s_rlWords[idx]; ) {
        const char* w = s_rlWords[idx++];
        if (std::strncmp(w, text, len) == 0) return ::strdup(w);
    }
    return nullptr;
}

static char** rl_completer(const char* text, int start, int /*end*/) {
    rl_attempted_completion_over = 1; // suppress default filename completion
    return start == 0 ? rl_completion_matches(text, rl_generator) : nullptr;
}
#endif // COG0_HAVE_READLINE

// -----------------------------------------------------------------------
// Demo scenario

void runDemo(Agent& agent) {
    logger().info("[Demo] Starting built-in demo scenario");
    std::cout << "\n=== cog0 Agent-Zero Demo ===\n\n";

    // 1. Set a goal
    std::cout << ">> Setting goal: 'learn-about-opencog'\n";
    agent.setGoal("learn-about-opencog",
                  "Understand the OpenCog cognitive architecture", 0.9);

    // 2. Build a small knowledge graph
    auto& store = agent.atomStore();
    auto opencog = store.addNode(AtomType::CONCEPT, "OpenCog");
    auto cogutil = store.addNode(AtomType::CONCEPT, "cogutil");
    auto atomspace = store.addNode(AtomType::CONCEPT, "AtomSpace");
    auto pln      = store.addNode(AtomType::CONCEPT, "PLN");
    auto cog0node = store.addNode(AtomType::CONCEPT, "cog0");

    // Inheritance hierarchy
    store.addLink(AtomType::INHERITANCE, {cogutil,  opencog})->setTV({0.9, 0.95});
    store.addLink(AtomType::INHERITANCE, {atomspace, opencog})->setTV({0.9, 0.95});
    store.addLink(AtomType::INHERITANCE, {pln,       opencog})->setTV({0.8, 0.9});
    store.addLink(AtomType::INHERITANCE, {cog0node,  opencog})->setTV({0.7, 0.85});

    // 3. Add percepts
    std::cout << ">> Injecting percepts…\n";
    agent.addPercept("environment", "OpenCog is a cognitive architecture", 0.9);
    agent.addPercept("environment", "AtomSpace is a hypergraph knowledge store", 0.85);
    agent.addPercept("user",        "Task: summarise key components",          0.95);

    // 4. Schedule tasks
    std::cout << ">> Scheduling tasks…\n";
    agent.scheduleTask("analyse-components",
                       "Analyse OpenCog components",
                       Priority::HIGH,
                       []() {
                           std::cout << "  [Task] Analysing OpenCog components… done\n";
                           return true;
                       });

    agent.scheduleTask("summarise-findings",
                       "Summarise key findings",
                       Priority::NORMAL,
                       []() {
                           std::cout << "  [Task] Summarising findings… done\n";
                           return true;
                       });

    agent.scheduleTask("update-knowledge",
                       "Update knowledge base with new facts",
                       Priority::LOW,
                       [&agent]() {
                           agent.atomStore().addNode(AtomType::CONCEPT,
                                                     "KnowledgeFact:cog0-is-standalone");
                           std::cout << "  [Task] Knowledge base updated… done\n";
                           return true;
                       });

    // 5. Run cognitive cycles
    std::cout << "\n>> Running 5 cognitive cycles…\n";
    agent.runCycles(5);

    // 6. Status
    std::cout << "\n" << agent.statusReport() << "\n";

    // 7. Reasoning query results
    auto& re = agent.reasoningEngine();
    std::cout << "=== Reasoning Queries ===\n";
    std::cout << "cogutil inherits OpenCog?  "
              << (re.queryInherits("cogutil", "OpenCog")  ? "yes" : "no") << "\n";
    std::cout << "pln inherits OpenCog?      "
              << (re.queryInherits("PLN", "OpenCog")       ? "yes" : "no") << "\n";
    std::cout << "AgentProperty:goal-driven present? "
              << (re.queryExists(AtomType::CONCEPT, "AgentProperty:goal-driven")
                      ? "yes" : "no") << "\n";

    std::cout << "\n=== Demo Complete ===\n";
}

// -----------------------------------------------------------------------
// Interactive CLI

void printHelp() {
    std::cout <<
        col::boldYellow("Commands:") << "\n"
        "  goal <name> [description]      Set a new goal\n"
        "  goals                          List all goals with priority and status\n"
        "  achieve <id|name>              Mark a goal as achieved\n"
        "  task <name> [description]      Schedule a task\n"
        "  percept <text>                 Inject a text percept\n"
        "  knowledge <text>               Add factual knowledge\n"
        "  episode <type> <content>       Record an episodic memory\n"
        "  episodes [N]                   List recent episodes (default: 10)\n"
        "  query <a> inherits <b>         Query inheritance relation\n"
        "  prove <a> <b>                  Backward-chain shortest inheritance/implication proof\n"
        "  link <inherits|similar> <a> <b>  Add binary relational link\n"
        "  link eval <pred> <a> <b>       Add Evaluation(pred, List(a, b))\n"
        "  contradict <a> <b>             Assert symbolic contradiction (repulsion)\n"
        "  physis [steps] [dt]            Step differential truth-field physics\n"
        "  story [concept]                Step (story) <-> [world] dual hemisphere\n"
        "  predict [K]                    Predict top-K next narrative concepts\n"
        "  mode                           Show neuromodulation hormones & cognitive mode\n"
        "  ecan [steps]                   Run ECAN attention rent & Hebbian spreading\n"
        "  evolve                         Run MOSES-style symbolic AST rule synthesis\n"
        "  chat <message>                 Run in-process TinyCortexNN (or active persona) turn\n"
        "  converse <message>             Run vertical OpenPsi -> GHOST -> Eva -> AtomStore turn\n"
        "  persona [default|psi|ghost|eva|full]\n"
        "                                 Show or switch active cognitive specialization\n"
        "  pretrain <sub|all> [epochs]    Pretrain n-m-...-n cartridge(s) from live AtomSpace\n"
        "  cortex-bank                    Show all 8 subsystem n-m-...-n topologies & accuracy\n"
        "  save-cartridge <sub> <file>    Save subsystem Action-Logic binary cartridge\n"
        "  load-cartridge <sub> <file>    Load subsystem Action-Logic binary cartridge\n"
        "  psi-status                     Show OpenPsi urges, modulators, emotion & goal\n"
        "  ghost-rule <topic> | <pat> => <reply>\n"
        "                                 Add a live GHOST dialogue rule\n"
        "  parse <sentence>               Link Grammar planar parse + ASCII arcs + RelEx/Atomese\n"
        "  ingest <sentence>              Link Grammar parse + AtomStore ingest + SuReal paraphrase\n"
        "  realize <concept>              SuReal surface realization from AtomStore knowledge\n"
        "  learn-grammar <s1> | <s2> ...  Unsupervised MI + planar MST disjunct grammar induction\n"
        "  verify-gen [repo_root]         Run 4-source pure-C++ anti-mock & generativity audit\n"
        "  train-cortex <q> => <a>        Online-train TinyCortexNN in-process\n"
        "  save-cortex <file>             Save TinyCortexNN binary checkpoint\n"
        "  load-cortex <file>             Load TinyCortexNN binary checkpoint\n"
        "  analogy <a> <b> <c>            Holographic HRR analogy (a:b :: c:?)\n"
        "  tokenize [wl_iters]            WL structural tokenization & motifs\n"
        "  attend [spectral|dot]          Run spectral/dot self-attention over graph\n"
        "  run [N]                        Run N cognitive cycles (default: 1)\n"
        "  infer                          Run one forward-chaining inference pass\n"
        "  status                         Print agent status\n"
        "  atoms                          List all atoms\n"
        "  save <file>                    Save AtomStore snapshot to file\n"
        "  load <file>                    Load AtomStore snapshot from file\n"
        "  export <file>                  Export full agent JSON state\n"
        "  import <file>                  Import full agent JSON state\n"
        "  monitor start [port]           Start HTTP/WS dashboard (default 8080)\n"
        "  monitor stop | status          Stop or check monitoring server\n"
        "  rule <name> if-exists <concept> then-add <concept>\n"
        "                                 Add an inference rule\n"
        "  help                           Show this help\n"
        "  quit / exit                    Exit\n";
}

// -----------------------------------------------------------------------
// executeCommand — dispatch a single line of text to agent operations.
// Returns false if the line requests quit/exit, true otherwise.
// When quiet=true (batch mode) stdout output from commands is suppressed.

bool executeCommand(const std::string& line,
                    std::unique_ptr<Agent>& agentPtr,
                    std::unique_ptr<MonitoringServer>& monitor,
                    bool quiet = false) {
    Agent& agent = *agentPtr;
    std::istringstream iss(line);
    std::string cmd;
    iss >> cmd;
    if (cmd.empty() || cmd[0] == '#') return true; // blank line or comment

    // lower-case cmd
    std::transform(cmd.begin(), cmd.end(), cmd.begin(),
                   [](unsigned char c) { return std::tolower(c); });

    if (cmd == "quit" || cmd == "exit") {
        return false;
    } else if (cmd == "help") {
        if (!quiet) printHelp();
    } else if (cmd == "status") {
        if (!quiet) std::cout << agent.statusReport();
    } else if (cmd == "atoms") {
        if (!quiet) {
            auto& store = agent.atomStore();
            std::cout << col::boldYellow("=== Atoms in store (size="
                      + std::to_string(store.size()) + ") ===") << "\n";
            for (auto t : {AtomType::CONCEPT, AtomType::PREDICATE, AtomType::INHERITANCE,
                            AtomType::SIMILARITY, AtomType::IMPLICATION,
                            AtomType::EVALUATION, AtomType::STATE}) {
                auto atoms = store.getByType(t);
                for (const auto& a : atoms)
                    std::cout << "  " << a->toStr() << "\n";
            }
        }
    } else if (cmd == "goal") {
        std::string name, rest;
        iss >> name;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (name.empty()) { std::cerr << col::red("Usage: goal <name> [desc]") << "\n"; return true; }
        auto g = agent.setGoal(name, rest);
        if (!quiet) std::cout << col::green("Goal set: ") << g->toStr() << "\n";
    } else if (cmd == "goals") {
        if (!quiet) {
            const auto& goals = agent.taskManager().goals();
            if (goals.empty()) {
                std::cout << col::yellow("No goals set.") << "\n";
            } else {
                std::cout << col::boldYellow("=== Goals (" + std::to_string(goals.size()) + ") ===") << "\n";
                for (const auto& g : goals) {
                    std::string status = g->achieved ? col::green("[achieved]") : col::yellow("[active]");
                    std::cout << "  " << status << " [prio=" << g->priority << "] "
                              << g->name;
                    if (!g->description.empty())
                        std::cout << " — " << g->description;
                    std::cout << "\n";
                }
            }
        }
    } else if (cmd == "task") {
        std::string name, rest;
        iss >> name;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (name.empty()) { std::cerr << col::red("Usage: task <name> [desc]") << "\n"; return true; }
        auto t = agent.scheduleTask(name, rest, Priority::NORMAL,
                                     [name, quiet]() {
                                         if (!quiet)
                                             std::cout << "  [Task] " << name << " executed\n";
                                         return true;
                                     });
        if (!quiet) std::cout << col::green("Task scheduled: ") << t->toStr() << "\n";
    } else if (cmd == "percept") {
        std::string rest;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (rest.empty()) { std::cerr << col::red("Usage: percept <text>") << "\n"; return true; }
        agent.addPercept("cli", rest, 0.7);
        if (!quiet) std::cout << col::green("Percept injected.") << "\n";
    } else if (cmd == "run") {
        size_t n = 1;
        iss >> n;
        if (n == 0) n = 1;
        if (!quiet) std::cout << col::yellow("Running " + std::to_string(n) + " cycle(s)…") << "\n";
        agent.runCycles(n);
        if (!quiet)
            std::cout << col::green("Done.") << " Total cycles: "
                      << agent.cognitiveLoop().cycleCount() << "\n";
    } else if (cmd == "infer") {
        auto results = agent.reasoningEngine().runCycle();
        if (!quiet) {
            size_t fired = 0;
            for (const auto& r : results) if (r.fired) ++fired;
            std::cout << col::boldYellow("=== Inference pass (" + std::to_string(results.size())
                      + " rules, " + std::to_string(fired) + " fired) ===") << "\n";
            for (const auto& r : results) {
                if (r.fired)
                    std::cout << "  " << col::green("fired") << "  " << r.ruleName;
                else
                    std::cout << "  " << col::yellow("skip ") << "  " << r.ruleName;
                if (!r.notes.empty()) std::cout << "  (" << r.notes << ")";
                std::cout << "\n";
            }
            if (results.empty())
                std::cout << col::yellow("  No rules registered.") << "\n";
        }
    } else if (cmd == "save") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: save <file>") << "\n"; return true; }
        if (agent.atomStore().saveToFile(path)) {
            if (!quiet) std::cout << col::green("Snapshot saved to: ") << path << "\n";
        } else {
            std::cerr << col::red("save: failed to write '" + path + "'") << "\n";
        }
    } else if (cmd == "load") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: load <file>") << "\n"; return true; }
        if (agent.atomStore().loadFromFile(path)) {
            if (!quiet)
                std::cout << col::green("Snapshot loaded from: ") << path
                          << " (" << agent.atomStore().size() << " atoms)\n";
        } else {
            std::cerr << col::red("load: failed to read '" + path + "'") << "\n";
        }
    } else if (cmd == "rule") {
        // Syntax: rule <name> if-exists <concept> then-add <concept>
        std::string ruleName, ifKw, concept1, thenKw, concept2;
        iss >> ruleName >> ifKw >> concept1 >> thenKw >> concept2;
        if (ruleName.empty() || ifKw != "if-exists" || concept1.empty() ||
                thenKw != "then-add" || concept2.empty()) {
            std::cerr << col::red("Usage: rule <name> if-exists <concept> then-add <concept>") << "\n";
            return true;
        }
        agent.reasoningEngine().addRule(
            ruleName,
            [concept1](const AtomStore& store) {
                return store.getNode(AtomType::CONCEPT, concept1) != nullptr;
            },
            [concept2](AtomStore& store) {
                store.addNode(AtomType::CONCEPT, concept2);
            });
        if (!quiet) std::cout << col::green("Rule added: ") << ruleName << "\n";
    } else if (cmd == "achieve") {
        std::string target;
        iss >> target;
        if (target.empty()) { std::cerr << col::red("Usage: achieve <goal-id|goal-name>") << "\n"; return true; }
        bool achieved = false;
        // Try numeric goal ID first, then match by name
        bool allDigits = std::all_of(target.begin(), target.end(),
                                     [](unsigned char c) { return std::isdigit(c) != 0; });
        if (allDigits) {
            achieved = agent.taskManager().achieveGoal(static_cast<size_t>(std::stoul(target)));
        }
        if (!achieved) {
            for (const auto& g : agent.taskManager().goals()) {
                if (g->name == target) {
                    achieved = agent.taskManager().achieveGoal(g->id);
                    break;
                }
            }
        }
        if (achieved) {
            if (!quiet) std::cout << col::green("Goal achieved: ") << target << "\n";
        } else {
            std::cerr << col::red("achieve: goal not found: " + target) << "\n";
        }
    } else if (cmd == "knowledge") {
        std::string rest;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (rest.empty()) { std::cerr << col::red("Usage: knowledge <text>") << "\n"; return true; }
        size_t id = agent.addKnowledge(rest);
        if (!quiet) std::cout << col::green("Knowledge added (#" + std::to_string(id) + ").") << "\n";
    } else if (cmd == "episode") {
        std::string epType, rest;
        iss >> epType;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (epType.empty() || rest.empty()) {
            std::cerr << col::red("Usage: episode <type> <content>") << "\n";
            return true;
        }
        size_t id = agent.recordEpisode(epType, rest, 0.7);
        if (!quiet) std::cout << col::green("Episode recorded (#" + std::to_string(id) + ").") << "\n";
    } else if (cmd == "episodes") {
        if (!quiet) {
            size_t n = 10;
            iss >> n;
            if (n == 0) n = 10;
            auto eps = agent.episodicMemory().recentEpisodes(n);
            if (eps.empty()) {
                std::cout << col::yellow("No episodes recorded.") << "\n";
            } else {
                std::cout << col::boldYellow("=== Recent Episodes (" + std::to_string(eps.size()) + ") ===") << "\n";
                for (const auto& ep : eps) {
                    std::cout << "  [#" << ep->id << " " << ep->type
                              << " imp=" << ep->importance << "] " << ep->content << "\n";
                }
            }
        }
    } else if (cmd == "query") {
        std::string a, rel, b;
        iss >> a >> rel >> b;
        if (a.empty() || rel != "inherits" || b.empty()) {
            std::cerr << col::red("Usage: query <child> inherits <parent>") << "\n";
            return true;
        }
        bool ok = agent.reasoningEngine().queryInherits(a, b, /*transitive=*/true);
        if (!quiet) std::cout << a << " inherits " << b << ": " << (ok ? col::green("yes") : col::yellow("no")) << "\n";
    } else if (cmd == "prove") {
        std::string a, b;
        iss >> a >> b;
        if (a.empty() || b.empty()) {
            std::cerr << col::red("Usage: prove <child> <parent>") << "\n";
            return true;
        }
        auto proof = agent.reasoningEngine().proveInherits(a, b);
        if (!quiet) {
            if (!proof.proved) {
                std::cout << col::yellow("Not proved: ") << a << " -> " << b << "\n";
            } else {
                std::cout << col::green("PROVED: ") << a << " -> " << b
                          << " (s=" << proof.strength << ", c=" << proof.confidence
                          << ", hops=" << proof.steps.size() << ")\n";
                for (size_t i = 0; i < proof.steps.size(); ++i) {
                    std::cout << "  " << (i + 1) << ". " << proof.steps[i] << "\n";
                }
            }
        }
    } else if (cmd == "link") {
        std::string kind;
        iss >> kind;
        auto& st = agent.atomStore();
        if (kind == "inherits" || kind == "similar") {
            std::string a, b;
            iss >> a >> b;
            if (a.empty() || b.empty()) {
                std::cerr << col::red("Usage: link <inherits|similar> <a> <b>") << "\n";
                return true;
            }
            auto na = st.addNode(AtomType::CONCEPT, a);
            auto nb = st.addNode(AtomType::CONCEPT, b);
            AtomType lt = (kind == "inherits") ? AtomType::INHERITANCE : AtomType::SIMILARITY;
            auto lnk = st.addLink(lt, {na, nb});
            lnk->setTV(TruthValue{0.95, 0.95});
            if (!quiet) std::cout << col::green("Link added: ") << lnk->toStr() << "\n";
        } else if (kind == "eval") {
            std::string pred, a, b;
            iss >> pred >> a >> b;
            if (pred.empty() || a.empty() || b.empty()) {
                std::cerr << col::red("Usage: link eval <pred> <a> <b>") << "\n";
                return true;
            }
            auto np = st.addNode(AtomType::PREDICATE, pred);
            auto na = st.addNode(AtomType::CONCEPT, a);
            auto nb = st.addNode(AtomType::CONCEPT, b);
            auto ls = st.addLink(AtomType::LIST, {na, nb});
            auto ev = st.addLink(AtomType::EVALUATION, {np, ls});
            ev->setTV(TruthValue{0.95, 0.95});
            if (!quiet) std::cout << col::green("Link added: ") << ev->toStr() << "\n";
        } else {
            std::cerr << col::red("Usage: link <inherits|similar> <a> <b>  OR  link eval <pred> <a> <b>") << "\n";
        }
    } else if (cmd == "contradict") {
        std::string a, b;
        iss >> a >> b;
        if (a.empty() || b.empty()) {
            std::cerr << col::red("Usage: contradict <a> <b>") << "\n";
            return true;
        }
        auto& st = agent.atomStore();
        auto na = st.addNode(AtomType::CONCEPT, a);
        auto nb = st.addNode(AtomType::CONCEPT, b);
        auto cLink = st.assertContradiction(na, nb, 0.95);
        if (!quiet) std::cout << col::green("Contradiction asserted: ") << cLink->toStr() << "\n";
    } else if (cmd == "physis") {
        size_t steps = 5;
        double dt = 0.15;
        if (iss >> steps) {
            if (steps == 0) steps = 1;
            if (!(iss >> dt) || dt <= 0.0) dt = 0.15;
        }
        PhysisMetrics pm;
        for (size_t i = 0; i < steps; ++i) {
            pm = agent.atomStore().stepPhysics(dt);
        }
        if (!quiet) {
            std::cout << col::boldYellow("=== [world] Differential Physis ("
                      + std::to_string(steps) + " step(s), dt=" + std::to_string(dt) + ") ===") << "\n";
            std::cout << "  Atoms updated:         " << pm.atomsUpdated << "\n";
            std::cout << "  World coherence:       " << pm.coherence << "\n";
            std::cout << "  Contradiction tension: " << pm.contradictionTension << "\n";
            std::cout << "  Kinetic energy:        " << pm.kineticEnergy << "\n";
        }
    } else if (cmd == "story") {
        std::string focus;
        iss >> focus;
        auto m = agent.stepHemisphere(focus);
        if (!quiet) {
            std::cout << col::boldYellow("=== (story) <-> [world] Step #"
                      + std::to_string(m.stepNumber)
                      + (focus.empty() ? "" : (" [" + focus + "]")) + " ===") << "\n";
            std::cout << "  Cognitive mode:         " << col::boldCyan(cognitiveModeName(m.neuromodulation.mode)) << "\n";
            std::cout << "  Surprise (free energy): " << m.surprise << "\n";
            std::cout << "  Narrative coherence:    " << m.narrativeCoherence << "\n";
            std::cout << "  World coherence:        " << m.worldCoherence << "\n";
            std::cout << "  Contradiction tension:  " << m.contradictionTension << "\n";
            if (!m.dominantTheme.empty())
                std::cout << "  Dominant theme:         " << col::green(m.dominantTheme) << "\n";
            if (!m.topPrediction.empty())
                std::cout << "  Next prediction:        " << col::boldCyan(m.topPrediction) << "\n";
            if (m.hypothesesProposed > 0)
                std::cout << "  Abductive hypotheses:   +" << m.hypothesesProposed << " new HYPOTHESIS ImplicationLink(s)\n";
            if (m.hypothesesPromoted > 0)
                std::cout << "  Promoted hypotheses:    +" << m.hypothesesPromoted << " promoted to OBSERVED\n";
            if (m.echoActivated && !m.echoCounterpoint.empty())
                std::cout << "  Echo counterpoint:      " << col::yellow(m.echoCounterpoint) << " (anti-closure fibre probe)\n";
        }
    } else if (cmd == "predict") {
        size_t topK = 5;
        if (!(iss >> topK) || topK == 0) topK = 5;
        auto preds = agent.hemisphere().predictNext(topK);
        if (!quiet) {
            std::cout << col::boldYellow("=== Generative Logos Next-Concept Predictions ===") << "\n";
            if (preds.empty()) {
                std::cout << col::yellow("  No predictions available yet (run 'story <concept>' first).") << "\n";
            } else {
                for (const auto& p : preds) {
                    std::cout << "  " << col::boldCyan(p.conceptName)
                              << "  (resonance=" << p.similarity << ")\n";
                }
            }
        }
    } else if (cmd == "mode") {
        auto nm = agent.hemisphere().neuromodulation();
        if (!quiet) {
            std::cout << col::boldYellow("=== Neuromodulation Bus ===") << "\n";
            std::cout << "  Mode:           " << col::boldCyan(cognitiveModeName(nm.mode)) << "\n";
            std::cout << "  Norepinephrine: " << nm.norepinephrine << " (arousal / surprise)\n";
            std::cout << "  Cortisol:       " << nm.cortisol << " (contradiction stress)\n";
            std::cout << "  Dopamine:       " << nm.dopamine << " (coherence reward)\n";
            std::cout << "  Acetylcholine:  " << nm.acetylcholine << " (novelty / Echo drive)\n";
        }
    } else if (cmd == "ecan") {
        size_t steps = 1;
        if (!(iss >> steps) || steps == 0) steps = 1;
        EcanStepReport rep;
        for (size_t i = 0; i < steps; ++i) rep = agent.temporalAttention().stepECAN();
        if (!quiet) {
            std::cout << col::boldYellow("=== ECAN Attention Economics (" + std::to_string(steps) + " step(s)) ===") << "\n";
            std::cout << "  Atoms processed: " << rep.atomsProcessed << " | Links spread: " << rep.linksSpread << "\n";
            std::cout << "  STI before/after: " << rep.totalStiBefore << " -> " << rep.totalStiAfter
                      << " (rent=" << rep.rentCollected << ")\n";
        }
    } else if (cmd == "evolve") {
        std::string modeArg;
        iss >> modeArg;
        std::vector<EvolutionExample> ds;
        std::vector<std::string> varNames;
        std::string sourceDesc;

        auto liveConcepts = agent.atomStore().snapshotConcepts();
        if (modeArg != "demo" && liveConcepts.size() >= 4) {
            varNames = {"Strength", "Confidence", "STI"};
            for (const auto& c : liveConcepts) {
                double target = (c.strength * c.confidence >= 0.55 && c.sti >= 0.30) ? 1.0 : 0.0;
                ds.push_back({{c.strength, c.confidence, c.sti}, target});
            }
            sourceDesc = "live AtomStore (" + std::to_string(ds.size()) + " concepts)";
        } else {
            varNames = {"SignalA", "SignalB"};
            ds = {
                {{0.0, 0.0}, 0.0}, {{0.0, 1.0}, 0.0},
                {{1.0, 0.0}, 0.0}, {{1.0, 1.0}, 1.0}
            };
            sourceDesc = "2-input boolean benchmark (add >=4 concepts to evolve over live AtomStore)";
        }
        SymbolicEvolver evolver;
        auto res = evolver.evolve(ds, varNames);
        if (!quiet) {
            std::cout << col::boldYellow("=== MOSES Symbolic Rule Evolution [" + sourceDesc + "] ===") << "\n";
            std::cout << "  Best S-Expr: " << col::green(res.sExpression) << "\n";
            std::cout << "  MSE:         " << res.bestMse << " (generations=" << res.generationsRun << ")\n";
        }
    } else if (cmd == "analogy") {
        std::string a, b, c;
        iss >> a >> b >> c;
        if (a.empty() || b.empty() || c.empty()) {
            std::cerr << col::red("Usage: analogy <a> <b> <c>   (solves a:b :: c:?)") << "\n";
            return true;
        }
        HolographicEncoder enc(256);
        auto matches = enc.solveAnalogy(agent.atomStore(), a, b, c, 5);
        if (!quiet) {
            std::cout << col::boldYellow("=== Holographic Analogy (" + a + ":" + b + " :: " + c + ":?) ===") << "\n";
            if (matches.empty()) {
                std::cout << col::yellow("  No candidate concepts in store.") << "\n";
            } else {
                for (const auto& m : matches) {
                    std::cout << "  " << col::green(m.conceptName)
                              << "  (sim=" << m.similarity << ")\n";
                }
            }
        }
    } else if (cmd == "tokenize") {
        size_t iters = 2;
        if (!(iss >> iters)) iters = 2;
        GraphTokenizer tok(iters, 64);
        auto tg = tok.tokenize(agent.atomStore());
        if (!quiet) {
            std::cout << col::boldYellow("=== Relational Graph Tokenization (WL iters="
                      + std::to_string(iters) + ", tokens=" + std::to_string(tg.sequence.size())
                      + ", unique_motifs=" + std::to_string(tg.motifs.size()) + ") ===") << "\n";
            size_t shown = 0;
            for (const auto& m : tg.motifs) {
                if (shown++ >= 8) break;
                std::cout << "  [freq=" << m.frequency << "] " << m.signature;
                if (!m.exampleAtoms.empty()) std::cout << "  e.g. " << m.exampleAtoms[0];
                std::cout << "\n";
            }
        }
    } else if (cmd == "attend") {
        std::string modeStr;
        iss >> modeStr;
        AttentionMode mode = (modeStr == "dot")
            ? AttentionMode::DOT_PRODUCT_ROPE
            : AttentionMode::HOLOGRAPHIC_SPECTRAL;
        GraphTokenizer tok(2, 64);
        auto tg = tok.tokenize(agent.atomStore());
        if (!quiet) {
            if (tg.embeddings.empty()) {
                std::cout << col::yellow("AtomStore is empty; add atoms before running attention.") << "\n";
            } else {
                // Cap sequence preview at 32 tokens for crisp terminal display
                Seq seq = tg.embeddings;
                if (seq.size() > 32) seq.resize(32);
                CognitiveTransformBlock block(64, 4, 128, mode);
                auto attnOut = block.attention().forward(seq, false);
                auto blockOut = block.forward(seq, false);
                double avgNorm = 0.0;
                for (const auto& v : blockOut) avgNorm += l2Norm(v);
                avgNorm /= static_cast<double>(blockOut.size());
                std::cout << col::boldYellow(
                    std::string("=== CognitiveTransformBlock (")
                    + (mode == AttentionMode::HOLOGRAPHIC_SPECTRAL ? "HOLOGRAPHIC_SPECTRAL" : "DOT_PRODUCT_ROPE")
                    + ", seq=" + std::to_string(seq.size()) + ", dim=64) ===") << "\n";
                std::cout << "  Output mean L2 norm: " << avgNorm << "\n";
                if (!attnOut.weights.empty()) {
                    const auto& w0 = attnOut.weights[0];
                    size_t bestIdx = static_cast<size_t>(
                        std::max_element(w0.begin(), w0.end()) - w0.begin());
                    std::cout << "  Token[0] peak attention -> Token[" << bestIdx
                              << "] (weight=" << w0[bestIdx] << ")\n";
                }
            }
        }
    } else if (cmd == "chat") {
        std::string msg;
        std::getline(iss, msg);
        if (!msg.empty() && msg[0] == ' ') msg = msg.substr(1);
        if (msg.empty()) { std::cerr << col::red("Usage: chat <message>") << "\n"; return true; }
        if (agent.persona() != CognitivePersona::DEFAULT) {
            auto turn = agent.converseCognitive(msg, agent.persona());
            if (!quiet) {
                std::cout << col::boldCyan("[" + std::string(personaName(turn.persona)) + "] ")
                          << turn.reply << "\n";
                if (turn.persona == CognitivePersona::FULL) {
                    std::cout << col::yellow("  " + turn.eva.toTelemetryLine()) << "\n";
                    std::cout << col::yellow("  [ISA] ");
                    for (size_t i = 0; i < turn.actionLogicTrace.size(); ++i) {
                        if (i > 0) std::cout << " -> ";
                        std::cout << turn.actionLogicTrace[i];
                    }
                    std::cout << " (" << turn.elapsedMs << " ms)\n";
                }
            }
        } else {
            auto res = agent.chatLocal(msg);
            if (!quiet) {
                std::cout << col::boldCyan("[TinyCortexNN] ") << res.text << "\n";
                std::cout << col::yellow("  (" + std::to_string(res.generatedTokens.size())
                          + " tok, " + std::to_string(res.elapsedMs) + " ms, "
                          + std::to_string(static_cast<int>(res.tokensPerSec)) + " tok/s)") << "\n";
            }
        }
    } else if (cmd == "converse") {
        std::string msg;
        std::getline(iss, msg);
        if (!msg.empty() && msg[0] == ' ') msg = msg.substr(1);
        if (msg.empty()) { std::cerr << col::red("Usage: converse <message>") << "\n"; return true; }
        auto turn = agent.converseCognitive(msg, CognitivePersona::FULL);
        if (!quiet) {
            std::cout << col::boldCyan("[OpenPsi:" + turn.psi.emotionLabel
                      + " | GHOST:" + turn.ghost.matchedRuleId + "] ")
                      << turn.reply << "\n";
            std::cout << col::yellow("  " + turn.eva.toTelemetryLine()) << "\n";
            std::cout << col::yellow("  [ISA] ");
            for (size_t i = 0; i < turn.actionLogicTrace.size(); ++i) {
                if (i > 0) std::cout << " -> ";
                std::cout << turn.actionLogicTrace[i];
            }
            std::cout << " (" << turn.elapsedMs << " ms)\n";
        }
    } else if (cmd == "persona") {
        std::string mode;
        iss >> mode;
        if (mode.empty()) {
            if (!quiet) {
                std::cout << col::green("Active persona: ") << personaName(agent.persona()) << "\n";
            }
        } else {
            CognitivePersona p{};
            if (!parsePersona(mode, p)) {
                std::cerr << col::red("Usage: persona [default|psi|ghost|eva|full]") << "\n";
                return true;
            }
            agent.setPersona(p);
            if (!quiet) {
                std::cout << col::green("Switched cognitive persona to: ")
                          << personaName(agent.persona()) << "\n";
            }
        }
    } else if (cmd == "pretrain") {
        std::string target;
        size_t epochs = 40;
        iss >> target;
        if (target.empty()) {
            std::cerr << col::red("Usage: pretrain <atomspace|pln|ecan|moses|memory|psi|ghost|eva|all> [epochs]") << "\n";
            return true;
        }
        if (iss >> epochs) {
            if (epochs == 0) epochs = 1;
        }
        std::string lower = target;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        if (lower == "all") {
            auto reps = agent.pretrainAllSubsystems(epochs);
            if (!quiet) {
                std::cout << col::boldYellow("=== Pretrained All 8 Subsystem Cartridges (epochs="
                          + std::to_string(epochs) + ") ===") << "\n";
                for (const auto& r : reps) {
                    std::cout << "  " << subsystemName(r.subsystem)
                              << "  traces=" << r.tracesHarvested
                              << "  loss=" << r.initialLoss << " -> " << r.finalLoss
                              << "  acc=" << static_cast<int>(r.finalAcc * 100.0f) << "%"
                              << "  reconMSE=" << r.finalReconMse
                              << "  (" << r.elapsedMs << " ms)\n";
                }
            }
        } else {
            SubsystemId sub{};
            if (!parseSubsystemId(target, sub)) {
                std::cerr << col::red("Unknown subsystem '" + target + "'") << "\n";
                return true;
            }
            auto r = agent.pretrainSubsystem(sub, epochs);
            if (!quiet) {
                std::cout << col::green("Pretrained ") << subsystemName(r.subsystem)
                          << " (" << agent.cortexBank().net(sub).architectureString() << "): "
                          << r.tracesHarvested << " traces, loss="
                          << r.initialLoss << " -> " << r.finalLoss
                          << ", acc=" << static_cast<int>(r.finalAcc * 100.0f) << "%"
                          << ", reconMSE=" << r.finalReconMse
                          << " (" << r.elapsedMs << " ms)\n";
            }
        }
    } else if (cmd == "cortex-bank") {
        if (!quiet) std::cout << agent.cortexBank().summaryReport();
    } else if (cmd == "save-cartridge") {
        std::string target, path;
        iss >> target >> path;
        SubsystemId sub{};
        if (target.empty() || path.empty() || !parseSubsystemId(target, sub)) {
            std::cerr << col::red("Usage: save-cartridge <subsystem> <file>") << "\n";
            return true;
        }
        if (agent.cortexBank().saveCartridge(sub, path)) {
            if (!quiet) std::cout << col::green("Saved ") << subsystemName(sub) << " cartridge: " << path << "\n";
        } else {
            std::cerr << col::red("save-cartridge: failed to write '" + path + "'") << "\n";
        }
    } else if (cmd == "load-cartridge") {
        std::string target, path;
        iss >> target >> path;
        SubsystemId sub{};
        if (target.empty() || path.empty() || !parseSubsystemId(target, sub)) {
            std::cerr << col::red("Usage: load-cartridge <subsystem> <file>") << "\n";
            return true;
        }
        if (agent.cortexBank().loadCartridge(sub, path)) {
            if (!quiet) {
                std::cout << col::green("Loaded ") << subsystemName(sub) << " cartridge: " << path
                          << " (" << agent.cortexBank().net(sub).architectureString()
                          << ", " << agent.cortexBank().net(sub).paramCount() << " params)\n";
            }
        } else {
            std::cerr << col::red("load-cartridge: failed to read '" + path + "'") << "\n";
        }
    } else if (cmd == "psi-status") {
        if (!quiet) std::cout << agent.openPsi().statusReport();
    } else if (cmd == "ghost-rule") {
        std::string rest;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        auto bar = rest.find('|');
        auto sep = rest.find("=>");
        if (bar == std::string::npos || sep == std::string::npos || sep < bar) {
            std::cerr << col::red("Usage: ghost-rule <topic> | <pattern> => <response>") << "\n";
            return true;
        }
        auto trim = [](std::string s) {
            size_t b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return std::string();
            size_t e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        };
        GhostRule r;
        r.topic            = trim(rest.substr(0, bar));
        r.pattern          = trim(rest.substr(bar + 1, sep - bar - 1));
        r.responseTemplate = trim(rest.substr(sep + 2));
        r.priority         = 3.0f;
        if (r.topic.empty() || r.pattern.empty() || r.responseTemplate.empty()) {
            std::cerr << col::red("Usage: ghost-rule <topic> | <pattern> => <response>") << "\n";
            return true;
        }
        agent.ghost().addRule(r);
        if (!quiet) {
            std::cout << col::green("Registered GHOST rule [") << r.topic << "] '"
                      << r.pattern << "' => '" << r.responseTemplate << "'\n";
        }
    } else if (cmd == "verify-gen") {
        std::string rootPath;
        iss >> rootPath;
        auto rep = GenerativeVerifier::verifyAll(agent, rootPath);
        if (!quiet) {
            std::cout << rep.formatReport();
        }
    } else if (cmd == "parse" || cmd == "ingest") {
        std::string sent;
        std::getline(iss, sent);
        if (!sent.empty() && sent[0] == ' ') sent = sent.substr(1);
        if (sent.empty()) {
            std::cerr << col::red("Usage: " + cmd + " <sentence>") << "\n";
            return true;
        }
        AtomStore* targetStore = (cmd == "ingest") ? &agent.atomStore() : nullptr;
        auto nl = agent.linkGrammar().process(sent, targetStore);
        if (!quiet) {
            std::cout << col::boldYellow("=== Link Grammar Planar Parse (complete="
                      + std::string(nl.linkage.complete ? "yes" : "partial")
                      + ", planar=" + std::string(nl.linkage.verifyPlanarity() ? "yes" : "NO")
                      + ", cost=" + std::to_string(nl.linkage.totalCost)
                      + ", Matula=" + std::to_string(nl.linkage.matulaCode)
                      + ", " + std::to_string(nl.elapsedMs) + " ms) ===") << "\n";
            std::cout << nl.linkage.renderDiagram();
            std::cout << "  " << col::boldCyan("RelEx: ") << nl.relex.summary() << "\n";
            for (const auto& atm : nl.relex.atomeseForms) {
                std::cout << "  " << col::green("Atomese: ") << atm << "\n";
            }
            if (!nl.realizedParaphrase.empty()) {
                std::cout << "  " << col::yellow("SuReal: ") << nl.realizedParaphrase << "\n";
            }
            if (cmd == "ingest") {
                std::cout << col::green("Ingested " + std::to_string(nl.atomsIngested)
                          + " relation(s) into AtomStore.") << "\n";
            }
        }
    } else if (cmd == "realize") {
        std::string conceptName;
        iss >> conceptName;
        if (conceptName.empty()) {
            std::cerr << col::red("Usage: realize <concept>") << "\n";
            return true;
        }
        std::string text = SuRealGenerator::realizeConcept(agent.atomStore(), conceptName, 6);
        if (!quiet) {
            if (text.empty()) {
                std::cout << col::yellow("No relations found in AtomStore for '" + conceptName + "'.") << "\n";
            } else {
                std::cout << col::boldCyan("[SuReal] ") << text << "\n";
            }
        }
    } else if (cmd == "learn-grammar") {
        std::string rest;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        if (rest.empty()) {
            std::cerr << col::red("Usage: learn-grammar <sentence1> | <sentence2> | ...") << "\n";
            return true;
        }
        std::vector<std::string> corpus;
        size_t pos = 0;
        while (pos < rest.size()) {
            size_t bar = rest.find('|', pos);
            std::string piece = (bar == std::string::npos) ? rest.substr(pos) : rest.substr(pos, bar - pos);
            size_t b = piece.find_first_not_of(" \t\r\n");
            if (b != std::string::npos) {
                size_t e = piece.find_last_not_of(" \t\r\n");
                corpus.push_back(piece.substr(b, e - b + 1));
            }
            if (bar == std::string::npos) break;
            pos = bar + 1;
        }
        auto rep = agent.linkGrammar().learnCorpus(corpus, 1);
        if (!quiet) {
            std::cout << col::boldYellow("=== Unsupervised MI + Planar MST Grammar Induction ===") << "\n";
            std::cout << "  Sentences=" << rep.sentencesProcessed
                      << "  Tokens=" << rep.tokensObserved
                      << "  MST-Links=" << rep.linksInduced
                      << "  DisjunctsInstalled=" << rep.disjunctsInstalled
                      << "  DictVocab=" << agent.linkGrammar().dictionary().vocabularySize() << "\n";
            for (size_t i = 0; i < std::min<size_t>(6, rep.topDisjuncts.size()); ++i) {
                const auto& d = rep.topDisjuncts[i];
                std::cout << "    " << col::green(d.word) << " : " << d.disjunct.toString()
                          << "  (count=" << d.count << ", meanMI=" << d.meanMI << ")\n";
            }
        }
    } else if (cmd == "train-cortex") {
        std::string rest;
        std::getline(iss, rest);
        if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
        auto sep = rest.find("=>");
        if (sep == std::string::npos) {
            std::cerr << col::red("Usage: train-cortex <prompt> => <reply>") << "\n";
            return true;
        }
        auto trim = [](std::string s) {
            size_t b = s.find_first_not_of(" \t\r\n");
            if (b == std::string::npos) return std::string();
            size_t e = s.find_last_not_of(" \t\r\n");
            return s.substr(b, e - b + 1);
        };
        std::string prompt = trim(rest.substr(0, sep));
        std::string reply  = trim(rest.substr(sep + 2));
        if (prompt.empty() || reply.empty()) {
            std::cerr << col::red("Usage: train-cortex <prompt> => <reply>") << "\n";
            return true;
        }
        std::string ws = agent.buildWorldSummary(6);
        double loss = agent.tinyCortex().trainPairWithReplay(ws, {}, prompt, reply, 40, 8e-3f);
        if (!quiet) {
            std::cout << col::green("Trained TinyCortexNN (40 replay epochs, mean CE loss=")
                      << loss << ")\n";
        }
    } else if (cmd == "save-cortex") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: save-cortex <file>") << "\n"; return true; }
        if (agent.tinyCortex().saveCheckpoint(path)) {
            if (!quiet) std::cout << col::green("TinyCortexNN checkpoint saved: ") << path << "\n";
        } else {
            std::cerr << col::red("save-cortex: failed to write '" + path + "'") << "\n";
        }
    } else if (cmd == "load-cortex") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: load-cortex <file>") << "\n"; return true; }
        if (agent.tinyCortex().loadCheckpoint(path)) {
            if (!quiet) {
                std::cout << col::green("TinyCortexNN checkpoint loaded: ") << path
                          << " (" << agent.tinyCortex().paramCount() << " params)\n";
            }
        } else {
            std::cerr << col::red("load-cortex: failed to read '" + path + "'") << "\n";
        }
    } else if (cmd == "export") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: export <file>") << "\n"; return true; }
        std::ofstream fs(path);
        if (!fs.is_open()) {
            std::cerr << col::red("export: failed to write '" + path + "'") << "\n";
        } else {
            fs << agent.serialize() << "\n";
            if (!quiet) std::cout << col::green("Agent state exported to: ") << path << "\n";
        }
    } else if (cmd == "import") {
        std::string path;
        iss >> path;
        if (path.empty()) { std::cerr << col::red("Usage: import <file>") << "\n"; return true; }
        std::ifstream fs(path);
        if (!fs.is_open()) {
            std::cerr << col::red("import: failed to read '" + path + "'") << "\n";
        } else {
            std::ostringstream buf;
            buf << fs.rdbuf();
            bool wasMonitoring = (monitor && monitor->running());
            uint16_t prevPort  = wasMonitoring ? monitor->port() : 0;
            if (monitor) { monitor->stop(); monitor.reset(); }
            agentPtr = Agent::deserialize(buf.str());
            if (wasMonitoring) {
                monitor = std::make_unique<MonitoringServer>(
                    agentPtr->atomStorePtr(), agentPtr->cognitiveLoopPtr(), prevPort);
                Agent* rawA = agentPtr.get();
                monitor->setExtraMetricsHook([rawA]() { return rawA->hemisphereMetricsJson(); });
                monitor->enableWebSocket(true);
                monitor->start();
            }
            if (!quiet) {
                std::cout << col::green("Agent state imported from: ") << path
                          << " (name=" << agentPtr->name()
                          << ", atoms=" << agentPtr->atomStore().size() << ")\n";
            }
        }
    } else if (cmd == "monitor") {
        std::string sub;
        iss >> sub;
        if (sub == "start") {
            uint16_t port = 8080;
            int p = 8080;
            if (iss >> p && p >= 0 && p <= 65535) port = static_cast<uint16_t>(p);
            if (monitor && monitor->running()) {
                if (!quiet) std::cout << col::yellow("MonitoringServer already running on port "
                                                     + std::to_string(monitor->port())) << "\n";
            } else {
                monitor = std::make_unique<MonitoringServer>(
                    agent.atomStorePtr(), agent.cognitiveLoopPtr(), port);
                Agent* rawA = &agent;
                monitor->setExtraMetricsHook([rawA]() { return rawA->hemisphereMetricsJson(); });
                monitor->enableWebSocket(true);
                monitor->start();
                for (int i = 0; i < 20 && monitor->port() == 0; ++i)
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                if (!quiet) {
                    std::cout << col::green("MonitoringServer listening on http://localhost:")
                              << monitor->port() << "/dashboard\n";
                }
            }
        } else if (sub == "stop") {
            if (monitor && monitor->running()) {
                monitor->stop();
                monitor.reset();
                if (!quiet) std::cout << col::green("MonitoringServer stopped.") << "\n";
            } else {
                if (!quiet) std::cout << col::yellow("MonitoringServer is not running.") << "\n";
            }
        } else if (sub == "status" || sub.empty()) {
            if (!quiet) {
                if (monitor && monitor->running()) {
                    std::cout << col::green("MonitoringServer running")
                              << " on port " << monitor->port()
                              << " (ws_clients=" << monitor->webSocketClientCount() << ")\n";
                } else {
                    std::cout << col::yellow("MonitoringServer stopped.") << "\n";
                }
            }
        } else {
            std::cerr << col::red("Usage: monitor <start [port]|stop|status>") << "\n";
        }
    } else {
        std::cerr << col::red("Unknown command: ") << cmd << ". Type 'help'.\n";
    }
    return true;
}

// -----------------------------------------------------------------------
// jsonEscapeString — escape a string value for inclusion in a JSON literal.

static std::string jsonEscapeString(const std::string& s) {
    std::string r;
    r.reserve(s.size());
    for (char c : s) {
        if      (c == '"')  { r += "\\\""; }
        else if (c == '\\') { r += "\\\\"; }
        else if (c == '\n') { r += "\\n";  }
        else                 { r += c;      }
    }
    return r;
}

// -----------------------------------------------------------------------
// batchStatusJson — emit a JSON object with the current agent status.
// Used by --batch mode for programmatic consumption.

std::string batchStatusJson(Agent& agent) {
    std::ostringstream j;
    j << "{\n";
    j << "  \"status\": \"ok\",\n";
    j << "  \"agent\": \"" << jsonEscapeString(agent.name()) << "\",\n";
    j << "  \"cycles\": " << agent.cognitiveLoop().cycleCount() << ",\n";
    j << "  \"atoms\": " << agent.atomStore().size() << ",\n";

    // pending tasks count from taskManager
    j << "  \"tasks_pending\": " << agent.taskManager().pendingCount() << ",\n";

    // goals list
    j << "  \"goals\": [";
    const auto& goals = agent.taskManager().goals();
    for (size_t i = 0; i < goals.size(); ++i) {
        if (i) j << ", ";
        j << "\"" << jsonEscapeString(goals[i]->name) << "\"";
    }
    j << "],\n";

    // rules count
    j << "  \"rules\": " << agent.reasoningEngine().rules().size() << "\n";
    j << "}\n";
    return j.str();
}

// -----------------------------------------------------------------------
// runScript — execute commands from an rc-style script file.
// Lines beginning with '#' are comments and are ignored.
// Returns 0 on success, 1 if the file could not be opened.

int runScript(const std::string& path,
              std::unique_ptr<Agent>& agent,
              std::unique_ptr<MonitoringServer>& monitor,
              bool batch = false) {
    std::ifstream fs(path);
    if (!fs.is_open()) {
        std::cerr << "cog0: cannot open script: " << path << "\n";
        return 1;
    }
    if (!batch)
        std::cout << "cog0 executing script: " << path << "\n";
    std::string line;
    while (std::getline(fs, line)) {
        // Echo non-comment, non-blank lines so the user sees what ran
        if (!line.empty() && line[0] != '#') {
            if (!batch)
                std::cout << col::prompt() << line << "\n";
            if (!executeCommand(line, agent, monitor, batch)) break;
        }
    }
    return 0;
}

// -----------------------------------------------------------------------
// chatLoop — direct conversational shell (plain text chats directly; /cmd for controls)

void printChatShellHelp() {
    std::cout << col::boldYellow("Chat Shell Shortcuts (type plain text to talk directly to cog0):") << "\n"
              << "  /psi                           Show OpenPsi urges, modulators, emotion & goal\n"
              << "  /bank                          Show all 8 n-m-...-n subsystem cartridges\n"
              << "  /persona [default|psi|ghost|eva|full]\n"
              << "                                 Show or switch active cognitive specialization\n"
              << "  /teach <prompt> => <reply>     Online-train in-process TinyCortexNN with replay\n"
              << "  /rule <topic> | <pat> => <r>   Register a live GHOST dialogue rule\n"
              << "  /prove <a> <b>                 Backward-chain shortest inheritance proof\n"
              << "  /parse <sentence>              Link Grammar planar parse + ASCII arcs + RelEx\n"
              << "  /ingest <sentence>             Link Grammar parse + AtomStore ingest + SuReal\n"
              << "  /realize <concept>             SuReal English realization from AtomStore\n"
              << "  /learn-grammar <s1> | <s2>     Unsupervised MI + planar MST grammar induction\n"
              << "  /atoms                         List atoms in AtomStore\n"
              << "  /pretrain [epochs]             Re-pretrain all 8 cartridges from live AtomStore\n"
              << "  /verify [repo_root]            Run pure-C++ 4-source GenerativeVerifier\n"
              << "  /cmd <repl-command>            Execute any cog0 REPL command (save, load, ecan, ...)\n"
              << "  /help                          Show this shortcut list\n"
              << "  /quit  (or /exit, Ctrl-D)      Exit chat shell\n";
}

void chatLoop(std::unique_ptr<Agent>& agent,
              std::unique_ptr<MonitoringServer>& monitor,
              bool pretrainOnStart) {
    if (agent->persona() == CognitivePersona::DEFAULT) {
        agent->setPersona(CognitivePersona::FULL);
    }

    std::cout << col::boldCyan("============================================================") << "\n";
    std::cout << col::boldCyan("  cog0 Native C++ Conversational Shell (Zero Python)") << "\n";
    std::cout << col::boldCyan("  Persona: ") << col::green(personaName(agent->persona()))
              << col::boldCyan("  |  Stack: ") << "OpenPsi -> GHOST -> Eva -> AtomStore + TinyCortexNN\n";
    if (pretrainOnStart) {
        auto reps = agent->pretrainAllSubsystems(30);
        double totalMs = 0.0, meanAcc = 0.0;
        for (const auto& r : reps) {
            totalMs += r.elapsedMs;
            meanAcc += r.finalAcc;
        }
        if (!reps.empty()) meanAcc /= static_cast<double>(reps.size());
        std::cout << col::boldCyan("  Cartridges: ") << col::green("8/8 n-m-...-n specialists ready ")
                  << "(acc=" << static_cast<int>(meanAcc * 100.0) << "%, "
                  << static_cast<int>(totalMs) << " ms)\n";
    }
    std::cout << col::yellow("  Type naturally to chat. Try: 'hello', 'Socrates is a Human',") << "\n";
    std::cout << col::yellow("  'Human is a Mortal', 'is Socrates a Mortal?', or '/help'.") << "\n";
    std::cout << col::boldCyan("============================================================") << "\n";

    auto dispatchLine = [&](const std::string& rawLine) -> bool {
        std::string clean = rawLine;
        if (clean.size() >= 3 &&
            static_cast<unsigned char>(clean[0]) == 0xEF &&
            static_cast<unsigned char>(clean[1]) == 0xBB &&
            static_cast<unsigned char>(clean[2]) == 0xBF) {
            clean.erase(0, 3);
        }
        size_t b = clean.find_first_not_of(" \t\r\n");
        if (b == std::string::npos) return true;
        size_t e = clean.find_last_not_of(" \t\r\n");
        std::string line = clean.substr(b, e - b + 1);

        if (line[0] == '/') {
            std::istringstream ss(line.substr(1));
            std::string scmd, rest;
            ss >> scmd;
            std::getline(ss, rest);
            if (!rest.empty() && rest[0] == ' ') rest = rest.substr(1);
            std::transform(scmd.begin(), scmd.end(), scmd.begin(),
                           [](unsigned char c) { return std::tolower(c); });

            if (scmd == "quit" || scmd == "exit" || scmd == "q") return false;
            if (scmd == "help" || scmd == "?") { printChatShellHelp(); return true; }
            if (scmd == "psi")      return executeCommand("psi-status", agent, monitor);
            if (scmd == "bank")     return executeCommand("cortex-bank", agent, monitor);
            if (scmd == "persona")  return executeCommand("persona " + rest, agent, monitor);
            if (scmd == "teach")    return executeCommand("train-cortex " + rest, agent, monitor);
            if (scmd == "rule")     return executeCommand("ghost-rule " + rest, agent, monitor);
            if (scmd == "prove")    return executeCommand("prove " + rest, agent, monitor);
            if (scmd == "atoms")    return executeCommand("atoms", agent, monitor);
            if (scmd == "pretrain") return executeCommand("pretrain all " + (rest.empty() ? "35" : rest), agent, monitor);
            if (scmd == "verify")   return executeCommand("verify-gen " + rest, agent, monitor);
            if (scmd == "cmd")      return executeCommand(rest, agent, monitor);
            // Allow any native cog0 command directly via /<command>
            return executeCommand(line.substr(1), agent, monitor);
        }

        // Plain text -> direct conversational turn using active persona
        if (agent->persona() == CognitivePersona::DEFAULT) {
            return executeCommand("chat " + line, agent, monitor);
        }
        auto turn = agent->converseCognitive(line, agent->persona());
        std::cout << col::boldCyan("cog0 [" + turn.psi.emotionLabel
                  + " | " + turn.ghost.matchedRuleId + "]> ")
                  << turn.reply << "\n";
        if (turn.persona == CognitivePersona::FULL) {
            std::cout << col::yellow("  " + turn.eva.toTelemetryLine()) << "\n";
            std::cout << col::yellow("  [ISA] ");
            for (size_t i = 0; i < turn.actionLogicTrace.size(); ++i) {
                if (i > 0) std::cout << " -> ";
                std::cout << turn.actionLogicTrace[i];
            }
            std::cout << " (" << turn.elapsedMs << " ms)\n";
        }
        return true;
    };

    const std::string promptStr = col::green("you>") + " ";
#ifdef COG0_HAVE_READLINE
    char* raw;
    while ((raw = ::readline(promptStr.c_str())) != nullptr) {
        std::string line(raw);
        if (!line.empty()) ::add_history(raw);
        ::free(raw);
        if (!dispatchLine(line)) {
            std::cout << "Goodbye.\n";
            break;
        }
    }
    if (!raw) std::cout << "\n";
#else
    std::string line;
    while (true) {
        std::cout << promptStr << std::flush;
        if (!std::getline(std::cin, line)) {
            std::cout << "\n";
            break;
        }
        if (!dispatchLine(line)) {
            std::cout << "Goodbye.\n";
            break;
        }
    }
#endif
}

// -----------------------------------------------------------------------
// interactiveLoop

void interactiveLoop(std::unique_ptr<Agent>& agent,
                     std::unique_ptr<MonitoringServer>& monitor) {
    std::cout << col::boldCyan("cog0") << " agent '" << agent->name()
              << "' ready. Type " << col::yellow("'help'") << " for commands.\n";

#ifdef COG0_HAVE_READLINE
    rl_attempted_completion_function = rl_completer;
    char* raw;
    while ((raw = ::readline(col::prompt().c_str())) != nullptr) {
        std::string line(raw);
        if (!line.empty()) ::add_history(raw);
        ::free(raw);
        if (!executeCommand(line, agent, monitor)) {
            std::cout << "Goodbye.\n";
            break;
        }
    }
    if (!raw) std::cout << "\n"; // newline after EOF (Ctrl-D)
#else
    std::string line;
    while (true) {
        std::cout << col::prompt() << std::flush;
        if (!std::getline(std::cin, line)) {
            std::cout << "\n";
            break;
        }
        if (!executeCommand(line, agent, monitor)) {
            std::cout << "Goodbye.\n";
            break;
        }
    }
#endif
}

// -----------------------------------------------------------------------
// main

int main(int argc, char** argv) {
    CliArgs args = parseArgs(argc, argv);

    AgentConfig cfg;
    cfg.name    = args.name;
    cfg.verbose = args.verbose;

    // In batch or chat mode, suppress noisy INFO startup logs unless --verbose is set
    if (args.batch || (args.chatMode && !args.verbose)) logger().setLevel(LogLevel::WARN);

    // Colour: disabled in batch mode, when stdout is not a TTY, or by --no-color.
    col::init(args.noColor || args.batch);

    auto agent = std::make_unique<Agent>(cfg);
    if (!args.persona.empty()) {
        CognitivePersona p{};
        if (!parsePersona(args.persona, p)) {
            std::cerr << "cog0: unknown persona '" << args.persona
                      << "' (expected default|psi|ghost|eva|full)\n";
            return 1;
        }
        agent->setPersona(p);
    }
    std::unique_ptr<MonitoringServer> monitor;

    if (args.monitorPort >= 0 && args.monitorPort <= 65535) {
        monitor = std::make_unique<MonitoringServer>(
            agent->atomStorePtr(),
            agent->cognitiveLoopPtr(),
            static_cast<uint16_t>(args.monitorPort));
        Agent* rawA = agent.get();
        monitor->setExtraMetricsHook([rawA]() { return rawA->hemisphereMetricsJson(); });
        monitor->enableWebSocket(true);
        monitor->start();
        for (int i = 0; i < 20 && monitor->port() == 0; ++i)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        if (!args.batch) {
            std::cout << col::green("Monitoring dashboard active: http://localhost:")
                      << monitor->port() << "/dashboard\n";
        }
    }

    if (args.demo) {
        runDemo(*agent);
        if (monitor) monitor->stop();
        return 0;
    }

    if (!args.script.empty()) {
        int rc = runScript(args.script, agent, monitor, args.batch);
        if (args.batch) std::cout << batchStatusJson(*agent);
        if (monitor) monitor->stop();
        return rc;
    }

    if (!args.eval.empty()) {
        std::string eval = args.eval;
        size_t start = 0;
        while (start < eval.size()) {
            size_t sep = eval.find(';', start);
            std::string piece = (sep == std::string::npos)
                ? eval.substr(start)
                : eval.substr(start, sep - start);
            size_t b = piece.find_first_not_of(" \t\r\n");
            size_t e = piece.find_last_not_of(" \t\r\n");
            if (b != std::string::npos) {
                if (!executeCommand(piece.substr(b, e - b + 1), agent, monitor, args.batch))
                    break;
            }
            if (sep == std::string::npos) break;
            start = sep + 1;
        }
        if (args.batch) std::cout << batchStatusJson(*agent);
        if (monitor) monitor->stop();
        return 0;
    }

    if (args.cycles > 0) {
        logger().info("[main] Running " + std::to_string(args.cycles) + " cycles");
        agent->runCycles(args.cycles);
        std::cout << agent->statusReport();
        if (monitor) monitor->stop();
        return 0;
    }

    if (args.chatMode) {
        chatLoop(agent, monitor, !args.noPretrain);
        if (monitor) monitor->stop();
        return 0;
    }

    // Interactive mode
    interactiveLoop(agent, monitor);
    if (monitor) monitor->stop();
    return 0;
}
