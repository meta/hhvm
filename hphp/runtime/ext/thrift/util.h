/*
   +----------------------------------------------------------------------+
   | HipHop for PHP                                                       |
   +----------------------------------------------------------------------+
   | Copyright (c) 2010-present Facebook, Inc. (http://www.facebook.com)  |
   | Copyright (c) 1997-2010 The PHP Group                                |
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

#include "hphp/runtime/base/array-init.h"
#include "hphp/runtime/ext/thrift/transport.h"

namespace HPHP::thrift {

enum TError {
  ERR_UNKNOWN = 0,
  ERR_INVALID_DATA = 1,
  ERR_BAD_VERSION = 4,
  ERR_UNEXPECTED_EXCEPTION = 5
};

enum class TTransportError {
  END_OF_FILE = 4,
};

[[noreturn]] inline void thrift_error(const OptString& what, TError why) {
  throw_object(s_TProtocolException, make_vec_array(what, why));
}

[[noreturn]] inline void thrift_transport_error(const OptString& what, TTransportError why) {
  throw_object(s_TTransportException, make_vec_array(what, static_cast<int>(why)));
}

inline void set_with_intish_key_cast(
    DictInit& arr,
    const Variant& key,
    const Variant& value) {
  if (key.isString()) {
    int64_t intish_key;
    if (key.getStringData()->isStrictlyInteger(intish_key)) {
      arr.set(intish_key, value);
    } else {
      arr.set(key.toString(), value);
    }
  } else if (key.isInteger()) {
    arr.set(key.toInt64(), value);
  } else {
    thrift_error(
        "Unable to deserialize non int/string array keys",
        ERR_INVALID_DATA);
  }
}


inline bool is_value_type_default(int8_t thrift_typeID, const Variant& value) {
  switch(thrift_typeID){
    case T_BOOL:
      return value.toBoolean() == false;
    case T_BYTE:
    case T_I16:
    case T_I32:
    case T_U64:
    case T_I64:
      return value.toInt64() == 0;
    case T_DOUBLE:
    case T_FLOAT:
      return value.toDouble() == 0.0;
    case T_UTF8:
    case T_UTF16:
    case T_STRING:
      return value.toString().empty();
    case T_MAP:
    case T_LIST:
    case T_SET:
      return value.toArray<IntishCast::Cast>().empty();
    default:
      return false;
    }
}

inline bool ttype_is_int(int8_t t) {
  return ((t == T_BYTE) || ((t >= T_I16)  && (t <= T_I64)));
}

inline bool ttypes_are_compatible(int8_t t1, int8_t t2) {
  // Integer types of different widths are considered compatible;
  // otherwise the typeID must match.
  return ((t1 == t2) || (ttype_is_int(t1) && ttype_is_int(t2)));
}

// Whether container elements written as `wire` can be read as the spec's
// element type. As in fbthrift, readers skip elements that can't, leaving the
// container empty. Float and string widths convert, as they did before
// element types were checked.
inline bool elem_ttypes_are_compatible(int8_t wire, int8_t spec) {
  auto const isFloat = [](int8_t t) { return t == T_FLOAT || t == T_DOUBLE; };
  auto const isString = [](int8_t t) {
    return t == T_STRING || t == T_UTF8 || t == T_UTF16;
  };
  return ttypes_are_compatible(wire, spec) ||
    (isFloat(wire) && isFloat(spec)) ||
    (isString(wire) && isString(spec));
}

inline Array initialize_array(const uint32_t size) {
  // Reserve up to 16k entries for perf - but after that use "normal"
  // array expansion so that we ensure the data is actually there before
  // allocating massive arrays.
  return Array::attach(VanillaVec::MakeReserveVec(std::min(16384u, size)));
}

inline void check_container_size(const uint32_t size) {
  if (UNLIKELY(size > std::numeric_limits<int32_t>::max())) {
    raise_warning(
        "%u exceeds array size limit %u",
        size,
        std::numeric_limits<int32_t>::max());
  }
}

class StrictUnionChecker {
public:
  StrictUnionChecker(bool enabled, const OptString& clsName)
      : enabled_{enabled}, clsName_{clsName}, unionFieldFound_{false} {}

  void markFieldFound() {
    if (unionFieldFound_) {
      if (enabled_) {
        thrift_error("Union field already set", ERR_INVALID_DATA);
      } else if (!alreadyRaised_) {
        raise_warning(
            "Thrift union %s has multiple fields set", clsName_.c_str());
        alreadyRaised_ = true;
      }
    }
    unionFieldFound_ = true;
  }
private:
  bool enabled_{false};
  OptString clsName_;
  bool unionFieldFound_{false};
  bool alreadyRaised_{false};
};

}
