#ifndef AST_VISITOR_HPP
#define AST_VISITOR_HPP

#include "Literal.hpp"
#include "Operators.hpp"
#include "Call.hpp"
#include "Struct.hpp"
#include "Enum.hpp"
#include "ControlFlow.hpp"
#include "Array.hpp"
#include "Module.hpp"
#include "Function.hpp"

//-----------------------//
//-- Visitor Interface --//
//-----------------------//

struct ASTVisitor {
	virtual ~ASTVisitor() = default;
	virtual void visit(LiteralExpr& node) = 0;
	virtual void visit(IdentifierExpr& node) = 0;
	virtual void visit(BinaryExpr& node) = 0;
	virtual void visit(UnaryExpr& node) = 0;
	virtual void visit(PostfixExpr& node) = 0;
	virtual void visit(BorrowExpr& node) = 0;
	virtual void visit(CallExpr& node) = 0;
	virtual void visit(GenericCallExpr& node) = 0;
	virtual void visit(StructCreateExpr& node) = 0;
	virtual void visit(StructDeclExpr& node) = 0;
	virtual void visit(TypeDeclExpr& node) = 0;
	virtual void visit(TraitDeclExpr& node) = 0;
	virtual void visit(ImplDeclExpr& node) = 0;
	virtual void visit(CastExpr& node) = 0;
	virtual void visit(AssignExpr& node) = 0;
	virtual void visit(VarDeclExpr& node) = 0;
	virtual void visit(Block& node) = 0;
	virtual void visit(IfExpr& node) = 0;
	virtual void visit(WhileExpr& node) = 0;
	virtual void visit(ForExpr& node) = 0;
	virtual void visit(LoopExpr& node) = 0;
	virtual void visit(MemberAccessExpr& node) = 0;
	virtual void visit(ArrayIndexExpr& node) = 0;
	virtual void visit(ArrayLiteralExpr& node) = 0;
	virtual void visit(ArrayAllocExpr& node) = 0;
	virtual void visit(YieldExpr& node) = 0;
	virtual void visit(BreakExpr& node) = 0;
	virtual void visit(ReturnExpr& node) = 0;
	virtual void visit(ContinueExpr& node) = 0;
	virtual void visit(ImportExpr& node) = 0;
	virtual void visit(FunctionDeclExpr& node) = 0;
	virtual void visit(EnumDeclExpr& node) = 0;
	virtual void visit(EnumCreateExpr& node) = 0;
	virtual void visit(EnumGetExpr& node) = 0;
	virtual void visit(MatchExpr& node) = 0;
	virtual void visit(SwitchExpr& node) = 0;
};

#endif // AST_VISITOR_HPP
