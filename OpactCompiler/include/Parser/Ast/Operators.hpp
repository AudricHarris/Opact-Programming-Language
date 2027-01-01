#ifndef AST_OPERATORS_HPP
#define AST_OPERATORS_HPP

#include "Base.hpp"

//------------------------------------------//
//-- Operators & Unary/Binary Expressions --//
//------------------------------------------//

enum class BinaryOp {
	Add, Sub, Mul, Div, Mod,
	Eq, Ne, Lt, Gt, Le, Ge,
	And, BitAnd, Or, Power
};

enum class UnaryOp { Negate, Not };
enum class PostfixOp { Increment, Decrement };

struct BinaryExpr : Expression {
	BinaryOp op;
	ExprPtr left;
	ExprPtr right;

	BinaryExpr(BinaryOp op, ExprPtr left, ExprPtr right)
		: op(op), left(std::move(left)), right(std::move(right)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<BinaryExpr>(op, left ? left->clone() : nullptr, right ? right->clone() : nullptr);
	}
};

struct UnaryExpr : Expression {
	UnaryOp op;
	ExprPtr expr;

	UnaryExpr(UnaryOp op, ExprPtr expr)
		: op(op), expr(std::move(expr)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<UnaryExpr>(op, expr ? expr->clone() : nullptr);
	}
};

struct PostfixExpr : Expression {
	PostfixOp op;
	ExprPtr expr;

	PostfixExpr(PostfixOp op, ExprPtr expr)
		: op(op), expr(std::move(expr)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<PostfixExpr>(op, expr ? expr->clone() : nullptr);
	}
};

struct BorrowExpr : Expression {
	ExprPtr expr;
	bool isMutable;

	explicit BorrowExpr(ExprPtr expr, bool isMutable = false)
		: expr(std::move(expr)), isMutable(isMutable) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<BorrowExpr>(expr ? expr->clone() : nullptr, isMutable);
	}
};

#endif // AST_OPERATORS_HPP
