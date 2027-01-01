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

llvm::Function* CodeGenerator::declareFunction(FunctionDeclExpr& node) {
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
		if (s && (s->isPublic || s->isExport) && !structs.count(s->name)) {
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
			if (f->isPublic || f->isExport) declareFunction(*f);
		}
	}
}

void CodeGenerator::emitDefaultReturn() {
	if (blockTerminated()) return;
	llvm::Type* rt = currentFn->getReturnType();
	if (rt->isVoidTy()) builder.CreateRetVoid();
	else builder.CreateRet(llvm::Constant::getNullValue(rt));
}
