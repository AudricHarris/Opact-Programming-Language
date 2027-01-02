//==========================================================================//
//  Calls.cpp  -  visit(CallExpr)                                           //
//                                                                          //
//  User functions first, then builtins (see Builtins/).                    //
//==========================================================================//
#include "CodeGen/CodeGenerator.hpp"
#include "CodeGen/DynArray.hpp"
#include "CodeGen/StringUtil.hpp"
#include <llvm/IR/Instructions.h>
#include <algorithm>
#include <cstdint>

using namespace codegen_detail;

void CodeGenerator::visit(CallExpr& node) {
	lastValue = nullptr;

	if (auto* enumGet = dynamic_cast<EnumGetExpr*>(node.callee.get())) {
		if (!currentFn) {
			error("Enum variant call outside of a function");
			return;
		}
		if (auto* targetId = dynamic_cast<IdentifierExpr*>(enumGet->target.get())) {
			if (enumTemplates_.count(targetId->name) && targetId->typeArgs.empty()) {
				error("Generic enum '" + targetId->name + "' requires type arguments");
				return;
			}
			const EnumInfo* einfoPtr = nullptr;
			if (!targetId->typeArgs.empty()) {
				einfoPtr = getOrInstantiateEnum(targetId->name, targetId->typeArgs);
			} else {
				auto eit = enums.find(targetId->name);
				if (eit != enums.end()) einfoPtr = &eit->second;
			}
			if (einfoPtr && einfoPtr->storageType) {
				const EnumInfo& einfo = *einfoPtr;
				const EnumVariantInfo* vinfo = findEnumVariant(einfo, enumGet->fieldName);
				if (!vinfo) {
					error("Unknown variant '" + enumGet->fieldName + "' for enum '" + targetId->name + "'");
					return;
				}
				if (vinfo->payloadTypes.size() != node.arguments.size()) {
					error("Variant '" + targetId->name + "::" + enumGet->fieldName + "' expects " +
							std::to_string(vinfo->payloadTypes.size()) + " argument(s), got " +
							std::to_string(node.arguments.size()));
					return;
				}

				llvm::AllocaInst* enumAlloca = createEntryAlloca(
						currentFn, einfo.storageType, targetId->name + "_tmp");
				builder.CreateStore(llvm::Constant::getNullValue(einfo.storageType), enumAlloca);

				llvm::Value* tagPtr = builder.CreateStructGEP(
						einfo.storageType, enumAlloca, 0, "enum_tag_ptr");
				builder.CreateStore(builder.getInt32(vinfo->tag), tagPtr);

				if (!node.arguments.empty()) {
					llvm::Value* payloadArrPtr = builder.CreateStructGEP(
							einfo.storageType, enumAlloca, 1, "enum_payload_ptr");
					llvm::Type* payloadArrTy = llvm::ArrayType::get(builder.getInt8Ty(), einfo.payloadBytes);

					for (size_t i = 0; i < node.arguments.size(); ++i) {
						if (!node.arguments[i]) continue;
						llvm::Value* argVal = emit(node.arguments[i].get());
						if (!argVal) return;

						llvm::Type* targetTy = vinfo->payloadTypes[i];
						if ((targetTy->isStructTy() || targetTy->isArrayTy()) && argVal->getType()->isPointerTy()) {
							argVal = builder.CreateLoad(targetTy, argVal, "enum_arg_load");
						}
						argVal = coerce(argVal, targetTy);
						if (!argVal) return;

						llvm::Value* bytePtr = builder.CreateConstGEP2_64(
								payloadArrTy, payloadArrPtr, 0, vinfo->payloadOffsets[i],
								"payload_off_" + std::to_string(i));
						llvm::Value* typedPtr = builder.CreatePointerCast(
								bytePtr, builder.getPtrTy(), "payload_typed_ptr");
						builder.CreateStore(argVal, typedPtr);
					}
				}

				lastValue = enumAlloca;
				return;
			}
		}
	}

	// Method call: `obj.Method(args)` lowers to `Struct$Method(&obj, args)`.
	if (auto* ma = dynamic_cast<MemberAccessExpr*>(node.callee.get())) {
		if (!ma->object) { error("Method call has no receiver"); return; }

		llvm::Value* objPtr = nullptr;
		llvm::StructType* structTy = nullptr;
		if (auto* objId = dynamic_cast<IdentifierExpr*>(ma->object.get())) {
			VarInfo* var = lookupVar(objId->name);
			if (!var) { error("Undefined variable '" + objId->name + "'"); return; }
			if (!var->traitName.empty()) {
				lastValue = emitTraitMethodCall(var->traitName, ma->memberName, var->addr, node);
				return;
			}
			structTy = var->structType ? var->structType : llvm::dyn_cast<llvm::StructType>(var->type);
			if (var->pointee) {
				objPtr = builder.CreateLoad(builder.getPtrTy(), var->addr, objId->name + "_ref");
				structTy = llvm::dyn_cast<llvm::StructType>(var->pointee);
			} else if (var->type->isPointerTy() && var->structType) {
				objPtr = builder.CreateLoad(builder.getPtrTy(), var->addr, objId->name + "_ptr");
				structTy = var->structType;
			} else {
				objPtr = var->addr;
			}
		} else if (auto* oma = dynamic_cast<MemberAccessExpr*>(ma->object.get())) {
			llvm::Value* addr = nullptr;
			llvm::Type* ty = nullptr;
			if (emitFieldAddr(*oma, addr, ty)) {
				objPtr = addr;
				structTy = llvm::dyn_cast<llvm::StructType>(ty);
			}
		} else if (auto* aie = dynamic_cast<ArrayIndexExpr*>(ma->object.get())) {
			objPtr = emitLValue(aie);
			if (objPtr && objPtr->getType()->isPointerTy()) {
				// Best effort: find the struct type from a base variable.
				if (auto* baseId = dynamic_cast<IdentifierExpr*>(aie->array.get())) {
					if (VarInfo* var = lookupVar(baseId->name)) {
						llvm::Type* t = var->pointee ? var->pointee : var->type;
						structTy = llvm::dyn_cast<llvm::StructType>(t);
					}
				}
			}
		}
		if (!structTy || !objPtr) {
			if (!objPtr) objPtr = emit(ma->object.get());
			if (objPtr && !structTy) {
				if (auto* al = llvm::dyn_cast<llvm::AllocaInst>(objPtr->stripPointerCasts()))
					structTy = llvm::dyn_cast<llvm::StructType>(al->getAllocatedType());
			}
		}
		if (!structTy || !objPtr) {
			error("Method calls are only supported on structures");
			return;
		}

		const std::string structName = structTy->getName().str();
		ensureStructMethod(structName, ma->memberName);
		if (hasErrors()) return;
		llvm::Function* callee = module->getFunction(structName + "$" + ma->memberName);
		if (!callee) {
			error("Unknown method '" + ma->memberName + "' on structure '" + structName + "'");
			return;
		}
		if (callee->arg_size() != node.arguments.size() + 1) {
			error("Method '" + ma->memberName + "' expects " +
				std::to_string(callee->arg_size() > 0 ? callee->arg_size() - 1 : 0) +
				" argument(s), got " + std::to_string(node.arguments.size()));
			return;
		}

		auto sg = fnSigns.find(callee->getName().str());
		std::vector<llvm::Value*> args;
		if (objPtr->getType() != builder.getPtrTy())
			objPtr = builder.CreatePointerCast(objPtr, builder.getPtrTy(), "this_ptr");
		args.push_back(objPtr);
		for (size_t i = 0; i < node.arguments.size(); ++i) {
			size_t argIdx = i + 1;
			llvm::Type* pt = callee->getFunctionType()->getParamType(static_cast<unsigned>(argIdx));
			bool unsignedParam = sg != fnSigns.end() && argIdx < sg->second.paramUnsigned.size() &&
				sg->second.paramUnsigned[argIdx] && pt->isIntegerTy();
			llvm::Value* v = unsignedParam
				? emitUnsignedValue(node.arguments[i].get(), pt, "parameter " + std::to_string(argIdx + 1))
				: (pt->isPointerTy() ? emitRef(node.arguments[i].get()) : emit(node.arguments[i].get()));
			if (!v) return;
			if (pt->isStructTy() && v->getType()->isPointerTy())
				v = builder.CreateLoad(pt, v, "method_arg");
			v = coerce(v, pt);
			if (!v) return;
			args.push_back(v);
		}
		lastValue = callee->getReturnType()->isVoidTy() ? builder.CreateCall(callee, args)
			: builder.CreateCall(callee, args, "methodcall");
		return;
	}

	auto* id = dynamic_cast<IdentifierExpr*>(node.callee.get());
	if (!id) { error("Only direct calls by name are supported"); return; }

	// Inferred generic call: the type checker stored the type arguments on the
	// callee identifier. Lower it to the same path as an explicit generic call.
	if (!id->typeArgs.empty() && functionTemplates_.count(id->name)) {
		std::string baseName = id->name;
		std::vector<TypeDesc> targs = id->typeArgs;
		auto generic = std::make_unique<GenericCallExpr>(
			std::make_unique<IdentifierExpr>(baseName), std::move(targs), std::move(node.arguments));
		generic->line = node.line;
		generic->col = node.col;
		visit(*generic);
		return;
	}

	// 1) user-defined function (user code wins over builtins)
	llvm::Function* callee = module->getFunction(id->name == "Main" ? "main" : id->name);
	if (callee) {
		if (callee->arg_size() != node.arguments.size()) {
			error("Function '" + id->name + "' expects " + std::to_string(callee->arg_size()) +
					" argument(s), got " + std::to_string(node.arguments.size()));
			return;
		}
		auto sg = fnSigns.find(callee->getName().str());

		std::vector<llvm::Value*> args;
		size_t i = 0;
		for (auto& a : node.arguments) {
			size_t argIdx = i;
			llvm::Type* pt = callee->getFunctionType()->getParamType(i++);

			bool unsignedParam = sg != fnSigns.end() && argIdx < sg->second.paramUnsigned.size() &&
				sg->second.paramUnsigned[argIdx] && pt->isIntegerTy();
			llvm::Value* v = unsignedParam
				? emitUnsignedValue(a.get(), pt, "parameter " + std::to_string(argIdx + 1))
				: (pt->isPointerTy() ? emitRef(a.get()) : emit(a.get()));
			if (!v) return;
			// struct passed by value but we hold its address (temporary / reference)
			if (pt->isStructTy() && v->getType()->isPointerTy())
				v = builder.CreateLoad(pt, v, "structarg");
			v = coerce(v, pt);
			if (!v) return;
			args.push_back(v);
		}
		lastValue = callee->getReturnType()->isVoidTy() ? builder.CreateCall(callee, args)
			: builder.CreateCall(callee, args, "calltmp");
		return;
	}

	// 2) builtin (see Builtins.cpp)
	auto b = builtins.find(id->name);
	if (b != builtins.end()) {
		lastValue = b->second(node);
		return;
	}

	error("Unknown function '" + id->name + "'");
}
