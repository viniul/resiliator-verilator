// -*- mode: C++; c-file-style: "cc-mode" -*-
//
// DESCRIPTION: Verilator: Resiliator RTL bit names, checked against the design
//
// For every flip-flop: clear all flip-flops, flip only that one, and ask the design
// (check()) which RTL bit selects are 1. They must be exactly the names in the
// flip-flop's entry in g_flop_rtl_names, which lists merged registers as "a = b".
//
// This file ONLY is placed under the Creative Commons Public Domain.
// SPDX-License-Identifier: CC0-1.0

#include "svdpi.h"

#include <verilated.h>

#include <algorithm>
#include <cstdio>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "Vt_resiliator_names_types.h"
#include "Vt_resiliator_names_types__Dpi.h"
#include "Vt_resiliator_names_types__Syms.h"
#include "resiliator_flops.h"

// State the Resiliator instrumentation in the model expects from its testbench
std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;
int g_cycle_log = 0;
bool g_eval_posedge = true;
bool g_test_if_nba_executed = false;
bool g_nba_executed = false;

static std::vector<std::string> s_hits;
void hit(const char* name) { s_hits.emplace_back(name); }

static std::vector<std::string> splitNames(const std::string& names) {
    std::vector<std::string> out;
    size_t start = 0;
    for (size_t sep; (sep = names.find(" = ", start)) != std::string::npos; start = sep + 3) {
        out.push_back(names.substr(start, sep - start));
    }
    out.push_back(names.substr(start));
    std::sort(out.begin(), out.end());
    return out;
}

int main(int argc, char** argv) {
    const std::unique_ptr<VerilatedContext> contextp{new VerilatedContext};
    contextp->commandArgs(argc, argv);
    const std::unique_ptr<Vt_resiliator_names_types> topp{
        new Vt_resiliator_names_types{contextp.get()}};
    topp->eval();
    std::vector<FlipFlop> flops = get_flops(topp->rootp->vlSymsp);
    svSetScope(svGetScopeFromName("TOP.t"));

    size_t named = 0;
    while (g_flop_rtl_names[named]) ++named;
    if (named != flops.size()) {
        printf("%%Error: %zu names for %zu flip-flops\n", named, flops.size());
        return 1;
    }
    size_t bad = 0;
    size_t merged = 0;
    for (size_t i = 0; i < flops.size(); ++i) {
        for (FlipFlop& ff : flops) {
            if ((*ff.addr >> ff.bit_index) & 1) ff.flip();
        }
        flops[i].flip();
        s_hits.clear();
        check();
        std::sort(s_hits.begin(), s_hits.end());
        const std::vector<std::string> names = splitNames(g_flop_rtl_names[i]);
        if (names.size() > 1) ++merged;
        if (s_hits != names) {
            if (bad++ < 20) {
                printf("%%Error: flip-flop %zu is named %s, design says:", i,
                       g_flop_rtl_names[i]);
                for (const std::string& hitName : s_hits) printf(" %s", hitName.c_str());
                printf("\n");
            }
        }
    }
    printf("%zu flip-flops checked, %zu mismatches\n", flops.size(), bad);
    printf("%zu flip-flops hold several registers\n", merged);
    topp->final();
    return bad != 0;
}
