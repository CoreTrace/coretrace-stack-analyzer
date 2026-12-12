// SPDX-License-Identifier: Apache-2.0
#include "analysis/InputPipeline.hpp"
#include "InputPipelineRevision.hpp"
#include "analysis/CompileCommands.hpp"
#include "analysis/FrontendDiagnostics.hpp"
#include "analyzer/HotspotProfiler.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unordered_set>
#include <vector>

#include <llvm/Bitcode/BitcodeReader.h>
#include <llvm/Bitcode/BitcodeWriter.h>
#include <llvm/Config/llvm-config.h>
#include <llvm/IR/LLVMContext.h>
#include <llvm/IR/Module.h>
#include <llvm/IRReader/IRReader.h>
#include <llvm/Support/Error.h>
#include <llvm/Support/FileSystem.h>
#include <llvm/Support/JSON.h>
#include <llvm/Support/MD5.h>
#include <llvm/Support/MemoryBuffer.h>
#include <llvm/Support/SourceMgr.h>
#include <llvm/Support/raw_ostream.h>

#include <compilerlib/compiler.h>
#include <coretrace/logger.hpp>

namespace ctrace::stack::analysis
{
    namespace
    {
        // coretrace-compiler compiles from several threads at once, each compilation in the
        // directory of its -working-directory, without moving the process: compilations share
        // this lock. Some change state that the whole process shares, and hold it alone: those
        // with an option that Clang applies to LLVM's state, and those with -fno-integrated-cc1,
        // whose jobs run as programs, for which coretrace-compiler moves the process to the
        // directory and leaves it there (ProcessDirectoryScope).
        std::shared_mutex gCompileInvokeMutex;

        // Brings the process back to the directory it was in. A compilation that holds
        // gCompileInvokeMutex alone ends its scope before it releases the lock: the next
        // compilation, and the relative paths of the host, start from that directory again.
        class ProcessDirectoryScope
        {
          public:
            ProcessDirectoryScope() : directory_(std::filesystem::current_path(error_)) {}

            ProcessDirectoryScope(const ProcessDirectoryScope&) = delete;
            ProcessDirectoryScope& operator=(const ProcessDirectoryScope&) = delete;

            ~ProcessDirectoryScope()
            {
                if (error_)
                    return;
                std::error_code ignored;
                std::filesystem::current_path(directory_, ignored);
            }

          private:
            std::error_code error_;
            std::filesystem::path directory_;
        };

        bool compilesAlone(const std::vector<std::string>& args)
        {
            static constexpr std::string_view kOptionsOfLLVMState[] = {
                "-mllvm", "-mdebug-pass", "-mlimit-float-precision", "-ftime-report"};
            return std::any_of(args.begin(), args.end(),
                               [](const std::string& arg)
                               {
                                   for (std::string_view option : kOptionsOfLLVMState)
                                   {
                                       if (std::string_view(arg).starts_with(option))
                                           return true;
                                   }
                                   return arg == "-fno-integrated-cc1";
                               });
        }

        void appendIfMissing(std::vector<std::string>& args, const std::string& flag)
        {
            if (std::find(args.begin(), args.end(), flag) == args.end())
                args.push_back(flag);
        }

        static void removeOutputPathArgs(std::vector<std::string>& args)
        {
            std::vector<std::string> filtered;
            filtered.reserve(args.size());
            for (std::size_t i = 0; i < args.size(); ++i)
            {
                const std::string& arg = args[i];
                if (arg == "-o")
                {
                    if (i + 1 < args.size())
                        ++i;
                    continue;
                }
                if (arg.rfind("-o=", 0) == 0)
                    continue;
                if (arg.size() > 2 && arg.rfind("-o", 0) == 0)
                    continue;
                filtered.push_back(arg);
            }
            args.swap(filtered);
        }

        static std::vector<std::string>
        buildBitcodeCompileArgs(const std::vector<std::string>& baseArgs,
                                const std::filesystem::path& outputBitcodePath)
        {
            std::vector<std::string> args = baseArgs;
            args.erase(std::remove(args.begin(), args.end(), "-S"), args.end());
            removeOutputPathArgs(args);
            appendIfMissing(args, "-emit-llvm");
            appendIfMissing(args, "-c");
            args.push_back("-o");
            args.push_back(outputBitcodePath.string());
            return args;
        }

        bool hasDebugFlag(const std::vector<std::string>& args)
        {
            for (const auto& arg : args)
            {
                if (arg == "-g" || (arg.size() > 2 && arg.rfind("-g", 0) == 0))
                    return true;
            }
            return false;
        }

        void applyCompdbFastMode(std::vector<std::string>& args)
        {
            std::vector<std::string> filtered;
            filtered.reserve(args.size());

            for (std::size_t i = 0; i < args.size(); ++i)
            {
                const auto& arg = args[i];

                auto skipFlagWithValue = [&](const std::string& flag) -> bool
                {
                    if (arg != flag)
                        return false;
                    if (i + 1 < args.size())
                        ++i;
                    return true;
                };

                if (arg.size() > 1 && arg.rfind("-O", 0) == 0)
                    continue;
                if (arg.rfind("-g", 0) == 0)
                    continue;
                if (arg.rfind("-fsanitize", 0) == 0 || arg.rfind("-fno-sanitize", 0) == 0)
                    continue;
                if (arg == "-flto" || arg.rfind("-flto=", 0) == 0)
                    continue;
                if (arg.rfind("-fprofile", 0) == 0 || arg.rfind("-fcoverage", 0) == 0)
                    continue;

                // Cross-platform portability: drop Apple-specific compile flags that
                // commonly appear in macOS compile databases and fail on Linux CI.
                if (skipFlagWithValue("-arch"))
                    continue;
                if (arg.rfind("-arch=", 0) == 0)
                    continue;

                if (skipFlagWithValue("-isysroot"))
                    continue;
                if (arg.rfind("-isysroot=", 0) == 0)
                    continue;

                if (skipFlagWithValue("-iframework"))
                    continue;

                if (arg.rfind("-mmacosx-version-min", 0) == 0)
                    continue;
                if (arg.rfind("-miphoneos-version-min", 0) == 0)
                    continue;
                if (arg.rfind("-mios-simulator-version-min", 0) == 0)
                    continue;

                if (arg == "-fembed-bitcode" || arg == "-fapplication-extension")
                    continue;

                if (arg == "-target" && i + 1 < args.size())
                {
                    const std::string& triple = args[i + 1];
                    if (triple.find("apple") != std::string::npos)
                    {
                        ++i;
                        continue;
                    }
                }
                if (arg.rfind("--target=", 0) == 0 &&
                    arg.find("apple", std::string("--target=").size()) != std::string::npos)
                {
                    continue;
                }

                filtered.push_back(arg);
            }

            filtered.push_back("-O0");
            filtered.push_back("-gline-tables-only");
            filtered.push_back("-fno-sanitize=all");
            args.swap(filtered);
        }

