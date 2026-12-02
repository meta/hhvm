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
#include "hphp/runtime/vm/jit/irgen-ret.h"

#include <stdint.h>
#include <limits>
#include <memory>

#include "hphp/runtime/base/datatype.h"
#include "hphp/runtime/base/type-string.h"
#include "hphp/runtime/base/typed-value.h"
#include "hphp/runtime/ext/generator/ext_generator.h"
#include "hphp/runtime/vm/act-rec.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/hhbc-shared.h"
#include "hphp/runtime/vm/jit/block.h"
#include "hphp/runtime/vm/jit/decref-profile.h"
#include "hphp/runtime/vm/jit/extra-data.h"
#include "hphp/runtime/vm/jit/ir-builder.h"
#include "hphp/runtime/vm/jit/ir-opcode.h"
#include "hphp/runtime/vm/jit/ir-unit.h"
#include "hphp/runtime/vm/jit/irgen-state.h"
#include "hphp/runtime/vm/jit/location.h"
#include "hphp/runtime/vm/jit/ssa-tmp.h"
#include "hphp/runtime/vm/jit/stack-offsets.h"
#include "hphp/runtime/vm/jit/type.h"
#include "hphp/runtime/vm/type-constraint.h"
#include "hphp/util/optional.h"
#include "hphp/util/ringbuffer.h"
#include "hphp/util/configs/eval.h"
#include "hphp/runtime/vm/resumable.h"
#include "hphp/runtime/vm/jit/analysis.h"
#include "hphp/runtime/vm/jit/irgen.h"
#include "hphp/runtime/vm/jit/irgen-exit.h"
#include "hphp/runtime/vm/jit/irgen-inlining.h"
#include "hphp/runtime/vm/jit/irgen-internal.h"
#include "hphp/runtime/vm/jit/irgen-types.h"

#include "hphp/util/configs/hhir.h"

