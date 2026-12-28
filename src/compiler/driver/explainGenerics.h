#pragma once

#include <string>

namespace bob {
class SourceFile;
}

namespace bob::sema {
class SemanticModel;
}

namespace bob::driver {

// A line for each generic class and extension the unit fills in: where it's first asked for, and the bytes of machine code it
// has in the unit's object file, largest first. Backs `bobc --explain-generics`. False, with `text` saying why, if the object
// file can't be read.
bool explainGenerics(const sema::SemanticModel& model, const SourceFile& file, const std::string& objectPath, std::string& text);

}
