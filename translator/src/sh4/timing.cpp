#include "dream/translator/sh4/timing.h"

#include <algorithm>
#include <bit>

namespace dream::sh4::timing {
namespace {

// SH-4 Programming Manual, tables 8.1-8.3 and figure 8.3. Estimate pipeline time on
// hits. External waits (cache, store buffer, TLB, bus and DMA) aren't charged here.
enum Group : unsigned { MT = 1, EX = 2, BR = 4, LS = 8, FE = 16, CO = 32 };
using Mask = std::uint64_t;
constexpr Mask bit(unsigned n) {
    return Mask{1} << n;
}

constexpr Mask r0 = bit(0), t = bit(48), pr_reg = bit(49), macl = bit(50), mach = bit(51),
               fpul = bit(52), fpscr = bit(53), gbr = bit(54), sr = bit(55), fp_mode = bit(56);
constexpr Mask fp_regs = 0xffffffffull << 16;
constexpr Mask fp(unsigned n) {
    return bit(16 + n);
}
constexpr Mask dr(unsigned n) {
    return 3ull << (16 + (n & 14));
}
constexpr Mask transfer(unsigned n, bool sz) {
    return sz ? (dr(n) << ((n & 1) * 16)) : fp(n);
}

struct Timing {
    Group group;
    Mask reads = 0;
    Mask writes = 0;
    unsigned latency = 1;
    unsigned rate = 1;
    // Base and postincrement writes can complete independently of the loaded result.
    Mask increment = 0;
    unsigned f1 = 0, f3 = 0, f0 = 0, sx = 0, ma = 0;
    bool shared = false;
    bool wide_input = false;
    bool fp_store = false;
    unsigned anti = 0;
};

Timing describe(const Instr& ins, bool pr, bool sz) {
    const auto op = ins.op;
    const unsigned n = ins.n, m = ins.m;
    const Mask rn = bit(n), rm = bit(m), fn = pr ? dr(n) : fp(n), fm = pr ? dr(m) : fp(m);
    switch (op) {
        case Op::NOP:
            return {MT};
        case Op::MOV:
            return {MT, rm, rn, 0};
        case Op::CLRT:
        case Op::SETT:
            return {MT, 0, t};
        case Op::CMP_EQ_I:
        case Op::TST_I:
            return {MT, r0, t};
        case Op::CMP_PZ:
        case Op::CMP_PL:
            return {MT, rn, t};
        case Op::CMP_EQ:
        case Op::CMP_GT:
        case Op::CMP_GE:
        case Op::CMP_HI:
        case Op::CMP_HS:
        case Op::CMP_STR:
        case Op::TST:
            return {MT, rm | rn, t};
        case Op::MOV_I:
            return {EX, 0, rn};
        case Op::MOVA:
            return {EX, 0, r0};
        case Op::MOVT:
            return {EX, t, rn};
        case Op::MOV_W_PCREL:
        case Op::MOV_L_PCREL:
            return {LS, 0, rn, 2};
        case Op::MOV_B_L:
        case Op::MOV_W_L:
        case Op::MOV_L_L:
        case Op::MOV_L_L_DISP:
            return {LS, rm, rn, 2};
        case Op::MOV_B_LI:
        case Op::MOV_W_LI:
        case Op::MOV_L_LI:
            return {LS, rm, rn, 2, 1, rm & ~rn};
        case Op::MOV_B_L_R0:
        case Op::MOV_W_L_R0:
        case Op::MOV_L_L_R0:
            return {LS, rm | r0, rn, 2};
        case Op::MOV_B_L_DISP0:
        case Op::MOV_W_L_DISP0:
            return {LS, rm, r0, 2};
        case Op::MOV_B_L_GBR:
        case Op::MOV_W_L_GBR:
        case Op::MOV_L_L_GBR:
            return {LS, gbr, r0, 2};
        case Op::MOV_B_S:
        case Op::MOV_W_S:
        case Op::MOV_L_S:
        case Op::MOV_L_S_DISP:
            return {LS, rn | rm};
        case Op::MOV_B_SD:
        case Op::MOV_W_SD:
        case Op::MOV_L_SD:
            return {LS, rn | rm, rn};
        case Op::MOV_B_S_R0:
        case Op::MOV_W_S_R0:
        case Op::MOV_L_S_R0:
            return {LS, r0 | rn | rm};
        case Op::MOV_B_S_DISP0:
        case Op::MOV_W_S_DISP0:
            return {LS, rm | r0};
        case Op::MOV_B_S_GBR:
        case Op::MOV_W_S_GBR:
        case Op::MOV_L_S_GBR:
            return {LS, gbr | r0};
        case Op::MOVCA_L: {
            Timing result{LS, rn | r0};
            result.ma = 7;
            return result;
        }
        case Op::OCBI:
        case Op::OCBP:
        case Op::OCBWB:
        case Op::PREF:
            return {LS, rn};
        case Op::NEG:
        case Op::NOT:
        case Op::EXTS_B:
        case Op::EXTS_W:
        case Op::EXTU_B:
        case Op::EXTU_W:
        case Op::SWAP_B:
        case Op::SWAP_W:
            return {EX, rm, rn};
        case Op::NEGC:
            return {EX, rm | t, rn | t};
        case Op::ADD:
        case Op::SUB:
        case Op::XTRCT:
        case Op::SHAD:
        case Op::SHLD:
        case Op::OR:
        case Op::AND:
        case Op::XOR:
            return {EX, rn | rm, rn};
        case Op::ADDC:
        case Op::SUBC:
            return {EX, rn | rm | t, rn | t};
        case Op::ADDV:
        case Op::SUBV:
            return {EX, rn | rm, rn | t};
        case Op::DIV0S:
            return {EX, rm | rn, sr | t};
        case Op::DIV0U:
            return {EX, 0, sr | t};
        case Op::DIV1:
            return {EX, rn | rm | t | sr, rn | sr | t};
        case Op::AND_I:
        case Op::XOR_I:
        case Op::OR_I:
            return {EX, r0, r0};
        case Op::TST_B_GBR:
            return {CO, r0 | gbr, t, 3, 3};
        case Op::OR_B_GBR:
        case Op::XOR_B_GBR:
        case Op::AND_B_GBR:
            return {CO, r0 | gbr, 0, 4, 4};
        case Op::TAS_B:
            return {CO, rn, t, 5, 5};
        case Op::ROTCL:
        case Op::ROTCR:
            return {EX, rn | t, rn | t};
        case Op::DT:
        case Op::ROTL:
        case Op::ROTR:
        case Op::SHAR:
        case Op::SHAL:
        case Op::SHLL:
        case Op::SHLR:
            return {EX, rn, rn | t};
        case Op::ADD_I:
        case Op::SHLL2:
        case Op::SHLL8:
        case Op::SHLL16:
        case Op::SHLR2:
        case Op::SHLR8:
        case Op::SHLR16:
            return {EX, rn, rn};
        case Op::BF:
        case Op::BT:
        case Op::BF_S:
        case Op::BT_S:
            return {BR, t};
        case Op::BRA:
            return {BR};
        case Op::BSR:
            return {BR, 0, pr_reg, 2, 1, 0, 0, 0, 0, 6};
        case Op::JSR:
        case Op::BSRF:
            return {CO, rm, pr_reg, 3, 2, 0, 0, 0, 0, 6};
        case Op::JMP:
        case Op::BRAF:
            return {CO, rm, 0, 3, 2};
        case Op::RTS:
            return {CO, pr_reg, 0, 3, 2};
        case Op::RTE:
            return {CO, 0, sr | t, 5, 5};
        case Op::TRAPA:
            return {CO, 0, 0, 7, 7};
        case Op::SLEEP:
            return {CO, 0, 0, 4, 4};
        case Op::CLRS:
        case Op::SETS:
            return {CO, 0, sr};
        case Op::LDTLB:
            return {CO};
        case Op::MUL_L:
        case Op::MULS_W:
        case Op::MULU_W:
        case Op::DMULS_L:
        case Op::DMULU_L:
        case Op::MAC_L:
        case Op::MAC_W: {
            const bool mac = op == Op::MAC_L || op == Op::MAC_W;
            const bool both = mac || op == Op::DMULS_L || op == Op::DMULU_L;
            Timing result{CO,
                          rn | rm | (mac ? mach | macl : 0),
                          macl | (both ? mach : 0),
                          4,
                          2,
                          mac ? rn | rm : 0};
            result.f1 = 12;
            result.shared = true;
            return result;
        }
        case Op::LDS_PR:
        case Op::LDS_L_PR:
            return {CO, rm, pr_reg, 3, 2, op == Op::LDS_PR ? 0 : rm, 0, 0, 0, 6};
        case Op::STS_PR:
        case Op::STS_L_PR:
            return {CO, pr_reg | (op == Op::STS_PR ? 0 : rn), rn, 2, 2, 0, 0, 0, 0, 1};
        case Op::CLRMAC:
        case Op::LDS_MACL:
        case Op::LDS_MACH:
        case Op::LDS_L_MACL:
        case Op::LDS_L_MACH: {
            const bool clear = op == Op::CLRMAC;
            const bool low = op == Op::LDS_MACL || op == Op::LDS_L_MACL;
            Timing result{CO,
                          clear ? 0 : rm,
                          clear ? mach | macl
                          : low ? macl
                                : mach,
                          3,
                          1,
                          op == Op::LDS_L_MACL || op == Op::LDS_L_MACH ? rm : 0};
            result.f1 = 6;
            result.shared = true;
            return result;
        }
        case Op::STS_MACL:
        case Op::STS_MACH:
            return {CO, op == Op::STS_MACL ? macl : mach, rn, 3};
        case Op::STS_L_MACL:
        case Op::STS_L_MACH:
            return {CO, (op == Op::STS_L_MACL ? macl : mach) | rn, rn};
        case Op::LDC_SR:
        case Op::LDC_GBR:
        case Op::LDC_VBR:
        case Op::LDC_SSR:
        case Op::LDC_SPC:
        case Op::LDC_DBR:
        case Op::LDC_SGR:
        case Op::LDC_BANK:
        case Op::LDC_L_SR:
        case Op::LDC_L_GBR:
        case Op::LDC_L_VBR:
        case Op::LDC_L_SSR:
        case Op::LDC_L_SPC:
        case Op::LDC_L_DBR:
        case Op::LDC_L_SGR:
        case Op::LDC_L_BANK: {
            const bool status = op == Op::LDC_SR || op == Op::LDC_L_SR;
            const bool global = op == Op::LDC_GBR || op == Op::LDC_L_GBR;
            return {CO,
                    rm,
                    status   ? sr | t
                    : global ? gbr
                             : 0,
                    status ? 4u : 3u,
                    status   ? 4u
                    : global ? 3u
                             : 1u,
                    op >= Op::LDC_L_SR ? rm : 0,
                    0,
                    0,
                    0,
                    6};
        }
        case Op::STC_SR:
        case Op::STC_GBR:
        case Op::STC_VBR:
        case Op::STC_SSR:
        case Op::STC_SPC:
        case Op::STC_SGR:
        case Op::STC_DBR:
        case Op::STC_BANK:
        case Op::STC_L_SR:
        case Op::STC_L_GBR:
        case Op::STC_L_VBR:
        case Op::STC_L_SSR:
        case Op::STC_L_SPC:
        case Op::STC_L_SGR:
        case Op::STC_L_DBR:
        case Op::STC_L_BANK: {
            const unsigned rate = op == Op::STC_SGR || op == Op::STC_L_SGR ? 3 : 2;
            Mask src = op == Op::STC_SR || op == Op::STC_L_SR ? sr | t : 0;
            if (op == Op::STC_GBR || op == Op::STC_L_GBR)
                src = gbr;
            return {CO, src | (op >= Op::STC_L_SR ? rn : 0), rn, rate, rate, 0, 0, 0, 0, 1};
        }
        case Op::FLDI0:
        case Op::FLDI1:
            return {LS, 0, fp(n), 0};
        case Op::FMOV:
            return {LS, transfer(m, sz), transfer(n, sz), 0};
        case Op::FMOV_LOAD:
        case Op::FMOV_LOAD_R0:
        case Op::FMOV_LOAD_INC:
            return {LS, rm | (op == Op::FMOV_LOAD_R0 ? r0 : 0), transfer(n, sz), 2,
                    1,  op == Op::FMOV_LOAD_INC ? rm : 0};
        case Op::FMOV_STORE:
        case Op::FMOV_STORE_R0:
        case Op::FMOV_STORE_DEC: {
            Timing result{LS, rn | transfer(m, sz) | (op == Op::FMOV_STORE_R0 ? r0 : 0),
                          op == Op::FMOV_STORE_DEC ? rn : 0};
            result.fp_store = true;
            return result;
        }
        case Op::FSTS:
            return {LS, fpul, fp(n), 0};
        case Op::FLDS:
            return {LS, fp(n), fpul, 0};
        case Op::FNEG:
        case Op::FABS:
            return {LS, fn, fn, 0};
        case Op::LDS_FPUL:
            return {LS, rm, fpul};
        case Op::LDS_L_FPUL:
            return {CO, rm, fpul, 2, 1, rm};
        case Op::LDS_FPSCR:
        case Op::LDS_L_FPSCR:
            return {CO, rm, fpscr | fp_mode, 4, 1, op == Op::LDS_L_FPSCR ? rm : 0, 14};
        case Op::STS_FPUL:
            return {LS, fpul, rn, 3};
        case Op::STS_FPSCR:
            return {CO, fpscr, rn, 3};
        case Op::STS_L_FPUL:
            return {CO, fpul | rn, rn};
        case Op::STS_L_FPSCR:
            return {CO, fpscr | rn, rn};
        case Op::FSCHG:
        case Op::FRCHG:
            return {FE, 0, fp_mode, 1, 1, 0, 1};
        case Op::FIPR: {
            Timing result{FE, (15 * fp(m)) | (15 * fp(n)), fp(n + 3), 4, 1, 0, 2, 0, 1};
            result.wide_input = true;
            return result;
        }
        case Op::FTRV: {
            Timing result{FE, (15 * fp(n)) | (0xffffull << 32), 15 * fp(n), 7, 1, 0, 30, 0, 15};
            result.anti = 5;
            result.wide_input = true;
            return result;
        }
        case Op::FADD:
        case Op::FSUB:
        case Op::FMUL:
            if (pr) {
                Timing result{FE, fn | fm, fn, 8, 1, 0, 63};
                result.anti = 2;
                result.wide_input = true;
                return result;
            }
            return {FE, fn | fm, fn, 3, 1, 0, 1};
        case Op::FMAC:
            return {FE, fp(0) | fp(n) | fp(m), fp(n), 3, 1, 0, 1};
        case Op::FCMP_EQ:
        case Op::FCMP_GT:
            if (pr) {
                Timing result{CO, fn | fm, t, 3, 2, 0, 3};
                result.wide_input = true;
                return result;
            }
            return {FE, fn | fm, t, 2, 1, 0, 1};
        case Op::FLOAT:
        case Op::FTRC:
        case Op::FCNVDS:
        case Op::FCNVSD: {
            const bool wide = pr || op == Op::FCNVDS || op == Op::FCNVSD;
            const bool input = op == Op::FCNVDS || op == Op::FTRC;
            Mask reg = wide ? dr(n) : fp(n);
            Timing result{FE, input ? reg : fpul, input ? fpul : reg, wide ? 4u : 3u, 1,
                          0,  wide ? 3u : 1u};
            result.wide_input = wide;
            return result;
        }
        case Op::FDIV:
        case Op::FSQRT: {
            const bool div = op == Op::FDIV;
            const unsigned latency = (pr ? 24u : 11u) + (div ? 1u : 0u);
            const unsigned duration = latency - 2;
            Timing result{FE, div ? fn | fm : fn, fn, latency};
            result.wide_input = pr;
            result.f1 = pr ? 3u | (7u << (duration - 3)) : 1u << (duration - 1);
            result.f3 = (1u << duration) - 1;
            return result;
        }
        // SH-4 extensions outside table 8.3. Use a short FE operation estimate.
        case Op::FSRRA:
            return {FE, fp(n), fp(n), 4, 1, 0, 1};
        case Op::FSCA:
            return {FE, fpul, dr(n), 4, 1, 0, 1};
        case Op::Count:
        case Op::Invalid:
            return {CO};
    }
    return {CO};
}
}  // namespace

void Pipeline::reset() noexcept {
    next_ = partner_groups_ = slot_latency_ = penalty_ = 0;
    live_ = locked_ = first_writes_ = from_fp_ = from_ls_ = 0;
    f0_ = f1_ = shared_f1_ = f3_ = sx_ = ma_ = 0;
    conditional_ = fast_trc_ = false;
    prev_load_ = 0;
}

unsigned Pipeline::issue(const Instr& ins, bool pr, bool sz) noexcept {
    const auto op = ins.op;
    auto d = describe(ins, pr, sz);
    const auto writes = d.writes | d.increment;
    const bool compute = d.group == FE || (d.wide_input && d.group == CO);
    if (compute || ((d.reads | writes) & fp_regs))
        d.reads |= fp_mode;

    // Table 8.2. RAW is checked by the scoreboard, including zero-latency forwarding.
    // Only the first instruction of an unfilled pair can accept a partner.
    const bool can_pair = (partner_groups_ & d.group) && !(first_writes_ & writes);
    unsigned start = next_ - (can_pair ? 1 : 0);
    for (auto mask = d.reads & live_; mask; mask &= mask - 1) {
        const unsigned k = std::countr_zero(mask);
        unsigned when = ready_[k];
        if (from_ls_ & bit(k)) {
            if ((op == Op::SHAD || op == Op::SHLD) && k == ins.m && (prev_load_ & bit(k)))
                ++when;
            if (d.wide_input && (fp_regs & bit(k)))
                when = wide_ready_[k - 16];
        }
        if (from_fp_ & bit(k)) {
            if (op == Op::STS_FPUL && fast_trc_)
                when -= 2;
            else if ((d.fp_store && (fp_regs & bit(k))) || op == Op::STS_FPUL ||
                     op == Op::STS_L_FPUL)
                --when;
        }
        if ((mach | macl) & bit(k)) {
            if (op == Op::STS_L_MACL || op == Op::STS_L_MACH)
                ++when;
            else if (op == Op::MAC_L || op == Op::MAC_W)
                when -= 2;
        }
        start = std::max(start, when);
    }
    if (d.group == LS) {
        for (auto bits = writes & locked_; bits; bits &= bits - 1)
            start = std::max(start, no_overwrite_[std::countr_zero(bits) - 16]);
    }

    // F1 can be reserved well after issue (divide, square root). Shift reservations
    // relative to this issue, not the preceding instruction's completion time.
    const unsigned base = next_ ? next_ - 1 : 0;
    auto shift = [&](unsigned mask) { return (start - base < 32) ? mask >> (start - base) : 0u; };
    if (d.group == LS && !d.ma)
        d.ma = 1;
    while ((shift(f0_) & d.f0) || (shift(f1_ | (d.shared ? 0 : shared_f1_)) & d.f1) ||
           (shift(f3_) & d.f3) || (shift(sx_) & d.sx) || (shift(ma_) & d.ma))
        ++start;
    const unsigned end = start + d.rate;
    const unsigned old_next = next_;
    next_ = end;
    penalty_ = 0;
    if (slot_latency_) {
        if (conditional_)
            penalty_ = end == old_next ? 1u : 0u;
        else
            next_ = std::max(end, old_next + slot_latency_ - 1);
        slot_latency_ = 0;
    } else if (op == Op::BT || op == Op::BF) {
        penalty_ = ins.imm != 0 ? 1 : 0;
    } else if (has_delay_slot(op)) {
        conditional_ = op == Op::BT_S || op == Op::BF_S;
        slot_latency_ = conditional_ ? (ins.imm ? 2 : 0) : 2;
    }
    const unsigned advance = next_ - 1 - start;
    auto reserve = [&](unsigned& mask, unsigned use) { mask = (shift(mask) | use) >> advance; };
    reserve(f0_, d.f0);
    reserve(f1_, d.shared ? 0 : d.f1);
    reserve(shared_f1_, d.shared ? d.f1 : 0);
    reserve(f3_, d.f3);
    reserve(sx_, d.sx);
    reserve(ma_, d.ma);

    partner_groups_ = 0;
    if (start >= old_next && d.group != CO && next_ == start + 1)
        partner_groups_ = (MT | EX | BR | LS | FE) & ~(d.group == MT ? 0u : d.group);
    // Figure 8.3(e): MOV R0,R1 followed by ADD R2,R1 forwards R1 in the same cycle.
    first_writes_ = d.latency ? writes : 0;
    live_ |= writes;
    from_ls_ &= ~writes;
    from_fp_ &= ~writes;
    prev_load_ = 0;
    if (d.group == LS) {
        from_ls_ |= d.writes;
        if (d.latency == 2)
            prev_load_ = d.writes;
    }
    if (d.writes & fpul)
        fast_trc_ = op == Op::FTRC && !pr;
    for (auto bits = writes; bits; bits &= bits - 1) {
        const unsigned k = std::countr_zero(bits);
        unsigned latency = (bit(k) & d.increment) ? d.rate : d.latency;
        if (bit(k) & fp_regs) {
            if (op == Op::FTRV) {
                constexpr unsigned times[] = {5, 5, 6, 7};
                latency = times[k & 3];
            } else if (d.wide_input && op != Op::FIPR && (k & 1))
                --latency;
            if (d.group == LS)
                wide_ready_[k - 16] = start + 3;
        }
        ready_[k] = start + latency;
    }
    if (compute) {
        from_fp_ |= d.writes;
        // Status flags have a separate write-back. Independent FE instructions can
        // proceed without waiting for one another's FPSCR.
        const unsigned flags = (d.writes & t) ? 2 : (d.writes & fp_mode) ? 3 : 1;
        ready_[53] = std::max((live_ & fpscr) ? ready_[53] : 0u, start + d.latency + flags);
        live_ |= fpscr;
        for (auto bits = (d.writes | (d.anti ? d.reads : 0)) & fp_regs; bits; bits &= bits - 1) {
            const unsigned k = std::countr_zero(bits);
            unsigned wait = d.anti;
            if (d.writes & bit(k))
                wait = std::max(wait, d.latency - (d.f3 ? 1 : 2));
            auto& deadline = no_overwrite_[k - 16];
            deadline = std::max((locked_ & bit(k)) ? deadline : 0u, start + wait);
            locked_ |= bit(k);
        }
    }
    return next_ - old_next;
}

}  // namespace dream::sh4::timing
