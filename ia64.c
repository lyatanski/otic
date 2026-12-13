#include "core.h"

typedef struct { byte enc:3, x64:1; } regs;
typedef struct {
  regs base;
  regs indx;
  byte scale;
  union {
    s32i off4;
    char off1;
  };
} mems;
typedef struct {
  enum { nil, reg, mem, imm } type;
  union {
    regs reg;
    mems mem;
    s64i imm8;
    s32i imm4;
    s16i imm2;
    char imm1;
  };
} para;

#define r(name, val) const para name = {reg, .reg = {val, .x64=0}}
#define R(name, val) const para name = {reg, .reg = {val, .x64=1}}
r(eax, 0); r(ecx, 1); r(edx, 2); r(ebx, 3); r(esp, 4); r(ebp, 5); r(esi, 6); r(edi, 7);
R(rax, 0); R(rcx, 1); R(rdx, 2); R(rbx, 3); R(rsp, 4); R(rbp, 5); R(rsi, 6); R(rdi, 7);
R(ir8, 0); R(ir9, 1); R(ir10, 2); R(ir11, 3); R(ir12, 4); R(ir13, 5); R(ir14, 6); R(ir15, 7);
#undef  R
#undef  r

// REX: w 64-bit operand, r ModR/M reg, x SIB index, b ModR/M rm, SIB base or
// opcode reg
typedef struct { byte b:1, x:1, r:1, w:1, _:4; } rexs;
#define rex(...)   (*(byte*)&(rexs){._=4, __VA_ARGS__})

// mod: 0 memory, 1 with a disp8, 2 with a disp32, 3 register
typedef struct { byte rm:3, reg:3, mod:2; } modrms;
#define modrm(...) (*(byte*)&(modrms){__VA_ARGS__})

typedef struct { byte base:3, idx:3, ss:2; } sibs;
#define sib(...)   (*(byte*)&(sibs){__VA_ARGS__})

// the low opcode bits of some instructions: S operand size 8/32, D direction
// (1: reg <- r/m)
typedef struct { byte size:1, rm:1, _:6; } bitss;
#define bits(...)  (*(byte*)&(bitss){__VA_ARGS__})

// the low bytes of v: an immediate or displacement is emitted truncated
#define BODY(type) { type val = (type)v;                                     \
  if(text->body + sizeof(val) > text->tail) fail("text section overflow\n"); \
  text->body = copy(text->body, &val, sizeof(val)); }
void ib(file* text, u64i v) BODY(byte)
void iw(file* text, u64i v) BODY(u16i)
void id(file* text, u64i v) BODY(u32i)
void io(file* text, u64i v) BODY(u64i)
#undef  BODY

void ia64_push(file* text, para src) {
  ib(text, 0x50 + src.reg.enc);
}

void ia64_pop(file* text, para dst) {
  ib(text, 0x58 + dst.reg.enc);
}

void ia64_mov(file* text, para dst, para src) {
  int size = 4;
  if(size > 4) ib(text, rex(.w=1));

  bool swap = 0;
  if(mem == src.type) {
    swap = 1;
    para swp = dst; dst = src; src = swp;
  }
  byte mod = (mem == dst.type)?
    (0 == dst.mem.off4)? 0: (dst.mem.off1 == dst.mem.off4)? 1: 2: 3;

  if(imm == src.type) {
    if(dst.reg.x64 && src.imm8 == src.imm4) {
      ib(text, 0xc6 | bits(.size=size > 1));
      ib(text, modrm(.mod=mod, .reg=0, .rm=dst.reg.enc));
      if(src.imm4 == src.imm1) ib(text, src.imm1);
      else                     id(text, src.imm4);
    }
    else {
      // b8 does not support reg64 from imm32
      ib(text, 0xb8 + dst.reg.enc);
      if(src.imm8 == src.imm4) id(text, src.imm4);
      else                     io(text, src.imm8);
    }
  }
  else
  if(reg == src.type) {
    ib(text, 0x88 | bits(.rm=swap, .size=(size > 1)));
    ib(text, modrm(.mod=mod, .reg=src.reg.enc, .rm=dst.reg.enc));
    if(mem == dst.type) {
      // sib.idx 100 (rsp) means no index
      if(rsp.reg.enc == dst.mem.base.enc || rsp.reg.enc != dst.mem.indx.enc)
        ib(text, sib(.base=dst.mem.base.enc, .idx=dst.mem.indx.enc, .ss=dst.mem.scale));
      if(1 == mod) ib(text, dst.mem.off1);
      if(2 == mod) id(text, dst.mem.off4);
    }
  }
  else fail("mov encoding problem");
}

void ia64_call(file* text, para addr) {
  if(imm == addr.type) {
    ib(text, 0xe8);
    id(text, addr.imm8);
  }
  else {
    ib(text, 0xff);
    ib(text, modrm(.mod=3, .reg=2, .rm=addr.reg.enc));
  }
}