        static void logText(coretrace::Level level, const std::string& text)
        {
            if (text.empty())
                return;
            if (text.back() == '\n')
            {
                coretrace::log(level, "{}", text);
            }
            else
            {
                coretrace::log(level, "{}\n", text);
            }
        }

        // v4: entries record the compiler that produced them (below). Builds of v3 ignore those
        // fields and would reuse such an entry; under v4, they do not even look it up, since the
        // key holds the schema.
        // v5: the entry of a `.ll` input holds the order of each value's uses (#279). An entry of
        // v4 does not, and a build of v5 does not look it up: the first run writes it again.
        constexpr llvm::StringLiteral kCompileIRCacheSchema = "compile-ir-cache-v5";

        // The compiler that produced an entry: compile IR depends on it as much as on the
        // command. An entry another coretrace-compiler revision or LLVM version produced is
        // compiled again, which also covers caches restored from an earlier build, as CI does.
        // The revision is this build's (coretrace-compiler.cmake); it is empty when the build
        // could not tell which coretrace-compiler it uses, and the cache is then not used at all.
        constexpr llvm::StringLiteral kCoretraceCompilerRevision = CORETRACE_COMPILER_REVISION;
        constexpr llvm::StringLiteral kLLVMVersion = LLVM_VERSION_STRING;

        struct FileSnapshot
        {
            std::string path;
            std::uint64_t size = 0;
            std::int64_t mtimeNs = 0;
        };

        struct CompileIRCachePaths
        {
            std::filesystem::path directory;
            std::filesystem::path metaFile;
            std::filesystem::path bcFile;
            std::filesystem::path irFile;
            std::filesystem::path depFile;
            std::string coretraceCompilerRevision;
            std::uint64_t enabled : 1 = false;
            std::uint64_t reservedFlags : 63 = 0;
        };

        struct CompileIRCachePayload
        {
            std::string llvmBitcode;
            std::string llvmIR;
            std::string diagnostics;
        };

        static std::string md5Hex(llvm::StringRef input)
        {
            llvm::MD5 hasher;
            hasher.update(input);
            llvm::MD5::MD5Result out;
            hasher.final(out);
            llvm::SmallString<32> hex;
            llvm::MD5::stringifyResult(out, hex);
            return std::string(hex.str());
        }

        static std::string makeAbsolutePathFrom(const std::string& path, const std::string& baseDir)
        {
            std::filesystem::path p(path);
            if (p.is_relative() && !baseDir.empty())
                p = std::filesystem::path(baseDir) / p;

            std::error_code ec;
            std::filesystem::path absPath = std::filesystem::absolute(p, ec);
            if (ec)
                return p.lexically_normal().generic_string();
            return absPath.lexically_normal().generic_string();
        }

        static std::optional<FileSnapshot> captureFileSnapshot(const std::string& path)
        {
            if (path.empty())
                return std::nullopt;

            std::error_code ec;
            std::filesystem::path absolute = std::filesystem::absolute(path, ec);
            if (ec)
                return std::nullopt;
            absolute = absolute.lexically_normal();

            if (!std::filesystem::exists(absolute, ec) || ec)
                return std::nullopt;
            if (!std::filesystem::is_regular_file(absolute, ec) || ec)
                return std::nullopt;

            const auto size = std::filesystem::file_size(absolute, ec);
            if (ec)
                return std::nullopt;

            const auto mtime = std::filesystem::last_write_time(absolute, ec);
            if (ec)
                return std::nullopt;

            const auto mtimeNs = std::chrono::time_point_cast<std::chrono::nanoseconds>(mtime)
                                     .time_since_epoch()
                                     .count();

            FileSnapshot snapshot;
            snapshot.path = absolute.generic_string();
            snapshot.size = static_cast<std::uint64_t>(size);
            snapshot.mtimeNs = static_cast<std::int64_t>(mtimeNs);
            return snapshot;
        }

        static bool isSnapshotCurrent(const FileSnapshot& expected)
        {
            const auto current = captureFileSnapshot(expected.path);
            if (!current)
                return false;
            return current->size == expected.size && current->mtimeNs == expected.mtimeNs;
        }

        static llvm::json::Object encodeSnapshot(const FileSnapshot& snapshot)
        {
            llvm::json::Object obj;
            obj["path"] = snapshot.path;
            obj["size"] = static_cast<std::int64_t>(snapshot.size);
            obj["mtimeNs"] = snapshot.mtimeNs;
            return obj;
        }

        static std::optional<FileSnapshot> decodeSnapshot(const llvm::json::Value& value)
        {
            const auto* obj = value.getAsObject();
            if (!obj)
                return std::nullopt;

            const auto path = obj->getString("path");
            const auto size = obj->getInteger("size");
            const auto mtimeNs = obj->getInteger("mtimeNs");
            if (!path || !size || !mtimeNs || *size < 0)
                return std::nullopt;

            FileSnapshot snapshot;
            snapshot.path = path->str();
            snapshot.size = static_cast<std::uint64_t>(*size);
            snapshot.mtimeNs = static_cast<std::int64_t>(*mtimeNs);
            return snapshot;
        }

        static bool readTextFile(const std::filesystem::path& path, std::string& out)
        {
            out.clear();
            std::ifstream in(path, std::ios::in | std::ios::binary);
            if (!in)
                return false;
            std::ostringstream buffer;
            buffer << in.rdbuf();
            out = buffer.str();
            return true;
        }

        static bool writeTextFile(const std::filesystem::path& path, const std::string& content)
        {
            std::ofstream out(path, std::ios::out | std::ios::trunc | std::ios::binary);
            if (!out)
                return false;
            out << content;
            return out.good();
        }

