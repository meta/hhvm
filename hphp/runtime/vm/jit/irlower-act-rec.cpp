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

#include "hphp/runtime/base/type-structure-helpers-defs.h"
#include "hphp/runtime/base/typed-value.h"
#include "hphp/runtime/vm/act-rec.h"
#include "hphp/runtime/vm/func.h"

#include "hphp/runtime/vm/jit/abi.h"
#include "hphp/runtime/vm/jit/types.h"
#include "hphp/runtime/vm/jit/arg-group.h"
#include "hphp/runtime/vm/jit/call-spec.h"
#include "hphp/runtime/vm/jit/code-gen-cf.h"
#include "hphp/runtime/vm/jit/code-gen-helpers.h"
#include "hphp/runtime/vm/jit/extra-data.h"
#include "hphp/runtime/vm/jit/ir-instruction.h"
#include "hphp/runtime/vm/jit/ir-opcode.h"
#include "hphp/runtime/vm/jit/ssa-tmp.h"
#include "hphp/runtime/vm/jit/translator-inline.h"
#include "hphp/runtime/vm/jit/type.h"
#include "hphp/runtime/vm/jit/vasm-gen.h"
#include "hphp/runtime/vm/jit/vasm-instr.h"
#include "hphp/runtime/vm/jit/vasm-reg.h"

#include "hphp/util/asm-x64.h"
#include "hphp/util/configs/hhir.h"
#include "hphp/util/trace.h"

