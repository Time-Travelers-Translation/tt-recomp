// tt_make_icon <PSP_GAME/ICON0.PNG> <out.ico>: builds TTNative.exe's icon from the game's own PSP icon at build time
// (see host/tt_icon.hpp), so no game artwork has to live in the repository.
#include "tt_icon.hpp"

#include <iostream>

int main(int argc, char **argv) {
    if (argc != 3) {
        std::cerr << "usage: tt_make_icon <ICON0.PNG> <out.ico>\n";
        return 2;
    }
    if (!tt::write_game_icon_ico(argv[1], argv[2])) {
        std::cerr << "tt_make_icon: could not make " << argv[2] << " from " << argv[1] << "\n";
        return 1;
    }
    return 0;
}