void ia64_ret(file* text) {
  ib(text, 0xc3);
}

// prev is the end of a rel32 branch
void ia64_mend(const file* text, byte* prev) {
  s32i dist = (s32i)(text->body - prev);
  copy(prev - 4, &dist, sizeof(dist));
}

void ia64_jump(file* text) {
  ib(text, 0xe9);
  id(text, 0); // patched by mend
}

void ia64_loop(file* text, const byte* dest) {
  s64i dist = dest - (text->body + 2);
  if((int8_t)dist == dist) { ib(text, 0xeb); ib(text, dist); }
  else                     { ib(text, 0xe9); id(text, dist - 3); }
}

typedef enum { jo, jno, jb, jae, je, jne, jbe, ja, js, jns, jp, jnp, jl, jge, jle, jg } cond;
void ia64_jmpc(file* text, cond oper, s32i offs) {
  if((int8_t)offs == offs) {
    ib(text, 0x70 + oper);
    ib(text, offs - 2);
  }
  else {
    iw(text, 0x0f80 + oper);
    id(text, offs - 6);
  }
}

typedef enum { test, not = 2, neg, umul, smul, udiv, sdiv } aext;
void ia64_aext(file* text, aext op, para src) {
  // dst is eax, div leaves the remainder in edx
  int size = 4;
  if(size > 4) ib(text, rex(.w=1));
  ib(text, 0xf6 | !!(size > 1));
  ib(text, modrm(.mod=3, .reg=op, .rm=src.reg.enc));
}

typedef enum { add, or, adc, sbb, and, sub, xor, cmp } calc;
void ia64_ical(file* text, calc op, para dst, para src) {
  bool imm1 = (int8_t)src.imm4 == src.imm4;
  ib(text, imm1? 0x83: 0x81); // sign-extended imm8 or imm32
  ib(text, modrm(.mod=3, .reg=op, .rm=dst.reg.enc));
  if(imm1) ib(text, src.imm4);
  else     id(text, src.imm4);
}

#define calc(op, code)                                                        \
void ia64_##op(file* text, para dst, para src) {                              \
  int size = 4;                                                               \
  if(size > 4) ib(text, rex(.w=1));                                           \
  if(imm == src.type) {                                                       \
    ia64_ical(text, op, dst, src);                                            \
  }                                                                           \
  else {                                                                      \
    ib(text, code | bits(.rm=0, .size=(size > 1)));                         \
    ib(text, modrm(.mod=3, .reg=src.reg.enc, .rm=dst.reg.enc));               \
  }                                                                           \
}
calc(add, 0x00)
calc(or,  0x08)
calc(adc, 0x10)
calc(sbb, 0x18)
calc(and, 0x20)
calc(sub, 0x28)
calc(xor, 0x30)
calc(cmp, 0x38)
#undef  calc

typedef enum { shl = 4, shr = 5, sar = 7 } shft;
void ia64_shft(file* text, shft op, para dst, para src) {
  // src can only be reg CL or imm
  int size = 4;
  if(size > 4) ib(text, rex(.w=1));
  if(imm == src.type && src.imm8 == 1) {
    ib(text, 0xd0 | bits(.size=(size > 1)));
    ib(text, modrm(.mod=3, .reg=op, .rm=dst.reg.enc));
  }
  else {
    ib(text, (imm == src.type? 0xc0: 0xd2) | bits(.size=(size > 1))); // d3: by cl
    ib(text, modrm(.mod=3, .reg=op, .rm=dst.reg.enc));
    if(imm == src.type) ib(text, src.imm8); // the cpu takes it mod 32, or 64
  }
}

// the condition code of comparison op. Reals are compared unsigned, an
// unordered pair (a NaN) setting ZF, PF and CF: < and <= are > and >= the
// other way round, which fail then, == and != are what flop leaves in ZF
cond ia64_cc(u32i op) {
  bool f = op & REAL;
  op &= ~(WIDE | TEST | REAL);
  if(f) return op == tokd('=', '=')? jne: op == tokd('!', '=')? je: op == '<' || op == '>'? ja: jae;
  return op == tokd('=', '=')? je: op == tokd('!', '=')? jne:
         op == '<'? jl: op == tokd('<', '=')? jle: op == '>'? jg: jge;
}

void ia64_flag(file* text, u32i op) {
  iw(text, 0x900f + (ia64_cc(op) << 8)); ib(text, modrm(.mod=3, .rm=eax.reg.enc)); // setcc al
  iw(text, 0xb60f); ib(text, modrm(.mod=3, .reg=eax.reg.enc, .rm=eax.reg.enc));     // movzx eax, al
}

void ia64_cond(file* text, u32i op, bool hold) {
  iw(text, 0x800f + ((ia64_cc(op) ^ !hold) << 8)); // jcc rel32, patched by mend
  id(text, 0);
}

