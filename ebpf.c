// vim: ts=2:sw=2
#include "core.h"

// eBPF, instruction set v4 (Linux 6.6): signed division and sign extension
// are instructions. 8 bytes each: opcode, dst | src << 4, a 16-bit offset, a
// 32-bit immediate, little endian. r0 is acc (and the result), r1 tmp, r1-r5
// the arguments, which calls change; r6-r9 are kept by calls: r6-r8 hold
// locals and r9 is the stack pointer, set from the read-only frame pointer
// r10 by open: the stack is a 512-byte frame below r10. Locals are at r10 +
// slot, pushed values below them. No reals, no C ABI: a helper is called by
// its number (syscall), another function of the program by its distance
enum { eb_acc = 0, eb_tmp = 1, eb_arg = 1, eb_held = 2, eb_loc = 6, eb_sp = 9, eb_fp = 10 };

enum {
  eb_ld = 0x00, eb_ldx = 0x01, eb_stx = 0x03, eb_alu = 0x04, eb_jmp = 0x05, eb_jmp32 = 0x06, eb_alu64 = 0x07,
  eb_k = 0x00, eb_x = 0x08,
  // alu: the signed div and mod are div and mod with offset 1, movsx mov with
  // the bits it extends from
  eb_add = 0x00, eb_sub = 0x10, eb_mul = 0x20, eb_div = 0x30, eb_or = 0x40, eb_and = 0x50,
  eb_lsh = 0x60, eb_mod = 0x90, eb_xor = 0xa0, eb_mov = 0xb0, eb_arsh = 0xc0,
  // jmp
  eb_ja = 0x00, eb_jeq = 0x10, eb_jne = 0x50, eb_jsgt = 0x60, eb_jsge = 0x70,
  eb_call = 0x80, eb_exit = 0x90, eb_jslt = 0xc0, eb_jsle = 0xd0,
  // ld, ldx, stx: mode and size
  eb_mem = 0x60, eb_dw = 0x18,
};
#define EB_LOCAL 1 // call src: a function of the program, imm its distance in instructions

static void ebpf_off(byte* inst, s32i off) { inst[2] = (byte)off, inst[3] = (byte)(off >> 8); }
static void ebpf_imm(byte* inst, s32i imm) { for(u32i i = 0; i < 4; i++) inst[4 + i] = (byte)((u32i)imm >> 8 * i); }

// the instruction at p
static void ebpf_code(byte* p, byte op, u32i dst, u32i src, s32i off, s32i imm) {
  p[0] = op, p[1] = (byte)(dst | src << 4);
  ebpf_off(p, off);
  ebpf_imm(p, imm);
}

void ebpf_put(file* text, byte op, u32i dst, u32i src, s32i off, s32i imm) {
  if(text->body + 8 > text->tail) fail("text section overflow\n");
  ebpf_code(text->body, op, dst, src, off, imm);
  text->body += 8;
}

static void ebpf_real(void) { fail("ebpf has no reals\n"); }

// the instructions from the one after at to dest
static s64i ebpf_span(const byte* at, const byte* dest) { return (dest - at) / 8 - 1; }

static byte ebpf_bytes(u32i size) { return size == 1? 0x10: size == 2? 0x08: size == 4? 0x00: eb_dw; }

// dst op= src, or the constant imm (sign extended on 64 bits)
static void ebpf_alu(file* text, bool wide, byte op, u32i dst, u32i src, s32i imm, bool reg) {
  ebpf_put(text, (wide? eb_alu64: eb_alu) | op | (reg? eb_x: eb_k), dst, reg? src: 0, 0, reg? 0: imm);
}

static void ebpf_mov(file* text, u32i dst, u32i src) { ebpf_alu(text, 1, eb_mov, dst, src, 0, 1); }

static void ebpf_ldx(file* text, u32i size, u32i dst, u32i src, s32i off) {
  ebpf_put(text, eb_ldx | eb_mem | ebpf_bytes(size), dst, src, off, 0);
}

static void ebpf_stx(file* text, u32i size, u32i dst, u32i src, s32i off) {
  ebpf_put(text, eb_stx | eb_mem | ebpf_bytes(size), dst, src, off, 0);
}

