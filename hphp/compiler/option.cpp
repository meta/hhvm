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

#include "hphp/compiler/option.h"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <folly/Conv.h>

#include "hphp/runtime/base/config.h"
#include "hphp/runtime/base/configs/configs.h"
#include "hphp/runtime/base/ini-setting.h"
#include "hphp/runtime/base/preg.h"
#include "hphp/runtime/base/variable-unserializer.h"

#include "hphp/util/edenfs.h"
#include "hphp/util/hdf.h"
#include "hphp/util/logger.h"
#include "hphp/util/process.h"

namespace HPHP {
///////////////////////////////////////////////////////////////////////////////

hphp_fast_string_set Option::PackageExcludeDirs;
hphp_fast_string_set Option::PackageExcludeFiles;
hphp_fast_string_set Option::PackageExcludePatterns;
hphp_fast_string_set Option::PackageExcludeStaticDirs;
hphp_fast_string_set Option::PackageExcludeStaticFiles;
hphp_fast_string_set Option::PackageExcludeStaticPatterns;

bool Option::CachePHPFile = false;

bool Option::ConstFoldFileBC = false;

bool Option::GenerateTextHHBC = false;
bool Option::GenerateHhasHHBC = false;
bool Option::GenerateBinaryHHBC = false;
bool Option::NoOutputHHBC = false;

int Option::ParserThreadCount = 0;
bool Option::SuspendJemallocPurgingDuringParse = true;

// These default sizes were selected by experimentation
const int Option::kDefaultParserGroupSize = 500;
const int Option::kDefaultParserDirGroupSizeLimit = 50000;

int Option::ParserGroupSize = kDefaultParserGroupSize;
int Option::ParserDirGroupSizeLimit = kDefaultParserDirGroupSizeLimit;
bool Option::ParserEdenGlob = false;
// EdenFS runs globFiles requests on its prefetch thread pool
// (thrift:use-prefetch-executor, on by default), which has min(cores / 2,
// 8) threads by default (thrift:prefetch-num-servicing-threads). More
// concurrent requests than that would just queue.
int Option::ParserEdenGlobConcurrency = 8;
bool Option::ParserEdenRead = false;

bool Option::ForceEnableSymbolRefs = false;
bool Option::UseExternWorkerForFullAnalysis = false;
bool Option::UseLocalHHBBC = false;
bool Option::ParseInProcess = false;

std::string Option::ExternWorkerUseCase;
std::string Option::ExternWorkerPlatform;
std::string Option::ExternWorkerFeaturesFile;
std::string Option::ExternWorkerPath;
int Option::ExternWorkerTimeoutSecs = 0;
bool Option::ExternWorkerUseExecCache = true;
bool Option::ExternWorkerCleanup = true;
bool Option::ExternWorkerUseRichClient = true;
bool Option::ExternWorkerUseP2P = false;
int Option::ExternWorkerCasConnectionCount = 16;
int Option::ExternWorkerEngineConnectionCount = 6;
int Option::ExternWorkerExecutionConcurrencyLimit = 6000;
int Option::ExternWorkerAcConnectionCount = 16;
bool Option::ExternWorkerVerboseLogging = false;
std::string Option::ExternWorkerWorkingDir;

int Option::ExternWorkerThrottleRetries = -1;
int Option::ExternWorkerThrottleBaseWaitMSecs = -1;
bool Option::ExternWorkerUseSubprocessScheduler = true;
size_t Option::ExternWorkerMaxSubprocessMemory = 0;
std::string Option::ExternWorkerZstdDictionaryPath;

///////////////////////////////////////////////////////////////////////////////
// load from HDF file

void Option::LoadRootHdf(const IniSetting::Map& ini,
                         const Hdf &roots,
                         const std::string& name,
                         std::map<std::string, std::string> &map) {
  auto root_map_callback = [&](const IniSetting::Map& ini_rm, const Hdf& hdf_rm,
                               const std::string& /*ini_rm_key*/) {
    map[Config::GetString(ini_rm, hdf_rm, "root", "", false)] =
      Config::GetString(ini_rm, hdf_rm, "path", "", false);
  };
  Config::Iterate(root_map_callback, ini, roots, name);
}

namespace {

// Bind a boolean option which can also be "default" (or unset), in which
// case it takes the value dflt.
bool bindTriState(const IniSettingMap& ini, const Hdf& config,
                  const std::string& name, bool dflt) {
  std::string value;
  Config::Bind(value, ini, config, name, "default");
  if (value == "default") return dflt;
  if (auto const b = folly::tryTo<bool>(value)) return *b;
  Logger::FError("Invalid {}: '{}' (expected true, false or default)\n",
                 name, value);
  return dflt;
}

}

void Option::Load(const IniSetting::Map& ini, Hdf &config) {
  LoadRootHdf(ini, config, "IncludeRoots", RuntimeOption::IncludeRoots);

  // Add this here too to avoid lint errors about unvisited node when RuntimeOption::Load() only loads config["Runtime"].
  Config::Bind(RuntimeOption::GetMetadata(), ini, config, "Metadata");

  Config::Bind(PackageExcludeDirs, ini, config, "PackageExcludeDirs");
  Config::Bind(PackageExcludeFiles, ini, config, "PackageExcludeFiles");
  Config::Bind(PackageExcludePatterns, ini, config, "PackageExcludePatterns");
  Config::Bind(PackageExcludeStaticDirs, ini,
               config, "PackageExcludeStaticDirs");
  Config::Bind(PackageExcludeStaticFiles, ini,
               config, "PackageExcludeStaticFiles");
  Config::Bind(PackageExcludeStaticFiles, ini,
               config, "PackageExcludeStaticPatterns");
  Config::Bind(CachePHPFile, ini, config, "CachePHPFile");

  for (auto& str : Config::GetStrVector(ini, config, "ConstantFunctions")) {
    std::string func;
    std::string value;
    if (folly::split('|', str, func, value)) {
      VariableUnserializer uns{
        value.data(), value.size(),
        VariableUnserializer::Type::Internal,
        /* allowUnknownSerializableClass = */ false,
        empty_dict_array()
      };
      try {
        auto v = uns.unserialize();
        v.setEvalScalar();
        RuntimeOption::ConstantFunctions[func] = *v.asTypedValue();
        continue;
      } catch (const Exception&) {
        // fall through and log
      }
    }
    Logger::FError("Invalid ConstantFunction: '{}'\n", str);
  }

  Cfg::LoadForCompiler(ini, config);

  Config::Bind(ParserThreadCount, ini, config, "ParserThreadCount", 0);
  if (ParserThreadCount <= 0) {
    ParserThreadCount = Process::GetCPUCount();
  }

  Config::Bind(SuspendJemallocPurgingDuringParse, ini, config,
               "SuspendJemallocPurgingDuringParse", true);

  Config::Bind(ForceEnableSymbolRefs, ini, config,
               "ForceEnableSymbolRefs", false);

  Config::Bind(UseExternWorkerForFullAnalysis, ini, config,
               "UseExternWorkerForFullAnalysis", false);
  Config::Bind(UseLocalHHBBC, ini, config,
               "UseLocalHHBBC", false);
  if (UseExternWorkerForFullAnalysis) UseLocalHHBBC = false;
  Config::Bind(ParseInProcess, ini, config, "ParseInProcess", false);

  Config::Bind(ParserGroupSize, ini, config,
               "ParserGroupSize", kDefaultParserGroupSize);
  Config::Bind(ParserDirGroupSizeLimit, ini, config,
               "ParserDirGroupSizeLimit", kDefaultParserDirGroupSizeLimit);
  if (ParserGroupSize <= 0) ParserGroupSize = kDefaultParserGroupSize;
  if (ParserDirGroupSizeLimit <= 0) {
    ParserDirGroupSizeLimit = kDefaultParserDirGroupSizeLimit;
  }

  Config::Bind(ConstFoldFileBC, ini, config,
               "ConstFoldFileBC", ConstFoldFileBC);

  ParserEdenGlob = bindTriState(ini, config, "ParserEdenGlob",
                                ParseInProcess && edenfs::supported());
  Config::Bind(ParserEdenGlobConcurrency, ini, config,
               "ParserEdenGlobConcurrency", ParserEdenGlobConcurrency);
  ParserEdenRead = bindTriState(ini, config, "ParserEdenRead",
                                ParseInProcess && edenfs::supported());

  // Use case id for remote extern worker implementation.
  // If empty, use the builtin Subprocess impl.
  Config::Bind(ExternWorkerUseCase, ini, config, "ExternWorker.UseCase",
               ExternWorkerUseCase);
  Config::Bind(ExternWorkerPlatform, ini, config, "ExternWorker.Platform",
               ExternWorkerPlatform);
  Config::Bind(ExternWorkerFeaturesFile, ini, config,
               "ExternWorker.FeaturesFile", ExternWorkerFeaturesFile);
  // If not set or empty, default to current_executable_path()
  Config::Bind(ExternWorkerPath, ini, config, "ExternWorker.Path",
               ExternWorkerPath);
  Config::Bind(ExternWorkerTimeoutSecs, ini, config, "ExternWorker.TimeoutSecs",
               ExternWorkerTimeoutSecs);
  Config::Bind(ExternWorkerUseExecCache, ini, config,
               "ExternWorker.UseExecCache", ExternWorkerUseExecCache);
  Config::Bind(ExternWorkerCleanup, ini, config, "ExternWorker.Cleanup",
               ExternWorkerCleanup);
  Config::Bind(ExternWorkerWorkingDir, ini, config, "ExternWorker.WorkingDir",
               ExternWorkerWorkingDir);
  Config::Bind(ExternWorkerUseRichClient, ini, config,
               "ExternWorker.UseRichClient", ExternWorkerUseRichClient);
  Config::Bind(ExternWorkerUseP2P, ini, config, "ExternWorker.UseP2P",
               ExternWorkerUseP2P);
  Config::Bind(ExternWorkerCasConnectionCount, ini, config,
               "ExternWorker.CasConnectionCount",
               ExternWorkerCasConnectionCount);
  Config::Bind(ExternWorkerEngineConnectionCount, ini, config,
               "ExternWorker.EngineConnectionCount",
               ExternWorkerEngineConnectionCount);
  Config::Bind(ExternWorkerExecutionConcurrencyLimit, ini, config,
               "ExternWorker.ExecutionConcurrencyLimit",
               ExternWorkerExecutionConcurrencyLimit);
  Config::Bind(ExternWorkerAcConnectionCount, ini, config,
               "ExternWorker.AcConnectionCount",
               ExternWorkerAcConnectionCount);
  Config::Bind(ExternWorkerVerboseLogging, ini, config,
               "ExternWorker.VerboseLogging",
               ExternWorkerVerboseLogging);
  Config::Bind(ExternWorkerThrottleRetries, ini, config,
               "ExternWorker.ThrottleRetries",
               ExternWorkerThrottleRetries);
  Config::Bind(ExternWorkerThrottleBaseWaitMSecs, ini, config,
               "ExternWorker.ThrottleBaseWaitMSecs",
               ExternWorkerThrottleBaseWaitMSecs);
  Config::Bind(ExternWorkerMaxSubprocessMemory, ini, config,
               "ExternWorker.MaxSubprocessMemory",
               ExternWorkerMaxSubprocessMemory);
  Config::Bind(ExternWorkerUseSubprocessScheduler, ini, config,
               "ExternWorker.UseSubprocessScheduler",
               ExternWorkerUseSubprocessScheduler);
  Config::Bind(ExternWorkerZstdDictionaryPath, ini, config,
               "ExternWorker.ZstdDictionaryPath",
               ExternWorkerZstdDictionaryPath);
}

///////////////////////////////////////////////////////////////////////////////

bool Option::IsFileExcluded(const std::string& file,
                            const hphp_fast_string_set& patterns) {
  OptString sfile(file.c_str(), file.size(), CopyString);
  for (auto const& pattern : patterns) {
    Variant matches;
    Variant ret = preg_match(OptString(pattern.c_str(), pattern.size(),
                                       CopyString), sfile, &matches);
    if (ret.toInt64() > 0) {
      return true;
    }
  }
  return false;
}

void Option::FilterFiles(std::vector<std::string>& files,
                         const hphp_fast_string_set& patterns) {
  auto const it = std::remove_if(
    files.begin(),
    files.end(),
    [&](const std::string& file) { return IsFileExcluded(file, patterns); });
  files.erase(it, files.end());
}

//////////////////////////////////////////////////////////////////////

}
