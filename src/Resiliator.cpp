// -*- mode: C++; c-file-style: "cc-mode" -*-

#include "Resiliator.h"
#include "V3EmitCBase.h"

#include <algorithm>

std::atomic<int> Resiliator::maxEmittedTargets{0};
int Resiliator::numFlops = 0;
std::unordered_set<std::string> emittedTargets;
std::mutex emittedTargetsMutex;

class ResiliatorError : public std::runtime_error {
public:
    explicit ResiliatorError(const std::string& msg)
        : std::runtime_error("Resiliator reports the following error:\n\n\t"
                             + msg + "\n") {}
};

bool AstVarRef::isNbaTarget()
{
    return this->varp()->isNbaTarget();
}

void AstVarRef::isNbaTarget(bool isTarget)
{
    this->varp()->isNbaTarget(isTarget);
}

bool AstVarRef::isResiliatorTarget()
{
    return this->varp()->isResiliatorTarget();
}

void AstVarRef::isResiliatorTarget(bool isTarget)
{
    this->varp()->isResiliatorTarget(isTarget);
}

void AstVar::addResiliatorWrite(const std::vector<bool>& flops, const string& name)
{
    for (const ResiliatorWrite& other : m_resiliatorWrites) {
        if (other.flops == flops && other.name == name) return;
    }
    m_resiliatorWrites.push_back({flops, name});
}

const std::vector<std::vector<string>>& AstVar::resiliatorMerged(const AstScope* scopep) const
{
    static const std::vector<std::vector<string>> s_none;
    const auto it = m_resiliatorMerged.find(scopep);
    return it == m_resiliatorMerged.end() ? s_none : it->second;
}

string AstVar::resiliatorRtlName() const
{
    return name().substr(0, name().size() - m_resiliatorTailLen) + m_resiliatorTail;
}

std::vector<string> AstVar::resiliatorNames(size_t flop) const
{
    std::vector<string> names;
    for (const ResiliatorWrite& write : m_resiliatorWrites) {
        if (!write.flops.empty() && !write.flops.at(flop)) continue;
        const string name = write.name.empty() ? resiliatorRtlName() : write.name;
        if (std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
    }
    if (names.empty()) names.push_back(resiliatorRtlName());
    return names;
}

// Types emitFFRecurse does not turn into flip-flops
static bool isNotFlops(const AstBasicDType* basicp)
{
    return basicp->keyword() == VBasicDTypeKwd::STRING || basicp->isForkSync()
           || basicp->isProcessRef() || basicp->isDelayScheduler()
           || basicp->isTriggerScheduler() || basicp->isDynamicTriggerScheduler()
           || basicp->isRandomGenerator() || basicp->isStdRandomGenerator();
}

// Number of flip-flops emitFFRecurse emits for a value of type 'dtypep'
static int flopCount(AstNodeDType* dtypep)
{
    dtypep = dtypep->skipRefp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType))
        return adtypep->elementsConst() * flopCount(adtypep->subDTypep());
    if (const AstNodeUOrStructDType* const sdtypep = VN_CAST(dtypep, NodeUOrStructDType)) {
        if (!sdtypep->packed()) {
            int count = 0;
            for (AstMemberDType* itemp = sdtypep->membersp(); itemp;
                 itemp = VN_AS(itemp->nextp(), MemberDType))
                count += flopCount(itemp->dtypep());
            return count;
        }
    }
    const AstBasicDType* const basicp = dtypep->basicp();
    return basicp && !isNotFlops(basicp) ? dtypep->widthMin() : 0;
}

