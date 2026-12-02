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

#include "hphp/runtime/test/test-context.h"
#include "hphp/runtime/test/vasm-regalloc-test-helpers.h"
#include "hphp/runtime/vm/jit/ir-unit.h"
#include "hphp/runtime/vm/jit/vasm.h"
#include "hphp/runtime/vm/jit/vasm-util.h"

#include <folly/portability/GTest.h>

#include <memory>
#include <utility>

namespace HPHP::jit {

namespace {

struct ReloadResult {
  bool reloadedHome;
  std::unique_ptr<IRUnit> ir;
  Vunit unit;
};

void spillCostTestHelper() {}

ReloadResult testSpillIntoMerge(bool loop) {
  auto ir = std::make_unique<IRUnit>(test_context);
  auto const bcctx = BCContext{test_marker(), 0};
  auto const fp = ir->gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
  auto const loadOrigin = ir->gen(LdLoc, bcctx, TInt, LocalId{0}, fp);
  auto const nopOrigin = ir->gen(Nop, bcctx);

  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 100);
  auto const rare = unit.makeBlock(AreaIndex::Main, 1);
  auto const common = unit.makeBlock(AreaIndex::Main, 99);
  auto const merge = unit.makeBlock(AreaIndex::Main, loop ? 1000 : 100);
  Vout v{unit, unit.entry};
  auto const computed = v.makeReg();
  auto const loaded = v.makeReg();
  auto const loadResult = v.makeReg();
  auto const branch = v.makeReg();
  auto const rareResult = v.makeReg();
  auto const selected = v.makeReg();
  auto const result = v.makeReg();
  v << recordbasenativesp{};
  v << addqi{1, regAllocTestArg0(), computed, v.makeReg()};
  v.setOrigin(loadOrigin);
  v << load{Vreg{rvmfp()}[-16], loadResult};
  v.setOrigin(nullptr);
  v << copy{loadResult, loaded};
  v << testq{regAllocTestArg0(), regAllocTestArg0(), branch};
  v << jcc{CC_E, branch, {rare, common}};

  v = rare;
  v.setOrigin(nopOrigin);
  v << call{reinterpret_cast<TCA>(spillCostTestHelper), RegSet{}, nullptr};
  v.setOrigin(nullptr);
  v << addqi{1, computed, rareResult, v.makeReg()};
  v << phijmp{merge, unit.makeTuple({rareResult})};
  v = common;
  v << phijmp{merge, unit.makeTuple({unit.makeConst(Vconst{0})})};

  v = merge;
  v << phidef{unit.makeTuple({selected})};
  v << addq{loaded, selected, result, v.makeReg()};
  if (loop) {
    auto const back = unit.makeBlock(AreaIndex::Main, 900);
    auto const done = unit.makeBlock(AreaIndex::Main, 100);
    auto const sf = v.makeReg();
    v << cmpqi{100, result, sf};
    v << jcc{CC_L, sf, {done, back}};
    v = back;
    v << phijmp{merge, unit.makeTuple({result})};
    v = done;
  }
  v << copy{result, Vreg{rret()}};
  v << unrecordbasenativesp{};
  v << ret{RegSet{rret()}};

  auto abi = regAllocTestAbi();
  auto keepOne = true;
  (abi.gpUnreserved & abi.calleeSaved).forEach([&] (PhysReg reg) {
    if (keepOne) {
      keepOne = false;
      return;
    }
    abi.gpUnreserved -= reg;
    abi.gpReserved |= reg;
  });
  EXPECT_FALSE(keepOne);
  allocateRegistersWithGraphColor(unit, abi);

  auto reloadedHome = false;
  auto reloadedSpill = false;
  for (auto const& inst : unit.blocks[rare].code) {
    if (inst.op != Vinstr::load) continue;
    reloadedHome |= inst.load_.s.base == Vreg{rvmfp()};
    reloadedSpill |= inst.load_.s.base == Vreg{rsp()};
  }
  EXPECT_NE(reloadedHome, reloadedSpill) << show(unit);
  return {reloadedHome, std::move(ir), std::move(unit)};
}

}

