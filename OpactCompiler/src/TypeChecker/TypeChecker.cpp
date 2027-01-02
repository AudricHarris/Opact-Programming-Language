#include "TypeChecker/TypeChecker.hpp"
#include "CodeGen/StringUtil.hpp"
#include "Lexer/Lexer.hpp"
#include "Parser/Ast.hpp"
#include "Parser/Parser.hpp"
#include "Parser/CompilerPipeline.hpp"
#include "Parser/RangeUtil.hpp"
#include "TypeChecker/Symbol/EnumSymbol.hpp"
#include "TypeChecker/Symbol/FunctionSymbol.hpp"
#include "TypeChecker/Symbol/StructSymbol.hpp"
#include "TypeChecker/Symbol/VarSymbol.hpp"
#include "TypeChecker/Types/ArrayType.hpp"
#include "TypeChecker/Types/PrimitiveType.hpp"
#include "TypeChecker/Types/ReferenceType.hpp"
#include "TypeChecker/Types/StructType.hpp"
#include "TypeChecker/Types/Type.hpp"

namespace fs = std::filesystem;
#include <algorithm>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace {
	// The ONLY place that touches Token's text member. If your Token uses a
	// different field name (value, text, str, ...), change it here.
	std::string tokenText(const Token& t) { return t.getWord(); }

	std::shared_ptr<Type> prim(BuiltinType t) { return std::make_shared<PrimitiveType>(t); }

	bool isPrim(const std::shared_ptr<Type>& t, BuiltinType b) {
		return t && t->getKind() == TypeKind::Primitive &&
			static_cast<const PrimitiveType*>(t.get())->getBuiltinType() == b;
	}

	bool isNumeric(const std::shared_ptr<Type>& t) {
		return isPrim(t, BuiltinType::Int) || isPrim(t, BuiltinType::Float);
	}

	// `&T` / `&mut T` -> `T` (references are auto-dereferenced when used as values)
	std::shared_ptr<Type> stripRef(const std::shared_ptr<Type>& t) {
		if (t && t->getKind() == TypeKind::Reference)
			return static_cast<const ReferenceType*>(t.get())->getInnerType();
		return t;
	}

	bool isRefType(const std::shared_ptr<Type>& t) {
		return t && t->getKind() == TypeKind::Reference;
	}

	bool carriesReference(const std::shared_ptr<Type>& t) {
		if (!t) return false;
		if (isRefType(t)) return true;
		if (t->getKind() == TypeKind::Struct) {
			auto* st = static_cast<StructType*>(t.get());
			for (const auto& f : st->getOrderedFields())
				if (carriesReference(f.type)) return true;
		}
		return false;
	}

	IdentifierExpr* rootIdent(Expression* e) {
		while (e) {
			if (auto* id = dynamic_cast<IdentifierExpr*>(e)) return id;
			if (auto* ma = dynamic_cast<MemberAccessExpr*>(e)) { e = ma->object.get(); continue; }
			return nullptr;
		}
		return nullptr;
	}

	bool isUnsignedDesc(const TypeDesc& d) { return d.isUnsignedInteger(); }

	// Sign of an integer constant: `5`, `-5`, `-(-5)`. Returns false if `e` is not one.
	bool constIntSign(Expression* e, bool& negative, bool& isZero) {
		if (auto* lit = dynamic_cast<LiteralExpr*>(e)) {
			if (lit->kind != LiteralKind::Int) return false;
			std::string t = tokenText(lit->lit);
			negative = !t.empty() && t[0] == '-';
			size_t i = negative ? 1 : 0;
			if (i + 1 < t.size() && t[i] == '0' &&
					std::string("xXoObB").find(t[i + 1]) != std::string::npos) i += 2;
			isZero = true;
			for (; i < t.size(); ++i)
				if (t[i] != '0' && t[i] != '_') { isZero = false; break; }
			if (isZero) negative = false; // -0 is 0
			return true;
		}
		if (auto* un = dynamic_cast<UnaryExpr*>(e); un && un->op == UnaryOp::Negate) {
			if (!constIntSign(un->expr.get(), negative, isZero)) return false;
			if (!isZero) negative = !negative;
			return true;
		}
		return false;
	}

	// Integer constant value (`5`, `-5`, `-(-5)`, 0x.., 0b..) that fits in i32.
	bool constIntValue(Expression* e, long long& out) {
		if (auto* lit = dynamic_cast<LiteralExpr*>(e)) {
			if (lit->kind != LiteralKind::Int) return false;
			std::string t = tokenText(lit->lit);
			t.erase(std::remove(t.begin(), t.end(), '_'), t.end());

			bool neg = !t.empty() && t[0] == '-';
			size_t skip = neg ? 1 : 0;
			int base = 10;
			switch (lit->base) {
				case NumericBase::Hexadecimal: base = 16; skip += 2; break;
				case NumericBase::Octal:       base = 8;  skip += 2; break;
				case NumericBase::Binary:      base = 2;  skip += 2; break;
				default: break;
			}
			try {
				unsigned long long m = std::stoull(t.substr(skip), nullptr, base);
				if (m > (neg ? 2147483648ULL : 2147483647ULL)) return false;
				out = neg ? -static_cast<long long>(m) : static_cast<long long>(m);
			} catch (...) { return false; }
			return true;
		}
		if (auto* un = dynamic_cast<UnaryExpr*>(e); un && un->op == UnaryOp::Negate) {
			long long inner = 0;
			if (!constIntValue(un->expr.get(), inner)) return false;
			out = -inner;
			return true;
		}
		return false;
	}

	int resolveExplicitValue(const std::optional<int>& v, int fallback) {
		return v.value_or(fallback);
	}


	bool isSupportedAbi(const std::optional<std::string>& abi) {
		// If no ABI string is specified (e.g. `extern fn ...`), treat as default/C-compatible,
		// or restrict strictly to "C" if you want explicit ABI names.
		return !abi.has_value() || *abi == "C";
	}

	bool isCAbyType(const std::shared_ptr<Type>& t, bool isReturn = false) {
		if (!t) return false;
		switch (t->getKind()) {
			case TypeKind::Primitive: {
										  auto b = static_cast<const PrimitiveType*>(t.get())->getBuiltinType();
										  if (b == BuiltinType::Void && !isReturn) return false;
										  return true;
									  }
			case TypeKind::Reference: {
										  auto* ref = static_cast<const ReferenceType*>(t.get());
										  return isCAbyType(ref->getInnerType(), false);
									  }
			case TypeKind::Array: {
									  // Fixed-size 1D primitive/ref arrays map cleanly; dynamic '?' or nested arrays usually need explicit layout
									  auto* arr = static_cast<const ArrayType*>(t.get());
									  if (arr->getArrayLength() == static_cast<size_t>(-1)) return false;
									  auto inner = arr->getElementType();
									  return inner && inner->getKind() == TypeKind::Primitive &&
										  static_cast<const PrimitiveType*>(inner.get())->getBuiltinType() != BuiltinType::Str;
								  }
			case TypeKind::Struct:
			case TypeKind::Enum:
								  return true;
			case TypeKind::Function:
								  return false;
		}
		return false;
	}
} // namespace

TypeChecker::TypeChecker(CompilerPipeline* pipeline, const std::string& filePath)
	: pipeline(pipeline), currentFilePath(filePath), currentType(prim(BuiltinType::Void))
{
	this->declareBuiltins();
}

void TypeChecker::ShowErrorCount()
{
	std::cerr << "Total error Count after TypeChecker : " << this->errorCount_ << "\n";
}

// Handling Built in functions
struct BuiltinParam {
	const char* name;
	DataType type;
};

struct BuiltinInfo {
	const char* name;
	DataType returnType;
	std::initializer_list<BuiltinParam> params;
};

void TypeChecker::declareBuiltins() {
	// Range / Random are NOT listed here: their result type depends on the
	// call, so visit(CallExpr) handles them directly.
	std::initializer_list<BuiltinInfo> builtins = {
		{ "Printf",  DataType::Void, { {"Text", DataType::Str} } },
		{ "Println", DataType::Void, { {"Text", DataType::Str} } },
	};

	persistentBuiltins_.reserve(builtins.size());

	for (const auto& info : builtins) {
		auto& fn = persistentBuiltins_.emplace_back();
		fn.name = info.name;
		ExprPtr body;
		fn.body = std::move(body);
		fn.returnType.type = info.returnType;

		for (const auto& p : info.params) {
			TypeDesc pType;
			pType.type = p.type;
			fn.params.emplace_back(p.name, std::move(pType), false, false, std::nullopt);
		}

		this->declareFunction(fn);
	}
}

static std::string getSourceLine(const std::string& filePath, size_t lineNumber) {
	std::ifstream file(filePath);
	std::string line;
	size_t current = 1;
	while (std::getline(file, line)) {
		if (current == lineNumber) return line;
		current++;
	}
	return "";
}

void TypeChecker::reportError(size_t line, size_t col, const std::string& primaryMsg, const std::string& note) {
	++errorCount_;
	this->correctCode = false;

	std::cerr << "\033[1;31mOpacity Error\033[0m: " << primaryMsg << "\n";
	if (line > 0) {
		std::cerr << "  --> " << currentFilePath << ":" << line << ":" << col << "\n";

		std::string sourceLine = getSourceLine(currentFilePath, line);
		if (!sourceLine.empty()) {
			std::cerr << "   |\n";
			std::cerr << line << " ==> " << sourceLine << "\n";

			std::string indent(col > 0 ? col - 1 : 0, ' ');
			std::cerr << "   | " << indent << "\033[1;31m^\033[0m\n";
		}
	}

	if (!note.empty()) {
		std::cerr << "   |     \033[1;36mNOTE:\033[0m " << note << "\n";
	}
	std::cerr << "\n";
}

void TypeChecker::reportError(const std::string& message) {
	reportError(0, 0, message, "");
}

std::shared_ptr<EnumType> TypeChecker::buildEnumType(const EnumDeclExpr& enumDecl) {
	auto enumTy = std::make_shared<EnumType>(enumDecl.name);
	size_t maxPayloadSize = 0;
	int nextTag = 0;

	for (const auto& field : enumDecl.fields) {
		std::vector<StructField> payload;
		size_t offset = 0;

		for (size_t i = 0; i < field.attributes.size(); ++i) {
			const auto& attr = field.attributes[i];
			std::shared_ptr<Type> attrType = fromDesc(attr.type);
			std::string attrName = attr.name.empty() ? ("_" + std::to_string(i)) : attr.name;
			payload.push_back(StructField{attrName, attrType, offset});
			offset += attrType->getSize();
		}

		if (offset > maxPayloadSize) maxPayloadSize = offset;

		int tag = resolveExplicitValue(field.explicitValue, nextTag);
		nextTag = tag + 1;

		enumTy->addVariant(field.name, tag, std::move(payload));
	}

	enumTy->setSize(prim(BuiltinType::Int)->getSize() + maxPayloadSize);
	return enumTy;
}

void TypeChecker::declareEnum(const EnumDeclExpr& enumDecl) {
	if (enumDecl.isGeneric()) {
		registerGenericEnum(enumDecl);
		return;
	}
	auto sym = std::make_shared<EnumSymbol>(enumDecl.name, buildEnumType(enumDecl));
	if (!scopeManager.declare(enumDecl.name, sym)) {
		reportError(enumDecl.line, enumDecl.col, "Redeclaration of enum: " + enumDecl.name);
	}
	declaredEnums_.insert(&enumDecl);
}

void TypeChecker::registerGenericStruct(const StructDeclExpr& decl) {
	auto it = genericStructTemplates_.find(decl.name);
	if (it != genericStructTemplates_.end() && it->second != &decl) {
		reportError(decl.line, decl.col, "Redeclaration of generic struct: " + decl.name);
		return;
	}
	std::unordered_set<std::string> seen;
	for (const auto& tp : decl.typeParams) {
		if (!seen.insert(tp).second) {
			reportError(decl.line, decl.col,
				"Duplicate type parameter '" + tp + "' in struct '" + decl.name + "'");
		}
	}
	genericStructTemplates_[decl.name] = &decl;
	declaredStructures_.insert(&decl);
}

void TypeChecker::registerGenericFunction(const FunctionDeclExpr& fn) {
	auto it = genericFunctionTemplates_.find(fn.name);
	if (it != genericFunctionTemplates_.end() && it->second != &fn) {
		reportError(fn.line, fn.col, "Redeclaration of generic function: " + fn.name);
		return;
	}
	std::unordered_set<std::string> seen;
	for (const auto& tp : fn.typeParams) {
		if (!seen.insert(tp).second) {
			reportError(fn.line, fn.col,
				"Duplicate type parameter '" + tp + "' in function '" + fn.name + "'");
		}
	}
	genericFunctionTemplates_[fn.name] = &fn;
}

