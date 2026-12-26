/*
 * mod-personal-journey - what the journey tells the module's other parts (the letters). World thread only.
 * Released under GNU AGPL v3: https://github.com/azerothcore/azerothcore-wotlk/blob/master/LICENSE-AGPL3
 */

#ifndef PERSONAL_JOURNEY_H
#define PERSONAL_JOURNEY_H

#include <cstdint>
#include <string>

class Player;

// Whether the player walks the journey now (the button beside the minimap).
bool PersonalJourney_On(Player* p);
// The hero for a prompt: level, people, class, side and where they are.
std::string PersonalJourney_Hero(Player* p);
// The saga under way and its current act, for a prompt; "" without one.
std::string PersonalJourney_SagaNow(Player* p);
// A journey task was handed in to `giverEntry` (defined in PersonalLetters.cpp: the giver becomes a correspondent).
// giverKey/giverName: the very person who asked (empty: by their kind)
void PersonalLetters_TaskDone(Player* p, uint32_t giverEntry, std::string const& giverKey, std::string const& giverName,
                              std::string const& title, std::string const& objective);

// What the model wrote, kept for reading over later (PersonalJourney.TextLog): one entry per text, in the logs folder.
void PersonalJourney_TextLog(Player* p, std::string const& kind, std::string const& text);

#endif
