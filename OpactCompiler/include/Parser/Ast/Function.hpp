#ifndef AST_FUNCTION_HPP
#define AST_FUNCTION_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//----------------------------//
//-- Functions & Parameters --//
//----------------------------//

struct Parameter {
	std::string name;
	TypeDesc type;
	bool isMutable = false;
	bool isReference = false;
	std::optional<ExprPtr> defaultVal = std::nullopt;

	Parameter(std::string name, TypeDesc type, bool isMut = false, bool isRef = false, std::optional<ExprPtr> defaultVal = std::nullopt)
		: name(std::move(name)), type(std::move(type)), isMutable(isMut), isReference(isRef), defaultVal(std::move(defaultVal)) {}

	// Move-only due to unique_ptr in defaultVal
	Parameter(const Parameter&) = delete;
	Parameter& operator=(const Parameter&) = delete;
	Parameter(Parameter&&) noexcept = default;
	Parameter& operator=(Parameter&&) noexcept = default;

	[[nodiscard]] Parameter clone() const {
		return Parameter(name, type, isMutable, isReference, cloneOptional(defaultVal));
	}
};

struct FunctionDeclExpr : Expression {
	std::string name;
	std::vector<Parameter> params;
	TypeDesc returnType;
	ExprPtr body;
	bool isPublic = false;
	bool isStatic = false;
	bool isExtern = false;
	bool isExport = false;
	std::optional<std::string> abi;
	std::vector<std::string> typeParams; // empty for non-generic functions
	bool isMut = false; // `mut fn`: the method can modify its receiver

	FunctionDeclExpr(
		std::string name = "",
		std::vector<Parameter> params = {},
		TypeDesc returnType = {},
		ExprPtr body = nullptr,
		bool isPublic = false,
		bool isStatic = false,
		bool isExtern = false,
		bool isExport = false,
		std::optional<std::string> abi = std::nullopt,
		std::vector<std::string> typeParams = {},
		bool isMut = false
	)
		: name(std::move(name)),
		  params(std::move(params)),
		  returnType(std::move(returnType)),
		  body(std::move(body)),
		  isPublic(isPublic),
		  isStatic(isStatic),
		  isExtern(isExtern),
		  isExport(isExport),
		  abi(std::move(abi)),
		  typeParams(std::move(typeParams)),
		  isMut(isMut) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		std::vector<Parameter> clonedParams;
		clonedParams.reserve(params.size());
		for (const auto& p : params) {
			clonedParams.push_back(p.clone());
		}
		return std::make_unique<FunctionDeclExpr>(
			name,
			std::move(clonedParams),
			returnType,
			body ? body->clone() : nullptr,
			isPublic,
			isStatic,
			isExtern,
			isExport,
			abi,
			typeParams,
			isMut
		);
	}

	[[nodiscard]] bool isGeneric() const { return !typeParams.empty(); }

	// A method is mutable only when it uses `mut fn`.
	[[nodiscard]] bool hasMutableSelf() const { return isMut; }

	// External declarations have no `{ ... }` body, so they end with `;`
	[[nodiscard]] bool requiresSemicolon() const override {
		return isExtern && body == nullptr;
	}
};

#endif // AST_FUNCTION_HPP
