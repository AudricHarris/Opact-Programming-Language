#pragma once
#include "Symbol.hpp"

class VarSymbol : public Symbol {
	public:
		VarSymbol(std::string name, std::shared_ptr<Type> type, bool isInitialized = false, bool isConst = false)
			: Symbol(std::move(name), type), isInitialized_(isInitialized), isConst_(isConst) {}

		SymbolKind getKind() const override { return SymbolKind::Variable; }

		bool isInitialized() const { return isInitialized_; }
		void markInitialized() { isInitialized_ = true; }
		bool isConst() const { return isConst_; }

	private:
		bool isInitialized_;
		bool isConst_; 
};