        static CompileIRCachePaths
        buildCompileIRCachePaths(const AnalysisConfig& config, const std::string& filename,
                                 LanguageType language, const std::vector<std::string>& args,
                                 const std::string& workingDir,
                                 llvm::StringRef coretraceCompilerRevision)
        {
            CompileIRCachePaths paths;
            if (config.compileIRCacheDir.empty())
                return paths;
            if (coretraceCompilerRevision.empty())
            {
                static std::once_flag warned;
                std::call_once(warned,
                               []
                               {
                                   coretrace::log(coretrace::Level::Warn,
                                                  "Compilation cache not used: this build does "
                                                  "not know which coretrace-compiler revision it "
                                                  "uses\n");
                               });
                return paths;
            }

            std::ostringstream keyPayload;
            keyPayload << std::string(kCompileIRCacheSchema) << "\n";
            keyPayload << "language:" << static_cast<int>(language) << "\n";
            keyPayload << "compileIRFormat:"
                       << (config.compileIRFormat == CompileIRFormat::LL ? "ll" : "bc") << "\n";
            keyPayload << "file:" << makeAbsolutePathFrom(filename, workingDir) << "\n";
            keyPayload << "workingDir:" << makeAbsolutePathFrom(workingDir, "") << "\n";
            for (const std::string& arg : args)
                keyPayload << "arg:" << arg << "\n";
            const std::string key = md5Hex(keyPayload.str());

            std::filesystem::path directory = config.compileIRCacheDir;
            paths.enabled = true;
            paths.coretraceCompilerRevision = coretraceCompilerRevision.str();
            paths.directory = directory;
            paths.metaFile = directory / (key + ".json");
            paths.bcFile = directory / (key + ".bc");
            paths.irFile = directory / (key + ".ll");
            paths.depFile = directory / (key + ".d");
            return paths;
        }

        static std::optional<std::vector<std::string>>
        parseDepfileDependencies(const std::filesystem::path& depFile,
                                 const std::string& compileWorkingDir)
        {
            std::string content;
            if (!readTextFile(depFile, content))
                return std::nullopt;

            std::string merged;
            merged.reserve(content.size());
            for (std::size_t i = 0; i < content.size(); ++i)
            {
                const char c = content[i];
                if (c == '\\' && i + 1 < content.size())
                {
                    if (content[i + 1] == '\n')
                    {
                        ++i;
                        continue;
                    }
                    if (content[i + 1] == '\r' && i + 2 < content.size() && content[i + 2] == '\n')
                    {
                        i += 2;
                        continue;
                    }
                }
                merged.push_back(c);
            }

            std::size_t colonPos = std::string::npos;
            for (std::size_t i = 0; i < merged.size(); ++i)
            {
                if (merged[i] != ':')
                    continue;
                if (i + 1 < merged.size() &&
                    std::isspace(static_cast<unsigned char>(merged[i + 1])))
                {
                    colonPos = i;
                    break;
                }
            }
            if (colonPos == std::string::npos || colonPos + 1 >= merged.size())
                return std::nullopt;

            const std::string depsPart = merged.substr(colonPos + 1);
            std::vector<std::string> dependencies;
            std::unordered_set<std::string> seen;
            std::string current;
            bool escaping = false;

            auto flushDependency = [&]()
            {
                if (current.empty())
                    return;
                const std::string absolute = makeAbsolutePathFrom(current, compileWorkingDir);
                if (!absolute.empty() && seen.insert(absolute).second)
                    dependencies.push_back(absolute);
                current.clear();
            };

            for (char ch : depsPart)
            {
                if (escaping)
                {
                    current.push_back(ch);
                    escaping = false;
                    continue;
                }

                if (ch == '\\')
                {
                    escaping = true;
                    continue;
                }

                if (std::isspace(static_cast<unsigned char>(ch)))
                {
                    flushDependency();
                    continue;
                }

                current.push_back(ch);
            }
            flushDependency();

            if (dependencies.empty())
                return std::nullopt;
            return dependencies;
        }

        static bool ensureDirectoryExists(const std::filesystem::path& directory)
        {
            std::error_code ec;
            std::filesystem::create_directories(directory, ec);
            return !ec;
        }

        static std::optional<CompileIRCachePayload>
        loadCompileIRCachePayload(const CompileIRCachePaths& cachePaths)
        {
            if (!cachePaths.enabled)
                return std::nullopt;

            std::string metadataText;
            if (!readTextFile(cachePaths.metaFile, metadataText))
                return std::nullopt;

            auto parsed = llvm::json::parse(metadataText);
            if (!parsed)
                return std::nullopt;

            const auto* root = parsed->getAsObject();
            if (!root)
                return std::nullopt;

            const auto schema = root->getString("schema");
            if (!schema || *schema != kCompileIRCacheSchema)
                return std::nullopt;

            const auto revision = root->getString("coretraceCompiler");
            const auto llvmVersion = root->getString("llvm");
            if (!revision || *revision != cachePaths.coretraceCompilerRevision || !llvmVersion ||
                *llvmVersion != kLLVMVersion)
                return std::nullopt;

            const auto* sourceValue = root->get("source");
            if (!sourceValue)
                return std::nullopt;
            const auto sourceSnapshot = decodeSnapshot(*sourceValue);
            if (!sourceSnapshot || !isSnapshotCurrent(*sourceSnapshot))
                return std::nullopt;

            const auto* depsArray = root->getArray("dependencies");
            if (!depsArray)
                return std::nullopt;
            for (const auto& depValue : *depsArray)
            {
                const auto depSnapshot = decodeSnapshot(depValue);
                if (!depSnapshot || !isSnapshotCurrent(*depSnapshot))
                    return std::nullopt;
            }

            std::string llvmBitcode;
            (void)readTextFile(cachePaths.bcFile, llvmBitcode);

            std::string llvmIR;
            (void)readTextFile(cachePaths.irFile, llvmIR);
            if (llvmBitcode.empty() && llvmIR.empty())
                return std::nullopt;

            CompileIRCachePayload payload;
            payload.llvmBitcode = std::move(llvmBitcode);
            payload.llvmIR = std::move(llvmIR);
            if (const auto diagnostics = root->getString("diagnostics"))
                payload.diagnostics = diagnostics->str();
            return payload;
        }