namespace HPHP::jit::irlower {

TRACE_SET_MOD(irlower)

///////////////////////////////////////////////////////////////////////////////

void cgEnterFrame(IRLS& env, const IRInstruction* inst) {
  auto const dst = dstLoc(env, inst, 0).reg();
  auto const calleeFP = srcLoc(env, inst, 0).reg();
  auto const callerFP = srcLoc(env, inst, 1).reg();
  auto const arFlags = srcLoc(env, inst, 2).reg();
  auto const calleeId = srcLoc(env, inst, 3).reg();
  auto& v = vmain(env);

  v << store{callerFP, calleeFP + AROFF(m_sfp)};
  v << phplogue{calleeFP};
  v << copy{calleeFP, rvmfp()};
  v << defvmfp{dst};

  v << storel{calleeId, dst + AROFF(m_funcId)};
  v << storel{arFlags, dst + AROFF(m_callOffAndFlags)};
  if (Cfg::HHIR::GenerateAsserts) {
    emitImmStoreq(v, ActRec::kTrashedThisSlot, dst + AROFF(m_thisUnsafe));
  }

  assertx(v.unit().fpToFrame.count(inst->src(0)) &&
          v.unit().fpToFrame[inst->src(0)] == 0);

  v.unit().fpToFrame.emplace(inst->dst(), 0);
}

void cgConvFuncPrologueFlagsToARFlags(IRLS& env, const IRInstruction* inst) {
  auto const dst = dstLoc(env, inst, 0).reg();
  auto const src = srcLoc(env, inst, 0).reg();
  auto& v = vmain(env);

  int32_t constexpr flagsDelta =
    PrologueFlags::Flags::CallOffsetStart - ActRec::CallOffsetStart;
  assertx(ActRec::LocalsDecRefd == 0);
  assertx(ActRec::IsInlined == 1);
  assertx(ActRec::AsyncEagerRet == 2);
  assertx(ActRec::CallOffsetStart == 3);
  // TODO(named_params) translate prologue flags to actrec flags and add a
  // check for PrologueFlags::Flags::HasNamedArguments. If a call has named
  // arguments, we'll need to zero out the HasNamedArguments flag.
  assertx(PrologueFlags::Flags::HasNamedArguments == flagsDelta + 0);
  assertx(PrologueFlags::Flags::ReservedZeroForIsInlined == flagsDelta + 1);
  assertx(PrologueFlags::Flags::AsyncEagerReturn == flagsDelta + 2);
  assertx(PrologueFlags::Flags::CallOffsetStart == flagsDelta + 3);
  auto const func = inst->extra<FuncData>()->func;
  auto const prologueFlagsLow32 = v.makeReg();
  if (func->hasNamedParams()) {
    // HasNamedArguments clashes with the LocalsDecRefd bit, so explicitly
    // zero if it may exist.
    // If the prologue received named arguments without accepting named params, this
    // opcode is unreachable.
    int32_t constexpr namedArgMask = ~(1 << PrologueFlags::Flags::HasNamedArguments);
    v << andli{namedArgMask, src, prologueFlagsLow32, v.makeReg()};
    v << shrli{flagsDelta, prologueFlagsLow32, dst, v.makeReg()};
  } else {
    // In the no-named-params case we already checked that no named arguments
    // were passed, so we can avoid the bitwise and.
    v << movtql{src, prologueFlagsLow32};
    v << shrli{flagsDelta, prologueFlagsLow32, dst, v.makeReg()};
  }
}

void cgIsFunReifiedGenericsMatched(IRLS& env, const IRInstruction* inst) {
  auto const dst = dstLoc(env, inst, 0).reg();
  auto const prologueFlags = srcLoc(env, inst, 0).reg();
  auto const func = inst->extra<FuncData>()->func;
  assertx(func->hasReifiedGenerics());
  auto& v = vmain(env);

  auto const& info = func->getGenericsInfo();
  if (info.hasSoft() || info.m_typeParamInfo.size() > 15) {
    // Punt checks to CheckFunReifiedGenericMismatch
    v << copy{v.cns(0), dst};
    return;
  }

  // Extract generics bitmap from call flags.
  auto const genericsBitmap = v.makeReg();
  auto const genericsBitmap64 = v.makeReg();
  v << shrqi{32, prologueFlags, genericsBitmap64, v.makeReg()};
  v << movtqw{genericsBitmap64, genericsBitmap};

  // Higher order 16 bits contain the tag in a compact tagged pointer
  // Tag contains ((1 << number-of-parameters) | bitmap)
  int16_t bitmapImmed = 0;
  for (auto const& tp : info.m_typeParamInfo) {
    bitmapImmed = (bitmapImmed << 1) | (tp.m_isReified ? 1 : 0);
  }
  auto const topBit = 1u << info.m_typeParamInfo.size();

  auto const sf = v.makeReg();
  if (bitmapImmed == topBit - 1) {
    v << cmpwi{static_cast<int16_t>(bitmapImmed | topBit), genericsBitmap, sf};
  } else {
    auto const anded = v.makeReg();
    v << andwi{static_cast<int16_t>(bitmapImmed | -topBit),
               genericsBitmap, anded, v.makeReg()};
    v << cmpwi{static_cast<int16_t>(bitmapImmed | topBit), anded, sf};
  }
  v << setcc{CC_Z, sf, dst};
}

namespace {
void pushEmptyReifiedGenericsWithNamedArgs(const Func* callee,
                                           const ArrayData* namedArgNames,
                                           TypedValue* stackTop) {
  auto namedArgNamesSize = namedArgNames == nullptr ? 0 : namedArgNames->size();
  stackTop -= namedArgNamesSize;
  // We're apparating an empty stack above the top.
  stackTop[-1] = make_tv<KindOfVec>(staticEmptyVec());
}
} // namespace

void cgPushEmptyReifiedGenericsWithNamedArgs(IRLS& env, const IRInstruction* inst) {
  auto& v = vmain(env);
  using Fn = void(*)(const Func*, const ArrayData*, TypedValue*);
  auto const data = inst->extra<GenericsWithNamedArgsData>();
  auto const target =
    CallSpec::direct(static_cast<Fn>(pushEmptyReifiedGenericsWithNamedArgs));
  auto const args = argGroup(env, inst)
    .imm(data->callee)
    .ssa(0)
    // The last arg offset will *not* account for the named arg names, since the
    // prologue has no knowledge of those. The helper will have to adjust those manually.
    .addr(rvmsp(), cellsToBytes(data->lastArgOffset));
  cgCallHelper(v, env, target, kVoidDest, SyncOptions::None, args);
}

void cgLdARFlags(IRLS& env, const IRInstruction* inst) {
  auto const dst = dstLoc(env, inst, 0).reg();
  auto const fp = srcLoc(env, inst, 0).reg();
  vmain(env) << loadzlq{fp[AROFF(m_callOffAndFlags)], dst};
}

void cgLdFrameThis(IRLS& env, const IRInstruction* inst) {
  assertx(!inst->func() || inst->ctx() || inst->func()->isClosureBody());
  auto const dst = dstLoc(env, inst, 0).reg();
  auto const fp = srcLoc(env, inst, 0).reg();
  vmain(env) << load{fp[AROFF(m_thisUnsafe)], dst};
}

void cgLdFrameCls(IRLS& env, const IRInstruction* inst) {
  return cgLdFrameThis(env, inst);
}

void cgStFrameCtx(IRLS& env, const IRInstruction* inst) {
  assertx(!inst->func() || inst->ctx() || inst->func()->isClosureBody());
  auto const fp = srcLoc(env, inst, 0).reg();
  auto const ctx = srcLoc(env, inst, 1).reg();
  vmain(env) << store{ctx, fp[AROFF(m_thisUnsafe)]};
}

void cgStFrameFunc(IRLS& env, const IRInstruction* inst) {
  auto& v = vmain(env);
  auto const fp = srcLoc(env, inst, 0).reg();
  auto const func = inst->extra<StFrameFunc>()->func;
  v << storeli{(int32_t)func->getFuncId().toInt(), fp[AROFF(m_funcId)]};
}

void cgDbgCheckLocalsDecRefd(IRLS& env, const IRInstruction* inst) {
  auto& v = vmain(env);
  auto const fp = srcLoc(env, inst, 0).reg();
  auto const callOffAndFlags = v.makeReg();
  auto const check = v.makeReg();
  auto const sf = v.makeReg();
  v << loadb{fp[AROFF(m_callOffAndFlags)], callOffAndFlags};
  v << andbi{1 << ActRec::LocalsDecRefd, callOffAndFlags, check, v.makeReg()};
  v << testb{check, check, sf};
  ifThen(v, CC_NZ, sf, [&](Vout& v) {
    v << trap{TRAP_REASON, Fixup::none()};
  });
}

namespace {
const Func* funcFromActRecHelper(const ActRec* fp) { return fp->func(); }
} // namespace

void cgLdARFunc(IRLS& env, const IRInstruction* inst) {
  auto& v = vmain(env);
  auto const fp = srcLoc(env, inst, 0).reg();
  auto const dst = dstLoc(env, inst, 0).reg();
  emitLdPackedPtr(v, fp[AROFF(m_funcId)], dst);
}

IMPL_OPCODE_CALL(LdPublicFunc)

///////////////////////////////////////////////////////////////////////////////

}
