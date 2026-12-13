// vim: ts=2:sw=2
// ebpf's spec: eBPF v4 encodings of each emit call, acc in r0, tmp in r1,
// locals in r6-r8, the stack pointer in r9. The bytes are llvm-mc's for the
// assembly in each comment
#include "emit.h"
#include "../ebpf.c"
#include "test.h"

#define e ebpf

// past the reach of a jump's 16-bit offset
static byte  farb[sizeof(file) + 8 * 40001];
static file* far = (file*)farb;

spec("ebpf") {
  context("values") {
    it("moves a constant on 32 bits") {
      check(emits("b4 00 00 00 2a 00 00 00", e.move(t, 42))); // w0 = 42
      check(emits("b4 00 00 00 ff ff ff ff", e.move(t, -1))); // w0 = -1
    }
    it("loads and stores a slot below r10 by size, a load zero extending") {
      check(emits("71 a0 f8 ff 00 00 00 00", e.load(t, -8, 1))); // w0 = *(u8 *)(r10 - 8)
      check(emits("69 a0 f8 ff 00 00 00 00", e.load(t, -8, 2))); // w0 = *(u16 *)(r10 - 8)
      check(emits("79 a0 f0 ff 00 00 00 00", e.load(t, -16, 8))); // r0 = *(u64 *)(r10 - 16)
      check(emits("63 0a f8 ff 00 00 00 00", e.stor(t, -8, 4))); // *(u32 *)(r10 - 8) = w0
      check(emits("7b 0a f0 ff 00 00 00 00", e.stor(t, -16, 8))); // *(u64 *)(r10 - 16) = r0
      check(emits("61 a1 f0 ff 00 00 00 00", e.peek(t, -16, 4))); // w1 = *(u32 *)(r10 - 16)
    }
    it("takes the address of a slot") {
      check(emits("bf a0 00 00 00 00 00 00 07 00 00 00 e8 ff ff ff", e.addr(t, -24))); // r0 = r10; r0 += -24
    }
    it("reads and writes through acc") {
      check(emits("79 00 00 00 00 00 00 00", e.read(t, 8))); // r0 = *(u64 *)(r0 + 0)
      check(emits("73 10 00 00 00 00 00 00 bf 10 00 00 00 00 00 00", e.fill(t, 1))); // *(u8 *)(r0 + 0) = w1; r0 = r1
    }
    it("sign extends to 64 bits, or zero extends from 32") {
      check(emits("bf 00 20 00 00 00 00 00", e.cast(t, 1))); // r0 = (s32)r0
      check(emits("bc 00 00 00 00 00 00 00", e.cast(t, 0))); // w0 = w0
    }
    it("loads a 64-bit constant that site sets to the distance") {
      check(emits("18 00 00 00 10 00 00 00 00 00 00 00 01 00 00 00", (e.glob(t), e.site(t, t->head, 0x100000010)))); // r0 = 0x100000010 ll
      check(emits("18 00 00 00 f8 ff ff ff 00 00 00 00 ff ff ff ff", (e.glob(t), e.site(t, t->head, -8)))); // r0 = -8 ll
    }
  }
  context("the stack, through r9") {
    it("pushes and pulls 8 bytes") {
      check(emits("07 09 00 00 f8 ff ff ff 7b 09 00 00 00 00 00 00", e.push(t))); // r9 += -8; *(u64 *)(r9 + 0) = r0
      check(emits("bf 01 00 00 00 00 00 00 79 90 00 00 00 00 00 00 07 09 00 00 08 00 00 00", e.pull(t))); // r1 = r0; r0 = *(u64 *)(r9 + 0); r9 += 8
      check(emits("bf 01 00 00 00 00 00 00", e.swap(t))); // r1 = r0
    }
    it("lifts a keep to scratch r2-r5, or to a register of locals") {
      check(emits("bf 03 00 00 00 00 00 00 05 00 00 00 00 00 00 00", (e.keep(t), e.lift(t, t->head, 1)))); // r3 = r0; goto +0
      check(emits("bf 07 00 00 00 00 00 00 05 00 00 00 00 00 00 00", (e.keep(t), e.lift(t, t->head, HELD + 1)))); // r7 = r0; goto +0
      check(emits("bf 01 00 00 00 00 00 00 bf 20 00 00 00 00 00 00", e.take(t, 0))); // r1 = r0; r0 = r2
      check(emits("bf 01 00 00 00 00 00 00 bf 60 00 00 00 00 00 00", e.take(t, HELD))); // r1 = r0; r0 = r6
    }
  }
  context("arithmetic") {
    it("computes acc with tmp or a constant, 64-bit when WIDE") {
      check(emits("0c 10 00 00 00 00 00 00", e.calc(t, '+', 0, 0))); // w0 += w1
      check(emits("17 00 00 00 05 00 00 00", e.calc(t, '-' | WIDE, 1, 5))); // r0 -= 5
      check(emits("24 00 00 00 03 00 00 00", e.calc(t, '*', 1, 3))); // w0 *= 3
      check(emits("54 00 00 00 ff 00 00 00", e.calc(t, '&', 1, 255))); // w0 &= 255
      check(emits("4f 10 00 00 00 00 00 00", e.calc(t, '|' | WIDE, 0, 0))); // r0 |= r1
      check(emits("a4 00 00 00 ff ff ff ff", e.calc(t, '^', 1, -1))); // w0 ^= -1
    }
    it("divides signed, by tmp or a constant") {
      check(emits("3f 10 01 00 00 00 00 00", e.calc(t, '/' | WIDE, 0, 0))); // r0 s/= r1
      check(emits("34 00 01 00 04 00 00 00", e.calc(t, '/', 1, 4))); // w0 s/= 4
      check(emits("94 00 01 00 07 00 00 00", e.calc(t, '%', 1, 7))); // w0 s%= 7
      check(emits("9f 10 01 00 00 00 00 00", e.calc(t, '%' | WIDE, 0, 0))); // r0 s%= r1
    }
    it("shifts left, and right arithmetically") {
      check(emits("64 00 00 00 02 00 00 00", e.calc(t, tokd('<', '<'), 1, 2))); // w0 <<= 2
      check(emits("cf 10 00 00 00 00 00 00", e.calc(t, tokd('>', '>') | WIDE, 0, 0))); // r0 s>>= r1
    }
    it("adds an index to acc, sign extended and scaled through r1") {
      check(emits("bf 61 20 00 00 00 00 00 67 01 00 00 02 00 00 00 0f 10 00 00 00 00 00 00", e.step(t, 0, 4, 0))); // r1 = (s32)r6; r1 <<= 2; r0 += r1
      check(emits("bf 71 00 00 00 00 00 00 67 01 00 00 03 00 00 00 0f 10 00 00 00 00 00 00", e.step(t, 1, 8, 1))); // r1 = r7; r1 <<= 3; r0 += r1
      check(emits("bf 11 20 00 00 00 00 00 67 01 00 00 01 00 00 00 0f 10 00 00 00 00 00 00", e.step(t, TMP, 2, 0))); // r1 = (s32)r1; r1 <<= 1; r0 += r1
      check(emits("0f 10 00 00 00 00 00 00", e.step(t, TMP, 1, 1))); // r0 += r1
    }
  }
  context("registers of locals") {
    it("moves between r6-r8 and acc, tmp or an argument register") {
      check(emits("bc 60 00 00 00 00 00 00", e.rop(t, '=', ACC, 0, 0))); // w0 = w6
      check(emits("bf 71 00 00 00 00 00 00", e.rop(t, '=' | WIDE, TMP, 1, 0))); // r1 = r7
      check(emits("bf 48 00 00 00 00 00 00", e.rop(t, '=' | WIDE, 2, ARG - 3, 0))); // r8 = r4
      check(emits("bc 66 00 00 00 00 00 00", e.rop(t, '=', 0, 0, 0))); // w6 = w6
      check(emits("", e.rop(t, '=' | WIDE, 1, 1, 0)));
    }
    it("moves a constant, sign extended on 64 bits") {
      check(emits("b7 06 00 00 ff ff ff ff", e.rop(t, '=' | WIDE, 0, NUM, -1))); // r6 = -1
      check(emits("b4 05 00 00 07 00 00 00", e.rop(t, '=', ARG - 4, NUM, 7))); // w5 = 7
    }
    it("computes with a register or a constant") {
      check(emits("04 07 00 00 00 10 00 00", e.rop(t, '+', 1, NUM, 4096))); // w7 += 4096
      check(emits("1f 68 00 00 00 00 00 00", e.rop(t, '-' | WIDE, 2, 0, 0))); // r8 -= r6
      check(emits("af 08 00 00 00 00 00 00", e.rop(t, '^' | WIDE, 2, ACC, 0))); // r8 ^= r0
      check(emits("5c 70 00 00 00 00 00 00", e.rop(t, '&', ACC, 1, 0))); // w0 &= w7
    }
    it("keeps nothing to save: eBPF keeps r6-r9 across calls") {
      check(emits("", e.stow(t, 0, -8, 0)));
      check(emits("", e.stow(t, 2, -24, 1)));
    }
  }
  context("comparisons") {
    it("gives 1 or 0 without flags") {
      check(emits("ce 10 02 00 00 00 00 00 b4 00 00 00 00 00 00 00 05 00 01 00 00 00 00 00 b4 00 00 00 01 00 00 00", e.calc(t, '<', 0, 0))); // if w0 s< w1 goto +2; w0 = 0; goto +1; w0 = 1
      check(emits("15 00 02 00 09 00 00 00 b4 00 00 00 00 00 00 00 05 00 01 00 00 00 00 00 b4 00 00 00 01 00 00 00", e.calc(t, tokd('=', '=') | WIDE, 1, 9))); // if r0 == 9 goto +2; w0 = 0; goto +1; w0 = 1
    }
    it("sets acc first when the comparison does not read it") {
      check(emits("b4 00 00 00 01 00 00 00 de 76 01 00 00 00 00 00 b4 00 00 00 00 00 00 00", (e.rop(t, tokd('<', '=') | TEST, 0, 1, 0), e.flag(t, tokd('<', '='))))); // w0 = 1; if w6 s<= w7 goto +1; w0 = 0
      check(emits("b4 00 00 00 01 00 00 00 55 08 01 00 00 00 00 00 b4 00 00 00 00 00 00 00", (e.rop(t, tokd('!', '=') | TEST | WIDE, 2, NUM, 0), e.flag(t, tokd('!', '=') | WIDE)))); // w0 = 1; if r8 != 0 goto +1; w0 = 0
    }
    it("branches when a comparison held or failed") {
      check(emits("66 06 00 00 05 00 00 00", (e.rop(t, '>' | TEST, 0, NUM, 5), e.cond(t, '>', 1)))); // if w6 s> 5 goto +0
      check(emits("d6 06 00 00 05 00 00 00", (e.rop(t, '>' | TEST, 0, NUM, 5), e.cond(t, '>', 0)))); // if w6 s<= 5 goto +0
      check(emits("cd 10 00 00 00 00 00 00", (e.calc(t, tokd('>', '=') | TEST | WIDE, 0, 0), e.cond(t, tokd('>', '=') | WIDE, 0)))); // if r0 s< r1 goto +0
      check(emits("56 00 00 00 03 00 00 00", (e.calc(t, tokd('=', '=') | TEST, 1, 3), e.cond(t, tokd('=', '='), 0)))); // if w0 != 3 goto +0
    }
  }
  context("branches") {
    it("branches on acc, patched by back") {
      byte* p;
      check(emits("55 00 01 00 00 00 00 00 b4 00 00 00 00 00 00 00", (e.when(t, 1), p = here, e.move(t, 0), e.back(t, p)))); // if r0 != 0 goto +1; w0 = 0
      check(emits("15 00 00 00 00 00 00 00", (e.when(t, 0), p = here, e.back(t, p)))); // if r0 == 0 goto +0
    }
    it("jumps forward and back") {
      byte* p;
      check(emits("05 00 02 00 00 00 00 00 b4 00 00 00 00 00 00 00 b4 00 00 00 01 00 00 00", (e.jump(t), p = here, e.move(t, 0), e.move(t, 1), e.back(t, p)))); // goto +2; w0 = 0; w0 = 1
      check(emits("b4 00 00 00 00 00 00 00 05 00 fe ff 00 00 00 00", (e.move(t, 0), e.loop(t, t->head)))); // w0 = 0; goto -2
    }
  }
  context("frames and calls") {
    it("sets r9 below the frame, whose size is patched") {
      check(emits("bf a9 00 00 00 00 00 00 07 09 00 00 00 00 00 00", e.open(t))); // r9 = r10; r9 += 0
      check(emits("bf a9 00 00 00 00 00 00 07 09 00 00 d0 ff ff ff", (e.open(t), e.size(t, t->head, 48)))); // r9 = r10; r9 += -48
    }
    it("moves arguments in r1-r5") {
      check(emits("7b 2a f0 ff 00 00 00 00", e.parm(t, 1, -16))); // *(u64 *)(r10 - 16) = r2
      check(emits("79 93 00 00 00 00 00 00 07 09 00 00 08 00 00 00", e.args(t, 2))); // r3 = *(u64 *)(r9 + 0); r9 += 8
      check(emits("bf 01 00 00 00 00 00 00", e.pass(t, 0))); // r1 = r0
      check(emits("bf 05 00 00 00 00 00 00", e.pass(t, 4))); // r5 = r0
    }
    it("calls a function of the program by its distance") {
      byte* p;
      check(emits("85 10 00 00 02 00 00 00 b4 00 00 00 00 00 00 00 b4 00 00 00 00 00 00 00", (e.dial(t), e.move(t, 0), e.move(t, 0), e.link(t, t->head, here)))); // call 2; w0 = 0; w0 = 0
      check(emits("b4 00 00 00 00 00 00 00 85 10 00 00 fe ff ff ff", (e.move(t, 0), p = here, e.dial(t), e.link(t, p, t->head)))); // w0 = 0; call -2
    }
    it("calls a helper by its number, the arguments popped, the number dropped") {
      check(emits("79 92 00 00 00 00 00 00 07 09 00 00 08 00 00 00 79 91 00 00 00 00 00 00 07 09 00 00 08 00 00 00 07 09 00 00 08 00 00 00 85 00 00 00 06 00 00 00", e.trap(t, 3, 6))); // r2 = *(u64 *)(r9 + 0); r9 += 8; r1 = *(u64 *)(r9 + 0); r9 += 8; r9 += 8; call 6
      check(emits("07 09 00 00 08 00 00 00 85 00 00 00 05 00 00 00", e.trap(t, 1, 5))); // r9 += 8; call 5
    }
    it("calls C code of the program as its own, or through a pointer with callx") {
      check(emits("79 92 00 00 00 00 00 00 07 09 00 00 08 00 00 00 79 91 00 00 00 00 00 00 07 09 00 00 08 00 00 00 85 10 00 00 fb ff ff ff", e.ffi(t, t->head, 2, 2, 0, os_linux))); // r2 = *(u64 *)(r9 + 0); r9 += 8; r1 = *(u64 *)(r9 + 0); r9 += 8; call -5
      check(emits("79 00 00 00 00 00 00 00 79 91 00 00 00 00 00 00 07 09 00 00 08 00 00 00 8d 00 00 00 00 00 00 00", e.ffi(t, NULL, 1, 1, 0, os_linux))); // r0 = *(u64 *)(r0 + 0); r1 = *(u64 *)(r9 + 0); r9 += 8; callx r0
    }
    it("returns, and starts with a call of main") {
      check(emits("95 00 00 00 00 00 00 00", e.done(t))); // exit
      check(emits("95 00 00 00 00 00 00 00", e.bare(t))); // exit
      check(emits("85 10 00 00 01 00 00 00 95 00 00 00 00 00 00 00 b4 00 00 00 00 00 00 00", (e.boot(t), e.move(t, 0), e.link(t, t->head, t->head + 16)))); // call 1; exit; w0 = 0
      check(emits("", e.hail(t, os_linux, 3, 0)));
    }
  }
  context("far jumps") {
    it("makes a jump past 32K instructions a gotol") {
      far->tail = farb + sizeof farb;
      far->body = far->head; e.jump(far); far->body += 8 * 40000; e.back(far, far->head + 8);
      check(!memcmp(far->head, "\x06\0\0\0\x40\x9c\0\0", 8)); // gotol +40000
      far->body = far->head + 8 * 40000; e.loop(far, far->head);
      check(!memcmp(far->head + 8 * 40000, "\x06\0\0\0\xbf\x63\xff\xff", 8)); // gotol -40001
    }
  }
}