// The values below 'size' (any if 0) that expression 'nodep' can take, or false if it
// does not know them. Never leaves a possible value out.
static bool values(const AstNodeExpr* nodep, uint64_t size, std::vector<uint64_t>& out)
{
    constexpr size_t maxValues = 4096;
    const int width = nodep->width();
    // Exact arithmetic on values below 2^31 cannot overflow 64 bits; above 64 bits wide
    // only such values are used, so nothing can wrap
    const auto small = [](uint64_t v) { return v < (uint64_t{1} << 31); };
    const auto fit = [&](uint64_t v) { return width < 64 ? v & ((uint64_t{1} << width) - 1) : v; };
    std::function<bool(uint64_t, uint64_t, uint64_t&)> op;
    if (VN_IS(nodep, Add)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = l + r, true; };
    } else if (VN_IS(nodep, Sub)) {
        op = [&](uint64_t l, uint64_t r, uint64_t& v) { return v = l - r, width <= 64 || l >= r; };
    } else if (VN_IS(nodep, Mul)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = l * r, true; };
    } else if (VN_IS(nodep, And)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = l & r, true; };
    } else if (VN_IS(nodep, Or)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = l | r, true; };
    } else if (VN_IS(nodep, Xor)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = l ^ r, true; };
    } else if (VN_IS(nodep, ShiftL) || VN_IS(nodep, Concat)) {
        const bool concat = VN_IS(nodep, Concat);
        const uint64_t shift = concat ? VN_AS(nodep, Concat)->rhsp()->width() : 0;
        op = [&, concat, shift](uint64_t l, uint64_t r, uint64_t& v) {
            const uint64_t amount = concat ? shift : r;
            v = (amount < 64 ? l << amount : 0) | (concat ? r : 0);
            return width <= 64 || l == 0 || amount < 32;
        };
    } else if (VN_IS(nodep, ShiftR)) {
        op = [](uint64_t l, uint64_t r, uint64_t& v) { return v = r < 64 ? l >> r : 0, true; };
    }
    // Keep the values below 'size', each once
    const auto done = [&]() {
        out.erase(std::remove_if(out.begin(), out.end(),
                                 [&](uint64_t v) { return size && v >= size; }),
                  out.end());
        std::sort(out.begin(), out.end());
        out.erase(std::unique(out.begin(), out.end()), out.end());
        return true;
    };
    // Bits 'lsb' and up of 'fromp': of a concatenation, of the operand they are in
    const auto high = [&](const AstNodeExpr* fromp, uint64_t lsb) {
        while (const AstConcat* const catp = VN_CAST(fromp, Concat)) {
            if (lsb < static_cast<uint64_t>(catp->rhsp()->width())) break;
            lsb -= catp->rhsp()->width();
            fromp = catp->lhsp();
        }
        if (lsb >= 64 || !values(fromp, 0, out)) return false;
        for (uint64_t& v : out) v = fit(v >> lsb);
        return done();
    };
    const AstConst* const shiftp
        = VN_IS(nodep, ShiftR) ? VN_CAST(VN_AS(nodep, ShiftR)->rhsp(), Const) : nullptr;
    std::vector<uint64_t> lhs, rhs;
    if (shiftp && high(VN_AS(nodep, ShiftR)->lhsp(), shiftp->toUQuad())) {
        return true;
    } else if (const AstConst* const constp = VN_CAST(nodep, Const)) {
        if (constp->num().mostSetBitP1() > 62) return false;
        out = {constp->num().toUQuad()};
        return done();
    } else if (const AstSel* const selp = VN_CAST(nodep, Sel)) {
        // A constant part select, e.g. truncating an index
        const AstConst* const lsbp = VN_CAST(selp->lsbp(), Const);
        if (lsbp && high(selp->fromp(), lsbp->toUQuad())) return true;
    } else if (const AstNodeBiop* const biopp = VN_CAST(nodep, NodeBiop)) {
        if (op && values(biopp->lhsp(), 0, lhs) && values(biopp->rhsp(), 0, rhs) && lhs.size() * rhs.size() <= maxValues) {
            bool ok = true;
            for (const uint64_t l : lhs) {
                for (const uint64_t r : rhs) {
                    uint64_t v;
                    ok = ok && (width <= 64 || (small(l) && small(r))) && op(l, r, v);
                    if (ok) out.push_back(fit(v));
                }
            }
            if (ok) return done();
        }
    } else if (const AstCond* const condp = VN_CAST(nodep, Cond)) {
        if (values(condp->thenp(), size, out) && values(condp->elsep(), size, rhs)) {
            out.insert(out.end(), rhs.begin(), rhs.end());
            return done();
        }
    } else if (const AstNodeUniop* const uniopp = VN_CAST(nodep, NodeUniop)) {
        const int from = uniopp->lhsp()->width();
        if ((VN_IS(nodep, Extend) || (VN_IS(nodep, ExtendS) && width <= 64 && from < 64))
            && values(uniopp->lhsp(), 0, out)) {
            // Sign-extend negative values
            if (VN_IS(nodep, ExtendS)) {
                for (uint64_t& v : out) v = fit(v >> (from - 1) ? v | ~uint64_t{0} << from : v);
            }
            return done();
        }
    }
    // Anything else: every value of its width, if that is few
    out.clear();
    if (width > 12) return false;
    for (uint64_t v = 0; v < (uint64_t{1} << width) && (!size || v < size); ++v) out.push_back(v);
    return true;
}

// The indices below 'size' that 'indexp' can take: all of them if it does not know
static std::vector<uint64_t> indices(const AstNodeExpr* indexp, uint64_t size)
{
    std::vector<uint64_t> result;
    if (values(indexp, size, result)) return result;
    result.clear();
    for (uint64_t i = 0; i < size; ++i) result.push_back(i);
    return result;
}

// The first flip-flop, among its variable's, of each element 'nodep' can write, or false
// if it does not know which elements
static bool firstFlops(const AstNodeExpr* nodep, std::vector<uint64_t>& out)
{
    if (VN_IS(nodep, VarRef)) {
        out = {0};
        return true;
    }
    if (const AstArraySel* const selp = VN_CAST(nodep, ArraySel)) {
        const AstUnpackArrayDType* const adtypep
            = VN_CAST(selp->fromp()->dtypep()->skipRefp(), UnpackArrayDType);
        std::vector<uint64_t> bases;
        if (!adtypep || !firstFlops(selp->fromp(), bases)) return false;
        const int elemFlops = flopCount(adtypep->subDTypep());
        for (const uint64_t base : bases) {
            for (const uint64_t i : indices(selp->bitp(), adtypep->elementsConst()))
                out.push_back(base + i * elemFlops);
        }
        return true;
    }
    if (const AstStructSel* const selp = VN_CAST(nodep, StructSel)) {
        const AstNodeUOrStructDType* const sdtypep
            = VN_CAST(selp->fromp()->dtypep()->skipRefp(), NodeUOrStructDType);
        if (!sdtypep || sdtypep->packed() || !firstFlops(selp->fromp(), out)) return false;
        int offset = 0;
        for (AstMemberDType* itemp = sdtypep->membersp(); itemp && itemp->name() != selp->name();
             itemp = VN_AS(itemp->nextp(), MemberDType))
            offset += flopCount(itemp->dtypep());
        for (uint64_t& base : out) base += offset;
        return true;
    }
    return false;
}

// Name of the signal 'assignp' writes as the module containing it sees it, relative to
// the module of 'vscp', or "" if that is vscp's variable
static std::string writtenName(const AstNodeAssign* assignp, const AstVarScope* vscp)
{
    const AstVarRef* refp = nullptr;
    assignp->lhsp()->foreach([&](const AstVarRef* nodep) {
        if (!refp && nodep->varScopep() == vscp && nodep->access().isWriteOrRW()) refp = nodep;
    });
    return refp ? refp->resiliatorName() : "";
}

static std::string rtlPrettyPath(const std::string& name);

// RTL name of scope 'scopep' with a trailing ".", "" for the top scope
static std::string rtlScopePrefix(const AstScope* scopep)
{
    // Scope names start "TOP."
    if (scopep->isTop()) return "";
    return rtlPrettyPath(scopep->name().substr(scopep->name().find('.') + 1)) + ".";
}