namespace HPHP::jit::irgen {

namespace {

//////////////////////////////////////////////////////////////////////

const StaticString s_returnHook("SurpriseReturnHook");

template<class AH>
void retSurpriseCheck(IRGS& env, SSATmp* retVal, AH afterHook) {
  ringbufferMsg(env, Trace::RBTypeFuncExit, curFunc(env)->fullName());
  ifThen(
    env,
    [&] (Block* taken) {
      gen(env, CheckSurpriseFlags, taken, anyStackRegister(env));
    },
    [&] {
      // Return value is no longer on the stack. If the ReturnHook throws, it
      // is responsible for decrefing it.
      hint(env, Block::Hint::Unlikely);
      ringbufferMsg(env, Trace::RBTypeMsg, s_returnHook.get());
      gen(env, ReturnHook, fp(env), retVal);
      afterHook();
    }
  );
}

void freeLocalsAndThis(IRGS& env) {
  // GenericRetDecRefs below doesn't work in inlined frames.
  assertx(!isInlining(env));

  auto const localCount = curFunc(env)->numLocals();

  auto const shouldFreeInline = [&]() -> bool {
    // We don't want to specialize on arg types for builtins
    if (curFunc(env)->arFuncPtr()) return false;

    auto numRefCounted = int{0};
    for (auto i = uint32_t{0}; i < localCount; ++i) {
      if (env.irb->local(i, DataTypeGeneric).type.maybe(TCounted)) {
        ++numRefCounted;
      }
    }
    return numRefCounted <= Cfg::HHIR::InliningMaxReturnDecRefs;
  }();

  if (shouldFreeInline) {
    decRefLocalsInline(env);
  } else {
    gen(env, GenericRetDecRefs, fp(env));
  }

  decRefThis(env);
}

void normalReturn(IRGS& env, SSATmp* retval, bool suspended) {
  assertx(resumeMode(env) == ResumeMode::None);
  assertx(!isInlining(env));

  // If we're on the eager side of an async function, we have to zero-out the
  // TV aux of the return value, because it might be used as a flag if async
  // eager return was requested.
  auto const aux = [&] {
    if (suspended) return AuxUnion{0};
    if (curFunc(env)->isAsyncFunction()) {
      return AuxUnion{std::numeric_limits<uint32_t>::max()};
    }
    return AuxUnion{0};
  }();

  auto const data = RetCtrlData { offsetToReturnSlot(env), false, aux };
  gen(env, RetCtrl, data, sp(env), fp(env), retval);
}

void asyncFunctionReturn(IRGS& env, SSATmp* retVal, bool suspended) {
  assertx(!isInlining(env));

  if (resumeMode(env) == ResumeMode::None) {
    retSurpriseCheck(env, retVal, []{});

    if (suspended) return normalReturn(env, retVal, true);

    // Return from an eagerly-executed async function: wrap the return value in
    // a StaticWaitHandle object and return that normally, unless async eager
    // return was requested.
    auto const wrapped = cond(
      env,
      [&] (Block* taken) {
        auto flags = gen(env, LdARFlags, fp(env));
        auto test = gen(
          env, AndInt, flags,
          cns(env, static_cast<int32_t>(1 << ActRec::AsyncEagerRet)));
        gen(env, JmpNZero, taken, test);
      },
      [&] {
        return gen(env, CreateSSWH, retVal);
      },
      [&] {
        return retVal;
      });
    normalReturn(env, wrapped, false);
    return;
  }
  assertx(!suspended);

  auto const spAdjust = offsetFromIRSP(env, BCSPRelOffset{-1});

  // When surprise flag is set, the slow path is always used.
  retSurpriseCheck(env, retVal, [&] {
    gen(env, AsyncFuncRetSlow, IRSPRelOffsetData { spAdjust }, sp(env), fp(env),
        retVal);
  });

  // Call stub that will mark this AFWH as finished, unblock parents and
  // possibly take fast path to resume parent. Leave SP pointing to a single
  // uninitialized cell which will be filled by the stub.
  // Always use the slow path if `FastMethodInterceptNoAsyncOpt` is set.
  if (LIKELY(!Cfg::Eval::FastMethodInterceptNoAsyncOpt)) {
    gen(env, AsyncFuncRet, IRSPRelOffsetData { spAdjust }, sp(env), fp(env),
        retVal);
  } else {
    gen(env, AsyncFuncRetSlow, IRSPRelOffsetData { spAdjust }, sp(env), fp(env),
        retVal);
  }
}

void generatorReturn(IRGS& env, SSATmp* retval) {
  assertx(curFunc(env)->isGenerator());
  assertx(!isInlining(env));
  // A generator returns null.
  assertx(retval->type().maybe(TInitNull));

  retSurpriseCheck(env, retval, []{});

  gen(env,
      StContArState,
      GeneratorState { BaseGenerator::State::Done },
      fp(env));

  if (!curFunc(env)->isAsync()) {
    // Clear generator's key.
    auto const oldKey = gen(env, LdContArKey, TInitCell, fp(env));
    gen(env, StContArKey, fp(env), cns(env, TInitNull));
    decRef(env, oldKey, DecRefProfileId::GeneratorReturnOldKey);

    // Clear generator's value.
    auto const oldValue = gen(env, LdContArValue, TInitCell, fp(env));
    gen(env, StContArValue, fp(env), cns(env, TInitNull));
    decRef(env, oldValue, DecRefProfileId::GeneratorReturnOldValue);

    retval = cns(env, TInitNull);
  } else {
    if (resumeMode(env) == ResumeMode::Async) {
      auto const spAdjust = offsetFromIRSP(env, BCSPRelOffset{-1});
      gen(env, AsyncGenRetR, IRSPRelOffsetData { spAdjust }, sp(env), fp(env));
      return;
    }

    retval = gen(env, CreateSSWH, cns(env, TInitNull));
  }

  // Return control to the caller (Gen::next()).
  assertx(resumeMode(env) == ResumeMode::GenIter);
  auto const spAdjust = offsetFromIRSP(env, BCSPRelOffset{-1});
  auto const retData = RetCtrlData { spAdjust, true, AuxUnion{0} };
  gen(env, RetCtrl, retData, sp(env), fp(env), retval);
}

void implRet(IRGS& env, bool suspended) {
  auto const func = curFunc(env);
  assertx(!suspended || func->isAsyncFunction());
  assertx(!suspended || resumeMode(env) == ResumeMode::None);
  assertx(!isInlining(env));

  if (func->isAsyncFunction() && resumeMode(env) != ResumeMode::None) {
    gen(env, AsyncFuncRetPrefetch, fp(env));
  }

  freeLocalsAndThis(env);

  // Pop the return value. Since it will be teleported to its place in memory,
  // we don't care about the type.
  auto const retval = pop(env, DataTypeGeneric);
  updateStackOffsetAndExceptionBoundary(env);

  // Async function has its own surprise check.
  if (func->isAsyncFunction()) {
    return asyncFunctionReturn(env, retval, suspended);
  }

  if (func->isGenerator()) {
    return generatorReturn(env, retval);
  }

  assertx(resumeMode(env) == ResumeMode::None);
  retSurpriseCheck(env, retval, []{});
  return normalReturn(env, retval, false);
}

//////////////////////////////////////////////////////////////////////

}

IRSPRelOffset offsetToReturnSlot(IRGS& env) {
  assertx(resumeMode(env) == ResumeMode::None);
  auto const fpOff = offsetOfFrame(fp(env));
  assertx(fpOff);
  return *fpOff + kArRetOff / int32_t{sizeof(TypedValue)};
}

void emitVerifyReturn(IRGS& env, HPHP::VerifyRetKind kind, int32_t ind) {
  auto const func = curFunc(env);
  if (func->trustReturnType()) {
    assertx(kind == VerifyRetKind::None);
    return;
  }
  verifyRetType(env, TypeConstraint::ReturnId, BCSPRelOffset{ind}, kind);
}

void emitRetC(IRGS& env, HPHP::VerifyRetKind kind) {
  emitVerifyReturn(env, kind, 0);
  if (isInlining(env)) {
    assertx(resumeMode(env) == ResumeMode::None);
    retFromInlined(env);
  } else {
    implRet(env, false);
  }
}

void emitRetM(IRGS& env, uint32_t nvals, HPHP::VerifyRetKind kind) {
  assertx(resumeMode(env) == ResumeMode::None);
  assertx(!curFunc(env)->isResumable());
  assertx(nvals > 1);

  emitVerifyReturn(env, kind, nvals - 1);
  if (isInlining(env)) {
    retFromInlined(env);
    return;
  }

  // Pop the return values. Since they will be teleported to their places in
  // memory, we don't care about their types.
  for (int i = 0; i < nvals - 1; i++) {
    gen(env, StOutValue, IndexData(i), fp(env), pop(env, DataTypeGeneric));
  }

  implRet(env, false);
}

void emitRetCSuspended(IRGS& env) {
  assertx(curFunc(env)->isAsyncFunction());
  assertx(resumeMode(env) == ResumeMode::None);

  if (curFunc(env)->isEagerOnly()) {
    gen(env, Unreachable, ASSERT_REASON);
    return;
  }

  if (isInlining(env)) {
    suspendFromInlined(env, pop(env, DataTypeGeneric));
  } else {
    implRet(env, true);
  }
}

//////////////////////////////////////////////////////////////////////

}
