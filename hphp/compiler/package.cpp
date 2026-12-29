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

#include "hphp/compiler/package.h"

#include <atomic>
#include <exception>
#include <filesystem>
#include <memory>
#include <set>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <sys/types.h>
#include <latch>
#include <utility>
#include <vector>

#include <folly/String.h>
#include <fmt/core.h>
#include <folly/portability/Dirent.h>
#include <folly/portability/Unistd.h>
#include <rust/cxx.h>

#include "hphp/compiler/option.h"
#include "hphp/hack/src/hackc/ffi_bridge/compiler_ffi.rs.h"
#include "hphp/hhvm/process-init.h"
#include "hphp/runtime/base/file-util-defs.h"
#include "hphp/runtime/base/file-util.h"
#include "hphp/runtime/base/program-functions.h"
#include "hphp/runtime/base/static-string-table.h"
#include "hphp/runtime/vm/as.h"
#include "hphp/runtime/vm/constant.h"
#include "hphp/runtime/vm/func-emitter.h"
#include "hphp/runtime/vm/preclass-emitter.h"
#include "hphp/runtime/vm/type-alias-emitter.h"
#include "hphp/runtime/vm/unit-emitter.h"
#include "hphp/runtime/vm/unit-parser.h"
#include "hphp/util/configs/eval.h"
#include "hphp/util/edenfs.h"
#include "hphp/util/exception.h"
#include "hphp/util/extern-worker.h"
#include "hphp/util/hash.h"
#include "hphp/util/jemalloc-util.h"
#include "hphp/util/logger.h"
#include "hphp/util/multiglob.h"
#include "hphp/util/timer.h"
#include "hphp/util/virtual-file-system.h"
#include "hphp/zend/zend-string.h"

using namespace HPHP;
using namespace extern_worker;

namespace coro = folly::coro;

///////////////////////////////////////////////////////////////////////////////

const StaticString s_EntryPoint("__EntryPoint");

///////////////////////////////////////////////////////////////////////////////

Package::Package(const std::string& root,
                 TicketExecutor& executor,
                 extern_worker::Client& client,
                 bool coredump)
  : m_root{root}
  , m_failed{false}
  , m_total{0}
  , m_executor{executor}
  , m_client{client}
  , m_config{
      [this, coredump] { return m_client.store(Config::make(coredump)); },
      m_executor.sticky()
    }
  , m_repoOptions{client}
{
}

// Out-of-line so that m_vfsWriter's deleter sees a complete
// VirtualFileSystemWriter.
Package::~Package() {
}

void Package::addInputList(const std::string& listFileName) {
  assert(!listFileName.empty());
  auto const f = fopen(listFileName.c_str(), "r");
  if (f == nullptr) {
    throw Exception("Unable to open %s: %s", listFileName.c_str(),
                    folly::errnoStr(errno).c_str());
  }
  char fileName[PATH_MAX];
  while (fgets(fileName, sizeof(fileName), f)) {
    int len = strlen(fileName);
    if (fileName[len - 1] == '\n') fileName[len - 1] = '\0';
    len = strlen(fileName);
    if (len) {
      if (FileUtil::isDirSeparator(fileName[len - 1])) {
        addDirectory(fileName);
      } else {
        addSourceFile(fileName);
      }
    }
  }
  fclose(f);
}

void Package::addStaticFile(const std::string& fileName) {
  assert(!fileName.empty());
  m_extraStaticFiles.insert(fileName);
}

void Package::addStaticDirectory(const std::string& path) {
  m_staticDirectories.insert(path);
}

void Package::addStaticPattern(const std::string& pattern) {
  assert(!pattern.empty());
  m_staticPatterns.insert(pattern);
}

void Package::addDirectory(const std::string& path) {
  m_directories.emplace(path);
}

void Package::addSourceFile(const std::string& fileName) {
  if (fileName.empty()) return;
  auto canonFileName =
    FileUtil::canonicalize(OptString(fileName)).toCppString();
  m_filesToParse.emplace(std::move(canonFileName), true);
}

namespace {

std::string_view normalizedDirectory(std::string_view path) {
  while (!path.empty() && FileUtil::isDirSeparator(path.front())) {
    path.remove_prefix(1);
  }
  while (!path.empty() && FileUtil::isDirSeparator(path.back())) {
    path.remove_suffix(1);
  }
  return path;
}

bool isIgnoredScannedPath(std::string_view path) {
  for (size_t start = 0;;) {
    auto const end = path.find('/', start);
    auto const component = path.substr(start, end - start);
    if (component.empty() || component.front() == '.') return true;
    if (end == std::string_view::npos) {
      return component == "tags" ||
        component.ends_with('~') ||
        component.ends_with('#');
    }
    start = end + 1;
  }
}

bool isScannedStaticFile(
    std::string_view path,
    const std::set<std::string>& directories,
    const hphp_fast_string_set* excludedDirectories = nullptr) {
  if (FileUtil::isPHPSource(path)) return false;

  for (auto const& directory : directories) {
    auto const normalized = normalizedDirectory(directory);
    std::string_view relative;
    if (normalized.empty()) {
      relative = path;
    } else if (path.starts_with(normalized) &&
               path.size() > normalized.size() &&
               FileUtil::isDirSeparator(path[normalized.size()])) {
      relative = path.substr(normalized.size() + 1);
    } else {
      continue;
    }
    if (isIgnoredScannedPath(relative)) continue;

    if (excludedDirectories) {
      auto const minimumPrefix = normalized.empty() ? 0 : normalized.size() + 1;
      auto excluded = false;
      for (auto slash = path.find('/'); slash != std::string_view::npos;
           slash = path.find('/', slash + 1)) {
        if (slash + 1 >= minimumPrefix &&
            excludedDirectories->contains(
              std::string{path.substr(0, slash + 1)})) {
          excluded = true;
          break;
        }
      }
      if (excluded) continue;
    }
    return true;
  }
  return false;
}

}

void Package::writeStaticFilesToVirtualFileSystem(const std::string& path) {
  assertx(!m_vfsWriter);
  m_vfsWriter = std::make_unique<VirtualFileSystemWriter>(path);
  auto& writer = *m_vfsWriter;

  if (!m_staticPatterns.empty()) {
    auto root = std::filesystem::path(m_root);
    auto files = MultiGlob::matches(m_staticPatterns, root);
    for (auto& file : files) {
      auto const rpath = std::filesystem::relative(file, root);
      if (writer.addFile(rpath.c_str(), file.c_str())) {
        Logger::Verbose("saving %s", file.c_str());
      }
    }
  } else {
    for (auto const& dir : m_directories) {
      std::vector<std::string> files;
      FileUtil::find(files, m_root, dir, /* php */ false, /* failHard */ true,
                    &Option::PackageExcludeStaticDirs,
                    &Option::PackageExcludeStaticFiles);
      Option::FilterFiles(files, Option::PackageExcludeStaticPatterns);
      for (auto& file : files) {
        auto const rpath = file.substr(m_root.size());
        if (writer.addFile(rpath.c_str(), file.c_str())) {
          Logger::Verbose("saving %s", file.c_str());
        }
      }
    }

    for (auto const& dir : m_staticDirectories) {
      std::vector<std::string> files;
      FileUtil::find(files, m_root, dir, /* php */ false, /* failHard */ true);
      for (auto& file : files) {
        auto const rpath = file.substr(m_root.size());
        if (writer.addFile(rpath.c_str(), file.c_str())) {
          Logger::Verbose("saving %s", file.c_str());
        }
      }
    }

    for (auto const& file : m_extraStaticFiles) {
      auto const fullpath = m_root + file;
      if (writer.addFile(file.c_str(), fullpath.c_str())) {
        Logger::Verbose("saving %s", fullpath.c_str());
      }
    }
  }
}

void Package::finishVirtualFileSystem() {
  assertx(m_vfsWriter);
  auto& writer = *m_vfsWriter;

  for (auto const& pair : m_discoveredStaticFiles) {
    auto const file = pair.first.c_str();
    const char *fullpath = pair.second.c_str();
    if (fullpath[0]) {
      if (writer.addFile(file, fullpath)) {
        Logger::Verbose("saving %s", fullpath);
      }
    } else {
      if (writer.addFileWithoutContent(file)) {
        Logger::Verbose("saving %s", file);
      }
    }
  }
  writer.finish();
  m_vfsWriter.reset();
}