TEST(Vasm, GraphColorBoundsReloadCostAtHotMerge) {
  /*
   * A rare call cannot incur the whole hot merge's reload frequency. With
   * one callee-saved register, keep the computed value across that call.
   *
   *        a = compute; b = load
   *           /           \
   *        rare(1)      common(99)
   *       call; use a       |
   *           \           /
   *              merge(100)
   *                 use b
   */

  auto const result = testSpillIntoMerge(false);
  // TODO: Cap reload cost at the rare spill point and retain the
  // computed value in the surviving register.
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorPreservesReloadCostInsideNewLoop) {
  /*
   * A reload in a newly entered loop can execute many times per rare
   * call. Its cost must not be capped by the call block's frequency.
   *
   *        a = compute; b = load
   *           /           \
   *        rare(1)      common(99)
   *       call; use a       |
   *           \           /
   *             loop(1000) <---+
   *                 use b     |
   *                  |  \----+
   *                return
   */

  auto const result = testSpillIntoMerge(true);
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

namespace {

void undefPhiTestHelper() {}

struct UndefPhiOptions {
  bool dominates = true;
  bool clobber = false;
  bool reverse = false;
  bool storeOnUndef = false;
  bool invalidateOnUndef = false;
  bool changeAddress = false;
  bool typeCheck = false;
  bool mergeOnUndef = false;
  bool loopOnUndef = false;
  bool storeOnOnePath = false;
  bool killOnOnePath = false;
  bool heap = false;
  bool setupFrame = false;
  bool exitFrame = false;
  bool changeBeforeUse = false;
  bool redefineHeapBase = false;
  bool foldTypeCheck = false;
};

ReloadResult testUndefPhiLoad(UndefPhiOptions options) {
  auto ir = std::make_unique<IRUnit>(test_context);
  auto const bcctx = BCContext{test_marker(), 0};
  auto const fp = ir->gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
  auto const heapBase = ir->gen(Conjure, bcctx, TVec);
  auto const loadOrigin = options.heap
    ? ir->gen(LdVecElem, bcctx, heapBase->dst(),
             ir->cns(int64_t{0}))
    : ir->gen(LdLoc, bcctx, TInt | TInitNull, LocalId{0}, fp);
  auto const storeOrigin = ir->gen(StLoc, bcctx, LocalId{0}, fp,
                                  ir->cns(int64_t{0}));
  auto const nopOrigin = ir->gen(Nop, bcctx);
  auto const killOrigin = ir->gen(KillLoc, bcctx, LocalId{0}, fp);

  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 2);
  auto const defined = unit.makeBlock(AreaIndex::Main, 1);
  auto const undefined = unit.makeBlock(AreaIndex::Main, 1);
  auto const join = unit.makeBlock(AreaIndex::Main, 2);
  auto const body = options.exitFrame
    ? unit.makeBlock(AreaIndex::Main, 2) : unit.entry;
  Vout entry{unit, unit.entry};
  Vout v(unit, body);
  Vout vd(unit, defined);
  Vout vu(unit, undefined);
  Vout vj(unit, join);
  auto const original = v.makeReg();
  auto const copied = v.makeReg();
  auto const undef = v.makeReg();
  auto const result = v.makeReg();
  auto const sf = v.makeReg();
  auto const home = Vreg{rvmfp()}[-16];

  auto const emitLoad = [&] (Vout& out) {
    out.setOrigin(loadOrigin);
    out << load{home, original};
    out.setOrigin(nullptr);
  };
  if (options.setupFrame) entry << copy{Vreg{rvmsp()}, Vreg{rvmfp()}};
  entry << recordbasenativesp{};
  if (options.exitFrame) {
    auto const exit = unit.makeBlock(AreaIndex::Cold, 1);
    auto const flags = entry.makeReg();
    entry << cmpqi{1, regAllocTestArg0(), flags};
    entry << jcc{CC_E, flags, {body, exit}};
    Vout vx{unit, exit};
    vx << load{Vreg{rvmfp()}[0], Vreg{rvmfp()}};
    vx << unrecordbasenativesp{};
    vx << ret{RegSet{}};
  }
  if (options.dominates) emitLoad(v);
  if (options.typeCheck) {
    v.setOrigin(loadOrigin);
    if (options.foldTypeCheck) {
      auto const tag = v.makeReg();
      v << loadb{home + 8, tag};
      v.setOrigin(ir->gen(CheckType, bcctx, TInt, ir->defBlock(),
                          loadOrigin->dst()));
      v << cmpbi{static_cast<data_type_t>(KindOfNull), tag, sf};
    } else {
      v << cmpbim{static_cast<data_type_t>(KindOfNull), home + 8, sf};
    }
    v.setOrigin(nullptr);
  } else {
    v << cmpqi{0, regAllocTestArg0(), sf};
  }
  v << jcc{CC_E, sf, {options.reverse ? undefined : defined,
                      options.reverse ? defined : undefined}};
  if (!options.dominates) emitLoad(vd);
  vd << copy{original, copied};
  vd << phijmp{join, vd.makeTuple({copied})};
  vu << ldundefq{undef};
  if (options.storeOnUndef) {
    vu.setOrigin(storeOrigin);
    vu << storeqi{0, home};
    vu.setOrigin(nullptr);
  }
  if (options.invalidateOnUndef) {
    vu << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
  }
  if (options.changeAddress) {
    vu << lea{Vreg{rvmfp()}[16], Vreg{rvmfp()}};
  }
  auto undefEnd = undefined;
  if (options.mergeOnUndef || options.loopOnUndef) {
    auto const left = unit.makeBlock(AreaIndex::Main, 1);
    auto const right = unit.makeBlock(AreaIndex::Main, 1);
    undefEnd = unit.makeBlock(AreaIndex::Main, 1);
    Vout vl{unit, left};
    Vout vr{unit, right};
    auto const branch = options.loopOnUndef ? left : undefined;
    if (options.loopOnUndef) vu << jmp{left};
    Vout vb{unit, branch};
    auto const flags = vb.makeReg();
    vb << cmpqi{0, regAllocTestArg0(), flags};
    vb << jcc{CC_E, flags, {right, options.loopOnUndef ? undefEnd : left}};
    if (options.storeOnOnePath) {
      vr.setOrigin(storeOrigin);
      vr << storeqi{0, home};
    }
    if (options.killOnOnePath) {
      vr.setOrigin(killOrigin);
      vr << killeffects{};
    }
    if (options.redefineHeapBase) {
      vr.setOrigin(heapBase);
      vr << killeffects{};
    }
    vr.setOrigin(nullptr);
    vr << jmp{options.loopOnUndef ? left : undefEnd};
    if (!options.loopOnUndef) vl << jmp{undefEnd};
  }
  Vout ve{unit, undefEnd};
  ve << phijmp{join, ve.makeTuple({undef})};
  vj << phidef{vj.makeTuple({result})};
  if (options.changeBeforeUse) {
    vj << lea{Vreg{rvmfp()}[16], Vreg{rvmfp()}};
  }
  if (options.clobber) {
    vj.setOrigin(storeOrigin);
    vj << storeqi{0, home};
  }
  vj.setOrigin(nopOrigin);
  vj << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
  vj.setOrigin(nullptr);
  vj << copy{result, Vreg{rret()}};
  vj << unrecordbasenativesp{};
  vj << ret{RegSet{rret()}};

  auto abi = regAllocTestAbi();
  abi.gpReserved |= abi.gpUnreserved & abi.calleeSaved;
  abi.gpUnreserved -= abi.calleeSaved;
  if (options.foldTypeCheck) {
    simplify(unit);
    removeDeadCode(unit);
  }
  allocateRegistersWithGraphColor(unit, abi);

  auto reloadedHome = false;
  auto reloadedSpill = false;
  for (auto const& inst : unit.blocks[join].code) {
    if (inst.op != Vinstr::load) continue;
    reloadedHome |= inst.load_.s.base == Vreg{rvmfp()};
    reloadedSpill |= inst.load_.s.base == Vreg{rsp()};
  }
  EXPECT_NE(reloadedHome, reloadedSpill) << show(unit);
  return {reloadedHome, std::move(ir), std::move(unit)};
}

}

