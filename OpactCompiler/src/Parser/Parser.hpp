/**
 * @file Parser.hpp
 * @brief The header file that defines the Parser Class 
 */

#ifndef PARSER_H
#define PARSER_H 

// Custom
#include "../Parser/Ast.hpp"
#include "../Token/TokenType.hpp"
// Library
#include <cstddef>
#include <string>
#include <string_view>
#include <iostream>
#include <vector>

class CompilerPipeline;

/**
 * @class Parser
 * @brief The parser is the file that transform a list of tokens into a ast
 * The parser is based of the very common gradient descent iteration (It was the simplest and most common so I chose that)
 * It uses CompilerPipeline for adding modules and making treating multiple files in multiple threads speeding up the process.
 *
 * With time these concept and this parser will be expanded to contain more features and fixes.
 */
class Parser {
	private:
		std::vector<Token> tokens; ///< The list of tokens that originated from the source file
		size_t idx = 0; ///< The idx of the current token.

		// Module Manager
		CompilerPipeline* pipeline = nullptr; ///< The pipeline which allows to parse modules and therefore do multithreaded parsing with each file
		std::string filePath; ///< The file name (not too used in our situation but it might be used for debugging 

		/** @brief this allows to return the token at current idx */
		const Token &peek() const;

		/** @brief this allows to return the token at the offset of the current idx */
		const Token &peekAt(size_t offset) const;
		
		/** @brief this return the token at current idx and increments the idx */
		const Token consume();

		/** @brief this return true if the current token at idx corresponds to the same type as the param token kind */
		bool match(TokenKind Kind);
		
		/** @brief this return true if the current token at idx corresponds to the same type as the param token kind, if true does this->consume()*/
		bool check(TokenKind kind) const;
		
		/** @brief this returns true if there are no more tokens */
		bool isAtEnd() const;
		
		/** @brief formats a string response for the Parser errors */
		std::string generateError(TokenKind kind, std::string errorMsg);
		
		/** @brief this expects a token if yes then returns the token else returns an error */
		Token expect(TokenKind kind, std::string_view errorMsg);
		
		/** @brief Adds the module with the CompilerPipeline if one is detected*/
		void addModule(std::vector<std::string> path);
	protected:
		/** @brief If there is an error with an expression this will allow to continue reading the file. Usually if this is called it means your code is invalid*/
		void synchronize();

	public:
		// Creation Process
		/** @brief Creates The parser with 3 params : list of tokens, name of path, the compiler pipeline*/
		Parser(std::vector<Token> tok, std::string path = "", CompilerPipeline* pipe = nullptr)
			: tokens(std::move(tok)), idx(0), filePath(std::move(path)), pipeline(pipe) {}

		std::vector<std::string> importFiles;

		// Methods
		
		/** @brief Parse Module is for the initial file this will call parse top level as long it is not at the end of a file*/
		ExprPtr parseModule();
		/** @brief Parse TopLevel is the maximum level concept example Functions, Classes, Enums, etc...*/
		ExprPtr parseTopLevel();
		/** @brief Parse Import checks the keyword import and adds a expression */
		ExprPtr parseImport();
		/** @brief Parse structure decl with attributes */
		ExprPtr parseStruct(std::optional<Token> visib);

		/** @brief Parse enum decl with fields */
		ExprPtr parseEnum(std::optional<Token> visib);

		/** @brief Parse switche for value */
		ExprPtr parseSwitch();
		/** @brief Parse matches for enum */
		ExprPtr parseMatch();

		/** @brief Parse extern allows to import C functions */
		ExprPtr parseExtern();
		/** @brief Parse function decl with params and returns things */
		ExprPtr parseFunction(
				std::optional<Token> visib,
				bool isExtern = false,
				bool isExport = false,
				std::optional<std::string> abi = std::nullopt
				);

		/** @brief Parses block so this is {[expressions]} so just a list of expressions */
		ExprPtr parseBlock();
		/** @brief parses the expression which could be var decl, if expressions, while expression, etc... */
		ExprPtr parseExpression();
		/** @brief parses if (expression) and then block and then after that an else if/else with another block*/
		ExprPtr parseIf();
		/** @brief parses while (expression) and then block*/
		ExprPtr parseWhile();
		/** @brief parses for (expression) and then block*/
		ExprPtr parseFor();
		/** @brief parses loop (initially a while true might become a loop until) and then block*/
		ExprPtr parseLoop();

		/**
		 * @brief Parses postfix operators, indexing, member access, function calls, 
		 *		  and type casts in a left-to-right chain.
		 * @param expr The base expression node to wrap with postfix operations.
		 */
		ExprPtr parsePostfix(ExprPtr expr);

		/**
		 * @brief Parses callee, meaning that the ExprPtr callee results into a function call.
		 * @param callee The base expression that is a function that you call.
		 * */
		ExprPtr parseCallExpr(ExprPtr callee);

		/**@brief Parses the return keyword to create a return expr it also has an expression after*/
		ExprPtr parseReturn();

		/**@brief Parses the yield keyword to create a yield expr it also has an expression after used for yielding values from if*/
		ExprPtr parseYield();

