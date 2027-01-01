/**
 * @file Parser.hpp
 * @brief Parser class: turns a token list into an AST.
 */
#ifndef PARSER_H
#define PARSER_H

#include "Parser/Ast.hpp"
#include "Token/TokenType.hpp"

#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

class CompilerPipeline;

class Parser {
private:
	std::vector<Token> tokens;
	size_t idx = 0;

	CompilerPipeline* pipeline = nullptr;
	std::string filePath;

	const Token& peek() const;
	const Token& peekAt(size_t offset) const;
	const Token consume();
	bool match(TokenKind kind);
	bool check(TokenKind kind) const;
	bool isAtEnd() const;

	std::string generateError(TokenKind kind, std::string errorMsg);
	Token expect(TokenKind kind, std::string_view errorMsg);
	void addModule(std::vector<std::string> path);

	// Parses a full type: optional & / &mut, name, optional <T, ...>, optional [N].
	TypeDesc parseTypeDesc(bool allowReference = true);
	std::vector<TypeDesc> parseTypeArguments();

	// Token kind that follows the matching `>` of the upcoming `<...>`.
	TokenKind genericArgsNextKind() const;

protected:
	void synchronize();

public:
	Parser(std::vector<Token> tok, std::string path = "", CompilerPipeline* pipe = nullptr)
		: tokens(std::move(tok)), idx(0), pipeline(pipe), filePath(std::move(path)) {}

	std::vector<std::string> importFiles;
	bool failed = false;
	// Used while parsing a `match` scrutinee so `match x {` does not treat `{` as a
	// structure literal.
	bool suppressStructCreate = false;

	ExprPtr parseModule();
	ExprPtr parseTopLevel();
	ExprPtr parseImport();
	ExprPtr parseStruct(std::optional<Token> visib, bool isExport = false);
	ExprPtr parseTypeDecl(std::optional<Token> visib);
	ExprPtr parseTrait(std::optional<Token> visib);
	ExprPtr parseImpl();
	ExprPtr parseEnum(std::optional<Token> visib, bool isExport = false);
	ExprPtr parseSwitch();
	ExprPtr parseMatch();
	ExprPtr parseExtern();
	ExprPtr parseFunction(
		std::optional<Token> visib,
		bool isExtern = false,
		bool isExport = false,
		std::optional<std::string> abi = std::nullopt,
		bool isMut = false,
		bool isMethod = false,
		bool signatureOnly = false
	);
	ExprPtr parseBlock();
	ExprPtr parseExpression();
	ExprPtr parseIf();
	ExprPtr parseWhile();
	ExprPtr parseFor();
	ExprPtr parseLoop();
	ExprPtr parsePostfix(ExprPtr expr);
	ExprPtr parseCallExpr(ExprPtr callee);
	ExprPtr parseReturn();
	ExprPtr parseYield();
	bool parseIsVarDeclRef();
	bool parseIsVarDecl();
	ExprPtr parseVarDecl();
	ExprPtr parseBorrow();
	ExprPtr parseAssignement();
	ExprPtr parseOr();
	ExprPtr parseAnd();
	ExprPtr parseEquality();
	ExprPtr parseComparison();
	ExprPtr parseAdditive();
	ExprPtr parseMultiplicative();
	ExprPtr parseUnary();
	ExprPtr parsePrimary();
	ExprPtr parseArrayLiteral();
};

#endif // PARSER_H
