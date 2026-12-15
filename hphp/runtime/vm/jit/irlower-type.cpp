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

#include "hphp/runtime/vm/jit/irlower-internal.h"

#include "hphp/runtime/base/array-data.h"
#include "hphp/runtime/base/attr.h"
#include "hphp/runtime/base/bespoke-array.h"
#include "hphp/runtime/base/datatype.h"
#include "hphp/runtime/base/header-kind.h"
#include "hphp/runtime/base/object-data.h"

#include "hphp/runtime/vm/jit/abi.h"
#include "hphp/runtime/vm/jit/code-gen-cf.h"
#include "hphp/runtime/vm/jit/extra-data.h"
#include "hphp/runtime/vm/jit/guard-type-profile.h"
#include "hphp/runtime/vm/jit/ir-instruction.h"
#include "hphp/runtime/vm/jit/ssa-tmp.h"
#include "hphp/runtime/vm/jit/translator-inline.h"
#include "hphp/runtime/vm/jit/type-profile.h"
#include "hphp/runtime/vm/jit/type-specialization.h"
#include "hphp/runtime/vm/jit/type.h"
#include "hphp/runtime/vm/jit/types.h"
#include "hphp/runtime/vm/jit/vasm-gen.h"
#include "hphp/runtime/vm/jit/vasm-instr.h"
#include "hphp/runtime/vm/jit/vasm-reg.h"

#include "hphp/util/address-range.h"
#include "hphp/util/arch.h"
#include "hphp/util/asm-x64.h"
#include "hphp/util/configs/jit.h"
#include "hphp/util/trace.h"

#include <folly/lang/Bits.h>

