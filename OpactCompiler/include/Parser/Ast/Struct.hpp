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
	bool isPublic = true;

	StructureField(std::string name, TypeDesc type, bool isReference = false, bool isMutable = false, std::optional<ExprPtr> defaultVal = std::nullopt, bool isPublic = true)
		: name(std::move(name)), type(std::move(type)), isReference(isReference), isMutable(isMutable), defaultVal(std::move(defaultVal)), isPublic(isPublic) {}

	// Move-only due to unique_ptr in defaultVal
	StructureField(const StructureField&) = delete;
	StructureField& operator=(const StructureField&) = delete;
	StructureField(StructureField&&) noexcept = default;
	StructureField& operator=(StructureField&&) noexcept = default;

	[[nodiscard]] StructureField clone() const {
		return StructureField(name, type, isReference, isMutable, cloneOptional(defaultVal), isPublic);
	}
};

// One entry of `embed X as { old -> [public|private] new }`.
struct EmbedRename {
	std::string originalName;
	bool hasVisibility = false;
	bool isPublic = false;
	std::string newName;

	EmbedRename(std::string originalName = "", bool hasVisibility = false, bool isPublic = false, std::string newName = "")
		: originalName(std::move(originalName)), hasVisibility(hasVisibility), isPublic(isPublic), newName(std::move(newName)) {}
};

struct EmbedDecl {
	std::string typeName;
	bool isPublic = true;
	bool hasVisibility = false;
	size_t fieldInsertIndex = 0; // explicit-field index where embedded fields are placed
	std::vector<EmbedRename> renames;

	EmbedDecl(std::string typeName = "", bool isPublic = true, std::vector<EmbedRename> renames = {}, bool hasVisibility = false, size_t fieldInsertIndex = 0)
		: typeName(std::move(typeName)), isPublic(isPublic), hasVisibility(hasVisibility), fieldInsertIndex(fieldInsertIndex), renames(std::move(renames)) {}
};

struct TypeDeclExpr : Expression {
	std::string name;
	std::vector<StructureField> fields;
	bool isPublic = false;

	TypeDeclExpr(std::string name = "", std::vector<StructureField> fields = {}, bool isPublic = false)
		: name(std::move(name)), fields(std::move(fields)), isPublic(isPublic) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		std::vector<StructureField> cloned;
		cloned.reserve(fields.size());
		for (const auto& f : fields) cloned.push_back(f.clone());
		return std::make_unique<TypeDeclExpr>(name, std::move(cloned), isPublic);
	}
	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct TraitDeclExpr : Expression {
	std::string name;
	std::vector<ExprPtr> methods;
	bool isPublic = false;

	TraitDeclExpr(std::string name = "", std::vector<ExprPtr> methods = {}, bool isPublic = false)
		: name(std::move(name)), methods(std::move(methods)), isPublic(isPublic) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<TraitDeclExpr>(name, cloneVector(methods), isPublic);
	}
	[[nodiscard]] bool requiresSemicolon() const override { return false; }
};

struct ImplDeclExpr : Expression {
	std::string targetName;
	std::string traitName;
	std::vector<ExprPtr> methods;
	std::vector<TypeDesc> targetArgs; // e.g. `impl Box<T>` or `impl Box<i32>`

	ImplDeclExpr(std::string targetName = "", std::string traitName = "", std::vector<ExprPtr> methods = {},
		std::vector<TypeDesc> targetArgs = {})
		: targetName(std::move(targetName)), traitName(std::move(traitName)), methods(std::move(methods)),
		  targetArgs(std::move(targetArgs)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		return std::make_unique<ImplDeclExpr>(targetName, traitName, cloneVector(methods), targetArgs);
	}
	[[nodiscard]] bool requiresSemicolon() const override { return false; }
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
	std::vector<std::string> conformsTo; // contracts from `struct S : Object`
	std::vector<EmbedDecl> embeds;      // `embed X;` declarations (expanded before checking)

	StructDeclExpr(std::string name = "", std::vector<StructureField> attributes = {}, bool isPublic = false,
		bool isExport = false, std::vector<std::string> typeParams = {},
		std::vector<ExprPtr> methods = {}, std::vector<std::string> conformsTo = {},
		std::vector<EmbedDecl> embeds = {})
		: name(std::move(name)), attributes(std::move(attributes)), isPublic(isPublic), isExport(isExport),
		  typeParams(std::move(typeParams)), methods(std::move(methods)), conformsTo(std::move(conformsTo)),
		  embeds(std::move(embeds)) {}

	void accept(ASTVisitor& visitor) override;
	[[nodiscard]] ExprPtr clone() const override {
		std::vector<StructureField> clonedFields;
		clonedFields.reserve(attributes.size());
		for (const auto& f : attributes) {
			clonedFields.push_back(f.clone());
		}

		return std::make_unique<StructDeclExpr>(name, std::move(clonedFields), isPublic, isExport, typeParams, cloneVector(methods), conformsTo, embeds);
	}

	[[nodiscard]] bool isGeneric() const { return !typeParams.empty(); }
};

#endif // AST_STRUCT_HPP
