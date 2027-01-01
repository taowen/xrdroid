// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
// The system's document picker where the host hands files out by address
// (Android's Storage Access Framework): the picks reach `done` as addresses
// that common/library/import.h's documents read. False where the host has
// none; the launcher then uses SDL's file dialogs, which give paths.
#include <functional>
#include <string>
#include <vector>

namespace venture::launcher {
// `done` runs on another thread, with nothing when the user cancelled.
bool pick_documents(bool folder, std::function<void(std::vector<std::string>)> done,
                    bool create_controls = false);
#ifdef __ANDROID__
bool write_controls_document(const std::string& uri, const std::string& json);

struct GameDataDir {
  std::string uri, name, location, path;
  bool accessible = true;
};
std::vector<GameDataDir> list_game_data_dirs();
bool add_game_data_dir(const std::string& uri);
bool remove_game_data_dir(const std::string& uri);
std::string find_game_data_dir(std::string_view package);
#endif
}  // namespace venture::launcher
