#include "Parser/CompilerPipeline.hpp"
#include "Parser/Parser.hpp"
#include "Parser/Ast.hpp"
#include "Token/TokenType.hpp"
#include <exception>
#include <iostream>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// Parser workers run in parallel, so diagnostics are printed under a lock.
static std::mutex g_parseErrorMutex;

static void printParseError(const std::string& msg) {
	std::lock_guard<std::mutex> lock(g_parseErrorMutex);
	std::cerr << msg;
}

// Marker stored in TypeDesc::dim for a '?' dimension (size unknown / inferred).
// Consider moving this to Ast.hpp so the type checker / codegen can use it too.
static constexpr int UNKNOWN_DIM = -1;

//----------------------//
//-- Token Navigation --//
//----------------------//

const Token &Parser::peek() const {
	if (this->idx >= this->tokens.size()) {
		static const Token EOF_TOKEN{TokenKind::END_OF_FILE, "", 0, 0};
		return EOF_TOKEN;
	}
	return this->tokens[this->idx];
}

const Token &Parser::peekAt(size_t offset) const {
	size_t idx = this->idx + offset;
	if (idx >= this->tokens.size()) {
		static const Token EOF_TOKEN{TokenKind::END_OF_FILE, "", 0, 0};
		return EOF_TOKEN;
	}
	return this->tokens[idx];
}

const Token Parser::consume() {
	if (this->idx >= this->tokens.size()) {
		static const Token EOF_TOKEN{TokenKind::END_OF_FILE, "", 0, 0};
		return EOF_TOKEN;
	}
	return this->tokens[this->idx++];
}

bool Parser::match(TokenKind k) {
	if (peek().getKind() == k) {
		consume();
		return true;
	}
	return false;
}

bool Parser::check(TokenKind kind) const {
	return !this->isAtEnd() && this->peek().getKind() == kind;
}

bool Parser::isAtEnd() const {
	return this->idx >= this->tokens.size() ||
		this->peek().getKind() == TokenKind::END_OF_FILE;
}

//--------------------//
//-- Error handling --//
//--------------------//

std::string Parser::generateError(TokenKind kind, std::string errorMsg)
{
	std::string formattedError = "\033[31m[Parse Error] Line " + 
		std::to_string(peek().getLine()) + ":" + 
		std::to_string(peek().getColumn()) + 
		" - " + errorMsg + "\033[0m\n";

	return formattedError;
}

Token Parser::expect(TokenKind kind, std::string_view errorMsg) {
	if (peek().getKind() == kind)
		return consume();
	std::string msg;
	if (errorMsg.empty()) {
		Token tmp(kind, "", 0, 0);
		msg = "Expected: " + tmp.toString() + ", got: `" + peek().getWord() + "`";
	} else {
		msg = std::string(errorMsg);
	}

	std::string formattedError = this->generateError(kind, msg); 

	this->failed = true;
	printParseError(formattedError);
	throw std::runtime_error(formattedError);
}

void Parser::synchronize() {
	consume();
	while (!isAtEnd()) {
		if (peek().getKind() == TokenKind::SEMI) {
			consume();
			return;
		}
		switch (peek().getKind()) {
			case TokenKind::RETURN:
				return;
			case TokenKind::LBRACE:
				consume();
				return;
			default:
				consume();
		}
	}
}

//--------------------//
//-- Parsing module --//
//--------------------//

template<typename T, typename... Args>
ExprPtr makeNode(const Token& tok, Args&&... args) {
	auto node = std::make_unique<T>(std::forward<Args>(args)...);
	node->line = tok.getLine();
	node->col = tok.getColumn();
	return node;
}

ExprPtr Parser::parseModule()
{
	auto moduleBlock = std::make_unique<Block>();

	while (!this->isAtEnd())
	{
		try {
			ExprPtr item = this->parseTopLevel();
			if (item != nullptr)
				moduleBlock->expressions.push_back(std::move(item));
		}
		catch (const std::exception& e)
		{
			this->failed = true;
			this->synchronize();
		}
	}

	return moduleBlock;
}

ExprPtr Parser::parseTopLevel()
{
	bool isExport = false;
	std::optional<std::string> exportAbi;

	Token peeked = this->peek();
	if (this->check(TokenKind::EXPORT))
	{
		isExport = true;
		this->consume(); // consume TokenKind::EXPORT
		if (this->check(TokenKind::LIT_STRING))
		{
			exportAbi = this->consume().getWord();
		}
	}

	std::optional<Token> visibility;
	if (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE))
		visibility = this->consume();

	if (!isExport && this->check(TokenKind::EXTERN))
	{
		return this->parseExtern();
	}

	if (this->check(TokenKind::IMPORT))
	{
		return this->parseImport();
	}

	if (this->check(TokenKind::FN))
	{
		return this->parseFunction(visibility, false, isExport, exportAbi);
	}

	if (this->check(TokenKind::STRUCT) || this->check(TokenKind::CLASS))
	{
		return this->parseStruct(visibility, isExport);
	}

	if (this->check(TokenKind::TYPE))
	{
		return this->parseTypeDecl(visibility);
	}

	if (this->check(TokenKind::TRAIT))
	{
		return this->parseTrait(visibility);
	}

	if (this->check(TokenKind::IMPL))
	{
		return this->parseImpl();
	}

	if (this->check(TokenKind::ENUM))
	{
		return this->parseEnum(visibility, isExport);
	}

	this->consume();
	return nullptr;
}

//--------------------//
//-- Parsing Import --//
//--------------------//

void Parser::addModule(std::vector<std::string> path)
{
	std::string actualPath = "";
	for (const auto& word : path)
	{
		actualPath.append(word);
		actualPath.append("/");
	}

	if (!actualPath.empty())
		actualPath.erase(actualPath.size() - 1);

	actualPath.append(".op");

	this->importFiles.push_back(actualPath);
	if (this->pipeline) this->pipeline->enqueueFile(actualPath, this->filePath);
}

ExprPtr Parser::parseImport()
{
	this->consume(); // consume TokenKind::IMPORT

	ImportPath path;
	std::vector<std::string> importedSymbols;
	bool isSelective = false;

	Token first = this->expect(TokenKind::IDENTIFIER, "Expected Module name");
	path.segments.push_back(first.getWord());
	path.isStdLib = (first.getWord() == "Opact" || first.getWord() == "Std");

	while (this->check(TokenKind::COLON_COLON))
	{
		this->consume();
		if (this->check(TokenKind::LBRACE))
		{
			this->consume();
			isSelective = true;
			if (!this->check(TokenKind::RBRACE))
			{
				do {
					Token sym = this->expect(TokenKind::IDENTIFIER, "Expected symbol name");
					importedSymbols.push_back(sym.getWord());
				} while (this->match(TokenKind::COMMA));
			}
			this->expect(TokenKind::RBRACE, "Expected '}'");
			break;
		}

		Token seg = this->expect(TokenKind::IDENTIFIER, "Expected module path segment");
		path.segments.push_back(seg.getWord());
	}

	this->addModule(path.segments);
	this->expect(TokenKind::SEMI, "Expected ';' after import");
	return makeNode<ImportExpr>(first, std::move(path), std::move(importedSymbols), isSelective);
}

