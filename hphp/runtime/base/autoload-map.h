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

#include <filesystem>
#include <string_view>
#include <utility>
#include <vector>

#include "hphp/runtime/base/type-string.h"

#include "hphp/util/assertions.h"

namespace folly {
  struct dynamic;
}

namespace HPHP {

struct Variant;
struct RepoUnitInfo;

struct AutoloadMap {
  /**
   * Keep enum values in sync with `HH\Facts\SymbolKind` in `ext_facts.php`
   */
  enum class KindOf : int {
    Type = 1,
    Function = 2,
    Constant = 3,
    Module = 4,
    TypeAlias = 5,
    TypeOrTypeAlias = 6,
  };

  struct FileResult {
    OptString m_path;
    const RepoUnitInfo* m_info;

    FileResult(OptString path, const RepoUnitInfo* info)
      : m_path(path), m_info(info) {}
    explicit FileResult(OptString path): m_path(path), m_info(nullptr) {}

    FileResult& operator=(OptString path) {
      m_path = path;
      m_info = nullptr;
      return *this;
    }
  };

  AutoloadMap() = default;
  AutoloadMap(const AutoloadMap&) = default;
  AutoloadMap(AutoloadMap&&) noexcept = default;
  AutoloadMap& operator=(const AutoloadMap&) = default;
  AutoloadMap& operator=(AutoloadMap&&) = default;
  virtual ~AutoloadMap() = default;

  /**
   * Block until the AutoloadMap is up-to-date.
   *
   * May throw an exception if updating failed.
   */
  virtual void ensureUpdated() = 0;

  /**
   * Check the integrity of facts data
   * This can mean duplicate Symbols pointing to the same file path
   *
   * Will throw a UnexpectedValueException is facts data is not seen as valid.
   */
  virtual void validate(const std::set<std::string>& types_to_ignore) = 0;

  /**
   * Given a symbol and the kind we're looking for, return the absolute path
   * of the file defining that symbol.
   *
   * Return None if the file is defined in zero or more than one place.
   *
   * In general this is only safe to call on request threads because the
   * resulting string (absolute path) may be allocated on the request heap.
   */
  Optional<FileResult> getFile(KindOf kind, const OptString& symbol) {
    switch (kind) {
      case AutoloadMap::KindOf::TypeOrTypeAlias: return getTypeOrTypeAliasFile(symbol);
      case AutoloadMap::KindOf::Type: return getTypeFile(symbol);
      case AutoloadMap::KindOf::Function: return getFunctionFile(symbol);
      case AutoloadMap::KindOf::Constant: return getConstantFile(symbol);
      case AutoloadMap::KindOf::TypeAlias: return getTypeAliasFile(symbol);
      case AutoloadMap::KindOf::Module: return getModuleFile(symbol);
    }
    not_reached();
  }

  /**
   * This overload takes std::string_view and returns std::filesystem::path
   * to avoid request heap allocation.
   */
  Optional<std::filesystem::path> getFile(KindOf kind, std::string_view symbol) {
    switch (kind) {
      case AutoloadMap::KindOf::TypeOrTypeAlias: return getTypeOrTypeAliasFile(symbol);
      case AutoloadMap::KindOf::Type: return getTypeFile(symbol);
      case AutoloadMap::KindOf::Function: return getFunctionFile(symbol);
      case AutoloadMap::KindOf::Constant: return getConstantFile(symbol);
      case AutoloadMap::KindOf::TypeAlias: return getTypeAliasFile(symbol);
      case AutoloadMap::KindOf::Module: return getModuleFile(symbol);
    }
    not_reached();
  }

  /**
   * Map symbols to files
   */
  virtual Optional<FileResult> getTypeOrTypeAliasFile(const OptString& typeName) = 0;
  virtual Optional<FileResult> getTypeOrTypeAliasFileRelative(const OptString& typeName) = 0;
  virtual Optional<FileResult> getTypeFile(const OptString& typeName) = 0;
  virtual Optional<FileResult> getTypeFileRelative(const OptString& typeName) = 0;
  virtual Optional<FileResult> getFunctionFile(const OptString& functionName) = 0;
  virtual Optional<FileResult> getFunctionFileRelative(const OptString& functionName) = 0;
  virtual Optional<FileResult> getConstantFile(const OptString& constantName) = 0;
  virtual Optional<FileResult> getConstantFileRelative(const OptString& constantName) = 0;
  virtual Optional<FileResult> getTypeAliasFile(const OptString& aliasName) = 0;
  virtual Optional<FileResult> getTypeAliasFileRelative(const OptString& aliasName) = 0;
  virtual Optional<FileResult> getModuleFile(const OptString& moduleName) = 0;
  virtual Optional<FileResult> getModuleFileRelative(const OptString& moduleName) = 0;

