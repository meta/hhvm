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

#include <algorithm>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string_view>
#include <thread>
#include <vector>

#include "hphp/compiler/option.h"

#include "hphp/runtime/base/coeffects-config.h"
#include "hphp/runtime/base/configs/unit-cache-generated.h"
#include "hphp/runtime/base/unit-cache.h"
#include "hphp/runtime/vm/unit-emitter.h"

#include "hphp/util/configs/php7.h"
#include "hphp/util/coro.h"
#include "hphp/util/edenfs.h"
#include "hphp/util/extern-worker.h"
#include "hphp/util/hash-map.h"
#include "hphp/util/mutex.h"
#include "hphp/util/optional.h"

#include "hphp/hhbbc/hhbbc.h"

namespace HPHP {
///////////////////////////////////////////////////////////////////////////////

namespace hackc {
  struct FileSymbols;
}

struct UnitIndex;
struct VirtualFileSystemWriter;

struct SymbolRefEdge {
  const StringData* sym;
  const StringData* from;
  const StringData* to;
};

enum class BuildMode {
  symbolRefsOnly,
  packagesOnly,
  packagesAndSymbolRefs
};

inline BuildMode buildMode() {
  if (Cfg::Eval::ActiveDeployment.empty()) {
    return BuildMode::symbolRefsOnly;
  } else if (Option::ForceEnableSymbolRefs) {
    return BuildMode::packagesAndSymbolRefs;
  } else {
    return BuildMode::packagesOnly;
  }
}

inline bool isSymbolRefsEnabled (BuildMode mode) {
  return
    mode == BuildMode::symbolRefsOnly ||
    mode == BuildMode::packagesAndSymbolRefs;
}

inline bool isPackagesEnabled (BuildMode mode) {
  return
    mode == BuildMode::packagesOnly ||
    mode == BuildMode::packagesAndSymbolRefs;
}

enum class EmitPass {
  IncludeDirFiles,
  SymbolRefsOnDemandFiles,
  PackageRulesOnly,
};

enum class FileInBuildReason {
  notIncluded,
  fromIncludeDir,
  fromSymbolRefs,
  fromPackages,
  fromPackagesSoft,
  fromSymbolRefsAndPackages,
  noFilepath,
  unknownFile,
};

struct FileInBuildInfo {
  StringData* m_file;
  FileInBuildReason m_reason;
};

struct Package {
  Package(const std::string& root,
          TicketExecutor& executor,
          extern_worker::Client& client,
          bool coredump);
  ~Package();

  size_t getTotalFiles() const { return m_total.load(); }

  Optional<std::chrono::microseconds> inputsTime() const {
    return m_inputMicros;
  }
  Optional<std::chrono::microseconds> ondemandTime() const {
    return m_ondemandMicros;
  }
  Optional<std::chrono::microseconds> filteredPackageTime() const {
    return m_filteredPackageMicros;
  }

  void addSourceFile(const std::string& fileName);
  void addInputList(const std::string& listFileName);
  void addStaticFile(const std::string& fileName);
  void addStaticPattern(const std::string& pattern);
  void addDirectory(const std::string& path);
  void addStaticDirectory(const std::string& path);

  // Write out the entries of the file cache which come purely from the
  // configured inputs (static patterns, --dir sweeps, --cdir and --cfile).
  // None of it depends on anything the compiler produces, so it may run
  // concurrently with parse() and emit(). Only the files emit() discovers are
  // left for finishVirtualFileSystem().
  void writeStaticFilesToVirtualFileSystem(const std::string& path);

  // Add the files discovered by emit() and finalize the file cache. Must run
  // after emit() has completed and after writeStaticFilesToVirtualFileSystem()
  // has been joined; the two share a writer which is not thread-safe.
  void finishVirtualFileSystem();
  void writeIncrementalVirtualFileSystem(
      const std::string& path,
      const std::string& basePath,
      const std::vector<std::string>& changedPaths);

  // Configuration for index & parse workers. This should contain any runtime
  // options which can affect HackC (or the interface to it).
  struct Config {
    Config() = default;

    static Config make(bool coredump) {
      Config c;
      #define C(Config, Name, ...) c.Name = Config;
      CONFIGS_FOR_UNITCACHEFLAGS()
      #undef C
      c.IncludeRoots = RO::IncludeRoots;
      c.coeffects = CoeffectsConfig::exportForParse();
      c.CoreDump = coredump;
      return c;
    }