// eax = eax / 2^k or eax % 2^k (rax when w), rounded toward zero: edx is
// 2^k - 1 when eax < 0, else 0, added before the shift, and x % 2^k is
// ((x + edx) & 2^k - 1) - edx
static void ia64_pow2(file* text, bool rem, bool w, s32i k) {
#define W if(w) ib(text, rex(.w=1))
  if(!k) { if(rem) ia64_xor(text, eax, eax); return; }
  W; ib(text, 0x99);                                                   // cdq, cqo
  W; ia64_shft(text, shr, edx, (para){imm, .imm8 = (w? 64: 32) - k});
  W; ia64_add(text, eax, edx);
  if(!rem) { W; ia64_shft(text, sar, eax, (para){imm, .imm8 = k}); return; }
  W; ia64_and(text, eax, (para){imm, .imm8 = ((s64i)1 << k) - 1});
  W; ia64_sub(text, eax, edx);
#undef  W
}

// eax = eax op (cnst? val: ecx), comparisons give 0 or 1; rax, rcx when WIDE.
// A constant keeps ecx unless op divides by one that is not a power of 2.
void ia64_calc(file* text, u32i op, bool cnst, s32i val) {
  bool w = op & WIDE;
  para src = cnst? (para){imm, .imm8 = val}: ecx;
#define W if(w) ib(text, rex(.w=1))
  switch(op & ~WIDE) {
    case '+': W; ia64_add(text, eax, src); break;
    case '-': W; ia64_sub(text, eax, src); break;
    case '&': W; ia64_and(text, eax, src); break;
    case '|': W; ia64_or (text, eax, src); break;
    case '^': W; ia64_xor(text, eax, src); break;
    case '*': W; // imul eax, eax, imm32 or imul eax, ecx
      if(cnst) { ib(text, 0x69); ib(text, modrm(.mod=3)); id(text, val); }
      else { iw(text, 0xaf0f); ib(text, modrm(.mod=3, .reg=eax.reg.enc, .rm=ecx.reg.enc)); }
      break;
    case '/': case '%':
      if(cnst && ilog(val) >= 0) { ia64_pow2(text, (op & ~WIDE) == '%', w, ilog(val)); break; }
      if(cnst) { W; ib(text, 0xc7); ib(text, modrm(.mod=3, .rm=ecx.reg.enc)); id(text, val); }
      W; ib(text, 0x99);             // cdq, cqo
      W; ia64_aext(text, sdiv, ecx); // idiv ecx
      if((op & ~WIDE) == '%') { W; ia64_mov(text, eax, edx); }
      break;
    case tokd('<', '<'): W; ia64_shft(text, shl, eax, src); break;
    case tokd('>', '>'): W; ia64_shft(text, sar, eax, src); break;
    default: // cmp, then setcc al; movzx eax, al unless TEST
      W; ia64_cmp(text, eax, src);
      if(!(op & TEST)) ia64_flag(text, op);
  }
#undef  W
}

// movq xmm<x>, r64 (in) or movq r64, xmm<x>
static void ia64_movq(file* text, bool in, byte x, byte r) {
  ib(text, 0x66); ib(text, rex(.w=1, .r=x > 7, .b=r > 7)); iw(text, in? 0x6e0f: 0x7e0f);
  ib(text, modrm(.mod=3, .reg=x & 7, .rm=r & 7));
}

// an SSE instruction on two xmm registers: its prefix (0 for none), the REX
// they need, 0f code
static void ia64_sse(file* text, byte pre, byte code, byte reg, byte rm) {
  if(pre) ib(text, pre);
  if(reg > 7 || rm > 7) ib(text, rex(.r=reg > 7, .b=rm > 7));
  ib(text, 0x0f); ib(text, code); ib(text, modrm(.mod=3, .reg=reg & 7, .rm=rm & 7));
}

// facc xmm0, ftmp xmm1, real local r xmm8 + r, spares from 8 xmm6 and xmm7,
// which Win64 keeps (no spares there); real scratch k is xmm2 + k, not kept
static byte ia64_xmm(s32i f) { return f >= 8? (byte)(6 + f - 8): f >= 0? (byte)(8 + f): f == ACC? 0: 1; }

// to op= by: movapd, addsd subsd mulsd divsd, or ucomisd, which compares <
// and <= the other way round. == and != leave ZF clear when equal and
// ordered (setnp al, sete cl, and cl, al)
void ia64_fop(file* text, u32i op, s32i to, s32i by) {
  u32i o = op & ~(WIDE | TEST | REAL);
  byte d = ia64_xmm(to), s = ia64_xmm(by);
  if(o == '=') { if(d != s) ia64_sse(text, 0x66, 0x28, d, s); return; }
  if(o == '+' || o == '-' || o == '*' || o == '/') {
    ia64_sse(text, 0xf2, (byte)(o == '+'? 0x58: o == '-'? 0x5c: o == '*'? 0x59: 0x5e), d, s);
    return;
  }
  bool back = o == '<' || o == tokd('<', '=');
  ia64_sse(text, 0x66, 0x2e, back? s: d, back? d: s);
  if(o == tokd('=', '=') || o == tokd('!', '=')) {
    iw(text, 0x9b0f); ib(text, 0xc0);           // setnp al
    iw(text, 0x940f); ib(text, 0xc1);           // sete cl
    iw(text, 0xc120);                           // and cl, al
  }
  if(!(op & TEST)) ia64_flag(text, op);
}

