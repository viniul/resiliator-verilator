// -*- mode: C++; c-file-style: "cc-mode" -*-

#ifndef VERILATOR_RESILIATOR_H_
#define VERILATOR_RESILIATOR_H_

#include "V3File.h"

namespace Resiliator {

    // Maximum number of NBA targets that were logged in a single LOG_READS.
    // Set to correct value in V3EmitCFunc.h
    extern std::atomic<int> maxEmittedTargets;

    // Number of Flip-flops that are targets for the FI campaign
    extern int numFlops;

    // Called after the LOG_READS/LOG_WRITEs were emitted; uses maxEmittedTargets
    void emitLogLogic();
    // Helpers
    void emitLogLogicHeader();
    void emitLogLogicSource();

    // Code that can hash NBA targets from contiguous memory
    void emitHashLogic(
        std::unordered_map<AstNodeModule*, std::vector<AstVar*>> sortedVars);

    struct FlopOfps {
        V3OutCFile* h;   // resiliator_flops.h
        V3OutCFile* cpp; // resiliator_flops.cpp
        V3OutCFile* map; // resiliator_log_map.cpp
        V3OutCFile* names; // resiliator_flop_names.cpp
    };

    std::string rtlBitSuffix(AstNodeDType* dtypep, int bit);
    void emitFFRecurse(const AstVar* varp, const std::string& curStr,
                      AstNodeDType* dtypep, int& numFlops, FlopOfps& ofps,
                      const std::vector<std::string>& names, size_t& nameIdx);

    // Record on vscp's variable the bits that 'assignp' writes, and the name of the
    // signal it assigns in the module containing it
    void recordWrite(const AstNodeAssign* assignp, AstVarScope* vscp);
    // RTL bit names in flip-flop ID order. Names sharing a bit are joined with " = ".
    //
    // Known limits of g_flop_rtl_names and --resiliator selection:
    // - With multiple writers, a child prefix can select the variable after an earlier
    //   writer was visited. Its name can disappear from a shared bit, or bits written
    //   only by that writer can take the parent net's name. Instance order matters.
    // - An escaped identifier such as \TOP.q can print as q, giving distinct IDs the
    //   same label. Escaped SystemVerilog keywords can also lose their backslash.
    // - A prefix selecting one non-inlined instance can include sibling instances of
    //   the same module. Interface members use the interface instance path for selection.
    // - Packed unions use whole-union bit indices. A runtime index whose exact values
    //   are unknown can add writer names for bits the index never reaches.
    // - A timed nonblocking write through a non-inlined task's ref argument can be
    //   absent from the table.
    std::vector<std::string> flopNames(const AstVar* varp, const AstScope* scopep);
    // V3Gate replaces register 'fromp', written by 'logicp', with 'top', so 'top'
    // now also holds the register 'fromp' named
    void merged(AstVarScope* fromp, const AstNode* logicp, AstVarScope* top);
    // Whether --resiliator selects the register 'vscp', which 'assignp' writes
    bool selected(const AstNodeAssign* assignp, const AstVarScope* vscp);
    void emitFlops();

    struct NamesAndDiffOfps {
        V3OutCFile* names_h;   // resiliator_names.h
        V3OutCFile* names_cpp; // resiliator_names.cpp
        V3OutCFile* diff_h;    // resiliator_diff.cpp
        V3OutCFile* diff_cpp;  // resiliator_diff.cpp
    };

    std::string protectRawStr(std::string str);
    void emitNamesAndDiffRecurse(
        const AstVar* varp, std::string varNameProtected,
        AstNodeDType* dtypep, int depth, std::string prettyNameExpr,
        NamesAndDiffOfps& ofps);
    void emitNamesAndDiff();

    void markEvalFunctions();
    void markEvalFuncsRecurse(AstCFunc* nodep, int depth, bool ignoreSlow);

    AstNodeBiop* isIndexing(AstNode* nodep);

    class TargetsVisitor : public VNVisitor {
        std::vector<AstNode*> m_targets;

    private:
        bool hasTargetAsChild(AstNode* nodep);
        void visit(AstNode* nodep) override;

    public:
        explicit TargetsVisitor(AstNode* nodep) {
            iterate(nodep);
        }

        std::vector<AstNode*>& targets();
    };

} // namespace Resiliator

#endif  // Guard