void Package::writeIncrementalVirtualFileSystem(
    const std::string& path,
    const std::string& basePath,
    const std::vector<std::string>& changedPaths) {
  VirtualFileSystemWriter writer{path, basePath, changedPaths};

  auto const addCurrentFile = [&](const std::string& relativePath,
                                  const std::string& fullPath) {
    if (writer.contains(relativePath)) return;

    if (!std::filesystem::is_regular_file(fullPath)) return;
    if (!writer.addFile(relativePath, fullPath)) {
      throw std::runtime_error(fmt::format(
        "Unable to read {} while building an incremental file cache",
        fullPath
      ));
    }
    Logger::Verbose("saving %s", fullPath.c_str());
  };

  auto const isConfiguredStatic = [&](const std::string& path,
                                      const std::string& fullPath) {
    if (m_extraStaticFiles.contains(path)) return true;
    if (isScannedStaticFile(path, m_staticDirectories)) return true;
    if (!isScannedStaticFile(
          path, m_directories, &Option::PackageExcludeStaticDirs)) {
      return false;
    }
    return !Option::PackageExcludeStaticFiles.contains(path) &&
      !Option::IsFileExcluded(
        fullPath,
        Option::PackageExcludeStaticPatterns
      );
  };

  for (auto const& path : changedPaths) {
    auto const fullPath = m_root + path;
    if (isConfiguredStatic(path, fullPath)) {
      addCurrentFile(path, fullPath);
    }
  }

  for (auto const& [path, fullPath] : m_discoveredStaticFiles) {
    if (fullPath.empty()) {
      writer.addFileWithoutContent(path);
    } else {
      addCurrentFile(path, fullPath);
    }
  }

  writer.finish();
}

///////////////////////////////////////////////////////////////////////////////

namespace {

///////////////////////////////////////////////////////////////////////////////

std::unique_ptr<UnitEmitter>
createSymlinkWrapper(const std::string& fileName,
                     const std::string& targetPath,
                     std::unique_ptr<UnitEmitter> origUE,
                     const UnitEmitterAttributes& attributes) {
  auto found = false;

  std::ostringstream ss;
  for (auto const& fe : origUE->fevec()) {
    auto const& attrs = fe->userAttributes;
    if (attrs.find(s_EntryPoint.get()) != attrs.end()) {
      found = true;
      std::string escapedName;
      folly::cEscape(fe->name->toCppString(), escapedName);
      ss << ".function [persistent "
        "\"__EntryPoint\"(\"\"\"y:0:{}\"\"\")] (4,7) \"\" <N> "
        "entrypoint$symlink$" << string_sha1(fileName) << "() {\n"
         << "  String \"" << targetPath << "\"\n"
         << "  ReqOnce\n"
         << "  PopC\n"
         << "  NullUninit\n"
         << "  NullUninit\n"
         << "  FCallFuncD <> 0 1 \"\" \"\" $ - \"\" \"" << escapedName << "\"\n"
         << "  PopC\n"
         << "  Null\n"
         << "  RetC None\n"
         << "}\n\n";
      break;
    }
  }
  if (!found) return nullptr;

  auto const content = ss.str();
  return assemble_string(
    content,
    fileName.c_str(),
    SHA1{string_sha1(content)},
    nullptr,
    attributes,
    false
  );
}

///////////////////////////////////////////////////////////////////////////////

Package::FileMetaVec s_fileMetas;
Package::ParseMetaVec s_parseMetas;

size_t s_fileMetasIdx{0};

// Construct parse metadata for the given unit-emitter
Package::ParseResult output(
  std::unique_ptr<UnitEmitter> ue,
  const StringData* filepath
) {
  Package::ParseMeta meta;
  if (!ue) {
    meta.m_filepath = filepath;
    return {nullptr, std::move(meta)};
  }

  meta.m_symbol_refs = std::move(ue->m_symbol_refs);
  meta.m_filepath = ue->m_filepath;
  meta.m_packageOverride = ue->getPackageOverride();
  meta.m_module_use = ue->m_moduleName;

  for (auto const pce : ue->preclasses()) {
    if (pce->attrs() & AttrEnum) {
      meta.m_definitions.m_enums.emplace_back(pce->name());
    } else {
      meta.m_definitions.m_classes.emplace_back(pce->name());
    }
  }
  for (auto const& fe : ue->fevec()) {
    if (fe->attrs & AttrIsMethCaller) {
      meta.m_definitions.m_methCallers.emplace_back(fe->name);
    } else {
      meta.m_definitions.m_funcs.emplace_back(fe->name);
    }
  }
  for (auto const& t : ue->typeAliases()) {
    meta.m_definitions.m_typeAliases.emplace_back(t->name());
  }
  for (auto const& c : ue->constants()) {
    meta.m_definitions.m_constants.emplace_back(c.name);
  }
  for (auto const& m : ue->modules()) {
    meta.m_definitions.m_modules.emplace_back(m.name);
  }

  return {std::move(ue), std::move(meta)};
}

// HHVM shutdown code shared by different Job types.
void finishJob() {
  hphp_process_exit();
  rds::local::fini();
}

///////////////////////////////////////////////////////////////////////////////

}

///////////////////////////////////////////////////////////////////////////////

void Package::parseInit(const Config& config, FileMetaVec meta) {
  if (!config.CoreDump) {
    struct rlimit rl{};
    rl.rlim_cur = 0;
    rl.rlim_max = 0;
    setrlimit(RLIMIT_CORE, &rl);
  }

  rds::local::init();

  Hdf hdf;
  IniSetting::Map ini = IniSetting::Map::object;
  RO::Load(ini, hdf);

  config.apply();
  Logger::LogLevel = Logger::LogError;

  // Inhibit systemlib, extensions and JIT data structures from being
  // initialized. It takes a while and we don't need it.
  register_process_init();
  hphp_process_init(true);

  // Don't use unit emitter's caching here, we're relying on
  // extern-worker to do that for us.
  g_unit_emitter_cache_hook = nullptr;

  s_fileMetas = std::move(meta);
  s_fileMetasIdx = 0;
}

Package::ParseMetaVec Package::parseFini() {
  assertx(s_fileMetasIdx == s_fileMetas.size());
  assertx(s_parseMetas.size() == s_fileMetas.size());
  finishJob();
  return std::move(s_parseMetas);
}

namespace {

bool isHhas(const std::string& fileName) {
  return Cfg::Eval::AllowHhas &&
    folly::StringPiece(fileName).endsWith(".hhas");
}

// The names of the symbols the decl parser finds in a file, or null if
// it can't parse it.
std::unique_ptr<Package::DeclNames> declNames(
    const std::string& fileName,
    const std::string& content,
    const RepoOptionsFlags& repoOptions,
    std::string& error) {
  hackc::DeclParserConfig decl_config;
  repoOptions.initDeclConfig(decl_config);
  try {
    auto const symbols = hackc::parse_symbols(
      decl_config,
      fileName,
      {(const uint8_t*)content.data(), content.size()}
    );
    return std::make_unique<Package::DeclNames>(summary_of_symbols(symbols));
  } catch (const rust::Error& e) {
    error = fmt::format("decl parser error: {}", e.what());
    return nullptr;
  }
}

Package::ParseResult compileFile(const Package::FileMeta& meta,
                                 const std::string& content,
                                 const RepoOptionsFlags& repoOptions) {
  auto const& fileName = meta.m_filename;
  auto const attributes = UnitEmitterAttributes::forRepoRelativePath(
    fileName, repoOptions
  );

  try {
    if (isHhas(fileName)) {
      auto ue = assemble_string(
        content,
        fileName.c_str(),
        SHA1{string_sha1(content)},
        nullptr,
        attributes
      );
      if (meta.m_targetPath) {
        ue = createSymlinkWrapper(
          fileName, *meta.m_targetPath, std::move(ue), attributes
        );
        if (!ue) {
          // If the symlink contains no EntryPoint we don't do
          // anything but it is still success
          return output(nullptr, makeStaticString(fileName));
        }
      }
      return output(std::move(ue), nullptr);
    }

    SHA1 mangled_sha1{
      mangleUnitSha1(
        string_sha1(content), fileName, repoOptions, attributes
      )
    };
    auto const mode =
      Cfg::Eval::AbortBuildOnCompilerError ? CompileAbortMode::AllErrors :
      Cfg::Eval::AbortBuildOnVerifyError   ? CompileAbortMode::VerifyErrors :
      CompileAbortMode::OnlyICE;

    std::unique_ptr<UnitEmitter> ue;
    try {
      ue = compile_unit(
        content,
        CodeSource::User,
        fileName.c_str(),
        mangled_sha1,
        nullptr,
        /* isSystemLib */ false,
        /* forDebuggerEval */ false,
        repoOptions,
        attributes,
        mode
      );
    } catch (const CompilerAbort& exn) {
      Package::ParseMeta parseMeta;
      parseMeta.m_abort = exn.what();
      parseMeta.m_filepath = makeStaticString(fileName);
      return {nullptr, std::move(parseMeta)};
    }

    if (ue) {
      if (!ue->m_ICE && meta.m_targetPath) {
        ue = createSymlinkWrapper(
          fileName, *meta.m_targetPath, std::move(ue), attributes
        );
        if (!ue) {
          // If the symlink contains no EntryPoint we don't do anything but it
          // is still success
          return output(nullptr, makeStaticString(fileName));
        }
      }
      return output(std::move(ue), nullptr);
    } else {
      throw Error{
        fmt::format("Unable to compile: {}", fileName)
      };
    }
  } catch (const std::exception& exn) {
    throw Error{
      fmt::format("While parsing `{}`: {}", fileName, exn.what())
    };
  }
}

}