std::shared_ptr<StructType> TypeChecker::instantiateStruct(const std::string& name,
		const std::vector<TypeDesc>& args, size_t line, size_t col) {
	auto tit = genericStructTemplates_.find(name);
	if (tit == genericStructTemplates_.end() || !tit->second) {
		reportError(line, col, "Unknown generic struct type: " + name);
		return std::make_shared<StructType>(name);
	}
	const StructDeclExpr& tmpl = *tit->second;
	if (args.size() != tmpl.typeParams.size()) {
		reportError(line, col,
			"Struct '" + name + "' expects " + std::to_string(tmpl.typeParams.size()) +
			" type argument(s), got " + std::to_string(args.size()));
		return std::make_shared<StructType>(name);
	}

	std::string mangled = mangleGenericName(name, args);
	auto cit = instantiatedStructs_.find(mangled);
	if (cit != instantiatedStructs_.end()) return cit->second;

	auto structure = std::make_shared<StructType>(mangled);
	size_t offset = 0;
	for (const auto& attr : tmpl.attributes) {
		TypeDesc sub = substituteTypeDescParams(attr.type, tmpl.typeParams, args);
		auto fieldType = fromDesc(sub);
		structure->addField(attr.name, fieldType, offset, attr.isPublic);
		if (sub.isUnsignedInteger()) unsignedFields_[mangled].insert(attr.name);
		offset += fieldType->getSize();
	}
	structure->setSize(offset);
	structure->setBaseName(name);
	structure->setGenericArguments(args);
	instantiatedStructs_[mangled] = structure;
	if (!tmpl.methods.empty()) {
		declareStructMethods(mangled, tmpl, args);
		checkPendingMethods(mangled);
	}
	return structure;
}

FunctionDeclExpr* TypeChecker::instantiateFunction(const std::string& name,
		const std::vector<TypeDesc>& args, size_t line, size_t col) {
	auto tit = genericFunctionTemplates_.find(name);
	if (tit == genericFunctionTemplates_.end() || !tit->second) {
		reportError(line, col, "Unknown generic function: " + name);
		return nullptr;
	}
	const FunctionDeclExpr& tmpl = *tit->second;
	if (args.size() != tmpl.typeParams.size()) {
		reportError(line, col,
			"Function '" + name + "' expects " + std::to_string(tmpl.typeParams.size()) +
			" type argument(s), got " + std::to_string(args.size()));
		return nullptr;
	}

	std::string mangled = mangleGenericName(name, args);
	auto cit = instantiatedFunctions_.find(mangled);
	if (cit != instantiatedFunctions_.end()) return cit->second;

	auto clone = tmpl.clone();
	auto* fn = static_cast<FunctionDeclExpr*>(clone.get());
	fn->name = mangled;
	fn->typeParams.clear();
	substituteExprTypeParams(fn, tmpl.typeParams, args);
	instantiatedFunctionStorage_.push_back(std::move(clone));
	instantiatedFunctions_[mangled] = fn;

	declareFunction(*fn);
	visit(*fn);
	return fn;
}

void TypeChecker::registerGenericEnum(const EnumDeclExpr& enumDecl) {
	auto it = genericEnumTemplates_.find(enumDecl.name);
	if (it != genericEnumTemplates_.end() && it->second != &enumDecl) {
		reportError(enumDecl.line, enumDecl.col, "Redeclaration of generic enum: " + enumDecl.name);
		return;
	}
	std::unordered_set<std::string> seen;
	for (const auto& tp : enumDecl.typeParams) {
		if (!seen.insert(tp).second) {
			reportError(enumDecl.line, enumDecl.col,
				"Duplicate type parameter '" + tp + "' in enum '" + enumDecl.name + "'");
		}
	}
	genericEnumTemplates_[enumDecl.name] = &enumDecl;
	declaredEnums_.insert(&enumDecl);
}

TypeDesc TypeChecker::substituteTypeParams(const TypeDesc& desc, const EnumDeclExpr& tmpl,
		const std::vector<TypeDesc>& args) const {
	if (desc.type == DataType::Custom && desc.genericArgs.empty()) {
		for (size_t i = 0; i < tmpl.typeParams.size(); ++i) {
			if (tmpl.typeParams[i] == desc.customTypeName) {
				TypeDesc actual = (i < args.size()) ? args[i] : TypeDesc{};
				if (!desc.dim.empty()) {
					actual.dim.insert(actual.dim.end(), desc.dim.begin(), desc.dim.end());
				}
				if (desc.isReference) {
					actual.isReference = true;
					actual.isMutable = desc.isMutable;
				}
				return actual;
			}
		}
	}
	TypeDesc out = desc;
	out.genericArgs.clear();
	for (const auto& ga : desc.genericArgs) {
		out.genericArgs.push_back(substituteTypeParams(ga, tmpl, args));
	}
	return out;
}

std::shared_ptr<EnumType> TypeChecker::instantiateEnum(const std::string& name,
		const std::vector<TypeDesc>& args, size_t line, size_t col) {
	auto tit = genericEnumTemplates_.find(name);
	if (tit == genericEnumTemplates_.end() || !tit->second) {
		reportError(line, col, "Unknown generic enum type: " + name);
		return std::make_shared<EnumType>(name);
	}
	const EnumDeclExpr& tmpl = *tit->second;
	if (args.size() != tmpl.typeParams.size()) {
		reportError(line, col,
			"Enum '" + name + "' expects " + std::to_string(tmpl.typeParams.size()) +
			" type argument(s), got " + std::to_string(args.size()));
		return std::make_shared<EnumType>(name);
	}

	std::string mangled = mangleGenericName(name, args);
	auto cit = instantiatedEnums_.find(mangled);
	if (cit != instantiatedEnums_.end()) return cit->second;

	if (enumsInstantiating_.count(mangled)) {
		reportError(line, col, "Recursive generic enum instantiation is not supported: " + mangled);
		return std::make_shared<EnumType>(mangled, name);
	}
	enumsInstantiating_.insert(mangled);

	auto enumTy = std::make_shared<EnumType>(mangled, name);
	size_t maxPayloadSize = 0;
	int nextTag = 0;

	for (const auto& field : tmpl.fields) {
		std::vector<StructField> payload;
		size_t offset = 0;
		for (size_t i = 0; i < field.attributes.size(); ++i) {
			const auto& attr = field.attributes[i];
			TypeDesc sub = substituteTypeParams(attr.type, tmpl, args);
			std::shared_ptr<Type> attrType = fromDesc(sub);
			std::string attrName = attr.name.empty() ? ("_" + std::to_string(i)) : attr.name;
			payload.push_back(StructField{attrName, attrType, offset});
			offset += attrType->getSize();
		}
		if (offset > maxPayloadSize) maxPayloadSize = offset;
		int tag = resolveExplicitValue(field.explicitValue, nextTag);
		nextTag = tag + 1;
		enumTy->addVariant(field.name, tag, std::move(payload));
	}
	enumTy->setSize(prim(BuiltinType::Int)->getSize() + maxPayloadSize);
	enumTy->setGenericArguments(args);
	enumsInstantiating_.erase(mangled);
	instantiatedEnums_[mangled] = enumTy;
	return enumTy;
}

// Rejects negative integer constants, descending into (nested) array literals.
void TypeChecker::checkNoNegativeConst(Expression& e, const std::string& what) {
	if (auto* arr = dynamic_cast<ArrayLiteralExpr*>(&e)) {
		for (auto& el : arr->elements)
			if (el) checkNoNegativeConst(*el, what);
		return;
	}
	bool neg = false, zero = false;
	if (constIntSign(&e, neg, zero) && neg)
		reportError(e.line, e.col, "Cannot assign a negative value to unsigned " + what,
				"Unsigned types only hold values >= 0.");
}

bool TypeChecker::isUnsignedField(const std::string& s, const std::string& f) const {
	auto it = unsignedFields_.find(s);
	return it != unsignedFields_.end() && it->second.count(f);
}

std::string TypeChecker::escapingLocal(Expression& e) {
	auto danglingOf = [&](IdentifierExpr* id) -> std::string {
		if (!id) return "";
		auto sym = scopeManager.lookup(id->name);
		if (!sym) return "";
		auto it = localInfo_.find(sym.get());
		return it == localInfo_.end() ? "" : it->second.dangling;
	};

	if (auto* b = dynamic_cast<BorrowExpr*>(&e)) {
		if (!b->expr) return "";
		auto* id = rootIdent(b->expr.get());
		if (!id) return "";
		auto sym = scopeManager.lookup(id->name);
		if (!sym || !localInfo_.count(sym.get())) return "";
		if (isRefType(sym->getType())) return danglingOf(id);
		return id->name; // borrowing a local value
	}
	if (auto* id = dynamic_cast<IdentifierExpr*>(&e)) return danglingOf(id);
	if (auto* ma = dynamic_cast<MemberAccessExpr*>(&e)) return danglingOf(rootIdent(ma));

	if (auto* sc = dynamic_cast<StructCreateExpr*>(&e)) {
		for (auto& arg : sc->arguments) {
			if (!arg) continue;
			std::string s = escapingLocal(*arg);
			if (!s.empty()) return s;
		}
	}

	if (auto* call = dynamic_cast<CallExpr*>(&e)) {
		auto* callee = dynamic_cast<IdentifierExpr*>(call->callee.get());
		if (!callee) return "";
		auto fsym = scopeManager.lookup(callee->name);
		if (!fsym || fsym->getType()->getKind() != TypeKind::Function) return "";

		auto* fn = static_cast<FunctionType*>(fsym->getType().get());
		// A function returning plain data (int, str, ...) cannot leak a borrow.
		if (!carriesReference(fn->getReturnType())) return "";

		const auto& params = fn->getParamTypes();
		for (size_t i = 0; i < call->arguments.size() && i < params.size(); ++i) {
			if (!call->arguments[i] || !carriesReference(params[i])) continue;
			std::string s = escapingLocal(*call->arguments[i]);
			if (!s.empty()) return s;
		}
	}

	return "";
}

// ---------- Type conversion helpers ----------

std::shared_ptr<Type> TypeChecker::fromDesc(const TypeDesc& d) {
	std::shared_ptr<Type> baseType = prim(BuiltinType::Void);
	switch (d.type) {
		case DataType::I8:
		case DataType::U8:
		case DataType::I16:
		case DataType::U16:
		case DataType::I32:
		case DataType::UInt:
		case DataType::Int:
		case DataType::I64:
		case DataType::U32:
		case DataType::U64:
			baseType = prim(BuiltinType::Int);
			break;
		case DataType::F32:
		case DataType::F64:
		case DataType::Float:
			baseType = prim(BuiltinType::Float);
			break;
		case DataType::Bool:  baseType = prim(BuiltinType::Bool);  break;
		case DataType::Char:  baseType = prim(BuiltinType::Char);  break;
		case DataType::Str:   baseType = prim(BuiltinType::Str);   break;
		case DataType::Ptr:   baseType = prim(BuiltinType::Ptr); break;
		case DataType::Void:  baseType = prim(BuiltinType::Void);  break;
		case DataType::Custom: {
								   std::string name = d.customTypeName;
								   if (name.empty() && d.customName) name = tokenText(*d.customName);
								   if (!d.genericArgs.empty()) {
									   if (genericEnumTemplates_.count(name)) {
										   baseType = instantiateEnum(name, d.genericArgs, 0, 0);
									   } else if (genericStructTemplates_.count(name)) {
										   baseType = instantiateStruct(name, d.genericArgs, 0, 0);
									   } else {
										   reportError("Unknown generic type: " + name);
										   return prim(BuiltinType::Void);
									   }
									   break;
								   }
								   if (genericEnumTemplates_.count(name) || genericStructTemplates_.count(name)) {
									   reportError("Generic type '" + name + "' requires type arguments, e.g. " + name + "<i32>");
									   return prim(BuiltinType::Void);
								   }
								   auto sym = scopeManager.lookup(name);

								   if (!sym || (sym->getKind() != SymbolKind::Struct && sym->getKind() != SymbolKind::Enum)) {
									   reportError("Unknown type: " + name);
									   return prim(BuiltinType::Void);
								   }
								   baseType = sym->getType();
								   break;
							   }
	}

	if (!d.dim.empty()) {
		for (auto it = d.dim.rbegin(); it != d.dim.rend(); ++it) {
			// -1 ('?') means unknown length; store it as the sentinel SIZE_MAX.
			const size_t len = (*it < 0) ? static_cast<size_t>(-1) : static_cast<size_t>(*it);
			baseType = std::make_shared<ArrayType>(baseType, len);
		}
	}

	if (d.isReference) {
		return std::make_shared<ReferenceType>(baseType, d.isMutable);
	}

	return baseType;
}