namespace HPHP::jit::irlower {

TRACE_SET_MOD(irlower)

namespace {

// Find a single DataType bit (0..6) that partitions passTypes from failTypes.
// Single-bit tests ignore upper padding/aux bytes in srcType and fold to
// TBZ/TBNZ on AArch64.
Optional<std::pair<uint8_t, ConditionCode>>
findSingleBitTypeTest(Type passTypes, Type failTypes) {
  uint8_t passAnd = 0xff;
  uint8_t passOr = 0;
  uint8_t failAnd = 0xff;
  uint8_t failOr = 0;
  bool hasPass = false;
  bool hasFail = false;

  auto const visit = [&](DataType dt) {
    auto const bits = static_cast<uint8_t>(dt);
    auto const ty = Type(dt);
    if (passTypes.maybe(ty)) {
      passAnd &= bits;
      passOr |= bits;
      hasPass = true;
    }
    if (failTypes.maybe(ty)) {
      failAnd &= bits;
      failOr |= bits;
      hasFail = true;
    }
  };
#define DT(name, ...) visit(KindOf##name);
  DATATYPES
#undef DT

  if (!hasPass || !hasFail) return std::nullopt;
  if (auto const passOnly = static_cast<uint8_t>(passAnd & ~failOr)) {
    auto const bit = folly::findFirstSet(passOnly) - 1;
    return std::make_pair(static_cast<uint8_t>(1u << bit), CC_NZ);
  }
  if (auto const failOnly = static_cast<uint8_t>(failAnd & ~passOr)) {
    auto const bit = folly::findFirstSet(failOnly) - 1;
    return std::make_pair(static_cast<uint8_t>(1u << bit), CC_Z);
  }
  return std::nullopt;
}

}

///////////////////////////////////////////////////////////////////////////////

void cgCheckType(IRLS& env, const IRInstruction* inst) {
  // Checks must be precise so failure types can be refined by subtraction.
  auto const src = inst->src(0);
  auto const dst = inst->dst();
  auto const srcData = srcLoc(env, inst, 0).reg(0);
  auto const srcType = srcLoc(env, inst, 0).reg(1);
  auto known = src->type();

  auto& v = vmain(env);

  auto const doJcc = [&] (ConditionCode cc, Vreg sf) {
    fwdJcc(v, env, ccNegate(cc), sf, inst->taken());
  };

  auto const doMov = [&] {
    auto const dstData = dstLoc(env, inst, 0).reg(0);
    auto const dstType = dstLoc(env, inst, 0).reg(1);

    if (dst->isA(TBool) && !src->isA(TBool)) {
      v << movtqb{srcData, dstData};
    } else {
      v << copy{srcData, dstData};
    }
    if (dstType == InvalidReg) return;
    if (srcType != InvalidReg) {
      v << copy{srcType, dstType};
    } else {
      v << ldimmb{static_cast<data_type_t>(src->type().toDataType()), dstType};
    }
  };

  auto const typeParam = inst->typeParam();

  if (known <= typeParam) {
    // src is the target type or better. Just define our dst.
    doMov();
    return;
  } else if (!known.maybe(typeParam)) {
    // src is definitely not the target type. Always jump.
    v << jmp{label(env, inst->taken())};
    return;
  }

  always_assert(typeParam <= TCls || !typeParam.hasConstVal());
  if (Cfg::Jit::ProfileGuardTypes) {
    emitProfileGuardType(v, typeParam);
  }

  // TUncounted + TUncountedInit are special, handle them separately.
  if (typeParam == TUncounted || typeParam == TUncountedInit) {
    auto const checkInit = [&] (Vout& v) {
      if (typeParam != TUncountedInit || !known.maybe(TUninit)) return;
      assertx(!(known <= TUninit));
      assertx(srcType != InvalidReg);
      auto const sf = v.makeReg();
      emitCmpTVType(v, sf, KindOfUninit, srcType);
      fwdJcc(v, env, CC_E, sf, inst->taken());
    };
    auto const checkPersistent = [&] (Vout& v) {
      auto const sf = v.makeReg();
      v << shrqi{int(kSharedMaxShift), srcData, v.makeReg(), sf};
      fwdJcc(v, env, CC_NZ, sf, inst->taken());
    };

    if (!known.maybe(TCounted)) {
      checkInit(v);
    } else if (known <= (TCounted | TPersistent)) {
      // If the known type is countable, branch if the address is outside of
      // the persistent range.
      assertx(known.maybe(TPersistent));
      checkPersistent(v);
    } else {
      // Otherwise check first whether its DataType supports countable types.
      assertx(srcType != InvalidReg);
      auto const sf = v.makeReg();
      emitTestTVType(v, sf, kRefCountedBit, srcType);
      if (known.maybe(TPersistent)) {
        ifThenElse(v, CC_NZ, sf, checkPersistent, checkInit);
      } else {
        doJcc(CC_Z, sf);
        checkInit(v);
      }
    }
    doMov();
    return;
  }

  // Check DataType if needed.
  auto const base = typeParam.unspecialize();
  auto const tagType = [&] {
    auto t = base;
    for (auto const dt : {TStr, TVec, TDict, TKeyset}) {
      if (t.maybe(dt)) t |= dt;
    }
    return t;
  }();
  if (!(known <= tagType)) {
    assertx(srcType != InvalidReg);
    auto const sf = v.makeReg();
    auto const cc = [&] {
      if (arch::any<arch::ARM>() && known <= TCell) {
        if (auto const bitTest =
              findSingleBitTypeTest(known & tagType, known - tagType)) {
          emitTestTVType(v, sf, bitTest->first, srcType);
          return bitTest->second;
        }
      }
      auto const cmp = [&] (DataType kind, ConditionCode cc) {
        emitCmpTVType(v, sf, kind, srcType);
        return cc;
      };
      if (tagType.isKnownDataType()) return cmp(tagType.toDataType(), CC_E);
      auto const negType = known - tagType;
      if (negType.isKnownDataType()) return cmp(negType.toDataType(), CC_NE);
      if (tagType == TArrLike)       return cmp(KindOfKeyset, CC_BE);
      if (tagType == (TVec|TDict))   return cmp(KindOfVec, CC_BE);
      if (tagType == TNull)          return cmp(KindOfUninit, CC_AE);
      if (tagType == TNonNull)       return cmp(KindOfUninit, CC_B);
      always_assert_flog(false, "Uncheckable type: {}", typeParam);
    }();
    doJcc(cc, sf);
    known &= tagType;
  }

  // Check countness if needed.
  if (!(known <= base)) {
    assertx(known <= (TCounted | TPersistent));
    if (base <= TStatic) {
      auto const sf = emitCmpRefCount(v, StaticValue, srcData);
      doJcc(CC_E, sf);
      known &= TStatic;
    } else if (base <= TPersistent) {
      auto const sf = v.makeReg();
      v << shrqi{int(kSharedMaxShift), srcData, v.makeReg(), sf};
      doJcc(CC_Z, sf);
      known &= TPersistent;
    } else if (base <= TCounted) {
      auto const sf = v.makeReg();
      v << shrqi{int(kSharedMaxShift), srcData, v.makeReg(), sf};
      doJcc(CC_NZ, sf);
      known &= TCounted;
    }

    // Triggers if none of the conditions above hit, or we tried to check for
    // something strange and unsupported, like:
    //   CheckType<SharedVec>
    //   CheckType<StaticVec | PersistentDict>
    always_assert_flog(known <= base, "Uncheckable type: {}", typeParam);
  }

  // Check specialization if needed.
  if (!(known <= typeParam)) {
    assertx(typeParam.isSpecialized());
    if (typeParam < TObj || typeParam < TCls) {
      auto const spec = typeParam.clsSpec();
      assertx(spec);
      assertx(spec.exact() || spec.cls()->attrs() & AttrNoOverride);

      auto const sf = v.makeReg();
      if (typeParam < TObj) {
        emitCmpPackedPtr(v, sf, spec.cls(),
                         srcData[ObjectData::getVMClassOffset()]);
      } else {
        v << cmpq{v.cns(spec.cls()), srcData, sf};
      }
      doJcc(CC_E, sf);
    } else {
      auto const spec = typeParam.arrSpec();
      assertx(typeParam <= TArrLike);
      assertx(allowBespokeArrayLikes());
      assertx(!spec.type());

      auto const layout = spec.layout();
      if (layout == ArrayLayout::Vanilla() ||
          layout == ArrayLayout::Bespoke()) {
        auto const index = srcData[HeaderKindOffset];
        auto const sf = v.makeReg();
        v << testbim{ArrayData::kBespokeKindMask, index, sf};
        doJcc(layout == ArrayLayout::Vanilla() ? CC_Z : CC_NZ, sf);
      } else {
        auto const test = layout.bespokeLayoutTest();
        auto const imm = static_cast<int16_t>(test.imm);
        auto const index = srcData[ArrayData::offsetOfBespokeIndex()];
        auto const sf = v.makeReg();
        switch (test.mode) {
          case LayoutTest::And1Byte: v << testbim{imm, index + 1, sf}; break;
          case LayoutTest::And2Byte: v << testwim{imm, index, sf}; break;
          case LayoutTest::Cmp1Byte: v << cmpbim{imm, index + 1, sf}; break;
          case LayoutTest::Cmp2Byte: v << cmpwim{imm, index, sf}; break;
        }
        doJcc(CC_Z, sf);
      }
    }
  }

  doMov();
}

///////////////////////////////////////////////////////////////////////////////

void cgAssertType(IRLS& env, const IRInstruction* inst) {
  auto& v = vmain(env);
  auto const& dtype = inst->dst()->type();
  if (dtype == TBottom) {
    v << trap{TRAP_REASON, Fixup::none()};
    v = v.makeBlock();
    return;
  }

  auto const dst = dstLoc(env, inst, 0);
  auto const src = srcLoc(env, inst, 0);
  copyTV(v, src, dst, dtype);
}

void cgAssertLoc(IRLS&, const IRInstruction*) {}
void cgAssertStk(IRLS&, const IRInstruction*) {}
void cgAssertMBase(IRLS&, const IRInstruction*) {}

void cgProfileType(IRLS& env, const IRInstruction* inst) {
  auto const extra = inst->extra<RDSHandleData>();

  auto const args = argGroup(env, inst)
    .addr(rvmtl(), safe_cast<int32_t>(extra->handle))
    .typedValue(0);

  cgCallHelper(vmain(env), env, CallSpec::method(&TypeProfile::report),
               kVoidDest, SyncOptions::None, args);
}

///////////////////////////////////////////////////////////////////////////////

IMPL_OPCODE_CALL(RecordReifiedGenericsAndGetTSList)

void cgResolveTypeStruct(IRLS& env, const IRInstruction* inst) {
  auto const sp = srcLoc(env, inst, 0).reg();
  auto const extra = inst->extra<ResolveTypeStructData>();
  auto& v = vmain(env);

  auto const args = argGroup(env, inst)
    .imm(extra->size)      // num
    .addr(sp, cellsToBytes(extra->offset.offset)) // values
    .imm(extra->cls)       // declaring cls
    .ssa(1)                // called cls
    .imm(extra->suppress)  // suppress
    .imm(extra->isOrAsOp); // isOrAsOp

  cgCallHelper(v, env, CallSpec::direct(resolveTypeStructHelper),
               callDest(env, inst), SyncOptions::Sync, args);
}

///////////////////////////////////////////////////////////////////////////////

}
