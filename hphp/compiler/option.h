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

#include <map>
#include <string>
#include <vector>

#include "hphp/util/hash-map.h"
#include "hphp/util/hash-set.h"

namespace HPHP {
///////////////////////////////////////////////////////////////////////////////

struct Hdf;

struct IniSettingMap;

struct Option {
  /**
   * Load options from different sources.
   */
  static void Load(const IniSettingMap& ini, Hdf &config);

  /**
   * File path patterns for excluding files from a package scan of programs.
   */
  static hphp_fast_string_set PackageExcludeDirs;
  static hphp_fast_string_set PackageExcludeFiles;
  static hphp_fast_string_set PackageExcludePatterns;
  static hphp_fast_string_set PackageExcludeStaticFiles;
  static hphp_fast_string_set PackageExcludeStaticDirs;
  static hphp_fast_string_set PackageExcludeStaticPatterns;

  static bool IsFileExcluded(const std::string& file,
                             const hphp_fast_string_set& patterns);
  static void FilterFiles(std::vector<std::string>& files,
                          const hphp_fast_string_set& patterns);

  /**
   * Whether to store PHP source files in static file cache.
   */
  static bool CachePHPFile;

  /*
   * If true, HHBBC will const fold File and Dir bytecodes to static
   * strings (using SourceRoot).
   */
  static bool ConstFoldFileBC;

  /*
   * Whether to generate HHBC, HHAS, a textual dump of HHBC, or none.
   */
  static bool GenerateTextHHBC;
  static bool GenerateHhasHHBC;
  static bool GenerateBinaryHHBC;
  static bool NoOutputHHBC;

  /*
   * Number of threads to use for parsing
   */
  static int ParserThreadCount;

  static bool SuspendJemallocPurgingDuringParse;

  /*
   * The number of files (on average) we'll group together for a
   * worker during parsing. Files in directories (including sub-dirs)
   * with more than ParserDirGroupSizeLimit files won't be grouped
   * with files outside of those directories.
   */
  static int ParserGroupSize;
  static int ParserDirGroupSizeLimit;

  /*
   * Whether to find the files to parse with an EdenFS glob instead of
   * walking the directories, when the input directory is in an EdenFS
   * mount. Set to true, false, or default (the default), which is true
   * when ParseInProcess is set and this build has EdenFS support.
   * Unlike the walk, the glob doesn't follow symlinks to directories.
   * This only applies when parsing in-process.
   */
  static bool ParserEdenGlob;

  /*
   * How many EdenFS glob requests to keep in flight at once when
   * ParserEdenGlob is set. The glob is split into a request for the
   * files directly in each input directory and one for each of their
   * sub-directories. EdenFS runs globs on a small thread pool (see the
   * default in option.cpp), so more than that won't help.
   */
  static int ParserEdenGlobConcurrency;

  /*
   * Whether to read the files found by the EdenFS glob (ParserEdenGlob)
   * through EdenFS's Thrift API instead of the filesystem. Set to true,
   * false, or default (the default), which is true when ParseInProcess
   * is set and this build has EdenFS support. This only applies when
   * parsing in-process (`ParseInProcess`).
   */
  static bool ParserEdenRead;

  /*
   * When an ActiveDeployment is specified, we disable SymbolRefs
   * logic and only compile the requested files. This option will
   * be used to force include SymbolRefs even when ActiveDeployment
   * is specified.
   */
  static bool ForceEnableSymbolRefs;

  static bool UseExternWorkerForFullAnalysis;
  static bool UseLocalHHBBC;

  // Opt in to parsing in this process instead of running extern-worker jobs.
  static bool ParseInProcess;

  /* Config passed to extern_worker::Client */
  static std::string ExternWorkerUseCase;
  static std::string ExternWorkerPlatform;
  static std::string ExternWorkerFeaturesFile;
  static std::string ExternWorkerPath;
  static int ExternWorkerTimeoutSecs;
  static bool ExternWorkerUseExecCache;
  static bool ExternWorkerCleanup;
  static bool ExternWorkerUseRichClient;
  static bool ExternWorkerUseP2P;
  static bool ExternWorkerUseSubprocessScheduler;
  static int ExternWorkerCasConnectionCount;
  static int ExternWorkerEngineConnectionCount;
  static int ExternWorkerExecutionConcurrencyLimit;
  static int ExternWorkerAcConnectionCount;
  static bool ExternWorkerVerboseLogging;
  static int ExternWorkerThrottleRetries;
  static int ExternWorkerThrottleBaseWaitMSecs;
  static std::string ExternWorkerWorkingDir;
  static size_t ExternWorkerMaxSubprocessMemory;
  static std::string ExternWorkerZstdDictionaryPath;

private:
  static const int kDefaultParserGroupSize;
  static const int kDefaultParserDirGroupSizeLimit;

  static void LoadRootHdf(const IniSettingMap& ini, const Hdf &roots,
                          const std::string& name,
                          std::map<std::string, std::string> &map);
};

///////////////////////////////////////////////////////////////////////////////
}