DataType determineType(const Token& t)
{
	const std::string& word = t.getWord();

	if (word == "char") return DataType::Char;
	if (word == "str")  return DataType::Str;
	if (word == "ptr")  return DataType::Ptr;
	if (word == "bool") return DataType::Bool;
	if (word == "void") return DataType::Void;

	// Signed integers
	if (word == "i8")  return DataType::I8;
	if (word == "i16") return DataType::I16;
	if (word == "i32" || word == "int") return DataType::I32;
	if (word == "i64") return DataType::I64;

	// Unsigned integers
	if (word == "u8")  return DataType::U8;
	if (word == "u16") return DataType::U16;
	if (word == "u32" || word == "uint") return DataType::U32;
	if (word == "u64") return DataType::U64;

	// Floats
	if (word == "f32") return DataType::F32;
	if (word == "f64" || word == "float") return DataType::F64;

	return DataType::Custom;
}

TypeDesc Parser::parseTypeDesc(bool allowReference)
{
	TypeDesc d;
	if (allowReference && this->match(TokenKind::AND))
	{
		d.isReference = true;
		if (this->match(TokenKind::MUT)) d.isMutable = true;
	}

	Token typeTok = this->expect(TokenKind::IDENTIFIER, "Expected type name");
	d.type = determineType(typeTok);
	d.customTypeName = typeTok.getWord();

	if (this->check(TokenKind::LT))
	{
		d.genericArgs = this->parseTypeArguments();
	}

	while (this->match(TokenKind::LBRACKET))
	{
		if (this->match(TokenKind::QUESTION))
		{
			d.dim.push_back(UNKNOWN_DIM);
		}
		else
		{
			Token sizeTok = this->expect(TokenKind::LIT_INT, "Expected integer dimension size or '?' inside brackets []");
			d.dim.push_back(std::stoi(sizeTok.getWord()));
		}
		this->expect(TokenKind::RBRACKET, "Expected closing ']' after array size");
	}

	return d;
}

std::vector<TypeDesc> Parser::parseTypeArguments()
{
	std::vector<TypeDesc> args;
	this->expect(TokenKind::LT, "Expected '<' before type arguments");
	do {
		args.push_back(this->parseTypeDesc(true));
	} while (this->match(TokenKind::COMMA));
	this->expect(TokenKind::GT, "Expected '>' after type arguments");
	return args;
}

//-----------------------//
//-- Parsing Structure --//
//-----------------------//

ExprPtr Parser::parseStruct(std::optional<Token> visib, bool isExport)
{
	this->consume(); // TokenKind::STRUCT or TokenKind::CLASS

	bool isPublic = visib.has_value() && visib->getKind() == TokenKind::PUBLIC;

	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected identifier as name");
	std::string name = nameTok.getWord();

	// Optional generic type parameters: struct Test<i>
	std::vector<std::string> typeParams;
	if (this->match(TokenKind::LT))
	{
		do {
			Token tpTok = this->expect(TokenKind::IDENTIFIER, "Expected type parameter name");
			typeParams.push_back(tpTok.getWord());
		} while (this->match(TokenKind::COMMA));
		this->expect(TokenKind::GT, "Expected '>' after type parameters");
	}

	// Optional contracts: struct Player : Object, Movable
	std::vector<std::string> conformsTo;
	if (this->match(TokenKind::COLON))
	{
		do {
			Token contractTok = this->expect(TokenKind::IDENTIFIER, "Expected contract type name after ':'");
			conformsTo.push_back(contractTok.getWord());
		} while (this->match(TokenKind::COMMA));
	}

	this->expect(TokenKind::LBRACE, "Expected '{' for opening structure body");

	std::vector<StructureField> fields;
	std::vector<ExprPtr> methods;
	std::vector<EmbedDecl> embeds;
	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		std::optional<Token> memberVis;
		bool isMutMethod = false;
		for (;;)
		{
			if (!memberVis && (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE)))
			{
				memberVis = this->consume();
				continue;
			}
			if (!isMutMethod && this->check(TokenKind::MUT))
			{
				this->consume();
				isMutMethod = true;
				continue;
			}
			break;
		}

		if (this->check(TokenKind::EMBED))
		{
			this->consume(); // EMBED
			Token embedTy = this->expect(TokenKind::IDENTIFIER, "Expected type name after 'embed'");
			EmbedDecl emb;
			emb.typeName = embedTy.getWord();
			emb.hasVisibility = memberVis.has_value();
			emb.isPublic = !memberVis.has_value() || memberVis->getKind() == TokenKind::PUBLIC;
			emb.fieldInsertIndex = fields.size();

			if (this->match(TokenKind::AS))
			{
				this->expect(TokenKind::LBRACE, "Expected '{' after 'as' in embed");
				if (!this->check(TokenKind::RBRACE))
				{
					do {
						Token oldTok = this->expect(TokenKind::IDENTIFIER, "Expected embedded member name");
						this->expect(TokenKind::RETURN_TYPE, "Expected '->' in embed rename");
						EmbedRename r;
						r.originalName = oldTok.getWord();
						if (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE))
						{
							Token rv = this->consume();
							r.hasVisibility = true;
							r.isPublic = rv.getKind() == TokenKind::PUBLIC;
						}
						Token newTok = this->expect(TokenKind::IDENTIFIER, "Expected new member name in embed rename");
						r.newName = newTok.getWord();
						emb.renames.push_back(std::move(r));
					} while (this->match(TokenKind::COMMA));
				}
				this->expect(TokenKind::RBRACE, "Expected '}' after embed rename list");
			}
			this->expect(TokenKind::SEMI, "Expected ';' after embed");
			embeds.push_back(std::move(emb));
			continue;
		}

		bool hasFn = this->check(TokenKind::FN);
		bool looksLikeMethod = this->check(TokenKind::IDENTIFIER)
			&& this->peekAt(1).getKind() == TokenKind::LPAREN;
		if (hasFn || looksLikeMethod)
		{
			methods.push_back(this->parseFunction(memberVis, false, false, std::nullopt, isMutMethod, true, false));
			this->match(TokenKind::SEMI);
			continue;
		}

		TypeDesc ptype = this->parseTypeDesc(true);
		bool isRef = ptype.isReference;
		bool isMut = ptype.isMutable;

		Token pnameTok = this->expect(TokenKind::IDENTIFIER, "Expected name for the param");

		std::optional<ExprPtr> defaultVal = std::nullopt;
		if (this->match(TokenKind::ASSIGN))
		{
			defaultVal = this->parseExpression();
		}

		this->expect(TokenKind::SEMI, "Expected ';' after struct field");
		bool fieldPublic = !memberVis.has_value() || memberVis->getKind() == TokenKind::PUBLIC;
		fields.emplace_back(pnameTok.getWord(), std::move(ptype), isRef, isMut, std::move(defaultVal), fieldPublic);
	}
	this->expect(TokenKind::RBRACE, "Expected '}' at end of structure body");

	return makeNode<StructDeclExpr>(nameTok, std::move(name), std::move(fields), isPublic, isExport,
		std::move(typeParams), std::move(methods), std::move(conformsTo), std::move(embeds));
}

