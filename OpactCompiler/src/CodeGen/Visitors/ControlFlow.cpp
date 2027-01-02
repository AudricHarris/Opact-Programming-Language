//==========================================================================//
//  ControlFlow.cpp  -  blocks, if, while, loop, break, continue, return    //
//==========================================================================//
#include "CodeGen/CodeGenerator.hpp"
#include "CodeGen/DynArray.hpp"
#include "CodeGen/StringUtil.hpp"
#include <llvm/IR/Dominators.h>
#include <llvm/IR/Instructions.h>
#include <algorithm>
#include <cstdint>

using namespace codegen_detail;

namespace {

bool hasTerminator(llvm::BasicBlock* bb) {
	return bb && !bb->empty() && bb->back().isTerminator();
}

} // namespace

void CodeGenerator::visit(Block& node) {
	// At module level: register structs and function prototypes first so
	// declaration order does not matter.
	if (!currentFn) {
		// Register traits first so trait types and vtables are known.
		for (auto& e : node.expressions) {
			if (auto* t = dynamic_cast<TraitDeclExpr*>(e.get())) registerTrait(*t);
		}
		for (auto& e : node.expressions) {
			if (auto* s = dynamic_cast<StructDeclExpr*>(e.get())) {
				if (s->isGeneric()) {
					structTemplates_[s->name] = s;
				} else if (!structs.count(s->name)) {
					StructInfo info;
					info.type = llvm::StructType::create(context, s->name);
					structs[s->name] = std::move(info);
				}
			}
		}
		for (auto& e : node.expressions) {
			if (auto* im = dynamic_cast<ImplDeclExpr*>(e.get())) registerTraitImpl(*im);
		}
		for (auto& e : node.expressions) {
			if (auto* f = dynamic_cast<FunctionDeclExpr*>(e.get())) {
				if (f->isGeneric()) functionTemplates_[f->name] = f;
				else declareFunction(*f);
			}
		}
	}

	pushScope();
	llvm::Value* last = nullptr;
	for (auto& e : node.expressions) {
		if (e) last = emit(e.get());
	}
	popScope();
	lastValue = last;
}

void CodeGenerator::visit(IfExpr& node) {
	llvm::Value* rawCond = node.condition ? emit(node.condition.get()) : nullptr;
	if (!rawCond || !node.ifBranch || !currentFn) {
		lastValue = nullptr;
		return;
	}

	llvm::BasicBlock* condEndBB = builder.GetInsertBlock();
	if (!condEndBB) {
		lastValue = nullptr;
		return;
	}

	llvm::Value* cond = toBool(rawCond);
	if (!cond) {
		lastValue = nullptr;
		return;
	}

	auto* thenBB  = llvm::BasicBlock::Create(context, "then", currentFn);
	auto* elseBB  = (node.elseBranch && *node.elseBranch)
		? llvm::BasicBlock::Create(context, "else", currentFn)
		: nullptr;
	auto* mergeBB = llvm::BasicBlock::Create(context, "ifcont", currentFn);

	builder.CreateCondBr(cond, thenBB, elseBB ? elseBB : mergeBB);

	// then branch
	builder.SetInsertPoint(thenBB);
	emit(node.ifBranch.get());
	llvm::Value* thenVal = lastValue;
	bool thenFellThrough = !hasTerminator(builder.GetInsertBlock());
	branchIfOpen(mergeBB);
	llvm::BasicBlock* thenEndBB = builder.GetInsertBlock();
	bool thenReachesMerge = thenFellThrough &&
		hasTerminator(thenEndBB) &&
		llvm::is_contained(thenEndBB->back().successors(), mergeBB);

	// else branch
	llvm::Value* elseVal = nullptr;
	llvm::BasicBlock* elseEndBB = nullptr;
	bool elseReachesMerge = false;

	if (elseBB) {
		builder.SetInsertPoint(elseBB);
		emit(node.elseBranch->get());
		elseVal = lastValue;
		bool elseFellThrough = !hasTerminator(builder.GetInsertBlock());
		branchIfOpen(mergeBB);
		elseEndBB = builder.GetInsertBlock();
		elseReachesMerge = elseFellThrough &&
			hasTerminator(elseEndBB) &&
			llvm::is_contained(elseEndBB->back().successors(), mergeBB);
	}

	builder.SetInsertPoint(mergeBB);

	auto isSafeBranchValue = [&](llvm::Value* v, llvm::BasicBlock* expectedBB) -> bool {
		if (!v || !expectedBB) return false;
		if (llvm::isa<llvm::Constant>(v) || llvm::isa<llvm::Argument>(v)) return true;
		if (auto* inst = llvm::dyn_cast<llvm::Instruction>(v)) {
			llvm::BasicBlock* p = inst->getParent();
			return p != nullptr && p->getParent() == currentFn && p == expectedBB;
		}
		return false;
	};

	if (elseBB && thenReachesMerge && elseReachesMerge &&
			isSafeBranchValue(thenVal, thenEndBB) && isSafeBranchValue(elseVal, elseEndBB)) {
		llvm::Type* phiType = thenVal->getType();
		if (!phiType || phiType->isVoidTy()) {
			lastValue = nullptr;
			return;
		}

		llvm::Value* coercedElse = elseVal;
		if (elseVal->getType() != phiType) {
			auto savedIP = builder.saveIP();
			if (hasTerminator(elseEndBB)) {
				builder.SetInsertPoint(&elseEndBB->back());
			} else {
				builder.SetInsertPoint(elseEndBB);
			}
			coercedElse = coerce(elseVal, phiType);
			builder.restoreIP(savedIP);
		}

		if (coercedElse && isSafeBranchValue(coercedElse, elseEndBB)) {
			auto* phi = builder.CreatePHI(phiType, 2, "yieldval");
			phi->addIncoming(thenVal, thenEndBB);
			phi->addIncoming(coercedElse, elseEndBB);
			lastValue = phi;
			return;
		}
	}

	lastValue = nullptr;
}

