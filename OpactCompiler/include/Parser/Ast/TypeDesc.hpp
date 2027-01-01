#ifndef AST_TYPEDESC_HPP
#define AST_TYPEDESC_HPP

#include "Token/TokenType.hpp"
#include <optional>
#include <string>
#include <vector>

//----------------------//
//-- Type System Spec --//
//----------------------//

enum class DataType {
	I8, I16, I32, I64, Int,
	U8, U16, U32, U64, UInt,
	F32, F64, Float,
	Bool, Char, Str, Ptr, Void, Custom
};

struct TypeDesc {
	DataType type = DataType::Void;
	std::optional<Token> customName;
	std::string customTypeName;
	std::vector<int> dim;
	std::vector<TypeDesc> genericArgs; // e.g. Test<i32> -> [i32]

	bool isReference = false;
	bool isMutable   = false;
	bool isDynamic   = false;

	[[nodiscard]] bool isArray() const { return !dim.empty(); }

	[[nodiscard]] bool isGeneric() const { return !genericArgs.empty(); }

	[[nodiscard]] bool isSignedInteger() const {
		return type == DataType::I8 || type == DataType::I16 || type == DataType::I32 ||
			type == DataType::I64 || type == DataType::Int;
	}

	[[nodiscard]] bool isUnsignedInteger() const {
		return type == DataType::U8 || type == DataType::U16 || type == DataType::U32 ||
			type == DataType::U64 || type == DataType::UInt;
	}

	[[nodiscard]] bool isInteger() const {
		return isSignedInteger() || isUnsignedInteger();
	}

	[[nodiscard]] bool isFloat() const {
		return type == DataType::F32 || type == DataType::F64 || type == DataType::Float;
	}
};

// Stable textual key for a TypeDesc. Used to mangle generic instantiations.
inline std::string typeDescKey(const TypeDesc& d) {
	std::string s;
	if (d.isReference) s += "ref_";
	if (d.type == DataType::Custom) {
		s += d.customTypeName;
	} else {
		s += "t" + std::to_string(static_cast<int>(d.type));
	}
	for (const auto& ga : d.genericArgs) {
		s += "__" + typeDescKey(ga);
	}
	for (int dim : d.dim) {
		s += "_d" + std::to_string(dim);
	}
	return s;
}

inline std::string mangleGenericName(const std::string& base, const std::vector<TypeDesc>& args) {
	std::string out = base + "$";
	for (size_t i = 0; i < args.size(); ++i) {
		if (i) out += ",";
		out += typeDescKey(args[i]);
	}
	return out;
}

#endif // AST_TYPEDESC_HPP