    void apply() const {
      #define C(Config, Name, ...) Config = Name;
      CONFIGS_FOR_UNITCACHEFLAGS()
      #undef C
      RO::IncludeRoots = IncludeRoots;
      CoeffectsConfig::importForParse(coeffects);
    }

    template <typename SerDe> void serde(SerDe& sd) {
      #define C(_, Name, ...) sd(Name);
      CONFIGS_FOR_UNITCACHEFLAGS()
      #undef C
      sd(IncludeRoots)
        (coeffects)
        (CoreDump)
        ;
    }

    bool CoreDump;

  private:
    #define C(_, Name, Type) Type Name;
    CONFIGS_FOR_UNITCACHEFLAGS()
    #undef C
    decltype(RO::IncludeRoots) IncludeRoots;
    CoeffectsConfig coeffects;
  };

  // Metadata for a parse or index job. Just filenames that we need to
  // resolve when we have the whole source tree available.
  struct FileMeta {
    FileMeta() = default;
    FileMeta(std::string f, Optional<std::string> o)
      : m_filename{std::move(f)}, m_targetPath{std::move(o)} {}

    // The (relative) filename of the file
    std::string m_filename;
    // If the file is a symlink, what its target is
    Optional<std::string> m_targetPath;

    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_filename)
        (m_targetPath);
    }
  };

  struct DeclNames {
    std::vector<const StringData*> types;
    std::vector<const StringData*> funcs;
    std::vector<const StringData*> constants;
    std::vector<const StringData*> modules;

    bool empty() const {
      return types.empty() && funcs.empty() && constants.empty() &&
        modules.empty();
    }

    template <typename SerDe> void serde(SerDe& sd) {
      sd(types)
        (funcs)
        (constants)
        (modules);
    }
  };

  // Metadata obtained during parsing. Includes SymbolRefs used to
  // drive on-demand parsing as well as toplevel decl names (from UEs)
  // for use later by HHBBC's whole-program Index.
  struct ParseMeta {
    // Unresolved symbols needed by the Unit at runtime but not before
    // bytecode generation. Used to find new files for parse on-demand.
    SymbolRefs m_symbol_refs;

    // If not empty, parsing resulted in an ICE and configuration
    // indicated that this should be fatal.
    std::string m_abort;

    // List of symbol names extracted from UnitEmitters.
    struct Definitions {
      std::vector<const StringData*> m_classes;
      std::vector<const StringData*> m_enums;
      std::vector<const StringData*> m_funcs;
      std::vector<const StringData*> m_methCallers;
      std::vector<const StringData*> m_typeAliases;
      std::vector<const StringData*> m_constants;
      std::vector<const StringData*> m_modules;

      template <typename SerDe> void serde(SerDe& sd) {
        sd(m_classes)
          (m_enums)
          (m_funcs)
          (m_methCallers)
          (m_typeAliases)
          (m_constants)
          (m_modules);
      }
    };
    Definitions m_definitions;

    // File path copied from UnitEmitter::m_filepath
    const StringData* m_filepath{nullptr};

    // Package override copied from UnitEmitter file attributes
    const StringData* m_packageOverride{nullptr};

    // Name of the module that this unit belongs to
    const StringData* m_module_use{nullptr};

    // If not empty, why the file's symbols don't go in the UnitIndex.
    // Symlinks (whose units only wrap their target's entrypoint) and hhas
    // files aren't indexed, nor are files which neither the compiler nor
    // the decl parser could parse.
    std::string m_indexError;

    // If the file failed to compile, the symbols the decl parser found in
    // it. The unit defines nothing, but references to these symbols
    // should still pull the file into the build. Few files fail, so this
    // is a pointer rather than an Optional, which would make every
    // ParseMeta 96 bytes bigger.
    std::unique_ptr<DeclNames> m_declNames;

    // The symbols to add to the UnitIndex for this file.
    DeclNames indexedSymbols() const;

    template <typename SerDe> void serde(SerDe& sd) {
      sd(m_symbol_refs)
        (m_abort)
        (m_definitions)
        (m_filepath)
        (m_packageOverride)
        (m_module_use)
        (m_indexError)
        (m_declNames)
        ;
    }
  };

  using UEVec = std::vector<std::unique_ptr<UnitEmitter>>;
  using FileMetaVec = std::vector<FileMeta>;
  using ParseMetaVec = std::vector<ParseMeta>;
  using FileData = std::tuple<extern_worker::Ref<std::string>,
                              extern_worker::Ref<RepoOptionsFlags>>;

  using ParseCallback = std::function<folly::coro::movable_task<void>(
    const extern_worker::Ref<Config>&,
    extern_worker::Ref<FileMetaVec>,
    std::vector<FileData>,
    extern_worker::Client::ExecMetadata
  )>;

  folly::coro::movable_task<bool> parse(const ParseCallback&);

  // A file to be parsed in this process rather than by an extern-worker
  // job.
  struct LocalFile {
    FileMeta m_meta;
    std::string m_fullPath;
    // Owned by the RepoOptions cache.
    const RepoOptionsFlags* m_repoOptions;
    // The file's contents, if they've already been read.
    Optional<std::string> m_content;
  };
  using LocalFiles = std::vector<LocalFile>;
  using LocalParseCallback = std::function<void(LocalFiles)>;

  // Like parse(), but parses in this process: the executor's threads take
  // the groups in turn and hand each group's files to the callback (which
  // compiles them with parseFile()). The callback runs on the executor's
  // threads, so it mustn't wait for other work on the executor.
  bool parseLocally(const LocalParseCallback&);

  // Whether path is in any of the directories dirs. All are relative to
  // the package root, as given to and found by the Package.
  template <typename Dirs>
  static bool inAnyDirectory(std::string_view path, const Dirs& dirs) {
    return std::any_of(
      dirs.begin(), dirs.end(),
      [&] (const auto& dir) { return inDirectory(path, dir); }
    );
  }

  // These are meant to be called from extern-worker Jobs to perform
  // the actual parsing.
  static void parseInit(const Config&, FileMetaVec);
  static ParseMetaVec parseFini();
  static UnitEmitterSerdeWrapper parseRun(const std::string&,
                                          const RepoOptionsFlags&);

  struct ParseResult {
    std::unique_ptr<UnitEmitter> m_ue;
    ParseMeta m_meta;
  };
  // Compile a file. This does the work of parseRun() without the
  // extern-worker job state, so it can be called from any thread which
  // can compile.
  static ParseResult parseFile(const FileMeta&, const std::string& content,
                               const RepoOptionsFlags&);

  using LocalCallback = std::function<folly::coro::movable_task<void>(UEVec)>;
  using ParseMetaItemsToSkipSet = hphp_fast_set<size_t>;
  struct EmitCallBackResult {
    ParseMetaVec parseMetas;
    std::vector<FileInBuildReason> reasons;
    ParseMetaItemsToSkipSet itemsToSkip;
  };
  using EmitCallback = std::function<
    folly::coro::movable_task<EmitCallBackResult>(const std::vector<std::filesystem::path>&, EmitPass)
  >;
  // Emit the files making up the build: the package's input files, and
  // the files they reference or package rules include. parsedFiles holds
  // the paths of every file parse() parsed, which emit() selects these
  // from rather than walking the directories again.
  folly::coro::movable_task<bool> emit(const UnitIndex&,
                               const std::vector<const StringData*>&
                                 parsedFiles,
                               const EmitCallback&,
                               const LocalCallback&,
                               const std::filesystem::path&,
                               const std::filesystem::path&,
                               bool);