// xorps to, to for 0.0, else mov rax, imm64; movq to, rax
void ia64_fimm(file* text, s32i to, u64i bits) {
  byte x = ia64_xmm(to);
  if(!bits) { ia64_sse(text, 0, 0x57, x, x); return; }
  ib(text, rex(.w=1)); ib(text, 0xb8); io(text, bits);
  ia64_movq(text, 1, x, 0);
}

static byte ia64_reg(s32i x);

void ia64_fbit(file* text, bool in, s32i f, s32i x) {
  ia64_movq(text, in, ia64_xmm(f), ia64_reg(x));
}

// movsd xmm, [base+disp] or movsd [base+disp], xmm; base rbp or rax
static void ia64_fmem(file* text, bool store, byte x, byte base, s32i disp) {
  bool d8 = (int8_t)disp == disp;
  byte mod = base == rbp.reg.enc || disp? d8? 1: 2: 0;
  ib(text, 0xf2);
  if(x > 7) ib(text, rex(.r=1));
  iw(text, store? 0x110f: 0x100f);
  ib(text, modrm(.mod=mod, .reg=x & 7, .rm=base));
  if(mod == 1) ib(text, disp);
  if(mod == 2) id(text, disp);
}

void ia64_fslot(file* text, bool store, s32i f, s32i slot) { ia64_fmem(text, store, ia64_xmm(f), rbp.reg.enc, slot); }

// movsd, or movups for all 16 bytes, which Win64 keeps
void ia64_fstow(file* text, u32i r, s32i slot, bool back, u32i size) {
  byte x = ia64_xmm((s32i)r);
  bool d8 = (int8_t)slot == slot;
  if(size == 8) { ia64_fmem(text, !back, x, rbp.reg.enc, slot); return; }
  ib(text, rex(.r=x > 7)); iw(text, back? 0x100f: 0x110f);
  ib(text, modrm(.mod=d8? 1: 2, .reg=x & 7, .rm=rbp.reg.enc));
  if(d8) ib(text, slot);
  else   id(text, slot);
}
void ia64_fat(file* text, bool store, s32i f)              { ia64_fmem(text, store, ia64_xmm(f), rax.reg.enc, 0); }

void ia64_turn(file* text, bool real, bool wide) {
  if(real) { ib(text, 0xf2); if(wide) ib(text, rex(.w=1)); iw(text, 0x2a0f); ib(text, 0xc0); } // cvtsi2sd xmm0, eax/rax
  else { ib(text, 0xf2); ib(text, rex(.w=1)); iw(text, 0x2c0f); ib(text, 0xc0); }               // cvttsd2si rax, xmm0
}

void ia64_cast(file* text, bool wide) {
  if(wide) ib(text, rex(.w=1)), ib(text, 0x63);    // movsxd rax, eax
  else     ib(text, 0x89);                         // mov eax, eax
  ib(text, modrm(.mod=3));
}

void ia64_save(file* text) {
  ia64_push(text, rax);
}

void ia64_swap(file* text) {
  ib(text, rex(.w=1)); ia64_mov(text, ecx, eax); // mov rcx, rax
}

void ia64_pull(file* text) {
  ia64_swap(text);
  ia64_pop(text, rax);
}

void ia64_when(file* text, bool nz) {
  ib(text, rex(.w=1)); iw(text, 0xc085);      // test rax, rax
  iw(text, 0x840f + (nz << 8));               // je/jne rel32, patched by mend
  id(text, 0);
}

void ia64_move(file* text, s32i val) {
  ia64_mov(text, eax, (para){imm, .imm8=val});
}

// SysV argument registers: rdi rsi rdx rcx r8 r9
static const byte ia64_regs[] = { 7, 6, 2, 1, 8, 9 };

// mov reg, [base+disp] (a narrow load zero extends) or mov [base+disp], reg,
// of size bytes; base is rax or rbp
void ia64_disp(file* text, bool store, u32i size, byte reg, byte base, s32i disp) {
  bool d8 = (int8_t)disp == disp;
  byte mod = base == rbp.reg.enc || disp? d8? 1: 2: 0;
  if(store && size == 2) ib(text, 0x66);
  if(size == 8 || reg > 7) ib(text, rex(.w=size == 8, .r=reg > 7));
  if(!store && size < 4) iw(text, size == 1? 0xb60f: 0xb70f); // movzx
  else ib(text, (size == 1? 0x88: 0x89) | !store << 1);
  ib(text, modrm(.mod=mod, .reg=reg & 7, .rm=base));
  if(mod == 1) ib(text, disp);
  if(mod == 2) id(text, disp);
}