ExprPtr Parser::parseTypeDecl(std::optional<Token> visib)
{
	this->consume(); // TYPE
	bool isPublic = visib.has_value() && visib->getKind() == TokenKind::PUBLIC;
	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected identifier as type name");
	this->expect(TokenKind::LBRACE, "Expected '{' for opening type body");

	std::vector<StructureField> fields;
	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		bool fieldPublic = true;
		if (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE))
			fieldPublic = this->consume().getKind() == TokenKind::PUBLIC;

		TypeDesc ptype = this->parseTypeDesc(true);
		bool isRef = ptype.isReference;
		bool isMut = ptype.isMutable;
		Token pnameTok = this->expect(TokenKind::IDENTIFIER, "Expected field name in type");
		std::optional<ExprPtr> defaultVal = std::nullopt;
		if (this->match(TokenKind::ASSIGN))
			defaultVal = this->parseExpression();
		this->expect(TokenKind::SEMI, "Expected ';' after type field");
		fields.emplace_back(pnameTok.getWord(), std::move(ptype), isRef, isMut, std::move(defaultVal), fieldPublic);
	}
	this->expect(TokenKind::RBRACE, "Expected '}' at end of type body");
	this->match(TokenKind::SEMI);
	return makeNode<TypeDeclExpr>(nameTok, std::move(nameTok.getWord()), std::move(fields), isPublic);
}

ExprPtr Parser::parseTrait(std::optional<Token> visib)
{
	this->consume(); // TRAIT
	bool isPublic = visib.has_value() && visib->getKind() == TokenKind::PUBLIC;
	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected identifier as trait name");
	this->expect(TokenKind::LBRACE, "Expected '{' for opening trait body");

	std::vector<ExprPtr> methods;
	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		std::optional<Token> mvis;
		bool isMutMethod = false;
		for (;;)
		{
			if (!mvis && (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE)))
			{
				mvis = this->consume();
				continue;
			}
			if (!isMutMethod && this->check(TokenKind::MUT))
			{
				this->consume();
				isMutMethod = true;
				continue;
			}
			break;
		}
		bool hasFn = this->check(TokenKind::FN);
		bool looksLikeMethod = this->check(TokenKind::IDENTIFIER)
			&& this->peekAt(1).getKind() == TokenKind::LPAREN;
		if (!hasFn && !looksLikeMethod)
		{
			std::string error = this->generateError(this->peek().getKind(), "Expected 'fn' in trait body");
			this->failed = true;
			printParseError(error);
			throw std::runtime_error(error);
		}
		methods.push_back(this->parseFunction(mvis, false, false, std::nullopt, isMutMethod, true, true));
		this->match(TokenKind::SEMI);
	}
	this->expect(TokenKind::RBRACE, "Expected '}' at end of trait body");
	this->match(TokenKind::SEMI);
	return makeNode<TraitDeclExpr>(nameTok, std::move(nameTok.getWord()), std::move(methods), isPublic);
}

ExprPtr Parser::parseImpl()
{
	Token implTok = this->expect(TokenKind::IMPL, "Expected 'impl'");
	Token targetTok = this->expect(TokenKind::IDENTIFIER, "Expected type name after 'impl'");
	std::vector<TypeDesc> targetArgs;
	if (this->check(TokenKind::LT)) {
		targetArgs = this->parseTypeArguments();
	}
	this->expect(TokenKind::COLON, "Expected ':' between type and trait in impl");
	Token traitTok = this->expect(TokenKind::IDENTIFIER, "Expected trait name in impl");
	this->expect(TokenKind::LBRACE, "Expected '{' for opening impl body");

	std::vector<ExprPtr> methods;
	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		std::optional<Token> mvis;
		bool isMutMethod = false;
		for (;;)
		{
			if (!mvis && (this->check(TokenKind::PUBLIC) || this->check(TokenKind::PRIVATE)))
			{
				mvis = this->consume();
				continue;
			}
			if (!isMutMethod && this->check(TokenKind::MUT))
			{
				this->consume();
				isMutMethod = true;
				continue;
			}
			break;
		}
		bool hasFn = this->check(TokenKind::FN);
		bool looksLikeMethod = this->check(TokenKind::IDENTIFIER)
			&& this->peekAt(1).getKind() == TokenKind::LPAREN;
		if (!hasFn && !looksLikeMethod)
		{
			std::string error = this->generateError(this->peek().getKind(), "Expected 'fn' in impl body");
			this->failed = true;
			printParseError(error);
			throw std::runtime_error(error);
		}
		methods.push_back(this->parseFunction(mvis, false, false, std::nullopt, isMutMethod, true, false));
		this->match(TokenKind::SEMI);
	}
	this->expect(TokenKind::RBRACE, "Expected '}' at end of impl body");
	this->match(TokenKind::SEMI);
	auto node = std::make_unique<ImplDeclExpr>(targetTok.getWord(), traitTok.getWord(), std::move(methods), std::move(targetArgs));
	node->line = implTok.getLine();
	node->col = implTok.getColumn();
	return node;
}

//-------------------//
//-- Parsing Enums --//
//-------------------//

ExprPtr Parser::parseEnum(std::optional<Token> visib, bool isExport)
{
	this->consume(); // TokenKind::ENUM

	bool isPublic = visib.has_value() && visib->getKind() == TokenKind::PUBLIC;

	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected identifier as enum name");
	std::string name = nameTok.getWord();

	// Optional generic type parameters: enum Test<t, u>
	std::vector<std::string> typeParams;
	if (this->match(TokenKind::LT))
	{
		do {
			Token tpTok = this->expect(TokenKind::IDENTIFIER, "Expected type parameter name");
			typeParams.push_back(tpTok.getWord());
		} while (this->match(TokenKind::COMMA));
		this->expect(TokenKind::GT, "Expected '>' after type parameters");
	}

	this->expect(TokenKind::LBRACE, "Expected '{' for opening enum body");

	std::vector<EnumField> fields;
	int nextAutoValue = 0;

	if (!this->check(TokenKind::RBRACE))
	{
		do {
			if (this->check(TokenKind::RBRACE)) // Virgule finale optionnelle
				break;

			Token variantTok = this->expect(TokenKind::IDENTIFIER, "Expected enum variant name");
			std::string variantName = variantTok.getWord();

			std::vector<StructureField> attributes;

			// Payload optionnel : ex. IsHuman(i32 test, str name)
			if (this->match(TokenKind::LPAREN))
			{
				if (!this->check(TokenKind::RPAREN))
				{
					do {
						if (this->check(TokenKind::RPAREN))
							break;

						TypeDesc attrType = this->parseTypeDesc(true);
						bool isRef = attrType.isReference;
						bool isMut = attrType.isMutable;

						// Nom du champ optionnel (ex: IsHuman(i32 test) ou IsHuman(i32))
						std::string attrName;
						if (this->check(TokenKind::IDENTIFIER))
						{
							attrName = this->consume().getWord();
						}

						attributes.emplace_back(std::move(attrName), std::move(attrType), isRef, isMut, std::nullopt);
					} while (this->match(TokenKind::COMMA));
				}
				this->expect(TokenKind::RPAREN, "Expected ')' after enum variant fields");
			}

			// Valeur discriminante explicite optionnelle : ex. Error = 3
			int variantValue = nextAutoValue;
			if (this->match(TokenKind::ASSIGN))
			{
				bool isNeg = this->match(TokenKind::SUB);
				Token valTok = this->expect(TokenKind::LIT_INT, "Expected integer value after '=' in enum variant");
				variantValue = std::stoi(valTok.getWord());
				if (isNeg) variantValue = -variantValue;
			}
			nextAutoValue = variantValue + 1;

			fields.emplace_back(std::move(variantName), std::move(attributes), variantValue);

			// Supporte ';' ou ',' comme séparateur de variantes
			if (!this->match(TokenKind::COMMA))
			{
				this->match(TokenKind::SEMI);
			}
		} while (!this->check(TokenKind::RBRACE) && !this->isAtEnd());
	}

	this->expect(TokenKind::RBRACE, "Expected '}' at end of enum body");
	this->match(TokenKind::SEMI); // ';' optionnel après '}'

	auto node = makeNode<EnumDeclExpr>(nameTok, std::move(name), std::move(fields), isPublic, std::move(typeParams), isExport);
	return node;
}