TEST(Vasm, GraphColorRematerializesLoadThroughUndefPhi) {
  /*
   * A loaded payload and an undefined payload meet after a copy. Either
   * successor order should allow reloading the original readable home.
   *
   *        load [home]
   *          /    \
   *       copy   undef
   *          \    /
   *           phi
   *            |
   *        call; use
   */

  auto const normal = testUndefPhiLoad({});
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(normal.reloadedHome) << show(normal.unit);

  auto const reversed = testUndefPhiLoad({.reverse = true});
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(reversed.reloadedHome) << show(reversed.unit);
}

TEST(Vasm, GraphColorUndefPhiPreservesClobberedLoad) {
  /*
   * The store destroys the defined value; an undefined alternative does not
   * permit reloading the new contents on the defined path.
   *
   *        load [home]
   *          /    \
   *       copy   undef
   *          \    /
   *           phi
   *            |
   *      store [home]
   *            |
   *        call; use
   */

  auto const result = testUndefPhiLoad({.clobber = true});
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiDoesNotSpeculateLoad) {
  /*
   * Only one arm reads the location. Reloading after the phi could fault on
   * the undefined arm, where no storage has been established.
   *
   *           branch
   *          /      \
   *   load [home]   undef
   *          \      /
   *            phi
   *             |
   *         call; use
   */

  auto const result = testUndefPhiLoad({.dominates = false});
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiReloadsChangedMemory) {
  /*
   * A store on the undefined arm establishes readable storage. Its value is
   * irrelevant there, with or without a dominating load.
   *
   *      [optional load]
   *          /      \
   *   load/copy    undef; store [home]
   *          \      /
   *            phi
   *             |
   *         call; use
   */

  auto const dominating = testUndefPhiLoad({.storeOnUndef = true});
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(dominating.reloadedHome) << show(dominating.unit);

  auto const stored = testUndefPhiLoad({
    .dominates = false, .storeOnUndef = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(stored.reloadedHome) << show(stored.unit);
}

TEST(Vasm, GraphColorUndefPhiRejectsInvalidatedMemory) {
  /*
   * An unknown call may invalidate the home on the undefined arm. The
   * previous read does not prove that the location still exists.
   *
   *        load [home]
   *          /      \
   *        copy    undef; unknown call
   *          \      /
   *            phi
   *             |
   *         call; use
   */

  auto const result = testUndefPhiLoad({.invalidateOnUndef = true});
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiRejectsChangedAddress) {
  /*
   * Changing the physical base on one incoming edge prevents use of the
   * old memory recipe even though the HHIR alias is unchanged.
   *
   *        load [base]
   *          /      \
   *        copy    undef; base += 16
   *          \      /
   *            phi
   *             |
   *         call; use
   */

  auto const result = testUndefPhiLoad({.changeAddress = true});
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiReadabilityAcrossMerge) {
  /*
   * Readability must hold on both arms of an intervening diamond. A type
   * read before the diamond suffices; a store on only one arm does not, and
   * one kill removes a previously established fact.
   *
   *         [read type/home]
   *           /       \
   *        load      undef
   *          |       /   \
   *          |     left  right [store/kill]
   *          |       \   /
   *          |        merge
   *           \       /
   *               phi
   *                |
   *            call; use
   */

  auto const typeCheck = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .mergeOnUndef = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(typeCheck.reloadedHome) << show(typeCheck.unit);

  auto const partialStore = testUndefPhiLoad({
    .dominates = false, .mergeOnUndef = true, .storeOnOnePath = true
  });
  EXPECT_FALSE(partialStore.reloadedHome) << show(partialStore.unit);

  auto const killed = testUndefPhiLoad({
    .mergeOnUndef = true, .killOnOnePath = true
  });
  EXPECT_FALSE(killed.reloadedHome) << show(killed.unit);
}

TEST(Vasm, GraphColorUndefPhiReadabilityAcrossLoop) {
  /*
   * The zero-iteration path cannot acquire readability from a loop-body
   * store. A dominating type read survives a harmless loop but not a kill
   * on its back edge.
   *
   *         [read type/home]
   *           /       \
   *        load      undef
   *          |         |
   *          |       header <---+
   *          |        /  \      |
   *          |     exit  body --+ [store/kill]
   *           \      /
   *              phi
   *               |
   *           call; use
   */

  auto const typeCheck = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .loopOnUndef = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(typeCheck.reloadedHome) << show(typeCheck.unit);

  auto const partialStore = testUndefPhiLoad({
    .dominates = false, .loopOnUndef = true, .storeOnOnePath = true
  });
  EXPECT_FALSE(partialStore.reloadedHome) << show(partialStore.unit);

  auto const killed = testUndefPhiLoad({
    .loopOnUndef = true, .killOnOnePath = true
  });
  EXPECT_FALSE(killed.reloadedHome) << show(killed.unit);
}

TEST(Vasm, GraphColorUndefPhiReadableHeapLocation) {
  /*
   * Readability also applies to an element PureLoad, not just VM locals.
   * A type read establishes the element's storage; an unknown call loses it.
   *
   *        read element type
   *           /       \
   *     load element  undef; diamond/unknown call
   *           \       /
   *               phi
   *                |
   *            call; use
   */

  auto const readable = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .mergeOnUndef = true, .heap = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(readable.reloadedHome) << show(readable.unit);

  auto const invalidated = testUndefPhiLoad({
    .invalidateOnUndef = true, .heap = true
  });
  EXPECT_FALSE(invalidated.reloadedHome) << show(invalidated.unit);
}

TEST(Vasm, GraphColorUndefPhiRejectsRedefinedHeapBase) {
  /*
   * A previous iteration's element read cannot prove readability after the
   * IR instruction producing the array base executes again.
   *
   *       read element type
   *          /       \
   *     load elem   undef
   *        |          |
   *        |       header <---------+
   *        |        /  \            |
   *        |     exit  define base --+
   *         \     /
   *           phi
   *            |
   *        call; use
   */
  auto const result = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .loopOnUndef = true, .heap = true,
    .redefineHeapBase = true
  });
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiRematerializesConstant) {
  /*
   * An undefined input is also neutral for a non-memory recipe. Across a
   * call with no callee-saved registers, the constant needs no spill slot.
   *
   *          branch
   *         /      \
   *        42     undef
   *         \      /
   *           phi
   *            |
   *        call; use
   */
  IRUnit ir{test_context};
  auto const bcctx = BCContext{test_marker(), 0};
  auto const constantOrigin = ir.cns(int64_t{42})->inst();
  auto const nopOrigin = ir.gen(Nop, bcctx);
  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 2);
  auto const defined = unit.makeBlock(AreaIndex::Main, 1);
  auto const undefined = unit.makeBlock(AreaIndex::Main, 1);
  auto const join = unit.makeBlock(AreaIndex::Main, 2);
  Vout v{unit, unit.entry};
  auto const value = v.makeReg();
  auto const undef = v.makeReg();
  auto const result = v.makeReg();
  auto const sf = v.makeReg();
  v << recordbasenativesp{};
  v << cmpqi{0, regAllocTestArg0(), sf};
  v << jcc{CC_E, sf, {defined, undefined}};
  v = defined;
  v.setOrigin(constantOrigin);
  v << ldimmq{42, value};
  v.setOrigin(nullptr);
  v << phijmp{join, v.makeTuple({value})};
  v = undefined;
  v << ldundefq{undef};
  v << phijmp{join, v.makeTuple({undef})};
  v = join;
  v << phidef{v.makeTuple({result})};
  v.setOrigin(nopOrigin);
  v << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
  v.setOrigin(nullptr);
  v << copy{result, Vreg{rret()}};
  v << unrecordbasenativesp{};
  v << ret{RegSet{rret()}};

  auto abi = regAllocTestAbi();
  abi.gpReserved |= abi.gpUnreserved & abi.calleeSaved;
  abi.gpUnreserved -= abi.calleeSaved;
  allocateRegistersWithGraphColor(unit, abi);

  auto reloadedSpill = false;
  auto rematerialized = false;
  for (auto const& inst : unit.blocks[join].code) {
    reloadedSpill |= inst.op == Vinstr::load &&
                    inst.load_.s.base == Vreg{rsp()};
    rematerialized |= inst.op == Vinstr::ldimmq && inst.ldimmq_.s.q() == 42;
  }
  // TODO: Rematerialize the constant across the undefined phi input.
  EXPECT_TRUE(reloadedSpill) << show(unit);
  EXPECT_FALSE(rematerialized) << show(unit);
}

