#ifndef CODE_GENERATOR_HPP
#define CODE_GENERATOR_HPP

//==========================================================================//
//  CodeGenerator.hpp  -  DECLARATIONS ONLY                                 //
//                                                                          //
//  File layout (see docs/ADDING_FEATURES.md):                              //
//    CodeGenerator.hpp   this file: the class + all declarations           //
//    StringUtil.*        literal helpers (unescape, \e, \x1b ...)          //
//    DynArray.*          '?'-dimension array descriptors                   //
//    Core/               types, scopes, functions, unsigned, lvalues       //
//    Visitors/           one file per group of AST nodes                   //
//    Builtins/           Printf, Range, Random, Read, Libc, Math ...       //
//==========================================================================//

#include "Parser/Ast.hpp"
#include "Parser/Parser.hpp"
#include "Parser/RangeUtil.hpp"
#include "Lexer/Lexer.hpp"

#include "DynArray.hpp"
#include "StringUtil.hpp"

#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/Intrinsics.h"
#include "llvm/IR/LLVMContext.h"
#include "llvm/IR/Module.h"
#include "llvm/IR/GlobalVariable.h"
#include "llvm/IR/Verifier.h"
#include <llvm/IR/DerivedTypes.h>

#include <algorithm>
#include <cstdint>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

//==========================================================================//
//  CodeGenerator                                                           //
//==========================================================================//
class CodeGenerator : public ASTVisitor {
public:
	struct EnumVariantInfo {
		std::string name;
		int tag = 0;
		std::vector<llvm::Type*> payloadTypes;
		std::vector<uint64_t> payloadOffsets;
	};
	struct EnumInfo {
		llvm::StructType* storageType = nullptr;
		uint64_t payloadBytes = 0;
		std::vector<EnumVariantInfo> variants;
	};

	// A builtin receives the call node, emits IR itself, and returns the
	// resulting value (nullptr for void / on error).
	using BuiltinHandler = std::function<llvm::Value*(CallExpr&)>;

	CodeGenerator(const std::string& moduleName, llvm::LLVMContext& ctx);

	llvm::Module* getModule() { return module.get(); }
	[[nodiscard]] bool hasErrors() const { return errorCount > 0; }

	//----------------------------------------------------------------------//
	//  Builtins API                                            [Builtins/] //
	//----------------------------------------------------------------------//
	void registerBuiltin(const std::string& name, BuiltinHandler handler);

	// Declares the C function lazily (only when first used) and coerces the
	// arguments to the declared parameter types.
	void registerExternal(const std::string& userName, const std::string& cName,
	                      llvm::Type* ret, std::vector<llvm::Type*> params,
	                      bool variadic = false);

	// Declares the public/exported structs, enums and functions of an imported
	// module so this module can use them. Call before visiting your AST.
	void declareImportedDeclarations(Expression* moduleRoot);

	//----------------------------------------------------------------------//
	//  Visitors                                         [Core/, Visitors/] //
	//----------------------------------------------------------------------//
	void visit(LiteralExpr& node) override;
	void visit(IdentifierExpr& node) override;
	void visit(VarDeclExpr& node) override;
	void visit(AssignExpr& node) override;
	void visit(PostfixExpr& node) override;
	void visit(BinaryExpr& node) override;
	void visit(UnaryExpr& node) override;
	void visit(CastExpr& node) override;
	void visit(Block& node) override;
	void visit(IfExpr& node) override;
	void visit(YieldExpr&) override;
	void visit(WhileExpr& node) override;
	void visit(ForExpr& node) override;
	void visit(LoopExpr& node) override;
	void visit(BreakExpr& node) override;
	void visit(ContinueExpr& node) override;
	void visit(ReturnExpr& node) override;
	void visit(FunctionDeclExpr& node) override;
	void visit(StructDeclExpr& node) override;
	void visit(TypeDeclExpr&) override {}
	void visit(TraitDeclExpr&) override {}
	void visit(ImplDeclExpr&) override {}
	void visit(StructCreateExpr&) override;
	void visit(MemberAccessExpr&) override;
	void visit(CallExpr& node) override;
	void visit(ImportExpr& node) override;
	void visit(BorrowExpr& node) override;
	void visit(ArrayIndexExpr& node) override;
	void visit(ArrayLiteralExpr& node) override;
	void visit(ArrayAllocExpr& node) override;
	void visit(EnumDeclExpr& node) override;
	void visit(EnumCreateExpr& node) override;
	void visit(EnumGetExpr& node) override;
	void visit(MatchExpr& node) override;
	void visit(SwitchExpr& node) override;