        static bool storeCompileIRCachePayload(const CompileIRCachePaths& cachePaths,
                                               const FileSnapshot& sourceSnapshot,
                                               const std::vector<FileSnapshot>& dependencySnapshots,
                                               const std::string& diagnostics,
                                               const std::string& llvmIR,
                                               const std::string& llvmBitcode)
        {
            if (!cachePaths.enabled)
                return false;
            if (dependencySnapshots.empty())
                return false;
            if (!ensureDirectoryExists(cachePaths.directory))
                return false;

            llvm::json::Array dependenciesArray;
            for (const FileSnapshot& dependency : dependencySnapshots)
                dependenciesArray.push_back(encodeSnapshot(dependency));

            llvm::json::Object root;
            root["schema"] = kCompileIRCacheSchema;
            root["coretraceCompiler"] = cachePaths.coretraceCompilerRevision;
            root["llvm"] = kLLVMVersion;
            root["source"] = encodeSnapshot(sourceSnapshot);
            root["dependencies"] = std::move(dependenciesArray);
            root["diagnostics"] = diagnostics;

            std::string metadataText;
            llvm::raw_string_ostream metadataStream(metadataText);
            metadataStream << llvm::formatv("{0:2}", llvm::json::Value(std::move(root)));
            metadataStream.flush();

            if (!llvmBitcode.empty() && !writeTextFile(cachePaths.bcFile, llvmBitcode))
                return false;
            if (!writeTextFile(cachePaths.irFile, llvmIR))
                return false;
            if (!writeTextFile(cachePaths.metaFile, metadataText))
                return false;
            return true;
        }

        static std::optional<std::vector<FileSnapshot>>
        buildDependencySnapshots(const std::vector<std::string>& dependencies)
        {
            std::vector<FileSnapshot> snapshots;
            snapshots.reserve(dependencies.size());
            for (const std::string& dependencyPath : dependencies)
            {
                const auto snapshot = captureFileSnapshot(dependencyPath);
                if (!snapshot)
                    return std::nullopt;
                snapshots.push_back(*snapshot);
            }
            return snapshots;
        }

        static void appendDependencyCaptureArgs(std::vector<std::string>& args,
                                                const std::filesystem::path& depFile)
        {
            args.push_back("-MMD");
            args.push_back("-MF");
            args.push_back(depFile.string());
            args.push_back("-MT");
            args.push_back("coretrace_compile_ir_cache_target");
        }

        static bool resolveDumpIRPath(const AnalysisConfig& config, const std::string& inputPath,
                                      const std::filesystem::path& baseDir,
                                      std::filesystem::path& outPath, std::string& error)
        {
            if (config.dumpIRPath.empty())
                return false;

            std::filesystem::path dumpPath(config.dumpIRPath);
            if (dumpPath.is_relative() && !baseDir.empty())
                dumpPath = baseDir / dumpPath;

            if (config.dumpIRIsDir)
            {
                std::filesystem::path baseName = std::filesystem::path(inputPath).filename();
                std::string outName = baseName.empty() ? "module" : baseName.string();
                outPath = dumpPath / (outName + ".ll");
                // An input whose file name another input has too was given a file of its own.
                if (config.dumpIRNames)
                {
                    const auto own = config.dumpIRNames->find(inputPath);
                    if (own != config.dumpIRNames->end())
                        outPath = dumpPath / own->second;
                }
            }
            else
            {
                outPath = dumpPath;
            }

            std::filesystem::path parentDir = outPath.parent_path();
            if (!parentDir.empty())
            {
                std::error_code ec;
                std::filesystem::create_directories(parentDir, ec);
                if (ec)
                {
                    error = "Failed to create IR dump directory: " + parentDir.string();
                    return false;
                }
            }

            std::error_code absErr;
            std::filesystem::path inputAbs = std::filesystem::absolute(inputPath, absErr);
            std::filesystem::path outputAbs = std::filesystem::absolute(outPath, absErr);
            if (!absErr && inputAbs == outputAbs)
            {
                error =
                    "Refusing to overwrite input file with --dump-ir output: " + outPath.string();
                return false;
            }

            return true;
        }

        static bool dumpModuleIR(const llvm::Module& module, const std::string& inputPath,
                                 const AnalysisConfig& config, const std::filesystem::path& baseDir,
                                 std::string& error)
        {
            if (config.dumpIRPath.empty())
                return true;

            std::filesystem::path outPath;
            if (!resolveDumpIRPath(config, inputPath, baseDir, outPath, error))
                return false;

            // One input writes each file, whichever load at once: an argument that names the
            // file of another argument leaves its IR to that one, and an argument given twice
            // writes it once.
            if (config.dumpIRWriters)
            {
                DumpIRWriters& writers = *config.dumpIRWriters;
                if (writers.left.contains(inputPath))
                    return true;
                const std::lock_guard<std::mutex> lock(writers.mutex);
                if (!writers.written.insert(outPath.string()).second)
                    return true;
            }

            std::error_code ec;
            llvm::raw_fd_ostream os(outPath.string(), ec, llvm::sys::fs::OF_Text);
            if (ec)
            {
                error =
                    "Failed to write IR dump file: " + outPath.string() + " (" + ec.message() + ")";
                return false;
            }
            module.print(os, nullptr);
            os.flush();
            if (config.timing)
                coretrace::log(coretrace::Level::Info, "IR of {} dumped to {}\n", inputPath,
                               outPath.string());
            return true;
        }

