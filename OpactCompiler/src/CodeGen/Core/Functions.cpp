//==========================================================================//
//  Functions.cpp  -  function declaration helpers                          //
//                                                                          //
//  declareFunction, declareImportedDeclarations, emitDefaultReturn.        //
//==========================================================================//
#include "CodeGen/CodeGenerator.hpp"
#include "CodeGen/DynArray.hpp"
#include "CodeGen/StringUtil.hpp"
#include <llvm/IR/Instructions.h>
#include <algorithm>
#include <cstdint>

using namespace codegen_detail;

CodeGenerator::StructInfo* CodeGenerator::getOrInstantiateStruct(const std::string& name,
		const std::vector<TypeDesc>& args) {
	auto tit = structTemplates_.find(name);
	if (tit == structTemplates_.end() || !tit->second) {
		error("Unknown generic struct type '" + name + "'");
		return nullptr;
	}
	const StructDeclExpr& tmpl = *tit->second;
	if (args.size() != tmpl.typeParams.size()) {
		error("Struct '" + name + "' expects " + std::to_string(tmpl.typeParams.size()) +
			" type argument(s), got " + std::to_string(args.size()));
		return nullptr;
	}

	std::string mangled = mangleGenericName(name, args);
	registerStructMethodTemplates(mangled, tmpl, args);
	auto it = structs.find(mangled);
	if (it != structs.end() && it->second.type && !it->second.type->isOpaque()) return &it->second;

	if (it == structs.end()) {
		StructInfo info;
		info.type = llvm::StructType::create(context, mangled);
		it = structs.emplace(mangled, std::move(info)).first;
	}

	StructInfo& info = it->second;
	info.fieldNames.clear();
	info.fieldIsRef.clear();
	info.fieldPointee.clear();
	info.fieldIsUnsigned.clear();

	std::vector<llvm::Type*> fieldTypes;
	for (const auto& f : tmpl.attributes) {
		TypeDesc sub = substituteTypeDescParams(f.type, tmpl.typeParams, args);
		llvm::Type* ft = mapType(sub);
		if (!ft || ft->isVoidTy()) {
			error("Invalid type for field '" + f.name + "'");
			return nullptr;
		}
		fieldTypes.push_back(ft);
		info.fieldNames.push_back(f.name);
		info.fieldIsRef.push_back(sub.isReference);
		info.fieldPointee.push_back(pointeeOf(sub));
		info.fieldIsUnsigned.push_back(!sub.isReference && sub.isUnsignedInteger());
	}
	info.type->setBody(fieldTypes);
	return &info;
}

FunctionDeclExpr* CodeGenerator::getOrInstantiateFunction(const std::string& name,
		const std::vector<TypeDesc>& args) {
	auto tit = functionTemplates_.find(name);
	if (tit == functionTemplates_.end() || !tit->second) {
		error("Unknown generic function '" + name + "'");
		return nullptr;
	}
	const FunctionDeclExpr& tmpl = *tit->second;
	if (args.size() != tmpl.typeParams.size()) {
		error("Function '" + name + "' expects " + std::to_string(tmpl.typeParams.size()) +
			" type argument(s), got " + std::to_string(args.size()));
		return nullptr;
	}

	std::string mangled = mangleGenericName(name, args);
	auto it = instantiatedFunctions_.find(mangled);
	if (it != instantiatedFunctions_.end()) return it->second;

	auto clone = tmpl.clone();
	auto* fn = static_cast<FunctionDeclExpr*>(clone.get());
	fn->name = mangled;
	fn->typeParams.clear();
	substituteExprTypeParams(fn, tmpl.typeParams, args);
	genericFunctionStorage_.push_back(std::move(clone));
	instantiatedFunctions_[mangled] = fn;
	return fn;
}

void CodeGenerator::registerStructMethodTemplates(const std::string& structName,
		const StructDeclExpr& decl, const std::vector<TypeDesc>& args) {
	if (structMethodTemplates_.count(structName)) return;
	structMethodTemplates_[structName] = StructMethodTemplate{ &decl, args };
}