TypeDesc TypeChecker::toDesc(const std::shared_ptr<Type>& type) const {
	TypeDesc d;
	if (!type) return d;
	switch (type->getKind()) {
		case TypeKind::Primitive:
			switch (static_cast<const PrimitiveType*>(type.get())->getBuiltinType()) {
				case BuiltinType::Int:   d.type = DataType::Int;   break;
				case BuiltinType::Float: d.type = DataType::Float; break;
				case BuiltinType::Bool:  d.type = DataType::Bool;  break;
				case BuiltinType::Char:  d.type = DataType::Char;  break;
				case BuiltinType::Str:   d.type = DataType::Str;   break;
				case BuiltinType::Ptr:   d.type = DataType::Ptr;   break;
				case BuiltinType::Void:  d.type = DataType::Void;  break;
			}
			break;
		case TypeKind::Struct: {
			auto* st = static_cast<const StructType*>(type.get());
			d.type = DataType::Custom;
			if (!st->getGenericArguments().empty()) {
				d.customTypeName = st->getBaseName();
				d.genericArgs = st->getGenericArguments();
			} else {
				d.customTypeName = st->getName();
			}
			break;
		}
		case TypeKind::Enum: {
			auto* et = static_cast<const EnumType*>(type.get());
			d.type = DataType::Custom;
			if (!et->getGenericArguments().empty()) {
				d.customTypeName = et->getBaseName();
				d.genericArgs = et->getGenericArguments();
			} else {
				d.customTypeName = et->getName();
			}
			break;
		}
		case TypeKind::Array: {
								  auto* arrType = static_cast<const ArrayType*>(type.get());
								  d.dim.push_back(arrType->getArrayLength() == static_cast<size_t>(-1) ? -1 : static_cast<int>(arrType->getArrayLength()));
								  // Unroll multi-dimensional arrays if nested
								  auto inner = arrType->getElementType();
								  while (inner->getKind() == TypeKind::Array) {
									  auto* innerArr = static_cast<const ArrayType*>(inner.get());
									  d.dim.push_back(innerArr->getArrayLength() == static_cast<size_t>(-1) ? -1 : static_cast<int>(innerArr->getArrayLength()));
									  inner = innerArr->getElementType();
								  }
								  TypeDesc innerDesc = toDesc(inner);
								  d.type = innerDesc.type;
								  d.customName = innerDesc.customName;
								  d.customTypeName = innerDesc.customTypeName;
								  break;
							  }
		case TypeKind::Function:
							  d.type = DataType::Void;
							  break;
		case TypeKind::Reference: {
									  auto* refType = static_cast<const ReferenceType*>(type.get());
									  d.isReference = true;
									  d.isMutable = refType->isMutable();

									  TypeDesc innerDesc = toDesc(refType->getInnerType());
  									d.type = innerDesc.type;
									d.customName = innerDesc.customName;
									d.customTypeName = innerDesc.customTypeName;
									d.genericArgs = innerDesc.genericArgs;
									d.dim = innerDesc.dim;
									break;
								  }
	}
	return d;
}

std::shared_ptr<Type> TypeChecker::typeOf(Expression& node) {
	currentType = prim(BuiltinType::Void);
	node.accept(*this);
	return currentType ? currentType : prim(BuiltinType::Void);
}

std::shared_ptr<Type> TypeChecker::valueTypeOf(Expression& node) {
	return stripRef(typeOf(node));
}

bool TypeChecker::isWritable(Expression& e) {
	if (auto* id = dynamic_cast<IdentifierExpr*>(&e)) {
		auto sym = scopeManager.lookup(id->name);
		if (!sym) return true;
		if (auto* vs = dynamic_cast<VarSymbol*>(sym.get()); vs && vs->isConst()) return false;
		auto ty = sym->getType();
		if (isRefType(ty)) return static_cast<const ReferenceType*>(ty.get())->isMutable();
		return true;
	}
	if (auto* ma = dynamic_cast<MemberAccessExpr*>(&e)) {
		if (!ma->object) return false;
		Expression& obj = *ma->object;
		if (dynamic_cast<IdentifierExpr*>(&obj) ||
				dynamic_cast<MemberAccessExpr*>(&obj) ||
				dynamic_cast<ArrayIndexExpr*>(&obj))
			return isWritable(obj);
		auto ty = typeOf(obj);
		return isRefType(ty) && static_cast<const ReferenceType*>(ty.get())->isMutable();
	}
	if (auto* ai = dynamic_cast<ArrayIndexExpr*>(&e)) {
		if (!ai->array) return false;
		return isWritable(*ai->array);
	}
	return false;
}

TypeDesc TypeChecker::check(Expression& node) {
	return toDesc(typeOf(node));
}

// ---------- Functions ----------

std::shared_ptr<FunctionType> TypeChecker::buildFunctionType(const FunctionDeclExpr& fn) {
	std::vector<std::shared_ptr<Type>> params;
	std::vector<bool> unsignedFlags;
	params.reserve(fn.params.size());
	for (const auto& p : fn.params) {
		params.push_back(fromDesc(p.type));
		unsignedFlags.push_back(isUnsignedDesc(p.type));
	}
	fnParamUnsigned_[fn.name] = std::move(unsignedFlags);
	return std::make_shared<FunctionType>(fromDesc(fn.returnType), std::move(params));
}

std::shared_ptr<StructType> TypeChecker::buildStructureType(const StructDeclExpr& structures) {
	auto structure = std::make_shared<StructType>(structures.name);

	size_t currentOffset = 0;

	for (const auto& att : structures.attributes) {
		std::shared_ptr<Type> fieldType = fromDesc(att.type);

		size_t fieldOffset = currentOffset;

		structure->addField(att.name, fieldType, fieldOffset, att.isPublic);
		if (isUnsignedDesc(att.type)) unsignedFields_[structures.name].insert(att.name);

		currentOffset += fieldType->getSize();
	}

	structure->setSize(currentOffset);

	return structure;
}

void TypeChecker::declareFunction(const FunctionDeclExpr& fn) {
	if (fn.isGeneric()) {
		registerGenericFunction(fn);
		return;
	}
	auto sym = std::make_shared<FunctionSymbol>(fn.name, buildFunctionType(fn));
	if (!scopeManager.declare(fn.name, sym)) {
		reportError(fn.line, fn.col, "Redeclaration of function: " + fn.name);
	}
	declaredFunctions_.insert(&fn);
}

void TypeChecker::declareStructures(const StructDeclExpr& structures) {
	if (structures.isGeneric()) {
		registerGenericStruct(structures);
		return;
	}
	auto sym = std::make_shared<StructSymbol>(structures.name, buildStructureType(structures));
	if (!scopeManager.declare(structures.name, sym)) {
		reportError(structures.line, structures.col, "Redeclaration of structure: " + structures.name);
	}
	declaredStructures_.insert(&structures);
	structDecls_[structures.name] = &structures;
	if (!structures.methods.empty()) {
		declareStructMethods(structures.name, structures, {});
	}
}

void TypeChecker::initialize(const ExprPtr& m) {
	if (!m) return;

	// Visit imports first so imported types are in scope for top-level
	// declarations (function signatures, struct fields).
	if (auto* topBlock = dynamic_cast<Block*>(m.get())) {
		for (const auto& expr : topBlock->expressions) {
			if (auto* imp = dynamic_cast<ImportExpr*>(expr.get())) {
				visit(*imp);
			}
		}
	}

	auto registerTopLevel = [&](auto& self, Expression* node) -> void {
		if (!node) return;
		if (auto* block = dynamic_cast<Block*>(node)) {
			for (const auto& expr : block->expressions) {
				self(self, expr.get());
			}
		} else if (auto* fn = dynamic_cast<FunctionDeclExpr*>(node)) {
			this->declareFunction(*fn);
		} else if (auto* structObj = dynamic_cast<StructDeclExpr*>(node)) {
			this->declareStructures(*structObj);
		} else if (auto* enumObj = dynamic_cast<EnumDeclExpr*>(node)) {
			this->declareEnum(*enumObj);
		} else if (auto* typeObj = dynamic_cast<TypeDeclExpr*>(node)) {
			this->typeDecls_[typeObj->name] = typeObj;
		} else if (auto* traitObj = dynamic_cast<TraitDeclExpr*>(node)) {
			this->traits_[traitObj->name] = traitObj;
			// A trait name is also a type name for trait-typed variables.
			if (!scopeManager.lookup(traitObj->name)) {
				auto sym = std::make_shared<StructSymbol>(traitObj->name,
					std::make_shared<StructType>(traitObj->name));
				scopeManager.declare(traitObj->name, sym);
			}
		} else if (auto* implObj = dynamic_cast<ImplDeclExpr*>(node)) {
			if (implObj->targetArgs.empty()) {
				this->traitImpls_[implObj->traitName].insert(implObj->targetName);
			}
		}
	};

	registerTopLevel(registerTopLevel, m.get());
	typeOf(*m);
}