void ia64_load(file* text, s32i slot, u32i size) { ia64_disp(text, 0, size, 0, 5, slot); }
void ia64_stor(file* text, s32i slot, u32i size) { ia64_disp(text, 1, size, 0, 5, slot); }
void ia64_peek(file* text, s32i slot, u32i size) { ia64_disp(text, 0, size, 1, 5, slot); }
void ia64_read(file* text, u32i size)            { ia64_disp(text, 0, size, 0, 0, 0); }

void ia64_fill(file* text, u32i size) {
  ia64_disp(text, 1, size, 1, 0, 0);
  ib(text, rex(.w=1)); ia64_mov(text, eax, ecx); // mov rax, rcx
}

void ia64_addr(file* text, s32i slot) {
  bool d8 = (int8_t)slot == slot;
  ib(text, rex(.w=1)); ib(text, 0x8d);          // lea rax, [rbp+slot]
  ib(text, modrm(.mod=d8? 1: 2, .rm=rbp.reg.enc));
  if(d8) ib(text, slot);
  else   id(text, slot);
}

void ia64_glob(file* text) {
  ib(text, rex(.w=1)); ib(text, 0x8d);          // lea rax, [rip+rel32], patched by site
  ib(text, modrm(.rm=rbp.reg.enc));
  id(text, 0);
}

void ia64_site(const file* text, byte* glob, s64i dist) {
  (void)text;
  s32i rel = (s32i)(dist - 7);                  // relative to the end of the lea
  if(rel != dist - 7) fail("data too far\n");
  copy(glob + 3, &rel, sizeof(rel));
}

void ia64_parm(file* text, u32i i, s32i slot) {
  ia64_disp(text, 1, 8, ia64_regs[i], 5, slot);
}

// pop reg, r8-r15 too
void ia64_drop(file* text, byte reg) {
  if(reg > 7) ib(text, rex(.b=1));
  ib(text, 0x58 + (reg & 7));
}

void ia64_args(file* text, u32i i) {
  ia64_drop(text, ia64_regs[i]);
}

void ia64_pass(file* text, u32i i) {
  byte reg = ia64_regs[i];
  ib(text, rex(.w=1, .b=reg > 7)); ib(text, 0x89); ib(text, modrm(.mod=3, .reg=eax.reg.enc, .rm=reg & 7));
}

// the registers of locals: kept by a function called, in SysV and Win64
static const byte ia64_kept[] = { 3, 12, 13, 14, 15 }; // rbx r12 r13 r14 r15

// scratch k is r8 + k, free between calls; from HELD up, the register of
// locals k - HELD, kept by calls
static byte ia64_held(u32i k) { return k < HELD? (byte)(8 + k): ia64_kept[k - HELD]; }

void ia64_keep(file* text) {
  ia64_push(text, rax);
  iw(text, 0x9066);                             // xchg ax, ax: room for lift
}

void ia64_lift(const file* text, byte* keep, u32i k) {
  (void)text;
  byte r = ia64_held(k);
  keep[0] = rex(.w=1, .b=r > 7); keep[1] = 0x89; keep[2] = modrm(.mod=3, .reg=eax.reg.enc, .rm=r & 7); // mov r, rax
}

void ia64_take(file* text, u32i k) {
  byte r = ia64_held(k);
  ia64_swap(text);
  ib(text, rex(.w=1, .r=r > 7)); ib(text, 0x89); ib(text, modrm(.mod=3, .reg=r & 7, .rm=eax.reg.enc)); // mov rax, r
}

// movq rax, xmm0; push rax: 6 bytes, which lift makes movapd xmm2 + k, xmm0
// and a 2-byte nop, or movq r, xmm0 and a nop
void ia64_fkeep(file* text) {
  ia64_movq(text, 0, 0, 0);
  ia64_push(text, rax);
}

void ia64_flift(const file* text, byte* keep, u32i k) {
  file at = {keep, keep + 6, {0}};
  (void)text;
  if(k < HELD) { ia64_sse(&at, 0x66, 0x28, (byte)(2 + k), 0); iw(&at, 0x9066); }
  else { ia64_movq(&at, 0, 0, ia64_held(k)); ib(&at, 0x90); }
}

void ia64_ftake(file* text, u32i k) {
  ia64_sse(text, 0x66, 0x28, 1, 0);             // movapd xmm1, xmm0
  if(k < HELD) ia64_sse(text, 0x66, 0x28, 0, (byte)(2 + k));
  else ia64_movq(text, 1, 0, ia64_held(k));
}

void ia64_fpull(file* text) {
  ia64_sse(text, 0x66, 0x28, 1, 0);             // movapd xmm1, xmm0
  ia64_pop(text, rax);
  ia64_movq(text, 1, 0, 0);                     // movq xmm0, rax
}

// the spare registers, for the locals of a function that calls nothing: rdi
// and rsi, its first arguments, then rdx, which division takes
static const byte ia64_spare[] = { 7, 6, 2 };