        bool buildCompileArgs(const std::string& filename, const std::string& inputPath,
                              LanguageType language, const AnalysisConfig& config,
                              std::vector<std::string>& args, std::string& workingDir,
                              std::string& error)
        {
            const CompileCommand* command = nullptr;
            if (config.compilationDatabase)
            {
                command = config.compilationDatabase->findCommandForFile(inputPath);
            }

            if (command)
            {
                args = command->arguments;
                workingDir = command->directory;
                if (config.compdbFast)
                    applyCompdbFastMode(args);
            }
            else
            {
                if (config.requireCompilationDatabase)
                {
                    error = "No compile command found for: " + filename;
                    if (config.compilationDatabase &&
                        !config.compilationDatabase->sourcePath().empty())
                    {
                        error += " in " + config.compilationDatabase->sourcePath();
                    }
                    return false;
                }
                args.clear();
                args.push_back("-emit-llvm");
                args.push_back("-S");
                args.push_back("-g");
                if (language == LanguageType::CXX)
                {
                    args.push_back("-x");
                    args.push_back("c++");
                    args.push_back("-std=gnu++20");
                }
            }

            for (const auto& extraArg : config.extraCompileArgs)
            {
                args.push_back(extraArg);
            }

            appendIfMissing(args, "-emit-llvm");
            appendIfMissing(args, "-S");
            if (!hasDebugFlag(args))
                args.push_back("-g");
            appendIfMissing(args, "-fno-discard-value-names");
            const bool useAbsolutePath = (command != nullptr);
            args.push_back(useAbsolutePath ? inputPath : filename);
            return true;
        }

        class ScopedFileCleanup
        {
          public:
            explicit ScopedFileCleanup(const std::filesystem::path& path) : path_(path) {}

            ~ScopedFileCleanup()
            {
                std::error_code ec;
                if (!path_.empty())
                    std::filesystem::remove(path_, ec);
            }

          private:
            std::filesystem::path path_;
        };
    } // namespace

    static std::string extractExtension(const std::string& path)
    {
        const auto pos = path.find_last_of('.');
        if (pos == std::string::npos || pos + 1 >= path.size())
            return {};
        return path.substr(pos + 1);
    }

