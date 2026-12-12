#include "input/controller_db.h"

#include <SDL3/SDL.h>

#include <string>
#include <unordered_set>

namespace dream::input {

int supplement_controller_mappings() {
#ifdef _WIN32
    // The community database also contains replacements for mappings SDL already
    // ships. Keep those and any user overrides intact, including the XInput rule.
    static constexpr const char* rows[] = {
#include "controller_db.inc"
    };
    int count = 0;
    char** mappings = SDL_GetGamepadMappings(&count);
    if (!mappings)
        return 0;
    std::unordered_set<std::string> original;
    for (int i = 0; i < count; ++i)
        original.emplace(mappings[i], 32);
    SDL_free(mappings);
    int added = 0;
    for (const char* row : rows) {
        if (!original.contains(std::string(row, 32)) && SDL_AddGamepadMapping(row) > 0)
            ++added;
    }
    return added;
#else
    return 0;
#endif
}

}  // namespace dream::input