Package::ParseResult Package::parseFile(const FileMeta& meta,
                                       const std::string& content,
                                       const RepoOptionsFlags& repoOptions) {
  auto result = compileFile(meta, content, repoOptions);
  auto& parseMeta = result.m_meta;
  auto const failed =
    !result.m_ue || result.m_ue->m_fatalUnit || result.m_ue->m_ICE;
  if (meta.m_targetPath) {
    // When/if this symlink is parsed, its UnitEmitter will be a generated
    // stub function that calls the entrypoint of the target file (if any).
    // Don't index it since we don't expect any external references to the
    // generated stub entry point function.
    parseMeta.m_indexError = "not indexing symlink";
  } else if (isHhas(meta.m_filename)) {
    parseMeta.m_indexError = "cannot index hhas";
  } else if (failed) {
    parseMeta.m_declNames = declNames(
      meta.m_filename, content, repoOptions, parseMeta.m_indexError
    );
  }
  return result;
}

UnitEmitterSerdeWrapper
Package::parseRun(const std::string& content,
                  const RepoOptionsFlags& repoOptions) {
  if (s_fileMetasIdx >= s_fileMetas.size()) {
    throw Error{
      fmt::format("Encountered {} inputs, but only {} file metas",
                     s_fileMetasIdx+1, s_fileMetas.size())
    };
  }
  auto result = parseFile(s_fileMetas[s_fileMetasIdx++], content, repoOptions);
  s_parseMetas.emplace_back(std::move(result.m_meta));
  return std::move(result.m_ue);
}

///////////////////////////////////////////////////////////////////////////////

/*
 * File grouping:
 *
 * Since every invocation of an extern-worker worker has some fixed
 * overhead, we want to parse multiple files per invocation. We also
 * want to leverage any caching that extern-worker has for job
 * execution. Since we assume that source files will change over time,
 * we don't want to group too many files together (if one file
 * changes, we'll have to reparse all of them in that
 * group). Furthermore, to maximize cache effectiveness, we want to
 * group files together in a deterministic way. Finally, there may be
 * different "subsections" of the source tree, which are only parsed
 * depending on the input files configeration (for example, some
 * builds may discard test directories and some might not). Again, we
 * want to maximize caching across these different "flavor" of builds
 * and try to avoid grouping together files from these different
 * subsets.
 *
 * We utilize the following scheme to try to accomplish all
 * this. First we define a group size (Option::ParserGroupSize). This
 * is the amount of files (on average) we'll group together in one
 * job. Input files are discovered by walking directories
 * recursively. We proceed bottom up. For every directory, we first
 * process its sub-directories. Each sub-directory processed returns
 * the groups it has already created (each roughly containing
 * Option::ParserGroupSize) files, along with any "left over" files
 * which have not been grouped. These results are all aggregated
 * together, and any files in the current directory are added to the
 * ungrouped set. If the number of files in the ungrouped set exceeds
 * Option::ParserDirGroupSizeLimit, then we attempt to group all of
 * those files.
 *
 * Grouping is done by hashing the files' names, and then using
 * consistent_hash to assign them to one of N buckets (where N is the
 * number of files divided by Option::ParserGroupSize rounded up). The
 * consistent hashing ensures that the minimal amount of disruption
 * happens when we add/remove files. (Adding one file will change
 * exactly one bucket, etc).
 *
 * If we grouped the files, they are returned to the parent directory
 * as groups (along with any groups from sub-directories). Otherwise
 * the files are returned as ungrouped and the process repeats in the
 * parent.
 *
 * The idea behind Option::ParserDirGroupSizeLimit is to try to
 * partition the source tree into distinct chunks and only grouping
 * files within those chunks. So, if you don't compile one of those
 * chunks (say because you're not compiling tests, for example), it
 * won't affect the files in other chunks. Otherwise if that test code
 * was mixed in with the rest of the groups, they'd all miss the cache
 * and have to be rerun. This is a heuristic, but in practice it seems
 * to work well.
 *
 * Once you reach the top level, any remaining ungrouped files (along
 * with any top level files added in by config) are grouped together.
 *
 * Before parsing, we sort all of the groups by their summed file
 * size. We want to start parsing larger groups first because they'll
 * probably take the longest.
 */

bool Package::markFileSeen(const std::string& path) {
  auto canon = FileUtil::canonicalize(OptString(path)).toCppString();
  return m_seenFiles.emplace(std::move(canon), true).second;
}

// Given the path of a directory, find all (relevant) files in that
// directory (and sub-directories), and attempt to group them.
coro::movable_task<Package::GroupResult> Package::groupDirectories(
  std::string path, bool filterFiles, bool filterDirs, bool failHard
) {
  // We're not going to be blocking on I/O here, so make sure we're
  // running on the thread pool.
  co_await coro::co_reschedule_on_current_executor;

  GroupResult result;
  std::vector<coro::movable_task<GroupResult>> dirs;

  FileUtil::find(
    m_root, path, /* php */ true, failHard,
    [&] (const std::string& name, bool dir, size_t size) {
      if (!dir) {
        if (filterFiles) {
          if (Option::PackageExcludeFiles.count(name) ||
              Option::IsFileExcluded(name, Option::PackageExcludePatterns)) {
            // files excluded with --exclude-file/--exclude-pattern are never
            // included in the build, so they are not tracked in the ignored set
            return false;
          }
        }

        if (!name.empty() && markFileSeen(name)) {
          result.m_ungrouped.emplace_back(FileAndSize{name, size});
        }
        return true;
      }
      if (filterDirs && Option::PackageExcludeDirs.count(name)) {
        // Only skip excluded dirs when requested.
        return false;
      }
      if (path == name ||
          (name.size() == path.size() + 1 &&
           name.back() == FileUtil::getDirSeparator() &&
           name.compare(0, path.size(), path) == 0)) {
        // find immediately calls us back with a canonicalized version
        // of path; we want to ignore that, and let it proceed to
        // iterate the directory.
        return true;
      }

      // Process the directory as a new job
      dirs.emplace_back(groupDirectories(name, filterFiles, filterDirs));

      // Don't iterate the directory in this job.
      return false;
    }
  );

  // Coalesce the sub results
  for (auto& sub : co_await coro::collectAllRange(std::move(dirs))) {
    result.m_grouped.insert(
      result.m_grouped.end(),
      std::make_move_iterator(sub.m_grouped.begin()),
      std::make_move_iterator(sub.m_grouped.end())
    );
    result.m_ungrouped.insert(
      result.m_ungrouped.end(),
      std::make_move_iterator(sub.m_ungrouped.begin()),
      std::make_move_iterator(sub.m_ungrouped.end())
    );
  }

  // Have we gathered enough files to assign them to groups?
  if (result.m_ungrouped.size() >= Option::ParserDirGroupSizeLimit) {
    groupFiles(result.m_grouped, std::move(result.m_ungrouped));
    assertx(result.m_ungrouped.empty());
  }
  co_return result;
}

// Group sets of files together using consistent hashing
void Package::groupFiles(Groups& groups, FileAndSizeVec files) {
  if (files.empty()) return;

  assertx(Option::ParserGroupSize > 0);
  // Number of buckets
  auto const numNew =
    (files.size() + (Option::ParserGroupSize - 1)) / Option::ParserGroupSize;

  auto const origSize = groups.size();
  groups.resize(origSize + numNew);

  // Assign to buckets by hash(filename)
  for (auto& [file, size] : files) {
    auto const idx = consistent_hash(
      hash_string_cs(file.c_str(), file.native().size()),
      numNew
    );
    assertx(idx < numNew);
    groups[origSize + idx].m_files.emplace_back(std::move(file));
    groups[origSize + idx].m_size += size;
  }

  // We could (though unlikely) have empty buckets. Remove them so we
  // don't have to deal with this when parsing.
  groups.erase(
    std::remove_if(
      groups.begin() + origSize,
      groups.end(),
      [] (const Group& g) { return g.m_files.empty(); }
    ),
    groups.end()
  );

  // Keep the order of the files within the bucket deterministic
  for (size_t i = origSize, n = groups.size(); i < n; ++i) {
    std::sort(groups[i].m_files.begin(), groups[i].m_files.end());
  }
}

bool Package::openEdenMount() {
  if (m_eden) return true;
  auto mount = edenfs::openMount(m_root);
  if (!mount) {
    Logger::FWarning("{} is not in a usable EdenFS mount, finding inputs by "
                     "walking the directories", m_root);
    return false;
  }
  try {
    auto const root = std::filesystem::canonical(m_root);
    auto prefix = root.lexically_relative(mount->root()).native();
    if (prefix.empty() || prefix.starts_with("..")) {
      Logger::FWarning("Unable to place {} in EdenFS mount {}",
                       root.native(), mount->root());
      return false;
    }
    if (prefix == ".") {
      prefix.clear();
    } else {
      prefix += '/';
    }
    m_edenPrefix = std::move(prefix);
    m_eden = std::move(mount);
    return true;
  } catch (const std::exception& e) {
    Logger::FWarning("Unable to use EdenFS for {}: {}", m_root, e.what());
    return false;
  }
}

