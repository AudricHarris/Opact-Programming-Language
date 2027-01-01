#ifndef AST_STRUCT_HPP
#define AST_STRUCT_HPP

#include "Base.hpp"
#include "TypeDesc.hpp"

//------------------------------//
//-- Structures & creations   --//
//------------------------------//

struct StructureField {
	std::string name;
	TypeDesc type;
	bool isReference = false;
	bool isMutable = false;
	std::optional<ExprPtr> defaultVal = std::nullopt;

	StructureField(std::string name, TypeDesc type, bool isReference = false, bool isMutable = false, std::optional<ExprPtr> defaultVal = std::nullopt)
		: name(std::move(name)), type(std::move(type)), isReference(isReference), isMutable(isMutable), defaultVal(std::move(defaultVal)) {}

	// Move-only due to unique_ptr in defaultVal
	StructureField(const StructureField&) = delete;
	StructureField& operator=(const StructureField&) = delete;
	StructureField(StructureField&&) noexcept = default;
	StructureField& operator=(StructureField&&) noexcept = default;

	[[nodiscard]] StructureField clone() const {
		return StructureField(name, type, isReference, isMutable, cloneOptional(defaultVal));
	}
};

struct StructCreateExpr : Expression {
	ExprPtr structObj;
	std::vector<ExprPtr> arguments;

	StructCreateExpr(ExprPtr structObj = nullptr, std::vector<ExprPtr> arguments = {})
		: structObj(std::move(structObj)), arguments(std::move(arguments)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<StructCreateExpr>(structObj ? structObj->clone() : nullptr, cloneVector(arguments));
	}
};

struct StructDeclExpr : Expression {
	std::string name;
	std::vector<StructureField> attributes;
	bool isPublic = false;
	bool isExport = false;
	std::vector<std::string> typeParams; // empty for non-generic structs
	std::vector<ExprPtr> methods;       // method declarations (fn ...) inside the struct body

	StructDeclExpr(std::string name = "", std::vector<StructureField> attributes = {}, bool isPublic = false,
		bool isExport = false, std::vector<std::string> typeParams = {},
		std::vector<ExprPtr> methods = {})
		: name(std::move(name)), attributes(std::move(attributes)), isPublic(isPublic), isExport(isExport),
		  typeParams(std::move(typeParams)), methods(std::move(methods)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		std::vector<StructureField> clonedFields;
		clonedFields.reserve(attributes.size());
		for (const auto& f : attributes) {
			clonedFields.push_back(f.clone());
		}

		return std::make_unique<StructDeclExpr>(name, std::move(clonedFields), isPublic, isExport, typeParams, cloneVector(methods));
	}

	[[nodiscard]] bool isGeneric() const { return !typeParams.empty(); }
};

#endif // AST_STRUCT_HPP
