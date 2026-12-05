#pragma once
#include "inferno/loader.h"

namespace inferno::runtime {
// Registers our replacements for the libSystem entry points that fixtures import.
void register_libsystem(loader::SymbolTable &table);
}
