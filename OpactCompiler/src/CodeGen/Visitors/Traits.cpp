//==========================================================================//
//  Traits.cpp  -  trait values, vtables and dynamic dispatch               //
//                                                                          //
//  A trait value is a struct { ptr data, ptr vtable }. The data pointer     //
//  points to a heap copy of the concrete structure. The vtable holds one    //
//  function pointer per trait method, in trait declaration order.           //
//==========================================================================//
#include "CodeGen/CodeGenerator.hpp"
#include "CodeGen/DynArray.hpp"
#include "CodeGen/StringUtil.hpp"
#include <llvm/IR/Instructions.h>
#include <algorithm>
#include <cstdint>

using namespace codegen_detail;

namespace {

std::vector<const FunctionDeclExpr*> traitMethodList(const TraitDeclExpr& decl) {
	std::vector<const FunctionDeclExpr*> out;
	for (const auto& m : decl.methods) {
		auto* f = dynamic_cast<FunctionDeclExpr*>(m.get());
		if (f) out.push_back(f);
	}
	return out;
}

} // namespace

std::string CodeGenerator::traitNameForDesc(const TypeDesc& d) const {
	if (d.type != DataType::Custom || !d.dim.empty() || d.isReference) return "";
	std::string name = d.customTypeName;
	if (name.empty() && d.customName) name = tokenText(*d.customName);
	return name;
}

void CodeGenerator::registerTrait(const TraitDeclExpr& decl) {
	auto& info = traits_[decl.name];
	info.decl = &decl;
}

void CodeGenerator::registerTraitImpl(const ImplDeclExpr& decl) {
	if (decl.targetArgs.empty()) {
		traitImpls_[decl.traitName].insert(decl.targetName);
		return;
	}
	auto tit = structTemplates_.find(decl.targetName);
	if (tit != structTemplates_.end() && tit->second &&
			tit->second->typeParams.size() == decl.targetArgs.size()) {
		bool allParams = true;
		for (size_t i = 0; i < decl.targetArgs.size(); ++i) {
			const auto& a = decl.targetArgs[i];
			if (a.type != DataType::Custom || !a.genericArgs.empty() || !a.dim.empty() ||
				a.isReference || a.customTypeName != tit->second->typeParams[i]) {
				allParams = false;
				break;
			}
		}
		if (allParams) {
			traitImpls_[decl.traitName].insert(decl.targetName);
			return;
		}
	}
	traitImpls_[decl.traitName].insert(mangleGenericName(decl.targetName, decl.targetArgs));
}

llvm::StructType* CodeGenerator::getTraitType(const std::string& name) {
	auto it = traits_.find(name);
	if (it != traits_.end() && it->second.type) return it->second.type;
	llvm::StructType* ty = llvm::StructType::create(context, "trait." + name);
	ty->setBody({ builder.getPtrTy(), builder.getPtrTy() });
	if (it != traits_.end()) it->second.type = ty;
	return ty;
}

llvm::GlobalVariable* CodeGenerator::getTraitVtable(const std::string& traitName, const std::string& structName) {
	const std::string vtableName = "vtable." + traitName + "." + structName;
	if (auto* existing = module->getGlobalVariable(vtableName)) return existing;
	auto vit = traitVtables_.find(vtableName);
	if (vit != traitVtables_.end()) return vit->second;

	auto tit = traits_.find(traitName);
	if (tit == traits_.end() || !tit->second.decl) {
		error("Unknown trait '" + traitName + "'");
		return nullptr;
	}
	auto methods = traitMethodList(*tit->second.decl);

	std::vector<llvm::Constant*> entries;
	for (const auto* method : methods) {
		ensureStructMethod(structName, method->name);
		if (hasErrors()) return nullptr;
		auto* fn = module->getFunction(structName + "$" + method->name);
		if (!fn) {
			error("Unknown method '" + method->name + "' on structure '" + structName + "'");
			return nullptr;
		}
		entries.push_back(fn);
	}

	auto* arrayTy = llvm::ArrayType::get(builder.getPtrTy(), methods.size());
	auto* initializer = llvm::ConstantArray::get(arrayTy, entries);
	auto* gv = new llvm::GlobalVariable(*module, arrayTy, /*isConstant=*/true,
		llvm::GlobalValue::PrivateLinkage, initializer, vtableName);
	traitVtables_[vtableName] = gv;
	return gv;
}

