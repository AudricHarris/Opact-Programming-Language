#include "FileReader/FileReader.hpp"
#include <fstream>
#include <iostream>
#include <iterator>
#include <optional>
#include <string>

std::optional<std::string> readFile(const char *name) {
	std::ifstream file(name, std::ios::binary);
	if (!file.is_open()) {
		std::cerr << "Error: file '" << name << "' was not found or cannot be opened\n";
		return std::nullopt;
	}
	return std::string(std::istreambuf_iterator<char>(file),
			std::istreambuf_iterator<char>());
}