void Resiliator::recordWrite(const AstNodeAssign* assignp, AstVarScope* vscp)
{
    // The flip-flops written: those of each element the target can be, or of a part
    // select at each position its index can take
    std::vector<bool> flops;
    const AstSel* const selp = VN_CAST(assignp->lhsp(), Sel);
    const AstNodeExpr* const elemp = selp ? selp->fromp() : assignp->lhsp();
    std::vector<uint64_t> bases;
    if (firstFlops(elemp, bases)) {
        flops.resize(flopCount(vscp->varp()->dtypep()));
        const int elemFlops = flopCount(elemp->dtypep());
        const int width = selp ? selp->widthConst() : elemFlops;
        for (const uint64_t base : bases) {
            const std::vector<uint64_t> lsbs
                = selp ? indices(selp->lsbp(), elemFlops) : std::vector<uint64_t>{0};
            for (const uint64_t lsb : lsbs) {
                for (uint64_t bit = lsb; bit < lsb + width && bit < elemFlops; ++bit)
                    flops.at(base + bit) = true;
            }
        }
        if (std::find(flops.begin(), flops.end(), false) == flops.end()) flops.clear();
    }
    vscp->varp()->addResiliatorWrite(flops, writtenName(assignp, vscp));
}

bool Resiliator::selected(const AstNodeAssign* assignp, const AstVarScope* vscp)
{
    // Already selected: a selected register was merged into it, or selected in another
    // instance of a module that is not inlined (selection is per variable)
    if (vscp->varp()->isResiliatorTarget()) return true;
    const std::string& prefix = v3Global.opt.resiliator();
    if (prefix.empty()) return false;
    // Either the variable Verilator keeps, or the register as the table names it
    std::string name = writtenName(assignp, vscp);
    if (name.empty()) name = vscp->varp()->resiliatorRtlName();
    for (const std::string& path :
         {vscp->prettyName(), rtlScopePrefix(vscp->scopep()) + rtlPrettyPath(name)}) {
        if (path.compare(0, prefix.length(), prefix) == 0) return true;
    }
    return false;
}

void Resiliator::merged(AstVarScope* fromp, const AstNode* logicp, AstVarScope* top)
{
    bool isRegister = false;
    bool isSelected = false;
    logicp->foreach([&](const AstAssignDly* assignp) {
        if (!assignp->lhsp()->exists([&](const AstVarRef* refp) {
                return refp->varScopep() == fromp && refp->access().isWriteOrRW();
            }))
            return;
        recordWrite(assignp, fromp);
        isRegister = true;
        isSelected = isSelected || selected(assignp, fromp);
    });
    if (!isRegister) return;
    // flopNames includes the registers merged into fromp before
    top->varp()->addResiliatorMerged(top->scopep(), flopNames(fromp->varp(), fromp->scopep()));
    // The survivor holds the dropped register, so select it if that was
    if (isSelected) top->varp()->isResiliatorTarget(true);
}

AstNodeBiop* Resiliator::isIndexing(AstNode* nodep)
{
    if (AstNodeSel* selp = VN_CAST(nodep, NodeSel))
        return selp;

    // Technically AstSels are indexing, but they are emitted in other ways
    // like VL_SEL_WWII(...) and only for BLOCKTEMPs so far
    /*
    if (AstSel* selp = VN_CAST(nodep, Sel)) {
        std::cout << "Found ASTSEL in isIndexing\n";
        std::cout << nodep->name() << "\n";
        std::cout << nodep << "\n";
        std::cout << nodep->dtypep() << "\n";
        nodep->dumpTree(std::cout, "- ");
    }
    */
#if 0
    if (AstSliceSel* selp = VN_CAST(nodep, SliceSel)) {
        std::cout << "Found ASTSLICESEL in isIndexing\n";
        std::cout << nodep->name() << "\n";
        std::cout << nodep << "\n";
        std::cout << nodep->dtypep() << "\n";
        nodep->dumpTree(std::cout, "- ");
    }
#endif

    return nullptr;
}

bool Resiliator::TargetsVisitor::hasTargetAsChild(AstNode* nodep)
{
    if (!nodep)
        return false;

    if (AstVarRef* vrefp = VN_CAST(nodep, VarRef)) {
        if (vrefp->isResiliatorTarget()) {
            const std::lock_guard<std::mutex> lock(emittedTargetsMutex);
            emittedTargets.insert(vrefp->varp()->name());
            return true;
        }
        return false;
    }

    // Indexing node
    if (AstNodeBiop* biopp = isIndexing(nodep)) {
        iterate(biopp->rhsp());
        return hasTargetAsChild(biopp->lhsp());
    }

    // Member access with StructSel
    if (AstStructSel* selp = VN_CAST(nodep, StructSel)) {
        return hasTargetAsChild(selp->fromp());
    }

    // Member access with MemberSel
    if (AstMemberSel* selp = VN_CAST(nodep, MemberSel)) {
        return hasTargetAsChild(selp->fromp());
    }

    return false;
}

void Resiliator::TargetsVisitor::visit(AstNode* nodep)
{
    if (VN_IS(nodep, VarRef) || isIndexing(nodep) || 
        VN_IS(nodep, StructSel) || VN_IS(nodep, MemberSel)) {

        if (hasTargetAsChild(nodep)) {
            m_targets.push_back(nodep);
        }
    } else {
        iterateChildren(nodep);
    }
}

std::vector<AstNode*>& Resiliator::TargetsVisitor::targets()
{
    return m_targets;
}

