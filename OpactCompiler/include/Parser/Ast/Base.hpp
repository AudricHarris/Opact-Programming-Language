#ifndef AST_BASE_HPP
#define AST_BASE_HPP

#include <memory>
#include <optional>
#include <vector>

// Forward declarations for AST Visitor Pattern
struct ASTVisitor;

//--------------------------//
//-- Base Node Definition --//
//--------------------------//

struct Expression {
	size_t line = 0;
	size_t col = 0;

	virtual ~Expression() = default;
	virtual void accept(ASTVisitor& visitor) = 0;
	[[nodiscard]] virtual std::unique_ptr<Expression> clone() const = 0;
	[[nodiscard]] virtual bool requiresSemicolon() const { return true; }
};

using ExprPtr = std::unique_ptr<Expression>;

// Helper function to safely clone optional ExprPtr
inline std::optional<ExprPtr> cloneOptional(const std::optional<ExprPtr>& expr) {
	if (!expr.has_value() || !*expr) return std::nullopt;
	return (*expr)->clone();
}

// Helper function to clone vectors of ExprPtr
inline std::vector<ExprPtr> cloneVector(const std::vector<ExprPtr>& vec) {
	std::vector<ExprPtr> copy;
	copy.reserve(vec.size());
	for (const auto& item : vec) {
		if (item) copy.push_back(item->clone());
	}
	return copy;
}

#endif // AST_BASE_HPP
