// TypeChecker.hpp
#pragma once
#include <fstream>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include "Parser/Ast.hpp"
#include "TypeChecker/Scope/ScopeManager.hpp"
#include "TypeChecker/Types/EnumType.hpp"
#include "TypeChecker/Types/Type.hpp"
#include "TypeChecker/Types/FunctionType.hpp"
#include "TypeChecker/Types/StructType.hpp"

class CompilerPipeline;

class TypeChecker : public ASTVisitor {
public:
	TypeChecker(CompilerPipeline* pipeline = nullptr, const std::string& filePath = "");

	std::string currentFilePath;
	bool correctCode = true;
	TypeDesc check(Expression& node);
	void ShowErrorCount();

	// Declares top-level functions first (so they can be called before their
	// definition), then type checks the whole tree.
	void initialize(const ExprPtr& m);

	[[nodiscard]] bool hasErrors() const { return errorCount_ > 0; }

	// ASTVisitor interface overrides
	void visit(LiteralExpr& node) override;
	void visit(IdentifierExpr& node) override;
	void visit(VarDeclExpr& node) override;
	void visit(BinaryExpr& node) override;
	void visit(UnaryExpr& node) override;
	void visit(Block& node) override;
	void visit(IfExpr& node) override;
	void visit(WhileExpr& node) override;
	void visit(ForExpr& node) override;
	void visit(LoopExpr& node) override;
	void visit(FunctionDeclExpr& node) override;
	void visit(StructDeclExpr& node) override;
	void visit(TypeDeclExpr& node) override;
	void visit(TraitDeclExpr& node) override;
	void visit(ImplDeclExpr& node) override;
	void visit(StructCreateExpr& node) override;
	void visit(MemberAccessExpr& node) override;
	void visit(CallExpr& node) override;
	void visit(ReturnExpr& node) override;
	void visit(ImportExpr& node) override;
	void visit(BorrowExpr& node) override;
	void visit(AssignExpr& node) override;
	void visit(PostfixExpr& node) override;
	void visit(CastExpr& node) override;
	void visit(ArrayLiteralExpr& node) override;
	void visit(ArrayIndexExpr& node) override;
	void visit(ArrayAllocExpr& node) override;
	void visit(YieldExpr& node) override;
	void visit(BreakExpr& node) override;
	void visit(ContinueExpr& node) override;
	void visit(EnumDeclExpr& node) override;
	void visit(EnumCreateExpr& node) override;
	void visit(EnumGetExpr& node) override;
	void visit(MatchExpr& node) override;
	void visit(SwitchExpr& node) override;
	void visit(GenericCallExpr& node) override;

private:
	struct LocalInfo {
		std::string dangling;
	};

	CompilerPipeline* pipeline;
	ScopeManager scopeManager;
	std::shared_ptr<Type> currentType;
	std::shared_ptr<Type> currentReturnType;
	std::unordered_set<const FunctionDeclExpr*> declaredFunctions_;
	std::unordered_set<const StructDeclExpr*> declaredStructures_;
	std::unordered_set<const EnumDeclExpr*> declaredEnums_;
	std::unordered_map<const void*, LocalInfo> localInfo_;
	std::vector<FunctionDeclExpr> persistentBuiltins_;
	int errorCount_ = 0;

	std::unordered_set<const void*> unsignedVars_;
	std::unordered_set<const Expression*> unsignedExprs_;
	std::unordered_map<std::string, std::vector<bool>> fnParamUnsigned_;
	std::unordered_map<std::string, std::unordered_set<std::string>> unsignedFields_;
	bool currentReturnUnsigned_ = false;

	// Generic enum templates and monomorphized instances.
	std::unordered_map<std::string, const EnumDeclExpr*> genericEnumTemplates_;
	std::unordered_map<std::string, std::shared_ptr<EnumType>> instantiatedEnums_;
	std::unordered_set<std::string> enumsInstantiating_;

	// Generic struct and function templates and monomorphized instances.
	std::unordered_map<std::string, const StructDeclExpr*> genericStructTemplates_;
	std::unordered_map<std::string, std::shared_ptr<StructType>> instantiatedStructs_;
	std::unordered_map<std::string, const FunctionDeclExpr*> genericFunctionTemplates_;
	std::unordered_map<std::string, FunctionDeclExpr*> instantiatedFunctions_;
	std::vector<ExprPtr> instantiatedFunctionStorage_;
	std::unordered_set<std::string> functionsInstantiating_;