  virtual Optional<std::filesystem::path> getTypeOrTypeAliasFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getTypeOrTypeAliasFileRelative(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getTypeFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getTypeFileRelative(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getFunctionFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getFunctionFileRelative(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getConstantFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getConstantFileRelative(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getTypeAliasFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getTypeAliasFileRelative(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getModuleFile(std::string_view name) = 0;
  virtual Optional<std::filesystem::path> getModuleFileRelative(std::string_view name) = 0;

  /**
   * Map path to symbols
   */
  virtual Array getFileTypes(const OptString& path) = 0;
  virtual Array getFileFunctions(const OptString& path) = 0;
  virtual Array getFileConstants(const OptString& path) = 0;
  virtual Array getFileTypeAliases(const OptString& path) = 0;
  virtual Array getFileModules(const OptString& path) = 0;

  /**
   * Implementation specific APIs.
   * Non symbol related mapping.
   */
  virtual Optional<std::string> getSha1(const OptString& path) = 0;
};

/**
 * An AutoloadMap which can also return data not directly related to
 * autoloading.
 */
struct FactsStore : public AutoloadMap {

  FactsStore() = default;
  FactsStore(const FactsStore&) = default;
  FactsStore(FactsStore&&) = default;
  FactsStore& operator=(const FactsStore&) = default;
  FactsStore& operator=(FactsStore&&) noexcept = default;
  virtual ~FactsStore() override = default;

  /**
   * Unsubscribe from any watchers, and finish any updates.
   *
   * Once you call this function, no new requests can use this FactsStore.
   * Calls to `ensureUpdated()` will throw exceptions.
   */
  virtual void close() = 0;

  /**
   * Return the correctly-capitalized name of `type`.
   *
   * Return `null` if `type` is not defined, or if it is defined in more than
   * one file.
   */
  virtual OptString getTypeName(const OptString& type) = 0;

  /**
   * Return whether the given type is a class, enum, interface, or trait.
   *
   * Return `null` if given none of the above.
   */
  virtual Variant getKind(const OptString& type) = 0;

  /**
   * Return true iff the type cannot be constructed.
   */
  virtual bool isTypeAbstract(const OptString& type) = 0;

  /**
   * Return true iff no other type can inherit from this type.
   */
  virtual bool isTypeFinal(const OptString& type) = 0;

  /**
   * Return all types in the repo which the given type extends.
   */
  virtual Array getBaseTypes(
      const OptString& derivedType, const Variant& filters) = 0;

  /**
   * Return all types in the repo which extend the given type.
   */
  virtual Array getDerivedTypes(
      const OptString& baseType, const Variant& filters) = 0;

  /**
   * Return all types in the repo which transitively 
   * extend the given type.
   */
  virtual Array getTransitiveDerivedTypes(
      const OptString& baseType, const Variant& filters, bool includeInterfaceRequireExtends) = 0;

  /**
   * Return all types decorated with the given attribute.
   */
  virtual Array getTypesWithAttribute(const OptString& attr) = 0;

  /**
   * Return all type aliases decorated with the given attribute.
   */
  virtual Array getTypeAliasesWithAttribute(const OptString& attr) = 0;

  /**
   * Return all methods decorated with the given attribute.
   */
  virtual Array getMethodsWithAttribute(const OptString& attr) = 0;

  /**
   * Return all functions decorated with the given indexed attribute.
   */
  virtual Array getFunctionsWithAttribute(const OptString& attr) = 0;

  /**
   * Return the methods of a given type that have any indexed attribute,
   * mapped to their attribute names.
   */
  virtual Array getTypeMethodAttributes(const OptString& type) = 0;

  /**
   * Return all files decorated with the given attribute.
   */
  virtual Array getFilesWithAttribute(const OptString& attr) = 0;

  /**
   * Return all files decorated with the given attribute and
   * the given value passed into that attribute.
   */
  virtual Array getFilesWithAttributeAndAnyValue(
      const OptString& attr, const folly::dynamic& value) = 0;


  /**
   * Return all files decorated with the given attribute including
   * the attribute value for that attribute.  If there is more than
   * one attr value for that attribute, the file will appear in the returned
   * list more than once.
   */
  virtual Array getFilesAndAttrValsWithAttribute(const OptString& attr) = 0;

  /**
   * Return all attributes decorating the given type.
   */
  virtual Array getTypeAttributes(const OptString& type) = 0;

  /**
   * Return all attributes decorating the given type alias.
   */
  virtual Array getTypeAliasAttributes(const OptString& typeAlias) = 0;

  /**
   * Return all attributes decorating the given method.
   */
  virtual Array getMethodAttributes(const OptString& type, const OptString& method) = 0;

  /**
   * Return all indexed attributes decorating the given function.
   */
  virtual Array getFunctionAttributes(const OptString& function) = 0;

  /**
   * Return all attributes decorating the given file.
   */
  virtual Array getFileAttributes(const OptString& file) = 0;

  /**
   * Return the arguments associated with the given type and attribute, as a
   * vec.
   *
   * If the given type does not have the given attribute, return an empty vec.
   */
  virtual Array getTypeAttrArgs(const OptString& type, const OptString& attr) = 0;

  /**
   * Return the arguments associated with the given type alias and attribute,
   * as a vec.
   *
   * If the given type alias does not have the given attribute, return an
   * empty vec.
   */
  virtual Array getTypeAliasAttrArgs(const OptString& type, const OptString& attr) = 0;

  /**
   * Return the arguments associated with the given method and attribute, as a
   * vec.
   *
   * If the given method does not have the given attribute, return an empty vec.
   */
  virtual Array getMethodAttrArgs(
      const OptString& type, const OptString& method, const OptString& attr) = 0;

  /**
   * Return the arguments associated with the given function attribute.
   */
  virtual Array getFunctionAttrArgs(
      const OptString& function, const OptString& attr) = 0;

  /**
   * Return the arguments associated with the given file and attribute, as a
   * vec.
   *
   * If the given file does not have the given attribute, return an empty vec.
   */
  virtual Array getFileAttrArgs(const OptString& file, const OptString& attr) = 0;

  /**
   * Returns the module the given file is a member of, if any.
   */
  virtual Optional<OptString> getFileModuleMembership(const OptString& path) = 0;

  /**
   * Returns all modules defined in the repo.
   */
  virtual Array getAllModules() = 0;

  /**
   * Returns the package that the file is a member of, or empty string if the file is not known.
   */
  virtual Optional<OptString> getFilePackageMembership(const OptString& path) = 0;
};

} // namespace HPHP