ExprPtr Parser::parseSwitch()
{
	// Legacy `switch` spelling. It lowers to the same MatchExpr as `match`,
	// so the language has one pattern construct.
	Token tok = this->peek();
	this->expect(TokenKind::SWITCH, "Expected 'switch' at the start of a switch expression");
	this->expect(TokenKind::LPAREN, "Expected '(' after 'switch'");
	ExprPtr scrutinee = this->parseExpression();
	this->expect(TokenKind::RPAREN, "Expected ')' after switch expression");

	this->expect(TokenKind::LBRACE, "Expected '{' for opening switch body");

	std::vector<MatchArm> arms;

	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		bool isWildcard = false;
		std::vector<ExprPtr> labels;

		if (this->check(TokenKind::IDENTIFIER) && this->peek().getWord() == "_")
		{
			this->consume();
			isWildcard = true;
			this->expect(TokenKind::COLON, "Expected ':' after '_' in switch");
		}
		else
		{
			this->expect(TokenKind::CASE, "Expected 'case' or '_' inside switch");
			do {
				labels.push_back(this->parseExpression());
			} while (this->match(TokenKind::COMMA));
			this->expect(TokenKind::COLON, "Expected ':' after case label");
		}

		ExprPtr body;
		if (this->check(TokenKind::LBRACE))
		{
			body = this->parseBlock();
		}
		else
		{
			body = this->parseExpression();
			if (body && body->requiresSemicolon() && !this->check(TokenKind::RBRACE))
			{
				this->expect(TokenKind::SEMI, "Expected ';' after switch branch");
			}
		}

		if (isWildcard) {
			arms.emplace_back(MatchPattern::wildcard(), std::move(body));
		} else {
			for (size_t i = 0; i < labels.size(); ++i) {
				ExprPtr armBody = (i + 1 == labels.size()) ? std::move(body)
					: (body ? body->clone() : nullptr);
				arms.emplace_back(MatchPattern::literalPattern(std::move(labels[i])), std::move(armBody));
			}
		}
	}

	this->expect(TokenKind::RBRACE, "Expected '}' at end of switch body");

	return makeNode<MatchExpr>(tok, std::move(scrutinee), std::move(arms));
}

ExprPtr Parser::parseMatch()
{
	Token tok = this->peek();
	this->expect(TokenKind::MATCH, "Expected 'match' at the start of a match expression");

	bool hasParens = this->match(TokenKind::LPAREN);
	bool prevSuppress = this->suppressStructCreate;
	if (!hasParens) this->suppressStructCreate = true;
	ExprPtr scrutinee = this->parseExpression();
	this->suppressStructCreate = prevSuppress;
	if (hasParens)
	{
		this->expect(TokenKind::RPAREN, "Expected ')' after match expression");
	}

	this->expect(TokenKind::LBRACE, "Expected '{' for opening match body");

	std::vector<MatchArm> arms;

	while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
	{
		MatchPattern pattern = MatchPattern::wildcard();

		bool isLiteralStart =
			this->check(TokenKind::LIT_INT) || this->check(TokenKind::LIT_FLOAT) ||
			this->check(TokenKind::LIT_CHAR) || this->check(TokenKind::LIT_STRING) ||
			this->check(TokenKind::LIT_BOOL) ||
			(this->check(TokenKind::SUB) &&
			 (this->peekAt(1).getKind() == TokenKind::LIT_INT ||
			  this->peekAt(1).getKind() == TokenKind::LIT_FLOAT));

		// 1. Wildcard '_' or a literal pattern (1, 'a', "x", true, -1)
		if (isLiteralStart)
		{
			pattern = MatchPattern::literalPattern(this->parseUnary());
		}
		else if (this->check(TokenKind::IDENTIFIER) && this->peek().getWord() == "_")
		{
			this->consume();
			pattern = MatchPattern::wildcard();
		}
		else
		{
			// 2. Motif de variante : Error, Test::Error, IsHuman(test), Test::IsHuman(test, _)
			Token firstIdent = this->expect(TokenKind::IDENTIFIER, "Expected variant pattern or '_' in match arm");
			std::optional<std::string> enumName = std::nullopt;
			std::string variantName = firstIdent.getWord();

			if (this->match(TokenKind::COLON_COLON))
			{
				enumName = variantName;
				variantName = this->expect(TokenKind::IDENTIFIER, "Expected variant name after '::'").getWord();
			}

			std::vector<std::string> bindings;
			if (this->match(TokenKind::LPAREN))
			{
				if (!this->check(TokenKind::RPAREN))
				{
					do {
						if (this->check(TokenKind::RPAREN))
							break;
						Token bindTok = this->expect(TokenKind::IDENTIFIER, "Expected binding name or '_' in variant pattern");
						bindings.push_back(bindTok.getWord());
					} while (this->match(TokenKind::COMMA));
				}
				this->expect(TokenKind::RPAREN, "Expected ')' after pattern bindings");
			}

			pattern = MatchPattern::variant(std::move(variantName), std::move(bindings), std::move(enumName));
		}

		// Garde optionnelle : ex. IsHuman(age) if age >= 18 => ...
		std::optional<ExprPtr> guard = std::nullopt;
		if (this->match(TokenKind::IF))
		{
			guard = this->parseExpression();
		}

		this->expect(TokenKind::FAT_ARROW, "Expected '=>' after match pattern");

		ExprPtr armBody;
		if (this->check(TokenKind::LBRACE))
		{
			armBody = this->parseBlock();
		}
		else
		{
			armBody = this->parseExpression();
			if (armBody && armBody->requiresSemicolon() && !this->check(TokenKind::RBRACE))
			{
				this->match(TokenKind::SEMI);
			}
		}

		this->match(TokenKind::COMMA); // Virgule optionnelle entre les bras

		arms.emplace_back(std::move(pattern), std::move(armBody), std::move(guard));
	}

	this->expect(TokenKind::RBRACE, "Expected '}' at end of match body");

	return makeNode<MatchExpr>(tok, std::move(scrutinee), std::move(arms));
}

//----------------------//
//-- Parsing Function --//
//----------------------//
static bool skipGenericArgsLookahead(const std::vector<Token>& tokens, size_t base, size_t& offset)
{
	if (base + offset >= tokens.size() || tokens[base + offset].getKind() != TokenKind::LT) return true;
	int depth = 0;
	while (base + offset < tokens.size()) {
		TokenKind k = tokens[base + offset].getKind();
		if (k == TokenKind::LT) depth++;
		else if (k == TokenKind::GT) {
			depth--;
			offset++;
			if (depth == 0) return true;
			continue;
		} else if (k == TokenKind::END_OF_FILE || k == TokenKind::SEMI ||
		           k == TokenKind::LBRACE || k == TokenKind::RBRACE) {
			return false;
		}
		offset++;
	}
	return false;
}