static byte ia64_reg(s32i x) {
  if(x >= (s32i)sizeof ia64_kept) return ia64_spare[x - (s32i)sizeof ia64_kept];
  return x >= 0? ia64_kept[x]: x == ACC? 0: x == TMP? 1: ia64_regs[ARG - x];
}

// to op= by: mov, or add or and sub xor cmp by /digit; a constant not below
// 0 is moved on 32 bits, which clears the rest
void ia64_rop(file* text, u32i op, s32i to, s32i by, s32i n) {
  u32i o = op & ~(WIDE | TEST);
  byte d = ia64_reg(to), s = by == NUM? 0: ia64_reg(by);
  byte k = o == '='? 8: o == '+'? add: o == '|'? or: o == '&'? and: o == '-'? sub: o == '^'? xor: cmp;
  bool w = op & WIDE && !(by == NUM && k == 8 && n >= 0), i8 = (int8_t)n == n;
  if(k == 8 && by != NUM && d == s && w) return; // mov r, r on 64 bits: nothing
  if(w || d > 7 || s > 7) ib(text, rex(.w=w, .r=s > 7, .b=d > 7));
  if(by != NUM) {
    ib(text, k == 8? 0x89: k << 3 | 1);           // op r/m, reg
    ib(text, modrm(.mod=3, .reg=s & 7, .rm=d & 7));
  }
  else if(k == 8 && !w) { ib(text, 0xb8 + (d & 7)); id(text, n); } // mov reg, imm32
  else {
    ib(text, k == 8? 0xc7: i8? 0x83: 0x81);       // mov r/m, imm32 or op r/m, imm8 or imm32
    ib(text, modrm(.mod=3, .reg=k & 7, .rm=d & 7));
    if(k != 8 && i8) ib(text, n);
    else             id(text, n);
  }
}

// movsxd rcx, by unless wide, then add rax, by or lea rax, [rax+by*scale]
void ia64_step(file* text, s32i by, u32i scale, bool wide) {
  byte i = ia64_reg(by);
  if(!wide) { ib(text, rex(.w=1, .b=i > 7)); ib(text, 0x63); ib(text, modrm(.mod=3, .reg=ecx.reg.enc, .rm=i & 7)); i = ecx.reg.enc; }
  ib(text, rex(.w=1, .r=scale == 1 && i > 7, .x=scale != 1 && i > 7));
  if(scale == 1) { ib(text, 0x01); ib(text, modrm(.mod=3, .reg=i & 7, .rm=eax.reg.enc)); return; }
  ib(text, 0x8d); ib(text, modrm(.rm=4));                       // SIB, no displacement
  ib(text, sib(.ss=scale == 2? 1: scale == 4? 2: 3, .idx=i & 7, .base=eax.reg.enc));
}

void ia64_stow(file* text, u32i r, s32i slot, bool back) {
  ia64_disp(text, !back, 8, ia64_kept[r], 5, slot);
}

void ia64_open(file* text) {
  ia64_push(text, rbp);
  ib(text, 0x48); iw(text, 0xe589);           // mov rbp, rsp
  ib(text, 0x48); iw(text, 0xec81); id(text, 0); // sub rsp, imm32, patched by size
}

// a frame past 4K: the sub becomes a jmp to code after the function that grows
// rsp and comes back. It goes down a page at a time and touches each one, as
// Windows commits the stack only past its guard page
void ia64_size(file* text, byte* func, s32i size) {
  if(size <= 0xfff) { copy(func + 7, &size, sizeof(size)); return; }
  s32i to = (s32i)(text->body - (func + 9));
  func[4] = 0xe9; copy(func + 5, &to, sizeof(to)); // jmp rel32
  func[9] = 0x66; func[10] = 0x90;              // xchg ax, ax: a 2-byte nop
  if(size & 0xfff) {
    ib(text, 0x48); iw(text, 0xec81); id(text, (u32i)size & 0xfff); // sub rsp, size % 4K
    id(text, 0x24248548);                       // test [rsp], rsp
  }
  iw(text, 0xbb41); id(text, (u32i)size >> 12); // mov r11d, pages
  ib(text, 0x48); iw(text, 0xec81); id(text, 0x1000); // sub rsp, 4096
  id(text, 0x24248548);                         // test [rsp], rsp
  ib(text, 0x41); iw(text, 0xcbff);             // dec r11d
  iw(text, 0xf075);                             // jnz the sub
  to = (s32i)(func + 11 - (text->body + 5));
  ib(text, 0xe9); id(text, (u32i)to);           // jmp back
}

// Linux syscall: number in rax, arguments in rdi rsi rdx r10 r8 r9
void ia64_trap(file* text, u32i argc, s32i num) {
  (void)num;
  static const byte regs[] = { 7, 6, 2, 10, 8, 9 };
  for(u32i i = argc; --i; ) ia64_drop(text, regs[i - 1]);
  ia64_pop(text, rax);
  iw(text, 0x050f);                             // syscall
}