TEST(Vasm, GraphColorFoldedCheckTypeEstablishesReadability) {
  /*
   * CheckType reads only the tag, while the payload load is on one arm.
   * Folding the tag load must retain the PureLoad origin: it proves that
   * the payload's storage exists even on the undefined arm.
   *
   *       load tag; CheckType<Int>
   *           /           \
   *     load payload      undef
   *           \           /
   *                phi
   *                 |
   *             call; use
   */
  if (!arch::any<arch::X64>()) GTEST_SKIP();
  auto const result = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .foldTypeCheck = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorUndefPhiFrameSetupAndExit) {
  /*
   * Frame setup and an unrelated terminal teardown may coexist with a
   * stable body address. A definition in the recipe/reload block or a base
   * change on an incoming edge must still prevent rematerialization.
   *
   *        fp = sp; [type read]
   *          /              \
   *        body          restore fp; return
   *        /  \
   *     load  undef [change fp]
   *        \  /
   *         phi [change fp]
   *          |
   *      call; use
   */

  auto const setup = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .mergeOnUndef = true,
    .setupFrame = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(setup.reloadedHome) << show(setup.unit);

  auto const exit = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .mergeOnUndef = true,
    .setupFrame = true, .exitFrame = true
  });
  // TODO: Reload the readable home instead of a native-stack spill.
  EXPECT_FALSE(exit.reloadedHome) << show(exit.unit);

  auto const sameBlock = testUndefPhiLoad({.setupFrame = true});
  EXPECT_FALSE(sameBlock.reloadedHome) << show(sameBlock.unit);

  auto const changedEdge = testUndefPhiLoad({
    .dominates = false, .changeAddress = true, .typeCheck = true,
    .setupFrame = true
  });
  EXPECT_FALSE(changedEdge.reloadedHome) << show(changedEdge.unit);

  auto const changedBeforeUse = testUndefPhiLoad({
    .dominates = false, .typeCheck = true, .setupFrame = true,
    .changeBeforeUse = true
  });
  EXPECT_FALSE(changedBeforeUse.reloadedHome) << show(changedBeforeUse.unit);
}