	// Not implemented yet
	void visit(GenericCallExpr& node) override;

private:
	//----------------------------------------------------------------------//
	//  Internal data types                                                 //
	//----------------------------------------------------------------------//
	struct VarInfo {
		llvm::Value* addr;
		llvm::Type* type;
		llvm::StructType* structType = nullptr;
		llvm::Type* pointee = nullptr; // set for references to non-struct types (what the pointer points at)
		bool isUnsigned = false;
		llvm::Value* ownedSlot = nullptr; // heap slot currently owned by this variable
		std::string traitName; // set when the variable has a trait type
	};


	struct LoopTargets { llvm::BasicBlock* breakBB; llvm::BasicBlock* continueBB; };
	struct StructInfo {
		llvm::StructType* type;
		std::vector<std::string> fieldNames;
		std::vector<bool> fieldIsRef;
		std::vector<llvm::Type*> fieldPointee;
		std::vector<bool> fieldIsUnsigned;
	};
	struct FnSign {
		std::vector<bool> paramUnsigned;
		bool retUnsigned = false;
	};

	std::vector<std::vector<llvm::Value*>> scopeCleanups;
	std::unordered_map<std::string, FnSign> fnSigns;

	void pushScope() { scopeCleanups.push_back({}); }
	void popScope();
	void registerCleanup(llvm::Value* slot);
	void emitCleanups(const std::vector<llvm::Value*>& slots, llvm::Value* keep);
	llvm::AllocaInst* createHeapSlot(const std::string& name);
	void transferHeapSlot(VarInfo* var, llvm::Value* slot);

	//----------------------------------------------------------------------//
	//  Builtins internals                                      [Builtins/] //
	//----------------------------------------------------------------------//
	void registerBuiltins();        // Builtins/Builtins.cpp: calls every module below
	// One register function per module (each lives in Builtins/<Module>.cpp):
	void registerFormatBuiltins();  // Printf, Println
	void registerRangeBuiltins();   // Range
	void registerRandomBuiltins();  // Random
	void registerReadBuiltins();    // Read
	void registerLibcBuiltins();    // Exit, Puts, Abs
	void registerMathBuiltins();    // Sqrt, Pow, Min, Max  (example module)
	// >>> DECLARE YOUR NEW MODULE HERE: void registerYourBuiltins(); <<<
	ExprPtr parseInlineExpression(const std::string& src);
	bool appendFormatArg(llvm::Value*& v, std::string& fmt);
	llvm::Value* emitFormatted(CallExpr& call, bool newline);
	llvm::Value* emitRange(CallExpr& call);
	llvm::Value* emitRandom(CallExpr& call);
	llvm::Value* emitRead(CallExpr& call);
	bool constI32(Expression* e, long long& out);

	//----------------------------------------------------------------------//
	//  Type system                                      [Core/, Visitors/] //
	//----------------------------------------------------------------------//
	llvm::Type*  mapType(const TypeDesc& d);
	llvm::Value* toBool(llvm::Value* v);
	llvm::Value* coerce(llvm::Value* v, llvm::Type* to);
	llvm::Value* promoteVarArg(llvm::Value* v);
	bool         unify(llvm::Value*& l, llvm::Value*& r);
	llvm::Value* emitBinary(BinaryOp op, llvm::Value* l, llvm::Value* r, bool isUnsigned);
	llvm::Value* emitLValue(Expression* e);
	llvm::Type*  pointeeOf(const TypeDesc& d);

	//----------------------------------------------------------------------//
	//  Unsigned support                                 [Core/, Visitors/] //
	//----------------------------------------------------------------------//
	bool parseIntLiteral(LiteralExpr& lit, bool& neg, unsigned long long& mag);
	bool evalConstInt(Expression* e, bool& neg, unsigned long long& mag);
	bool isUnsignedExpr(Expression* e);
	bool unsignedCtx = false;
	llvm::Value* emitUnsignedValue(Expression* e, llvm::Type* ty, const std::string& what);
	void emitNegativeCheck(llvm::Value* v, const std::string& what);

	//----------------------------------------------------------------------//
	//  Helpers                                          [Core/, Visitors/] //
	//----------------------------------------------------------------------//
	void error(const std::string& msg);
	llvm::Value* emit(Expression* e);
	llvm::Value* emitRef(Expression* e);   // address of a reference instead of its dereferenced value

