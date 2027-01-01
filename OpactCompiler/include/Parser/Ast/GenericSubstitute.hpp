#ifndef AST_GENERIC_SUBSTITUTE_HPP
#define AST_GENERIC_SUBSTITUTE_HPP

#include "Parser/Ast.hpp"

// Type parameter substitution shared by the type checker and the code
// generator. Used to monomorphize generic enums, structs and functions.

inline TypeDesc substituteTypeDescParams(const TypeDesc& desc,
		const std::vector<std::string>& params,
		const std::vector<TypeDesc>& args) {
	if (desc.type == DataType::Custom && desc.genericArgs.empty()) {
		for (size_t i = 0; i < params.size(); ++i) {
			if (params[i] == desc.customTypeName) {
				TypeDesc actual = (i < args.size()) ? args[i] : TypeDesc{};
				if (!desc.dim.empty())
					actual.dim.insert(actual.dim.end(), desc.dim.begin(), desc.dim.end());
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
	for (const auto& ga : desc.genericArgs)
		out.genericArgs.push_back(substituteTypeDescParams(ga, params, args));
	return out;
}

inline void substituteExprTypeParams(Expression* e,
		const std::vector<std::string>& params,
		const std::vector<TypeDesc>& args);

inline void substituteListTypeParams(std::vector<ExprPtr>& list,
		const std::vector<std::string>& params,
		const std::vector<TypeDesc>& args) {
	for (auto& item : list) substituteExprTypeParams(item.get(), params, args);
}

inline void substituteExprTypeParams(Expression* e,
		const std::vector<std::string>& params,
		const std::vector<TypeDesc>& args) {
	if (!e) return;
	auto sub = [&](TypeDesc& d) { d = substituteTypeDescParams(d, params, args); };

	if (auto* n = dynamic_cast<VarDeclExpr*>(e)) {
		sub(n->type);
		substituteExprTypeParams(n->expr.get(), params, args);
	} else if (auto* n = dynamic_cast<ArrayAllocExpr*>(e)) {
		sub(n->type);
		if (n->initExpr && *n->initExpr) substituteExprTypeParams(n->initExpr->get(), params, args);
	} else if (auto* n = dynamic_cast<CastExpr*>(e)) {
		substituteExprTypeParams(n->expr.get(), params, args);
		sub(n->castType);
	} else if (auto* n = dynamic_cast<IdentifierExpr*>(e)) {
		for (auto& a : n->typeArgs) sub(a);
	} else if (auto* n = dynamic_cast<Block*>(e)) {
		substituteListTypeParams(n->expressions, params, args);
	} else if (auto* n = dynamic_cast<BinaryExpr*>(e)) {
		substituteExprTypeParams(n->left.get(), params, args);
		substituteExprTypeParams(n->right.get(), params, args);
	} else if (auto* n = dynamic_cast<UnaryExpr*>(e)) {
		substituteExprTypeParams(n->expr.get(), params, args);
	} else if (auto* n = dynamic_cast<PostfixExpr*>(e)) {
		substituteExprTypeParams(n->expr.get(), params, args);
	} else if (auto* n = dynamic_cast<BorrowExpr*>(e)) {
		substituteExprTypeParams(n->expr.get(), params, args);
	} else if (auto* n = dynamic_cast<AssignExpr*>(e)) {
		substituteExprTypeParams(n->target.get(), params, args);
		substituteExprTypeParams(n->value.get(), params, args);
	} else if (auto* n = dynamic_cast<MemberAccessExpr*>(e)) {
		substituteExprTypeParams(n->object.get(), params, args);
	} else if (auto* n = dynamic_cast<ArrayIndexExpr*>(e)) {
		substituteExprTypeParams(n->array.get(), params, args);
		substituteListTypeParams(n->indices, params, args);
	} else if (auto* n = dynamic_cast<ArrayLiteralExpr*>(e)) {
		substituteListTypeParams(n->elements, params, args);
	} else if (auto* n = dynamic_cast<CallExpr*>(e)) {
		substituteExprTypeParams(n->callee.get(), params, args);
		substituteListTypeParams(n->arguments, params, args);
	} else if (auto* n = dynamic_cast<GenericCallExpr*>(e)) {
		substituteExprTypeParams(n->callee.get(), params, args);
		for (auto& a : n->typeArgs) sub(a);
		substituteListTypeParams(n->arguments, params, args);
	} else if (auto* n = dynamic_cast<StructCreateExpr*>(e)) {
		substituteExprTypeParams(n->structObj.get(), params, args);
		substituteListTypeParams(n->arguments, params, args);
	} else if (auto* n = dynamic_cast<IfExpr*>(e)) {
		substituteExprTypeParams(n->condition.get(), params, args);
		substituteExprTypeParams(n->ifBranch.get(), params, args);
		if (n->elseBranch && *n->elseBranch) substituteExprTypeParams(n->elseBranch->get(), params, args);
	} else if (auto* n = dynamic_cast<WhileExpr*>(e)) {
		substituteExprTypeParams(n->condition.get(), params, args);
		substituteExprTypeParams(n->loopBranch.get(), params, args);
	} else if (auto* n = dynamic_cast<ForExpr*>(e)) {
		substituteExprTypeParams(n->itemDecl.get(), params, args);
		substituteExprTypeParams(n->iterable.get(), params, args);
		substituteExprTypeParams(n->body.get(), params, args);
	} else if (auto* n = dynamic_cast<LoopExpr*>(e)) {
		substituteExprTypeParams(n->loopBranch.get(), params, args);
	} else if (auto* n = dynamic_cast<YieldExpr*>(e)) {
		substituteExprTypeParams(n->expr.get(), params, args);
	} else if (auto* n = dynamic_cast<ReturnExpr*>(e)) {
		if (n->value && *n->value) substituteExprTypeParams(n->value->get(), params, args);
	} else if (auto* n = dynamic_cast<BreakExpr*>(e)) {
		if (n->value && *n->value) substituteExprTypeParams(n->value->get(), params, args);
	} else if (auto* n = dynamic_cast<EnumCreateExpr*>(e)) {
		substituteListTypeParams(n->args, params, args);
	} else if (auto* n = dynamic_cast<EnumGetExpr*>(e)) {
		substituteExprTypeParams(n->target.get(), params, args);
	} else if (auto* n = dynamic_cast<MatchExpr*>(e)) {
		substituteExprTypeParams(n->scrutinee.get(), params, args);
		for (auto& arm : n->arms) {
			if (arm.guard && *arm.guard) substituteExprTypeParams(arm.guard->get(), params, args);
			substituteExprTypeParams(arm.body.get(), params, args);
		}
	} else if (auto* n = dynamic_cast<SwitchExpr*>(e)) {
		substituteExprTypeParams(n->value.get(), params, args);
		for (auto& c : n->cases) {
			substituteListTypeParams(c.labels, params, args);
			substituteExprTypeParams(c.body.get(), params, args);
		}
	} else if (auto* n = dynamic_cast<FunctionDeclExpr*>(e)) {
		for (auto& p : n->params) sub(p.type);
		sub(n->returnType);
		substituteExprTypeParams(n->body.get(), params, args);
	}
}

#endif // AST_GENERIC_SUBSTITUTE_HPP