void CodeGenerator::visit(WhileExpr& node) {
	if (!node.condition || !node.loopBranch) return;

	auto* condBB  = llvm::BasicBlock::Create(context, "whilecond",  currentFn);
	auto* loopBB  = llvm::BasicBlock::Create(context, "whileloop",  currentFn);
	auto* afterBB = llvm::BasicBlock::Create(context, "whileafter", currentFn);

	builder.CreateBr(condBB);
	builder.SetInsertPoint(condBB);
	llvm::Value* rawCond = emit(node.condition.get());
	if (!rawCond) return;
	llvm::Value* cond = toBool(rawCond);
	if (!cond) return;
	builder.CreateCondBr(cond, loopBB, afterBB);

	builder.SetInsertPoint(loopBB);
	loopStack.push_back({ afterBB, condBB });
	emit(node.loopBranch.get());
	loopStack.pop_back();
	branchIfOpen(condBB);

	builder.SetInsertPoint(afterBB);
	lastValue = nullptr;
}

void CodeGenerator::visit(LoopExpr& node) {
	if (!node.loopBranch) return;

	auto* bodyBB  = llvm::BasicBlock::Create(context, "loop",      currentFn);
	auto* afterBB = llvm::BasicBlock::Create(context, "loopafter", currentFn);

	builder.CreateBr(bodyBB);
	builder.SetInsertPoint(bodyBB);
	loopStack.push_back({ afterBB, bodyBB });
	emit(node.loopBranch.get());
	loopStack.pop_back();
	branchIfOpen(bodyBB);

	builder.SetInsertPoint(afterBB);
	lastValue = nullptr;
}

void CodeGenerator::visit(BreakExpr&) {
	if (loopStack.empty()) { error("'break' outside of a loop"); return; }
	builder.CreateBr(loopStack.back().breakBB);
	startDeadBlock();
}

void CodeGenerator::visit(ContinueExpr&) {
	if (loopStack.empty()) { error("'continue' outside of a loop"); return; }
	builder.CreateBr(loopStack.back().continueBB);
	startDeadBlock();
}

void CodeGenerator::visit(YieldExpr& node) {
	if (!node.expr) {
		lastValue = nullptr;
		return;
	}
	lastValue = emit(node.expr.get());
}

void CodeGenerator::visit(ReturnExpr& node) {
	if (!currentFn) { error("'return' outside of a function"); return; }

	// Unsigned return types can never return a negative constant.
	auto sg = fnSigns.find(currentFn->getName().str());
	llvm::Value* v = nullptr;
	if (node.value && *node.value) {
		bool u = sg != fnSigns.end() && sg->second.retUnsigned &&
			currentFn->getReturnType()->isIntegerTy();
		v = u ? emitUnsignedValue(node.value->get(), currentFn->getReturnType(), "return value")
			: emit(node.value->get());
	}
	llvm::Type* rt = currentFn->getReturnType();

	if (!rt->isVoidTy()) {
		v = v ? coerce(v, rt) : llvm::Constant::getNullValue(rt);
		if (!v) return;
	}

	// Emit cleanups for every open scope (innermost first) WITHOUT popping
	// the compile-time stack. The returned pointer is excluded from freeing.
	llvm::Value* keep = (v && v->getType()->isPointerTy()) ? v : nullptr;
	for (auto it = scopeCleanups.rbegin(); it != scopeCleanups.rend(); ++it) {
		emitCleanups(*it, keep);
	}

	if (rt->isVoidTy()) builder.CreateRetVoid();
	else builder.CreateRet(v);

	startDeadBlock();
	lastValue = nullptr;
}