void CodeGenerator::ensureStructMethod(const std::string& structName, const std::string& methodName) {
	const std::string fnName = structName + "$" + methodName;
	if (emittedMethods_.count(fnName)) return;

	auto tit = structMethodTemplates_.find(structName);
	if (tit == structMethodTemplates_.end() || !tit->second.decl) {
		error("Unknown structure type metadata for '" + structName + "'");
		return;
	}
	const StructDeclExpr* decl = tit->second.decl;
	const FunctionDeclExpr* method = nullptr;
	for (auto& m : decl->methods) {
		auto* f = dynamic_cast<FunctionDeclExpr*>(m.get());
		if (f && f->name == methodName) { method = f; break; }
	}
	if (!method) {
		error("Structure '" + structName + "' has no method named '" + methodName + "'");
		return;
	}

	emittedMethods_.insert(fnName);
	const bool mutSelf = method->hasMutableSelf();
	auto clone = method->clone();
	auto* fn = static_cast<FunctionDeclExpr*>(clone.get());
	fn->name = fnName;
	if (!decl->typeParams.empty())
		substituteExprTypeParams(fn, decl->typeParams, tit->second.args);

	if (!fn->params.empty() && fn->params[0].name == "self") {
		fn->params.erase(fn->params.begin());
	}
	TypeDesc selfType;
	selfType.type = DataType::Custom;
	selfType.customTypeName = decl->name;
	selfType.genericArgs = tit->second.args;
	selfType.isReference = true;
	selfType.isMutable = mutSelf;
	fn->params.insert(fn->params.begin(), Parameter("self", selfType, mutSelf, true, std::nullopt));

	methodFunctionStorage_.push_back(std::move(clone));
	visit(*fn);
}

llvm::Function* CodeGenerator::declareFunction(FunctionDeclExpr& node) {
	if (node.isGeneric()) {
		functionTemplates_[node.name] = &node;
		return nullptr;
	}
	std::string name = (node.name == "Main") ? "main" : node.name;
	if (auto* existing = module->getFunction(name)) return existing;

	// main must return int even if the source omitted the return type
	llvm::Type* ret = (name == "main") ? builder.getInt32Ty() : mapType(node.returnType);
	if (!ret) return nullptr;

	std::vector<llvm::Type*> params;
	for (const auto& p : node.params) {
		llvm::Type* pt = mapType(p.type);
		if (!pt || pt->isVoidTy()) { error("Invalid type for parameter '" + p.name + "'"); return nullptr; }
		params.push_back(pt);
	}

	// Remember which parameters / return value are unsigned so calls and
	// returns can reject negative constants.
	FnSign sign;
	for (const auto& p : node.params)
		sign.paramUnsigned.push_back(!p.type.isReference && p.type.isUnsignedInteger());
	sign.retUnsigned = !node.returnType.isReference && node.returnType.isUnsignedInteger();
	fnSigns[name] = std::move(sign);

	// Public/exported functions (and main) are visible to other modules;
	// everything else gets internal linkage.
	auto linkage = (name == "main" || node.isPublic || node.isExport)
		? llvm::Function::ExternalLinkage
		: llvm::Function::InternalLinkage;
	auto* fnType = llvm::FunctionType::get(ret, params, false);
	return llvm::Function::Create(fnType, linkage, name, module.get());
}

// Declares the public/exported structs, enums and functions of an imported
// module. Struct declarations are split into two steps (opaque first, then
// bodies) so field order between structs does not matter.
void CodeGenerator::declareImportedDeclarations(Expression* moduleRoot) {
	auto* block = dynamic_cast<Block*>(moduleRoot);
	if (!block) return;

	// 1) Create opaque struct types first.
	for (auto& e : block->expressions) {
		auto* s = dynamic_cast<StructDeclExpr*>(e.get());
		if (s && s->isGeneric()) structTemplates_[s->name] = s;
		if (s && !s->isGeneric() && (s->isPublic || s->isExport) && !structs.count(s->name)) {
			StructInfo info;
			info.type = llvm::StructType::create(context, s->name);
			structs[s->name] = std::move(info);
		}
	}

	// 2) Fill in struct bodies, register enums/templates and declare functions.
	for (auto& e : block->expressions) {
		if (auto* s = dynamic_cast<StructDeclExpr*>(e.get())) {
			if (s->isPublic || s->isExport) visit(*s);
		} else if (auto* en = dynamic_cast<EnumDeclExpr*>(e.get())) {
			if (en->isPublic || en->isExport) visit(*en);
		} else if (auto* f = dynamic_cast<FunctionDeclExpr*>(e.get())) {
			if (f->isGeneric()) {
				if (f->isPublic || f->isExport) functionTemplates_[f->name] = f;
			} else if (f->isPublic || f->isExport) {
				declareFunction(*f);
			}
		}
	}
}

void CodeGenerator::emitDefaultReturn() {
	if (blockTerminated()) return;
	llvm::Type* rt = currentFn->getReturnType();
	if (rt->isVoidTy()) builder.CreateRetVoid();
	else builder.CreateRet(llvm::Constant::getNullValue(rt));
}
