#include "Parser/CompilerPipeline.hpp"
#include "FileReader/FileReader.hpp"
#include "Lexer/Lexer.hpp"
#include "Parser/Parser.hpp"
#include "TypeChecker/TypeChecker.hpp"
#include "CodeGen/CodeGenerator.hpp"

#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Support/raw_ostream.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <process.h>
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace fs = std::filesystem;

namespace {

std::string trimLine(const std::string& s) {
	size_t start = s.find_first_not_of(" \t\r\n");
	if (start == std::string::npos) return "";
	size_t end = s.find_last_not_of(" \t\r\n");
	return s.substr(start, end - start + 1);
}

std::vector<std::string> depToLinkFlags(const std::string& dep) {
	if (dep == "raylib") {
		return {"-lraylib", "-lGL", "-lm", "-lpthread", "-ldl", "-lrt", "-lX11"};
	}
	if (dep == "glfw") return {"-lglfw"};
	if (dep == "gl")   return {"-lGL"};
	if (dep.size() >= 2 && dep.substr(dep.size() - 2) == ".o") return {dep};
	return {"-l" + dep};
}

std::string stripProjectComments(const std::string& src) {
	std::string out;
	out.reserve(src.size());
	for (size_t i = 0; i < src.size(); ) {
		if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '/') {
			while (i < src.size() && src[i] != '\n') ++i;
		} else if (i + 1 < src.size() && src[i] == '/' && src[i + 1] == '*') {
			i += 2;
			while (i + 1 < src.size() && !(src[i] == '*' && src[i + 1] == '/')) ++i;
			if (i + 1 < src.size()) i += 2;
		} else if (src[i] == '#') {
			while (i < src.size() && src[i] != '\n') ++i;
		} else {
			out.push_back(src[i++]);
		}
	}
	return out;
}

// Reads entries of the `dependencies { name = "..."; }` block.
// Returns false when the file has no dependencies block (old format).
bool parseProjectDependencies(const std::string& src, std::vector<std::string>& systemDeps) {
	size_t pos = src.find("dependencies");
	if (pos == std::string::npos) return false;
	if (pos > 0 && (std::isalnum(static_cast<unsigned char>(src[pos - 1])) || src[pos - 1] == '_'))
		return false;
	size_t after = pos + std::string("dependencies").size();
	if (after < src.size() && (std::isalnum(static_cast<unsigned char>(src[after])) || src[after] == '_'))
		return false;

	size_t open = src.find('{', after);
	if (open == std::string::npos) return false;
	int depth = 0;
	size_t end = open;
	for (; end < src.size(); ++end) {
		if (src[end] == '{') ++depth;
		else if (src[end] == '}') {
			--depth;
			if (depth == 0) break;
		}
	}
	if (depth != 0) return false;

	std::string block = src.substr(open + 1, end - open - 1);
	size_t i = 0;
	auto skipWs = [&]() {
		while (i < block.size() && std::isspace(static_cast<unsigned char>(block[i]))) ++i;
	};

	while (i < block.size()) {
		skipWs();
		if (i >= block.size()) break;
		if (block[i] == ';') { ++i; continue; }
		if (block[i] == '{') {
			// Skip a nested group such as package { ... } for now.
			int d = 0;
			while (i < block.size()) {
				if (block[i] == '{') ++d;
				else if (block[i] == '}') { --d; if (d == 0) { ++i; break; } }
				++i;
			}
			continue;
		}
		if (!std::isalpha(static_cast<unsigned char>(block[i])) && block[i] != '_') { ++i; continue; }
		size_t nameStart = i;
		while (i < block.size() && (std::isalnum(static_cast<unsigned char>(block[i])) || block[i] == '_')) ++i;
		std::string name = block.substr(nameStart, i - nameStart);
		skipWs();
		if (i >= block.size() || block[i] != '=') continue;
		++i;
		skipWs();
		if (i >= block.size() || block[i] != '"') continue;
		++i;
		size_t valStart = i;
		while (i < block.size() && block[i] != '"') ++i;
		std::string value = block.substr(valStart, i - valStart);
		if (i < block.size()) ++i;
		// Only system dependencies are supported for now. Package
		// dependencies will be fetched later.
		if (value == "system") systemDeps.push_back(name);
	}
	return true;
}