// argument register i, r1-r5
static u32i ebpf_arg(u32i i) {
  if(i >= 5) fail("ebpf: a call takes at most 5 arguments\n");
  return eb_arg + i;
}

// the register of a rop operand: local r r6 + r, acc r0, tmp r1, argument i
static u32i ebpf_reg(s32i x) {
  return x >= 0? eb_loc + (u32i)x: x == ACC? eb_acc: x == TMP? eb_tmp: ebpf_arg((u32i)(ARG - x));
}

// scratch k r2 + k, free between calls; from HELD up the register of locals
// k - HELD
static u32i ebpf_held(u32i k) { return k < HELD? eb_held + k: eb_loc + k - HELD; }

void ebpf_move(file* text, s32i n) { ebpf_alu(text, 0, eb_mov, eb_acc, 0, n, 0); }
void ebpf_load(file* text, s32i slot, u32i size) { ebpf_ldx(text, size, eb_acc, eb_fp, slot); }
void ebpf_stor(file* text, s32i slot, u32i size) { ebpf_stx(text, size, eb_fp, eb_acc, slot); }
void ebpf_peek(file* text, s32i slot, u32i size) { ebpf_ldx(text, size, eb_tmp, eb_fp, slot); }
void ebpf_read(file* text, u32i size)            { ebpf_ldx(text, size, eb_acc, eb_acc, 0); }

void ebpf_fill(file* text, u32i size) {
  ebpf_stx(text, size, eb_acc, eb_tmp, 0);
  ebpf_mov(text, eb_acc, eb_tmp);
}

void ebpf_addr(file* text, s32i slot) {
  ebpf_mov(text, eb_acc, eb_fp);
  ebpf_alu(text, 1, eb_add, eb_acc, 0, slot, 0);
}

// r0 = a 64-bit constant (two instructions), which site sets to the distance
// from the glob to its data: eBPF has no pc-relative address, so the object
// writer turns it into a reference to a map value (data) or to a function
void ebpf_glob(file* text) {
  ebpf_put(text, eb_ld | eb_dw, eb_acc, 0, 0, 0);
  ebpf_put(text, 0, 0, 0, 0, 0);
}

void ebpf_site(const file* text, byte* glob, s64i dist) {
  (void)text;
  ebpf_imm(glob, (s32i)dist);
  ebpf_imm(glob + 8, (s32i)(dist >> 32));
}

// r9 -= 8, [r9] = r0
void ebpf_push(file* text) {
  ebpf_alu(text, 1, eb_add, eb_sp, 0, -8, 0);
  ebpf_stx(text, 8, eb_sp, eb_acc, 0);
}

void ebpf_swap(file* text) { ebpf_mov(text, eb_tmp, eb_acc); }

void ebpf_pull(file* text) {
  ebpf_swap(text);
  ebpf_ldx(text, 8, eb_acc, eb_sp, 0);
  ebpf_alu(text, 1, eb_add, eb_sp, 0, 8, 0);
}

void ebpf_keep(file* text) { ebpf_push(text); }

// the push becomes a move and a nop (ja +0)
void ebpf_lift(const file* text, byte* keep, u32i k) {
  (void)text;
  ebpf_code(keep, eb_alu64 | eb_mov | eb_x, ebpf_held(k), eb_acc, 0, 0);
  ebpf_code(keep + 8, eb_jmp | eb_ja, 0, 0, 0, 0);
}

void ebpf_take(file* text, u32i k) {
  ebpf_swap(text);
  ebpf_mov(text, eb_acc, ebpf_held(k));
}

// wide: r0 = the low 32 bits of r0 sign extended (movsx), else zero extended
void ebpf_cast(file* text, bool wide) {
  if(wide) ebpf_put(text, eb_alu64 | eb_mov | eb_x, eb_acc, eb_acc, 32, 0);
  else ebpf_alu(text, 0, eb_mov, eb_acc, eb_acc, 0, 1);
}

// eBPF has no flags: a comparison that sets them (TEST) is kept here, a its
// left register, b its right one or, below 0, the constant n, for the flag or
// cond that follows it
static struct { u32i a; s32i b, n; bool wide; } ebpf_test;

static void ebpf_hold(u32i op, u32i a, s32i b, s32i n) {
  if(op & REAL) ebpf_real();
  ebpf_test.a = a, ebpf_test.b = b, ebpf_test.n = n, ebpf_test.wide = op & WIDE;
}