	// Methods declared inside struct bodies: struct type name -> method name -> function name.
	std::unordered_map<std::string, std::unordered_map<std::string, std::string>> methodNames_;
	std::unordered_map<std::string, std::unordered_map<std::string, bool>> methodMut_;
	std::unordered_map<std::string, std::unordered_map<std::string, bool>> methodPublic_;
	std::unordered_map<std::string, std::vector<FunctionDeclExpr*>> unvisitedMethods_;
	std::vector<ExprPtr> methodFunctionStorage_;
	std::string currentStructName_;

	// Names needed for contracts, traits and default field values.
	std::unordered_map<std::string, const StructDeclExpr*> structDecls_;
	std::unordered_map<std::string, const TypeDeclExpr*> typeDecls_;
	std::unordered_map<std::string, const TraitDeclExpr*> traits_;
	// Trait name -> names of non-generic structures that implement it.
	std::unordered_map<std::string, std::unordered_set<std::string>> traitImpls_;

	// Imported modules already processed in this module.
	std::unordered_set<const ImportExpr*> processedImports_;
	std::unordered_set<std::string> importStack_;
	void importModuleSymbols(const std::string& targetPath,
	                         const std::vector<std::string>* importedSymbols,
	                         bool isSelective, size_t line, size_t col);

	std::shared_ptr<Type> typeOf(Expression& node);
	std::shared_ptr<Type> fromDesc(const TypeDesc& desc);
	TypeDesc toDesc(const std::shared_ptr<Type>& type) const;
	std::shared_ptr<FunctionType> buildFunctionType(const FunctionDeclExpr& fn);
	std::shared_ptr<StructType> buildStructureType(const StructDeclExpr& structure);
	void declareFunction(const FunctionDeclExpr& fn);
	void declareStructures(const StructDeclExpr& structure);
	std::shared_ptr<EnumType> buildEnumType(const EnumDeclExpr& enumDecl);
	void declareEnum(const EnumDeclExpr& enumDecl);
	void registerGenericEnum(const EnumDeclExpr& enumDecl);
	void registerGenericStruct(const StructDeclExpr& decl);
	void registerGenericFunction(const FunctionDeclExpr& fn);
	std::shared_ptr<StructType> instantiateStruct(const std::string& name,
	                                              const std::vector<TypeDesc>& args,
	                                              size_t line, size_t col);
	FunctionDeclExpr* instantiateFunction(const std::string& name,
	                                      const std::vector<TypeDesc>& args,
	                                      size_t line, size_t col);

	std::shared_ptr<EnumType> instantiateEnum(const std::string& name,
	                                          const std::vector<TypeDesc>& args,
	                                          size_t line, size_t col);
	TypeDesc substituteTypeParams(const TypeDesc& desc, const EnumDeclExpr& tmpl,
	                              const std::vector<TypeDesc>& args) const;

	void checkNoNegativeConst(Expression& e, const std::string& what);
	bool isUnsignedField(const std::string& structName, const std::string& field) const;

	void declareBuiltins();
	void reportError(size_t line, size_t col, const std::string& primaryMsg, const std::string& note = "");
	void reportError(const std::string& message);
	void checkFormatString(CallExpr& node, const std::string& fnName);
	bool isWritable(Expression& e);
	std::shared_ptr<Type> valueTypeOf(Expression& node);
	bool isTypeCompatible(const std::shared_ptr<Type>& expected, const Type* actual);

	void declareStructMethods(const std::string& structName, const StructDeclExpr& decl,
	                          const std::vector<TypeDesc>& args, bool queueBody = true);
	void checkPendingMethods(const std::string& structName);
	void checkStructConformance(const StructDeclExpr& decl);
	void checkTraitImpl(const ImplDeclExpr& node);
	void registerTraitImplTarget(const std::string& traitName, const std::string& targetName,
	                             const std::vector<TypeDesc>& targetArgs);
	bool isTraitFreeTypeName(const std::string& name) const;
	bool isConstRoot(Expression& e);
	bool inferTypeArgs(const FunctionDeclExpr& tmpl,
	                   const std::vector<std::shared_ptr<Type>>& argTypes,
	                   std::vector<TypeDesc>& out, std::string& missingParam);

	std::string escapingLocal(Expression& e);
};
