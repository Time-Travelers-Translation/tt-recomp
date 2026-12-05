#pragma once

#include <filesystem>

struct SDL_Surface;

namespace tt {

// The application icon, made from the game's own PSP icon (PSP_GAME/ICON0.PNG: the TIME TRAVELERS logo and emblem,
// 144x80 on white). Game data is not stored in the repository, so the icon is built from the extracted disc: the
// logo is cropped to its drawn part, centred on a white square with a small margin and scaled.

// RGBA square icon of `size` pixels, or nullptr when the file cannot be read. Free with SDL_DestroySurface.
[[nodiscard]] SDL_Surface *load_game_icon(const std::filesystem::path &icon0_png, int size);

// Writes a Windows .ico holding PNG-compressed 256, 64, 48, 32 and 16 pixel images (Windows Vista and later read PNG
// icon entries). Returns false when the source cannot be read or the file cannot be written.
[[nodiscard]] bool write_game_icon_ico(const std::filesystem::path &icon0_png, const std::filesystem::path &ico);

} // namespace tt
