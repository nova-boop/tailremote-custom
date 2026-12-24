#pragma once
#include "Json.h"
#include <optional>
#include <string>

namespace tv::cli {
int fail(const std::string& msg);
std::optional<JsonDoc> fetchStatus();
int emitStatus(const JsonDoc& statusDoc, bool includePeers);
int runStatus();
int runStart(std::optional<bool> launchAtLogin = std::nullopt);
int runStop();
} // namespace tv::cli
