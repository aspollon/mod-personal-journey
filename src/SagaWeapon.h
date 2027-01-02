/*
 * SagaWeapon.h - a weapon that grows with a hero's saga.
 *
 * The same file is in mod-everember, which forges it, and mod-personal-journey, whose saga tells of it. Neither needs the
 * other: the function below is a static inside an inline function, and empty where the forge is not built - then no saga
 * of that kind begins. Keep the copies identical. World thread only.
 */

#ifndef SAGA_WEAPON_H
#define SAGA_WEAPON_H

#include <cstdint>
#include <functional>
#include <string>

class Player;

namespace SagaWeapon
{
    // Forges the weapon anew in the quality asked for (1 plain ... 4 epic) for the hero's level now, of the same kind as
    // `before` (0: the first, a kind the hero can wield), hands it over and takes `before` away. `power`: words for a
    // spell it shall hold, or empty. Returns its entry, 0 when it could not be done.
    using ForgeFn = std::function<uint32_t(Player* hero, std::string const& name, std::string const& line,
                                           std::string const& power, uint32_t quality, uint32_t before)>;
    inline ForgeFn& Forge()
    {
        static ForgeFn fn;
        return fn;
    }

    // What the first weapon would be ("staff", "two-handed sword"), for the one who tells of it; empty without a forge.
    using KindFn = std::function<std::string(Player* hero)>;
    inline KindFn& Kind()
    {
        static KindFn fn;
        return fn;
    }
}

#endif