		/**@brief Check if the parsed elements is a var decl for references it's for parse expression that it's used*/
		bool parseIsVarDeclRef();
		/**@brief Check if the parsed elements is a var decl it's for parse expression that it's used*/
		bool parseIsVarDecl();
		/**@brief Parses a var decl either it's a borrow or assignement*/
		ExprPtr parseVarDecl();
		/**@brief Parses a borrow it can either be a mutable reference or just a classic reference*/
		ExprPtr parseBorrow();
		/**@brief Parses a assignement, so expression = expression (First expression can be var decl identifier)*/
		ExprPtr parseAssignement();
		/**@brief Parses a or expr (the priority is first compared to the and in the parser, so it will evaluate last between "or and "and")*/
		ExprPtr parseOr();
		/**@brief Parses the and expr (Expression and expression)*/
		ExprPtr parseAnd();
		/**@brief Parses the equality expr (Expression == Expression)*/
		ExprPtr parseEquality();
		/**@brief Parses a comparison expr (Expression > or >= or < or <= Expression)*/
		ExprPtr parseComparison();
		/**@brief Parses a addition or substraction so expr operator expr*/
		ExprPtr parseAdditive();
		/**@brief Parses a multiplication, division or modulo so expr operator expr*/
		ExprPtr parseMultiplicative();
		/**@brief Parses a unary so for example ! or - (Example !true == false )*/
		ExprPtr parseUnary();
		/**@brief Parses a primary ( which are usually litterals)*/
		ExprPtr parsePrimary();
		/**@brief Parses the Array To initialize*/
		ExprPtr parseArrayLiteral();
};


struct ExprTypePrinter : ASTVisitor {
	void print(const ExprPtr& expr) {
		if (!expr) {
			std::cout << "test";
			std::cout << "<null ExprPtr>\n";
			return;
		}
		// accept() is non-const on Expression, so cast if printing from a const ExprPtr&
		const_cast<Expression&>(*expr).accept(*this);
	}

	void visit(LiteralExpr& node) override      { std::cout << "LiteralExpr\n"; }
	void visit(IdentifierExpr& node) override   { std::cout << "IdentifierExpr (" << node.name << ")\n"; }
	void visit(BinaryExpr& node) override       { std::cout << "BinaryExpr\n"; }
	void visit(UnaryExpr& node) override        { std::cout << "UnaryExpr\n"; }
	void visit(PostfixExpr& node) override      { std::cout << "PostfixExpr\n"; }
	void visit(BorrowExpr& node) override       { std::cout << "BorrowExpr\n"; }
	void visit(CallExpr& node) override         { std::cout << "CallExpr\n"; }
	void visit(GenericCallExpr& node) override  { std::cout << "GenericCallExpr\n"; }
	void visit(StructCreateExpr& node) override { std::cout << "StructCreateExpr\n"; }
	void visit(StructDeclExpr& node) override   { std::cout << "StructDeclExpr (" << node.name << ")\n"; }
	void visit(CastExpr& node) override         { std::cout << "CastExpr\n"; }
	void visit(AssignExpr& node) override       { std::cout << "AssignExpr\n"; }
	void visit(VarDeclExpr& node) override      { std::cout << "VarDeclExpr (" << node.name.getWord() << ")\n"; }
	void visit(Block& node) override            { std::cout << "Block\n"; }
	void visit(IfExpr& node) override           { std::cout << "IfExpr\n"; }
	void visit(WhileExpr& node) override        { std::cout << "WhileExpr\n"; }
	void visit(ForExpr& node) override          { std::cout << "ForExpr\n"; }
	void visit(LoopExpr& node) override         { std::cout << "LoopExpr\n"; }
	void visit(MemberAccessExpr& node) override { std::cout << "MemberAccessExpr (." << node.memberName << ")\n"; }
	void visit(ArrayIndexExpr& node) override   { std::cout << "ArrayIndexExpr\n"; }
	void visit(ArrayLiteralExpr& node) override { std::cout << "ArrayLiteralExpr\n"; }
	void visit(ArrayAllocExpr& node) override   { std::cout << "ArrayAllocExpr\n"; }
	void visit(TupleLiteralExpr& node) override { std::cout << "TupleLiteralExpr\n"; }
	void visit(YieldExpr& node) override        { std::cout << "YieldExpr\n"; }
	void visit(BreakExpr& node) override        { std::cout << "BreakExpr\n"; }
	void visit(ReturnExpr& node) override       { std::cout << "ReturnExpr\n"; }
	void visit(ContinueExpr& node) override     { std::cout << "ContinueExpr\n"; }
	void visit(ImportExpr& node) override       { std::cout << "ImportExpr\n"; }
	void visit(FunctionDeclExpr& node) override { std::cout << "FunctionDeclExpr (" << node.name << ")\n"; }
	void visit(EnumDeclExpr& node) override     { std::cout << "EnumDeclExpr (" << node.name << ")\n"; }
	void visit(EnumCreateExpr& node) override   { std::cout << "EnumCreateExpr (" << node.enumName << ")\n"; }
	void visit(EnumGetExpr& node) override      { std::cout << "EnumGetExpr (" << node.fieldName << ")\n"; }
	void visit(MatchExpr& node) override        { std::cout << "MatchExpr\n"; }
	void visit(SwitchExpr& node) override       { std::cout << "SwitchExpr\n"; }
};

#endif // !PARSER_H
