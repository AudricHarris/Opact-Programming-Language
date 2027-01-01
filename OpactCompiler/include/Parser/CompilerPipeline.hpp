#ifndef COMPILER_PIPELINE_HPP
#define COMPILER_PIPELINE_HPP

#include "Parser/Ast.hpp"
#include <atomic>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <queue>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

struct Module {
	std::string filePath;
	std::vector<std::string> modulePath;
	ExprPtr astRoot;
};

class CompilerPipeline {
public:
	std::atomic<int> nbtokens{0};

	// True if any parsing, type checking or code generation step failed.
	[[nodiscard]] bool hasErrors() const { return failed_.load(); }

	// Time spent in lexing + parsing (all worker threads combined).
	[[nodiscard]] double parseMilliseconds() const {
		return static_cast<double>(parseMicroseconds_.load()) / 1000.0;
	}

	// Resolves an import path relative to the file that imports it.
	static std::string resolveImportPath(const std::string& path, const std::string& parentPath = "");

	// Accepts imported path and optional parent file path to resolve relative imports.
	void enqueueFile(const std::string& path, const std::string& parentPath = "");

	// Runs the workers, type checking and code generation. Returns true on success.
	bool runPipeline();

	// Helper for TypeChecker to look up other modules.
	const Module* getModuleByPath(const std::string& canonicalPath) const;

private:
	std::mutex queueMutex;
	std::condition_variable cv;
	std::queue<std::string> workQueue;
	std::unordered_set<std::string> visitedFiles;
	int activeWorkers = 0;

	std::mutex astMutex;
	std::unordered_map<std::string, Module> parsedModules;

	std::atomic<bool> failed_{false};
	std::atomic<long long> parseMicroseconds_{0};

	void workerLoop();
	Module parseSingleFile(const std::string& path);
	void runTypeCheckingPass();
};

#endif // COMPILER_PIPELINE_HPP