// The EdenFS glob patterns for the source files matching glob in the
// directory base (relative to the root, empty or ending with a slash).
std::vector<std::string> Package::globPatterns(std::string_view base,
                                               std::string_view glob) const {
  std::vector<std::string> out;
  for (auto const ext : FileUtil::kPHPSourceExtensions) {
    out.emplace_back(fmt::format(
      "{}{}.{}", edenfs::escapeGlob(m_edenPrefix + std::string{base}), glob, ext
    ));
  }
  return out;
}

// Glob for the source files in each of dirs (normalized relative
// directories, empty or ending with a slash). EdenFS runs each glob
// request on one thread, so the glob is split into a request for the
// files directly in each directory and one for everything under each of
// its sub-directories, with up to ParserEdenGlobConcurrency of them in
// flight at once.
std::vector<edenfs::Mount::GlobEntry>
Package::globInputs(const std::vector<std::string>& dirs) {
  std::vector<std::vector<std::string>> requests;
  for (auto const& dir : dirs) {
    requests.emplace_back(globPatterns(dir, "*"));
    auto const base = m_edenPrefix + dir;
    auto const subs = m_eden->listDirectories(
      base.empty() ? base : base.substr(0, base.size() - 1)
    );
    for (auto const& sub : subs) {
      requests.emplace_back(
        globPatterns(fmt::format("{}{}/", dir, sub), "**/*")
      );
    }
  }
  return m_eden->glob(requests,
                      std::max(Option::ParserEdenGlobConcurrency, 1));
}

// Find the files in m_directories with an EdenFS glob, rather than by
// walking them, and split them into groups. The groups don't match
// groupAll()'s (which only matters for caching remote extern-worker
// jobs), so this is only for parsing in-process. Returns std::nullopt
// if EdenFS can't be used, so the caller can walk the directories.
Optional<Package::Groups> Package::globInputGroups() {
  if (!openEdenMount()) return std::nullopt;
  Timer timer{Timer::WallTime, "finding inputs"};

  // Normalize the directories as the walk does.
  std::vector<std::string> roots;
  for (auto const& dir : m_directories) {
    std::string_view d{dir};
    while (!d.empty() && FileUtil::isDirSeparator(d.front())) d.remove_prefix(1);
    std::string root{d};
    if (!root.empty() && !FileUtil::isDirSeparator(root.back())) root += '/';
    if (root.starts_with("./") || root.find("/./") != std::string::npos ||
        root.starts_with("../") || root.find("/../") != std::string::npos) {
      Logger::FWarning("Input directory {} contains '.' or '..', so finding "
                       "inputs by walking the directories instead of with an "
                       "EdenFS glob", dir);
      return std::nullopt;
    }
    auto const full = m_root + root;
    struct stat st;
    if (stat(full.c_str(), &st) || !S_ISDIR(st.st_mode)) {
      throw std::runtime_error("Unable to open input directory " + full);
    }
    auto componentPath = std::filesystem::path{m_root};
    for (auto const& component : std::filesystem::path{root}) {
      if (component.empty()) continue;
      componentPath /= component;
      if (lstat(componentPath.c_str(), &st)) {
        throw std::runtime_error("Unable to open input directory " + full);
      }
      if (S_ISLNK(st.st_mode)) {
        Logger::FWarning("Input directory {} traverses symlink {}, walking "
                         "directories instead", full, componentPath.native());
        return std::nullopt;
      }
    }
    roots.emplace_back(std::move(root));
  }

  std::vector<edenfs::Mount::GlobEntry> entries;
  try {
    entries = globInputs(roots);
  } catch (const std::exception& e) {
    Logger::FWarning("EdenFS glob failed, walking directories instead: {}",
                     e.what());
    return std::nullopt;
  }
  for (auto const& entry : entries) {
    if (!entry.m_path.starts_with(m_edenPrefix)) {
      Logger::FWarning("EdenFS glob returned {}, outside {}, walking "
                       "directories instead", entry.m_path, m_root);
      return std::nullopt;
    }
  }

  // Skip what the walk would, and the files already seen (the glob can
  // return a file more than once if the directories overlap).
  std::vector<std::filesystem::path> files;
  files.reserve(entries.size());
  for (auto const& entry : entries) {
    auto path = entry.m_path.substr(m_edenPrefix.size());
    if (entry.m_symlink) {
      // The walk follows symlinks, failing on dangling ones and
      // descending into directories. The glob only reports symlinks
      // whose name looks like a source file, so a symlink to a
      // directory here would have to be named like one.
      auto const full = m_root + path;
      struct stat st;
      if (stat(full.c_str(), &st)) {
        throw std::runtime_error("Unable to stat symlink " + full);
      }
      if (S_ISDIR(st.st_mode)) {
        Logger::FWarning("Not following symlink to directory {}", full);
        continue;
      }
      m_edenSymlinks.insert(path);
    }
    if (Option::PackageExcludeFiles.count(path) ||
        Option::IsFileExcluded(path, Option::PackageExcludePatterns)) {
      continue;
    }
    if (markFileSeen(path)) {
      files.emplace_back(std::move(path));
    }
  }

  Groups groups;
  for (size_t i = 0; i < files.size(); i += Option::ParserGroupSize) {
    auto const end = std::min(files.size(), i + Option::ParserGroupSize);
    groups.emplace_back(Group{
      {std::make_move_iterator(files.begin() + i),
       std::make_move_iterator(files.begin() + end)},
      0,
      /* m_eden */ true
    });
  }
  groupListedFiles(groups);
  return groups;
}

// Group the files added with addSourceFile() or addInputList() which
// haven't been seen yet.
void Package::groupListedFiles(Groups& groups) {
  FileAndSizeVec files;
  for (auto& file : m_filesToParse) {
    if (!m_seenFiles.insert(file).second) continue;
    files.emplace_back(FileAndSize{std::move(file.first), 0});
  }
  groupFiles(groups, std::move(files));
}

// Group parsed files under dirs that haven't been seen yet.
// Parse-time discovery already applies Option::PackageExcludeFiles and
// Option::PackageExcludePatterns; explicitly listed files bypass those filters
// and are added separately by groupListedFiles().
//
// Parse-time discovery deliberately ignores Option::PackageExcludeDirs so
// files in those directories remain available for on-demand or package
// inclusion. Apply it here only when selecting the initial SymbolRefs inputs.
coro::movable_task<Package::Groups> Package::groupParsedFiles(
    const std::vector<const StringData*>& files,
    const std::set<std::string>& dirs,
    bool filterDirs
) {
  auto const select = [&] (size_t begin, size_t end)
    -> coro::movable_task<FileAndSizeVec> {
    FileAndSizeVec selected;
    for (auto i = begin; i < end; ++i) {
      auto const path = files[i]->slice();
      if (!inAnyDirectory(path, dirs)) continue;
      if (filterDirs && inAnyDirectory(path, Option::PackageExcludeDirs)) {
        continue;
      }
      auto name = files[i]->toCppString();
      if (markFileSeen(name)) {
        selected.emplace_back(FileAndSize{std::move(name), 0});
      }
    }
    co_return selected;
  };

  constexpr size_t kChunkSize = 10000;
  std::vector<coro::movable_task_with_executor<FileAndSizeVec>> tasks;
  for (size_t i = 0; i < files.size(); i += kChunkSize) {
    tasks.emplace_back(co_withExecutor(
      m_executor.sticky(),
      select(i, std::min(i + kChunkSize, files.size()))
    ));
  }
  FileAndSizeVec selected;
  for (auto& chunk : co_await coro::collectAllRange(std::move(tasks))) {
    selected.insert(
      selected.end(),
      std::make_move_iterator(chunk.begin()),
      std::make_move_iterator(chunk.end())
    );
  }
  Groups groups;
  groupFiles(groups, std::move(selected));
  co_return groups;
}

// Parse all of the files in the given group
coro::movable_task<void> Package::parseGroups(
  Groups groups,
  const ParseCallback& callback
) {
  if (groups.empty()) co_return;

  // Kick off the parsing. Each group gets its own sticky ticket (so
  // earlier groups will get scheduling priority over later ones).
  std::vector<coro::movable_task_with_executor<void>> tasks;
  for (auto& group : groups) {
    tasks.emplace_back(
      co_withExecutor(m_executor.sticky(), parseGroup(std::move(group), callback))
    );
  }

  co_await coro::collectAllRange(std::move(tasks));
  co_return;
}