// a jump when comparison op held, or failed (!hold), off instructions on
static void ebpf_if(file* text, u32i op, bool hold, s32i off) {
  if(op & REAL) ebpf_real();
  op &= ~(WIDE | TEST);
  byte j = op == tokd('=', '=')? eb_jeq: op == tokd('!', '=')? eb_jne: op == '<'? eb_jslt:
           op == tokd('<', '=')? eb_jsle: op == '>'? eb_jsgt: eb_jsge;
  static const byte flip[16] = {[eb_jeq >> 4] = eb_jne, [eb_jne >> 4] = eb_jeq, [eb_jslt >> 4] = eb_jsge,
                               [eb_jsge >> 4] = eb_jslt, [eb_jsle >> 4] = eb_jsgt, [eb_jsgt >> 4] = eb_jsle};
  if(!hold) j = flip[j >> 4];
  bool reg = ebpf_test.b >= 0;
  ebpf_put(text, (ebpf_test.wide? eb_jmp: eb_jmp32) | j | (reg? eb_x: eb_k), ebpf_test.a,
           reg? (u32i)ebpf_test.b: 0, off, reg? 0: ebpf_test.n);
}

// r0 = 1 or 0: set before the jump when the comparison does not read r0
void ebpf_flag(file* text, u32i op) {
  if(ebpf_test.a != eb_acc && ebpf_test.b != eb_acc) {
    ebpf_move(text, 1);
    ebpf_if(text, op, 1, 1);
    ebpf_move(text, 0);
    return;
  }
  ebpf_if(text, op, 1, 2);
  ebpf_move(text, 0);
  ebpf_put(text, eb_jmp | eb_ja, 0, 0, 1, 0);
  ebpf_move(text, 1);
}

void ebpf_cond(file* text, u32i op, bool hold) { ebpf_if(text, op, hold, 0); }

// r0 = r0 op (num or r1), comparisons give 0 or 1; 64-bit when WIDE. x / 0
// is 0 and x % 0 is x, as eBPF defines them: no trap
void ebpf_calc(file* text, u32i op, bool cnst, s32i num) {
  u32i o = op & ~(WIDE | TEST);
  bool w = op & WIDE;
  byte a = o == '+'? eb_add: o == '-'? eb_sub: o == '&'? eb_and: o == '|'? eb_or: o == '^'? eb_xor:
           o == '*'? eb_mul: o == '/'? eb_div: o == '%'? eb_mod: o == tokd('<', '<')? eb_lsh:
           o == tokd('>', '>')? eb_arsh: 0xff;
  if(a == 0xff) { // a comparison
    ebpf_hold(op, eb_acc, cnst? -1: eb_tmp, num);
    if(!(op & TEST)) ebpf_flag(text, op);
    return;
  }
  ebpf_put(text, (w? eb_alu64: eb_alu) | a | (cnst? eb_k: eb_x), eb_acc, cnst? 0: eb_tmp,
           a == eb_div || a == eb_mod, cnst? num: 0); // offset 1: signed
}

// to op= by: =, + - & | ^ or a comparison, kept for flag or cond
void ebpf_rop(file* text, u32i op, s32i to, s32i by, s32i n) {
  u32i o = op & ~(WIDE | TEST), d = ebpf_reg(to), s = by == NUM? 0: ebpf_reg(by);
  bool w = op & WIDE;
  if(o == '=' && by != NUM && d == s && w) return;                // mov r, r: nothing
  byte a = o == '='? eb_mov: o == '+'? eb_add: o == '-'? eb_sub: o == '&'? eb_and: o == '|'? eb_or:
           o == '^'? eb_xor: 0xff;
  if(a == 0xff) { ebpf_hold(op, d, by == NUM? -1: (s32i)s, n); return; }
  ebpf_alu(text, w, a, d, s, n, by != NUM);
}

