#pragma once
// The classes a Dalvik executable (classes.dex) defines, read from its header
// tables (dex format, "class_defs"), without loading it.
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <unordered_set>
#include <vector>

namespace venture::android::dex {
// Make declared components subclassable in a disposable ART image. The caller
// must update DEX header checksums if the return value is nonzero.
std::size_t allow_component_subclasses(std::span<std::uint8_t> bytes,
                                        const std::unordered_set<std::string>& descriptors);
// Type descriptors of the defined classes ("Lcom/example/Main;"). Throws for
// bytes that are not a dex file.
std::vector<std::string> classes(std::span<const std::uint8_t> dex);
// Each defined class with its superclass's descriptor (empty for none).
std::vector<std::pair<std::string, std::string>> class_parents(std::span<const std::uint8_t> dex);
}  // namespace venture::android::dex
