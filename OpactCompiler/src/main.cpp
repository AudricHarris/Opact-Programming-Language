/**
 * @file main.cpp
 * @brief Command line entry point for the compiler.
 */

#include "Parser/CompilerPipeline.hpp"

#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>
#include <vector>

namespace {

bool endsWith(const std::string &str, const std::string &suffix) {
	if (str.length() < suffix.length()) return false;
	return str.compare(str.length() - suffix.length(), suffix.length(), suffix) == 0;
}

bool hasValidExt(const std::string &f) { return endsWith(f, ".op"); }

} // namespace

int main(int argc, char *argv[]) {
	if (argc < 2) {
		std::cerr << "Usage: opact [options] [files...]\n";
		std::cerr << "Options:\n";
		std::cerr << "\t--version\t   Show version information\n";
		return EXIT_FAILURE;
	}

	std::vector<std::string> inputs;
	for (int i = 1; i < argc; i++) {
		std::string arg = argv[i];
		if (arg == "--version") {
			std::cout << "opact [2026.11.21]\n";
			return EXIT_SUCCESS;
		}
		if (!arg.empty() && arg[0] == '-') {
			std::cerr << "Error: unknown option '" << arg << "'\n";
			return EXIT_FAILURE;
		}
		if (hasValidExt(arg)) {
			inputs.push_back(arg);
		} else {
			std::cerr << "Error: '" << arg << "' is not a .op source file\n";
			return EXIT_FAILURE;
		}
	}

	if (inputs.empty()) {
		std::cerr << "Error: No valid '.op' source files provided.\n";
		return EXIT_FAILURE;
	}

	auto start = std::chrono::high_resolution_clock::now();

	CompilerPipeline pipeline;
	for (const std::string &file : inputs) {
		std::cout << "Starting compilation entry point: " << file << "\n";
		pipeline.enqueueFile(file);
	}

	bool ok = pipeline.runPipeline();

	auto end = std::chrono::high_resolution_clock::now();
	std::chrono::duration<double, std::milli> time = end - start;
	double timeInMs = time.count();
	double parseMs = pipeline.parseMilliseconds();
	double tokensPerSec = parseMs > 0.0
		? (static_cast<double>(pipeline.nbtokens) / parseMs) * 1000.0
		: 0.0;

	std::cout << "Time        : " << timeInMs << " ms\n";
	std::cout << "Parse time  : " << parseMs << " ms\n";
	std::cout << "Tokens/s    : " << tokensPerSec << " tokens/s (lexing + parsing)\n";

	if (!ok) {
		std::cerr << "Compilation failed.\n";
		return EXIT_FAILURE;
	}
	return EXIT_SUCCESS;
}