void Resiliator::emitLogLogicHeader()
{
    const std::string filename = v3Global.opt.makeDir() + "/resiliator_log.h";
    V3OutCFile* ofp = new V3OutCFile(filename);

    ofp->putsHeader();
    ofp->putsGuard();

    ofp->puts("\n#define NUM_FLOPS " + cvtToStr(numFlops) + "\n");

    ofp->putsNoTracking(
R"(
enum class EvalPhase
{
    Sequent,
    Comb,
    Idle,
};

extern EvalPhase g_eval_phase;
extern int g_cycle_log;
extern bool g_eval_posedge;

enum class Access {
    None,
    Read,
    Write,
};

struct TargetInfo {
    int first_idx; // Index for flops vector that belongs to bit 0 of this target
    int nbits; // Number of bits this target has
};

// One logged eval logs for 2 cycles at most. Need third to retrieve old state.
// Four so that modulo can be compiled into an AND: x & 0x3.
#define NUM_TRACKED_CYCS 4

class RotatingAccessBuffer {
private:
    std::array<std::array<Access, NUM_FLOPS>, NUM_TRACKED_CYCS> m_accesses;

public:
    inline std::array<Access, NUM_FLOPS>& operator[](size_t cycle) {
        return m_accesses[cycle % NUM_TRACKED_CYCS];
    }
};

extern RotatingAccessBuffer g_accesses;

extern std::unordered_map<void *, TargetInfo> g_log_map;

void init_log_map()" + EmitCUtil::symClassName() + R"(* s);

void handle_read(int ff_idx);

template <typename T>
T log_reads_impl(std::function<T()> expr_func, std::initializer_list<void *> addrs)
{
    auto real_return = expr_func();

    for (int i = 0; i < addrs.size(); ++i) {
        TargetInfo& info = g_log_map[*(addrs.begin() + i)];

        for (int bit_index = 0; bit_index < info.nbits; ++bit_index) {
            uint8_t *addr = static_cast<uint8_t *>(*(addrs.begin() + i));
            int byte_offset = bit_index / 8;
            int bit_offset = bit_index % 8;

            // Flip the bit, evaluate expr, undo flip
            addr[byte_offset] ^= 1 << bit_offset;
            auto res = expr_func();
            addr[byte_offset] ^= 1 << bit_offset;

            // Check if it had an effect
            if (res != real_return)
                handle_read(info.first_idx + bit_index);
        }
    }

    return real_return;
}

template <typename T>
auto log_reads(T expr_lambda, std::initializer_list<void *> addrs)
{
    using RetType = decltype(expr_lambda());

    return log_reads_impl<RetType>(std::function<RetType()>(expr_lambda), addrs);
}

void log_write_impl(uint32_t *addr);
void log_write_offset_impl(uint32_t *addr, int offset, int numbits);

template <typename T>
T& log_write(T& sigref)
{
    log_write_impl((uint32_t*)&sigref);
    return sigref;
}

template <typename T>
T* log_write(T* sigref)
{
    log_write_impl((uint32_t*)sigref);
    return sigref;
}

template <typename T>
T& log_write_offset(T& sigref, int offset, int numbits)
{
    log_write_offset_impl((uint32_t*)&sigref, offset, numbits);
    return sigref;
}

template <typename T>
T* log_write_offset(T* sigref, int offset, int numbits)
{
    log_write_offset_impl((uint32_t*)sigref, offset, numbits);
    return sigref;
}

#define EXPR_LAMBDA(expr) ([&](){return expr;})

// FOREACH macro helpers for logging of reads
#define FE_0(expr) expr
#define FE_1(expr, sig) log_reads(EXPR_LAMBDA(expr), {&sig})
)"
    );

    int maxTargets = Resiliator::maxEmittedTargets.load(std::memory_order_relaxed);

    // Output FOREACH helper macros similar to FE_1
    for (int i = 2; i <= maxTargets; ++i) {
        std::string params = "";
        std::string addrs = "";

        for (int j = 0; j < i; ++j) {
            std::string num = cvtToStr(j);

            params += ",s" + num;
            addrs += "&s" + num + ",";
        }
        ofp->putsNoTracking(
            "#define FE_" + cvtToStr(i) + "(expr" + params + ") "
            "log_reads(EXPR_LAMBDA(expr), {" + addrs + "})\n"
        );
    }

    ofp->putsNoTracking(
        "\n"
        "#define GET_MACRO(s0"
    );

    // Output GET_MACRO content, which counts the arguments.
    // Counters have the form: ",s<i>"
    for (int i = 1; i <= maxTargets; ++i) {
        ofp->putsNoTracking(",s" + cvtToStr(i));
    }

    ofp->putsNoTracking(
        ",name,...) name \n"
        "#define FOR_EACH(expr, ...) \\\n"
        "    GET_MACRO(_0,##__VA_ARGS__,"
    );

    // Output content from the GET_MACRO call, with the form: "FE_<i>,"
    for (int i = maxTargets; i >= 0; --i) {
        ofp->putsNoTracking("FE_" + cvtToStr(i) + ",");
    }

    ofp->putsNoTracking(
R"() \
    (expr, ##__VA_ARGS__)

#define LOG_READS(expr, ...) expr
#define LOG_WRITE(sig, ...) sig
#define LOG_WRITE_OFFSET(sig, ...) sig
)"
    );

    ofp->putsEndGuard();

    delete ofp;
}

void Resiliator::emitLogLogicSource()
{
    const std::string filename = v3Global.opt.makeDir() + "/resiliator_log.cpp";
    V3OutCFile* ofp = new V3OutCFile(filename);

    // Register the file
    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofp->putsHeader();

    ofp->putsNoTracking(
R"(
#include "resiliator_log.h"

EvalPhase g_eval_phase = EvalPhase::Idle;

RotatingAccessBuffer g_accesses;

void add(int ff_idx, int cycle, Access acc)
{
    int cyc_idx = cycle % NUM_TRACKED_CYCS;
    if (g_accesses[cyc_idx][ff_idx] == Access::None) {
        g_accesses[cyc_idx][ff_idx] = acc;
    }
}

void handle_read(int ff_idx)
{
    int cycle = g_cycle_log;
    if (!g_eval_posedge && g_eval_phase == EvalPhase::Comb)
        ++cycle;

    add(ff_idx, cycle, Access::Read);
}

void log_write_offset_impl(uint32_t *addr, int offset, int numbits)
{
    assert(g_eval_phase != EvalPhase::Comb &&
           "Written to FF in combinatorial eval phase!\n");

    TargetInfo& info = g_log_map[(void *)addr];
    int start = info.first_idx + offset;
    int end = start + numbits;
    for (int i = start; i < end; ++i) {
        add(i, g_cycle_log, Access::Write);
    }
}

void log_write_impl(uint32_t *addr)
{
    assert(g_eval_phase != EvalPhase::Comb &&
           "Written to FF in combinatorial eval phase!\n");

    TargetInfo& info = g_log_map[(void *)addr];
    for (int i = 0; i < info.nbits; ++i) {
        add(info.first_idx + i, g_cycle_log, Access::Write);
    }
}
)"
    );

    delete ofp;
}

// RTL index of the element at position `pos`, counted from the LSB end of `range`.
static int rtlIndex(const VNumRange& range, int pos)
{
    if (!range.ranged()) return pos;
    return range.ascending() ? range.right() - pos : range.right() + pos;
}