// r0 += by * scale, by sign extended from 32 bits unless wide, through r1
void ebpf_step(file* text, s32i by, u32i scale, bool wide) {
  u32i s = ebpf_reg(by);
  if(!wide) { ebpf_put(text, eb_alu64 | eb_mov | eb_x, eb_tmp, s, 32, 0); s = eb_tmp; } // movsx r1, w
  if(scale > 1) {
    if(s != eb_tmp) { ebpf_mov(text, eb_tmp, s); s = eb_tmp; }
    ebpf_alu(text, 1, eb_lsh, eb_tmp, 0, ilog(scale), 0);
  }
  ebpf_alu(text, 1, eb_add, eb_acc, s, 0, 1);
}

// eBPF keeps r6-r9 across calls itself: nothing to save
void ebpf_stow(file* text, u32i r, s32i slot, bool back) { (void)text, (void)r, (void)slot, (void)back; }

void ebpf_open(file* text) {
  ebpf_mov(text, eb_sp, eb_fp);
  ebpf_alu(text, 1, eb_add, eb_sp, 0, 0, 0);                      // r9 -= size, patched by size
}

// the frame and what is pushed below it share the 512 bytes: the verifier
// rejects a deeper stack
void ebpf_size(file* text, byte* func, s32i size) {
  (void)text;
  if(size > 512) fail("ebpf: a frame of %d bytes is past the 512 of the stack\n", size);
  ebpf_imm(func + 8, -size);
}

void ebpf_parm(file* text, u32i i, s32i slot) { ebpf_stx(text, 8, eb_fp, ebpf_arg(i), slot); }

void ebpf_args(file* text, u32i i) {
  ebpf_ldx(text, 8, ebpf_arg(i), eb_sp, 0);
  ebpf_alu(text, 1, eb_add, eb_sp, 0, 8, 0);
}

void ebpf_pass(file* text, u32i i) { ebpf_mov(text, ebpf_arg(i), eb_acc); }

void ebpf_dial(file* text) {
  ebpf_put(text, eb_jmp | eb_call, 0, EB_LOCAL, 0, 0);            // call, patched by link
}

// helper num: the arguments in r1-r5, the pushed number dropped
void ebpf_trap(file* text, u32i argc, s32i num) {
  if(num < 0) fail("ebpf: a helper's number is a constant\n");
  for(u32i i = argc; --i; ) ebpf_args(text, i - 1);
  ebpf_alu(text, 1, eb_add, eb_sp, 0, 8, 0);
  ebpf_put(text, eb_jmp | eb_call, 0, 0, 0, num);
}

void ebpf_done(file* text) { ebpf_put(text, eb_jmp | eb_exit, 0, 0, 0, 0); }
void ebpf_bare(file* text) { ebpf_done(text); }

// a program's entry: it returns what main does, its context (r1) passed on
void ebpf_boot(file* text) {
  ebpf_dial(text);
  ebpf_done(text);
}

void ebpf_link(const file* text, byte* boot, const byte* main) {
  (void)text;
  s64i d = ebpf_span(boot, main);
  if(d != (s32i)d) fail("call too far\n");
  ebpf_imm(boot, (s32i)d);
}

void ebpf_crt(file* text, const byte* main, const byte* start, clib c) {
  (void)text, (void)main, (void)start, (void)c;
  fail("ebpf: a program has no C library\n");
}

// another function of the program, from an object: it takes its arguments
// as otic's do. Through a pointer: callx, which LLVM emits and the kernel
// does not take yet (a # compiled for another target runs on the host)
byte* ebpf_ffi(file* text, const byte* func, u32i argc, u32i fixed, u32i real, osys os) {
  (void)fixed, (void)os;
  if(real) ebpf_real();
  if(!func) ebpf_read(text, 8);
  for(u32i i = argc; i--; ) ebpf_args(text, i);
  if(!func) { ebpf_put(text, eb_jmp | eb_call | eb_x, eb_acc, 0, 0, 0); return NULL; }
  byte* at = text->body;
  ebpf_dial(text);
  ebpf_link(text, at, func);
  return at;
}

// a caller passes arguments as otic does: no entry. A real fails where it is
// used: a # giving one runs on the host
void ebpf_hail(file* text, osys os, u32i argc, u32i real) { (void)text, (void)os, (void)argc, (void)real; }

void ebpf_when(file* text, bool nz) {
  ebpf_put(text, eb_jmp | (nz? eb_jne: eb_jeq) | eb_k, eb_acc, 0, 0, 0); // patched by back
}

void ebpf_jump(file* text) { ebpf_put(text, eb_jmp | eb_ja, 0, 0, 0, 0); }