coro::movable_task<Package::Groups>
Package::groupAll(std::set<std::string>& directories,
    bool filterFiles, bool filterDirs, bool failHard) {
  Timer timer{Timer::WallTime, "finding inputs"};
  std::vector<coro::movable_task<GroupResult>> tasks;
  for (auto& dir : directories) {
    tasks.emplace_back(
      groupDirectories(std::move(dir), filterFiles, filterDirs, failHard)
    );
  }

  // Gather together all top level files
  GroupResult top;
  for (auto& result : co_await coro::collectAllRange(std::move(tasks))) {
    top.m_grouped.insert(
      top.m_grouped.end(),
      std::make_move_iterator(result.m_grouped.begin()),
      std::make_move_iterator(result.m_grouped.end())
    );
    top.m_ungrouped.insert(
      top.m_ungrouped.end(),
      std::make_move_iterator(result.m_ungrouped.begin()),
      std::make_move_iterator(result.m_ungrouped.end())
    );
  }

  // If there's any ungrouped files left over, group those now
  groupFiles(top.m_grouped, std::move(top.m_ungrouped));
  assertx(top.m_ungrouped.empty());

  groupListedFiles(top.m_grouped);

  // Sort the groups from highest combined file size to lowest.
  // Larger groups will probably take longer to process, so we want to
  // start those earliest.
  std::sort(
    top.m_grouped.begin(),
    top.m_grouped.end(),
    [] (const Group& a, const Group& b) {
      if (a.m_size != b.m_size) return b.m_size < a.m_size;
      if (a.m_files.size() != b.m_files.size()) {
        return b.m_files.size() < a.m_files.size();
      }
      return a.m_files < b.m_files;
    }
  );

  co_return std::move(top.m_grouped);
}

coro::movable_task<void>
Package::parseAll(const ParseCallback& callback) {
  // Find the initial set of groups.
  auto groups = co_await groupAll(m_directories, true, false);

  // Parse all input files and autoload-eligible files
  Timer timer{Timer::WallTime, "parsing files"};
  co_await parseGroups(std::move(groups), callback);
  m_inputMicros = std::chrono::microseconds{timer.getMicroSeconds()};
  co_return;
}

coro::movable_task<bool> Package::parse(const ParseCallback& callback) {
  assertx(callback);

  Logger::FInfo(
    "parsing using {} threads using {}",
    m_executor.numThreads(),
    m_client.implName()
  );

  co_await co_withExecutor(m_executor.sticky(), parseAll(callback));
  co_return !m_failed.load();
}

bool Package::parseLocally(const LocalParseCallback& callback) {
  assertx(callback);

  auto const numThreads = m_executor.numThreads();
  Logger::FInfo("parsing using {} threads in-process", numThreads);

  // Every parse thread allocates and frees a lot of short-lived memory
  // (HackC's ASTs, unit emitters, serialization buffers). The next files
  // reuse it, so returning it to the OS in between would only interrupt
  // all the threads for nothing (see SuspendJEMallocPurging).
  Optional<SuspendJEMallocPurging> suspendPurging;
  if (Option::SuspendJemallocPurgingDuringParse) {
    suspendPurging.emplace();
  }

  // Find the initial set of groups.
  Optional<Groups> globbed;
  if (Option::ParserEdenGlob) globbed = globInputGroups();
  auto groups = globbed ? std::move(*globbed) : coro::blockingWait(
    co_withExecutor(m_executor.sticky(), groupAll(m_directories, true, false))
  );

  // Parse all input files and autoload-eligible files. Each worker takes
  // the next group until there are none left, so the groups are started
  // in order. The workers run on the executor rather than on threads of
  // their own because its threads are already set up the way compiling
  // needs (hphp_thread_init() and a session).
  Timer timer{Timer::WallTime, "parsing files"};
  std::atomic<size_t> next{0};
  auto const numWorkers = std::min(numThreads, groups.size());
  std::latch done{ptrdiff_t(numWorkers)};
  for (size_t i = 0; i < numWorkers; ++i) {
    m_executor.add([&] {
      SCOPE_EXIT { done.count_down(); };
      for (auto j = next++; j < groups.size(); j = next++) {
        parseGroupLocally(std::move(groups[j]), callback);
      }
    });
  }
  done.wait();
  m_inputMicros = std::chrono::microseconds{timer.getMicroSeconds()};
  if (auto const fallbacks = m_edenReadFallbacks.load()) {
    Logger::FWarning("Read {} files from disk after EdenFS didn't return them",
                     fallbacks);
  }
  return !m_failed.load();
}

namespace {

std::string createFullPath(const std::filesystem::path& fileName,
    const std::string& root) {
  if (FileUtil::isDirSeparator(fileName.native().front())) {
    return fileName.native();
  }
  return root + fileName.native();
}

bool statFile(const std::filesystem::path& fileName, const std::string& root,
               std::string& fullPath, Optional<std::string>& targetPath) {
  fullPath = createFullPath(fileName, root);

  struct stat sb;
  if (lstat(fullPath.c_str(), &sb)) {
    if (fullPath.find(' ') == std::string::npos) {
      Logger::Error("Unable to stat file %s", fullPath.c_str());
    }
    return false;
  }
  if ((sb.st_mode & S_IFMT) == S_IFDIR) {
    Logger::Error("Unable to parse directory: %s", fullPath.c_str());
    return false;
  }
  if (S_ISLNK(sb.st_mode)) {
    auto const target = std::filesystem::canonical(fullPath);
    targetPath.emplace(std::filesystem::relative(target, root).native());
  }
  return true;
}

coro::movable_task<std::tuple<
  const Ref<Package::Config>*,
  Ref<std::vector<Package::FileMeta>>,
  std::vector<Ref<std::string>>,
  std::vector<Ref<RepoOptionsFlags>>
>>
storeInputs(
  bool optimistic,
  std::vector<std::filesystem::path>& paths,
  std::vector<Package::FileMeta>& metas,
  std::vector<coro::movable_task<Ref<RepoOptionsFlags>>>& options,
  Optional<std::vector<Ref<RepoOptionsFlags>>>& storedOptions,
  extern_worker::Client& client,
  const CoroAsyncValue<extern_worker::Ref<Package::Config>>& config
) {
  // Store the inputs and get their refs
  auto [fileRefs, metasRef, optionRefs, configRef] =
    co_await coro::collectAll(
      client.storeFile(paths, optimistic),
      optimistic
        ? client.storeOptimistically(metas)
        : client.store(metas),
      // If we already called storeInputs, then options will be
      // empty here (but storedOptions will be set).
      coro::collectAllRange(std::move(options)),
      *config
    );

  assertx(fileRefs.size() == paths.size());

  // Options are never stored optimistically. The first time we call
  // storeInputs, we'll store them above and store the results in
  // storedOptions. If we call this again, the above store for options
  // will do nothing, and we'll just reload the storedOptions.
  if (storedOptions) {
    assertx(!optimistic);
    assertx(optionRefs.empty());
    assertx(storedOptions->size() == paths.size());
    optionRefs = *std::move(storedOptions);
  } else {
    assertx(optionRefs.size() == paths.size());
    if (optimistic) storedOptions = optionRefs;
  }

  co_return std::make_tuple(
    configRef, metasRef, fileRefs, optionRefs
  );
}

}

coro::movable_task<void> Package::prepareInputs(
  Group group,
  std::vector<std::filesystem::path>& paths,
  std::vector<Package::FileMeta>& metas,
  std::vector<coro::movable_task<Ref<RepoOptionsFlags>>>& options
) {
  paths.reserve(group.m_files.size());
  metas.reserve(group.m_files.size());
  options.reserve(group.m_files.size());
  for (auto& fileName : group.m_files) {
    assertx(!fileName.empty());

    std::string fullPath;
    Optional<std::string> targetPath;
    if (!statFile(fileName, m_root, fullPath, targetPath)) {
      Logger::FError("Fatal: Unable to stat/parse {}", fileName.native());
      m_failed.store(true);
      continue;
    }

    // Most files will have the same RepoOptions, so we cache them
    auto const& repoOptions = RepoOptions::forFile(fullPath.data()).flags();
    options.emplace_back(
      m_repoOptions.get(
        repoOptions.cacheKeySha1(),
        repoOptions,
        co_await coro::co_current_executor
      )
    );
    paths.emplace_back(std::move(fullPath));
    metas.emplace_back(std::move(fileName), std::move(targetPath));
  }
  co_return;
}