// The SystemVerilog spelling of identifier 'pretty': escaped with "\" and a trailing
// space unless it is a simple identifier
static std::string rtlIdentifier(const std::string& pretty)
{
    bool simple = !pretty.empty() && !isdigit(pretty[0]) && pretty[0] != '$';
    for (const char c : pretty) {
        if (!isalnum(c) && c != '_' && c != '$') simple = false;
    }
    return simple ? pretty : "\\" + pretty + " ";
}

// Name, relative to a variable of packed type `dtypep`, of the bit `bit` places
// above its LSB: "[5]" for logic [11:4], "[2][7]" for logic [3:0][7:0],
// ".kind[0]" for a packed struct, "" for a scalar.
std::string Resiliator::rtlBitSuffix(AstNodeDType* dtypep, int bit)
{
    dtypep = dtypep->skipRefp();
    if (const AstEnumDType* const edtypep = VN_CAST(dtypep, EnumDType))
        return rtlBitSuffix(edtypep->subDTypep(), bit);
    if (const AstPackArrayDType* const adtypep = VN_CAST(dtypep, PackArrayDType)) {
        const int elemWidth = adtypep->subDTypep()->width();
        return "[" + cvtToStr(rtlIndex(adtypep->declRange(), bit / elemWidth)) + "]"
               + rtlBitSuffix(adtypep->subDTypep(), bit % elemWidth);
    }
    if (const AstStructDType* const sdtypep = VN_CAST(dtypep, StructDType)) {
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            if (bit >= itemp->lsb() && bit < itemp->lsb() + itemp->width())
                return "." + rtlIdentifier(itemp->prettyName())
                       + rtlBitSuffix(itemp->subDTypep(), bit - itemp->lsb());
        }
    }
    // Packed unions overlap their members, so name the bit of the whole union.
    if (const AstBasicDType* const basicp = VN_CAST(dtypep, BasicDType)) {
        if (!basicp->isRanged() && dtypep->width() == 1) return "";
        return "[" + cvtToStr(rtlIndex(basicp->declRange(), bit)) + "]";
    }
    return "[" + cvtToStr(bit) + "]";
}

// The SystemVerilog spelling of the hierarchical name 'name', given encoded with "." or
// "__DOT__" between levels: escaped identifiers get "\" and a trailing space, so a dot
// inside one is not taken for a level
static std::string rtlPrettyPath(const std::string& name)
{
    std::string result;
    std::string::size_type pos = 0;
    while (pos <= name.size()) {
        std::string::size_type end = std::min(name.find('.', pos), name.find("__DOT__", pos));
        if (end == std::string::npos) end = name.size();
        std::string part = name.substr(pos, end - pos);
        pos = end + (name.compare(end, 7, "__DOT__") == 0 ? 7 : 1);
        if (part.empty()) continue;
        // Generate and array indices, e.g. gen__BRA__0__KET__
        std::string index;
        const std::string::size_type bra = part.find("__BRA__");
        if (bra != std::string::npos) {
            index = AstNode::prettyName(part.substr(bra));
            part.resize(bra);
        }
        if (!result.empty()) result += ".";
        result += rtlIdentifier(AstNode::prettyName(part)) + index;
    }
    return result;
}

// Append the RTL names of the flip-flops of 'varp' below 'dtypep', in the order
// emitFFRecurse emits them
static void flopNamesRecurse(const AstVar* varp, const std::string& scopeName,
                             const std::string& elemName, AstNodeDType* dtypep,
                             std::vector<std::string>& out)
{
    dtypep = dtypep->skipRefp();
    const AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        for (int i = 0; i < adtypep->elementsConst(); ++i) {
            flopNamesRecurse(varp, scopeName, elemName + "[" + cvtToStr(adtypep->lo() + i) + "]",
                             adtypep->subDTypep(), out);
        }
    } else if (VN_IS(dtypep, NodeUOrStructDType)
               && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            flopNamesRecurse(varp, scopeName, elemName + "." + rtlIdentifier(itemp->prettyName()),
                             itemp->dtypep(), out);
        }
    } else if (basicp && !isNotFlops(basicp)) {
        const std::vector<std::string>& split = varp->resiliatorSplitSuffixes();
        for (int bit = 0; bit < dtypep->widthMin(); ++bit) {
            std::string name;
            for (const std::string& signal : varp->resiliatorNames(out.size())) {
                if (!name.empty()) name += " = ";
                name += scopeName + rtlPrettyPath(signal) + elemName
                        + (split.empty() ? Resiliator::rtlBitSuffix(dtypep, bit) : split.at(bit));
            }
            out.push_back(name);
        }
    }
}

std::vector<std::string> Resiliator::flopNames(const AstVar* varp, const AstScope* scopep)
{
    // Hierarchical names as in resiliator_names.cpp, but each bit is named after the
    // signal that the module writing it assigns
    std::vector<std::string> names;
    flopNamesRecurse(varp, rtlScopePrefix(scopep), "", varp->dtypep(), names);
    // Registers V3Gate merged into this one hold the same bits
    for (const std::vector<std::string>& mergedNames : varp->resiliatorMerged(scopep)) {
        if (mergedNames.size() != names.size()) continue;
        for (size_t i = 0; i < names.size(); ++i) names[i] += " = " + mergedNames[i];
    }
    return names;
}

// Write the next flip-flop's name to resiliator_flop_names.cpp
static void emitFlopName(const std::vector<std::string>& names, size_t& nameIdx,
                         Resiliator::FlopOfps& ofps)
{
    UASSERT(nameIdx < names.size(), "Flip-flop names out of step");
    ofps.names->puts("R\"(");
    ofps.names->putsNoTracking(Resiliator::protectRawStr(names[nameIdx++]));
    ofps.names->puts(")\",\n");
}

