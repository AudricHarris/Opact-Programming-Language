#ifndef AST_LITERAL_HPP
#define AST_LITERAL_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//----------------------------//
//-- Literals & Identifiers --//
//----------------------------//

enum class LiteralKind { Int, Float, Bool, Char, Str };
enum class NumericBase { Decimal, Hexadecimal, Octal, Binary };

struct LiteralExpr : Expression {
	LiteralKind kind;
	Token lit;
	NumericBase base = NumericBase::Decimal;

	LiteralExpr(LiteralKind kind, Token lit, NumericBase base = NumericBase::Decimal)
		: kind(kind), lit(std::move(lit)), base(base) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<LiteralExpr>(kind, lit, base);
	}
};

struct IdentifierExpr : Expression {
	std::string name;
	std::vector<TypeDesc> typeArgs; // e.g. Test<i32>

	explicit IdentifierExpr(std::string name, std::vector<TypeDesc> typeArgs = {})
		: name(std::move(name)), typeArgs(std::move(typeArgs)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<IdentifierExpr>(name, typeArgs);
	}
};

#endif // AST_LITERAL_HPP