bool Parser::parseIsVarDeclRef()
{
	size_t offset = 1;

	if (this->peekAt(offset).getKind() == TokenKind::MUT) offset++;

	bool hasType = (this->peekAt(offset).getKind() == TokenKind::IDENTIFIER);
	if (!hasType) return false;
	offset++;
	if (!skipGenericArgsLookahead(this->tokens, this->idx, offset)) return false;

	while (this->peekAt(offset).getKind() == TokenKind::LBRACKET)
	{
		offset++;

		while (this->peekAt(offset).getKind() != TokenKind::RBRACKET && 
				this->peekAt(offset).getKind() != TokenKind::END_OF_FILE)
		{
			offset++;
		}

		if (this->peekAt(offset).getKind() == TokenKind::RBRACKET)
		{
			offset++;
		}
	}

	bool hasName = (this->peekAt(offset).getKind() == TokenKind::IDENTIFIER);

	return hasName;
}

bool Parser::parseIsVarDecl()
{
	size_t index = 0;

	if (this->peekAt(index).getKind() == TokenKind::CONST) {
		index++;
	}

	// 1. The "type" is an identifier (e.g., int, i32, str, Human)
	if (this->peekAt(index).getKind() != TokenKind::IDENTIFIER) {
		return false;
	}
	index++;

	// 1b. Optional generic arguments: Test<i32> x
	if (!skipGenericArgsLookahead(this->tokens, this->idx, index)) return false;

	// 2. Optional: array brackets as part of the type (e.g., int[] or int[10])
	while (this->peekAt(index).getKind() == TokenKind::LBRACKET) {
		index++;
		while (this->peekAt(index).getKind() != TokenKind::RBRACKET && 
				this->peekAt(index).getKind() != TokenKind::END_OF_FILE) {
			index++;
		}
		if (this->peekAt(index).getKind() == TokenKind::RBRACKET) {
			index++;
		}
	}

	// 3. The variable name must also be an identifier (e.g., agePtr, h)
	if (this->peekAt(index).getKind() != TokenKind::IDENTIFIER) {
		return false;
	}
	index++;

	// 4. Confirm it's a declaration by checking for '=', ';', or ':' in a for-each header
	TokenKind nextKind = this->peekAt(index).getKind();
	return (nextKind == TokenKind::ASSIGN || nextKind == TokenKind::SEMI || nextKind == TokenKind::COLON);
}

ExprPtr Parser::parseExtern()
{
	Token externTok = this->consume(); // consume TokenKind::EXTERN
	std::optional<std::string> abi;
	if (this->check(TokenKind::LIT_STRING))
	{
		abi = this->consume().getWord(); // e.g. "C"
	}

	if (this->match(TokenKind::LBRACE))
	{
		auto block = std::make_unique<Block>();
		block->line = externTok.getLine();
		block->col = externTok.getColumn();

		while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
		{
			block->expressions.push_back(this->parseFunction(std::nullopt, true, false, abi));
			this->expect(TokenKind::SEMI, "Expected ';' after extern function declaration");
		}

		this->expect(TokenKind::RBRACE, "Expected '}' at end of extern block");
		return block;
	}

	if (this->check(TokenKind::FN))
	{
		ExprPtr fnDecl = this->parseFunction(std::nullopt, true, false, abi);
		this->expect(TokenKind::SEMI, "Expected ';' after extern function declaration");
		return fnDecl;
	}

	std::string error = this->generateError(
		this->peek().getKind(),
		"Expected '{' or 'fn' after 'extern'"
	);
	std::cerr << error;
	throw std::runtime_error(error);
}

ExprPtr Parser::parseFunction(std::optional<Token> visib, bool isExtern, bool isExport, std::optional<std::string> abi,
	bool isMut, bool isMethod, bool signatureOnly)
{
	if (this->check(TokenKind::FN))
		this->consume(); // consume TokenKind::FN when present

	bool isPublic = isMethod
		? (!visib.has_value() || visib->getKind() == TokenKind::PUBLIC)
		: (visib.has_value() && visib->getKind() == TokenKind::PUBLIC);

	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected identifier as name");
	std::string name = nameTok.getWord();

	// Optional generic type parameters: fn PrintType<t>(...)
	std::vector<std::string> typeParams;
	if (this->match(TokenKind::LT))
	{
		do {
			Token tpTok = this->expect(TokenKind::IDENTIFIER, "Expected type parameter name");
			typeParams.push_back(tpTok.getWord());
		} while (this->match(TokenKind::COMMA));
		this->expect(TokenKind::GT, "Expected '>' after type parameters");
	}

	std::vector<Parameter> params;
	this->expect(TokenKind::LPAREN, "Expected a '(' for opening function params");

	if (!this->check(TokenKind::RPAREN))
	{
		do
		{
			// Bare receiver parameter: `fn Foo(self, ...)`.
			if (this->check(TokenKind::IDENTIFIER) && this->peek().getWord() == "self" &&
				(this->peekAt(1).getKind() == TokenKind::COMMA || this->peekAt(1).getKind() == TokenKind::RPAREN))
			{
				Token selfTok = this->consume();
				TypeDesc selfType;
				selfType.type = DataType::Custom;
				selfType.customTypeName = "self";
				params.emplace_back(selfTok.getWord(), std::move(selfType), false, false, std::nullopt);
				continue;
			}

			TypeDesc ptype = this->parseTypeDesc(true);
			bool pMut = ptype.isMutable;
			bool pRef = ptype.isReference;

			Token pnameTok = this->expect(TokenKind::IDENTIFIER, "Expected name for the param");

			if (pnameTok.getWord() == "self")
			{
				std::string error = this->generateError(
					pnameTok.getKind(),
					"Do not write a typed 'self' parameter. Write 'mut fn' for a mutable method or 'fn' for a read-only method"
				);
				this->failed = true;
				printParseError(error);
				throw std::runtime_error(error);
			}

			std::optional<ExprPtr> defaultVal = std::nullopt;
			if (this->match(TokenKind::ASSIGN))
			{
				defaultVal = this->parseExpression();
			}

			params.emplace_back(pnameTok.getWord(), std::move(ptype), pMut, pRef, std::move(defaultVal));
		}
		while (this->match(TokenKind::COMMA));
	}

	this->expect(TokenKind::RPAREN, "Expected a ')' for closing function params");

	TypeDesc returnType;
	returnType.type = DataType::Void;

	if (this->match(TokenKind::RETURN_TYPE))
	{
		returnType = this->parseTypeDesc(true);
	}

	ExprPtr body = nullptr;
	if (signatureOnly)
	{
		if (this->check(TokenKind::LBRACE))
			body = this->parseBlock();
	}
	else if (!isExtern)
	{
		body = this->parseBlock();
	}

	return makeNode<FunctionDeclExpr>(
			nameTok,
			std::move(name),
			std::move(params),
			std::move(returnType),
			std::move(body),
			isPublic,
			false,
			isExtern,
			isExport,
			std::move(abi),
			std::move(typeParams),
			isMut
			);
}

//------------------//
//-- Parsing body --//
//------------------//

