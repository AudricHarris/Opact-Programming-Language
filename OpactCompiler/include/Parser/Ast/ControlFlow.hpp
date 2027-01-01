#ifndef AST_CONTROLFLOW_HPP
#define AST_CONTROLFLOW_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//-------------------------------//
//-- Control Flow & Statements --//
//-------------------------------//

enum class AssignKind { Assign, Move, Borrow };

struct AssignExpr : Expression {
	ExprPtr target;
	ExprPtr value;
	AssignKind kind;

	AssignExpr(ExprPtr target, ExprPtr value, AssignKind kind = AssignKind::Assign)
		: target(std::move(target)), value(std::move(value)), kind(kind) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<AssignExpr>(target ? target->clone() : nullptr, value ? value->clone() : nullptr, kind);
	}
};

struct VarDeclExpr : Expression {
	Token name;
	TypeDesc type;
	ExprPtr expr;
	bool isConst = false;

	VarDeclExpr(Token name, TypeDesc type, ExprPtr expr = nullptr, bool isConst = false)
		: name(std::move(name)), type(std::move(type)), expr(std::move(expr)), isConst(isConst) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<VarDeclExpr>(name, type, expr ? expr->clone() : nullptr, isConst);
	}
};

struct Block : Expression {
	std::vector<ExprPtr> expressions;

	explicit Block(std::vector<ExprPtr> expressions = {})
		: expressions(std::move(expressions)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<Block>(cloneVector(expressions));
	}
};

struct IfExpr : Expression {
	ExprPtr condition;
	ExprPtr ifBranch;
	std::optional<ExprPtr> elseBranch;

	IfExpr(ExprPtr condition = nullptr, ExprPtr ifBranch = nullptr, std::optional<ExprPtr> elseBranch = std::nullopt)
		: condition(std::move(condition)), ifBranch(std::move(ifBranch)), elseBranch(std::move(elseBranch)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<IfExpr>(
				condition ? condition->clone() : nullptr,
				ifBranch ? ifBranch->clone() : nullptr,
				cloneOptional(elseBranch)
				);
	}

	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct WhileExpr : Expression {
	ExprPtr condition;
	ExprPtr loopBranch;

	WhileExpr(ExprPtr condition = nullptr, ExprPtr loopBranch = nullptr)
		: condition(std::move(condition)), loopBranch(std::move(loopBranch)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<WhileExpr>(
				condition ? condition->clone() : nullptr,
				loopBranch ? loopBranch->clone() : nullptr
				);
	}

	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct ForExpr : Expression {
	ExprPtr itemDecl;
	ExprPtr iterable;
	ExprPtr body;

	ForExpr(ExprPtr itemDecl = nullptr, ExprPtr iterable = nullptr, ExprPtr body = nullptr)
		: itemDecl(std::move(itemDecl)),
		  iterable(std::move(iterable)),
		  body(std::move(body)) {}

	void accept(ASTVisitor& visitor) override;

	[[nodiscard]] ExprPtr clone() const override {
		auto cloned = std::make_unique<ForExpr>(
			itemDecl ? itemDecl->clone() : nullptr,
			iterable ? iterable->clone() : nullptr,
			body ? body->clone() : nullptr
		);
		cloned->line = line;
		cloned->col = col;
		return cloned;
	}

	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct LoopExpr : Expression {
	ExprPtr loopBranch;

	LoopExpr(ExprPtr loopBranch = nullptr)
		: loopBranch(std::move(loopBranch)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<LoopExpr>(
				loopBranch ? loopBranch->clone() : nullptr
				);
	}

	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct MemberAccessExpr : Expression {
	ExprPtr object;
	std::string memberName;

	MemberAccessExpr(ExprPtr object, std::string memberName)
		: object(std::move(object)), memberName(std::move(memberName)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<MemberAccessExpr>(object ? object->clone() : nullptr, memberName);
	}
};

struct YieldExpr : Expression {
	ExprPtr expr;

	explicit YieldExpr(ExprPtr expr)
		: expr(std::move(expr)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<YieldExpr>(expr ? expr->clone() : nullptr);
	}
	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct BreakExpr : Expression {
	std::optional<ExprPtr> value;

	explicit BreakExpr(std::optional<ExprPtr> value = std::nullopt)
		: value(std::move(value)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<BreakExpr>(cloneOptional(value));
	}
};

struct ReturnExpr : Expression {
	std::optional<ExprPtr> value;

	explicit ReturnExpr(std::optional<ExprPtr> value = std::nullopt)
		: value(std::move(value)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ReturnExpr>(cloneOptional(value));
	}
};

struct ContinueExpr : Expression {
	ContinueExpr() = default;

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ContinueExpr>();
	}
};

#endif // AST_CONTROLFLOW_HPP