void ia64_dial(file* text) {
  ia64_call(text, (para){imm, .imm8 = 0});    // call rel32, patched by link
}

void ia64_done(file* text) {
  ib(text, 0xc9);                             // leave
  ia64_ret(text);
}

void ia64_bare(file* text) {
  ia64_ret(text);
}

// program entry: exit(main())
void ia64_boot(file* text) {
  ia64_call(text, (para){imm, .imm8 = 0});    // call main, patched by link
  ib(text, 0x89); ib(text, modrm(.mod=3, .reg=eax.reg.enc, .rm=edi.reg.enc)); // mov edi, eax
  ia64_mov(text, eax, (para){imm, .imm8 = 60}); // SYS_exit
  iw(text, 0x050f);                           // syscall
}

void ia64_link(const file* text, byte* boot, const byte* main) {
  (void)text;
  s32i rel = (s32i)(main - (boot + 5));       // call rel32 is relative to its end
  copy(boot + 1, &rel, sizeof(rel));
}

// called by boot: [rsp+8] is argc, argv follows it. start NULL: through the
// import slot whose address is in acc
void ia64_crt(file* text, const byte* main, const byte* start, clib c) {
  if(c == cl_bionic) { // __libc_init(rsp+8, 0, main, structors), the structors 48 0 bytes on the stack
    id(text, 0x247c8d48); ib(text, 0x08);         // lea rdi, [rsp+8]
    iw(text, 0xf631);                             // xor esi, esi
    ib(text, 0x48); iw(text, 0x158d);             // lea rdx, [rip+main]
    id(text, main - (text->body + 4));
    id(text, 0xf0e48348);                         // and rsp, -16
    iw(text, 0xc931);                             // xor ecx, ecx
    for(u32i k = 0; k < 6; k++) ib(text, 0x51);   // push rcx
    ib(text, 0x48); iw(text, 0xe189);             // mov rcx, rsp
  }
  else {
    id(text, 0x0824748b);                         // mov esi, [rsp+8]
    id(text, 0x24548d48); ib(text, 0x10);         // lea rdx, [rsp+16]
    ib(text, 0x48); iw(text, 0x3d8d);             // lea rdi, [rip+main]
    id(text, main - (text->body + 4));
    iw(text, 0xc931);                             // xor ecx, ecx
    ib(text, 0x45); iw(text, 0xc031);             // xor r8d, r8d
    ib(text, 0x45); iw(text, 0xc931);             // xor r9d, r9d
    id(text, 0xf0e48348);                         // and rsp, -16
  }
  if(start) { byte* at = text->body; ia64_dial(text); ia64_link(text, at, start); }
  else iw(text, 0x10ff);                          // call [rax]
  ib(text, 0xf4);                                 // hlt: start never returns
}

// SysV (Linux, macOS): integers in rdi rsi rdx rcx r8 r9, reals in xmm0-7,
// each in order, al = the vector registers used for a variadic callee. Win64:
// argument i in the ith of rcx rdx r8 r9, or xmm0-3 as well for a real, and
// on the stack past 32 bytes of shadow space. Both want rsp 16-byte aligned,
// which pushed operands may break: the old rsp is pushed twice, then rsp
// rounded down, so one copy is at [rsp+8] either way. A real result is in xmm0
byte* ia64_ffi(file* text, const byte* func, u32i argc, u32i fixed, u32i real, osys os) {
  (void)fixed;
  static const byte win[] = { 1, 2, 8, 9, 10, 0 }; // r10 and rax go on the stack
  byte room = os == os_win? argc > 4? 48: 32: 0;
  u32i ints = 0, flts = 0; // SysV: the registers of each kind taken
  for(u32i i = 0; i < argc; i++) real >> i & 1? flts++: ints++;
  u32i vecs = flts;
  if(!func) { ib(text, 0x4c); iw(text, 0x188b); } // mov r11, [rax]
  for(u32i i = argc; i--; ) {
    bool f = real >> i & 1;
    if(os == os_win) { ia64_drop(text, win[i]); if(f && i < 4) ia64_movq(text, 1, (byte)i, win[i]); }
    else if(f) { ia64_drop(text, 0); ia64_movq(text, 1, (byte)--flts, 0); } // pop rax, to its vector register
    else ia64_drop(text, ia64_regs[--ints]);
  }
  ib(text, 0x54);                                 // push rsp
  ib(text, 0xff); iw(text, 0x2434);               // push [rsp]
  id(text, 0xf0e48348);                           // and rsp, -16
  if(room) { id(text, 0xec8348 | room << 24); }   // sub rsp, room
  else if(vecs) ia64_move(text, vecs);            // mov eax, vecs
  else iw(text, 0xc031);                          // xor eax, eax
  if(argc > 4 && room) { id(text, 0x2454894c); ib(text, 32); } // mov [rsp+32], r10
  if(argc > 5 && room) { id(text, 0x24448948); ib(text, 40); } // mov [rsp+40], rax
  byte* at = func? text->body: NULL;
  if(func) { ia64_dial(text); ia64_link(text, at, func); }
  else { ib(text, 0x41); iw(text, 0xd3ff); }      // call r11
  if(real >> RETS & 1) ia64_movq(text, 0, 0, 0);  // movq rax, xmm0
  id(text, 0x24648b48); ib(text, room + 8);       // mov rsp, [rsp+room+8]
  return at;
}

