// The stored xo configuration (config_dir()/config.json). The CLI and the
// editor extension both read it.
#pragma once

#include <filesystem>
#include <optional>
#include <string>

#include "protocol.hpp"

namespace xo {

std::filesystem::path config_file();

/// The configuration. An empty object when there is no file. Nothing when
/// the file is there but is not a JSON object.
std::optional<json> read_config();

/// The configuration for a reader: an empty object when the file is missing
/// or not valid.
json load_config();

/// The configuration for a change. Throws std::runtime_error when the file is
/// not valid, so a change never replaces settings that xo cannot read.
json load_config_for_change();

/// Writes the configuration to a temporary file, then renames it into place.
/// Throws std::runtime_error.
void save_config(const json &config);

/// The xo executable that the CLI stored ("xo_cli"), when it is still there.
std::optional<std::filesystem::path> stored_cli_path();

/// Stores the path of the xo executable ("xo_cli"). The editor dialog reads
/// it to write the xo path into installed skills. Does nothing when the value
/// is the same or the file is not valid. Errors are ignored.
void remember_cli_path(const std::filesystem::path &xo);

} // namespace xo