llvm::Value* CodeGenerator::emitTraitValue(llvm::Value* raw, const std::string& traitName) {
	if (!raw) return nullptr;
	if (!traits_.count(traitName)) {
		error("Unknown trait '" + traitName + "'");
		return nullptr;
	}

	llvm::StructType* concrete = nullptr;
	llvm::Value* concreteAddr = nullptr;
	if (auto* st = llvm::dyn_cast<llvm::StructType>(raw->getType())) {
		concrete = st;
	} else if (raw->getType()->isPointerTy()) {
		if (auto* alloca = llvm::dyn_cast<llvm::AllocaInst>(raw->stripPointerCasts())) {
			concrete = llvm::dyn_cast<llvm::StructType>(alloca->getAllocatedType());
			concreteAddr = raw;
		}
	}
	if (!concrete || concrete->isOpaque()) {
		error("Trait value needs a concrete structure value for trait '" + traitName + "'");
		return nullptr;
	}

	const std::string structName = concrete->getName().str();
	const std::string baseName = structName.find('$') == std::string::npos
		? structName : structName.substr(0, structName.find('$'));
	auto implIt = traitImpls_.find(traitName);
	if (implIt == traitImpls_.end() ||
			(!implIt->second.count(structName) && !implIt->second.count(baseName))) {
		error("Structure '" + structName + "' does not implement trait '" + traitName + "'");
		return nullptr;
	}

	auto* vtable = getTraitVtable(traitName, structName);
	if (!vtable || hasErrors()) return nullptr;

	uint64_t size = module->getDataLayout().getTypeAllocSize(concrete);
	auto mallocFn = module->getOrInsertFunction("malloc",
		llvm::FunctionType::get(builder.getPtrTy(), { builder.getInt64Ty() }, false));
	llvm::Value* data = builder.CreateCall(mallocFn, { builder.getInt64(size) }, "trait_data");

	llvm::Value* value = concreteAddr
		? builder.CreateLoad(concrete, concreteAddr, "trait_value")
		: raw;
	builder.CreateStore(value, data);

	llvm::StructType* traitTy = getTraitType(traitName);
	llvm::Value* result = llvm::PoisonValue::get(traitTy);
	result = builder.CreateInsertValue(result, data, 0);
	result = builder.CreateInsertValue(result, vtable, 1);
	return result;
}

llvm::Value* CodeGenerator::emitTraitMethodCall(const std::string& traitName, const std::string& methodName,
		llvm::Value* objPtr, CallExpr& node) {
	auto tit = traits_.find(traitName);
	if (tit == traits_.end() || !tit->second.decl) {
		error("Unknown trait '" + traitName + "'");
		return nullptr;
	}
	auto methods = traitMethodList(*tit->second.decl);
	size_t index = methods.size();
	const FunctionDeclExpr* method = nullptr;
	for (size_t i = 0; i < methods.size(); ++i) {
		if (methods[i]->name == methodName) { index = i; method = methods[i]; break; }
	}
	if (!method) {
		error("Trait '" + traitName + "' has no method named '" + methodName + "'");
		return nullptr;
	}

	llvm::StructType* traitTy = getTraitType(traitName);
	llvm::Value* dataField = builder.CreateStructGEP(traitTy, objPtr, 0, "trait_data_ptr");
	llvm::Value* dataPtr = builder.CreateLoad(builder.getPtrTy(), dataField, "trait_data");
	llvm::Value* vtableField = builder.CreateStructGEP(traitTy, objPtr, 1, "trait_vtable_ptr");
	llvm::Value* vtablePtr = builder.CreateLoad(builder.getPtrTy(), vtableField, "trait_vtable");

	auto* arrayTy = llvm::ArrayType::get(builder.getPtrTy(), methods.size());
	llvm::Value* slotPtr = builder.CreateInBoundsGEP(arrayTy, vtablePtr,
		{ builder.getInt32(0), builder.getInt32(static_cast<uint32_t>(index)) }, "trait_slot");
	llvm::Value* fnPtr = builder.CreateLoad(builder.getPtrTy(), slotPtr, "trait_fn");

	llvm::Type* retTy = mapType(method->returnType);
	if (!retTy) return nullptr;
	std::vector<llvm::Type*> paramTys;
	paramTys.push_back(builder.getPtrTy()); // self
	std::vector<const Parameter*> params;
	for (const auto& p : method->params) {
		if (p.name == "self") continue;
		llvm::Type* pt = mapType(p.type);
		if (!pt || pt->isVoidTy()) {
			error("Invalid parameter type for trait method '" + methodName + "'");
			return nullptr;
		}
		paramTys.push_back(pt);
		params.push_back(&p);
	}
	if (params.size() != node.arguments.size()) {
		error("Method '" + methodName + "' expects " + std::to_string(params.size()) +
			" argument(s), got " + std::to_string(node.arguments.size()));
		return nullptr;
	}

	std::vector<llvm::Value*> args;
	args.push_back(dataPtr);
	for (size_t i = 0; i < node.arguments.size(); ++i) {
		llvm::Type* pt = paramTys[i + 1];
		bool unsignedParam = !params[i]->type.isReference && params[i]->type.isUnsignedInteger() && pt->isIntegerTy();
		llvm::Value* v = unsignedParam
			? emitUnsignedValue(node.arguments[i].get(), pt, "parameter " + std::to_string(i + 1))
			: (pt->isPointerTy() ? emitRef(node.arguments[i].get()) : emit(node.arguments[i].get()));
		if (!v) return nullptr;
		if (pt->isStructTy() && v->getType()->isPointerTy())
			v = builder.CreateLoad(pt, v, "trait_arg");
		v = coerce(v, pt);
		if (!v) return nullptr;
		args.push_back(v);
	}

	auto* fnTy = llvm::FunctionType::get(retTy, paramTys, false);
	return retTy->isVoidTy()
		? builder.CreateCall(fnTy, fnPtr, args)
		: builder.CreateCall(fnTy, fnPtr, args, "traitcall");
}