// Win64 callers pass the arguments in rcx rdx r8 r9, xmm0-3 for reals, and
// past 32 bytes of shadow space, and keep rdi and rsi: the SysV registers otic
// takes them in. SysV callers pass reals in xmm0-7 and the rest in the
// integer registers in order: each moves to the register of its place. A real
// result goes back in xmm0
void ia64_hail(file* text, osys os, u32i argc, u32i real) {
  bool back = real >> RETS & 1;
  if(os != os_win) {
    u32i ints = 0, flts = 0;
    for(u32i i = 0; i < argc; i++) real >> i & 1? flts++: ints++;
    for(u32i i = argc; i--; ) { // down: a register moves to one past it, not yet read
      byte to = ia64_regs[i];
      if(real >> i & 1) { ia64_movq(text, 0, (byte)--flts, to); continue; }
      byte by = ia64_regs[--ints];
      if(by == to) continue;
      ib(text, rex(.w=1, .r=by > 7, .b=to > 7)); ib(text, 0x89); ib(text, modrm(.mod=3, .reg=by & 7, .rm=to & 7));
    }
    if(!back) return;
    ib(text, 0xe8); id(text, 6);                  // call the function, past what follows
    ia64_movq(text, 1, 0, 0);                     // movq xmm0, rax
    ia64_ret(text);
    return;
  }
  iw(text, 0x5657);                               // push rdi; push rsi
  ib(text, 0x48); iw(text, 0xcf89);               // mov rdi, rcx
  ib(text, 0x48); iw(text, 0xd689);               // mov rsi, rdx
  ib(text, 0x4c); iw(text, 0xc289);               // mov rdx, r8
  ib(text, 0x4c); iw(text, 0xc989);               // mov rcx, r9
  for(u32i i = 0; i < argc && i < 4; i++)
    if(real >> i & 1) ia64_movq(text, 0, (byte)i, ia64_regs[i]); // movq reg, xmm<i>
  id(text, 0x24448b4c); ib(text, 56);             // mov r8, [rsp+56]
  id(text, 0x244c8b4c); ib(text, 64);             // mov r9, [rsp+64]
  ib(text, 0xe8); id(text, back? 8: 3);           // call the function, past what follows
  if(back) ia64_movq(text, 1, 0, 0);              // movq xmm0, rax
  iw(text, 0x5f5e); ib(text, 0xc3);               // pop rsi; pop rdi; ret
}

const emit ia64 = {
  .move = ia64_move,
  .load = ia64_load,
  .stor = ia64_stor,
  .peek = ia64_peek,
  .addr = ia64_addr,
  .glob = ia64_glob,
  .site = ia64_site,
  .read = ia64_read,
  .fill = ia64_fill,
  .push = ia64_save,
  .pull = ia64_pull,
  .swap = ia64_swap,
  .cast = ia64_cast,
  .calc = ia64_calc,
  .when = ia64_when,
  .jump = ia64_jump,
  .back = ia64_mend,
  .loop = ia64_loop,
  .open = ia64_open,
  .size = ia64_size,
  .parm = ia64_parm,
  .args = ia64_args,
  .dial = ia64_dial,
  .trap = ia64_trap,
  .done = ia64_done,
  .bare = ia64_bare,
  .boot = ia64_boot,
  .link = ia64_link,
  .ffi  = ia64_ffi,
  .crt  = ia64_crt,
  .flag = ia64_flag,
  .cond = ia64_cond,
  .keep = ia64_keep,
  .lift = ia64_lift,
  .take = ia64_take,
  .pass = ia64_pass,
  .hail = ia64_hail,
  .rop  = ia64_rop,
  .stow = ia64_stow,
  .turn = ia64_turn,
  .step = ia64_step,
  .fop  = ia64_fop,
  .fimm = ia64_fimm,
  .fbit = ia64_fbit,
  .fslot = ia64_fslot,
  .fstow = ia64_fstow,
  .fat  = ia64_fat,
  .fkeep = ia64_fkeep,
  .flift = ia64_flift,
  .ftake = ia64_ftake,
  .fpull = ia64_fpull,
  .cpu  = cpu_ia64,
  .regs = sizeof ia64_kept,
  .fregs = 8,                                   // xmm8-xmm15
  .spare = sizeof ia64_spare,
  .fspare = 2,                                  // xmm6, xmm7
  .sarg = 0,
  .sargs = 3,                                   // rdi rsi rdx
  .sdiv = 1 << 2,                               // rdx: cdq, idiv
};

