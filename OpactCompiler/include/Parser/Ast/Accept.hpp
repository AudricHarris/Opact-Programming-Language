#ifndef AST_ACCEPT_HPP
#define AST_ACCEPT_HPP

#include "Visitor.hpp"

//-------------------------------------------//
//-- Inline Accept Method Implementations ---//
//-------------------------------------------//

inline void LiteralExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void IdentifierExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void BinaryExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void UnaryExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void PostfixExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void BorrowExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void CallExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void GenericCallExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void StructCreateExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void StructDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void TypeDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void TraitDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ImplDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void CastExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void AssignExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void VarDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void Block::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void IfExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void WhileExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ForExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void LoopExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void MemberAccessExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ArrayIndexExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ArrayLiteralExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ArrayAllocExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void YieldExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void BreakExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ReturnExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ContinueExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void ImportExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void FunctionDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void EnumDeclExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void EnumCreateExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void EnumGetExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void MatchExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }
inline void SwitchExpr::accept(ASTVisitor& visitor) { visitor.visit(*this); }

#endif // AST_ACCEPT_HPP
