#pragma once

namespace bob::tooling {

// Raised when the public headers change incompatibly.
inline constexpr int kApiVersion = 1;

const char* bobVersion();
// 16 hex digits made from the front end's sources: two builds with the same one read bob the same way.
// `bobc --version` prints it.
const char* frontEndId();

}