void Resiliator::emitFFRecurse(
    const AstVar* varp, const std::string& curStr, AstNodeDType* dtypep, int& numFlops,
    FlopOfps& ofps, const std::vector<std::string>& names, size_t& nameIdx)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        // Verilator stores unpacked elements from the low index up
        for (int i = 0; i < adtypep->elementsConst(); ++i) {
            emitFFRecurse(varp, curStr + "[" + cvtToStr(i) + "]", adtypep->subDTypep(),
                          numFlops, ofps, names, nameIdx);
        }
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            emitFFRecurse(varp, curStr + "." + itemp->nameProtect(), itemp->dtypep(),
                          numFlops, ofps, names, nameIdx);
        }
    } else if (basicp && isNotFlops(basicp)) {
    } else if (basicp) {
        int numBits = dtypep->widthMin();
        if (dtypep->isWide()) {
            int word = 0;
            int bit = 0;
            while (bit < numBits) {
                ofps.cpp->puts("/* " + cvtToStr(numFlops + bit) + " */ ");
                ofps.cpp->puts("FlipFlop(&" + curStr);
                ofps.cpp->puts("[" + cvtToStr(word) + "]");
                ofps.cpp->puts("," + cvtToStr(bit) + "),\n");
                emitFlopName(names, nameIdx, ofps);
                if (bit < 31) {
                    ++bit;
                } else {
                    bit = 0;
                    numBits -= 32;
                    ++word;
                    ofps.map->puts("g_log_map[&" + curStr + "[" + cvtToStr(word) + "]] = {");
                    ofps.map->puts(cvtToStr(numFlops) + ", 32};\n");
                    numFlops += 32;
                }
            }
            if (bit > 0) {
                ofps.map->puts("g_log_map[&" + curStr + "[" + cvtToStr(word) + "]] = {");
                ofps.map->puts(cvtToStr(numFlops) + ", " + cvtToStr(bit) + "};\n");
                numFlops += bit;
            }
        } else {
            for (int i = 0; i < numBits; ++i) {
                ofps.cpp->puts("/* " + cvtToStr(numFlops + i) + " */ ");
                ofps.cpp->puts("FlipFlop(&" + curStr);
                ofps.cpp->puts("," + cvtToStr(i) + "),\n");
                emitFlopName(names, nameIdx, ofps);
            }
            ofps.map->puts("g_log_map[&" + curStr + "] = {");
            ofps.map->puts(cvtToStr(numFlops) + ", " + cvtToStr(numBits) + "};\n");
            numFlops += numBits;
        }
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in FlipFlop generator: " << varp->prettyTypeName());
    }
}

void Resiliator::emitFlops()
{
    FlopOfps ofps;

    // Create resiliator_flops.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_flops.h";
    ofps.h = new V3OutCFile(filename);

    // Create and register resiliator_flops.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_flops.cpp";
    ofps.cpp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_log_map.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_log_map.cpp";
    ofps.map = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create and register resiliator_flop_names.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_flop_names.cpp";
    ofps.names = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofps.h->putsHeader();
    ofps.h->putsGuard();

    ofps.h->putsNoTracking(
R"(
extern std::unordered_map<uint64_t*, uint64_t> g_ff_key_map;

class FlipFlop {
  public:
    uint64_t *addr;
    uint8_t bit_index; // in range 0-63

    FlipFlop(void *addr, uint8_t bit_index) {
      this->addr = (uint64_t *)addr;
      this->bit_index = bit_index;
    }

    void flip() {
      *addr = *addr ^ (1ULL << this->bit_index);
    }
};

// RTL name of each flip-flop's bit, indexed by flip-flop ID
extern const char* const g_flop_rtl_names[];

std::vector<FlipFlop> get_flops()" + EmitCUtil::symClassName() + " *s);\n");

    ofps.cpp->putsHeader();
    ofps.cpp->puts("\n#include \"resiliator_flops.h\"\n\n");
    ofps.cpp->puts("std::vector<FlipFlop> get_flops(" + EmitCUtil::symClassName() + " *s)\n");
    ofps.cpp->puts("{\n");
    ofps.cpp->puts("std::vector<FlipFlop> flops = {\n");

    ofps.names->putsHeader();
    ofps.names->puts("\n#include \"resiliator_flops.h\"\n\n");
    ofps.names->puts("const char* const g_flop_rtl_names[] = {\n");

    ofps.map->puts("#include \"resiliator_log.h\"\n\n");
    ofps.map->puts("std::unordered_map<void *, TargetInfo> g_log_map;\n\n");
    ofps.map->puts("void init_log_map(" + EmitCUtil::symClassName() + "* s) {\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        modp->foreach([&](AstVar* varp) {
            if (!varp->isResiliatorTarget())
                return;

            std::string varNameProtect =
                "s->" + VIdProtect::protectIf(scopep->nameDotless(),
                scopep->protect()) + "." + varp->nameProtect();

            const std::vector<std::string> names = flopNames(varp, scopep);
            size_t nameIdx = 0;
            emitFFRecurse(varp, varNameProtect, varp->dtypep(), numFlops, ofps, names,
                          nameIdx);
            UASSERT_OBJ(nameIdx == names.size(), varp, "Flip-flop names out of step");
        });
    });

    ofps.h->putsEndGuard();

    ofps.cpp->puts("};\n");
    ofps.cpp->puts("return flops;\n");
    ofps.cpp->puts("}\n");

    ofps.map->puts("}\n");

    ofps.names->puts("nullptr};\n");

    delete ofps.h;
    delete ofps.cpp;
    delete ofps.map;
    delete ofps.names;
}

// Protect a string that is going to be put into R"(...)"
// If it contains ')"', replace it with ')" ")\"" R"('
std::string Resiliator::protectRawStr(std::string str)
{
    size_t pos = 0;

    while ((pos = str.find(")\"", pos)) != std::string::npos) {
        constexpr const char *replacement = ")\" \")\\\"\" R\"(";
        str.replace(pos, 2, replacement);
        pos += strlen(replacement);
    }

    return str;
}