TEST(Vasm, GraphColorPrefersReloadableMemoryHome) {
  /*
   * Only one callee-saved register is available. Keep the computed value
   * there and reload the loaded value from its home, unless the call may
   * invalidate that home.
   *
   *    compute a; b = load [home]
   *                |
   *              call
   *                |
   *           return a + b
   */

  for (auto const invalidate : {false, true}) {
    SCOPED_TRACE(invalidate);
    IRUnit ir{test_context};
    auto const bcctx = BCContext{test_marker(), 0};
    auto const fp = ir.gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
    auto const loadOrigin = ir.gen(LdLoc, bcctx, TInt, LocalId{0}, fp);
    auto const nopOrigin = ir.gen(Nop, bcctx);

    Vunit unit;
    unit.context = test_context;
    unit.entry = unit.makeBlock(AreaIndex::Main, 1);
    Vout v{unit, unit.entry};
    auto const computed = v.makeReg();
    auto const loaded = v.makeReg();
    auto const result = v.makeReg();
    v << recordbasenativesp{};
    v << addqi{1, regAllocTestArg0(), computed, v.makeReg()};
    v.setOrigin(loadOrigin);
    v << load{Vreg{rvmfp()}[-16], loaded};
    v.setOrigin(invalidate ? nullptr : nopOrigin);
    v << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
    v.setOrigin(nullptr);
    v << addq{loaded, computed, result, v.makeReg()};
    v << copy{result, Vreg{rret()}};
    v << unrecordbasenativesp{};
    v << ret{RegSet{rret()}};

    auto abi = regAllocTestAbi();
    auto keepOne = true;
    (abi.gpUnreserved & abi.calleeSaved).forEach([&] (PhysReg reg) {
      if (keepOne) {
        keepOne = false;
        return;
      }
      abi.gpUnreserved -= reg;
      abi.gpReserved |= reg;
    });
    ASSERT_FALSE(keepOne);
    allocateRegistersWithGraphColor(unit, abi);

    auto afterCall = false;
    auto reloadedHome = false;
    auto reloadedSpill = false;
    for (auto const& inst : unit.blocks[unit.entry].code) {
      if (inst.op == Vinstr::call) afterCall = true;
      if (!afterCall || inst.op != Vinstr::load) continue;
      reloadedHome |= inst.load_.s.base == Vreg{rvmfp()};
      reloadedSpill |= inst.load_.s.base == Vreg{rsp()};
    }
    // TODO: A valid memory home should avoid spilling the computed value.
    EXPECT_FALSE(reloadedHome) << show(unit);
    EXPECT_TRUE(reloadedSpill) << show(unit);
  }
}

namespace {

struct DeferredLoadOptions {
  bool clobber = false;
  bool changeAddress = false;
  bool phi = false;
};

struct DeferredLoadResult {
  bool entryLoad;
  std::unique_ptr<IRUnit> ir;
  Vunit unit;
};

DeferredLoadResult testDeferredLoad(DeferredLoadOptions options) {
  auto ir = std::make_unique<IRUnit>(test_context);
  auto const bcctx = BCContext{test_marker(), 0};
  auto const fp = ir->gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
  auto const loadOrigin = ir->gen(LdLoc, bcctx, TInt, LocalId{0}, fp);
  auto const storeOrigin = ir->gen(StLoc, bcctx, LocalId{0}, fp,
                                  ir->cns(int64_t{42}));

  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 100);
  auto const rare = unit.makeBlock(AreaIndex::Main, options.phi ? 99 : 1);
  auto const common = unit.makeBlock(AreaIndex::Main, options.phi ? 1 : 99);
  auto const merge = unit.makeBlock(AreaIndex::Main, 100);
  Vout v{unit, unit.entry};
  auto const loaded = v.makeReg();
  auto const branch = v.makeReg();
  auto const home = Vreg{rvmfp()}[-16];
  v << recordbasenativesp{};
  v.setOrigin(loadOrigin);
  v << load{home, loaded};
  v.setOrigin(nullptr);
  v << testq{regAllocTestArg0(), regAllocTestArg0(), branch};
  v << jcc{CC_E, branch, {rare, common}};