ExprPtr Parser::parseBlock()
{
	std::vector<ExprPtr> expressions;

	if (this->match(TokenKind::LBRACE))
	{
		while (!this->check(TokenKind::RBRACE) && !this->isAtEnd())
		{
			try {
				// Parse statement/expression
				ExprPtr expr = this->parseExpression();


				if (expr != nullptr) {
					bool requiresSemi = expr->requiresSemicolon();

					expressions.push_back(std::move(expr));

					if (requiresSemi && !this->check(TokenKind::RBRACE)) {
						this->expect(TokenKind::SEMI, "Expected ';' after statement");
					}
				}
			} catch (const std::exception& e) {
				this->failed = true;
				this->synchronize();
			}
		}
		this->expect(TokenKind::RBRACE, "Expected '}' at end of block");
	}
	else
	{
		try {
			ExprPtr expr = this->parseExpression();
			bool isYield = dynamic_cast<YieldExpr*>(expr.get()) != nullptr;
			bool requiresSemi = (expr != nullptr) ? expr->requiresSemicolon() : false;

			if (expr != nullptr)
				expressions.push_back(std::move(expr));

			if (!isYield && requiresSemi) {
				this->expect(TokenKind::SEMI, "Expected ';' after statement");
			}
		} catch (const std::exception& e) {
			this->failed = true;
			this->synchronize();
		}
	}

	return std::make_unique<Block>(std::move(expressions));
}

//------------------------//
//-- Parsing expression --//
//------------------------//

ExprPtr Parser::parseExpression()
{
	if (this->check(TokenKind::IF))
		return this->parseIf();

	if (this->check(TokenKind::RETURN))
		return this->parseReturn();

	if (this->check(TokenKind::YIELD))
		return this->parseYield();

	if (this->check(TokenKind::WHILE))
		return this->parseWhile();

	if (this->check(TokenKind::FOR))
		return this->parseFor();

	if (this->check(TokenKind::LOOP))
		return this->parseLoop();

	if (this->check(TokenKind::BREAK)) {
		Token tok = this->consume();
		return makeNode<BreakExpr>(tok);
	}

	if (this->check(TokenKind::CONTINUE)) {
		Token tok = this->consume();
		return makeNode<ContinueExpr>(tok);
	}

	if (this->check(TokenKind::AND)) {
		if (this->parseIsVarDeclRef())
			return this->parseVarDecl();
		return this->parseBorrow();
	}
	
	if (this->check(TokenKind::SWITCH))
		return this->parseSwitch();

	if (this->check(TokenKind::MATCH))
		return this->parseMatch();

	if (this->parseIsVarDecl()) {
		return this->parseVarDecl();
	}

	return this->parseAssignement();
}

//---------------------------//
//-- Parsing If expression --//
//---------------------------//

ExprPtr Parser::parseIf()
{
	Token tok = this->peek();
	this->expect(TokenKind::IF, "Expected 'if' at the start of an if expression");
	this->expect(TokenKind::LPAREN, "Expected '(' for opening condition");
	ExprPtr condition = this->parseExpression();
	this->expect(TokenKind::RPAREN, "Expected ')' for closing condition");

	ExprPtr ifBranch = this->parseBlock(); 
	std::optional<ExprPtr> elseBranch = std::nullopt;

	if (this->match(TokenKind::ELSE)) {
		if (this->check(TokenKind::IF)) {
			elseBranch = this->parseIf();
		} else {
			elseBranch = this->parseBlock(); 
		}
	}

	return makeNode<IfExpr>(tok, std::move(condition), std::move(ifBranch), std::move(elseBranch));
}

ExprPtr Parser::parseYield()
{
	Token tok = this->peek();
	this->consume(); // consume TokenKind::RETURN

	ExprPtr value = this->parseExpression();

	return makeNode<YieldExpr>(tok, std::move(value));
}
//------------------------------//
//-- Parsing While expression --//
//------------------------------//

ExprPtr Parser::parseWhile()
{
	Token tok = this->peek();
	this->expect(TokenKind::WHILE, "Expected 'while' at the start of a while expression");
	this->expect(TokenKind::LPAREN, "Expected '(' for opening condition");
	ExprPtr condition = this->parseExpression();
	this->expect(TokenKind::RPAREN, "Expected ')' for closing condition");

	ExprPtr loopBranch = this->parseBlock(); 

	return makeNode<WhileExpr>(tok, std::move(condition), std::move(loopBranch));
}

ExprPtr Parser::parseFor()
{
	Token tok = this->peek();
	this->expect(TokenKind::FOR, "Expected 'for' at the start of a for expression");
	this->expect(TokenKind::LPAREN, "Expected '(' after 'for'");

	ExprPtr itemDecl = this->parseExpression();
	this->expect(TokenKind::COLON, "Expected ':' in for-each loop");
	ExprPtr iterable = this->parseExpression();

	this->expect(TokenKind::RPAREN, "Expected ')' after for-each header");
	ExprPtr body = this->parseBlock();

	return makeNode<ForExpr>(tok, std::move(itemDecl), std::move(iterable), std::move(body));
}

ExprPtr Parser::parseLoop()
{
	Token tok = this->peek();
	this->expect(TokenKind::LOOP, "Expected 'loop' keyword");
	ExprPtr body = this->parseBlock();
	return makeNode<LoopExpr>(tok, std::move(body));
}

//---------------------//
//-- Parsing Fn Call --//
//---------------------//

ExprPtr Parser::parseCallExpr(ExprPtr callee)
{
	Token tok = this->peekAt(-2);
	std::vector<ExprPtr> args;

	if (!this->check(TokenKind::RPAREN)) {
		do {
			args.push_back(this->parseExpression());
		} while (this->match(TokenKind::COMMA));
	}

	this->expect(TokenKind::RPAREN, "Expected ')' after function arguments");

	return makeNode<CallExpr>(tok ,std::move(callee), std::move(args));
}

//-------------------------//
//-- Parsing Return expr --//
//-------------------------//

ExprPtr Parser::parseReturn()
{
	Token tok = this->peek();
	this->consume(); // consume TokenKind::RETURN
	std::optional<ExprPtr> value = std::nullopt;

	if (!this->check(TokenKind::SEMI))
		value = this->parseExpression();

	return makeNode<ReturnExpr>(tok, std::move(value));
}

//---------------------------//
//-- Parsing Variable Decl --//
//---------------------------//

ExprPtr Parser::parseVarDecl()
{
	Token startTok = this->peek();
	bool isConst = this->match(TokenKind::CONST);
	TypeDesc desc = this->parseTypeDesc(true);

	// Parse Variable Name Identifier (e.g. t, x, my_var)
	Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected variable name");

	// Parse Optional Initializer (= ...)
	ExprPtr initExpr = nullptr;
	if (this->match(TokenKind::ASSIGN))
	{
		initExpr = this->parseExpression();
	}

	return makeNode<VarDeclExpr>(startTok, nameTok, std::move(desc), std::move(initExpr), isConst);
}

ExprPtr Parser::parseBorrow()
{
	Token tok = this->peek();
	this->consume(); // Removal of &
	bool isMut = this->match(TokenKind::MUT); 

	auto expr = this->parseExpression();

	return makeNode<BorrowExpr>(tok, std::move(expr), isMut);

}