void Resiliator::emitNamesAndDiffRecurse(
    const AstVar* varp, std::string varNameProtected,
    AstNodeDType* dtypep, int depth, std::string prettyNameExpr,
    NamesAndDiffOfps& ofps)
{
    dtypep = dtypep->skipRefp();
    AstBasicDType* const basicp = dtypep->basicp();
    if (const AstUnpackArrayDType* const adtypep = VN_CAST(dtypep, UnpackArrayDType)) {
        const std::string ivar = "__Vi"s + cvtToStr(depth);
        const int numElements = adtypep->elementsConst();
        const std::string for_loop_header =
            "for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
            + cvtToStr(numElements) + "; ++" + ivar + ") {\n";
        ofps.names_cpp->puts(for_loop_header);
        ofps.diff_cpp->puts(for_loop_header);
        varNameProtected += "[" + ivar + "]";
        prettyNameExpr += "[)\" + std::to_string(" + ivar + ") + R\"(]";
        emitNamesAndDiffRecurse(varp, varNameProtected, adtypep->subDTypep(),
                                depth + 1, prettyNameExpr, ofps);
        ofps.names_cpp->puts("}\n");
        ofps.diff_cpp->puts("}\n");
    } else if (VN_IS(dtypep, NodeUOrStructDType) && !VN_AS(dtypep, NodeUOrStructDType)->packed()) {
        const auto* const sdtypep = VN_AS(dtypep, NodeUOrStructDType);
        for (const AstMemberDType* itemp = sdtypep->membersp(); itemp;
             itemp = VN_AS(itemp->nextp(), MemberDType)) {
            emitNamesAndDiffRecurse(
                varp, varNameProtected + "." + itemp->nameProtect(),
                itemp->dtypep(), depth + 1, prettyNameExpr + "."
                + protectRawStr(itemp->prettyName()),
                ofps);
        }
    } else if (basicp &&
                (basicp->keyword() == VBasicDTypeKwd::STRING ||
                 basicp->isForkSync() ||
                 basicp->isProcessRef() ||
                 basicp->isDelayScheduler() ||
                 basicp->isTriggerScheduler() ||
                 basicp->isDynamicTriggerScheduler() ||
                 basicp->isRandomGenerator() ||
                 basicp->isStdRandomGenerator())) {
        // Ignore
    } else if (basicp) {
        if (dtypep->isWide()) {
            const std::string ivar = "__Vi"s + cvtToStr(depth);
            const int numElements = dtypep->widthWords();
            const std::string for_loop_header =
                "for (int " + ivar + " = " + cvtToStr(0) + "; " + ivar + " < "
                + cvtToStr(numElements) + "; ++" + ivar + ") {\n";
            ofps.names_cpp->puts(for_loop_header);
            ofps.diff_cpp->puts(for_loop_header);
            varNameProtected += "[" + ivar + "]";
            prettyNameExpr += "[)\" + std::to_string(" + ivar + ") + R\"(]";

            ofps.names_cpp->puts("g_names_map[&s->" + varNameProtected + "] = ");
            ofps.names_cpp->putsNoTracking(prettyNameExpr + ")\"");
            ofps.names_cpp->puts(";\n}\n");
            ofps.diff_cpp->puts("CHECK_DIFF_AND_ADD(" + varNameProtected + ");\n");
            ofps.diff_cpp->puts("}\n");
        } else {
            ofps.names_cpp->puts("g_names_map[&s->" + varNameProtected + "] = ");
            ofps.names_cpp->putsNoTracking(prettyNameExpr + ")\"");
            ofps.names_cpp->puts(";\n");
            ofps.diff_cpp->puts("CHECK_DIFF_AND_ADD(" + varNameProtected + ");\n");
        }
    } else {  // LCOV_EXCL_BR_LINE
        v3fatalSrc("Unknown node type in name and diff functions generator: " << varp->prettyTypeName());
    }
}

void Resiliator::emitNamesAndDiff()
{
    NamesAndDiffOfps ofps;

    // Create resiliator_flops.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_diff.h";
    ofps.diff_h = new V3OutCFile(filename);

    // Create and register resiliator_flops.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_diff.cpp";
    ofps.diff_cpp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    // Create resiliator_names.h
    filename = v3Global.opt.makeDir() + "/resiliator_names.h";
    ofps.names_h = new V3OutCFile(filename);

    // Create and register resiliator_names.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_names.cpp";
    ofps.names_cpp = new V3OutCFile(filename);

    cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofps.names_h->putsHeader();
    ofps.names_cpp->putsHeader();
    ofps.diff_h->putsHeader();
    ofps.diff_cpp->putsHeader();

    ofps.names_h->putsGuard();
    ofps.diff_h->putsGuard();

    ofps.names_h->puts("\nextern std::unordered_map<void *, std::string> g_names_map;\n\n");
    ofps.names_h->puts("void init_names_map(" + EmitCUtil::symClassName() + "* s);\n");

    ofps.names_cpp->puts("#include \"resiliator_names.h\"\n\n");
    ofps.names_cpp->puts("std::unordered_map<void *, std::string> g_names_map;\n\n");
    ofps.names_cpp->puts("void init_names_map(" + EmitCUtil::symClassName() + "* s) {\n");

    ofps.diff_h->puts("\nstruct DiffInfo {\n");
    ofps.diff_h->puts("void *addr_golden;\n");
    ofps.diff_h->puts("void *addr_faulty;\n");
    ofps.diff_h->puts("size_t size;\n\n");
    ofps.diff_h->puts("DiffInfo(void *g, void *f, size_t sz)\n");
    ofps.diff_h->puts("      : addr_golden(g)\n");
    ofps.diff_h->puts("    , addr_faulty(f)\n");
    ofps.diff_h->puts("    , size(sz) {}\n");
    ofps.diff_h->puts("};\n\n");
    ofps.diff_h->puts("std::vector<DiffInfo> state_diff(");
    ofps.diff_h->puts(EmitCUtil::symClassName() + "* golden, ");
    ofps.diff_h->puts(EmitCUtil::symClassName() + "* faulty);\n");

    ofps.diff_cpp->puts("#include \"resiliator_diff.h\"\n\n");
    ofps.diff_cpp->puts("#define CHECK_DIFF_AND_ADD(sig) \\\n");
    ofps.diff_cpp->puts("if (golden->sig != faulty->sig) { \\\n");
    ofps.diff_cpp->puts("res.emplace_back(&golden->sig, &faulty->sig, sizeof(golden->sig)); \\\n");
    ofps.diff_cpp->puts("}\n\n");
    ofps.diff_cpp->puts("std::vector<DiffInfo> state_diff(");
    ofps.diff_cpp->puts(EmitCUtil::symClassName() + "* golden, ");
    ofps.diff_cpp->puts(EmitCUtil::symClassName() + "* faulty) {\n");
    ofps.diff_cpp->puts("std::vector<DiffInfo> res;\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        modp->foreach([&](AstVar* varp) {
            if (!varp->isNbaTarget())
                return;

            std::string varNameProtected =
                VIdProtect::protectIf(scopep->nameDotless(), scopep->protect()) +
                "." + varp->nameProtect();

            std::string varNamePretty;
            if (scopep->prettyName() != "TOP") {
                varNamePretty = scopep->prettyName() + ".";
            }
            varNamePretty += varp->prettyName();

            emitNamesAndDiffRecurse(
                varp, varNameProtected, varp->dtypep(), 0,
                "R\"(" + protectRawStr(varNamePretty), ofps);
        });
    });

    ofps.names_h->putsEndGuard();
    ofps.diff_h->putsEndGuard();

    ofps.names_cpp->puts("}\n");
    ofps.diff_cpp->puts("return res;\n");
    ofps.diff_cpp->puts("}\n");

    delete ofps.names_h;
    delete ofps.names_cpp;
    delete ofps.diff_h;
    delete ofps.diff_cpp;
}

