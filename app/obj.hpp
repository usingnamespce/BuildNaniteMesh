#pragma once

#include "nanite/build.hpp"

#include <istream>

[[nodiscard]] nanite::Mesh read_obj(std::istream& input);