ExprPtr Parser::parseAssignement()
{
	ExprPtr target = this->parseOr();

	Token symbolAssign = this->peek(); 

	switch (symbolAssign.getKind()) {
		case TokenKind::ASSIGN: {
									Token assignTok = this->consume();
									ExprPtr val = this->parseAssignement();
									return makeNode<AssignExpr>(assignTok, std::move(target), std::move(val), AssignKind::Assign);
								}

		case TokenKind::ADD_ASSIGN:
		case TokenKind::SUB_ASSIGN:
		case TokenKind::MUL_ASSIGN:
		case TokenKind::DIV_ASSIGN: {
										Token opTok = this->consume();

										BinaryOp op;
										switch (symbolAssign.getKind()) {
											case TokenKind::ADD_ASSIGN: op = BinaryOp::Add; break;
											case TokenKind::SUB_ASSIGN: op = BinaryOp::Sub; break;
											case TokenKind::MUL_ASSIGN: op = BinaryOp::Mul; break;
											case TokenKind::DIV_ASSIGN: op = BinaryOp::Div; break;
											default: break;
										}

										ExprPtr val = this->parseAssignement();

										ExprPtr rhs = std::make_unique<BinaryExpr>(op, target->clone(), std::move(val));
										return makeNode<AssignExpr>(opTok, std::move(target), std::move(rhs), AssignKind::Assign); 
									}

		default:
									return target;
	}
}

ExprPtr Parser::parseOr()
{
	auto expr = this->parseAnd();
	while (this->match(TokenKind::OR))
		expr = std::make_unique<BinaryExpr>(BinaryOp::Or, std::move(expr), this->parseAnd());

	return expr;
}

ExprPtr Parser::parseAnd()
{
	auto expr = this->parseEquality();
	while (this->check(TokenKind::DOUBLE_AND) || this->check(TokenKind::AND))
	{
		BinaryOp op = BinaryOp::And;
		if (this->match(TokenKind::DOUBLE_AND))
			op = BinaryOp::And;
		else if (this->match(TokenKind::AND))
			op = BinaryOp::BitAnd;

		expr = std::make_unique<BinaryExpr>(op, std::move(expr), this->parseEquality());
	}

	return expr;
}

ExprPtr Parser::parseEquality()
{
	auto expr = this->parseComparison();
	while (this->check(TokenKind::EQ) || this->check(TokenKind::NE))
	{
		BinaryOp op = BinaryOp::Eq;
		if (this->match(TokenKind::NE)) 
			op = BinaryOp::Ne;
		else 
			this->consume();

		expr = std::make_unique<BinaryExpr>(op, std::move(expr), this->parseComparison());
	}

	return expr;
}

static bool peekRelOp(TokenKind k, BinaryOp &op) {
	switch (k) {
		case TokenKind::LT:
			op = BinaryOp::Lt;
			return true;
		case TokenKind::GT:
			op = BinaryOp::Gt;
			return true;
		case TokenKind::LE:
			op = BinaryOp::Le;
			return true;
		case TokenKind::GE:
			op = BinaryOp::Ge;
			return true;
		default:
			return false;
	}
}

ExprPtr Parser::parseComparison() {
	auto expr = this->parseAdditive();

	BinaryOp op;
	while (peekRelOp(this->peek().getKind(), op)) {
		this->consume();
		auto rhs = this->parseAdditive();
		expr = std::make_unique<BinaryExpr>(op, std::move(expr), std::move(rhs));
	}

	return expr;
}

ExprPtr Parser::parseAdditive()
{
	auto expr = this->parseMultiplicative();

	while (this->check(TokenKind::ADD) || this->check(TokenKind::SUB))
	{
		BinaryOp op = BinaryOp::Add;
		if (this->match(TokenKind::SUB)) 
			op = BinaryOp::Sub;
		else 
			this->consume();

		auto rhs = this->parseMultiplicative();
		expr = std::make_unique<BinaryExpr>(op, std::move(expr), std::move(rhs));
	}

	return expr;
}

ExprPtr Parser::parseMultiplicative()
{
	auto expr = this->parseUnary();
	while (true)
	{
		BinaryOp op;

		if (this->match(TokenKind::PROD))
			op = BinaryOp::Mul;
		else if (this->match(TokenKind::POWER))
			op = BinaryOp::Power;
		else if (this->match(TokenKind::DIV))
			op = BinaryOp::Div;
		else if (this->match(TokenKind::MOD))
			op = BinaryOp::Mod;
		else
			break;

		expr = std::make_unique<BinaryExpr>(op, std::move(expr), this->parseUnary());
	}

	return expr;
}

//----------------------------------//
//-- Primary & Postfix Expression --//
//----------------------------------//

ExprPtr Parser::parseUnary()
{
	if (this->match(TokenKind::NOT))
		return std::make_unique<UnaryExpr>(UnaryOp::Not, this->parseUnary());
	if (this->match(TokenKind::SUB))
		return std::make_unique<UnaryExpr>(UnaryOp::Negate, this->parseUnary());

	if (this->match(TokenKind::AND)) {
		bool isMut = this->match(TokenKind::MUT);
		return std::make_unique<BorrowExpr>(this->parseUnary(), isMut);
	}

	ExprPtr expr = this->parsePrimary();
	return this->parsePostfix(std::move(expr));
}

TokenKind Parser::genericArgsNextKind() const
{
	if (this->peek().getKind() != TokenKind::LT) return TokenKind::END_OF_FILE;
	int depth = 0;
	for (size_t i = this->idx; i < this->tokens.size(); ++i) {
		TokenKind k = this->tokens[i].getKind();
		if (k == TokenKind::LT) {
			depth++;
		} else if (k == TokenKind::GT) {
			depth--;
			if (depth == 0) {
				return i + 1 < this->tokens.size()
					? this->tokens[i + 1].getKind()
					: TokenKind::END_OF_FILE;
			}
		} else if (k == TokenKind::END_OF_FILE || k == TokenKind::SEMI) {
			return TokenKind::END_OF_FILE;
		}
	}
	return TokenKind::END_OF_FILE;
}