    static std::string lowercaseCopy(std::string value)
    {
        std::transform(value.begin(), value.end(), value.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        return value;
    }

    LanguageType detectFromExtension(const std::string& path)
    {
        const std::string rawExt = extractExtension(path);
        if (rawExt.empty())
            return LanguageType::Unknown;

        // Preserve historic ".C" semantics as C++ while still matching lower-case variants.
        if (rawExt == "C")
            return LanguageType::CXX;

        const std::string ext = lowercaseCopy(rawExt);

        if (ext == "ll" || ext == "bc")
            return LanguageType::LLVM_IR;

        if (ext == "c")
            return LanguageType::C;

        if (ext == "cpp" || ext == "cc" || ext == "cxx" || ext == "c++" || ext == "cp")
            return LanguageType::CXX;

        return LanguageType::Unknown;
    }

    LanguageType detectLanguageFromFile(const std::string& path, llvm::LLVMContext&)
    {
        return detectFromExtension(path);
    }

    ModuleLoadResult loadModuleForAnalysis(const std::string& filename,
                                           const AnalysisConfig& config, llvm::LLVMContext& ctx,
                                           llvm::SMDiagnostic& err)
    {
        return detail::loadModuleForAnalysis(filename, config, ctx, err,
                                             kCoretraceCompilerRevision);
    }

    ModuleLoadResult detail::loadModuleForAnalysis(const std::string& filename,
                                                   const AnalysisConfig& config,
                                                   llvm::LLVMContext& ctx, llvm::SMDiagnostic& err,
                                                   llvm::StringRef coretraceCompilerRevision)
    {
        using ctrace::stack::analyzer::ScopedHotspot;
        ModuleLoadResult result;
        const ScopedHotspot totalHotspot(config.timing, "input.load_module.total");
        // A relative input resolves from the directory the analysis started in.
        std::error_code cwdErr;
        const std::filesystem::path baseDir = config.inputBaseDir.empty()
                                                  ? std::filesystem::current_path(cwdErr)
                                                  : std::filesystem::path(config.inputBaseDir);
        const std::string inputPath = makeAbsolutePathFrom(filename, baseDir.string());
        using Clock = std::chrono::steady_clock;
        auto compileStart = Clock::now();
        {
            const ScopedHotspot hotspot(config.timing, "input.detect_language");
            result.language = detectLanguageFromFile(inputPath, ctx);
        }

        if (result.language == LanguageType::Unknown)
        {
            result.error = "Unsupported input file type: " + filename + "\n";
            return result;
        }

        if (result.language != LanguageType::LLVM_IR)
        {
            std::vector<std::string> args;
            std::string workingDir;
            std::string compileError;
            std::string compileDiagnosticsText;
            bool compileArgsReady = false;
            {
                const ScopedHotspot hotspot(config.timing, "input.build_compile_args");
                compileArgsReady = buildCompileArgs(filename, inputPath, result.language, config,
                                                    args, workingDir, compileError);
            }
            if (!compileArgsReady)
            {
                result.error = compileError + "\n";
                return result;
            }

            if (config.timing)
                coretrace::log(coretrace::Level::Info, "Compiling {}...\n", filename);
            const bool preferBitcodeCompile = (config.compileIRFormat == CompileIRFormat::BC);
            const CompileIRCachePaths cachePaths = buildCompileIRCachePaths(
                config, inputPath, result.language, args, workingDir, coretraceCompilerRevision);

            std::error_code tempDirErr;
            std::filesystem::path tempDir = std::filesystem::temp_directory_path(tempDirErr);
            if (tempDirErr)
                tempDir = std::filesystem::path(".");
            const std::string tempBitcodeName =
                "coretrace-compile-ir-" +
                md5Hex(filename + "|" + std::to_string(compileStart.time_since_epoch().count())) +
                ".bc";
            const std::filesystem::path tempBitcodePath = tempDir / tempBitcodeName;
            const ScopedFileCleanup tempBitcodeCleanup(tempBitcodePath);
            const std::vector<std::string> bitcodeArgs =
                buildBitcodeCompileArgs(args, tempBitcodePath);

            // A compile command's relative paths are relative to its directory: compile there,
            // even when the current directory also resolves them, to another header.
            auto compileInWorkingDir =
                [&](const std::vector<std::string>& compileArgs,
                    compilerlib::OutputMode outputMode) -> std::optional<compilerlib::CompileResult>
            {
                std::vector<std::string> argsInWorkingDir;
                argsInWorkingDir.reserve(compileArgs.size() + 2);
                if (!workingDir.empty())
                {
                    // coretrace-compiler reports a directory it cannot enter, yet compiles to
                    // memory all the same: the compilation fails here instead.
                    std::error_code directoryError;
                    if (!std::filesystem::is_directory(workingDir, directoryError))
                    {
                        result.error =
                            "Failed to change working directory to: " + workingDir + "\n";
                        return std::nullopt;
                    }
                    argsInWorkingDir.push_back("-working-directory");
                    argsInWorkingDir.push_back(workingDir);
                }
                argsInWorkingDir.insert(argsInWorkingDir.end(), compileArgs.begin(),
                                        compileArgs.end());

                std::shared_lock<std::shared_mutex> shared(gCompileInvokeMutex, std::defer_lock);
                std::unique_lock<std::shared_mutex> alone(gCompileInvokeMutex, std::defer_lock);
                // After the locks: it ends before the one it was taken under is released.
                std::optional<ProcessDirectoryScope> processDirectory;
                if (compilesAlone(compileArgs))
                {
                    alone.lock();
                    processDirectory.emplace();
                }
                else
                    shared.lock();
                const ScopedHotspot hotspot(config.timing, workingDir.empty()
                                                               ? "input.compiler.invoke"
                                                               : "input.compiler.invoke.cwd");
                return compilerlib::compile(argsInWorkingDir, outputMode);
            };

            if (cachePaths.enabled)
            {
                auto cached = [&]() -> std::optional<CompileIRCachePayload>
                {
                    const ScopedHotspot hotspot(config.timing, "input.cache.lookup.compile");
                    return loadCompileIRCachePayload(cachePaths);
                }();
                if (cached)
                {
                    if (config.timing)
                        coretrace::log(coretrace::Level::Info, "Compilation cache hit for {}\n",
                                       filename);

                    compileDiagnosticsText = cached->diagnostics;
                    if (!compileDiagnosticsText.empty() && !config.quiet)
                        logText(coretrace::Level::Warn, compileDiagnosticsText);

                    const auto parseStart = Clock::now();
                    auto tryParseCachedBitcode = [&]()
                    {
                        if (result.module || cached->llvmBitcode.empty())
                            return;
                        auto bcBuffer = llvm::MemoryBuffer::getMemBufferCopy(
                            llvm::StringRef(cached->llvmBitcode.data(), cached->llvmBitcode.size()),
                            "cached_ir_bc");
                        auto bitcodeModule = [&]()
                        {
                            const ScopedHotspot hotspot(config.timing,
                                                        "input.cache.parse_bitcode_payload");
                            return llvm::parseBitcodeFile(bcBuffer->getMemBufferRef(), ctx);
                        }();
                        if (bitcodeModule)
                        {
                            result.module = std::move(*bitcodeModule);
                            if (config.timing)
                            {
                                const auto parseEnd = Clock::now();
                                const auto ms =
                                    std::chrono::duration_cast<std::chrono::milliseconds>(
                                        parseEnd - parseStart)
                                        .count();
                                coretrace::log(coretrace::Level::Info,
                                               "Bitcode parse done in {} ms\n", ms);
                            }
                            return;
                        }
                        if (config.timing)
                        {
                            std::string bitcodeError = llvm::toString(bitcodeModule.takeError());
                            coretrace::log(coretrace::Level::Warn,
                                           "Compilation cache bitcode invalid for {}; "
                                           "falling back to textual IR ({})\n",
                                           filename, bitcodeError);
                        }
                    };
                    auto tryParseCachedTextIR = [&]()
                    {
                        if (result.module || cached->llvmIR.empty())
                            return;
                        auto buffer = llvm::MemoryBuffer::getMemBuffer(cached->llvmIR, "cached_ir");
                        llvm::SMDiagnostic diag;
                        {
                            const ScopedHotspot hotspot(config.timing,
                                                        "input.cache.parse_text_payload");
                            result.module = llvm::parseIR(buffer->getMemBufferRef(), diag, ctx);
                        }
                        if (config.timing)
                        {
                            const auto parseEnd = Clock::now();
                            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                parseEnd - parseStart)
                                                .count();
                            coretrace::log(coretrace::Level::Info, "IR parse done in {} ms\n", ms);
                        }
                    };

                    if (preferBitcodeCompile)
                    {
                        tryParseCachedBitcode();
                        tryParseCachedTextIR();
                    }
                    else
                    {
                        tryParseCachedTextIR();
                        tryParseCachedBitcode();
                    }

                    if (result.module)
                    {
                        if (!compileDiagnosticsText.empty())
                        {
                            result.frontendDiagnostics = collectFrontendDiagnostics(
                                compileDiagnosticsText, *result.module, filename);
                        }

                        bool dumpOk = false;
                        {
                            const ScopedHotspot hotspot(config.timing, "input.dump_module_ir");
                            dumpOk = dumpModuleIR(*result.module, filename, config, baseDir,
                                                  result.error);
                        }
                        if (!dumpOk)
                            return result;
                        return result;
                    }

                    if (config.timing)
                    {
                        coretrace::log(coretrace::Level::Warn,
                                       "Compilation cache entry invalid for {}; recompiling\n",
                                       filename);
                    }
                    result.module.reset();
                }
                else if (config.timing)
                {
                    coretrace::log(coretrace::Level::Info, "Compilation cache miss for {}\n",
                                   filename);
                }
            }

            bool compiledViaBitcode = false;
            std::optional<compilerlib::CompileResult> res;
            std::optional<FileSnapshot> sourceSnapshot;
            std::optional<std::vector<FileSnapshot>> dependencySnapshots;
            if (cachePaths.enabled && ensureDirectoryExists(cachePaths.directory))
            {
                std::error_code removeErr;
                std::filesystem::remove(cachePaths.depFile, removeErr);
                std::vector<std::string> cacheCompileArgs =
                    preferBitcodeCompile ? bitcodeArgs : args;
                appendDependencyCaptureArgs(cacheCompileArgs, cachePaths.depFile);

                res = compileInWorkingDir(cacheCompileArgs,
                                          preferBitcodeCompile ? compilerlib::OutputMode::ToFile
                                                               : compilerlib::OutputMode::ToMemory);

                if (preferBitcodeCompile && (!res || !res->success))
                {
                    auto fallbackResult =
                        compileInWorkingDir(args, compilerlib::OutputMode::ToMemory);
                    if (fallbackResult)
                        res = std::move(fallbackResult);
                }
                else
                {
                    compiledViaBitcode = preferBitcodeCompile;
                    const auto dependencies = [&]()
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.cache.parse_dependencies");
                        return parseDepfileDependencies(cachePaths.depFile, workingDir);
                    }();
                    const std::string& sourcePath = inputPath;
                    sourceSnapshot = [&]() -> std::optional<FileSnapshot>
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.cache.capture_source_snapshot");
                        return captureFileSnapshot(sourcePath);
                    }();
                    if (dependencies && sourceSnapshot)
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.cache.build_dependency_snapshots");
                        dependencySnapshots = buildDependencySnapshots(*dependencies);
                    }
                }
            }
            else
            {
                res = compileInWorkingDir(preferBitcodeCompile ? bitcodeArgs : args,
                                          preferBitcodeCompile ? compilerlib::OutputMode::ToFile
                                                               : compilerlib::OutputMode::ToMemory);
                if (res && res->success)
                {
                    compiledViaBitcode = preferBitcodeCompile;
                }
                else if (preferBitcodeCompile)
                {
                    auto fallbackResult =
                        compileInWorkingDir(args, compilerlib::OutputMode::ToMemory);
                    if (fallbackResult)
                        res = std::move(fallbackResult);
                }
            }

            if (!res)
                return result;

            if (!res->success)
            {
                result.error = "Compilation failed:\n" + res->diagnostics + '\n';
                return result;
            }
            if (!res->diagnostics.empty() && !config.quiet)
            {
                logText(coretrace::Level::Warn, res->diagnostics);
            }
            compileDiagnosticsText = res->diagnostics;

            if (config.timing)
            {
                auto compileEnd = Clock::now();
                auto ms =
                    std::chrono::duration_cast<std::chrono::milliseconds>(compileEnd - compileStart)
                        .count();
                coretrace::log(coretrace::Level::Info, "Compilation done in {} ms\n", ms);
            }

            std::string llvmIRForCache;
            std::string llvmBitcodeForCache;
            if (compiledViaBitcode)
            {
                if (readTextFile(tempBitcodePath, llvmBitcodeForCache) &&
                    !llvmBitcodeForCache.empty())
                {
                    const auto parseStart = Clock::now();
                    auto bcBuffer = llvm::MemoryBuffer::getMemBufferCopy(
                        llvm::StringRef(llvmBitcodeForCache.data(), llvmBitcodeForCache.size()),
                        "compiled_bc");
                    auto bitcodeModule = [&]()
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.compile.parse_bitcode_output");
                        return llvm::parseBitcodeFile(bcBuffer->getMemBufferRef(), ctx);
                    }();
                    if (bitcodeModule)
                    {
                        result.module = std::move(*bitcodeModule);
                        if (config.timing)
                        {
                            const auto parseEnd = Clock::now();
                            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                parseEnd - parseStart)
                                                .count();
                            coretrace::log(coretrace::Level::Info, "Bitcode parse done in {} ms\n",
                                           ms);
                        }
                    }
                    else if (config.timing)
                    {
                        std::string bitcodeError = llvm::toString(bitcodeModule.takeError());
                        coretrace::log(coretrace::Level::Warn,
                                       "Bitcode output invalid for {}; "
                                       "falling back to textual IR ({})\n",
                                       filename, bitcodeError);
                    }
                }
                else if (config.timing)
                {
                    coretrace::log(coretrace::Level::Warn,
                                   "Missing bitcode output for {}; falling back to textual IR\n",
                                   filename);
                }
            }

            if (!result.module)
            {
                if (compiledViaBitcode)
                {
                    auto textFallback =
                        compileInWorkingDir(args, compilerlib::OutputMode::ToMemory);
                    if (!textFallback)
                        return result;
                    res = std::move(textFallback);
                    if (!res->success)
                    {
                        result.error = "Compilation failed:\n" + res->diagnostics + '\n';
                        return result;
                    }
                    if (!res->diagnostics.empty() && !config.quiet)
                        logText(coretrace::Level::Warn, res->diagnostics);
                    compileDiagnosticsText = res->diagnostics;
                }

                if (res->llvmIR.empty())
                {
                    result.error = "No LLVM IR produced by compilerlib::compile\n";
                    return result;
                }

                llvmIRForCache = res->llvmIR;
                auto buffer = llvm::MemoryBuffer::getMemBuffer(llvmIRForCache, "in_memory_ll");

                llvm::SMDiagnostic diag;
                const auto parseStart = Clock::now();
                {
                    const ScopedHotspot hotspot(config.timing, "input.compile.parse_text_output");
                    result.module = llvm::parseIR(buffer->getMemBufferRef(), diag, ctx);
                }
                if (config.timing)
                {
                    const auto parseEnd = Clock::now();
                    const auto ms =
                        std::chrono::duration_cast<std::chrono::milliseconds>(parseEnd - parseStart)
                            .count();
                    coretrace::log(coretrace::Level::Info, "IR parse done in {} ms\n", ms);
                }

                if (!result.module)
                {
                    std::string msg;
                    llvm::raw_string_ostream os(msg);
                    diag.print("in_memory_ll", os);
                    result.error = "Failed to parse in-memory LLVM IR:\n" + os.str();
                    return result;
                }
            }
            if (!compileDiagnosticsText.empty())
            {
                result.frontendDiagnostics =
                    collectFrontendDiagnostics(compileDiagnosticsText, *result.module, filename);
            }

            if (cachePaths.enabled && sourceSnapshot && dependencySnapshots)
            {
                if (llvmBitcodeForCache.empty())
                {
                    llvm::raw_string_ostream bitcodeStream(llvmBitcodeForCache);
                    llvm::WriteBitcodeToFile(*result.module, bitcodeStream);
                    bitcodeStream.flush();
                }

                const bool stored = [&]()
                {
                    const ScopedHotspot hotspot(config.timing, "input.cache.store_compile");
                    return storeCompileIRCachePayload(cachePaths, *sourceSnapshot,
                                                      *dependencySnapshots, compileDiagnosticsText,
                                                      llvmIRForCache, llvmBitcodeForCache);
                }();
                if (config.timing && stored)
                {
                    coretrace::log(coretrace::Level::Info,
                                   "Stored compilation cache entry for {}\n", filename);
                }
            }
            if (cachePaths.enabled)
            {
                std::error_code removeErr;
                std::filesystem::remove(cachePaths.depFile, removeErr);
            }

            bool dumpOk = false;
            {
                const ScopedHotspot hotspot(config.timing, "input.dump_module_ir");
                dumpOk = dumpModuleIR(*result.module, filename, config, baseDir, result.error);
            }
            if (!dumpOk)
                return result;

            return result;
        }

        const std::string inputExt = lowercaseCopy(extractExtension(filename));
        const bool isTextIRInput = (inputExt == "ll");
        const std::string cacheWorkingDir =
            cwdErr ? std::string() : baseDir.lexically_normal().generic_string();
        const CompileIRCachePaths cachePaths =
            isTextIRInput ? buildCompileIRCachePaths(config, inputPath, result.language, {},
                                                     cacheWorkingDir, coretraceCompilerRevision)
                          : CompileIRCachePaths{};

        if (isTextIRInput && cachePaths.enabled)
        {
            auto cached = [&]() -> std::optional<CompileIRCachePayload>
            {
                const ScopedHotspot hotspot(config.timing, "input.cache.lookup_ir_input");
                return loadCompileIRCachePayload(cachePaths);
            }();
            if (cached)
            {
                if (config.timing)
                    coretrace::log(coretrace::Level::Info, "IR parse cache hit for {}\n", filename);

                const auto cacheParseStart = Clock::now();
                if (!cached->llvmBitcode.empty())
                {
                    auto bcBuffer = llvm::MemoryBuffer::getMemBufferCopy(
                        llvm::StringRef(cached->llvmBitcode.data(), cached->llvmBitcode.size()),
                        "cached_input_ir_bc");
                    auto bitcodeModule = [&]()
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.cache.parse_bitcode_ir_input");
                        return llvm::parseBitcodeFile(bcBuffer->getMemBufferRef(), ctx);
                    }();
                    if (bitcodeModule)
                    {
                        result.module = std::move(*bitcodeModule);
                        if (config.timing)
                        {
                            const auto cacheParseEnd = Clock::now();
                            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                                cacheParseEnd - cacheParseStart)
                                                .count();
                            coretrace::log(coretrace::Level::Info, "Bitcode parse done in {} ms\n",
                                           ms);
                        }
                    }
                    else if (config.timing)
                    {
                        std::string bitcodeError = llvm::toString(bitcodeModule.takeError());
                        coretrace::log(coretrace::Level::Warn,
                                       "IR parse cache bitcode invalid for {}; "
                                       "falling back to textual IR ({})\n",
                                       filename, bitcodeError);
                    }
                }

                if (!result.module && !cached->llvmIR.empty())
                {
                    auto buffer =
                        llvm::MemoryBuffer::getMemBuffer(cached->llvmIR, "cached_input_ir");
                    llvm::SMDiagnostic diag;
                    {
                        const ScopedHotspot hotspot(config.timing,
                                                    "input.cache.parse_text_ir_input");
                        result.module = llvm::parseIR(buffer->getMemBufferRef(), diag, ctx);
                    }
                    if (config.timing)
                    {
                        const auto cacheParseEnd = Clock::now();
                        const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                            cacheParseEnd - cacheParseStart)
                                            .count();
                        coretrace::log(coretrace::Level::Info, "IR parse done in {} ms\n", ms);
                    }
                }

                if (result.module)
                {
                    bool dumpOk = false;
                    {
                        const ScopedHotspot hotspot(config.timing, "input.dump_module_ir");
                        dumpOk =
                            dumpModuleIR(*result.module, filename, config, baseDir, result.error);
                    }
                    if (!dumpOk)
                        return result;
                    return result;
                }

                if (config.timing)
                {
                    coretrace::log(coretrace::Level::Warn,
                                   "IR parse cache entry invalid for {}; reparsing input\n",
                                   filename);
                }
                result.module.reset();
            }
            else if (config.timing)
            {
                coretrace::log(coretrace::Level::Info, "IR parse cache miss for {}\n", filename);
            }
        }

        if (config.timing)
            coretrace::log(coretrace::Level::Info, "Parsing IR {}...\n", filename);
        const auto parseStart = Clock::now();
        {
            const ScopedHotspot hotspot(config.timing, "input.parse_ir_file");
            result.module = llvm::parseIRFile(inputPath, err, ctx);
        }
        if (config.timing)
        {
            const auto parseEnd = Clock::now();
            const auto ms =
                std::chrono::duration_cast<std::chrono::milliseconds>(parseEnd - parseStart)
                    .count();
            coretrace::log(coretrace::Level::Info, "IR parse done in {} ms\n", ms);
        }
        if (result.module)
        {
            if (isTextIRInput && cachePaths.enabled)
            {
                if (const auto sourceSnapshot = captureFileSnapshot(inputPath))
                {
                    std::string sourceIR;
                    (void)readTextFile(inputPath, sourceIR);

                    // The order of each value's uses is written too. Some analyses depend on it:
                    // the first match of a walk, the order of a variable's reports. The reader
                    // otherwise rebuilds that order its own way, and a run that reads the cache
                    // would not walk the uses as the run that parsed the text did.
                    std::string llvmBitcode;
                    llvm::raw_string_ostream bitcodeStream(llvmBitcode);
                    llvm::WriteBitcodeToFile(*result.module, bitcodeStream,
                                             /*ShouldPreserveUseListOrder=*/true);
                    bitcodeStream.flush();

                    std::vector<FileSnapshot> dependencySnapshots;
                    dependencySnapshots.push_back(*sourceSnapshot);
                    const bool stored = [&]()
                    {
                        const ScopedHotspot hotspot(config.timing, "input.cache.store_ir_parse");
                        return storeCompileIRCachePayload(cachePaths, *sourceSnapshot,
                                                          dependencySnapshots, "", sourceIR,
                                                          llvmBitcode);
                    }();
                    if (config.timing && stored)
                    {
                        coretrace::log(coretrace::Level::Info,
                                       "Stored IR parse cache entry for {}\n", filename);
                    }
                }
            }

            bool dumpOk = false;
            {
                const ScopedHotspot hotspot(config.timing, "input.dump_module_ir");
                dumpOk = dumpModuleIR(*result.module, filename, config, baseDir, result.error);
            }
            if (!dumpOk)
                return result;
        }
        return result;
    }
} // namespace ctrace::stack::analysis
