#include "tt_icon.hpp"

#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <fstream>
#include <vector>

namespace tt {
namespace {

// The logo's drawn part: pixels that are not (near) white.
SDL_Rect content_bounds(SDL_Surface *rgba) {
    int x0 = rgba->w, y0 = rgba->h, x1 = -1, y1 = -1;
    for (int y = 0; y < rgba->h; ++y) {
        const auto *row = static_cast<const std::uint8_t *>(rgba->pixels) + static_cast<std::size_t>(y) * rgba->pitch;
        for (int x = 0; x < rgba->w; ++x) {
            const std::uint8_t *p = row + x * 4;
            if (p[3] > 16 && (p[0] < 240 || p[1] < 240 || p[2] < 240)) {
                x0 = std::min(x0, x);
                y0 = std::min(y0, y);
                x1 = std::max(x1, x);
                y1 = std::max(y1, y);
            }
        }
    }
    if (x1 < x0 || y1 < y0) return {0, 0, rgba->w, rgba->h};
    return {x0, y0, x1 - x0 + 1, y1 - y0 + 1};
}

} // namespace

SDL_Surface *load_game_icon(const std::filesystem::path &icon0_png, int size) {
    SDL_Surface *loaded = SDL_LoadPNG(icon0_png.string().c_str());
    if (loaded == nullptr) return nullptr;
    SDL_Surface *rgba = SDL_ConvertSurface(loaded, SDL_PIXELFORMAT_RGBA32);
    SDL_DestroySurface(loaded);
    if (rgba == nullptr) return nullptr;

    const SDL_Rect bounds = content_bounds(rgba);
    const int side = std::max(bounds.w, bounds.h) + std::max(bounds.w, bounds.h) / 12;
    SDL_Surface *square = SDL_CreateSurface(side, side, SDL_PIXELFORMAT_RGBA32);
    if (square == nullptr) {
        SDL_DestroySurface(rgba);
        return nullptr;
    }
    SDL_FillSurfaceRect(square, nullptr, SDL_MapSurfaceRGBA(square, 255, 255, 255, 255));
    SDL_Rect destination{(side - bounds.w) / 2, (side - bounds.h) / 2, bounds.w, bounds.h};
    SDL_BlitSurface(rgba, &bounds, square, &destination);
    SDL_DestroySurface(rgba);

    SDL_Surface *scaled = SDL_ScaleSurface(square, size, size, SDL_SCALEMODE_LINEAR);
    SDL_DestroySurface(square);
    return scaled;
}

bool write_game_icon_ico(const std::filesystem::path &icon0_png, const std::filesystem::path &ico) {
    constexpr std::array<int, 5> kSizes{256, 64, 48, 32, 16};
    std::vector<std::vector<std::uint8_t>> images;
    for (const int size : kSizes) {
        SDL_Surface *icon = load_game_icon(icon0_png, size);
        if (icon == nullptr) return false;
        SDL_IOStream *stream = SDL_IOFromDynamicMem();
        const bool saved = stream != nullptr && SDL_SavePNG_IO(icon, stream, false);
        SDL_DestroySurface(icon);
        if (!saved) {
            if (stream != nullptr) SDL_CloseIO(stream);
            return false;
        }
        const Sint64 length = SDL_GetIOSize(stream);
        const auto *data = static_cast<const std::uint8_t *>(SDL_GetPointerProperty(
            SDL_GetIOProperties(stream), SDL_PROP_IOSTREAM_DYNAMIC_MEMORY_POINTER, nullptr));
        if (data == nullptr || length <= 0) {
            SDL_CloseIO(stream);
            return false;
        }
        images.emplace_back(data, data + length);
        SDL_CloseIO(stream);
    }

    std::ofstream out(ico, std::ios::binary | std::ios::trunc);
    if (!out) return false;
    const auto u16 = [&](std::uint16_t v) { out.put(static_cast<char>(v & 0xFF)).put(static_cast<char>(v >> 8)); };
    const auto u32 = [&](std::uint32_t v) {
        for (int i = 0; i < 4; ++i) out.put(static_cast<char>((v >> (8 * i)) & 0xFF));
    };
    // ICONDIR, then one ICONDIRENTRY per image, then the PNG files.
    u16(0);
    u16(1);
    u16(static_cast<std::uint16_t>(images.size()));
    std::uint32_t offset = 6u + 16u * static_cast<std::uint32_t>(images.size());
    for (std::size_t i = 0; i < images.size(); ++i) {
        const int size = kSizes[i];
        out.put(static_cast<char>(size >= 256 ? 0 : size)); // 0 means 256
        out.put(static_cast<char>(size >= 256 ? 0 : size));
        out.put(0); // palette colours
        out.put(0); // reserved
        u16(1);     // colour planes
        u16(32);    // bits per pixel
        u32(static_cast<std::uint32_t>(images[i].size()));
        u32(offset);
        offset += static_cast<std::uint32_t>(images[i].size());
    }
    for (const auto &image : images) out.write(reinterpret_cast<const char *>(image.data()), image.size());
    return static_cast<bool>(out);
}

} // namespace tt