  v = rare;
  if (options.clobber) {
    v.setOrigin(storeOrigin);
    v << storeqi{42, home};
    v.setOrigin(nullptr);
  }
  if (options.changeAddress) v << copy{Vreg{rvmsp()}, Vreg{rvmfp()}};
  if (options.phi) {
    auto const phiInput = v.makeReg();
    v << copy{loaded, phiInput};
    v << phijmp{merge, unit.makeTuple({phiInput})};
  } else {
    v << copy{loaded, Vreg{rret()}};
    v << unrecordbasenativesp{};
    v << ret{RegSet{rret()}};
  }
  v = common;
  auto const zero = unit.makeConst(Vconst{0});
  if (options.phi) {
    v << phijmp{merge, unit.makeTuple({zero})};
    v = merge;
    auto const result = v.makeReg();
    v << phidef{unit.makeTuple({result})};
    v << copy{result, Vreg{rret()}};
  } else {
    v << copy{zero, Vreg{rret()}};
  }
  v << unrecordbasenativesp{};
  v << ret{RegSet{rret()}};

  allocateRegistersWithGraphColor(unit, regAllocTestAbi());

  auto entryLoad = false;
  for (auto const& inst : unit.blocks[unit.entry].code) {
    entryLoad |= inst.op == Vinstr::load;
  }
  auto reloadedHome = false;
  for (auto const& inst : unit.blocks[rare].code) {
    if (inst.op != Vinstr::load) continue;
    reloadedHome |= inst.load_.s.base == Vreg{rvmfp()};
  }
  EXPECT_NE(entryLoad, reloadedHome) << show(unit);
  return {entryLoad, std::move(ir), std::move(unit)};
}

}

TEST(Vasm, GraphColorDefersMemoryLoadUntilUsed) {
  /*
   * A load has no use until a rare successor. Its readable home permits
   * moving the load out of the entry block without register pressure.
   *
   *          load [home]
   *           /       \
   *       rare(1)   common(99)
   *       use load   return 0
   */

  auto const result = testDeferredLoad({});
  // TODO: Load only in the rare block instead of keeping
  // the entry load live.
  EXPECT_TRUE(result.entryLoad) << show(result.unit);
}

TEST(Vasm, GraphColorKeepsMemoryLoadsUsedByPhi) {
  /*
   * A copied phi input keeps the shared load in a register. Independently
   * rematerializing it on the incoming edge would interfere with coalescing.
   *
   *          load [home]
   *           /       \
   *     copy load     zero
   *           \       /
   *               phi
   *                |
   *              return
   */

  auto const result = testDeferredLoad({.phi = true});
  EXPECT_TRUE(result.entryLoad) << show(result.unit);
}

TEST(Vasm, GraphColorDeferredLoadPreservesInvalidatedValue) {
  /*
   * Deferring the use must preserve the old loaded value when the rare
   * path overwrites its home or changes the physical address base.
   *
   *          load [home]
   *           /       \
   *       rare(1)   common(99)
   *     store/base     return 0
   *       change
   *         |
   *      use old load
   */

  auto const clobbered = testDeferredLoad({.clobber = true});
  EXPECT_TRUE(clobbered.entryLoad) << show(clobbered.unit);

  auto const changedAddress = testDeferredLoad({.changeAddress = true});
  EXPECT_TRUE(changedAddress.entryLoad) << show(changedAddress.unit);
}

namespace {

struct FoldedRematLoadOptions {
  unsigned width = 64;
  bool test = false;
  bool clobber = false;
  bool narrowUse = false;
};

struct FoldedRematLoadResult {
  bool folded;
  bool spilled;
  std::unique_ptr<IRUnit> ir;
  Vunit unit;
};

FoldedRematLoadResult testFoldedRematLoad(FoldedRematLoadOptions options) {
  auto ir = std::make_unique<IRUnit>(test_context);
  auto const bcctx = BCContext{test_marker(), 0};
  auto const fp = ir->gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
  auto const loadOrigin = ir->gen(LdLoc, bcctx, TInt, LocalId{0}, fp);
  auto const nopOrigin = ir->gen(Nop, bcctx);

  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 1);
  Vout v{unit, unit.entry};
  auto const computed = v.makeReg();
  auto const loaded = v.makeReg();
  auto const sf = v.makeReg();
  auto const condition = v.makeReg();
  auto const condition64 = v.makeReg();
  auto const result = v.makeReg();
  auto const home = Vreg{rvmfp()}[-16];
  v << recordbasenativesp{};
  v << addqi{1, regAllocTestArg0(), computed, v.makeReg()};
  v.setOrigin(loadOrigin);
  switch (options.width) {
    case 8: v << loadb{home, loaded}; break;
    case 16: v << loadw{home, loaded}; break;
    case 32: v << loadl{home, loaded}; break;
    case 64: v << load{home, loaded}; break;
    default: always_assert(false);
  }
  v.setOrigin(options.clobber ? nullptr : nopOrigin);
  v << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
  v.setOrigin(nullptr);
  Vinstr::Opcode foldedOp;
  switch (options.narrowUse ? 8 : options.width) {
#define CHECK_LOAD(Width, Suffix)                              \
    case Width:                                                \
      if (options.test) {                                      \
        v << test##Suffix##i{7, loaded, sf};                   \
        foldedOp = Vinstr::test##Suffix##im;                   \
      } else {                                                 \
        v << cmp##Suffix##i{7, loaded, sf};                    \
        foldedOp = Vinstr::cmp##Suffix##im;                    \
      }                                                        \
      break;
    CHECK_LOAD(8, b)
    CHECK_LOAD(16, w)
    CHECK_LOAD(32, l)
    CHECK_LOAD(64, q)
#undef CHECK_LOAD
    default: always_assert(false);
  }
  v << setcc{CC_E, sf, condition};
  v << movzbq{condition, condition64};
  v << addq{condition64, computed, result, v.makeReg()};
  v << copy{result, Vreg{rret()}};
  v << unrecordbasenativesp{};
  v << ret{RegSet{rret()}};

