#include "game.h"

int main(int argc, char** argv) {
    return dream::boot::run_game(argc, argv, game::profile());
}
