#ifndef AST_MODULE_HPP
#define AST_MODULE_HPP

#include "Base.hpp"

//-----------------------//
//-- Modules & Imports --//
//-----------------------//

struct ImportPath {
	std::vector<std::string> segments;
	bool isStdLib = false;
};

struct ImportExpr : Expression {
	ImportPath path;
	std::vector<std::string> importedSymbols;
	bool isSelectiveImport = false;

	ImportExpr(ImportPath path = {}, std::vector<std::string> importedSymbols = {}, bool isSelectiveImport = false)
		: path(std::move(path)), importedSymbols(std::move(importedSymbols)), isSelectiveImport(isSelectiveImport) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ImportExpr>(path, importedSymbols, isSelectiveImport);
	}
};

#endif // AST_MODULE_HPP