void Resiliator::markEvalFuncsRecurse(AstCFunc* nodep, int depth, bool ignoreSlow)
{
    if (nodep->isTrace() ||
        (nodep->slow() && !ignoreSlow) ||
        nodep->isConstructor() ||
        nodep->isDestructor() ||
        nodep->dpiPure() ||
        nodep->dpiContext() ||
        nodep->dpiExportDispatcher() ||
        nodep->dpiExportImpl() ||
        nodep->dpiImportPrototype() ||
        nodep->dpiImportWrapper()
    ) {
        return;
    }

    nodep->isEvalSubFunc(true);
    nodep->foreach([&](AstNodeCCall* callp) {
        markEvalFuncsRecurse(callp->funcp(), depth + 1, ignoreSlow);
    });
}

void Resiliator::markEvalFunctions()
{
    v3Global.rootp()->foreach([](AstCFunc* funcp) {
        const std::string& fname = funcp->name();
        if (fname == "_eval")
            markEvalFuncsRecurse(funcp, 0, /* ignoreSlow */ false);
        if (fname == "_eval_settle")
            markEvalFuncsRecurse(funcp, 0, /* ignoreSlow */ true);
    });
}

void Resiliator::emitHashLogic(
    std::unordered_map<AstNodeModule*, std::vector<AstVar*>> sortedVars)
{
    // Create resiliator_hash.h
    std::string filename = v3Global.opt.makeDir() + "/resiliator_hash.h";
    V3OutCFile* ofp_h = new V3OutCFile(filename);

    // Create and register resiliator_hash.cpp
    filename = v3Global.opt.makeDir() + "/resiliator_hash.cpp";
    V3OutCFile* ofp = new V3OutCFile(filename);

    AstCFile* cfilep = new AstCFile(v3Global.rootp()->fileline(), filename);
    cfilep->source(true);
    cfilep->support(true);
    v3Global.rootp()->addFilesp(cfilep);

    ofp_h->putsHeader();
    ofp_h->putsGuard();
    ofp->putsHeader();

    ofp_h->puts("\nstruct HashBlock {\n");
    ofp_h->puts("uint8_t *start;\n");
    ofp_h->puts("size_t size;\n\n");
    ofp_h->puts("HashBlock(uint8_t* s, size_t sz) : start(s), size(sz) {}\n");
    ofp_h->puts("};\n\n");
    ofp_h->puts("std::vector<HashBlock> register_hash_blocks(" + EmitCUtil::symClassName() + "* s);\n");

    ofp->puts("\n#include \"resiliator_hash.h\"\n\n");
    ofp->puts("std::vector<HashBlock> register_hash_blocks(" +
              EmitCUtil::symClassName() + "* s) {\n");
    ofp->puts("std::vector<HashBlock> blocks{};\n");
    ofp->puts("uint8_t *cur_start;\n");
    ofp->puts("uint8_t *cur_end;\n");
    ofp->puts("size_t cur_size;\n\n");

    // Each AstScope is an instance of a module
    v3Global.rootp()->foreach([&](AstScope* scopep) {
        AstNodeModule* modp = scopep->modp();
        UASSERT_OBJ(modp, scopep, "AstScope node should have associated module");

        std::vector<AstVar*>& varps = sortedVars[modp];

        std::string startVarNameProtect;
        std::string lastVarNameProtect;

        for (AstVar* varp : varps) {
            if (!varp->isNbaTarget()) {
                break;
            }

            std::string curVarNameProtect = "s->" +
                VIdProtect::protectIf(scopep->nameDotless(), scopep->protect()) +
                "." + varp->nameProtect();

            if (startVarNameProtect.empty()) {
                startVarNameProtect = curVarNameProtect;
            }
            lastVarNameProtect = curVarNameProtect;
        }

        if (!startVarNameProtect.empty()) {
            ofp->puts("// " + EmitCUtil::prefixNameProtect(modp) + "\n");
            ofp->puts("cur_start = reinterpret_cast<uint8_t*>(&" + startVarNameProtect + ");\n");
            ofp->puts("cur_end = reinterpret_cast<uint8_t*>(&" + lastVarNameProtect + ");\n");
            ofp->puts("cur_size = static_cast<size_t>(cur_end - cur_start) + sizeof(" +
                      lastVarNameProtect + ");\n");
            ofp->puts("blocks.emplace_back(cur_start, cur_size);\n");
        }
    });

    ofp->puts("\nfor (HashBlock& block : blocks) {\n");
    ofp->puts("std::memset(block.start, 0, block.size);\n");
    ofp->puts("}\n\n");
    ofp->puts("return blocks;\n");
    ofp->puts("}\n");

    ofp_h->putsEndGuard();

    delete ofp_h;
    delete ofp;
}

void Resiliator::emitLogLogic()
{
    emitLogLogicHeader();
    emitLogLogicSource();
    const std::lock_guard<std::mutex> lock(emittedTargetsMutex);
    V3Stats::addStatSum("numEmittedTargets", emittedTargets.size());
}