// Parse a group using extern-worker and hand off the UnitEmitter or
// WPI::Key/Values obtained.
coro::movable_task<void> Package::parseGroup(
    Group group,
    const ParseCallback& callback
) {
  using namespace folly::gen;

  // Make sure we're running on the thread we should be
  co_await coro::co_reschedule_on_current_executor;

  try {
    // First build the inputs for the job
    std::vector<std::filesystem::path> paths;
    std::vector<FileMeta> metas;
    std::vector<coro::movable_task<Ref<RepoOptionsFlags>>> options;
    co_await prepareInputs(std::move(group), paths, metas, options);

    if (paths.empty()) {
      assertx(metas.empty());
      assertx(options.empty());
      co_return;
    }

    auto const workItems = paths.size();
    for (size_t i = 0; i < workItems; i++) {
      auto const& fileName = metas[i].m_filename;
      if (!m_extraStaticFiles.contains(fileName)) {
        m_discoveredStaticFiles.emplace(
          fileName,
          Option::CachePHPFile ? paths[i] : ""
        );
      }
    }

    Optional<std::vector<Ref<RepoOptionsFlags>>> storedOptions;
    // Try optimistic mode first. We won't actually store
    // anything, just generate the Refs. If something isn't
    // actually present in the workers, the execution will throw
    // an exception. If everything is present, we've skipped a
    // lot of work.
    bool optimistic = m_client.supportsOptimistic();
    for (;;) {
      auto [configRef, metasRef, fileRefs, optionsRefs] = co_await
        storeInputs(optimistic, paths, metas, options, storedOptions,
                    m_client, m_config);
      std::vector<FileData> fds;
      fds.reserve(workItems);
      for (size_t i = 0; i < workItems; i++) {
        fds.emplace_back(FileData{fileRefs[i], optionsRefs[i]});
      }
      try {
        assertx(!metas.empty());
        Client::ExecMetadata metadata{
          .optimistic = optimistic,
          .job_key = fmt::format("parse {}", metas[0].m_filename)
        };
        co_await callback(*configRef, metasRef, std::move(fds), metadata);
        m_total += workItems;
        co_return;
      } catch (const extern_worker::WorkerError&) {
        throw;
      } catch (const extern_worker::Error&) {
        if (!optimistic) throw;
        optimistic = false;
      }
    }
  } catch (const Exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while parsing: {}",
      e.getMessage()
    );
    m_failed.store(true);
  } catch (const extern_worker::Error& e) {
    Logger::FError("Extern worker error while parsing: {}", e.what());
    m_failed.store(true);
  } catch (const std::exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while parsing: {}",
      e.what()
    );
    m_failed.store(true);
  } catch (...) {
    Logger::Error("Fatal: An unexpected exception was thrown while parsing");
    m_failed.store(true);
  }

  co_return;
}

// Parse a group in this process and hand off the results.
void Package::parseGroupLocally(Group group,
                                const LocalParseCallback& callback) {
  try {
    auto const edenRead = group.m_eden && Option::ParserEdenRead;
    LocalFiles files;
    files.reserve(group.m_files.size());
    for (auto& fileName : group.m_files) {
      assertx(!fileName.empty());

      std::string fullPath;
      Optional<std::string> targetPath;
      if (edenRead && !m_edenSymlinks.contains(fileName.native())) {
        // The glob already told us this is a file.
        fullPath = createFullPath(fileName, m_root);
      } else if (!statFile(fileName, m_root, fullPath, targetPath)) {
        Logger::FError("Fatal: Unable to stat/parse {}", fileName.native());
        m_failed.store(true);
        continue;
      }
      auto const& repoOptions = RepoOptions::forFile(fullPath.data()).flags();

      auto& file = files.emplace_back(LocalFile{
        FileMeta{std::move(fileName), std::move(targetPath)},
        std::move(fullPath),
        &repoOptions,
      });
      if (!m_extraStaticFiles.contains(file.m_meta.m_filename)) {
        m_discoveredStaticFiles.emplace(
          file.m_meta.m_filename,
          Option::CachePHPFile ? file.m_fullPath : ""
        );
      }
    }
    if (files.empty()) return;
    if (edenRead) readFromEden(files);

    auto const numFiles = files.size();
    callback(std::move(files));
    m_total += numFiles;
  } catch (const Exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while parsing: {}",
      e.getMessage()
    );
    m_failed.store(true);
  } catch (const std::exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while parsing: {}",
      e.what()
    );
    m_failed.store(true);
  } catch (...) {
    Logger::Error("Fatal: An unexpected exception was thrown while parsing");
    m_failed.store(true);
  }
}

// Read the files (other than symlinks) through EdenFS. Any it doesn't
// return are left to be read from the filesystem.
void Package::readFromEden(LocalFiles& files) {
  std::vector<std::string> paths;
  std::vector<size_t> indices;
  for (size_t i = 0, n = files.size(); i < n; ++i) {
    if (files[i].m_meta.m_targetPath) continue;
    paths.emplace_back(m_edenPrefix + files[i].m_meta.m_filename);
    indices.emplace_back(i);
  }
  if (paths.empty()) return;

  auto result = m_eden->readFiles(paths);
  always_assert(result.m_contents.size() == indices.size());
  size_t missing = 0;
  for (size_t i = 0, n = indices.size(); i < n; ++i) {
    if (!result.m_contents[i]) {
      ++missing;
      continue;
    }
    files[indices[i]].m_content = std::move(*result.m_contents[i]);
  }
  if (!missing) return;
  // Only the first few, since under load EdenFS may shed many requests.
  constexpr size_t kMaxWarnings = 10;
  if (m_edenReadWarnings++ < kMaxWarnings) {
    Logger::FWarning("Unable to read {} of {} files through EdenFS, reading "
                     "them from disk instead (first error: {})",
                     missing, paths.size(), result.m_error);
  }
  m_edenReadFallbacks += missing;
}

///////////////////////////////////////////////////////////////////////////////

void Package::resolveOnDemand(OndemandInfo& out,
                              const StringData* fromFile,
                              const SymbolRefs& symbolRefs,
                              const UnitIndex& index,
                              bool report) {
  auto const& onPath = [&] (const std::string& rpath,
                            const StringData* sym) {
    if (rpath.empty()) return;
    if (Option::PackageExcludeFiles.contains(rpath) ||
        Option::IsFileExcluded(rpath, Option::PackageExcludePatterns)) {
      // Found symbol in UnitIndex, but the corresponding file was excluded.
      Logger::FVerbose("excluding ondemand file {}", rpath);
      return;
    }

    auto const toFile = makeStaticString(rpath);
    if (fromFile != toFile) {
      out.m_edges.emplace_back(SymbolRefEdge{sym, fromFile, toFile});
    }

    auto canon = FileUtil::canonicalize(OptString(rpath)).toCppString();
    assertx(!canon.empty());

    // Only emit a file once. This ensures we eventually run out
    // of things to emit.
    if (report || m_seenFiles.emplace(canon, true).second) {
      auto const absolute = [&] {
        if (FileUtil::isDirSeparator(canon.front())) {
          return canon;
        } else {
          return m_root + canon;
        }
      }();

      struct stat sb;
      if (stat(absolute.c_str(), &sb)) {
        Logger::FError("Unable to stat {}", absolute);
        m_failed.store(true);
        return;
      }
      out.m_files.emplace_back(FileAndSize{std::move(canon), (size_t)sb.st_size});
    }
  };

  auto const onMap = [&] (auto const& syms, auto const& sym_to_file) {
    for (auto const& sym : syms) {
      auto const s = makeStaticString(sym);
      auto const it = sym_to_file.find(s);
      if (it == sym_to_file.end()) continue;
      onPath(*it->second, s);
    }
  };

  for (auto const& [kind, syms] : symbolRefs) {
    switch (kind) {
      case SymbolRef::Include:
        for (auto const& path : syms) {
          auto const rpath = path.compare(0, m_root.length(), m_root) == 0
            ? path.substr(m_root.length())
            : path;
          onPath(rpath, nullptr);
        }
        break;
      case SymbolRef::Class:
        onMap(syms, index.types);
        break;
      case SymbolRef::Function:
        onMap(syms, index.funcs);
        break;
      case SymbolRef::Constant:
        onMap(syms, index.constants);
        break;
    }
  }
}

///////////////////////////////////////////////////////////////////////////////

///////////////////////////////////////////////////////////////////////////////

coro::movable_task<bool> Package::emit(const UnitIndex& index,
                               const std::vector<const StringData*>&
                                 parsedFiles,
                               const EmitCallback& callback,
                               const LocalCallback& localCallback,
                               const std::filesystem::path& edgesPath,
                               const std::filesystem::path& filesInBuildPath,
                               bool logPackageBuildDrift) {
  assertx(callback);
  assertx(localCallback);

  Logger::FInfo(
    "emitting using {} threads using {}",
    m_executor.numThreads(),
    m_client.implName()
  );

  HphpSession _{Treadmill::SessionKind::CompilerEmit};

  // Treat any symbol refs from systemlib as if they were part of the
  // original Package. This allows systemlib to depend on input files
  // and parse-on-demand files.
  UEVec localUEs;
  for (auto& ue : SystemLib::claimRegisteredUnitEmitters()) {
    OndemandInfo ondemand;
    resolveOnDemand(ondemand, ue->m_filepath, ue->m_symbol_refs, index, true);
    for (auto const& p : ondemand.m_files) {
      addSourceFile(p.m_path);
    }
    for (auto const& e : ondemand.m_edges) {
      auto const sym = e.sym ? e.sym : makeStaticString("<include>");
      Logger::FVerbose("systemlib unit {} -> {} -> {}",
                       e.from->data(), sym->data(), e.to->data());
    }
    localUEs.emplace_back(std::move(ue));
  }

  std::vector<coro::movable_task_with_executor<void>> tasks;
  if (!localUEs.empty()) {
    auto task = localCallback(std::move(localUEs));
    tasks.emplace_back(co_withExecutor(m_executor.sticky(), std::move(task)));
  }
  tasks.emplace_back(
    co_withExecutor(m_executor.sticky(),
      emitAll(callback, index, parsedFiles, edgesPath, filesInBuildPath,
              logPackageBuildDrift))
  );
  co_await coro::collectAllRange(std::move(tasks));
  co_return !m_failed.load();
}