std::vector<std::string> loadProjectDepFlags(const std::string& sourceFilePath) {
	fs::path opmPath = fs::path(sourceFilePath).parent_path() / "Project.opm";
	std::ifstream in(opmPath);
	if (!in.is_open()) return {};

	std::string content((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
	std::string clean = stripProjectComments(content);

	std::vector<std::string> deps;
	if (!parseProjectDependencies(clean, deps)) {
		// Old format: one dependency name per line.
		size_t start = 0;
		while (start <= clean.size()) {
			size_t nl = clean.find('\n', start);
			std::string dep = trimLine(clean.substr(start, nl == std::string::npos ? std::string::npos : nl - start));
			if (!dep.empty()) deps.push_back(dep);
			if (nl == std::string::npos) break;
			start = nl + 1;
		}
	}

	std::vector<std::string> flags;
	for (const auto& dep : deps) {
		auto extra = depToLinkFlags(dep);
		flags.insert(flags.end(), extra.begin(), extra.end());
	}
	return flags;
}

// Runs a program without a shell. Returns true when the program exits with 0.
bool runProcess(const std::vector<std::string>& args) {
	if (args.empty()) return false;

#ifdef _WIN32
	std::vector<const char*> argv;
	argv.reserve(args.size() + 1);
	for (const auto& a : args) argv.push_back(a.c_str());
	argv.push_back(nullptr);
	intptr_t rc = _spawnvp(_P_WAIT, argv[0], argv.data());
	return rc == 0;
#else
	std::vector<char*> argv;
	argv.reserve(args.size() + 1);
	for (const auto& a : args) argv.push_back(const_cast<char*>(a.c_str()));
	argv.push_back(nullptr);

	pid_t pid = fork();
	if (pid < 0) return false;
	if (pid == 0) {
		execvp(argv[0], argv.data());
		_exit(127);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0) return false;
	return WIFEXITED(status) && WEXITSTATUS(status) == 0;
#endif
}

std::string executableExtension() {
#ifdef _WIN32
	return ".exe";
#else
	return ".x";
#endif
}

} // namespace

//--------------------------------------------------------------------------//
//  CompilerPipeline                                                        //
//--------------------------------------------------------------------------//

std::string CompilerPipeline::resolveImportPath(const std::string& path, const std::string& parentPath) {
	fs::path targetPath(path);
	if (!parentPath.empty() && targetPath.is_relative()) {
		fs::path parentDir = fs::path(parentPath).parent_path();
		return (parentDir / targetPath).lexically_normal().string();
	}
	return targetPath.lexically_normal().string();
}

void CompilerPipeline::enqueueFile(const std::string& path, const std::string& parentPath) {
	std::string canonicalString = resolveImportPath(path, parentPath);

	std::lock_guard<std::mutex> lock(this->queueMutex);
	if (this->visitedFiles.insert(canonicalString).second) {
		this->workQueue.push(canonicalString);
		this->cv.notify_one();
	}
	// Already queued/parsed: a shared import. Do nothing.
}

bool CompilerPipeline::runPipeline() {
	unsigned int threadCount = std::thread::hardware_concurrency();
	if (threadCount == 0) threadCount = 2;

	std::vector<std::thread> workers;
	workers.reserve(threadCount);
	for (unsigned int i = 0; i < threadCount; ++i) {
		workers.emplace_back(&CompilerPipeline::workerLoop, this);
	}
	for (auto& t : workers) {
		if (t.joinable()) t.join();
	}

	this->runTypeCheckingPass();
	return !this->failed_.load();
}

const Module* CompilerPipeline::getModuleByPath(const std::string& canonicalPath) const {
	auto it = parsedModules.find(canonicalPath);
	if (it != parsedModules.end()) return &it->second;
	return nullptr;
}

void CompilerPipeline::workerLoop() {
	while (true) {
		std::string fileToParse;
		{
			std::unique_lock<std::mutex> lock(this->queueMutex);
			this->cv.wait(lock, [this]() {
				return !this->workQueue.empty() || this->activeWorkers == 0;
			});

			if (this->workQueue.empty() && this->activeWorkers == 0) {
				this->cv.notify_all();
				return;
			}

			fileToParse = this->workQueue.front();
			this->workQueue.pop();
			this->activeWorkers++;
		}

		Module module = this->parseSingleFile(fileToParse);

		{
			std::lock_guard<std::mutex> lock(this->astMutex);
			this->parsedModules[fileToParse] = std::move(module);
		}

		{
			std::lock_guard<std::mutex> lock(this->queueMutex);
			this->activeWorkers--;
			this->cv.notify_all();
		}
	}
}

Module CompilerPipeline::parseSingleFile(const std::string& path) {
	std::optional<std::string> content = readFile(path.c_str());
	if (!content.has_value()) {
		this->failed_.store(true);
		return Module{ path, {}, nullptr };
	}

	const std::string& code = content.value();
	auto parseStart = std::chrono::steady_clock::now();

	Lexer l(code);
	std::vector<Token> codeTokenized = l.Tokenize();
	this->nbtokens += static_cast<int>(codeTokenized.size());

	Parser p(std::move(codeTokenized), path, this);
	ExprPtr file = p.parseModule();
	std::vector<std::string> imports = p.importFiles;

	auto parseEnd = std::chrono::steady_clock::now();
	this->parseMicroseconds_ += std::chrono::duration_cast<std::chrono::microseconds>(parseEnd - parseStart).count();

	if (p.failed) {
		this->failed_.store(true);
		return Module{ path, std::move(imports), nullptr };
	}

	return Module{ path, std::move(imports), std::move(file) };
}

namespace {

void rewriteSelfMembers(Expression* e, const std::unordered_map<std::string, std::string>& names) {
	if (!e) return;
	if (auto* n = dynamic_cast<MemberAccessExpr*>(e)) {
		if (auto* id = dynamic_cast<IdentifierExpr*>(n->object.get());
			id && (id->name == "self" || id->name == "this")) {
			auto it = names.find(n->memberName);
			if (it != names.end()) n->memberName = it->second;
		}
		rewriteSelfMembers(n->object.get(), names);
	} else if (auto* n = dynamic_cast<Block*>(e)) {
		for (auto& x : n->expressions) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<BinaryExpr*>(e)) {
		rewriteSelfMembers(n->left.get(), names);
		rewriteSelfMembers(n->right.get(), names);
	} else if (auto* n = dynamic_cast<UnaryExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<PostfixExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<BorrowExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<CallExpr*>(e)) {
		rewriteSelfMembers(n->callee.get(), names);
		for (auto& x : n->arguments) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<GenericCallExpr*>(e)) {
		rewriteSelfMembers(n->callee.get(), names);
		for (auto& x : n->arguments) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<StructCreateExpr*>(e)) {
		rewriteSelfMembers(n->structObj.get(), names);
		for (auto& x : n->arguments) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<CastExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<AssignExpr*>(e)) {
		rewriteSelfMembers(n->target.get(), names);
		rewriteSelfMembers(n->value.get(), names);
	} else if (auto* n = dynamic_cast<VarDeclExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<IfExpr*>(e)) {
		rewriteSelfMembers(n->condition.get(), names);
		rewriteSelfMembers(n->ifBranch.get(), names);
		if (n->elseBranch && *n->elseBranch) rewriteSelfMembers(n->elseBranch->get(), names);
	} else if (auto* n = dynamic_cast<WhileExpr*>(e)) {
		rewriteSelfMembers(n->condition.get(), names);
		rewriteSelfMembers(n->loopBranch.get(), names);
	} else if (auto* n = dynamic_cast<ForExpr*>(e)) {
		rewriteSelfMembers(n->itemDecl.get(), names);
		rewriteSelfMembers(n->iterable.get(), names);
		rewriteSelfMembers(n->body.get(), names);
	} else if (auto* n = dynamic_cast<LoopExpr*>(e)) {
		rewriteSelfMembers(n->loopBranch.get(), names);
	} else if (auto* n = dynamic_cast<ArrayIndexExpr*>(e)) {
		rewriteSelfMembers(n->array.get(), names);
		for (auto& x : n->indices) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<ArrayLiteralExpr*>(e)) {
		for (auto& x : n->elements) rewriteSelfMembers(x.get(), names);
	} else if (auto* n = dynamic_cast<ArrayAllocExpr*>(e)) {
		if (n->initExpr && *n->initExpr) rewriteSelfMembers(n->initExpr->get(), names);
	} else if (auto* n = dynamic_cast<YieldExpr*>(e)) {
		rewriteSelfMembers(n->expr.get(), names);
	} else if (auto* n = dynamic_cast<BreakExpr*>(e)) {
		if (n->value && *n->value) rewriteSelfMembers(n->value->get(), names);
	} else if (auto* n = dynamic_cast<ReturnExpr*>(e)) {
		if (n->value && *n->value) rewriteSelfMembers(n->value->get(), names);
	} else if (auto* n = dynamic_cast<MatchExpr*>(e)) {
		rewriteSelfMembers(n->scrutinee.get(), names);
		for (auto& arm : n->arms) {
			if (arm.guard && *arm.guard) rewriteSelfMembers(arm.guard->get(), names);
			rewriteSelfMembers(arm.body.get(), names);
		}
	} else if (auto* n = dynamic_cast<SwitchExpr*>(e)) {
		rewriteSelfMembers(n->value.get(), names);
		for (auto& c : n->cases) {
			for (auto& l : c.labels) rewriteSelfMembers(l.get(), names);
			rewriteSelfMembers(c.body.get(), names);
		}
	} else if (auto* n = dynamic_cast<FunctionDeclExpr*>(e)) {
		rewriteSelfMembers(n->body.get(), names);
	}
}

void normalizeModules(std::unordered_map<std::string, Module>& modules) {
	std::unordered_map<std::string, StructDeclExpr*> structs;
	std::vector<ImplDeclExpr*> impls;

	for (auto& [path, mod] : modules) {
		auto* block = dynamic_cast<Block*>(mod.astRoot.get());
		if (!block) continue;
		for (auto& e : block->expressions) {
			if (auto* s = dynamic_cast<StructDeclExpr*>(e.get())) structs[s->name] = s;
			else if (auto* im = dynamic_cast<ImplDeclExpr*>(e.get())) impls.push_back(im);
		}
	}

	std::unordered_set<std::string> visiting;
	std::function<void(StructDeclExpr&)> expand = [&](StructDeclExpr& s) {
		if (s.embeds.empty()) return;
		if (!visiting.insert(s.name).second) return;
		size_t insertedFields = 0;
		for (size_t i = 0; i < s.embeds.size(); ) {
			EmbedDecl emb = std::move(s.embeds[i]);
			auto it = structs.find(emb.typeName);
			if (it == structs.end() || it->second == &s) { ++i; continue; }
			StructDeclExpr& target = *it->second;
			expand(target);

			std::unordered_map<std::string, std::string> renameMap;
			std::unordered_map<std::string, bool> renamePublic;
			std::unordered_set<std::string> renameHasVis;
			for (const auto& r : emb.renames) {
				if (!r.newName.empty()) renameMap[r.originalName] = r.newName;
				if (r.hasVisibility) {
					renameHasVis.insert(r.originalName);
					renamePublic[r.originalName] = r.isPublic;
				}
			}
			auto visibilityFor = [&](const std::string& original, bool originalPublic) {
				if (renameHasVis.count(original)) return renamePublic[original];
				if (emb.hasVisibility) return emb.isPublic;
				return originalPublic;
			};

			std::vector<StructureField> embeddedFields;
			for (const auto& f : target.attributes) {
				StructureField nf = f.clone();
				auto rit = renameMap.find(f.name);
				if (rit != renameMap.end()) nf.name = rit->second;
				nf.isPublic = visibilityFor(f.name, f.isPublic);
				embeddedFields.push_back(std::move(nf));
			}
			size_t insertAt = emb.fieldInsertIndex + insertedFields;
		if (insertAt > s.attributes.size()) insertAt = s.attributes.size();
		insertedFields += embeddedFields.size();
		s.attributes.insert(s.attributes.begin() + static_cast<std::ptrdiff_t>(insertAt),
			std::make_move_iterator(embeddedFields.begin()),
			std::make_move_iterator(embeddedFields.end()));
			for (const auto& m : target.methods) {
				auto* mf = dynamic_cast<FunctionDeclExpr*>(m.get());
				if (!mf) continue;
				auto clone = m->clone();
				auto* nf = static_cast<FunctionDeclExpr*>(clone.get());
				auto rit = renameMap.find(mf->name);
				if (rit != renameMap.end()) nf->name = rit->second;
				nf->isPublic = visibilityFor(mf->name, mf->isPublic);
				rewriteSelfMembers(nf->body.get(), renameMap);
				s.methods.push_back(std::move(clone));
			}
			s.embeds.erase(s.embeds.begin() + static_cast<std::ptrdiff_t>(i));
		}
		visiting.erase(s.name);
	};
	for (auto& [name, s] : structs) expand(*s);

	// `Vec3 scale = {1, 1, 1};` becomes a structure literal for the field type.
	for (auto& [name, s] : structs) {
		for (auto& f : s->attributes) {
			if (!f.defaultVal || !*f.defaultVal) continue;
			if (f.type.type != DataType::Custom || f.type.isReference || !f.type.dim.empty()) continue;
			auto* arr = dynamic_cast<ArrayLiteralExpr*>(f.defaultVal->get());
			if (!arr || !structs.count(f.type.customTypeName)) continue;
			auto id = std::make_unique<IdentifierExpr>(f.type.customTypeName);
			auto sc = std::make_unique<StructCreateExpr>(std::move(id), std::move(arr->elements));
			sc->line = (*f.defaultVal)->line;
			sc->col = (*f.defaultVal)->col;
			f.defaultVal = std::move(sc);
		}
	}

	// `impl Player : Updatable { ... }` adds its methods to Player.
	// `impl Box<T> : Trait { ... }` adds them to the generic template.
	for (auto* im : impls) {
		auto it = structs.find(im->targetName);
		if (it == structs.end()) continue;
		StructDeclExpr& target = *it->second;
		if (!im->targetArgs.empty()) {
			if (!target.isGeneric() || target.typeParams.size() != im->targetArgs.size()) continue;
			bool allParams = true;
			for (size_t i = 0; i < target.typeParams.size(); ++i) {
				auto& a = im->targetArgs[i];
				if (a.type != DataType::Custom || !a.genericArgs.empty() ||
					a.dim.size() != 0 || a.isReference || a.customTypeName != target.typeParams[i]) {
					allParams = false;
					break;
				}
			}
			if (!allParams) continue;
			TypeDesc selfDesc;
			selfDesc.type = DataType::Custom;
			selfDesc.customTypeName = target.name;
			selfDesc.genericArgs = im->targetArgs;
			for (auto& m : im->methods) {
				if (!m) continue;
				auto clone = m->clone();
				// `Box` inside the impl means `Box<T>`.
				substituteExprTypeParams(clone.get(), {target.name}, {selfDesc});
				target.methods.push_back(std::move(clone));
			}
			continue;
		}
		for (auto& m : im->methods) {
			if (m) target.methods.push_back(m->clone());
		}
	}
}

} // namespace

void CompilerPipeline::runTypeCheckingPass() {
	struct Built { std::string llPath; bool hasMain = false; };
	std::unordered_map<std::string, Built> built;

	normalizeModules(parsedModules);

	// 1a) Type check every module first. This can complete structure
	// literals with default field values before any code generation runs.
	std::unordered_map<std::string, bool> typeOk;
	for (auto& [path, module] : parsedModules) {
		if (!module.astRoot) {
			this->failed_.store(true);
			typeOk[path] = false;
			continue;
		}

		TypeChecker t(this, path);
		t.initialize(module.astRoot);

		if (!t.correctCode) {
			t.ShowErrorCount();
			this->failed_.store(true);
			typeOk[path] = false;
			continue;
		}
		typeOk[path] = true;
	}

	// 1b) Generate one .ll file per module.
	for (auto& [path, module] : parsedModules) {
		if (!module.astRoot || !typeOk[path]) continue;

		llvm::LLVMContext llvmContext;
		CodeGenerator codegen(path, llvmContext);

		// Make the public functions and types of imported modules usable.
		// Visit transitive imports too, dependencies first, so types used in
		// an imported module's public API are declared before it.
		std::unordered_set<std::string> declaredImports;
		std::function<void(const std::string&, const std::string&)> declareImports =
			[&](const std::string& ownerPath, const std::string& imp) {
				std::string depPath = resolveImportPath(imp, ownerPath);
				if (!declaredImports.insert(depPath).second) return;
				const Module* dep = getModuleByPath(depPath);
				if (!dep || !dep->astRoot) return;
				for (const auto& sub : dep->modulePath)
					declareImports(depPath, sub);
				codegen.declareImportedDeclarations(dep->astRoot.get());
			};
		for (const auto& imp : module.modulePath) {
			declareImports(path, imp);
		}

		module.astRoot->accept(codegen);

		if (codegen.hasErrors()) {
			std::cerr << "Error: code generation failed for file: " << path << "\n";
			this->failed_.store(true);
			continue;
		}
		if (llvm::verifyModule(*codegen.getModule(), &llvm::errs())) {
			std::cerr << "Error: Generated LLVM module failed verification for file: " << path << "\n";
			this->failed_.store(true);
			continue;
		}

		std::string base = path;
		size_t dotPos = base.find_last_of('.');
		if (dotPos != std::string::npos) base = base.substr(0, dotPos);
		std::string llPath = base + ".ll";

		std::error_code ec;
		llvm::raw_fd_ostream dest(llPath, ec);
		if (ec) {
			std::cerr << "Could not open output file for LLVM IR: " << ec.message() << "\n";
			this->failed_.store(true);
			continue;
		}
		codegen.getModule()->print(dest, nullptr);
		dest.flush();

		llvm::Function* mainFn = codegen.getModule()->getFunction("main");
		built[path] = { llPath, mainFn && !mainFn->isDeclaration() };
	}

	// 2) Link: every module that defines Main becomes an executable,
	//    together with all the modules it (transitively) imports.
	for (auto& [path, b] : built) {
		if (!b.hasMain) continue;

		std::vector<std::string> files;
		std::unordered_set<std::string> seen;
		bool complete = true;

		std::function<void(const std::string&)> collect = [&](const std::string& p) {
			if (!seen.insert(p).second) return;
			auto it = built.find(p);
			if (it == built.end()) { complete = false; return; }
			files.push_back(it->second.llPath);
			for (const auto& imp : parsedModules.at(p).modulePath)
				collect(resolveImportPath(imp, p));
		};
		collect(path);

		if (!complete) {
			std::cerr << "Error: cannot link '" << path << "': an imported module failed to compile.\n";
			this->failed_.store(true);
			continue;
		}

		std::string exePath = path.substr(0, path.find_last_of('.')) + executableExtension();
		std::vector<std::string> args = {"clang", "-Wno-override-module"};
		for (const auto& f : files) args.push_back(f);
		args.push_back("-o");
		args.push_back(exePath);
		args.push_back("-lm");
		auto depFlags = loadProjectDepFlags(path);
		args.insert(args.end(), depFlags.begin(), depFlags.end());

		if (runProcess(args)) {
			std::cout << "Successfully compiled executable to: " << exePath << "\n";
		} else {
			std::cerr << "Error: Clang failed to compile the generated LLVM modules.\n";
			this->failed_.store(true);
		}
	}

	// 3) Clean up the intermediate .ll files.
	for (auto& [path, b] : built) std::remove(b.llPath.c_str());
}