ExprPtr Parser::parsePostfix(ExprPtr expr)
{
	// Lookahead: IDENTIFIER ( '[' ... ']' )+ IDENTIFIER  -> a typed array argument.
	// This can't be a normal expression ('a[i] b' is never valid), so it's unambiguous.
	auto isTypedArrayArg = [this]() -> bool {
		int o = 0;
		if (this->peekAt(o).getKind() != TokenKind::IDENTIFIER) return false;
		o++;
		if (this->peekAt(o).getKind() != TokenKind::LBRACKET) return false;
		while (this->peekAt(o).getKind() == TokenKind::LBRACKET) {
			o++;
			while (this->peekAt(o).getKind() != TokenKind::RBRACKET &&
					this->peekAt(o).getKind() != TokenKind::END_OF_FILE) o++;
			if (this->peekAt(o).getKind() != TokenKind::RBRACKET) return false;
			o++;
		}
		return this->peekAt(o).getKind() == TokenKind::IDENTIFIER;
	};

	while (true) {
		// 0. Generic use: Test<i32>::Variant, Test<i32>{ ... } or Fn<i32>(...)
		if (this->check(TokenKind::LT)) {
			TokenKind after = this->genericArgsNextKind();
			if (after == TokenKind::COLON_COLON || after == TokenKind::LBRACE) {
				if (auto* id = dynamic_cast<IdentifierExpr*>(expr.get())) {
					id->typeArgs = this->parseTypeArguments();
					continue;
				}
			} else if (after == TokenKind::LPAREN && dynamic_cast<IdentifierExpr*>(expr.get())) {
				Token tok = this->peek();
				auto typeArgs = this->parseTypeArguments();
				this->expect(TokenKind::LPAREN, "Expected '(' after type arguments");
				std::vector<ExprPtr> args;
				if (!this->check(TokenKind::RPAREN)) {
					do {
						args.push_back(this->parseExpression());
					} while (this->match(TokenKind::COMMA));
				}
				this->expect(TokenKind::RPAREN, "Expected ')' after function arguments");
				expr = makeNode<GenericCallExpr>(tok, std::move(expr), std::move(typeArgs), std::move(args));
				continue;
			}
		}

		// 1. Array Indexing
		if (this->check(TokenKind::LBRACKET)) {
			std::vector<ExprPtr> indices;
			do {
				this->consume(); // Consume '['
				indices.push_back(this->parseExpression());
				this->expect(TokenKind::RBRACKET, "Expected ']' after array index");
			} while (this->check(TokenKind::LBRACKET));

			expr = std::make_unique<ArrayIndexExpr>(std::move(expr), std::move(indices));
			continue;
		}

		// 2. Member Access
		if (this->match(TokenKind::DOT)) {
			Token prop = this->expect(TokenKind::IDENTIFIER, "Expected property or member name after '.'");
			expr = std::make_unique<MemberAccessExpr>(std::move(expr), prop.getWord());
			continue;
		}

		// 3. Function Call
		if (this->match(TokenKind::LPAREN)) {
			expr = this->parseCallExpr(std::move(expr));
			continue;
		}

		// 4. Structure/Class defining
		if (!this->suppressStructCreate && this->match(TokenKind::LBRACE)){
			std::vector<ExprPtr> args;
			if (!this->check(TokenKind::RBRACE))
			{
				do {
					if (this->check(TokenKind::IDENTIFIER) && this->peek().getWord() == "_") {
						Token skipTok = this->consume();
						args.push_back(makeNode<IdentifierExpr>(skipTok, "_"));
					} else if (isTypedArrayArg()) {
						// Typed array argument: Tile[20][20] map  (or Tile[?][?] map)
						Token typeTok = this->peek();
						TypeDesc desc = this->parseTypeDesc(true);

						Token nameTok = this->expect(TokenKind::IDENTIFIER, "Expected name after array type");
						std::optional<ExprPtr> initExpr = std::nullopt;
						if (this->match(TokenKind::ASSIGN))
						{
							initExpr = this->parseExpression();
						}
						args.push_back(makeNode<ArrayAllocExpr>(typeTok, std::move(desc), nameTok.getWord(), std::move(initExpr)));
					} else {
						args.push_back(this->parseExpression());
					}
				} while (this->match(TokenKind::COMMA));
			}
			this->expect(TokenKind::RBRACE, "Expected '}' after structure arguments");
			expr = std::make_unique<StructCreateExpr>(std::move(expr), std::move(args));
			continue;
		}

		if (this->match(TokenKind::COLON_COLON)) {
			Token variantTok = this->expect(TokenKind::IDENTIFIER, "Expected variant or member name after '::'");

			// Optional: if variants can take payload values like Result::Ok(x)
			if (this->match(TokenKind::LPAREN)) {
				ExprPtr scopeExpr = makeNode<EnumGetExpr>(variantTok, std::move(expr), variantTok.getWord());
				expr = this->parseCallExpr(std::move(scopeExpr));
				continue;
			}

			expr = makeNode<EnumGetExpr>(variantTok, std::move(expr), variantTok.getWord());
			continue;
		}

		// 5. Postfix Increment
		if (this->match(TokenKind::INCREMENT)) {
			expr = std::make_unique<PostfixExpr>(PostfixOp::Increment, std::move(expr));
			continue;
		}

		// 6. Postfix Decrement
		if (this->match(TokenKind::DECREMENT)) {
			expr = std::make_unique<PostfixExpr>(PostfixOp::Decrement, std::move(expr));
			continue;
		}

		// 7. Type Casting
		if (this->match(TokenKind::AS)) {
			TypeDesc targetType = this->parseTypeDesc(false);
			expr = std::make_unique<CastExpr>(std::move(expr), std::move(targetType));
			continue;
		}

		break;
	}

	return expr;
}

ExprPtr Parser::parsePrimary()
{
	if (this->match(TokenKind::LPAREN)) {
		auto expr = this->parseExpression();
		this->expect(TokenKind::RPAREN, "Expected ')' after parenthesized expression");
		return expr;
	}

	if (this->check(TokenKind::IDENTIFIER)) {
		Token tok = this->consume();
		return std::make_unique<IdentifierExpr>(tok.getWord());
	}

	if (this->check(TokenKind::LBRACE))
	{
		return this->parseArrayLiteral();
	}

	Token tok = this->consume();
	switch (tok.getKind()) {
		case TokenKind::LIT_INT:
			{
				std::string number = tok.getWord();
				NumericBase type = NumericBase::Decimal;
				if (number.rfind("0x", 0) == 0)
					type = NumericBase::Hexadecimal;
				else if (number.rfind("0b", 0) == 0)
					type = NumericBase::Binary;
				else if (number.rfind("0o", 0) == 0)
					type = NumericBase::Octal;

				return std::make_unique<LiteralExpr>(LiteralKind::Int, tok, type);
			}

		case TokenKind::LIT_CHAR:
			return std::make_unique<LiteralExpr>(LiteralKind::Char, tok);

		case TokenKind::LIT_FLOAT:
			return std::make_unique<LiteralExpr>(LiteralKind::Float, tok);

		case TokenKind::LIT_BOOL:
			return std::make_unique<LiteralExpr>(LiteralKind::Bool, tok);

		case TokenKind::LIT_STRING:
			{
				std::string merged = tok.getWord();
				while (this->check(TokenKind::LIT_STRING))
				{
					Token str = this->consume();
					merged += str.getWord();
				}

				Token res{TokenKind::LIT_STRING, merged, tok.getLine(), tok.getColumn()};
				return std::make_unique<LiteralExpr>(LiteralKind::Str, res);
			}

		default: {
					 std::string error = this->generateError(
							 tok.getKind(), 
							 "Unexpected token '" + tok.getWord() + "'"
							 );
					 this->failed = true;
					 printParseError(error);
					 throw std::runtime_error(error);
				 }
	}
}

ExprPtr Parser::parseArrayLiteral()
{
	Token tok = this->expect(TokenKind::LBRACE, "Expected '{' to start array initializer");
	std::vector<ExprPtr> elements;

	// Handle non-empty initializer list
	if (!this->check(TokenKind::RBRACE))
	{
		do
		{
			// Allow trailing commas (e.g., {1, 2, 3,})
			if (this->check(TokenKind::RBRACE))
			{
				break;
			}

			elements.push_back(this->parseExpression());

		} while (this->match(TokenKind::COMMA));
	}

	this->expect(TokenKind::RBRACE, "Expected '}' after array initializer list");

	return makeNode<ArrayLiteralExpr>(tok, std::move(elements));
}