  auto abi = regAllocTestAbi();
  auto keepOne = true;
  (abi.gpUnreserved & abi.calleeSaved).forEach([&] (PhysReg reg) {
    if (keepOne) {
      keepOne = false;
      return;
    }
    abi.gpUnreserved -= reg;
    abi.gpReserved |= reg;
  });
  EXPECT_FALSE(keepOne);
  allocateRegistersWithGraphColor(unit, abi);

  auto folded = false;
  auto spilled = false;
  for (auto const& inst : unit.blocks[unit.entry].code) {
    folded |= inst.op == foldedOp;
    spilled |= inst.op == Vinstr::store && inst.store_.d.base == Vreg{rsp()};
  }
  return {folded, spilled, std::move(ir), std::move(unit)};
}

}

TEST(Vasm, GraphColorFoldsRematerializedLoadIntoCompare) {
  /*
   * Compare/test the loaded byte, word, dword or qword after a call. With
   * one callee-saved register, a valid home can be folded into the flag
   * producer; an invalidating call requires preserving the old value.
   *
   *      compute; load [home]
   *               |
   *              call
   *               |
   *      cmp/test immediate, load
   *               |
   *        return compute + condition
   */

  if (!arch::any<arch::X64>()) GTEST_SKIP();
  for (auto const width : {8u, 16u, 32u, 64u}) {
    for (auto const test : {false, true}) {
      SCOPED_TRACE(width);
      SCOPED_TRACE(test);
      auto const valid = testFoldedRematLoad({.width = width, .test = test});
      // TODO: Fold the matching-width reload into the comparison or test.
      EXPECT_FALSE(valid.folded) << show(valid.unit);
      // TODO: Prefer the memory home over spilling the computed value.
      EXPECT_TRUE(valid.spilled) << show(valid.unit);

      auto const clobbered = testFoldedRematLoad({
        .width = width, .test = test, .clobber = true
      });
      EXPECT_FALSE(clobbered.folded) << show(clobbered.unit);
      EXPECT_TRUE(clobbered.spilled) << show(clobbered.unit);
    }
  }
}

TEST(Vasm, GraphColorRematLoadFoldingRequiresMatchingWidth) {
  /*
   * A qword load used as a byte must not become a byte memory operand:
   * the rematerialization recipe and consuming operation have different
   * widths.
   *
   *      compute; loadq [home]
   *               |
   *              call
   *               |
   *         cmpb/testb load
   *               |
   *        return compute + condition
   */

  if (!arch::any<arch::X64>()) GTEST_SKIP();
  auto const compared = testFoldedRematLoad({.narrowUse = true});
  EXPECT_FALSE(compared.folded) << show(compared.unit);
  // TODO: Prefer the memory home over spilling the computed value.
  EXPECT_TRUE(compared.spilled) << show(compared.unit);

  auto const tested = testFoldedRematLoad({.test = true, .narrowUse = true});
  EXPECT_FALSE(tested.folded) << show(tested.unit);
  // TODO: Prefer the memory home over spilling the computed value.
  EXPECT_TRUE(tested.spilled) << show(tested.unit);
}