void TypeChecker::visit(FunctionDeclExpr& node) {
	if (node.isGeneric()) {
		registerGenericFunction(node);
		currentType = prim(BuiltinType::Void);
		return;
	}
	if (!declaredFunctions_.count(&node)) declareFunction(node);

	if ((node.isExtern || node.isExport) && !isSupportedAbi(node.abi)) {
		reportError(
				node.line,
				node.col,
				"Unsupported ABI '" + *node.abi + "' on function '" + node.name + "'",
				"Currently only \"C\" ABI is supported."
				);
	}

	if (node.isExtern && node.body) {
		reportError(
				node.line,
				node.col,
				"Extern function '" + node.name + "' cannot have a body"
				);
	}

	if (!node.isExtern && !node.body && node.name != "Printf" && node.name != "Println") {
		reportError(
				node.line,
				node.col,
				"Non-extern function '" + node.name + "' must have a body"
				);
	}

	if ((node.isExtern || node.isExport) && node.abi.has_value() && *node.abi == "C") {
		auto retTy = fromDesc(node.returnType);
		if (!isCAbyType(retTy, /*isReturn=*/true)) {
			reportError(
					node.line,
					node.col,
					"Return type '" + retTy->toString() + "' of C-ABI function '" + node.name + "' is not C-compatible"
					);
		}

		for (size_t i = 0; i < node.params.size(); ++i) {
			auto paramTy = fromDesc(node.params[i].type);
			if (!isCAbyType(paramTy, /*isReturn=*/false)) {
				reportError(
						node.line,
						node.col,
						"Parameter '" + node.params[i].name + "' of type '" + paramTy->toString() +
						"' in C-ABI function '" + node.name + "' is not C-compatible"
						);
			}
		}
	}

	scopeManager.enterScope();
	bool hasSelfParam = false;
	std::shared_ptr<Type> selfParamType;
	for (const auto& p : node.params) {
		auto sym = std::make_shared<VarSymbol>(p.name, fromDesc(p.type), /*isInitialized=*/true);
		localInfo_[sym.get()] = {};
		if (isUnsignedDesc(p.type)) unsignedVars_.insert(sym.get());
		if (!scopeManager.declare(p.name, sym)) {
			reportError(node.line, node.col, "Duplicate parameter '" + p.name + "' in function " + node.name);
		}
		if (p.name == "self") {
			hasSelfParam = true;
			selfParamType = fromDesc(p.type);
		}
	}
	if (hasSelfParam) {
		auto alias = std::make_shared<VarSymbol>("this", selfParamType, /*isInitialized=*/true);
		localInfo_[alias.get()] = {};
		scopeManager.declare("this", alias);
	}

	auto prevReturn = currentReturnType;
	auto prevReturnUnsigned = currentReturnUnsigned_;
	currentReturnType = fromDesc(node.returnType);
	currentReturnUnsigned_ = isUnsignedDesc(node.returnType);
	if (node.body) typeOf(*node.body);
	currentReturnType = prevReturn;
	currentReturnUnsigned_ = prevReturnUnsigned;

	scopeManager.exitScope();
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::declareStructMethods(const std::string& structName, const StructDeclExpr& decl,
		const std::vector<TypeDesc>& args, bool queueBody) {
	if (methodNames_.count(structName)) return;
	auto& table = methodNames_[structName];
	auto& mutTable = methodMut_[structName];
	auto& publicTable = methodPublic_[structName];
	for (auto& mExpr : decl.methods) {
		auto* m = dynamic_cast<FunctionDeclExpr*>(mExpr.get());
		if (!m) continue;

		const bool mutSelf = m->hasMutableSelf();
		const bool isPublic = m->isPublic;
		auto clone = m->clone();
		auto* fn = static_cast<FunctionDeclExpr*>(clone.get());
		const std::string methodName = fn->name;
		fn->name = structName + "$" + methodName;
		if (decl.isGeneric()) substituteExprTypeParams(fn, decl.typeParams, args);

		// The receiver is `self`: it can be written explicitly or omitted.
		if (!fn->params.empty() && fn->params[0].name == "self") {
			fn->params.erase(fn->params.begin());
		}
		TypeDesc selfType;
		selfType.type = DataType::Custom;
		selfType.customTypeName = decl.name;
		selfType.genericArgs = args;
		selfType.isReference = true;
		selfType.isMutable = mutSelf;
		fn->params.insert(fn->params.begin(), Parameter("self", selfType, mutSelf, true, std::nullopt));

		methodFunctionStorage_.push_back(std::move(clone));
		table[methodName] = fn->name;
		mutTable[methodName] = mutSelf;
		publicTable[methodName] = isPublic;
		declareFunction(*fn);
		if (queueBody) unvisitedMethods_[structName].push_back(fn);
	}
}

void TypeChecker::checkPendingMethods(const std::string& structName) {
	auto it = unvisitedMethods_.find(structName);
	if (it == unvisitedMethods_.end()) return;
	auto pending = std::move(it->second);
	unvisitedMethods_.erase(it);
	auto prevStruct = currentStructName_;
	currentStructName_ = structName;
	for (auto* fn : pending) {
		if (fn) visit(*fn);
	}
	currentStructName_ = prevStruct;
}

bool TypeChecker::inferTypeArgs(const FunctionDeclExpr& tmpl,
		const std::vector<std::shared_ptr<Type>>& argTypes,
		std::vector<TypeDesc>& out, std::string& missingParam) {
	std::vector<std::optional<TypeDesc>> binds(tmpl.typeParams.size());

	auto unify = [&](auto&& self, const TypeDesc& p, const TypeDesc& a) -> void {
		if (p.type == DataType::Custom && p.genericArgs.empty() && p.dim.empty()) {
			for (size_t i = 0; i < tmpl.typeParams.size(); ++i) {
				if (tmpl.typeParams[i] == p.customTypeName) {
					if (!binds[i]) binds[i] = a;
					return;
				}
			}
		}
		if (!p.dim.empty()) {
			TypeDesc pp = p;
			pp.dim.clear();
			TypeDesc aa = a;
			aa.dim.clear();
			self(self, pp, aa);
			return;
		}
		if (p.type == DataType::Custom && !p.genericArgs.empty()) {
			if (a.type != DataType::Custom || a.customTypeName != p.customTypeName) return;
			size_t n = std::min(p.genericArgs.size(), a.genericArgs.size());
			for (size_t k = 0; k < n; ++k) self(self, p.genericArgs[k], a.genericArgs[k]);
		}
	};

	size_t n = std::min(tmpl.params.size(), argTypes.size());
	for (size_t i = 0; i < n; ++i) {
		if (!argTypes[i]) continue;
		unify(unify, tmpl.params[i].type, toDesc(stripRef(argTypes[i])));
	}

	out.clear();
	for (size_t i = 0; i < tmpl.typeParams.size(); ++i) {
		if (!binds[i]) {
			missingParam = tmpl.typeParams[i];
			return false;
		}
		out.push_back(*binds[i]);
	}
	return true;
}

void TypeChecker::visit(BorrowExpr& node) {
	if (!node.expr) {
		currentType = prim(BuiltinType::Void);
		return;
	}
	auto innerType = typeOf(*node.expr);

	if (node.isMutable && !isWritable(*node.expr)) {
		reportError(node.line, node.col, "Cannot take a mutable reference (&mut) here: the value is behind an immutable reference or is not an assignable location");
	}

	currentType = std::make_shared<ReferenceType>(stripRef(innerType), node.isMutable);
}

// Structure
void TypeChecker::visit(StructDeclExpr& node) {
	if (node.isGeneric()) {
		registerGenericStruct(node);
		currentType = prim(BuiltinType::Void);
		return;
	}
	if (!declaredStructures_.count(&node)) declareStructures(node);
	if (!node.methods.empty()) checkPendingMethods(node.name);
	for (const auto& emb : node.embeds) {
		reportError(node.line, node.col,
			"Cannot embed unknown type '" + emb.typeName + "' in structure '" + node.name + "'");
	}
	checkStructConformance(node);

	scopeManager.enterScope();
	for (const auto& p : node.attributes) {
		auto sym = std::make_shared<VarSymbol>(p.name, fromDesc(p.type), /*isInitialized=*/true);
		if (!scopeManager.declare(p.name, sym)) {
			reportError(node.line, node.col, "Duplicate Attribute '" + p.name + "' in structure " + node.name);
		}
	}

	scopeManager.exitScope();
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(TypeDeclExpr& /*node*/) {
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(TraitDeclExpr& /*node*/) {
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(ImplDeclExpr& node) {
	checkTraitImpl(node);
	currentType = prim(BuiltinType::Void);
}

static TypeDesc replaceSelfDesc(TypeDesc d, const std::string& selfName) {
	if (d.type == DataType::Custom && d.genericArgs.empty() && d.customTypeName == "Self") {
		d.customTypeName = selfName;
	}
	for (auto& ga : d.genericArgs) ga = replaceSelfDesc(ga, selfName);
	return d;
}

void TypeChecker::checkStructConformance(const StructDeclExpr& decl) {
	for (const auto& contractName : decl.conformsTo) {
		auto it = typeDecls_.find(contractName);
		if (it == typeDecls_.end() || !it->second) {
			reportError(decl.line, decl.col,
				"Unknown contract type '" + contractName + "' for structure '" + decl.name + "'");
			continue;
		}
		for (const auto& req : it->second->fields) {
			const StructureField* found = nullptr;
			for (const auto& f : decl.attributes) {
				if (f.name == req.name) { found = &f; break; }
			}
			if (!found) {
				reportError(decl.line, decl.col,
					"Structure '" + decl.name + "' does not satisfy contract '" + contractName +
					"': missing field '" + req.name + "'");
				continue;
			}
			if (typeDescKey(found->type) != typeDescKey(req.type)) {
				reportError(decl.line, decl.col,
					"Structure '" + decl.name + "' does not satisfy contract '" + contractName +
					"': field '" + req.name + "' has type '" + typeDescKey(found->type) +
					"' but contract expects '" + typeDescKey(req.type) + "'");
			}
		}
	}
}

void TypeChecker::checkTraitImpl(const ImplDeclExpr& node) {
	auto traitIt = traits_.find(node.traitName);
	if (traitIt == traits_.end() || !traitIt->second) {
		reportError(node.line, node.col, "Unknown trait '" + node.traitName + "'");
		return;
	}
	if (!structDecls_.count(node.targetName) && !genericStructTemplates_.count(node.targetName)) {
		reportError(node.line, node.col, "Unknown type '" + node.targetName + "' in impl");
		return;
	}
	registerTraitImplTarget(node.traitName, node.targetName, node.targetArgs);

	auto nonSelfParams = [](const FunctionDeclExpr& fn) {
		std::vector<TypeDesc> out;
		for (size_t i = 0; i < fn.params.size(); ++i) {
			if (i == 0 && fn.params[i].name == "self") continue;
			out.push_back(fn.params[i].type);
		}
		return out;
	};

	for (const auto& tmExpr : traitIt->second->methods) {
		auto* tm = dynamic_cast<FunctionDeclExpr*>(tmExpr.get());
		if (!tm) continue;

		FunctionDeclExpr* im = nullptr;
		for (const auto& m : node.methods) {
			auto* f = dynamic_cast<FunctionDeclExpr*>(m.get());
			if (f && f->name == tm->name) { im = f; break; }
		}
		if (!im) {
			reportError(node.line, node.col,
				"Type '" + node.targetName + "' does not implement method '" + tm->name +
				"' of trait '" + node.traitName + "'");
			continue;
		}

		if (tm->hasMutableSelf() != im->hasMutableSelf()) {
			reportError(node.line, node.col,
				"Method '" + tm->name + "' of type '" + node.targetName +
				"' does not match the mutability of trait '" + node.traitName + "'");
		}

		auto traitParams = nonSelfParams(*tm);
		auto implParams = nonSelfParams(*im);
		if (traitParams.size() != implParams.size()) {
			reportError(node.line, node.col,
				"Method '" + tm->name + "' of type '" + node.targetName +
				"' has the wrong number of parameters for trait '" + node.traitName + "'");
			continue;
		}
		for (size_t i = 0; i < traitParams.size(); ++i) {
			auto expected = replaceSelfDesc(traitParams[i], node.targetName);
			if (typeDescKey(expected) != typeDescKey(implParams[i])) {
				reportError(node.line, node.col,
					"Parameter " + std::to_string(i + 1) + " of method '" + tm->name +
					"' does not match trait '" + node.traitName + "'");
			}
		}
		auto expectedRet = replaceSelfDesc(tm->returnType, node.targetName);
		if (typeDescKey(expectedRet) != typeDescKey(im->returnType)) {
			reportError(node.line, node.col,
				"Return type of method '" + tm->name + "' does not match trait '" +
				node.traitName + "'");
		}
	}
}

void TypeChecker::registerTraitImplTarget(const std::string& traitName, const std::string& targetName,
		const std::vector<TypeDesc>& targetArgs) {
	if (targetArgs.empty()) {
		traitImpls_[traitName].insert(targetName);
		return;
	}
	auto git = genericStructTemplates_.find(targetName);
	if (git != genericStructTemplates_.end() && git->second &&
			git->second->typeParams.size() == targetArgs.size()) {
		bool allParams = true;
		for (size_t i = 0; i < targetArgs.size(); ++i) {
			const auto& a = targetArgs[i];
			if (a.type != DataType::Custom || !a.genericArgs.empty() || !a.dim.empty() ||
				a.isReference || a.customTypeName != git->second->typeParams[i]) {
				allParams = false;
				break;
			}
		}
		if (allParams) {
			traitImpls_[traitName].insert(targetName);
			return;
		}
	}
	traitImpls_[traitName].insert(mangleGenericName(targetName, targetArgs));
}

bool TypeChecker::isTraitFreeTypeName(const std::string& name) const {
	if (name.empty()) return false;
	if (genericStructTemplates_.count(name) || genericEnumTemplates_.count(name)) return false;
	if (structDecls_.count(name) || typeDecls_.count(name) || traits_.count(name)) return false;
	return !scopeManager.lookup(name);
}

bool TypeChecker::isConstRoot(Expression& e) {
	if (auto* id = dynamic_cast<IdentifierExpr*>(&e)) {
		auto sym = scopeManager.lookup(id->name);
		auto* vs = dynamic_cast<VarSymbol*>(sym.get());
		return vs && vs->isConst();
	}
	if (auto* ma = dynamic_cast<MemberAccessExpr*>(&e)) {
		return ma->object && isConstRoot(*ma->object);
	}
	if (auto* ai = dynamic_cast<ArrayIndexExpr*>(&e)) {
		return ai->array && isConstRoot(*ai->array);
	}
	return false;
}

void TypeChecker::visit(StructCreateExpr& node)
{
	if (!node.structObj) { currentType = prim(BuiltinType::Void); return; }

	auto structType = typeOf(*node.structObj);

	if (structType->getKind() != TypeKind::Struct) {
		reportError(node.line, node.col, "Called expression is not a structure");
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto* strct = static_cast<StructType*>(structType.get());
	const auto& fields = strct->getOrderedFields();

	// Fill omitted trailing fields from their declared default values.
	if (auto* id = dynamic_cast<IdentifierExpr*>(node.structObj.get())) {
		const StructDeclExpr* decl = nullptr;
		if (!id->typeArgs.empty()) {
			auto it = genericStructTemplates_.find(id->name);
			if (it != genericStructTemplates_.end()) decl = it->second;
		} else {
			auto it = structDecls_.find(id->name);
			if (it != structDecls_.end()) decl = it->second;
		}
		if (decl && node.arguments.size() < fields.size() && node.arguments.size() < decl->attributes.size()) {
			size_t have = node.arguments.size();
			for (size_t i = have; i < fields.size() && i < decl->attributes.size(); ++i) {
				const auto& attr = decl->attributes[i];
				if (attr.defaultVal && *attr.defaultVal) {
					node.arguments.push_back((*attr.defaultVal)->clone());
				} else {
					reportError(node.line, node.col,
						"Missing value for field '" + attr.name + "' of '" + decl->name + "'");
					break;
				}
			}
		}
	}

	std::vector<std::shared_ptr<Type>> argTypes;
	argTypes.reserve(node.arguments.size());

	for (size_t i = 0; i < node.arguments.size(); ++i) {
		if (!node.arguments[i]) continue;

		bool isSkip = false;
		if (auto* id = dynamic_cast<IdentifierExpr*>(node.arguments[i].get()); id && id->name == "_") {
			isSkip = true;
		}

		if (isSkip) {
			if (i < fields.size()) {
				argTypes.push_back(fields[i].type);
			} else {
				argTypes.push_back(prim(BuiltinType::Void));
			}
		} else {
			argTypes.push_back(typeOf(*node.arguments[i]));
		}
	}

	if (fields.size() != argTypes.size()) {
		reportError(node.line, node.col, "Expected " + std::to_string(fields.size()) + " argument(s) but got " + std::to_string(argTypes.size()));
	} else {
		for (size_t i = 0; i < fields.size(); ++i) {
			if (!fields[i].type->equals(argTypes[i].get())) {
				reportError(node.line, node.col, "Argument " + std::to_string(i + 1) + " ('" + fields[i].name + "'): expected " + fields[i].type->toString() + " but got " + argTypes[i]->toString());
			}
		}
	}

	// Unsigned fields can't be initialised with a negative constant.
	for (size_t i = 0; i < fields.size() && i < node.arguments.size(); ++i) {
		if (!node.arguments[i]) continue;
		if (auto* id = dynamic_cast<IdentifierExpr*>(node.arguments[i].get()); id && id->name == "_") {
			continue;
		}
		if (isUnsignedField(strct->getName(), fields[i].name))
			checkNoNegativeConst(*node.arguments[i], "field '" + fields[i].name + "'");
	}

	currentType = structType;
}

void TypeChecker::visit(MemberAccessExpr &node)
{
	if (!node.object) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto baseType = typeOf(*node.object);

	if (baseType->getKind() == TypeKind::Reference) {
		baseType = static_cast<const ReferenceType*>(baseType.get())->getInnerType();
	}

	if (baseType->getKind() == TypeKind::Array || isPrim(baseType, BuiltinType::Str)) {
		if (node.memberName == "length") {
			currentType = prim(BuiltinType::Int);
			return;
		}
	}

	if (baseType->getKind() != TypeKind::Struct) {
		reportError(node.line, node.col, "Member access '.' applied to non-structure type");
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto* strct = static_cast<StructType*>(baseType.get());
	const auto* field = strct->getField(node.memberName);

	if (!field) {
		reportError(node.line, node.col, "Structure '" + strct->getName() + "' has no member named '" + node.memberName + "'");
		currentType = prim(BuiltinType::Void);
		return;
	}

	if (!field->isPublic && currentStructName_ != strct->getName()) {
		reportError(node.line, node.col,
			"Field '" + node.memberName + "' of structure '" + strct->getName() + "' is private");
	}

	if (isUnsignedField(strct->getName(), node.memberName)) unsignedExprs_.insert(&node);
	currentType = field->type;
}

bool TypeChecker::isTypeCompatible(const std::shared_ptr<Type>& expected, const Type* actual) {
	if (!expected || !actual) return false;

	if (expected->getKind() == TypeKind::Reference && actual->getKind() == TypeKind::Reference) {
		auto* expRef = static_cast<const ReferenceType*>(expected.get());
		auto* actRef = static_cast<const ReferenceType*>(actual);

		if (!expRef->getInnerType()->equals(actRef->getInnerType().get())) return false;
		return !expRef->isMutable() || actRef->isMutable();
	}
	if (expected->getKind() == TypeKind::Struct && actual->getKind() == TypeKind::Struct) {
		auto* expStruct = static_cast<const StructType*>(expected.get());
		auto* actStruct = static_cast<const StructType*>(actual);
		if (expStruct->getName() == actStruct->getName()) return true;
		// A trait type accepts any structure that has an impl for it.
		auto traitIt = traits_.find(expStruct->getName());
		if (traitIt != traits_.end()) {
			auto implIt = traitImpls_.find(expStruct->getName());
			if (implIt == traitImpls_.end()) return false;
			// Generic impls are stored by base name; concrete impls by name.
			return implIt->second.count(actStruct->getName()) > 0 ||
				implIt->second.count(actStruct->getBaseName()) > 0;
		}
		return false;
	}
	return expected->equals(actual);
}

// ---------- Enums, Match & Switch ----------

void TypeChecker::visit(EnumDeclExpr& node) {
	if (node.isGeneric()) {
		registerGenericEnum(node);
		currentType = prim(BuiltinType::Void);
		return;
	}
	if (!declaredEnums_.count(&node)) declareEnum(node);
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(EnumCreateExpr& node) {
	if (genericEnumTemplates_.count(node.enumName)) {
		reportError(node.line, node.col,
			"Generic enum '" + node.enumName + "' requires type arguments");
		currentType = prim(BuiltinType::Void);
		return;
	}
	auto sym = scopeManager.lookup(node.enumName);
	if (!sym || sym->getKind() != SymbolKind::Enum) {
		reportError(node.line, node.col, "Unknown enum type: " + node.enumName);
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto enumType = sym->getType();
	auto* enumTy = static_cast<EnumType*>(enumType.get());
	const auto* variant = enumTy->getVariant(node.variantName);
	if (!variant) {
		reportError(node.line, node.col,
				"Enum '" + enumTy->getName() + "' has no variant named '" + node.variantName + "'");
		currentType = prim(BuiltinType::Void);
		return;
	}

	const auto& expectedFields = variant->payloadFields;
	if (expectedFields.size() != node.args.size()) {
		reportError(node.line, node.col,
				"Variant '" + enumTy->getName() + "::" + variant->name + "' expects " +
				std::to_string(expectedFields.size()) + " argument(s), got " +
				std::to_string(node.args.size()));
	}

	size_t checkCount = std::min(expectedFields.size(), node.args.size());
	for (size_t i = 0; i < checkCount; ++i) {
		if (!node.args[i]) continue;
		auto argTy = valueTypeOf(*node.args[i]);
		if (!isTypeCompatible(expectedFields[i].type, argTy.get())) {
			reportError(node.line, node.col,
					"Argument " + std::to_string(i + 1) + " of variant '" + variant->name +
					"': expected " + expectedFields[i].type->toString() + " but got " + argTy->toString());
		}
	}

	currentType = enumType;
}

void TypeChecker::visit(EnumGetExpr& node) {
	if (!node.target) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto baseType = stripRef(typeOf(*node.target));
	if (baseType->getKind() != TypeKind::Enum) {
		reportError(node.line, node.col,
				"Enum payload access applied to non-enum type: " + baseType->toString());
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto* enumTy = static_cast<EnumType*>(baseType.get());

	// Handle `EnumName::VariantName` when `target` is the enum type itself
	if (!node.expectedVariant && node.kind == EnumGetKind::NamedField) {
		if (const auto* variant = enumTy->getVariant(node.fieldName)) {
			(void)variant;
			currentType = baseType;
			return;
		}
	}

	if (node.expectedVariant) {
		const auto* variant = enumTy->getVariant(*node.expectedVariant);
		if (!variant) {
			reportError(node.line, node.col,
					"Enum '" + enumTy->getName() + "' has no variant named '" + *node.expectedVariant + "'");
			currentType = prim(BuiltinType::Void);
			return;
		}

		if (node.kind == EnumGetKind::NamedField) {
			for (const auto& f : variant->payloadFields) {
				if (f.name == node.fieldName) {
					currentType = f.type;
					return;
				}
			}
			reportError(node.line, node.col,
					"Variant '" + variant->name + "' has no field named '" + node.fieldName + "'");
			currentType = prim(BuiltinType::Void);
			return;
		}

		if (node.fieldIndex >= variant->payloadFields.size()) {
			reportError(node.line, node.col,
					"Variant '" + variant->name + "' has no payload field at index " +
					std::to_string(node.fieldIndex));
			currentType = prim(BuiltinType::Void);
			return;
		}

		currentType = variant->payloadFields[node.fieldIndex].type;
		return;
	}

	if (node.kind == EnumGetKind::NamedField) {
		for (const auto& v : enumTy->getVariants()) {
			for (const auto& f : v.payloadFields) {
				if (f.name == node.fieldName) {
					currentType = f.type;
					return;
				}
			}
		}
		reportError(node.line, node.col,
				"Enum '" + enumTy->getName() + "' has no payload field named '" + node.fieldName + "'");
		currentType = prim(BuiltinType::Void);
		return;
	}

	for (const auto& v : enumTy->getVariants()) {
		if (node.fieldIndex < v.payloadFields.size()) {
			currentType = v.payloadFields[node.fieldIndex].type;
			return;
		}
	}

	reportError(node.line, node.col,
			"Enum '" + enumTy->getName() + "' has no payload field at index " +
			std::to_string(node.fieldIndex));
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(MatchExpr& node) {
	if (!node.scrutinee) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto scrType = valueTypeOf(*node.scrutinee);
	if (scrType->getKind() != TypeKind::Enum) {
		bool reportedVariant = false;
		std::shared_ptr<Type> commonArmType = nullptr;
		bool mixedArmTypes = false;
		for (const auto& arm : node.arms) {
			if (arm.pattern.kind == MatchPattern::Kind::Variant) {
				if (!reportedVariant) {
					reportError(node.line, node.col,
							"Variant pattern '" + arm.pattern.variantName +
							"' requires an enum scrutinee, got " + scrType->toString());
					reportedVariant = true;
				}
				continue;
			}
			if (arm.pattern.kind == MatchPattern::Kind::Literal && arm.pattern.literal) {
				auto lblTy = valueTypeOf(*arm.pattern.literal);
				if (!scrType->equals(lblTy.get()) && !(isNumeric(scrType) && isNumeric(lblTy))) {
					reportError(node.line, node.col,
							"Match pattern type mismatch: expected " + scrType->toString() +
							" but got " + lblTy->toString());
				}
			}
			scopeManager.enterScope();
			if (arm.guard && *arm.guard) {
				auto guardTy = valueTypeOf(**arm.guard);
				if (!isPrim(guardTy, BuiltinType::Bool)) {
					reportError(node.line, node.col,
							"Match guard must be bool, got " + guardTy->toString());
				}
			}
			auto bodyTy = arm.body ? typeOf(*arm.body) : prim(BuiltinType::Void);
			scopeManager.exitScope();
			if (!commonArmType) commonArmType = bodyTy;
			else if (!commonArmType->equals(bodyTy.get())) mixedArmTypes = true;
		}
		currentType = (commonArmType && !mixedArmTypes) ? commonArmType : prim(BuiltinType::Void);
		return;
	}

	auto* enumTy = static_cast<EnumType*>(scrType.get());
	bool hasWildcard = false;
	std::unordered_set<std::string> coveredVariants;
	std::shared_ptr<Type> commonArmType = nullptr;
	bool mixedArmTypes = false;

	for (const auto& arm : node.arms) {
		if (arm.pattern.kind == MatchPattern::Kind::Literal) {
			reportError(node.line, node.col,
					"Literal pattern requires a value scrutinee, not enum '" + enumTy->getName() + "'");
			continue;
		}
		if (arm.pattern.kind == MatchPattern::Kind::Wildcard) {
			hasWildcard = true;

			if (arm.guard && *arm.guard) {
				auto guardTy = valueTypeOf(**arm.guard);
				if (!isPrim(guardTy, BuiltinType::Bool)) {
					reportError(node.line, node.col,
							"Match guard must be bool, got " + guardTy->toString());
				}
			}

			scopeManager.enterScope();
			auto bodyTy = arm.body ? typeOf(*arm.body) : prim(BuiltinType::Void);
			scopeManager.exitScope();

			if (!commonArmType) commonArmType = bodyTy;
			else if (!commonArmType->equals(bodyTy.get())) mixedArmTypes = true;
			continue;
		}

		if (arm.pattern.enumName && *arm.pattern.enumName != enumTy->getName() &&
			*arm.pattern.enumName != enumTy->getBaseName()) {
			reportError(node.line, node.col,
					"Pattern enum '" + *arm.pattern.enumName +
					"' does not match scrutinee type '" + enumTy->getName() + "'");
		}

		const auto* variant = enumTy->getVariant(arm.pattern.variantName);
		if (!variant) {
			reportError(node.line, node.col,
					"Enum '" + enumTy->getName() + "' has no variant named '" +
					arm.pattern.variantName + "'");
			continue;
		}

		scopeManager.enterScope();

		if (!arm.pattern.bindingNames.empty()) {
			if (arm.pattern.bindingNames.size() != variant->payloadFields.size()) {
				reportError(node.line, node.col,
						"Variant '" + variant->name + "' has " +
						std::to_string(variant->payloadFields.size()) +
						" payload field(s), got " +
						std::to_string(arm.pattern.bindingNames.size()) + " binding(s)");
			}

			size_t bindCount = std::min(arm.pattern.bindingNames.size(), variant->payloadFields.size());
			for (size_t i = 0; i < bindCount; ++i) {
				const std::string& bindName = arm.pattern.bindingNames[i];
				if (bindName == "_") continue;

				auto bindSym = std::make_shared<VarSymbol>(
						bindName, variant->payloadFields[i].type, /*isInitialized=*/true);
				localInfo_[bindSym.get()] = {};
				if (!scopeManager.declare(bindName, bindSym)) {
					reportError(node.line, node.col,
							"Duplicate pattern binding '" + bindName + "'");
				}
			}
		}

		if (arm.guard && *arm.guard) {
			auto guardTy = valueTypeOf(**arm.guard);
			if (!isPrim(guardTy, BuiltinType::Bool)) {
				reportError(node.line, node.col,
						"Match guard must be bool, got " + guardTy->toString());
			}
		}

		auto bodyTy = arm.body ? typeOf(*arm.body) : prim(BuiltinType::Void);
		scopeManager.exitScope();

		if (!arm.guard.has_value()) {
			coveredVariants.insert(variant->name);
		}

		if (!commonArmType) commonArmType = bodyTy;
		else if (!commonArmType->equals(bodyTy.get())) mixedArmTypes = true;
	}

	if (!hasWildcard) {
		std::vector<std::string> missing;
		for (const auto& v : enumTy->getVariants()) {
			if (!coveredVariants.count(v.name)) {
				missing.push_back(v.name);
			}
		}
		if (!missing.empty()) {
			std::string msg = "Non-exhaustive match on '" + enumTy->getName() + "': missing ";
			for (size_t i = 0; i < missing.size(); ++i) {
				if (i > 0) msg += ", ";
				msg += missing[i];
			}
			reportError(node.line, node.col, msg,
					"Add arms for missing variants or a '_' wildcard arm.");
		}
	}

	currentType = (commonArmType && !mixedArmTypes) ? commonArmType : prim(BuiltinType::Void);
}

void TypeChecker::visit(SwitchExpr& node) {
	if (!node.value) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto scrType = valueTypeOf(*node.value);
	if (scrType->getKind() == TypeKind::Enum) {
		auto* enumTy = static_cast<EnumType*>(scrType.get());
		if (enumTy->hasAnyPayload()) {
			reportError(node.line, node.col,
					"Use 'match' instead of 'switch' for tagged enums with payloads ('" +
					enumTy->getName() + "')");
		}
	}

	std::shared_ptr<Type> commonBodyType = nullptr;
	bool mixedBodyTypes = false;

	for (const auto& swCase : node.cases) {
		if (!swCase.isWildcard) {
			for (const auto& lbl : swCase.labels) {
				if (!lbl) continue;
				auto lblType = valueTypeOf(*lbl);
				if (!scrType->equals(lblType.get())) {
					reportError(node.line, node.col,
							"Switch case label type mismatch: expected " + scrType->toString() +
							" but got " + lblType->toString());
				}
			}
		}

		scopeManager.enterScope();
		auto bodyTy = swCase.body ? typeOf(*swCase.body) : prim(BuiltinType::Void);
		scopeManager.exitScope();

		if (!commonBodyType) commonBodyType = bodyTy;
		else if (!commonBodyType->equals(bodyTy.get())) mixedBodyTypes = true;
	}

	currentType = (commonBodyType && !mixedBodyTypes) ? commonBodyType : prim(BuiltinType::Void);
}

// ---------- Other ASTVisitor Nodes (if pure virtual on ASTVisitor) ----------

void TypeChecker::visit(BreakExpr& /*node*/) {
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(ContinueExpr& /*node*/) {
	currentType = prim(BuiltinType::Void);
}



void TypeChecker::checkFormatString(CallExpr& node, const std::string& fnName) {
	if (node.arguments.empty() || !node.arguments[0]) return;
	auto* lit = dynamic_cast<LiteralExpr*>(node.arguments[0].get());
	if (!lit || lit->kind != LiteralKind::Str) return;

	std::string tmpl = codegen_detail::unescape(
		expandAnsiEscapes(codegen_detail::stripQuotes(tokenText(lit->lit))));

	for (size_t i = 0; i < tmpl.size(); ++i) {
		char c = tmpl[i];
		if (c == '\\' && i + 1 < tmpl.size()) { ++i; continue; }
		if (c != '{') continue;
		if (i + 1 < tmpl.size() && tmpl[i + 1] == '{') { ++i; continue; }

		size_t depth = 1, j = i + 1;
		for (; j < tmpl.size(); ++j) {
			if (tmpl[j] == '{') ++depth;
			else if (tmpl[j] == '}' && --depth == 0) break;
		}
		if (j >= tmpl.size()) {
			reportError(node.line, node.col, fnName + ": unterminated '{' in format string");
			return;
		}

		std::string inner = codegen_detail::trim(tmpl.substr(i + 1, j - i - 1));
		if (!inner.empty()) {
			ExprPtr expr;
			bool parsed = false;
			try {
				Lexer lexer(inner);
				auto toks = lexer.Tokenize();
				// Point every token at the Printf/Println call so errors use the
				// real source location, not the format string's own line 1.
				for (auto& t : toks) {
					t = Token(t.getKind(), t.getWord(),
						static_cast<int>(node.line), static_cast<int>(node.col));
				}
				Parser parser(std::move(toks), "<format>", nullptr);
				expr = parser.parseExpression();
				parsed = expr != nullptr;
			} catch (...) {
				parsed = false;
			}

			if (!parsed) {
				reportError(node.line, node.col,
					fnName + ": invalid expression '" + inner + "' in format string");
			} else {
				(void)typeOf(*expr);
			}
		}
		i = j;
	}
}

void TypeChecker::visit(CallExpr& node) {
	if (!node.callee) { currentType = prim(BuiltinType::Void); return; }

	// Printf/Println are variadic: first argument is the format string, the
	// rest are formatted values of any type.
	if (auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get());
		id && (id->name == "Printf" || id->name == "Println")) {
		if (node.arguments.empty()) {
			reportError(node.line, node.col, id->name + " needs a format string");
		} else {
			if (node.arguments[0]) {
				auto fmtType = valueTypeOf(*node.arguments[0]);
				if (!isPrim(fmtType, BuiltinType::Str)) {
					reportError(node.line, node.col,
						id->name + ": first argument must be a string, got " + fmtType->toString());
				}
			}
			for (size_t i = 1; i < node.arguments.size(); ++i) {
				if (node.arguments[i]) (void)valueTypeOf(*node.arguments[i]);
			}
			checkFormatString(node, id->name);
		}
		currentType = prim(BuiltinType::Void);
		return;
	}

	if (auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get());
		id && id->typeArgs.empty() && genericFunctionTemplates_.count(id->name)) {
		const FunctionDeclExpr* tmpl = genericFunctionTemplates_.find(id->name)->second;
		if (tmpl->params.size() != node.arguments.size()) {
			reportError(node.line, node.col, "Expected " + std::to_string(tmpl->params.size()) +
				" argument(s) but got " + std::to_string(node.arguments.size()));
			currentType = prim(BuiltinType::Void);
			return;
		}
		std::vector<std::shared_ptr<Type>> argTypes;
		for (auto& arg : node.arguments) {
			argTypes.push_back(arg ? typeOf(*arg) : prim(BuiltinType::Void));
		}
		std::vector<TypeDesc> inferred;
		std::string missingParam;
		if (!inferTypeArgs(*tmpl, argTypes, inferred, missingParam)) {
			reportError(node.line, node.col,
				"Cannot infer type parameter '" + missingParam + "' for function '" + id->name +
				"'. Add explicit type arguments: " + id->name + "<...>(...)");
			currentType = prim(BuiltinType::Void);
			return;
		}
		id->typeArgs = inferred;
		auto* fn = instantiateFunction(id->name, inferred, node.line, node.col);
		if (!fn) {
			currentType = prim(BuiltinType::Void);
			return;
		}
		auto fnType = buildFunctionType(*fn);
		const auto& params = fnType->getParamTypes();
		if (params.size() != argTypes.size()) {
			reportError(node.line, node.col, "Expected " + std::to_string(params.size()) +
				" argument(s) but got " + std::to_string(argTypes.size()));
		} else {
			for (size_t i = 0; i < params.size(); ++i) {
				auto actual = isRefType(params[i]) ? argTypes[i] : stripRef(argTypes[i]);
				if (!isTypeCompatible(params[i], actual.get())) {
					reportError(node.line, node.col, "Argument " + std::to_string(i + 1) +
						": expected " + params[i]->toString() + " but got " + argTypes[i]->toString());
				}
			}
		}
		currentType = fnType->getReturnType();
		return;
	}

	if (auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get())) {
		if (!scopeManager.lookup(id->name)) {
			if (id->name == "Random") {
				if (!node.arguments.empty())
					reportError(node.line, node.col, "Random takes no arguments");
				currentType = prim(BuiltinType::Float);
				return;
			}

			if (id->name == "Read") {
				if (!node.arguments.empty())
					reportError(node.line, node.col, "Read takes no arguments");
				currentType = prim(BuiltinType::Str);
				return;
			}

			if (id->name == "Range") {
				size_t n = node.arguments.size();
				currentType = prim(BuiltinType::Void);

				if (n < 1 || n > 3) {
					reportError(node.line, node.col,
							"Range expects 1 to 3 arguments, got " + std::to_string(n));
					return;
				}

				bool ok = true;
				for (size_t i = 0; i < n; ++i) {
					if (!node.arguments[i]) { ok = false; continue; }
					auto at = valueTypeOf(*node.arguments[i]);
					if (!isPrim(at, BuiltinType::Int)) {
						reportError(node.line, node.col, "Range arguments must be integers, got " + at->toString());
						ok = false;
					}
				}
				if (!ok) return;

				currentType = std::make_shared<ArrayType>(prim(BuiltinType::Int),
						static_cast<size_t>(-1));
				return;
			}
		}
	}

	// Support enum variant constructors like `Test::IsHuman(5)` parsed as CallExpr(EnumGetExpr(...), args)
	if (auto* enumGet = dynamic_cast<EnumGetExpr*>(node.callee.get())) {
		auto enumBase = enumGet->target ? stripRef(typeOf(*enumGet->target)) : prim(BuiltinType::Void);
		if (enumBase->getKind() == TypeKind::Enum) {
			auto* enumTy = static_cast<EnumType*>(enumBase.get());
			if (!enumGet->expectedVariant && enumGet->kind == EnumGetKind::NamedField) {
				if (const auto* variant = enumTy->getVariant(enumGet->fieldName)) {
					const auto& expectedFields = variant->payloadFields;
					if (expectedFields.size() != node.arguments.size()) {
						reportError(node.line, node.col,
								"Variant '" + enumTy->getName() + "::" + variant->name + "' expects " +
								std::to_string(expectedFields.size()) + " argument(s), got " +
								std::to_string(node.arguments.size()));
					}

					size_t checkCount = std::min(expectedFields.size(), node.arguments.size());
					for (size_t i = 0; i < checkCount; ++i) {
						if (!node.arguments[i]) continue;
						auto argTy = valueTypeOf(*node.arguments[i]);
						if (!isTypeCompatible(expectedFields[i].type, argTy.get())) {
							reportError(node.line, node.col,
									"Argument " + std::to_string(i + 1) + " of variant '" + variant->name +
									"': expected " + expectedFields[i].type->toString() + " but got " + argTy->toString());
						}
					}

					currentType = enumBase;
					return;
				}
			}
		}
	}

	if (auto* ma = dynamic_cast<MemberAccessExpr*>(node.callee.get())) {
		if (!ma->object) {
			reportError(node.line, node.col, "Method call has no receiver");
			currentType = prim(BuiltinType::Void);
			return;
		}
		auto objType = typeOf(*ma->object);
		auto baseType = stripRef(objType);
		if (baseType->getKind() == TypeKind::Struct) {
			auto* st = static_cast<StructType*>(baseType.get());
			auto traitIt = traits_.find(st->getName());
			if (traitIt != traits_.end()) {
				const FunctionDeclExpr* method = nullptr;
				for (const auto& m : traitIt->second->methods) {
					auto* f = dynamic_cast<FunctionDeclExpr*>(m.get());
					if (f && f->name == ma->memberName) { method = f; break; }
				}
				if (!method) {
					reportError(node.line, node.col,
						"Trait '" + st->getName() + "' has no method named '" + ma->memberName + "'");
					currentType = prim(BuiltinType::Void);
					return;
				}
				if (method->hasMutableSelf() && !isWritable(*ma->object)) {
					reportError(node.line, node.col,
						"Cannot call mutable method '" + ma->memberName +
						"' on a const value or an immutable reference");
				}
				std::vector<TypeDesc> params;
				for (const auto& p : method->params) {
					if (p.name == "self") continue;
					params.push_back(p.type);
				}
				auto customNameOf = [](const TypeDesc& d) -> std::string {
					std::string n = d.customTypeName;
					if (n.empty() && d.customName) n = tokenText(*d.customName);
					return n;
				};
				auto hasFreeType = [&](auto&& self, const TypeDesc& d) -> bool {
					if (d.type == DataType::Custom) {
						if (d.genericArgs.empty()) return isTraitFreeTypeName(customNameOf(d));
						for (const auto& ga : d.genericArgs) if (self(self, ga)) return true;
					}
					return false;
				};
				auto descPatternMatch = [&](auto&& self, const TypeDesc& p, const TypeDesc& a) -> bool {
					if (p.isReference != a.isReference) return false;
					if (p.isReference && p.isMutable && !a.isMutable) return false;
					// A free type parameter (for example T in Box<T>) matches any type.
					if (p.type == DataType::Custom && p.genericArgs.empty() &&
							isTraitFreeTypeName(customNameOf(p))) return true;
					if (p.type != a.type) return false;
					if (p.dim.size() != a.dim.size()) return false;
					if (p.type == DataType::Custom) {
						if (p.genericArgs.empty()) {
							if (customNameOf(p) != customNameOf(a)) return false;
							return a.genericArgs.empty();
						}
						if (customNameOf(p) != customNameOf(a)) return false;
						if (p.genericArgs.size() != a.genericArgs.size()) return false;
						for (size_t k = 0; k < p.genericArgs.size(); ++k)
							if (!self(self, p.genericArgs[k], a.genericArgs[k])) return false;
					}
					return true;
				};
				if (params.size() != node.arguments.size()) {
					reportError(node.line, node.col, "Expected " + std::to_string(params.size()) +
						" argument(s) but got " + std::to_string(node.arguments.size()));
				} else {
					for (size_t i = 0; i < params.size(); ++i) {
						if (!node.arguments[i]) continue;
						auto argType = typeOf(*node.arguments[i]);
						if (hasFreeType(hasFreeType, params[i])) {
							auto argDesc = toDesc(argType);
							if (!descPatternMatch(descPatternMatch, params[i], argDesc)) {
								reportError(node.line, node.col, "Argument " + std::to_string(i + 1) +
									": expected " + typeDescKey(params[i]) + " but got " + argType->toString());
							}
							continue;
						}
						auto expected = fromDesc(params[i]);
						auto actual = isRefType(expected) ? argType : stripRef(argType);
						if (!isTypeCompatible(expected, actual.get())) {
							reportError(node.line, node.col, "Argument " + std::to_string(i + 1) +
								": expected " + expected->toString() + " but got " + argType->toString());
						}
					}
				}
				if (hasFreeType(hasFreeType, method->returnType)) {
					currentType = prim(BuiltinType::Void);
				} else {
					currentType = fromDesc(method->returnType);
				}
				return;
			}
			auto mit = methodNames_.find(st->getName());
			if (mit == methodNames_.end() || !mit->second.count(ma->memberName)) {
				reportError(node.line, node.col,
					"Structure '" + st->getName() + "' has no method named '" + ma->memberName + "'");
				currentType = prim(BuiltinType::Void);
				return;
			}
			auto sym = scopeManager.lookup(mit->second[ma->memberName]);
			if (!sym || sym->getType()->getKind() != TypeKind::Function) {
				reportError(node.line, node.col,
					"Method '" + ma->memberName + "' of structure '" + st->getName() + "' is not declared");
				currentType = prim(BuiltinType::Void);
				return;
			}
			auto pubIt = methodPublic_.find(st->getName());
			bool methodIsPublic = pubIt == methodPublic_.end() ||
				!pubIt->second.count(ma->memberName) || pubIt->second[ma->memberName];
			if (!methodIsPublic && currentStructName_ != st->getName()) {
				reportError(node.line, node.col,
					"Method '" + ma->memberName + "' of structure '" + st->getName() + "' is private");
			}
			auto mutIt = methodMut_.find(st->getName());
			bool methodIsMut = mutIt != methodMut_.end() &&
				mutIt->second.count(ma->memberName) && mutIt->second[ma->memberName];
			if (methodIsMut && !isWritable(*ma->object)) {
				reportError(node.line, node.col,
					"Cannot call mutable method '" + ma->memberName +
					"' on a const value or an immutable reference");
			}
			auto* fn = static_cast<FunctionType*>(sym->getType().get());
			std::vector<std::shared_ptr<Type>> argTypes;
			for (auto& arg : node.arguments)
				argTypes.push_back(arg ? typeOf(*arg) : prim(BuiltinType::Void));
			const auto& params = fn->getParamTypes();
			if (params.size() != argTypes.size() + 1) {
				reportError(node.line, node.col, "Expected " +
					std::to_string(params.empty() ? 0 : params.size() - 1) +
					" argument(s) but got " + std::to_string(argTypes.size()));
			} else {
				for (size_t i = 0; i < argTypes.size(); ++i) {
					auto actual = isRefType(params[i + 1]) ? argTypes[i] : stripRef(argTypes[i]);
					if (!isTypeCompatible(params[i + 1], actual.get())) {
						reportError(node.line, node.col, "Argument " + std::to_string(i + 1) +
							": expected " + params[i + 1]->toString() + " but got " + argTypes[i]->toString());
					}
				}
			}
			currentType = fn->getReturnType();
			return;
		}
	}

	auto calleeType = typeOf(*node.callee);

	std::vector<std::shared_ptr<Type>> argTypes;
	for (auto& arg : node.arguments) {
		if (arg) argTypes.push_back(typeOf(*arg));
	}

	if (calleeType->getKind() != TypeKind::Function) {
		reportError(node.line, node.col, "Called expression is not a function");
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto* fn = static_cast<FunctionType*>(calleeType.get());
	const auto& params = fn->getParamTypes();

	if (params.size() != argTypes.size()) {
		reportError(node.line, node.col, "Expected " + std::to_string(params.size()) + " argument(s) but got " + std::to_string(argTypes.size()));
	} else {
		for (size_t i = 0; i < params.size(); ++i) {
			auto actual = isRefType(params[i]) ? argTypes[i] : stripRef(argTypes[i]);
			if (!isTypeCompatible(params[i], actual.get())) {
				reportError(node.line, node.col, "Argument " + std::to_string(i + 1) + ": expected " + params[i]->toString() + " but got " + argTypes[i]->toString());
			}
		}
	}

	if (auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get())) {
		auto it = fnParamUnsigned_.find(id->name);
		if (it != fnParamUnsigned_.end()) {
			for (size_t i = 0; i < node.arguments.size() && i < it->second.size(); ++i) {
				if (it->second[i] && node.arguments[i])
					checkNoNegativeConst(*node.arguments[i],
							"parameter " + std::to_string(i + 1) + " of '" + id->name + "'");
			}
		}
	}

	currentType = fn->getReturnType();
}

void TypeChecker::visit(ReturnExpr& node) {
	std::shared_ptr<Type> valueType = prim(BuiltinType::Void);
	if (node.value && *node.value) {
		valueType = (currentReturnType && isRefType(currentReturnType))
			? typeOf(**node.value)
			: valueTypeOf(**node.value);
	}

	if (!currentReturnType) {
		reportError(node.line, node.col, "'return' outside of a function");
	} else if (!isTypeCompatible(currentReturnType, valueType.get())) {
		reportError(node.line, node.col, "Return type mismatch: expected " + currentReturnType->toString() + " but got " + valueType->toString());
	} else if (node.value && *node.value && carriesReference(valueType)) {
		std::string local = escapingLocal(**node.value);
		if (!local.empty())
			reportError(
					node.line,
					node.col,
					"cannot return a value that references local variable '" + local + "'",
					"local variable created here, but its scope ends when function returns."
					);
	}

	if (currentReturnUnsigned_ && node.value && *node.value)
		checkNoNegativeConst(**node.value, "return value");

	currentType = prim(BuiltinType::Void);
}

// ---------- Expressions ----------

void TypeChecker::visit(LiteralExpr& node) {
	switch (node.kind) {
		case LiteralKind::Int:   currentType = prim(BuiltinType::Int);   break;
		case LiteralKind::Float: currentType = prim(BuiltinType::Float); break;
		case LiteralKind::Bool:  currentType = prim(BuiltinType::Bool);  break;
		case LiteralKind::Char:  currentType = prim(BuiltinType::Char);  break;
		case LiteralKind::Str:   currentType = prim(BuiltinType::Str);   break;
	}
}

void TypeChecker::visit(ArrayLiteralExpr& node) {
	if (node.elements.empty()) {
		currentType = prim(BuiltinType::Void);
		return;
	}
	auto elementType = valueTypeOf(*node.elements[0]);
	for (size_t i = 1; i < node.elements.size(); ++i) {
		auto elemT = valueTypeOf(*node.elements[i]);
		if (!elementType->equals(elemT.get())) {
			reportError(node.line, node.col, "Mismatched types in array literal");
		}
	}
	currentType = std::make_shared<ArrayType>(elementType, node.elements.size());
}

void TypeChecker::visit(ArrayAllocExpr& node) {
	auto declared = fromDesc(node.type);

	if (node.initExpr && *node.initExpr) {
		auto initType = valueTypeOf(**node.initExpr);
		if (!declared->equals(initType.get())) {
			reportError(
					node.line,
					node.col,
					"Array initializer type mismatch in '" + node.name + "': expected " +
					declared->toString() + " but got " + initType->toString()
					);
		}
		if (isUnsignedDesc(node.type)) {
			checkNoNegativeConst(**node.initExpr, "array '" + node.name + "'");
		}
	}

	currentType = declared;
}

void TypeChecker::visit(ArrayIndexExpr& node) {
	if (!node.array) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	auto currentExprType = typeOf(*node.array);
	if (isRefType(currentExprType)) {
		currentExprType = static_cast<const ReferenceType*>(currentExprType.get())->getInnerType();
	}

	for (size_t i = 0; i < node.indices.size(); ++i) {
		if (node.indices[i]) {
			auto indexType = valueTypeOf(*node.indices[i]);
			if (!isPrim(indexType, BuiltinType::Int)) {
				reportError(node.line, node.col, "Array index must be an integer, got " + indexType->toString());
			}
		}

		if (currentExprType->getKind() == TypeKind::Array) {
			auto* arr = static_cast<const ArrayType*>(currentExprType.get());
			currentExprType = arr->getElementType();
		} else if (isPrim(currentExprType, BuiltinType::Str)) {
			currentExprType = prim(BuiltinType::Char);
		} else {
			reportError(node.line, node.col, "Indexing applied to non-array type: " + currentExprType->toString());
			currentType = prim(BuiltinType::Void);
			return;
		}
	}

	// Elements of an unsigned array are unsigned.
	if (unsignedExprs_.count(node.array.get())) unsignedExprs_.insert(&node);

	currentType = currentExprType;
}

void TypeChecker::visit(IdentifierExpr& node) {
	if (!node.typeArgs.empty()) {
		if (genericStructTemplates_.count(node.name)) {
			currentType = instantiateStruct(node.name, node.typeArgs, node.line, node.col);
		} else {
			currentType = instantiateEnum(node.name, node.typeArgs, node.line, node.col);
		}
		return;
	}
	auto symbol = scopeManager.lookup(node.name);
	if (!symbol) {
		if (genericEnumTemplates_.count(node.name) || genericStructTemplates_.count(node.name)) {
			reportError(node.line, node.col,
				"Generic type '" + node.name + "' requires type arguments, e.g. " + node.name + "<i32>");
			currentType = prim(BuiltinType::Void);
			return;
		}
		if (genericFunctionTemplates_.count(node.name)) {
			reportError(node.line, node.col,
				"Generic function '" + node.name + "' requires type arguments, e.g. " + node.name + "<i32>");
			currentType = prim(BuiltinType::Void);
			return;
		}
		reportError(node.line, node.col, "Undeclared identifier: " + node.name);
		currentType = prim(BuiltinType::Void);
		return;
	}
	if (unsignedVars_.count(symbol.get())) unsignedExprs_.insert(&node);
	currentType = symbol->getType();
}

void TypeChecker::visit(VarDeclExpr& node) {
	auto declared = fromDesc(node.type);
	bool declUnsigned = isUnsignedDesc(node.type);

	if (node.expr) {
		bool keepRef = node.type.isReference || dynamic_cast<BorrowExpr*>(node.expr.get());
		auto initType = keepRef ? typeOf(*node.expr) : valueTypeOf(*node.expr);
		if (isPrim(declared, BuiltinType::Void)) {
			if (isRefType(initType))
				reportError(node.line, node.col, "Reference variable '" + tokenText(node.name) + "' needs an explicit type, e.g. &mut int " + tokenText(node.name));
			declared = initType;
		} else if (!isTypeCompatible(declared, initType.get())) {
			reportError(node.line, node.col, "Type mismatch in declaration of " + tokenText(node.name) + ": expected " + declared->toString() + " but got " + initType->toString());
		}

		if (declUnsigned)
			checkNoNegativeConst(*node.expr, "variable '" + tokenText(node.name) + "'");
	}

	auto sym = std::make_shared<VarSymbol>(tokenText(node.name), declared, node.expr != nullptr, node.isConst);
	if (!scopeManager.declare(tokenText(node.name), sym)) {
		reportError(node.line, node.col, "Redeclaration of variable: " + tokenText(node.name));
	}
	if (declUnsigned) unsignedVars_.insert(sym.get());

	std::string dangling;
	if (node.expr && carriesReference(declared))
		dangling = escapingLocal(*node.expr);
	localInfo_[sym.get()] = { dangling };

	currentType = declared;
}

void TypeChecker::visit(BinaryExpr& node) {
	if (!node.left || !node.right) { currentType = prim(BuiltinType::Void); return; }

	auto l = valueTypeOf(*node.left);
	auto r = valueTypeOf(*node.right);

	auto numericResult = [&]() -> std::shared_ptr<Type> {
		if (isPrim(l, BuiltinType::Float) || isPrim(r, BuiltinType::Float))
			return prim(BuiltinType::Float);
		return l;
	};

	switch (node.op) {
		case BinaryOp::Add:
			if (isNumeric(l) && isNumeric(r)) {
				currentType = numericResult();
			} else if (!l->equals(r.get())) {
				reportError(node.line, node.col, "Type mismatch in binary operation: " + l->toString() + " vs " + r->toString());
				currentType = l;
			} else if (!isPrim(l, BuiltinType::Str)) {
				reportError(node.line, node.col, "Operator '+' requires numeric or string operands, got " + l->toString());
				currentType = l;
			} else {
				currentType = l;
			}
			break;

		case BinaryOp::Sub: case BinaryOp::Mul:
		case BinaryOp::Div: case BinaryOp::Mod: case BinaryOp::Power:
			if (isNumeric(l) && isNumeric(r)) {
				currentType = numericResult();
			} else if (!l->equals(r.get())) {
				reportError(node.line, node.col, "Type mismatch in binary operation: " + l->toString() + " vs " + r->toString());
				currentType = l;
			} else if (!isNumeric(l)) {
				reportError(node.line, node.col, "Arithmetic operator requires numeric operands, got " + l->toString());
				currentType = l;
			} else {
				currentType = l;
			}
			break;

		case BinaryOp::Eq: case BinaryOp::Ne: case BinaryOp::Lt:
		case BinaryOp::Gt: case BinaryOp::Le: case BinaryOp::Ge:
			if (!(isNumeric(l) && isNumeric(r)) && !l->equals(r.get())) {
				reportError(node.line, node.col, "Cannot compare " + l->toString() + " with " + r->toString());
			}
			currentType = prim(BuiltinType::Bool);
			break;

		case BinaryOp::And: case BinaryOp::Or:
			if (!isPrim(l, BuiltinType::Bool) || !isPrim(r, BuiltinType::Bool)) {
				reportError(node.line, node.col, "Logical operator requires bool operands");
			}
			currentType = prim(BuiltinType::Bool);
			break;

		case BinaryOp::BitAnd:
			if (!isPrim(l, BuiltinType::Int) || !isPrim(r, BuiltinType::Int)) {
				reportError(node.line, node.col, "Bitwise operator requires int operands");
			}
			currentType = prim(BuiltinType::Int);
			break;
	}

	// Unsignedness flows through arithmetic.
	bool arith = node.op == BinaryOp::Add || node.op == BinaryOp::Sub || node.op == BinaryOp::Mul ||
		node.op == BinaryOp::Div || node.op == BinaryOp::Mod || node.op == BinaryOp::Power;
	if (arith && (unsignedExprs_.count(node.left.get()) || unsignedExprs_.count(node.right.get())))
		unsignedExprs_.insert(&node);
}

void TypeChecker::visit(UnaryExpr& node) {
	if (!node.expr) { currentType = prim(BuiltinType::Void); return; }

	auto t = valueTypeOf(*node.expr);
	switch (node.op) {
		case UnaryOp::Negate:
			if (!isNumeric(t)) reportError(node.line, node.col, "Cannot negate " + t->toString());
			if (unsignedExprs_.count(node.expr.get()))
				reportError(node.line, node.col, "Cannot negate an unsigned value",
						"Cast it to a signed type first.");
			currentType = t;
			break;
		case UnaryOp::Not:
			if (!isPrim(t, BuiltinType::Bool)) reportError(node.line, node.col, "'!' requires a bool, got " + t->toString());
			currentType = prim(BuiltinType::Bool);
			break;
	}
}

void TypeChecker::visit(Block& node) {
	scopeManager.enterScope();
	std::shared_ptr<Type> last = prim(BuiltinType::Void);
	for (auto& expr : node.expressions) {
		if (expr) last = typeOf(*expr);
	}
	scopeManager.exitScope();
	currentType = last;
}

void TypeChecker::visit(IfExpr& node) {
	if (node.condition) {
		auto c = valueTypeOf(*node.condition);
		if (!isPrim(c, BuiltinType::Bool)) {
			reportError(node.line, node.col, "If condition must be bool, got " + c->toString());
		}
	}

	std::shared_ptr<Type> thenType = node.ifBranch ? typeOf(*node.ifBranch) : prim(BuiltinType::Void);

	if (node.elseBranch && *node.elseBranch) {
		auto elseType = typeOf(**node.elseBranch);
		currentType = thenType->equals(elseType.get()) ? thenType : prim(BuiltinType::Void);
	} else {
		currentType = prim(BuiltinType::Void);
	}
}

void TypeChecker::visit(YieldExpr& node) {
	if (!node.expr) {
		currentType = prim(BuiltinType::Void);
		return;
	}
	currentType = valueTypeOf(*node.expr);
}

void TypeChecker::visit(WhileExpr& node) {
	if (node.condition) {
		auto c = valueTypeOf(*node.condition);
		if (!isPrim(c, BuiltinType::Bool)) {
			reportError(node.line, node.col, "While condition must be bool, got " + c->toString());
		}
	}
	if (node.loopBranch) typeOf(*node.loopBranch);
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(ForExpr& node) {
	scopeManager.enterScope();

	std::shared_ptr<Type> elemType = nullptr;
	if (node.itemDecl) {
		elemType = typeOf(*node.itemDecl);
	}

	if (node.iterable) {
		auto iterType = valueTypeOf(*node.iterable);

		if (auto arrType = std::dynamic_pointer_cast<ArrayType>(iterType)) {
			if (elemType && !elemType->equals(arrType->getElementType().get())) {
				reportError(node.line, node.col,
						"For loop variable type " + elemType->toString() +
						" does not match iterable element type " + arrType->getElementType()->toString());
			}
			if (unsignedExprs_.count(node.iterable.get()) && node.itemDecl) {
				unsignedExprs_.insert(node.itemDecl.get());
			}
		}
	}

	if (node.body) {
		typeOf(*node.body);
	}

	scopeManager.exitScope();
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(LoopExpr& node) {
	if (node.loopBranch) typeOf(*node.loopBranch);
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::importModuleSymbols(const std::string& targetPath,
		const std::vector<std::string>* importedSymbols, bool isSelective,
		size_t line, size_t col) {
	if (!pipeline) return;
	const Module* importedModule = this->pipeline->getModuleByPath(targetPath);
	if (!importedModule || !importedModule->astRoot) {
		if (line > 0) reportError(line, col, "Could not resolve imported module: " + targetPath);
		return;
	}
	if (!importStack_.insert(targetPath).second) return;

	auto* block = dynamic_cast<Block*>(importedModule->astRoot.get());
	if (!block) {
		importStack_.erase(targetPath);
		return;
	}

	// Load the imports of the imported module first, so types used in its
	// public signatures are in scope.
	for (const auto& expr : block->expressions) {
		auto* sub = dynamic_cast<ImportExpr*>(expr.get());
		if (!sub) continue;
		std::string subPath;
		for (const auto& seg : sub->path.segments) subPath.append(seg + "/");
		if (!subPath.empty()) subPath.erase(subPath.size() - 1);
		subPath.append(".op");
		fs::path target(subPath);
		if (target.is_relative()) {
			fs::path parentDir = fs::path(targetPath).parent_path();
			target = (parentDir / target).lexically_normal();
		}
		importModuleSymbols(target.string(), &sub->importedSymbols, sub->isSelectiveImport, 0, 0);
	}

	auto isSelected = [&](const std::string& name) {
		if (!isSelective || !importedSymbols) return true;
		return std::find(importedSymbols->begin(), importedSymbols->end(), name) != importedSymbols->end();
	};

	for (const auto& expr : block->expressions) {
		if (auto* fn = dynamic_cast<FunctionDeclExpr*>(expr.get())) {
			if (fn->isPublic || fn->isExport) {
				if (!isSelected(fn->name)) continue;

				if (fn->isGeneric()) {
					registerGenericFunction(*fn);
				} else {
					auto fnType = buildFunctionType(*fn);
					auto sym = std::make_shared<FunctionSymbol>(fn->name, fnType);
					scopeManager.declare(fn->name, sym);
				}
			}
		}
		else if (auto* structure = dynamic_cast<StructDeclExpr*>(expr.get())) {
			if (structure->isPublic || structure->isExport) {
				if (!isSelected(structure->name)) continue;

				if (structure->isGeneric()) {
					registerGenericStruct(*structure);
				} else {
					auto structType = buildStructureType(*structure);
					auto sym = std::make_shared<StructSymbol>(structure->name, structType);
					scopeManager.declare(structure->name, sym);
					structDecls_[structure->name] = structure;
					if (!structure->methods.empty())
						declareStructMethods(structure->name, *structure, {}, false);
				}
			}
		}
		else if (auto* typeDecl = dynamic_cast<TypeDeclExpr*>(expr.get())) {
			if (typeDecl->isPublic) {
				if (!isSelected(typeDecl->name)) continue;
				typeDecls_[typeDecl->name] = typeDecl;
			}
		}
		else if (auto* traitDecl = dynamic_cast<TraitDeclExpr*>(expr.get())) {
			if (traitDecl->isPublic) {
				if (!isSelected(traitDecl->name)) continue;
				traits_[traitDecl->name] = traitDecl;
				if (!scopeManager.lookup(traitDecl->name)) {
					auto sym = std::make_shared<StructSymbol>(traitDecl->name,
						std::make_shared<StructType>(traitDecl->name));
					scopeManager.declare(traitDecl->name, sym);
				}
			}
		}
		else if (auto* enumDecl = dynamic_cast<EnumDeclExpr*>(expr.get())) {
			if (enumDecl->isPublic || enumDecl->isExport) {
				if (!isSelected(enumDecl->name)) continue;

				if (enumDecl->isGeneric()) {
					registerGenericEnum(*enumDecl);
				} else {
					auto sym = std::make_shared<EnumSymbol>(enumDecl->name, buildEnumType(*enumDecl));
					scopeManager.declare(enumDecl->name, sym);
				}
			}
		}
	}

	importStack_.erase(targetPath);
}

void TypeChecker::visit(ImportExpr& node) {
	if (!pipeline) {
		currentType = prim(BuiltinType::Void);
		return;
	}
	if (!processedImports_.insert(&node).second) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	std::string actualPath = "";
	for (const auto& seg : node.path.segments) {
		actualPath.append(seg + "/");
	}
	if (!actualPath.empty()) actualPath.erase(actualPath.size() - 1);
	actualPath.append(".op");

	fs::path targetPath(actualPath);
	if (!currentFilePath.empty() && targetPath.is_relative()) {
		fs::path parentDir = fs::path(currentFilePath).parent_path();
		targetPath = (parentDir / targetPath).lexically_normal();
	}

	importModuleSymbols(targetPath.string(), &node.importedSymbols, node.isSelectiveImport, node.line, node.col);
	currentType = prim(BuiltinType::Void);
}

void TypeChecker::visit(CastExpr& node) {
	if (!node.expr) { currentType = prim(BuiltinType::Void); return; }

	// Check the operand so errors inside it are reported.
	auto operandType = valueTypeOf(*node.expr);
	if (!operandType) reportError(node.line, node.col, "Invalid expression in cast");

	auto t = fromDesc(node.castType);
	if (isUnsignedDesc(node.castType)) unsignedExprs_.insert(&node);
	currentType = t;
}

void TypeChecker::visit(GenericCallExpr& node) {
	auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get());
	if (!id) {
		reportError(node.line, node.col, "Only direct generic function calls are supported");
		currentType = prim(BuiltinType::Void);
		return;
	}
	auto fn = instantiateFunction(id->name, node.typeArgs, node.line, node.col);
	if (!fn) {
		currentType = prim(BuiltinType::Void);
		return;
	}

	std::vector<std::shared_ptr<Type>> argTypes;
	for (auto& arg : node.arguments) {
		if (arg) argTypes.push_back(typeOf(*arg));
	}

	auto fnType = buildFunctionType(*fn);
	const auto& params = fnType->getParamTypes();
	if (params.size() != argTypes.size()) {
		reportError(node.line, node.col, "Expected " + std::to_string(params.size()) +
			" argument(s) but got " + std::to_string(argTypes.size()));
	} else {
		for (size_t i = 0; i < params.size(); ++i) {
			auto actual = isRefType(params[i]) ? argTypes[i] : stripRef(argTypes[i]);
			if (!isTypeCompatible(params[i], actual.get())) {
				reportError(node.line, node.col, "Argument " + std::to_string(i + 1) +
					": expected " + params[i]->toString() + " but got " + argTypes[i]->toString());
			}
		}
	}

	currentType = fnType->getReturnType();
}

// ---------- Assignment / ++ -- (with mutability enforcement) ----------

void TypeChecker::visit(AssignExpr& node) {
	if (!node.target || !node.value) { currentType = prim(BuiltinType::Void); return; }

	auto targetType = valueTypeOf(*node.target);
	auto valueType  = valueTypeOf(*node.value);

	if (!isWritable(*node.target)) {
		reportError(node.line, node.col, "Cannot assign through an immutable reference (declare it as &mut)");
	}
	if (!isTypeCompatible(targetType, valueType.get())) {
		reportError(node.line, node.col, "Cannot assign " + valueType->toString() + " to " + targetType->toString());
	}

	// Assigning a negative constant to an unsigned target.
	if (unsignedExprs_.count(node.target.get())) {
		std::string what = "variable";
		if (auto* id = dynamic_cast<IdentifierExpr*>(node.target.get()))
			what = "variable '" + id->name + "'";
		else if (auto* ma = dynamic_cast<MemberAccessExpr*>(node.target.get()))
			what = "field '" + ma->memberName + "'";
		checkNoNegativeConst(*node.value, what);
	}

	currentType = targetType;
}

void TypeChecker::visit(PostfixExpr& node) {
	if (!node.expr) { currentType = prim(BuiltinType::Void); return; }

	auto t = valueTypeOf(*node.expr);
	if (!isNumeric(t)) reportError(node.line, node.col, "++/-- requires a numeric operand, got " + t->toString());
	if (!isWritable(*node.expr)) {
		reportError(node.line, node.col, "Cannot modify a value through an immutable reference (declare it as &mut)");
	}
	currentType = t;
}
