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
#pragma once

#include "hphp/runtime/ext/generator/ext_generator.h"
#include "hphp/runtime/ext/asio/ext_async-function-wait-handle.h"
#include "hphp/runtime/ext/asio/ext_async-generator.h"
#include "hphp/runtime/ext/std/ext_std_errorfunc.h"
#include "hphp/runtime/vm/act-rec.h"
#include "hphp/runtime/vm/event-hook.h"
#include "hphp/runtime/vm/func.h"
#include "hphp/runtime/vm/reified-generics.h"
#include "hphp/runtime/vm/resumable.h"
#include "hphp/runtime/base/builtin-functions.h"
#include "hphp/runtime/base/execution-context.h"
#include "hphp/runtime/base/object-data.h"
#include "hphp/runtime/base/stats.h"
#include "hphp/runtime/base/tv-refcount.h"
#include "hphp/runtime/base/tv-val.h"

namespace HPHP {

extern RDS_LOCAL_NO_CHECK(uint64_t, rl_num_coeffect_violations);

struct HhbcExtFuncInfo;
struct HhbcExtClassInfo;

constexpr Id kReadonlyReturnId = -1;
constexpr Id kReadonlyThisId = -2;

StringData* concat_is(int64_t v1, StringData* v2);
StringData* concat_si(StringData* v1, int64_t v2);
StringData* concat_ss(StringData* v1, StringData* v2);
StringData* concat_s3(StringData* v1, StringData* v2, StringData* v3);
StringData* concat_s4(StringData* v1, StringData* v2,
                      StringData* v3, StringData* v4);

void print_string(StringData* s);
void print_int(int64_t i);
void print_boolean(bool val);

void raiseWarning(const StringData* sd);
void raiseNotice(uint32_t sampleRate, const StringData* sd);
[[noreturn]] void throwArrayIndexException(const ArrayData *ad, int64_t index);
[[noreturn]] void throwArrayKeyException(const ArrayData *ad, const StringData* key);
std::string formatParamInOutMismatch(const char* fname, uint32_t index,
                                     bool funcByRef);
void checkInOutMismatch(const Func* func, uint32_t numArgs,
                        const uint8_t* inoutArgs);
Optional<uint32_t> readonlyMismatch(const Func* func, uint32_t numArgs,
                                    const uint8_t* readonlyArgs,
                                    const ArrayData* namedArgNames);
void checkReadonlyMismatch(const Func* func, uint32_t numArgs,
                           const uint8_t* readonlyArgs,
                           const ArrayData* namedArgNames);
[[noreturn]] void throwParamInOutMismatch(const Func* func, uint32_t index);
[[noreturn]] void throwReadonlyMismatch(const Func* func, int32_t index);
[[noreturn]] void throwInvalidUnpackArgs();
[[noreturn]] void throwMissingPositionalArgument(const Func* func, int got);
[[noreturn]] void throwUnexpectedNamedArguments(const Func* func);
[[noreturn]] void throwMissingNamedParam(const Func* func, const StringData* paramName);
[[noreturn]] void throwNamedArgumentNameMismatch(const Func* func, const StringData* argName);
[[noreturn]] void throwOrWarnLocalMustBeValueTypeException(const StringData* locName);
[[noreturn]] void throwMustBeEnclosedInReadonlyException(const Class* cls,
                                                         const StringData* propName);
[[noreturn]] void throwMustBeMutableException(const Class* cls,
                                              const StringData* propName);
[[noreturn]] void throwMustBeReadonlyException(const Class* cls,
                                               const StringData* propName);
[[noreturn]] void throwMustBeValueTypeException(const Class* cls,
                                                const StringData* propName);
void raiseTooManyArguments(const Func* func, int got);
void raiseTooManyArgumentsPrologue(const Func* func, ArrayData* unpackArgs);

void raiseCoeffectsCallViolation(const Func* callee,
                                 RuntimeCoeffects provided,
                                 RuntimeCoeffects required);

void raiseCoeffectsFunParamTypeViolation(TypedValue, int32_t);
void raiseCoeffectsFunParamCoeffectRulesViolation(const Func*);

void raiseModuleBoundaryViolation(const Class* ctx,
                                  const Func* callee,
                                  const StringData* callerModule);
void raiseModuleBoundaryViolation(const Class* cls,
                                  const StringData* callerModule,
                                  const Class* callerCls);

void raiseModulePropertyViolation(const Class* cls,
                                  const StringData* prop,
                                  const StringData* callerModule,
                                  bool is_static);

/**
 * We enter this function if a class is loaded from a string and missing
 * AttrDynamicallyReferenced. This attr is set by hackc if the
 * <<__DynamicallyReferenced>> attribute is present and has no arguments.
 * If we pass an int argument to the attribute, we treat it as "soft" missing
 * and go down the slow path; then we look up the user attributes on the
 * resolved Class* at runtime to determine the sample rate for the notice.
 */
void raiseMissingDynamicallyReferenced(const Class* cls);

// False in repo builds whose active deployment has no strict package.
bool mayReportStrictDynamicReference();

// Apply cls's strict-package policy to a load by name in func's bytecode.
void checkStrictPackageDynamicReference(const Class* cls, const Func* func);
// The same for a load by a native, which its first non-builtin caller decides;
// without one, no load is allowed.
void checkStrictPackageDynamicReferenceFromNative(const Class* cls);

inline Iter*
frame_iter(const ActRec* fp, int i) {
  return (Iter*)(uintptr_t(fp)
          - uintptr_t(fp->func()->numLocals() * sizeof(TypedValue))
          - uintptr_t((i+1) * sizeof(Iter)));
}

inline TypedValue*
frame_local(const ActRec* fp, int n) {
  return (TypedValue*)(uintptr_t(fp) - uintptr_t((n+1) * sizeof(TypedValue)));
}

inline Resumable*
frame_resumable(const ActRec* fp) {
  assertx(isResumed(fp));
  return (Resumable*)((char*)fp - Resumable::arOff());
}

inline c_AsyncFunctionWaitHandle*
frame_afwh(const ActRec* fp) {
  assertx(fp->func()->isAsyncFunction());
  auto resumable = frame_resumable(fp);
  auto arOffset = c_AsyncFunctionWaitHandle::arOff();
  auto waitHandle = (c_AsyncFunctionWaitHandle*)((char*)resumable - arOffset);
  assertx(waitHandle->getVMClass() == c_AsyncFunctionWaitHandle::classof());
  return waitHandle;
}

inline Generator*
frame_generator(const ActRec* fp) {
  assertx(fp->func()->isNonAsyncGenerator());
  auto resumable = frame_resumable(fp);
  return (Generator*)((char*)resumable - Generator::resumableOff());
}

inline AsyncGenerator*
frame_async_generator(const ActRec* fp) {
  assertx(fp->func()->isAsyncGenerator());
  auto resumable = frame_resumable(fp);
  return (AsyncGenerator*)((char*)resumable -
    AsyncGenerator::resumableOff());
}

void ALWAYS_INLINE
frame_free_locals_helper_inl(ActRec* fp, int numLocals) {
  assertx(numLocals <= fp->func()->numLocals());
  // Free locals
  for (int i = numLocals - 1; i >= 0; --i) {
    TRACE_MOD(Trace::runtime, 5,
              "RetC: freeing %d'th local of %d\n", i,
              fp->func()->numLocals());
    tvDecRefGen(*frame_local(fp, i));
  }
}

void ALWAYS_INLINE
frame_free_locals_inl_no_hook(ActRec* fp,
                              int numLocals) {
  frame_free_locals_helper_inl(fp, numLocals);
  if (fp->func()->cls() && fp->hasThis()) {
    decRefObj(fp->getThis());
  }
}

void ALWAYS_INLINE
frame_free_locals_inl(ActRec* fp,
                      int numLocals,
                      TypedValue* rv,
                      EventHook::Source sourceType) {
  assertx(numLocals == fp->func()->numLocals());
  frame_free_locals_inl_no_hook(fp, numLocals);
  EventHook::FunctionReturn(fp, *rv, sourceType);
}

void ALWAYS_INLINE
frame_free_locals_no_this_inl(ActRec* fp,
                              int numLocals,
                              TypedValue* rv,
                              EventHook::Source sourceType) {
  assertx(numLocals == fp->func()->numLocals());
  frame_free_locals_helper_inl(fp, numLocals);
  EventHook::FunctionReturn(fp, *rv, sourceType);
}

// Helper for iopFCallBuiltin.
void ALWAYS_INLINE
frame_free_args(TypedValue* args, int count) {
  for (auto i = count; i--; ) tvDecRefGen(*(args - i));
}

}
