/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-present Facebook, Inc. (http://www.facebook.com)  |
   +----------------------------------------------------------------------+
   | This source file is subject to version 3.01 of the PHP license,      |
   | that is bundled with this package in the file LICENSE, and is        |
   | available through the world-wide-web at the following url:           |
   | http://www.php.net/license/3_01.txt                                  |
   | If you did not receive a copy of the PHP license and are unable to   |
   | obtain it through the world-wide-web, please send a note to          |
   | license@php.net so we can mail you a copy immediately.               |
   +----------------------------------------------------------------------+
*/

#include "hphp/runtime/base/runtime-option.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/jit/cg-meta.h"
#include "hphp/runtime/vm/jit/abi.h"
#include "hphp/runtime/vm/jit/phys-reg.h"
#include "hphp/runtime/vm/jit/relocation.h"
#include "hphp/runtime/vm/jit/smashable-instr.h"
#include "hphp/runtime/vm/jit/vasm.h"
#include "hphp/runtime/vm/jit/vasm-emit.h"
#include "hphp/runtime/vm/jit/vasm-gen.h"
#include "hphp/runtime/vm/jit/vasm-instr.h"
#include "hphp/runtime/vm/jit/vasm-print.h"
#include "hphp/runtime/vm/jit/vasm-text.h"
#include "hphp/runtime/vm/jit/vasm-unit.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit.h"

#ifdef __aarch64__
#include "hphp/runtime/vm/jit/vasm-util-arm.h"
#endif

#include "hphp/util/arch.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/data-block.h"
#include "hphp/vixl/hphp-compat.h"

#if defined(__x86_64__)
#include <xmmintrin.h>
#endif

#include <optional>

#include <gtest/gtest.h>

namespace HPHP { namespace jit {

namespace {
constexpr size_t kDefaultBlockSize = 4096;
constexpr size_t kDataSize = 100;

std::unique_ptr<Unit> makeSingleFuncUnit() {
  UnitEmitter ue{
    SHA1{311}, SHA1{312}, RepoOptions::defaults().packageInfo()
  };
  ue.m_filepath = makeStaticString("vasm-call-site.php");
  auto const fe = ue.newFuncEmitter(makeStaticString("vasm_call_site"));
  fe->init(1, 1, AttrNone, nullptr, false);
  fe->retTypeConstraints = TypeIntersectionConstraint{TypeConstraint{}};
  fe->recordSourceLocation(HPHP::Location::Range{1, 1, 1, 1}, 0);
  fe->emitOp(Op::Null);
  fe->emitOp(Op::RetC);
  fe->emitByte(static_cast<uint8_t>(VerifyRetKind::None));
  fe->maxStackCells = 1;
  fe->finish();
  ue.finish();
  return std::unique_ptr<Unit>{ue.create()};
}

template<typename Lcodegen, typename Ltest>
void test_vasm_areas(size_t mainSize,
                     size_t coldSize,
                     Lcodegen lcodegen,
                     Ltest ltest,
                     bool forceFarLiteral,
                     TCA logicalBase) {
  auto const mappingSize = mainSize + coldSize + kDataSize;
  auto code = static_cast<uint8_t*>(mmap(nullptr, mappingSize,
                                         PROT_READ | PROT_WRITE | PROT_EXEC,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
  SCOPE_EXIT { munmap(code, mappingSize); };

  auto const coldBuffer = code + mainSize;
  auto const dataBuffer = coldBuffer + coldSize;

  CodeBlock main;
  CodeBlock cold;
  DataBlock data;
  if (logicalBase) {
    main.init(logicalBase, code, mainSize, "test");
    if (coldSize) {
      cold.init(
        logicalBase + mainSize,
        coldBuffer,
        coldSize,
        "cold"
      );
    }
    data.init(
      logicalBase + mainSize + coldSize,
      dataBuffer,
      kDataSize,
      "data"
    );
  } else {
    main.init(code, mainSize, "test");
    if (coldSize) cold.init(coldBuffer, coldSize, "cold");
    data.init(dataBuffer, kDataSize, "data");
  }

  Vunit unit;
  if (forceFarLiteral) unit.enableFarLiteral();
  Vasm vasm{unit};

  auto& v = vasm.main();
  unit.entry = v;

  lcodegen(unit, v);

  CGMeta meta;
  std::optional<Vtext> text;
  if (coldSize) {
    text.emplace(main, cold, data);
  } else {
    text.emplace(main, data);
  }
  emit(unit, *text, meta, nullptr);
  text->sync();

  ltest(code, main, meta);
}

template<typename Lcodegen, typename Ltest>
void test_vasm(size_t blockSize,
               Lcodegen lcodegen,
               Ltest ltest,
               bool forceFarLiteral = false,
               TCA logicalBase = nullptr) {
  test_vasm_areas(
    blockSize - kDataSize,
    0,
    [&] (Vunit&, Vout& v) { lcodegen(v); },
    ltest,
    forceFarLiteral,
    logicalBase
  );
}

template<typename Lcodegen, typename Ltest>
void test_cross_area_emission(Lcodegen lcodegen,
                              Ltest ltest,
                              size_t mainSize = kDefaultBlockSize) {
  test_vasm_areas(
    mainSize,
    kDefaultBlockSize,
    lcodegen,
    [&] (uint8_t*, CodeBlock& main, CGMeta& meta) {
      ltest(main, meta);
    },
    false,
    reinterpret_cast<TCA>(0x10000000)
  );
}

template<typename T, typename Lcodegen, typename Ltest>
void test_function(Lcodegen lcodegen, Ltest ltest) {
  test_vasm(kDefaultBlockSize, lcodegen, [&] (uint8_t* code,
                                              CodeBlock&,
                                              const CGMeta&) {
    ltest((T)code);
  });
}

template<typename Lcodegen, typename Ltest>
void test_emission(size_t blockSize,
                   Lcodegen lcodegen,
                   Ltest ltest,
                   bool forceFarLiteral = false,
                   TCA logicalBase = nullptr) {
  test_vasm(blockSize, lcodegen, [&] (uint8_t*,
                                      CodeBlock& main,
                                      const CGMeta& meta) {
    ltest(main, meta);
  }, forceFarLiteral, logicalBase);
}
}

TEST(Vasm, Move128ARM) {
  // A long double will use simd 128 bit registers for arguments and return
  // types on ARM.  __m128 will do the same on x86.
  // This code checks that we actually copy a full 128 bit value when copying
  // simd registers.
#if defined(__aarch64__)
  using xmmType = long double;
#else
  using xmmType = __m128;
#endif
  using testfunc = xmmType (*)(xmmType, xmmType);
  using namespace reg;

  auto const l = [](Vout& v) {
    v << copy{Vreg{xmm1}, Vreg{xmm0}};
    v << ret{RegSet{xmm0}};
  };

  test_function<testfunc>(l, [](testfunc f) {
    union { xmmType x; struct { uint64_t t; uint64_t v; }; } a0, a1, r;

    a0.t = 0x88a6b5e2c10d3f9f; a0.v = 0x98713e0ad31c6b55;
    a1.t = 0x256b36bd8ef79236; a1.v = 0x63f4b85d224d9dfb;
    r.t = 0; r.v = 0;

    r.x = f(a0.x, a1.x);

    EXPECT_EQ(r.t, 0x256b36bd8ef79236);
    EXPECT_EQ(r.v, 0x63f4b85d224d9dfb);
  });
}

TEST(Vasm, CompareWordMemory) {
  using Compare = bool (*)(const uint16_t*, const uint16_t*);
  for (auto const cc : {CC_E, CC_NE, CC_B, CC_BE, CC_A, CC_AE,
                       CC_L, CC_LE, CC_G, CC_GE}) {
    for (auto const offset : {0, 256, 8192}) {
      SCOPED_TRACE(static_cast<int>(cc));
      SCOPED_TRACE(offset);
      test_function<Compare>([&] (Vout& v) {
        auto const rhs = v.makeReg();
        auto const sf = v.makeReg();
        v << loadw{rarg(1)[0], rhs};
        v << cmpwm{rhs, rarg(0)[offset], sf};
        v << setcc{cc, sf, rret()};
        v << ret{RegSet{rret()}};
        optimize(v.unit(), abi(CodeKind::Helper), true);
      }, [&] (Compare compare) {
        uint16_t memory[4097]{};
        for (uint16_t lhs : {0, 1, 0xff, 0x100, 0x101, 0x7fff,
                             0x8000, 0xffff}) {
          memory[offset / sizeof(uint16_t)] = lhs;
          for (uint16_t rhs : {0, 1, 0xff, 0x100, 0x101, 0x7fff,
                               0x8000, 0xffff}) {
            SCOPED_TRACE(lhs);
            SCOPED_TRACE(rhs);
            auto const expected = [&] {
              switch (cc) {
                case CC_E:  return lhs == rhs;
                case CC_NE: return lhs != rhs;
                case CC_B:  return lhs < rhs;
                case CC_BE: return lhs <= rhs;
                case CC_A:  return lhs > rhs;
                case CC_AE: return lhs >= rhs;
                case CC_L:  return int16_t(lhs) < int16_t(rhs);
                case CC_LE: return int16_t(lhs) <= int16_t(rhs);
                case CC_G:  return int16_t(lhs) > int16_t(rhs);
                case CC_GE: return int16_t(lhs) >= int16_t(rhs);
                default: not_reached();
              }
            }();
            ASSERT_EQ(compare(memory, &rhs), expected);
          }
        }
      });
    }
  }
}

TEST(Vasm, PrintVptr) {
  auto v0 = Vreg{Vreg::V0};
  auto v1 = Vreg{Vreg::V0 + 1};
  Vptr p{Vreg{v0}, Vreg{}, 1, 0};
  EXPECT_EQ("[%128]", show(p));
  p.index = v1;
  EXPECT_EQ("[%128 + %129]", show(p));
  p.scale = 4;
  EXPECT_EQ("[%128 + %129 * 4]", show(p));
  p.disp = 0xbeef;
  EXPECT_EQ("[%128 + 0xbeef + %129 * 4]", show(p));
  p.disp = -16;
  p.index = Vreg{};
  EXPECT_EQ("[%128 - 0x10]", show(p));
  p.seg = Segment::FS;
  EXPECT_EQ("[%fs + %128 - 0x10]", show(p));
  p.base = Vreg{};
  EXPECT_EQ("[%fs - 0x10]", show(p));
}

// The opt-code call graph built for jumpstart maps each callee's return
// address back to its caller, so direct calls to func entries must record
// their call site while serializing.
TEST(Vasm, FuncEntryCallRecordsCallSiteWhenSerializing) {
  auto const savedMode = RuntimeOption::EvalJitSerdesMode;
  RuntimeOption::EvalJitSerdesMode = JitSerdesMode::Serialize;
  SCOPE_EXIT { RuntimeOption::EvalJitSerdesMode = savedMode; };

  auto const unit = makeSingleFuncUnit();
  auto const func = unit->funcs().front();

  test_vasm_areas(
    kDefaultBlockSize - kDataSize,
    0,
    [&] (Vunit& vunit, Vout& v) {
      vunit.context.emplace(TransIDSet{}, 0, TransKind::Optimize,
                            SrcKey{func, 0, ResumeMode::None});
      v << callphpfe{SrcKey{func, 0, false, SrcKey::FuncEntryTag{}},
                     RegSet{}};
      v << ret{RegSet{}};
    },
    [&] (uint8_t*, CodeBlock&, CGMeta& meta) {
      ASSERT_EQ(meta.smashableBinds.size(), 1);
      auto const call = meta.smashableBinds[0].smashable.toSmash();
      ASSERT_EQ(meta.callFuncIds.size(), 1);
      EXPECT_EQ(smashableCallFromRet(meta.callFuncIds[0].first), call);
      EXPECT_EQ(meta.callFuncIds[0].second, func->getFuncId());
    },
    false,
    reinterpret_cast<TCA>(0x10000000)
  );
}

#ifdef __aarch64__

TEST(Vasm, ArmNearLiteralLoadStaysLiteralLdr) {
  test_emission(4096, [] (Vout& v) {
    v << leap{reg::rip[(intptr_t)0x12340000], rarg(0)};
    v << ret{RegSet{}};
  }, [] (CodeBlock& main, const CGMeta&) {
    auto const start = vixl::Instruction::Cast(main.base());
    auto const load = jit::arm::LoadLiteral::at(start);

    ASSERT_TRUE(load);
    EXPECT_FALSE(load.isFar());

    EXPECT_EQ(start->Mask(vixl::LoadLiteralMask), vixl::LDR_w_lit);
  });
}

TEST(Vasm, ArmFarLiteralLoadPatchesToAdrpLdr) {
  constexpr size_t kBlockSize = 2 * 1024 * 1024;
  constexpr size_t kFillerNops = (1024 * 1024) / vixl::kInstructionSize + 1024;

  test_emission(kBlockSize, [] (Vout& v) {
    v << leap{reg::rip[(intptr_t)0x12340000], rarg(0)};
    for (size_t i = 0; i < kFillerNops; ++i) {
      v << nop{};
    }
    v << ret{RegSet{}};
  }, [] (CodeBlock& main, const CGMeta&) {
    auto const start = vixl::Instruction::Cast(main.base());
    auto const load = jit::arm::LoadLiteral::at(start);

    ASSERT_TRUE(load && load.isFar());
    auto const ldr = load.ldr();
    EXPECT_EQ(ldr->Mask(vixl::LoadStoreUnsignedOffsetMask), vixl::LDR_w_unsigned);
    EXPECT_EQ(start->Rd(), ldr->Rn());
    EXPECT_EQ(start->Rd(), ldr->Rt());
  },
  // Direct code emission no longer retries on far literals. Force the
  // ADRP form explicitly so this test still exercises the far-literal rewrite.
  true);
}

TEST(Vasm, ArmMcprepSeedsTaggedMovqLiteral) {
  test_emission(4096, [] (Vout& v) {
    v << mcprep{rarg(0)};
    v << ret{RegSet{}};
  }, [] (CodeBlock& main, const CGMeta&) {
    auto const start = vixl::Instruction::Cast(main.base());
    auto const load = jit::arm::LoadLiteral::at(start);
    ASSERT_TRUE(load);
    auto const literal =
      *reinterpret_cast<uint64_t*>(load.literalAddress());
    EXPECT_EQ(literal, (reinterpret_cast<uint64_t>(main.base()) << 1) | 1);
  });
}

TEST(Vasm, ArmTestBranchEmissionMarksRecognizableTst) {
  test_emission(4096, [] (Vout& v) {
    auto taken = v.makeBlock();
    auto next = v.makeBlock();
    v << tbzq{Immed{63}, Vreg64{Reg64{0}}, {taken, next}};
    taken << ret{};
    next << ret{};
  }, [] (CodeBlock& main, const CGMeta& meta) {
    auto const start = vixl::Instruction::Cast(
      main.toDestAddress(main.base())
    );
    EXPECT_TRUE(meta.testBranches.contains(main.base()));

    arm::BitTestDetails details;
    ASSERT_TRUE(arm::getBitTestDetails(start, details));
    EXPECT_EQ(details.reg.code(), vixl::x0.code());
    EXPECT_EQ(details.reg.size(), vixl::x0.size());
    EXPECT_EQ(details.bit, 63);

    EXPECT_TRUE(start->GetNextInstruction()->IsCondBranchImm());
  }, false, reinterpret_cast<TCA>(0x10000000));
}

TEST(Vasm, ArmTestBranchIdenticalTargetsOmitsTest) {
  test_emission(4096, [] (Vout& v) {
    auto target = v.makeBlock();
    v << tbzq{Immed{42}, Vreg64{Reg64{0}}, {target, target}};
    target << ret{};
  }, [] (CodeBlock& main, const CGMeta& meta) {
    EXPECT_TRUE(meta.testBranches.empty());

    arm::BitTestDetails details;
    EXPECT_FALSE(arm::getBitTestDetails(
      vixl::Instruction::Cast(main.toDestAddress(main.base())), details
    ));
  });
}

TEST(Vasm, ArmCrossAreaTestBranchRelocatesToVeneer) {
  test_cross_area_emission([] (Vunit& unit, Vout& v) {
    auto next = v.makeBlock();
    auto const takenLabel = unit.makeBlock(AreaIndex::Cold, 1);
    Vout taken{unit, takenLabel};
    v << tbzq{Immed{63}, Vreg64{Reg64{0}}, {next, takenLabel}};
    next << ret{};
    taken << ret{};
  }, [] (CodeBlock& main, CGMeta& meta) {
    auto const start = main.base();
    auto const end = main.frontier();

    auto const emitted = vixl::Instruction::Cast(main.toDestAddress(start));
    arm::BitTestDetails test;
    ASSERT_TRUE(arm::getBitTestDetails(emitted, test));
    auto const branch = emitted->GetNextInstruction();
    ASSERT_TRUE(branch->IsCondBranchImm());
    auto const branchFrom = vixl::Instruction::Cast(
      start + vixl::kInstructionSize
    );
    auto const veneer = reinterpret_cast<TCA>(
      branch->GetImmPCOffsetTarget(branchFrom)
    );
    ASSERT_TRUE(main.contains(veneer));
    EXPECT_TRUE(meta.veneerAddrs.contains(veneer));

    RelocationInfo rel;
    auto area = AreaIndex::Main;
    relocate(rel, main, start, end, main, meta, area);

    auto const relocatedAddr = rel.adjustedAddressAfter(start);
    auto const relocatedVeneer = rel.adjustedAddressAfter(veneer);
    ASSERT_NE(relocatedAddr, nullptr);
    ASSERT_NE(relocatedVeneer, nullptr);
    auto const relocated = vixl::Instruction::Cast(
      main.toDestAddress(relocatedAddr)
    );
    ASSERT_TRUE(relocated->IsTestBranch());
    auto const details = arm::getTestAndBranchDetails(relocated);
    EXPECT_FALSE(details.isTbnz);
    EXPECT_EQ(
      relocated->ImmPCOffsetTarget(),
      vixl::Instruction::CastConst(main.toDestAddress(relocatedVeneer))
    );
  });
}

TEST(Vasm, ArmFarCrossAreaConditionalVeneersPreserveSourceBranches) {
  constexpr size_t kMainSize = 2 * 1024 * 1024;
  constexpr size_t kFillerNops =
    1024 * 1024 / vixl::kInstructionSize + 1024;

  test_cross_area_emission([] (Vunit& unit, Vout& v) {
    auto compareBranch = v.makeBlock();
    auto filler = compareBranch.makeBlock();
    auto const takenLabel = unit.makeBlock(AreaIndex::Cold, 1);
    Vout taken{unit, takenLabel};

    v << jcc{
      CC_E,
      VregSF{RegSF{0}},
      {compareBranch, takenLabel},
      StringTag{}
    };
    compareBranch << cbzq{
      Vreg64{Reg64{0}},
      {filler, takenLabel}
    };
    for (size_t i = 0; i < kFillerNops; ++i) filler << nop{};
    filler << ret{};
    taken << ret{};
  }, [] (CodeBlock& main, CGMeta& meta) {
    ASSERT_EQ(meta.veneerAddrs.size(), 2);

    auto source = vixl::Instruction::Cast(
      main.toDestAddress(main.base())
    );
    auto veneerIt = meta.veneerAddrs.begin();
    auto const checkAppendix = [&] (bool compareBranch) {
      ASSERT_EQ(source->Mask(vixl::UnconditionalBranchMask), vixl::B);

      auto veneer = vixl::Instruction::Cast(
        main.toDestAddress(*veneerIt++)
      );
      auto appendix = veneer;
      for (size_t i = 0; i < 3; ++i) {
        appendix = appendix->GetNextInstruction();
      }
      EXPECT_EQ(source->ImmPCOffsetTarget(), appendix);

      if (compareBranch) {
        ASSERT_TRUE(appendix->IsCompareBranch());
        auto const details = arm::getCompareAndBranchDetails(appendix);
        EXPECT_FALSE(details.isCbnz);
        EXPECT_EQ(details.reg.code(), vixl::x0.code());
        EXPECT_EQ(details.reg.size(), vixl::x0.size());
      } else {
        ASSERT_TRUE(appendix->IsCondBranchImm());
        EXPECT_EQ(appendix->ConditionBranch(), vixl::eq);
      }
      EXPECT_EQ(appendix->ImmPCOffsetTarget(), veneer);

      auto const next = appendix->GetNextInstruction();
      ASSERT_EQ(next->Mask(vixl::UnconditionalBranchMask), vixl::B);
      EXPECT_EQ(next->ImmPCOffsetTarget(), source->GetNextInstruction());
      source = source->GetNextInstruction();
    };

    checkAppendix(false);
    checkAppendix(true);
  }, kMainSize);
}

#endif

} }
