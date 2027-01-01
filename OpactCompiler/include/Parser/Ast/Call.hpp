#ifndef AST_CALL_HPP
#define AST_CALL_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//----------------------------//
//-- Function Calls & Casts --//
//----------------------------//

struct CallExpr : Expression {
	ExprPtr callee;
	std::vector<ExprPtr> arguments;

	CallExpr(ExprPtr callee = nullptr, std::vector<ExprPtr> arguments = {})
		: callee(std::move(callee)), arguments(std::move(arguments)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<CallExpr>(callee ? callee->clone() : nullptr, cloneVector(arguments));
	}
};

struct GenericCallExpr : Expression {
	ExprPtr callee;
	std::vector<TypeDesc> typeArgs;
	std::vector<ExprPtr> arguments;

	GenericCallExpr(ExprPtr callee, std::vector<TypeDesc> typeArgs, std::vector<ExprPtr> arguments)
		: callee(std::move(callee)), typeArgs(std::move(typeArgs)), arguments(std::move(arguments)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<GenericCallExpr>(callee ? callee->clone() : nullptr, typeArgs, cloneVector(arguments));
	}
};

struct CastExpr : Expression {
	ExprPtr expr;
	TypeDesc castType;

	CastExpr(ExprPtr expr, TypeDesc castType)
		: expr(std::move(expr)), castType(std::move(castType)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<CastExpr>(expr ? expr->clone() : nullptr, castType);
	}
};

#endif // AST_CALL_HPP