namespace {
// Write every ondemand edge to a text file. The file contains
// enough information to reconstruct a file dependency graph with
// edges labeled with symbol names.
//
// Format:
//   f <filename>         Defines a file (node)
//   s <symbol>           Defines a symbol (edge label)
//   e <from> <to> <sym>  Dependency edge
//
// Edges reference files and symbols by index, where indexes are
// assigned in the order of `f` and `s` lines in the file.
// For example:
//
// a.php
//   function foo() {}
// b.php
//   function test() { foo(); }
//
// reports one edge:
//   f a.php
//   f b.php
//   s foo
//   e 0 1 0
//
void saveSymbolRefEdges(std::vector<SymbolRefEdge> edges,
                        const std::filesystem::path& edgesPath) {
  auto f = fopen(edgesPath.native().c_str(), "w");
  if (!f) {
    Logger::FError("Could not open {} for writing", edgesPath.native());
    return;
  }
  SCOPE_EXIT { fclose(f); };
  hphp_fast_map<const StringData*, size_t> files;
  hphp_fast_map<const StringData*, size_t> symbols;
  for (auto const& e : edges) {
    auto it = files.find(e.from);
    if (it == files.end()) {
      files.insert(std::make_pair(e.from, files.size()));
      fprintf(f, "f %s\n", e.from->data());
    }
    it = files.find(e.to);
    if (it == files.end()) {
      files.insert(std::make_pair(e.to, files.size()));
      fprintf(f, "f %s\n", e.to->data());
    }
    it = symbols.find(e.sym);
    if (it == symbols.end()) {
      symbols.insert(std::make_pair(e.sym, symbols.size()));
      auto const sym = e.sym ? e.sym->data() : "<include>";
      fprintf(f, "s %s\n", sym);
    }
    fprintf(f, "e %lu %lu %lu\n", files[e.from], files[e.to], symbols[e.sym]);
  }
  Logger::FInfo("Saved ondemand edges to {}", edgesPath.native());
}

const char* show(FileInBuildReason r) {
  switch (r) {
    case FileInBuildReason::fromIncludeDir:
      return "fromIncludedDir";
    case FileInBuildReason::fromSymbolRefs:
      return "fromSymbolRefs";
    case FileInBuildReason::fromPackages:
      return "fromPackages";
    case FileInBuildReason::fromPackagesSoft:
      return "fromPackagesSoft";
    case FileInBuildReason::fromSymbolRefsAndPackages:
      return "fromSymbolRefsAndPackages";
    case FileInBuildReason::notIncluded:
      return "notIncluded";
    case FileInBuildReason::noFilepath:
      return "noFilepath";
    case FileInBuildReason::unknownFile:
      return "unknownFile";
  }
}

void saveFilesInBuild(const std::vector<FileInBuildInfo>& files_in_build,
                      const std::filesystem::path& filesInBuildPath) {
  auto f = fopen(filesInBuildPath.native().c_str(), "w");
  if (!f) {
    Logger::FError("Could not open {} for writing", filesInBuildPath.native());
    return;
  }
  SCOPE_EXIT { fclose(f); };
  for (auto const& file : files_in_build) {
    fprintf(f, "f [%s] %s\n", show(file.m_reason), file.m_file->data());
  }
  Logger::FInfo("Saved the files in the build to {}", filesInBuildPath.native());
}

/* log to scuba files drifting between symbolrefs and package builds */
void logPackageDrift(const std::vector<FileInBuildInfo>& files_in_build) {
  StructuredLogEntry ent;
  // BUILD_ID is pushed in the env by the build pipelines
  auto build_id = getenv("BUILD_ID");
  if (!build_id) {
    ent.setStr("build_id", "");
  } else {
    ent.setStr("build_id", build_id);
  }
  for (auto const& file : files_in_build) {
    if (file.m_reason != FileInBuildReason::fromSymbolRefsAndPackages &&
        file.m_reason != FileInBuildReason::fromIncludeDir) {
      ent.setStr("filepath", file.m_file->data());
      ent.setStr("reason", show(file.m_reason));
      ent.force_init = true;
      StructuredLog::log("packagev2_www_build_drift", ent);
    }
  }
}

void saveBuildInfo(const std::vector<SymbolRefEdge>& edges,
                   const std::filesystem::path& edgesPath,
                   const std::vector<FileInBuildInfo>& files_in_build,
                   const std::filesystem::path& filesInBuildPath,
                   bool logPackageBuildDrift) {
  if (!edgesPath.native().empty()) {
    saveSymbolRefEdges(std::move(edges), edgesPath);
  }
  if (!filesInBuildPath.native().empty()) {
    saveFilesInBuild(files_in_build, filesInBuildPath);
  }
  if (logPackageBuildDrift) {
    logPackageDrift(files_in_build);
  }
}
}

void Package::logBuildInfo(std::vector<SymbolRefEdge>& edges,
                           std::vector<FileInBuildInfo>& files_in_build,
                           const Package::EmitInfo& info,
                           bool logEdges, bool logFiles) {
  if (logEdges) {
    edges.insert(
      edges.end(), info.m_ondemand.m_edges.begin(), info.m_ondemand.m_edges.end()
    );
  }
  if (logFiles) {
    files_in_build.insert(
      files_in_build.end(), info.m_files_in_build.begin(), info.m_files_in_build.end()
    );
  }
}

// The actual emit loop for SymbolRefs and Package builds
// It supports building with
// - SymbolRefs only
// - Package only
// - SymbolRefs U Package
// When building with SymbolRefs only, it finds the initial set of inputs
// (from configuration), emit them, enumerate on-demand files from symbol refs,
// then repeat the process until we have no new files to emit.
// When an ActiveDeployment is set, it also ensures that all files with
// __PackageOverride annotations in directories excluded with --exclude-dirs
// (eg. files pulled into prod from flib/intern) are included in the build.
// File and pattern exclusions apply during discovery and on-demand resolution,
// regardless of build mode. Explicitly listed input files bypass these filters.
coro::movable_task<void>
Package::emitAll(const EmitCallback& callback, const UnitIndex& index,
                 const std::vector<const StringData*>& parsedFiles,
                 const std::filesystem::path& edgesPath,
                 const std::filesystem::path& filesInBuildPath,
                 bool logPackageBuildDrift) {
  auto const logEdges = !edgesPath.native().empty();
  auto const logFiles =
    !filesInBuildPath.native().empty() || logPackageBuildDrift;

  // Find the initial set of groups
  // - if building with SymbolRefs, both files and dirs must be filtered out
  // - if building with Package, both files and dirs must be included
  // - if building with Package U SymbolRefs,
  //   - both files and dirs must be initially filtered out;
  //     - files and dirs that have been filtered out are stored in `filtered`
  //   - symbolrefs is run
  //   - emit is then invoked on ignored files, pulling in files according to
  //     package rules
  //   - if a file is pulled both by symbolrefs and packages, the duplicate
  //     is discarded by the `emitRemoteUnit` callback

  const BuildMode mode = buildMode();

  // Emit files specified as inputs, collect ondemand file names.
  // - If building with Package only, then --excluded-dirs are not
  //   skipped to do the build in one pass.
  // - If building with SymbolRefs, then Package check are skipped as
  //   all SymbolRefs files must be in the build.
  auto input_groups = co_await groupParsedFiles(
    parsedFiles, m_directories, isSymbolRefsEnabled(mode)
  );
  groupListedFiles(input_groups);

  std::vector<SymbolRefEdge> edges;
  std::vector<FileInBuildInfo> files_in_build;
  EmitInfo info;

  {
    Timer timer{Timer::WallTime, "emitting inputs"};
    info = co_await emitGroups(
      std::move(input_groups), callback, index,
      mode == BuildMode::packagesOnly ?
        EmitPass::PackageRulesOnly : EmitPass::IncludeDirFiles,
      logFiles);
    logBuildInfo(edges, files_in_build, info, logEdges, logFiles);
    m_inputMicros = std::chrono::microseconds{timer.getMicroSeconds()};
  }

  // Emit is completed if
  // - building with SymbolRefs only and there no ondemand files, or
  // - building with PackageV2 only
  if ((info.m_ondemand.m_files.empty() &&
       mode == BuildMode::symbolRefsOnly) ||
      mode == BuildMode::packagesOnly) {

    // Before returning, save build information to text files and/or scuba
    saveBuildInfo(std::move(edges), edgesPath,
                  std::move(files_in_build), filesInBuildPath,
                  logPackageBuildDrift);

    co_return;
  }

  // Emit ondemand files
  // Files pulled in by SymbolRefs are NOT filtered by PackageV2 rules
  if (!info.m_ondemand.m_files.empty()) {
    Timer timer{Timer::WallTime, "emitting on-demand"};
    // We have ondemand files, so keep emitting until a fix point.
    do {
      Groups ondemand_groups;
      groupFiles(ondemand_groups, std::move(info.m_ondemand.m_files));
      info = co_await emitGroups(
        std::move(ondemand_groups), callback, index,
        EmitPass::SymbolRefsOnDemandFiles,
        logFiles);
      logBuildInfo(edges, files_in_build, info, logEdges, logFiles);
    } while (!info.m_ondemand.m_files.empty());
    m_ondemandMicros = std::chrono::microseconds{timer.getMicroSeconds()};
  }

  // When building with an ActiveDeployement and ForceEnableSymbolRefs
  // emit files with __PackageOverride annotations living in directories
  // skipped with --exclude-dirs.  This step is not needed if building
  // only with Packages, as in that case excluded-dirs were handled in
  // the first pass
  if (mode == BuildMode::packagesAndSymbolRefs) {
    Timer timer{Timer::WallTime, "emitting filtered files included by package rules"};

    // Excluded dirs must be scanned for __PackageOverride only if they are
    // subdirectories of directories explicitly included in the build with --dir
    std::set<std::string> excluded_dirs;
    for (auto const& e : Option::PackageExcludeDirs) {
      if (std::any_of(m_directories.begin(), m_directories.end(),
          [e](const auto& i){ return e.starts_with(i); } )) {
        excluded_dirs.emplace(e);
      } else {
        Logger::FWarning(
          "The excluded directory {} is not a subdirectory of a directory included in the build,"
          " It is not scanned for __PackageOverride annotations.",
          e);
      }
    }

    Groups filtered_groups =
      co_await groupParsedFiles(parsedFiles, excluded_dirs, false);
    info = co_await emitGroups(
      std::move(filtered_groups), callback, index,
      EmitPass::PackageRulesOnly,
      logFiles);
    m_filteredPackageMicros = std::chrono::microseconds{timer.getMicroSeconds()};
    logBuildInfo(edges, files_in_build, info, false, logFiles);
  }

  // Before returning, save build information to text files and/or scuba
  saveBuildInfo(std::move(edges), edgesPath,
                std::move(files_in_build), filesInBuildPath,
                logPackageBuildDrift);

  co_return;
}