	VarInfo* lookupVar(const std::string& name);

	bool blockTerminated();
	void branchIfOpen(llvm::BasicBlock* target);
	void startDeadBlock();
	const EnumInfo* findEnumStorageType(llvm::Type* ty) const;
	llvm::Value* emitEnumComparison(BinaryOp op, llvm::Value* lhs, llvm::Value* rhs);
	llvm::AllocaInst* createEntryAlloca(llvm::Function* fn, llvm::Type* ty, const std::string& name);

	llvm::Function* declareFunction(FunctionDeclExpr& node);
	void emitDefaultReturn();
	bool emitFieldAddr(MemberAccessExpr& ma, llvm::Value*& addr, llvm::Type*& type);

	static std::string tokenText(const Token& t) { return t.getWord(); }
	llvm::Type* getExprType(Expression* e);

	const EnumVariantInfo* findEnumVariant(const EnumInfo& einfo, const std::string& variantName) const;

	// Generic enum templates and monomorphized instances.
	std::unordered_map<std::string, const EnumDeclExpr*> enumTemplates_;
	std::unordered_set<std::string> enumsInstantiating_;
	EnumInfo* getOrInstantiateEnum(const std::string& name, const std::vector<TypeDesc>& args);
	TypeDesc substituteTypeParams(const TypeDesc& desc, const EnumDeclExpr& tmpl,
	                              const std::vector<TypeDesc>& args) const;

	// Generic struct and function templates and monomorphized instances.
	std::unordered_map<std::string, const StructDeclExpr*> structTemplates_;
	std::unordered_map<std::string, const FunctionDeclExpr*> functionTemplates_;
	std::vector<ExprPtr> genericFunctionStorage_;
	std::unordered_map<std::string, FunctionDeclExpr*> instantiatedFunctions_;
	std::unordered_set<std::string> emittedGenericFunctions_;
	StructInfo* getOrInstantiateStruct(const std::string& name, const std::vector<TypeDesc>& args);
	FunctionDeclExpr* getOrInstantiateFunction(const std::string& name, const std::vector<TypeDesc>& args);

	// Methods declared inside struct bodies.
	struct StructMethodTemplate {
		const StructDeclExpr* decl = nullptr;
		std::vector<TypeDesc> args;
	};
	std::unordered_map<std::string, StructMethodTemplate> structMethodTemplates_;
	std::unordered_set<std::string> emittedMethods_;
	std::vector<ExprPtr> methodFunctionStorage_;
	void registerStructMethodTemplates(const std::string& structName, const StructDeclExpr& decl,
	                                   const std::vector<TypeDesc>& args);
	void ensureStructMethod(const std::string& structName, const std::string& methodName);

	// Traits: trait values are { data pointer, vtable pointer }.
	struct TraitInfo {
		const TraitDeclExpr* decl = nullptr;
		llvm::StructType* type = nullptr;
	};
	std::unordered_map<std::string, TraitInfo> traits_;
	std::unordered_map<std::string, std::unordered_set<std::string>> traitImpls_;
	std::unordered_map<std::string, llvm::GlobalVariable*> traitVtables_;
	void registerTrait(const TraitDeclExpr& decl);
	void registerTraitImpl(const ImplDeclExpr& decl);
	std::string traitNameForDesc(const TypeDesc& d) const;
	llvm::StructType* getTraitType(const std::string& name);
	llvm::GlobalVariable* getTraitVtable(const std::string& traitName, const std::string& structName);
	llvm::Value* emitTraitValue(llvm::Value* raw, const std::string& traitName);
	llvm::Value* emitTraitMethodCall(const std::string& traitName, const std::string& methodName,
	                                 llvm::Value* objPtr, CallExpr& node);

	//----------------------------------------------------------------------//
	//  State                                                               //
	//----------------------------------------------------------------------//
	llvm::LLVMContext& context;
	llvm::IRBuilder<> builder;
	std::unique_ptr<llvm::Module> module;

	llvm::Value* lastValue = nullptr;
	llvm::Value* lastHeapSlot = nullptr;
	llvm::Function* currentFn = nullptr;
	int errorCount = 0;

	std::vector<std::unordered_map<std::string, VarInfo>> scopes;
	std::vector<LoopTargets> loopStack;
	std::unordered_map<std::string, BuiltinHandler> builtins;
	std::unordered_map<std::string, EnumInfo> enums;
	std::unordered_map<std::string, StructInfo> structs;
};

#endif // CODE_GENERATOR_HPP