// a ja past 32K instructions: gotol, whose distance is its immediate
static void ebpf_far(byte* inst, s64i d) {
  if(d != (s32i)d || (inst[0] != (eb_jmp | eb_ja) && d != (s16i)d)) fail("jump too far: %lld instructions\n", (long long)d);
  if(d == (s16i)d) { ebpf_off(inst, (s32i)d); return; }
  inst[0] = eb_jmp32 | eb_ja;
  ebpf_imm(inst, (s32i)d);
}

// prev is the end of the branch
void ebpf_back(const file* text, byte* prev) { ebpf_far(prev - 8, ebpf_span(prev - 8, text->body)); }

void ebpf_loop(file* text, const byte* dest) {
  byte* at = text->body;
  ebpf_jump(text);
  ebpf_far(at, ebpf_span(at, dest));
}

void ebpf_turn(file* text, bool real, bool wide)          { (void)text, (void)real, (void)wide; ebpf_real(); }
void ebpf_fop(file* text, u32i op, s32i to, s32i by)      { (void)text, (void)op, (void)to, (void)by; ebpf_real(); }
void ebpf_fimm(file* text, s32i to, u64i bits)            { (void)text, (void)to, (void)bits; ebpf_real(); }
void ebpf_fbit(file* text, bool in, s32i f, s32i x)       { (void)text, (void)in, (void)f, (void)x; ebpf_real(); }
void ebpf_fslot(file* text, bool store, s32i f, s32i slot) { (void)text, (void)store, (void)f, (void)slot; ebpf_real(); }
void ebpf_fstow(file* text, u32i r, s32i slot, bool back, u32i size) {
  (void)text, (void)r, (void)slot, (void)back, (void)size;
  ebpf_real();
}
void ebpf_fat(file* text, bool store, s32i f)             { (void)text, (void)store, (void)f; ebpf_real(); }
void ebpf_fkeep(file* text)                               { (void)text; ebpf_real(); }
void ebpf_flift(const file* text, byte* keep, u32i k)     { (void)text, (void)keep, (void)k; ebpf_real(); }
void ebpf_ftake(file* text, u32i k)                       { (void)text, (void)k; ebpf_real(); }
void ebpf_fpull(file* text)                               { (void)text; ebpf_real(); }

const emit ebpf = {
  .move = ebpf_move,
  .load = ebpf_load,
  .stor = ebpf_stor,
  .peek = ebpf_peek,
  .addr = ebpf_addr,
  .glob = ebpf_glob,
  .site = ebpf_site,
  .read = ebpf_read,
  .fill = ebpf_fill,
  .push = ebpf_push,
  .pull = ebpf_pull,
  .swap = ebpf_swap,
  .cast = ebpf_cast,
  .calc = ebpf_calc,
  .when = ebpf_when,
  .jump = ebpf_jump,
  .back = ebpf_back,
  .loop = ebpf_loop,
  .open = ebpf_open,
  .size = ebpf_size,
  .parm = ebpf_parm,
  .args = ebpf_args,
  .dial = ebpf_dial,
  .trap = ebpf_trap,
  .done = ebpf_done,
  .bare = ebpf_bare,
  .boot = ebpf_boot,
  .link = ebpf_link,
  .ffi  = ebpf_ffi,
  .crt  = ebpf_crt,
  .flag = ebpf_flag,
  .cond = ebpf_cond,
  .keep = ebpf_keep,
  .lift = ebpf_lift,
  .take = ebpf_take,
  .pass = ebpf_pass,
  .hail = ebpf_hail,
  .rop  = ebpf_rop,
  .stow = ebpf_stow,
  .turn = ebpf_turn,
  .step = ebpf_step,
  .fop  = ebpf_fop,
  .fimm = ebpf_fimm,
  .fbit = ebpf_fbit,
  .fslot = ebpf_fslot,
  .fstow = ebpf_fstow,
  .fat  = ebpf_fat,
  .fkeep = ebpf_fkeep,
  .flift = ebpf_flift,
  .ftake = ebpf_ftake,
  .fpull = ebpf_fpull,
  .cpu  = cpu_ebpf,
  .regs = 3,                                                        // r6-r8
  .framed = 1,                                                      // r9 is set by open
};