// Emit all of the files in the given group, returning a vector of
// ondemand files obtained from that group.
coro::movable_task<Package::EmitInfo> Package::emitGroups(
  Groups groups,
  const EmitCallback& callback,
  const UnitIndex& index,
  EmitPass emitPass,
  bool logFiles
) {
  if (groups.empty()) co_return EmitInfo{};

  // Kick off emitting. Each group gets its own sticky ticket (so
  // earlier groups will get scheduling priority over later ones).
  std::vector<coro::movable_task_with_executor<EmitInfo>> tasks;
  for (auto& group : groups) {
    tasks.emplace_back(
		  co_withExecutor(m_executor.sticky(),
        emitGroup(std::move(group), callback, index, emitPass, logFiles))
    );
  }

  // Gather the on-demand files and emitted files and return them
  OndemandInfo ondemand;
  std::vector<FileInBuildInfo> files_in_build;
  for (auto& info : co_await coro::collectAllRange(std::move(tasks))) {
    ondemand.m_files.insert(
      ondemand.m_files.end(),
      std::make_move_iterator(info.m_ondemand.m_files.begin()),
      std::make_move_iterator(info.m_ondemand.m_files.end())
    );
    ondemand.m_edges.insert(
      ondemand.m_edges.end(),
      std::make_move_iterator(info.m_ondemand.m_edges.begin()),
      std::make_move_iterator(info.m_ondemand.m_edges.end())
    );
    files_in_build.insert(
      files_in_build.end(),
      std::make_move_iterator(info.m_files_in_build.begin()),
      std::make_move_iterator(info.m_files_in_build.end())
    );
  }
  co_return EmitInfo{std::move(ondemand), std::move(files_in_build)};
}

// Emit a group, hand off the UnitEmitter or WPI::Key/Value obtained,
// and return any on-demand files found.
coro::movable_task<Package::EmitInfo> Package::emitGroup(
    Group group,
    const EmitCallback& callback,
    const UnitIndex& index,
    EmitPass emitPass,
    bool logFiles
) {
  using namespace folly::gen;

  // Make sure we're running on the thread we should be
  co_await coro::co_reschedule_on_current_executor;

  try {
    if (group.m_files.empty()) co_return EmitInfo{};

    auto const workItems = group.m_files.size();
    for (size_t i = 0; i < workItems; i++) {
      auto const& fileName = group.m_files[i];
      if (!m_extraStaticFiles.contains(fileName)) {
        m_discoveredStaticFiles.emplace(
          fileName,
          Option::CachePHPFile ? createFullPath(fileName, m_root) : ""
        );
      }
    }

    // The callback takes a group of files and returns the parse metas
    // associated with these files. During the emit process, the units that
    // do not belong to the active deployment will not produce parse metas
    // as they do not need to be part of the final repo product.
    // This will mean that the size of the parse metas does not need to be
    // equal to number of files sent to the callback.
    // One problem this creates is that we need to be able to associate
    // parse metas with original group order. In order to do this,
    // we also return a fixup list consisting of original indicies of the
    // omitted units. We later use this fixup list to compute the original
    // indicies of each unit.
    auto parseMetasReasonsAndItemsToSkip =
      co_await callback(group.m_files, emitPass);
    auto& [parseMetas, reasons, itemsToSkip] = parseMetasReasonsAndItemsToSkip;
    if (Cfg::Eval::ActiveDeployment.empty()) {
      // If a deployment is not set, then we should have gotten results for
      // all files
      always_assert(parseMetas.size() == workItems);
    }
    m_total += parseMetas.size();

    // Process the outputs
    OndemandInfo ondemand;
    std::vector<FileInBuildInfo> files_in_build;
    size_t numSkipped = 0;
    for (size_t i = 0; i < workItems; i++) {
      if (itemsToSkip.contains(i)) {
        numSkipped++;
        continue;
      }
      auto const& meta = parseMetas[i - numSkipped];
      if (!meta.m_abort.empty()) {
        // The unit had an ICE and we're configured to treat that as a
        // fatal error. Here is where we die on it.
        fprintf(stderr, "%s", meta.m_abort.c_str());
        _Exit(HPHP_EXIT_FAILURE);
      }
      auto const filename = makeStaticString(group.m_files[i].native());
      if (logFiles) {
        files_in_build.push_back(FileInBuildInfo{filename, reasons[i]});
      }
      if (Option::ForceEnableSymbolRefs || Cfg::Eval::ActiveDeployment.empty()) {
        // Resolve any symbol refs into files to parse ondemand
        resolveOnDemand(ondemand, filename, meta.m_symbol_refs, index);
      }
    }
    co_return EmitInfo{std::move(ondemand), std::move(files_in_build)};
  } catch (const Exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while emitting: {}",
      e.getMessage()
    );
    m_failed.store(true);
  } catch (const std::exception& e) {
    Logger::FError(
      "Fatal: An unexpected exception was thrown while emitting: {}",
      e.what()
    );
    m_failed.store(true);
  } catch (...) {
    Logger::Error("Fatal: An unexpected exception was thrown while emitting");
    m_failed.store(true);
  }

  co_return EmitInfo{};
}

Package::DeclNames Package::ParseMeta::indexedSymbols() const {
  if (!m_indexError.empty()) return {};
  if (m_declNames) return *m_declNames;

  // Skip compiler-generated symbols: closures and memoize implementations
  // (whose names contain a `$`, which a user-defined symbol can't), and the
  // functions initializing constants.
  auto const generated = [] (const StringData* name) {
    return name->slice().find('$') != std::string::npos ||
      Constant::nameFromFuncName(name);
  };
  DeclNames names;
  for (auto const c : m_definitions.m_classes) {
    if (!generated(c)) names.types.emplace_back(c);
  }
  for (auto const e : m_definitions.m_enums) names.types.emplace_back(e);
  for (auto const t : m_definitions.m_typeAliases) names.types.emplace_back(t);
  for (auto const f : m_definitions.m_funcs) {
    if (!generated(f)) names.funcs.emplace_back(f);
  }
  names.constants = m_definitions.m_constants;
  names.modules = m_definitions.m_modules;
  return names;
}

bool Package::inDirectory(std::string_view path, std::string_view dir) {
  if (!dir.empty() && FileUtil::isDirSeparator(dir.front())) {
    dir.remove_prefix(1);
  }
  if (dir.empty()) return true;
  if (!path.starts_with(dir)) return false;
  return FileUtil::isDirSeparator(dir.back()) ||
    (path.size() > dir.size() && FileUtil::isDirSeparator(path[dir.size()]));
}

Package::DeclNames HPHP::summary_of_symbols(const hackc::FileSymbols& symbols) {
  Package::DeclNames summary;
  for (auto& e : symbols.types) {
    summary.types.emplace_back(makeStaticString(std::string(e)));
  }
  for (auto& e : symbols.functions) {
    summary.funcs.emplace_back(makeStaticString(std::string(e)));
  }
  for (auto& e : symbols.constants) {
    summary.constants.emplace_back(makeStaticString(std::string(e)));
  }
  for (auto& e : symbols.modules) {
    summary.modules.emplace_back(makeStaticString(std::string(e)));
  }
  return summary;
}
