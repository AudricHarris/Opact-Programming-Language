#ifndef AST_ARRAY_HPP
#define AST_ARRAY_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//-----------------------//
//-- Arrays              --//
//-----------------------//

struct ArrayIndexExpr : Expression {
	ExprPtr array;
	std::vector<ExprPtr> indices;

	ArrayIndexExpr(ExprPtr array, std::vector<ExprPtr> indices)
		: array(std::move(array)), indices(std::move(indices)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ArrayIndexExpr>(array ? array->clone() : nullptr, cloneVector(indices));
	}
};

struct ArrayLiteralExpr : Expression {
	std::vector<ExprPtr> elements;

	explicit ArrayLiteralExpr(std::vector<ExprPtr> elements)
		: elements(std::move(elements)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ArrayLiteralExpr>(cloneVector(elements));
	}
};

struct ArrayAllocExpr : Expression {
	TypeDesc type;
	std::string name;
	std::optional<ExprPtr> initExpr;

	ArrayAllocExpr(TypeDesc type, std::string name, std::optional<ExprPtr> initExpr = std::nullopt)
		: type(std::move(type)), name(std::move(name)), initExpr(std::move(initExpr)) {}

	void accept(ASTVisitor& visitor) override;

	ExprPtr clone() const override {
		std::optional<ExprPtr> clonedInit;
		if (initExpr.has_value() && *initExpr) {
			clonedInit = (*initExpr)->clone();
		}
		auto copy = std::make_unique<ArrayAllocExpr>(type, name, std::move(clonedInit));
		copy->line = line;
		copy->col = col;
		return copy;
	}
};

#endif // AST_ARRAY_HPP