private:
  static bool inDirectory(std::string_view path, std::string_view dir);

  struct FileAndSize {
    std::filesystem::path m_path;
    size_t size;
  };
  using FileAndSizeVec = std::vector<FileAndSize>;

  struct Group {
    std::vector<std::filesystem::path> m_files;
    size_t m_size{0};
    // The files were found by an EdenFS glob.
    bool m_eden{false};
  };

  using Groups = std::vector<Group>;

  struct GroupResult {
    Groups m_grouped;
    FileAndSizeVec m_ungrouped;
  };

  struct OndemandInfo {
    FileAndSizeVec m_files;
    std::vector<SymbolRefEdge> m_edges;
  };

  struct EmitInfo {
    OndemandInfo m_ondemand;
    std::vector<FileInBuildInfo> m_files_in_build;
  };

  // Returns true if the canonical path was not already seen.
  bool markFileSeen(const std::string& path);

  // Partition all files specified for this package into groups.
  // If filterFiles/Dirs==true, ignore excluded files and/or directories
  // according to options.
  folly::coro::movable_task<Groups> groupAll(std::set<std::string>& directoires,
      bool filterFiles, bool filterDirs, bool failHard = true);
  folly::coro::movable_task<GroupResult> groupDirectories(std::string,
      bool filterFiles, bool filterDirs, bool failHard = true);
  void groupFiles(Groups&, FileAndSizeVec);
  bool openEdenMount();
  std::vector<std::string> globPatterns(std::string_view base,
                                        std::string_view glob) const;
  std::vector<edenfs::Mount::GlobEntry> globInputs(
    const std::vector<std::string>& dirs);
  Optional<Groups> globInputGroups();
  void groupListedFiles(Groups&);
  folly::coro::movable_task<Groups> groupParsedFiles(
    const std::vector<const StringData*>&,
    const std::set<std::string>& dirs,
    bool filterDirs);

  folly::coro::movable_task<void> prepareInputs(Group,
    std::vector<std::filesystem::path>& paths,
    std::vector<FileMeta>& metas,
    std::vector<folly::coro::movable_task<extern_worker::Ref<RepoOptionsFlags>>>& options
  );

  folly::coro::movable_task<void> parseAll(const ParseCallback&);
  folly::coro::movable_task<void> parseGroups(Groups, const ParseCallback&);
  folly::coro::movable_task<void> parseGroup(Group, const ParseCallback&);
  void parseGroupLocally(Group, const LocalParseCallback&);
  void readFromEden(LocalFiles&);

  void logBuildInfo(std::vector<SymbolRefEdge>&, std::vector<FileInBuildInfo>&,
                    const Package::EmitInfo&, bool, bool);
  folly::coro::movable_task<void> emitAll(const EmitCallback&, const UnitIndex&,
                                  const std::vector<const StringData*>&,
                                  const std::filesystem::path&,
                                  const std::filesystem::path&,
                                  bool);


  folly::coro::movable_task<EmitInfo>
  emitGroups(Groups, const EmitCallback&, const UnitIndex&, const EmitPass, bool);
  folly::coro::movable_task<EmitInfo>
  emitGroup(Group, const EmitCallback&, const UnitIndex&, const EmitPass, bool);

  void resolveOnDemand(OndemandInfo&, const StringData* fromFile,
      const SymbolRefs&, const UnitIndex&, bool report = false);

  std::string m_root;

  folly_concurrent_hash_map_simd<std::string, bool> m_seenFiles;

  std::atomic<bool> m_failed;

  std::atomic<size_t> m_total;
  Optional<std::chrono::microseconds> m_inputMicros;
  Optional<std::chrono::microseconds> m_ondemandMicros;
  Optional<std::chrono::microseconds> m_filteredPackageMicros;

  folly_concurrent_hash_map_simd<std::string, bool> m_filesToParse;
  std::set<std::string> m_directories;
  std::set<std::string> m_staticPatterns;
  std::set<std::string> m_staticDirectories;
  hphp_fast_set<std::string> m_extraStaticFiles;
  folly_concurrent_hash_map_simd<
    std::string, std::string
  > m_discoveredStaticFiles;
  std::unique_ptr<VirtualFileSystemWriter> m_vfsWriter;

  // Set if the root is in an EdenFS mount and an option asks to use
  // EdenFS's Thrift API. m_edenPrefix is the root relative to the
  // mount root (empty, or ending with a slash).
  std::unique_ptr<edenfs::Mount> m_eden;
  std::string m_edenPrefix;
  // Symlinks found by the EdenFS glob.
  hphp_fast_set<std::string> m_edenSymlinks;
  // How many reads through EdenFS failed, and how many files were read
  // from disk instead as a result.
  std::atomic<size_t> m_edenReadWarnings{0};
  std::atomic<size_t> m_edenReadFallbacks{0};

  TicketExecutor& m_executor;
  extern_worker::Client& m_client;
  CoroAsyncValue<extern_worker::Ref<Config>> m_config;

  // Content-store for options: Map<hash(options), options>
  extern_worker::RefCache<SHA1, RepoOptionsFlags> m_repoOptions;
};

// Maps each symbol to the relative path of the source file defining it.
struct UnitIndex final {
  using Path = std::shared_ptr<const std::string>;

  using TMap = folly_concurrent_hash_map_simd<
    const StringData*, Path,
    string_data_hash,
    string_data_tsame
  >;
  using FMap = folly_concurrent_hash_map_simd<
    const StringData*, Path,
    string_data_hash,
    string_data_fsame
  >;
  using Map = folly_concurrent_hash_map_simd<const StringData*, Path>;

  TMap types;
  FMap funcs;
  Map constants;
  Map modules;
};

// Given the result of running `hackc::parse_symbols()`, create a
// `Package::DeclNames` containing the toplevel symbol names.
Package::DeclNames summary_of_symbols(const hackc::FileSymbols&);

///////////////////////////////////////////////////////////////////////////////
}