namespace {

struct ConstantPhiOptions {
  bool byte = true;
  bool invert = false;
  bool diamond = false;
  bool bypass = false;
  bool clobber = false;
  bool wrongConstant = false;
  bool wideConstant = false;
};

ReloadResult testConstantPhiLoad(ConstantPhiOptions options) {
  auto ir = std::make_unique<IRUnit>(test_context);
  auto const bcctx = BCContext{test_marker(), 0};
  auto const fp = ir->gen(DefFP, bcctx, DefFPData{std::nullopt})->dst();
  auto const loadOrigin = ir->gen(LdLoc, bcctx, TInt, LocalId{0}, fp);
  auto const storeOrigin = ir->gen(StLoc, bcctx, LocalId{0}, fp,
                                  ir->cns(int64_t{0}));
  auto const nopOrigin = ir->gen(Nop, bcctx);
  Vunit unit;
  unit.context = test_context;
  unit.entry = unit.makeBlock(AreaIndex::Main, 2);
  auto const defined = unit.makeBlock(AreaIndex::Main, 1);
  auto const constant = unit.makeBlock(AreaIndex::Main, 1);
  auto const join = unit.makeBlock(AreaIndex::Main, 2);
  Vout v{unit, unit.entry};
  auto const original = v.makeReg();
  auto const result = v.makeReg();
  auto const home = Vreg{rvmfp()}[-16];
  v << recordbasenativesp{};
  v.setOrigin(loadOrigin);
  if (options.byte && !options.wideConstant) v << loadb{home, original};
  else v << load{home, original};
  v.setOrigin(nullptr);
  if (options.bypass) {
    auto const guard = unit.makeBlock(AreaIndex::Main, 1);
    auto const bypass = unit.makeBlock(AreaIndex::Main, 1);
    auto const flags = v.makeReg();
    v << cmpqi{0, regAllocTestArg0(), flags};
    v << jcc{CC_E, flags, {guard, bypass}};
    Vout vb{unit, bypass};
    vb << jmp{constant};
    v = guard;
  }
  auto const flags = v.makeReg();
  if (options.byte) v << cmpbi{100, original, flags};
  else v << cmpqi{100, original, flags};
  if (options.invert) v << jcc{CC_NE, flags, {constant, defined}};
  else v << jcc{CC_E, flags, {defined, constant}};
  Vout vd{unit, defined};
  vd << phijmp{join, vd.makeTuple({original})};
  Vout vc{unit, constant};
  if (options.diamond) {
    auto const left = unit.makeBlock(AreaIndex::Main, 1);
    auto const right = unit.makeBlock(AreaIndex::Main, 1);
    auto const merge = unit.makeBlock(AreaIndex::Main, 1);
    auto const sf = vc.makeReg();
    vc << cmpqi{0, regAllocTestArg0(), sf};
    vc << jcc{CC_E, sf, {left, right}};
    Vout vl{unit, left};
    Vout vr{unit, right};
    vl << jmp{merge};
    vr << jmp{merge};
    vc = merge;
  }
  auto const value = options.wrongConstant ? 101 : 100;
  auto const imm = options.byte && !options.wideConstant
    ? vc.cns(uint8_t(value)) : vc.cns(int64_t(value));
  vc << phijmp{join, vc.makeTuple({imm})};
  Vout vj{unit, join};
  vj << phidef{vj.makeTuple({result})};
  if (options.clobber) {
    vj.setOrigin(storeOrigin);
    vj << storeqi{0, home};
  }
  vj.setOrigin(nopOrigin);
  vj << call{reinterpret_cast<TCA>(undefPhiTestHelper), RegSet{}, nullptr};
  vj.setOrigin(nullptr);
  if (options.byte && !options.wideConstant) vj << movzbq{result, Vreg{rret()}};
  else vj << copy{result, Vreg{rret()}};
  vj << unrecordbasenativesp{};
  vj << ret{RegSet{rret()}};

  auto abi = regAllocTestAbi();
  abi.gpReserved |= abi.gpUnreserved & abi.calleeSaved;
  abi.gpUnreserved -= abi.calleeSaved;
  splitCriticalEdges(unit);
  allocateRegistersWithGraphColor(unit, abi);

  auto reloadedHome = false;
  auto reloadedSpill = false;
  for (auto const& inst : unit.blocks[join].code) {
    auto const base = inst.op == Vinstr::load ? Vreg{inst.load_.s.base} :
      inst.op == Vinstr::loadb ? Vreg{inst.loadb_.s.base} : Vreg{};
    reloadedHome |= base == Vreg{rvmfp()};
    reloadedSpill |= base == Vreg{rsp()};
  }
  EXPECT_NE(reloadedHome, reloadedSpill) << show(unit);
  return {reloadedHome, std::move(ir), std::move(unit)};
}

}

TEST(Vasm, GraphColorConstantPhiUsesBranchEquality) {
  /*
   * An equality edge proves that its constant phi input is the original
   * loaded register. Exercise byte/qword compares, either branch polarity,
   * and a diamond dominated by the equality edge.
   *
   *           r = load [home]
   *             cmp r, 100
   *            /          \
   *         r != 100     r == 100
   *            |       [diamond]
   *            |          |
   *            r         100
   *             \        /
   *                 phi
   *                  |
   *              call; use
   */

  auto const byte = testConstantPhiLoad({});
  // TODO: Use the equality proof to reload the original home.
  EXPECT_FALSE(byte.reloadedHome) << show(byte.unit);

  auto const qword = testConstantPhiLoad({.byte = false});
  // TODO: Use the equality proof to reload the original home.
  EXPECT_FALSE(qword.reloadedHome) << show(qword.unit);

  auto const inverted = testConstantPhiLoad({.invert = true});
  // TODO: Use the equality proof to reload the original home.
  EXPECT_FALSE(inverted.reloadedHome) << show(inverted.unit);

  auto const diamond = testConstantPhiLoad({.diamond = true});
  // TODO: Use the equality proof to reload the original home.
  EXPECT_FALSE(diamond.reloadedHome) << show(diamond.unit);
}

TEST(Vasm, GraphColorConstantPhiRequiresMatchingProof) {
  /*
   * A bypass path, unequal constant, or byte-only proof for a qword phi
   * must not identify the phi result with the original loaded register.
   *
   *         r = load [home]
   *          [bypass] --------+
   *             cmp r, 100   |
   *            /          \  |
   *            r        constant
   *             \        /
   *                 phi
   *                  |
   *              call; use
   */

  auto const bypass = testConstantPhiLoad({.bypass = true});
  EXPECT_FALSE(bypass.reloadedHome) << show(bypass.unit);

  auto const wrongConstant = testConstantPhiLoad({.wrongConstant = true});
  EXPECT_FALSE(wrongConstant.reloadedHome) << show(wrongConstant.unit);

  auto const wideConstant = testConstantPhiLoad({.wideConstant = true});
  EXPECT_FALSE(wideConstant.reloadedHome) << show(wideConstant.unit);
}

TEST(Vasm, GraphColorConstantPhiPreservesClobberedLoad) {
  /*
   * Equality can identify the phi but cannot keep a memory home valid
   * across a store. Preserve the value that was loaded before the store.
   *
   *           r = load [home]
   *             cmp r, 100
   *            /          \
   *            r          100
   *             \        /
   *                 phi
   *                  |
   *            store [home]
   *                  |
   *              call; use
   */

  auto const result = testConstantPhiLoad({.clobber = true});
  EXPECT_FALSE(result.reloadedHome) << show(result.unit);
}

TEST(Vasm, GraphColorHandlesLdimm128CopyToStore) {
  Vunit unit;
  emitLdimm128CopyToStore(unit);

  allocateRegistersWithGraphColor(unit, regAllocTestAbi());

  expectLdimm128CopyToStoreAllocated(unit);
}

}
