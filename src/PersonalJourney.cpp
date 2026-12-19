/*
 * mod-personal-journey - quests written for one character by the language model, one at a time.
 * Released under GNU AGPL v3: https://github.com/azerothcore/azerothcore-wotlk/blob/master/LICENSE-AGPL3
 *
 * A character who turns the journey on gets no standard quests any more. Instead a quest giver standing near him
 * offers a task written for him: carry word to someone in another place, slay creatures nearby, or gather what
 * they carry. The server picks what is possible (who stands near, what lives around, who waits elsewhere); the
 * model only chooses among that and writes the words. Rewards are the server's.
 *
 * The quests live in reserved quest ids ("shells"), each lent to one character while he has it: its texts and its
 * objective are filled in for him. Shells are repeatable, so a returned one can be lent again.
 */

#include "CellImpl.h"
#include "Chat.h"
#include "CoaChatBridge.h"
#include "CommandScript.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "GossipDef.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "WorldPacket.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "ScriptedGossip.h"
#include "WorldSession.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <deque>
#include <set>
#include <mutex>
#include <random>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    enum JType : uint8 { J_TALK = 0, J_KILL = 1, J_COLLECT = 2, J_BOUNTY = 3, J_EXPLORE = 4, J_TYPES = 5 };
    // a bounty is a kill quest for one strong foe and borrows the kill shells
    uint8 ShellKind(uint8 type) { return type == J_BOUNTY ? uint8(J_KILL) : type == J_EXPLORE ? uint8(3) : type; }
    constexpr uint8 ShellKinds = 4;   // talk, kill (bounties too), collect, explore
    enum JState : uint8 { S_NONE = 0, S_PENDING = 1, S_OFFERED = 2, S_ACTIVE = 3 };

    struct Config
    {
        bool enabled = true;
        bool hideStandard = true;
        uint32 shellFirst = 9900001;
        uint32 shellsPerType = 300;
        uint32 scanSeconds = 10;
        float offerRadius = 40.0f;
        float huntRadius = 900.0f;
        float bountyRadius = 1500.0f;
        uint32 bountyMinLevel = 10;
        float exploreRadius = 1500.0f;
        float exploreReach = 35.0f;
        bool talk = true;               // free talk with townsfolk and quest givers
        bool talkGuards = true;
        bool talkTownsfolk = true;      // silent townsfolk become clickable for it
        uint32 talkTokens = 220;
        uint32 heirloomEvery = 12;     // every so many finished tasks the chapter closes with an heirloom
        uint32 heirloomBountyPct = 3;
        float talkMin = 120.0f;
        float talkMax = 1200.0f;
        uint32 declineSeconds = 60;
        uint32 offerSeconds = 900;
        uint32 moneyPerLevel = 40;
        uint32 maxTokens = 450;
    } g_cfg;

    // A quest giver, a creature to hunt, an item to gather or a person to visit: what the model may pick from.
    struct Choice
    {
        uint32 entry = 0;      // creature entry, or item entry for gathering
        uint32 source = 0;     // gathering: the creature that carries it
        std::string name;
        std::string where;     // visiting: the place the person stands
        float x = 0, y = 0, z = 0; // exploring: the spot to reach
    };

    struct JQuest
    {
        uint8 type = J_TALK;
        uint32 shell = 0;
        uint32 giver = 0, ender = 0, target = 0, count = 0, zone = 0;
        float tx = 0, ty = 0, tz = 0;   // exploring: the spot to reach
        std::string title, text, objective, progress, done;
        std::vector<QuestPOI> poi;   // where the map shows it; worked out again on every Apply
        std::vector<uint32> rewards; // the three items to choose from
    };

    struct JPlayer
    {
        bool enabled = false;
        uint8 state = S_NONE;
        JQuest q;
        std::deque<std::string> story;   // the last quests, one line each, newest last
        uint32 finished = 0;             // journey tasks done in all
        bool pHeirloom = false;          // the task being written closes a chapter with an heirloom
        time_t nextTry = 0, offeredAt = 0;
        uint32 lastGiver = 0, genId = 0, offerMap = 0;
        uint8 lastType = 255;
        uint8 declinedType = 255;     // turned down just now: something of another kind comes next
        uint32 declinedTarget = 0;
        float offerX = 0, offerY = 0;
        // what the pending generation chose from
        uint32 pGiver = 0;
        std::string pGiverName;
        ObjectGuid pGiverGuid;
        ObjectGuid forceGiver;          // the next task comes from this one (a talk asked for it, or a decline)
        std::vector<Choice> pChoices;
    };

    struct Spot { uint16 map; float x, y, z; uint32 entry; };
    struct Prey { uint16 map; float x, y, z; uint32 entry; uint8 minLevel, maxLevel; bool elite; };

    struct Done { ObjectGuid::LowType guid; uint32 genId; bool ok; std::string text; };

    std::unordered_map<ObjectGuid::LowType, JPlayer> g_players;       // world thread
    std::unordered_map<uint32, ObjectGuid::LowType> g_shellOwner;     // world thread
    std::vector<Spot> g_givers;                                       // every quest giver spawn
    std::vector<Prey> g_prey;                                         // every spawn that may be hunted
    std::unordered_map<uint32, std::vector<uint32>> g_loot;           // loot id -> common plain items
    std::unordered_map<uint32, uint32> g_mapArea;                     // zone -> its WorldMapArea id
    uint32 g_nextShell[J_TYPES] = {};
    struct Lent { uint32 giver = 0, ender = 0; std::set<ObjectGuid::LowType> holders; std::vector<QuestPOI> poi;
                  bool explore = false; uint16 map = 0; float x = 0, y = 0, z = 0; };
    std::unordered_map<uint32, Lent> g_lent;                          // shell -> who holds it, the owner's party included
    std::vector<uint32> g_gear;                                       // weapons and armour that drop somewhere
    std::vector<uint32> g_heirlooms;                                  // the game's heirlooms (account-bound, they grow)                                 // round robin: the client caches a quest's map areas
    std::mutex g_doneLock;
    std::vector<Done> g_done;                                         // filled by worker threads
    std::mt19937 g_rng{ std::random_device{}() };

    uint32 Rand(uint32 lo, uint32 hi) { return std::uniform_int_distribution<uint32>(lo, hi)(g_rng); }

    // The quest's texts and money are protected; a shell lent to one character is rewritten for him.
    struct QuestAccess : Quest
    {
        static QuestAccess* Of(Quest const* q) { return static_cast<QuestAccess*>(const_cast<Quest*>(q)); }
        void Fill(JQuest const& j, int32 money)
        {
            Title = j.title;
            Details = j.text;
            Objectives = j.objective;
            RequestItemsText = j.progress;
            OfferRewardText = j.done;
            CompletedText.clear();
            ZoneOrSort = int32(j.zone);
            RewardMoney = money;
            RewardMoneyDifficulty = 0;
        }
    };

    // The quest giver marks are refreshed by a protected call; the shells change them outside the usual paths.
    struct PlayerAccess : Player
    {
        static void Marks(Player* p) { static_cast<PlayerAccess*>(p)->SendQuestGiverStatusMultiple(); }
    };

    bool IsShell(uint32 id) { return id >= g_cfg.shellFirst && id < g_cfg.shellFirst + g_cfg.shellsPerType * ShellKinds; }
    uint8 ShellType(uint32 id) { return uint8((id - g_cfg.shellFirst) / g_cfg.shellsPerType); }

    std::string Lower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
        return s;
    }

    bool HasAny(std::string const& hay, std::initializer_list<char const*> words)
    {
        for (char const* w : words)
            if (hay.find(w) != std::string::npos)
                return true;
        return false;
    }

    std::string AreaName(uint32 id)
    {
        AreaTableEntry const* a = sAreaTableStore.LookupEntry(id);
        return a && a->area_name[0] ? a->area_name[0] : "";
    }

    std::string PlaceOf(uint16 map, float x, float y, float z)
    {
        uint32 zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, map, x, y, z);
        uint32 area = sMapMgr->GetAreaId(PHASEMASK_NORMAL, map, x, y, z);
        std::string a = AreaName(area), zn = AreaName(zone);
        if (a.empty() || a == zn)
            return zn;
        return a + ", " + zn;
    }

    // ---- who may give what ------------------------------------------------------------------------------------

    enum Role : uint8 { R_VILLAGER, R_GUARD, R_TRAINER, R_MERCHANT };

    Role RoleOf(CreatureTemplate const* t)
    {
        std::string s = Lower(t->Name + " " + t->SubName);
        if (HasAny(s, { "guard", "sentinel", "sergeant", "captain", "lieutenant", "commander", "marshal", "officer",
                        "soldier", "grunt", "warden", "watch", "scout", "militia", "general", "knight" }))
            return R_GUARD;
        if (t->npcflag & (UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_TRAINER_CLASS | UNIT_NPC_FLAG_TRAINER_PROFESSION))
            return R_TRAINER;
        if (t->npcflag & (UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_INNKEEPER | UNIT_NPC_FLAG_BANKER | UNIT_NPC_FLAG_FLIGHTMASTER |
                          UNIT_NPC_FLAG_AUCTIONEER | UNIT_NPC_FLAG_STABLEMASTER))
            return R_MERCHANT;
        return R_VILLAGER;
    }

    char const* RoleWord(Role r)
    {
        switch (r)
        {
            case R_GUARD: return "a guard or soldier";
            case R_TRAINER: return "a trainer";
            case R_MERCHANT: return "a merchant or innkeeper";
            default: return "a townsperson";
        }
    }

    // weight of each task kind for a role: a farmer does not send anyone to war
    uint32 Weight(Role r, uint8 type)
    {
        static uint32 const w[4][J_TYPES] = {
            { 3, 3, 4, 1, 3 },   // villager: talk, kill, collect, bounty, explore
            { 2, 6, 1, 3, 3 },   // guard
            { 2, 4, 3, 2, 2 },   // trainer
            { 3, 2, 5, 0, 2 },   // merchant
        };
        return w[r][type];
    }

    // ---- what is around --------------------------------------------------------------------------------------

    struct GiverCheck
    {
        Player* p; float r;
        bool operator()(Creature* c) const
        {
            return c->IsAlive() && c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) && !c->IsHostileTo(p) && !c->IsInCombat() &&
                   p->IsWithinDist(c, r);
        }
    };

    Creature* FindGiver(Player* p, uint32 avoid)
    {
        std::list<Creature*> found;
        GiverCheck check{ p, g_cfg.offerRadius };
        Acore::CreatureListSearcher<GiverCheck> searcher(p, found, check);
        Cell::VisitObjects(p, searcher, g_cfg.offerRadius);
        Creature* best = nullptr;
        float bestD = 1e9f;
        for (Creature* c : found)
        {
            float d = p->GetDistance(c) + (c->GetEntry() == avoid ? 1000.0f : 0.0f);
            if (d < bestD) { bestD = d; best = c; }
        }
        return best;
    }

    // Hunting grounds come from the spawn table, not from what happens to be loaded around a town.
    std::vector<Choice> HuntChoices(Player* p, bool elite)
    {
        FactionTemplateEntry const* mine = p->GetFactionTemplateEntry();
        float range = elite ? g_cfg.bountyRadius : g_cfg.huntRadius;
        int32 lvl = int32(p->GetLevel());
        struct Near { Prey const* s; float d; bool fits; };
        std::vector<Near> near;
        for (Prey const& s : g_prey)
        {
            if (s.map != p->GetMapId() || s.elite != elite)
                continue;
            float d = p->GetDistance2d(s.x, s.y);
            if (d > range || d < 25.0f)
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            if (!t || !theirs || !mine || !theirs->IsHostileTo(*mine))
                continue;
            bool fits = elite ? (int32(s.maxLevel) >= lvl - 3 && int32(s.minLevel) <= lvl + 1)
                              : (int32(s.maxLevel) >= lvl - 5 && int32(s.minLevel) <= lvl + 2);
            near.push_back({ &s, d, fits });
        }
        bool anyFits = std::any_of(near.begin(), near.end(), [](Near const& n) { return n.fits; });
        if (elite && !anyFits)
            return {};
        // the level window may be off where World Journey rescales a zone: then simply the nearest
        std::sort(near.begin(), near.end(), [](Near const& a, Near const& b) { return a.d < b.d; });
        std::vector<Choice> out;
        for (Near const& n : near)
        {
            if ((anyFits && !n.fits) || std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == n.s->entry; }))
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(n.s->entry);
            out.push_back({ n.s->entry, 0, t->Name, PlaceOf(n.s->map, n.s->x, n.s->y, n.s->z) });
            if (out.size() >= (elite ? 3u : 6u))
                break;
        }
        return out;
    }

    std::vector<Choice> GatherChoices(std::vector<Choice> const& prey)
    {
        std::vector<Choice> out;
        for (Choice const& c : prey)
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(c.entry);
            auto it = t ? g_loot.find(t->lootid) : g_loot.end();
            if (it == g_loot.end())
                continue;
            for (uint32 item : it->second)
            {
                ItemTemplate const* i = sObjectMgr->GetItemTemplate(item);
                if (!i || std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == item; }))
                    continue;
                out.push_back({ item, c.entry, i->Name1, c.name + " near " + c.where });
                break;
            }
            if (out.size() >= 5)
                break;
        }
        return out;
    }

    std::vector<Choice> VisitChoices(Player* p, uint32 giverEntry)
    {
        FactionTemplateEntry const* mine = p->GetFactionTemplateEntry();
        std::vector<Spot const*> near;
        for (Spot const& s : g_givers)
        {
            if (s.map != p->GetMapId() || s.entry == giverEntry)
                continue;
            float d = p->GetDistance2d(s.x, s.y);
            if (d < g_cfg.talkMin || d > g_cfg.talkMax)
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            if (!t || !theirs || !mine || theirs->IsHostileTo(*mine) || !theirs->IsFriendlyTo(*mine))
                continue;
            near.push_back(&s);
        }
        std::shuffle(near.begin(), near.end(), g_rng);
        std::vector<Choice> out;
        for (Spot const* s : near)
        {
            if (std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == s->entry; }))
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s->entry);
            std::string who = t->Name + (t->SubName.empty() ? "" : " <" + t->SubName + ">");
            out.push_back({ s->entry, 0, who, PlaceOf(s->map, s->x, s->y, s->z) });
            if (out.size() >= 5)
                break;
        }
        return out;
    }

    // Places worth a look: other parts of the land around, named by the game's own area names, at a spawn there.
    std::vector<Choice> ExploreChoices(Player* p)
    {
        uint32 here = p->GetAreaId();
        std::vector<Spot> spots;
        for (Prey const& s : g_prey)
            if (s.map == p->GetMapId())
            {
                float d = p->GetDistance2d(s.x, s.y);
                if (d >= 250.0f && d <= g_cfg.exploreRadius)
                    spots.push_back({ s.map, s.x, s.y, s.z, s.entry });
            }
        std::shuffle(spots.begin(), spots.end(), g_rng);
        std::vector<Choice> out;
        std::set<uint32> seen{ here };
        for (size_t i = 0; i < spots.size() && i < 80 && out.size() < 4; ++i)
        {
            Spot const& s = spots[i];
            uint32 area = sMapMgr->GetAreaId(PHASEMASK_NORMAL, s.map, s.x, s.y, s.z);
            if (!area || !seen.insert(area).second || AreaName(area).empty())
                continue;
            Choice c;
            c.entry = area;
            c.name = PlaceOf(s.map, s.x, s.y, s.z);
            c.where = c.name;
            c.x = s.x; c.y = s.y; c.z = s.z;
            out.push_back(c);
        }
        return out;
    }

    // ---- the words -------------------------------------------------------------------------------------------

    // Reasoning models leave their thinking in the text: everything up to the last closing tag goes.
    std::string StripThoughts(std::string text)
    {
        for (char const* close : { "</thought>", "</think>", "</thinking>", "</reasoning>" })
        {
            size_t at = Lower(text).rfind(close);
            if (at != std::string::npos)
                text = text.substr(at + std::strlen(close));
        }
        for (char const* open : { "<thought>", "<think>", "<thinking>", "<reasoning>" })
        {
            size_t at = Lower(text).find(open);
            if (at != std::string::npos)
                text = text.substr(0, at);   // an unclosed block is thinking that ran out of room
        }
        return text;
    }

    // A field the hero will read: no tags, no markup, no stray keys; empty when nothing usable is left.
    std::string Clean(std::string v)
    {
        // stage directions go: *nods slowly* and (she smiles) are not words anyone says
        for (char const* pair : { "**", "()" })
            for (size_t a; (a = v.find(pair[0])) != std::string::npos;)
            {
                size_t b = v.find(pair[1], a + 1);
                if (b == std::string::npos)
                {
                    v.erase(a, 1);
                    continue;
                }
                v.erase(a, b - a + 1);
            }
        std::string out;
        bool tag = false;
        for (char c : v)
        {
            if (c == '<') { tag = true; continue; }
            if (c == '>' && tag) { tag = false; continue; }
            if (!tag && c != '*' && c != '`' && c != '#')
                out += c;
        }
        while (!out.empty() && (out[0] == ' ' || out[0] == '"'))
            out.erase(0, 1);
        while (!out.empty() && (out.back() == ' ' || out.back() == '"' || out.back() == '\r'))
            out.pop_back();
        std::string l = Lower(out);
        if (out.size() < 4 || HasAny(l, { "thought", "sentence", "max 6", "at most 6", "spoken by", "pick:", "title:", "objective:", "progress:", "done:", "text:" }))
            return "";
        return out;
    }

    // The last line that starts with the key: the answer comes after any drafts.
    std::string Line(std::string const& text, char const* key)
    {
        std::istringstream in(text);
        std::string line, k = Lower(key), found;
        while (std::getline(in, line))
        {
            std::string l = line;
            while (!l.empty() && (l[0] == '*' || l[0] == ' ' || l[0] == '-' || l[0] == '#'))
                l.erase(0, 1);
            if (Lower(l).rfind(k + ":", 0) != 0)
                continue;
            std::string v = Clean(l.substr(k.size() + 1));
            if (!v.empty() || found.empty())
                found = v;
        }
        return found;
    }

    std::string BuildPrompt(Player* p, JPlayer const& jp, Creature* giver, uint8 type, std::vector<Choice> const& choices)
    {
        CreatureTemplate const* t = giver->GetCreatureTemplate();
        std::ostringstream s;
        s << "You write one quest for a World of Warcraft roleplay server. Write in English, warm and in the world's own"
             " voice, no game terms like 'quest', 'level' or 'XP'.\n";
        s << "Quest giver: " << giver->GetName() << (t->SubName.empty() ? "" : " <" + t->SubName + ">") << ", "
          << RoleWord(RoleOf(t)) << ", in " << PlaceOf(p->GetMapId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ())
          << ".\n";
        ChrRacesEntry const* race = sChrRacesStore.LookupEntry(p->getRace());
        ChrClassesEntry const* cls = sChrClassesStore.LookupEntry(p->getClass());
        s << "The hero: " << p->GetName() << ", " << (race ? race->name[0] : "") << " " << (cls ? cls->name[0] : "") << ".\n";
        if (jp.story.empty())
            s << "Their story so far: this is the start of their journey.\n";
        else
        {
            s << "Their story so far:\n";
            for (std::string const& l : jp.story)
                s << "- " << l << "\n";
        }
        switch (type)
        {
            case J_TALK: s << "The task: carry a message or news to someone in another place. Choose who:\n"; break;
            case J_KILL: s << "The task: drive off creatures that trouble the area. Choose which:\n"; break;
            case J_BOUNTY: s << "The task: bring down one strong, dangerous foe; the hero may want companions for it. Choose which:\n"; break;
            case J_EXPLORE: s << "The task: go and look at a place - scout it, find out what goes on there, see it with their own eyes -"
                                 " and come back to tell. Choose where:\n"; break;
            default: s << "The task: bring back things these creatures carry. Choose what:\n"; break;
        }
        for (size_t i = 0; i < choices.size(); ++i)
        {
            s << (i + 1) << ". " << choices[i].name;
            if (type == J_TALK || type == J_KILL || type == J_BOUNTY) s << (type == J_TALK ? " in " : " near ") << choices[i].where;
            if (type == J_COLLECT) s << " (carried by " << choices[i].where << ")";
            s << "\n";
        }
        if (jp.pHeirloom)
            s << "This task closes a long chapter of the hero's journey. The quest giver has an heirloom that has been in their"
                 " family for generations (or one their family lost, which this task brings back) and, in thanks for all the"
                 " hero has done, will hand it over when the task is done. Let the text and the DONE line tell of it.\n";
        s << "Write only words the quest giver speaks: no actions or gestures (no *nods*, no 'he smiles'), and never say"
             " what the hero does, says or feels.\n";
        s << "Make it fit the giver's role and, if there is one, continue their story. Do not think out loud, do not explain."
             " Reply with exactly six lines, each starting with its key, filled with your own words, like this example:\n"
             "PICK: 2\n"
             "TITLE: Smoke over the Old Mill\n"
             "TEXT: You there, you have the look of someone who can handle themselves. Something has been setting fires near"
             " the old mill, and my men are spread thin. Will you look into it?\n"
             "OBJECTIVE: Find out who is setting fires near the old mill.\n"
             "PROGRESS: Any news from the mill? Every night the smoke grows thicker.\n"
             "DONE: "
          << (type == J_TALK ? "A message for me? Ah, I had hoped for word from that quarter. Thank you, friend."
                             : "So that was the cause. You have done this town a real service.")
          << "\n"
             "Now write the lines for this quest, the DONE line "
          << (type == J_TALK ? "spoken by the person who receives the message." : "spoken by the quest giver.") << "\n";
        return s.str();
    }

    void Fallback(JQuest& q, uint8 type, std::string const& giver, Choice const& c)
    {
        switch (type)
        {
            case J_TALK:
                if (q.title.empty()) q.title = "Word for " + c.name.substr(0, c.name.find(" <"));
                if (q.text.empty()) q.text = "I have news that must reach " + c.name.substr(0, c.name.find(" <")) + " in " + c.where +
                                             ". Would you carry it for me? Tell them " + giver + " sent you.";
                if (q.objective.empty()) q.objective = "Bring word to " + c.name.substr(0, c.name.find(" <")) + " in " + c.where + ".";
                if (q.done.empty()) q.done = "Word from " + giver + "? Thank you for bringing it all this way.";
                break;
            case J_KILL:
                if (q.title.empty()) q.title = "Trouble Nearby";
                if (q.text.empty()) q.text = "The " + c.name + " around here grow bolder every day. Thin their numbers and you will"
                                             " have my thanks.";
                if (q.objective.empty()) q.objective = "Slay " + std::to_string(q.count) + " " + c.name + ".";
                if (q.done.empty()) q.done = "Well done. The roads are a little safer now.";
                break;
            case J_EXPLORE:
                if (q.title.empty()) q.title = "Eyes on " + c.name.substr(0, c.name.find(", "));
                if (q.text.empty()) q.text = "Strange talk comes from " + c.name + " these days. Go and see it for yourself, then"
                                             " come back and tell me what you found.";
                if (q.objective.empty()) q.objective = "Scout " + c.name + ", then report back.";
                if (q.done.empty()) q.done = "So that is how things stand out there. Good to hear it from someone I trust.";
                break;
            case J_BOUNTY:
                if (q.title.empty()) q.title = "A Price on " + c.name;
                if (q.text.empty()) q.text = "There is a beast of a foe out near " + c.where + ": " + c.name + ". Few come back from it."
                                             " Bring it down, and take friends if you are wise.";
                if (q.objective.empty()) q.objective = "Slay " + c.name + ".";
                if (q.done.empty()) q.done = "It is truly dead? Then the whole place owes you a debt.";
                break;
            default:
                if (q.title.empty()) q.title = "Supplies Wanted";
                if (q.text.empty()) q.text = "I am short of " + c.name + ". The " + c.where + " around here carry it, if you are"
                                             " brave enough to take it from them.";
                if (q.objective.empty()) q.objective = "Bring " + std::to_string(q.count) + " " + c.name + ".";
                if (q.done.empty()) q.done = "Just what I needed. Thank you.";
                break;
        }
        if (q.progress.empty()) q.progress = "Back already? There is still work to do.";
    }

    // ---- lending shells --------------------------------------------------------------------------------------

    uint32 FreeShell(uint8 type)
    {
        uint8 kind = ShellKind(type);
        uint32 first = g_cfg.shellFirst + kind * g_cfg.shellsPerType;
        for (uint32 i = 0; i < g_cfg.shellsPerType; ++i)
        {
            uint32 id = first + (g_nextShell[kind] + i) % g_cfg.shellsPerType;
            if (!g_shellOwner.count(id) && !g_lent.count(id) && sObjectMgr->GetQuestTemplate(id))
            {
                g_nextShell[kind] = (id - first + 1) % g_cfg.shellsPerType;
                return id;
            }
        }
        return 0;
    }

    void Relate(uint32 giver, uint32 ender, uint32 shell, bool add)
    {
        auto drop = [shell](QuestRelations* m, uint32 entry)
        {
            auto r = m->equal_range(entry);
            for (auto it = r.first; it != r.second;)
                it = it->second == shell ? m->erase(it) : std::next(it);
        };
        QuestRelations* starts = sObjectMgr->GetCreatureQuestRelationMap();
        QuestRelations* ends = sObjectMgr->GetCreatureQuestInvolvedRelationMap();
        drop(starts, giver);
        drop(ends, ender);
        if (add)
        {
            starts->insert({ giver, shell });
            ends->insert({ ender, shell });
        }
    }

    int32 MoneyFor(Player* p, uint8 type)
    {
        uint32 m = p->GetLevel() * g_cfg.moneyPerLevel;
        return int32(type == J_TALK || type == J_EXPLORE ? m * 2 / 3 : type == J_BOUNTY ? m * 3 : m);
    }

    // ---- rewards ----------------------------------------------------------------------------------------------

    // the best armour the hero can wear, by skill: CoA's own classes are covered without a table
    uint32 ArmourKind(Player* p)
    {
        if (p->HasSkill(SKILL_PLATE_MAIL)) return ITEM_SUBCLASS_ARMOR_PLATE;
        if (p->HasSkill(SKILL_MAIL)) return ITEM_SUBCLASS_ARMOR_MAIL;
        if (p->HasSkill(SKILL_LEATHER)) return ITEM_SUBCLASS_ARMOR_LEATHER;
        return ITEM_SUBCLASS_ARMOR_CLOTH;
    }

    bool Fits(Player* p, ItemTemplate const* t, uint32 quality, uint32 armour)
    {
        if (t->Quality != quality || !t->InventoryType)
            return false;
        uint32 lvl = p->GetLevel();
        if (t->RequiredLevel > lvl || (lvl >= 6 && t->RequiredLevel + 5 < lvl) || (lvl < 6 && t->ItemLevel > lvl + 5))
            return false;
        if ((t->AllowableClass & p->getClassMask()) == 0 || (t->AllowableRace & p->getRaceMask()) == 0)
            return false;
        if (t->Class == ITEM_CLASS_WEAPON)
        {
            if (t->SubClass == ITEM_SUBCLASS_WEAPON_FISHING_POLE || t->SubClass == ITEM_SUBCLASS_WEAPON_EXOTIC ||
                t->SubClass == ITEM_SUBCLASS_WEAPON_EXOTIC2 || t->SubClass == ITEM_SUBCLASS_WEAPON_MISC ||
                t->SubClass == ITEM_SUBCLASS_WEAPON_SPEAR)
                return false;
        }
        else if (t->SubClass >= ITEM_SUBCLASS_ARMOR_CLOTH && t->SubClass <= ITEM_SUBCLASS_ARMOR_PLATE && t->SubClass != armour)
            return false;
        uint32 skill = t->GetSkill();
        return !skill || p->HasSkill(skill);
    }

    // Three things to choose from: gear for this hero's class and level, of a quality the task deserves.
    std::vector<uint32> PickRewards(Player* p, uint8 type)
    {
        static uint32 const odds[J_TYPES][4] = { { 55, 40, 5, 0 }, { 25, 55, 17, 3 }, { 25, 55, 17, 3 }, { 0, 40, 45, 15 }, { 45, 45, 10, 0 } };
        uint32 const* o = odds[type < J_TYPES ? type : 0];
        uint32 roll = Rand(1, 100), quality = ITEM_QUALITY_NORMAL;
        for (uint32 q = 0, acc = 0; q < 4; ++q)
            if (roll <= (acc += o[q])) { quality = ITEM_QUALITY_NORMAL + q; break; }
        uint32 armour = ArmourKind(p);
        std::vector<uint32> out;
        // the rolled quality first; a lower one, then a higher one, where nothing fits
        for (uint32 q : { quality, quality - 1, quality + 1, quality - 2 })
        {
            if (q < ITEM_QUALITY_NORMAL || q > ITEM_QUALITY_EPIC || out.size() >= 3)
                continue;
            std::vector<ItemTemplate const*> fit;
            for (uint32 id : g_gear)
                if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(id))
                    if (Fits(p, t, q, armour))
                        fit.push_back(t);
            std::shuffle(fit.begin(), fit.end(), g_rng);
            for (ItemTemplate const* t : fit)
            {
                if (out.size() >= 3)
                    break;
                bool sameSlot = std::any_of(out.begin(), out.end(), [&](uint32 o)
                    { return sObjectMgr->GetItemTemplate(o)->InventoryType == t->InventoryType; });
                if (!sameSlot)
                    out.push_back(t->ItemId);
            }
        }
        // supplies where no gear fits: a healing potion, a mana potion, food
        uint32 lvl = p->GetLevel();
        uint32 const heal = lvl >= 55 ? 22829 : lvl >= 45 ? 13446 : lvl >= 35 ? 3928 : lvl >= 21 ? 1710 : lvl >= 12 ? 929 : lvl >= 3 ? 858 : 118;
        uint32 const mana = lvl >= 49 ? 13444 : lvl >= 41 ? 13443 : lvl >= 31 ? 6149 : lvl >= 22 ? 3827 : lvl >= 14 ? 3385 : 2455;
        uint32 const food = lvl >= 45 ? 8950 : lvl >= 35 ? 4601 : lvl >= 25 ? 4544 : lvl >= 15 ? 4542 : lvl >= 5 ? 4541 : 4540;
        for (uint32 id : { heal, mana, food })
            if (out.size() < 3 && sObjectMgr->GetItemTemplate(id))
                out.push_back(id);
        return out;
    }

    // An heirloom this hero can use and has none of yet; 0 when there is none left for him.
    uint32 PickHeirloom(Player* p)
    {
        uint32 armour = ArmourKind(p);
        std::vector<uint32> fit;
        for (uint32 id : g_heirlooms)
        {
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(id);
            if (!t || (t->AllowableClass & p->getClassMask()) == 0 || (t->AllowableRace & p->getRaceMask()) == 0)
                continue;
            if (t->Class == ITEM_CLASS_ARMOR && t->SubClass >= ITEM_SUBCLASS_ARMOR_CLOTH && t->SubClass <= ITEM_SUBCLASS_ARMOR_PLATE &&
                t->SubClass != armour)
                continue;
            if (uint32 skill = t->GetSkill(); skill && !p->HasSkill(skill))
                continue;
            if (p->HasItemCount(id, 1, true))
                continue;
            fit.push_back(id);
        }
        return fit.empty() ? 0 : fit[Rand(0, uint32(fit.size()) - 1)];
    }

    // ---- the map ----------------------------------------------------------------------------------------------

    template <class S>
    S const* NearestSpawn(std::vector<S> const& list, uint32 entry, uint16 map, float x, float y)
    {
        S const* best = nullptr;
        float bestD = 1e12f;
        for (S const& s : list)
            if (s.entry == entry && s.map == map)
            {
                float d = (s.x - x) * (s.x - x) + (s.y - y) * (s.y - y);
                if (d < bestD) { bestD = d; best = &s; }
            }
        return best;
    }

    // One area on the map: the box round the spawns of `entry` that stand near the nearest one.
    template <class S>
    bool AreaOf(std::vector<S> const& list, uint32 entry, uint16 map, float x, float y, float spread, float pad,
                int32 objective, uint32 flags, uint32 id, std::vector<QuestPOI>& out)
    {
        S const* n = NearestSpawn(list, entry, map, x, y);
        if (!n)
            return false;
        float x0 = n->x, x1 = n->x, y0 = n->y, y1 = n->y;
        for (S const& s : list)
            if (s.entry == entry && s.map == map && std::fabs(s.x - n->x) < spread && std::fabs(s.y - n->y) < spread)
            {
                x0 = std::min(x0, s.x); x1 = std::max(x1, s.x);
                y0 = std::min(y0, s.y); y1 = std::max(y1, s.y);
            }
        x0 -= pad; x1 += pad; y0 -= pad; y1 += pad;
        uint32 zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, map, (x0 + x1) / 2, (y0 + y1) / 2, n->z);
        auto wma = g_mapArea.find(zone);
        if (wma == g_mapArea.end())
            return false;   // a zone without a map of its own: nothing to draw on
        QuestPOI poi(id, objective, map, wma->second, 0, 0, flags);
        poi.points = { { int32(x0), int32(y0) }, { int32(x1), int32(y0) }, { int32(x1), int32(y1) }, { int32(x0), int32(y1) } };
        out.push_back(poi);
        return true;
    }

    void BuildPoi(Player* p, JQuest& j)
    {
        j.poi.clear();
        uint16 map = p->GetMapId();
        float x = p->GetPositionX(), y = p->GetPositionY();
        if (j.type == J_TALK)
        {
            AreaOf(g_givers, j.ender, map, x, y, 1.0f, 15.0f, -1, 1, 0, j.poi);
            return;
        }
        if (j.type == J_EXPLORE)
        {
            uint32 zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, map, j.tx, j.ty, j.tz);
            auto wma = g_mapArea.find(zone);
            if (wma != g_mapArea.end())
            {
                QuestPOI poi(0, 0, map, wma->second, 0, 0, 3);
                float r = g_cfg.exploreReach;
                poi.points = { { int32(j.tx - r), int32(j.ty - r) }, { int32(j.tx + r), int32(j.ty - r) },
                               { int32(j.tx + r), int32(j.ty + r) }, { int32(j.tx - r), int32(j.ty + r) } };
                j.poi.push_back(poi);
            }
            AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
            return;
        }
        uint32 entry = j.target;
        if (j.type == J_COLLECT)   // the creature that carries it, the nearest that does
        {
            entry = 0;
            float bestD = 1e12f;
            for (Prey const& s : g_prey)
            {
                if (s.map != map)
                    continue;
                CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
                auto it = t ? g_loot.find(t->lootid) : g_loot.end();
                if (it == g_loot.end() || std::find(it->second.begin(), it->second.end(), j.target) == it->second.end())
                    continue;
                float d = (s.x - x) * (s.x - x) + (s.y - y) * (s.y - y);
                if (d < bestD) { bestD = d; entry = s.entry; }
            }
        }
        // objective 0 is the first creature slot, 4 the first item slot
        AreaOf(g_prey, entry, map, x, y, 250.0f, 25.0f, j.type == J_COLLECT ? 4 : 0, 3, 0, j.poi);
        AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
    }

    // Answers the client's map query for a journey quest; every other quest as the core would.
    void SendPoi(Player* p, std::vector<uint32> const& ids)
    {
        WorldPacket data(SMSG_QUEST_POI_QUERY_RESPONSE, 4 + 8 * ids.size());
        data << uint32(ids.size());
        for (uint32 id : ids)
        {
            uint16 slot = p->FindQuestSlot(id);
            std::vector<QuestPOI> const* list = nullptr;
            if (slot < MAX_QUEST_LOG_SIZE && p->GetQuestSlotQuestId(slot) == id)
            {
                auto l = g_lent.find(id);
                if (l != g_lent.end())
                    list = &l->second.poi;
                else if (!IsShell(id))
                    list = sObjectMgr->GetQuestPOIVector(id);
            }
            data << uint32(id) << uint32(list ? list->size() : 0);
            if (!list)
                continue;
            for (QuestPOI const& poi : *list)
            {
                data << uint32(poi.Id) << int32(poi.ObjectiveIndex) << uint32(poi.MapId) << uint32(poi.AreaId)
                     << uint32(poi.FloorId) << uint32(poi.Unk3) << uint32(poi.Unk4) << uint32(poi.points.size());
                for (QuestPOIPoint const& pt : poi.points)
                    data << int32(pt.x) << int32(pt.y);
            }
        }
        p->SendDirectMessage(&data);
    }

    // Writes the character's quest into his shell and tells his client. World thread.
    void Apply(Player* p, JQuest& j)
    {
        BuildPoi(p, j);
        Quest const* q = sObjectMgr->GetQuestTemplate(j.shell);
        if (!q)
            return;
        QuestAccess::Of(q)->Fill(j, MoneyFor(p, j.type));
        Quest* m = const_cast<Quest*>(q);
        for (uint32 i = 0; i < 3; ++i)
        {
            uint32 item = i < j.rewards.size() ? j.rewards[i] : 0;
            m->RewardChoiceItemId[i] = item;
            m->RewardChoiceItemCount[i] = item ? std::max<uint32>(1, std::min<uint32>(5, item == 4540 || item == 4541 || item == 4542 ||
                item == 4544 || item == 4601 || item == 8950 ? 5 : (sObjectMgr->GetItemTemplate(item)->Class == ITEM_CLASS_CONSUMABLE ? 3 : 1))) : 0;
        }
        if (j.type == J_KILL || j.type == J_BOUNTY)
        {
            m->RequiredNpcOrGo[0] = int32(j.target);
            m->RequiredNpcOrGoCount[0] = j.count;
        }
        else if (j.type == J_COLLECT)
        {
            m->RequiredItemId[0] = j.target;
            m->RequiredItemCount[0] = j.count;
        }
        g_shellOwner[j.shell] = p->GetGUID().GetCounter();
        Lent& l = g_lent[j.shell];
        l.giver = j.giver; l.ender = j.ender; l.poi = j.poi;
        l.explore = j.type == J_EXPLORE; l.map = uint16(p->GetMapId()); l.x = j.tx; l.y = j.ty; l.z = j.tz;
        l.holders.insert(p->GetGUID().GetCounter());
        Relate(j.giver, j.ender, j.shell, true);
        p->PlayerTalkClass->SendQuestQueryResponse(q);
        PlayerAccess::Marks(p);
    }

    // One hero lets go of a shell; the last one hands it back. Party members who took it keep it until then.
    void Drop(uint32 shell, ObjectGuid::LowType guid)
    {
        auto it = g_lent.find(shell);
        if (it == g_lent.end())
            return;
        it->second.holders.erase(guid);
        if (!it->second.holders.empty())
            return;
        Relate(it->second.giver, it->second.ender, shell, false);
        g_lent.erase(it);
    }

    void Release(JPlayer& jp, ObjectGuid::LowType owner)
    {
        if (jp.q.shell)
        {
            g_shellOwner.erase(jp.q.shell);
            Drop(jp.q.shell, owner);
        }
        jp.q = JQuest();
        jp.state = S_NONE;
    }

    // ---- storage ---------------------------------------------------------------------------------------------

    std::string Esc(std::string s)
    {
        CharacterDatabase.EscapeString(s);
        return s;
    }

    void Save(ObjectGuid::LowType guid, JPlayer const& jp)
    {
        std::string story;
        for (std::string const& l : jp.story)
            story += l + "\n";
        JQuest const& q = jp.q;
        std::string rewards;
        for (uint32 r : q.rewards)
            rewards += (rewards.empty() ? "" : ",") + std::to_string(r);
        uint8 state = jp.state == S_ACTIVE ? S_ACTIVE : S_NONE;
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey` (`guid`, `enabled`, `state`, `type`, `shell`, "
                                  "`giver`, `ender`, `target`, `count`, `zone`, `title`, `text`, `objective`, `progress`, `done`, `story`, `rewards`, `finished`, `tx`, `ty`, `tz`) "
                                  "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}', '{}', '{}', '{}', '{}', '{}', '{}', {}, {}, {}, {})",
                                  guid, jp.enabled ? 1 : 0, state, q.type, state == S_ACTIVE ? q.shell : 0, q.giver, q.ender,
                                  q.target, q.count, q.zone, Esc(q.title), Esc(q.text), Esc(q.objective), Esc(q.progress),
                                  Esc(q.done), Esc(story), rewards, jp.finished, q.tx, q.ty, q.tz);
    }

    void Load(Player* p)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        JPlayer& jp = g_players[guid];
        jp = JPlayer();
        QueryResult r = CharacterDatabase.Query("SELECT `enabled`, `state`, `type`, `shell`, `giver`, `ender`, `target`, `count`, "
                                                "`zone`, `title`, `text`, `objective`, `progress`, `done`, `story`, `rewards`, `finished`, `tx`, `ty`, `tz` "
                                                "FROM `character_personal_journey` WHERE `guid` = {}", guid);
        if (!r)
            return;
        Field* f = r->Fetch();
        jp.enabled = f[0].Get<uint8>() != 0;
        uint8 state = f[1].Get<uint8>();
        JQuest& q = jp.q;
        q.type = f[2].Get<uint8>();
        q.shell = f[3].Get<uint32>();
        q.giver = f[4].Get<uint32>();
        q.ender = f[5].Get<uint32>();
        q.target = f[6].Get<uint32>();
        q.count = f[7].Get<uint32>();
        q.zone = f[8].Get<uint32>();
        q.title = f[9].Get<std::string>();
        q.text = f[10].Get<std::string>();
        q.objective = f[11].Get<std::string>();
        q.progress = f[12].Get<std::string>();
        q.done = f[13].Get<std::string>();
        std::istringstream st(f[14].Get<std::string>());
        for (std::string l; std::getline(st, l);)
            if (!l.empty())
                jp.story.push_back(l);
        jp.finished = f[16].Get<uint32>();
        q.tx = f[17].Get<float>(); q.ty = f[18].Get<float>(); q.tz = f[19].Get<float>();
        std::istringstream rw(f[15].Get<std::string>());
        for (std::string r; std::getline(rw, r, ',');)
            if (uint32 id = uint32(std::strtoul(r.c_str(), nullptr, 10)); id && sObjectMgr->GetItemTemplate(id))
                q.rewards.push_back(id);
        auto owner = g_shellOwner.find(q.shell);
        bool mine = owner == g_shellOwner.end() || owner->second == guid;
        if (state == S_ACTIVE && q.shell && mine && p->GetQuestStatus(q.shell) != QUEST_STATUS_NONE)
        {
            jp.state = S_ACTIVE;
            Apply(p, q);
        }
        else
            jp.q = JQuest();
        jp.nextTry = GameTime::GetGameTime().count() + 5;
    }

    // ---- making a quest --------------------------------------------------------------------------------------

    void Offer(Player* p, JPlayer& jp, JQuest q)
    {
        q.shell = FreeShell(q.type);
        if (!q.shell)
        {
            jp.state = S_NONE;
            jp.nextTry = GameTime::GetGameTime().count() + 60;
            return;
        }
        q.zone = p->GetZoneId();
        jp.q = q;
        jp.state = S_OFFERED;
        jp.offeredAt = GameTime::GetGameTime().count();
        jp.offerMap = p->GetMapId();
        jp.offerX = p->GetPositionX();
        jp.offerY = p->GetPositionY();
        jp.lastGiver = q.giver;
        Apply(p, jp.q);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + jp.pGiverName + " has something to ask of you.");
        // the giver turns to the hero and waves him over, so he is found even behind a cart or a wall
        if (Creature* c = ObjectAccessor::GetCreature(*p, jp.pGiverGuid))
            if (c->IsAlive() && !c->IsInCombat() && c->IsWithinDist(p, 80.0f))
            {
                c->SetFacingToObject(p);
                c->HandleEmoteCommand(EMOTE_ONESHOT_WAVE);
                c->Say(std::string(p->GetName()) + "! A moment of your time, if you would.", LANG_UNIVERSAL, p);
            }
    }

    // The model's answer (or none) turned into the quest. World thread.
    void Finish(Player* p, JPlayer& jp, bool ok, std::string const& raw)
    {
        if (jp.pChoices.empty())
        {
            jp.state = S_NONE;
            return;
        }
        uint32 pick = 1;
        JQuest q;
        std::string text = StripThoughts(raw);
        if (ok)
        {
            pick = uint32(std::atoi(Line(text, "PICK").c_str()));
            q.title = Line(text, "TITLE");
            q.text = Line(text, "TEXT");
            q.objective = Line(text, "OBJECTIVE");
            q.progress = Line(text, "PROGRESS");
            q.done = Line(text, "DONE");
        }
        if (Lower(q.title + q.text).find("old mill") != std::string::npos)   // the prompt's example, copied
            q.title = q.text = q.objective = q.progress = q.done = "";
        if (pick < 1 || pick > jp.pChoices.size())
            pick = 1;
        Choice const& c = jp.pChoices[pick - 1];
        q.type = jp.q.type;
        q.giver = jp.pGiver;
        if (q.type == J_TALK)
        {
            q.ender = c.entry;
            q.target = c.entry;
        }
        else if (q.type == J_EXPLORE)
        {
            q.ender = jp.pGiver;
            q.target = c.entry;
            q.tx = c.x; q.ty = c.y; q.tz = c.z;
        }
        else
        {
            q.ender = jp.pGiver;
            q.target = c.entry;
            q.count = q.type == J_BOUNTY ? 1 : q.type == J_KILL ? Rand(5, 9) : Rand(4, 7);
        }
        if (q.title.size() > 60)
            q.title.resize(60);
        Fallback(q, q.type, jp.pGiverName, c);
        q.rewards = PickRewards(p, q.type);
        if (jp.pHeirloom)
            if (uint32 h = PickHeirloom(p))
            {
                // the chapter's end: the family's heirloom first; the two other choices stay, the window always shows three
                std::vector<uint32> rest = q.rewards;
                q.rewards = { h };
                for (uint32 r : rest)
                    if (q.rewards.size() < 3)
                        q.rewards.push_back(r);
            }
        Offer(p, jp, q);
    }

    void Start(Player* p, JPlayer& jp)
    {
        time_t now = GameTime::GetGameTime().count();
        Creature* giver = nullptr;
        if (!jp.forceGiver.IsEmpty())
        {
            Creature* c = ObjectAccessor::GetCreature(*p, jp.forceGiver);
            if (c && c->IsAlive() && c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) && p->IsWithinDist(c, 60.0f))
                giver = c;
            jp.forceGiver.Clear();
        }
        if (!giver)
            giver = FindGiver(p, jp.lastGiver);
        if (!giver)
        {
            jp.nextTry = now + g_cfg.scanSeconds;
            return;
        }
        Role role = RoleOf(giver->GetCreatureTemplate());
        std::vector<Choice> prey = HuntChoices(p, false);
        std::vector<Choice> kinds[J_TYPES] = { VisitChoices(p, giver->GetEntry()), prey, GatherChoices(prey),
                                               p->GetLevel() >= g_cfg.bountyMinLevel ? HuntChoices(p, true) : std::vector<Choice>(),
                                               ExploreChoices(p) };
        // after a message, a different kind of work: the journey should not be a postal round
        if (jp.lastType == J_TALK && (!kinds[J_KILL].empty() || !kinds[J_COLLECT].empty()))
            kinds[J_TALK].clear();
        for (auto& k : kinds)   // not the same person, creature or thing again
            k.erase(std::remove_if(k.begin(), k.end(), [&](Choice const& c) { return c.entry == jp.declinedTarget; }), k.end());
        if (jp.declinedType < J_TYPES)
        {
            bool other = false;
            for (uint8 t = 0; t < J_TYPES; ++t)
                other = other || (t != jp.declinedType && !kinds[t].empty());
            if (other)
                kinds[jp.declinedType].clear();
        }
        jp.declinedType = 255;
        jp.declinedTarget = 0;
        uint32 total = 0;
        for (uint8 t = 0; t < J_TYPES; ++t)
            if (!kinds[t].empty())
                total += Weight(role, t);
        if (!total)
        {
            jp.nextTry = now + g_cfg.scanSeconds * 3;
            return;
        }
        uint32 roll = Rand(1, total);
        uint8 type = 0;
        for (uint8 t = 0; t < J_TYPES; ++t)
        {
            if (kinds[t].empty())
                continue;
            if (roll <= Weight(role, t)) { type = t; break; }
            roll -= Weight(role, t);
        }
        jp.q = JQuest();
        jp.q.type = type;
        jp.lastType = type;
        jp.pGiver = giver->GetEntry();
        jp.pGiverName = giver->GetName();
        jp.pGiverGuid = giver->GetGUID();
        jp.pChoices = kinds[type];
        jp.state = S_PENDING;
        uint32 gen = ++jp.genId;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        jp.pHeirloom = (g_cfg.heirloomEvery && (jp.finished + 1) % g_cfg.heirloomEvery == 0) ||
                       (type == J_BOUNTY && g_cfg.heirloomBountyPct && Rand(1, 100) <= g_cfg.heirloomBountyPct);
        if (jp.pHeirloom && !PickHeirloom(p))
            jp.pHeirloom = false;   // nothing left that fits him: an ordinary chapter
        std::string prompt = BuildPrompt(p, jp, giver, type, jp.pChoices);
        bool sent = CoaChatBridge::Generate(prompt, g_cfg.maxTokens, [guid, gen](bool ok, std::string const& text)
        {
            std::lock_guard<std::mutex> lock(g_doneLock);
            g_done.push_back({ guid, gen, ok, text });
        });
        if (!sent)   // no model, or its queue is full: the quest is written from the plain wording
            Finish(p, jp, false, "");
    }

    void Update()
    {
        std::vector<Done> done;
        {
            std::lock_guard<std::mutex> lock(g_doneLock);
            done.swap(g_done);
        }
        for (Done const& d : done)
        {
            auto it = g_players.find(d.guid);
            Player* p = ObjectAccessor::FindPlayerByLowGUID(d.guid);
            if (it == g_players.end() || !p || it->second.state != S_PENDING || it->second.genId != d.genId)
                continue;
            Finish(p, it->second, d.ok, d.text);
        }

        // whoever holds an exploring task and stands at its spot has seen it (party members too)
        for (auto const& [shell, l] : g_lent)
        {
            if (!l.explore)
                continue;
            for (ObjectGuid::LowType h : l.holders)
            {
                Player* p = ObjectAccessor::FindPlayerByLowGUID(h);
                if (p && p->IsInWorld() && p->GetMapId() == l.map && p->GetQuestStatus(shell) == QUEST_STATUS_INCOMPLETE &&
                    p->GetDistance2d(l.x, l.y) <= g_cfg.exploreReach && std::fabs(p->GetPositionZ() - l.z) < 60.0f)
                    p->AreaExploredOrEventHappens(shell);
            }
        }
        time_t now = GameTime::GetGameTime().count();
        for (auto& [guid, jp] : g_players)
        {
            if (!jp.enabled)
                continue;
            Player* p = ObjectAccessor::FindPlayerByLowGUID(guid);
            if (!p || !p->IsInWorld())
                continue;
            if (jp.state == S_OFFERED)
            {
                // an offer not taken lapses: after a while, or once the hero has walked on
                bool away = p->GetMapId() != jp.offerMap || p->GetDistance2d(jp.offerX, jp.offerY) > 150.0f;
                if (away || now - jp.offeredAt > time_t(g_cfg.offerSeconds))
                {
                    Release(jp, guid);
                    jp.nextTry = now + 20;
                    PlayerAccess::Marks(p);
                }
                continue;
            }
            if (jp.state != S_NONE || now < jp.nextTry)
                continue;
            if (!p->IsAlive() || p->IsInCombat() || p->GetMap()->Instanceable() || p->IsBeingTeleported())
            {
                jp.nextTry = now + g_cfg.scanSeconds;
                continue;
            }
            Start(p, jp);
        }
    }

    // ---- start-up data ---------------------------------------------------------------------------------------

    void LoadPersonas();

    void LoadWorldData()
    {
        g_givers.clear();
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
            if (t && (t->npcflag & UNIT_NPC_FLAG_QUESTGIVER) && !(t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER))
                g_givers.push_back({ data.mapid, data.posX, data.posY, data.posZ, data.id });
        }
        g_prey.clear();
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
            if (!t || t->npcflag || (t->flags_extra & (CREATURE_FLAG_EXTRA_TRIGGER | CREATURE_FLAG_EXTRA_CIVILIAN)) ||
                (t->unit_flags & (UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE)) ||
                t->type == CREATURE_TYPE_CRITTER || t->type == CREATURE_TYPE_NOT_SPECIFIED || t->type == CREATURE_TYPE_TOTEM ||
                (t->rank != CREATURE_ELITE_NORMAL && t->rank != CREATURE_ELITE_ELITE))
                continue;
            MapEntry const* m = sMapStore.LookupEntry(data.mapid);
            if (!m || m->Instanceable())
                continue;
            g_prey.push_back({ data.mapid, data.posX, data.posY, data.posZ, data.id, t->minlevel, t->maxlevel,
                               t->rank == CREATURE_ELITE_ELITE });
        }
        g_loot.clear();
        if (QueryResult r = WorldDatabase.Query(
                "SELECT clt.`Entry`, clt.`Item` FROM `creature_loot_template` clt JOIN `item_template` it ON it.`entry` = clt.`Item` "
                "WHERE clt.`Reference` = 0 AND clt.`QuestRequired` = 0 AND clt.`Chance` >= 25 AND it.`class` IN (7, 15) "
                "AND it.`Quality` <= 1 AND it.`startquest` = 0"))
        {
            do
            {
                Field* f = r->Fetch();
                g_loot[f[0].Get<uint32>()].push_back(f[1].Get<uint32>());
            } while (r->NextRow());
        }
        g_gear.clear();
        {
            // Every item some loot table drops, read table by table: an IN (... UNION ...) subquery ran for hours.
            std::unordered_set<uint32> drops;
            for (char const* table : { "reference_loot_template", "creature_loot_template", "gameobject_loot_template",
                                       "item_loot_template" })
                if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT `Item` FROM `{}`", table))
                    do
                        drops.insert(r->Fetch()[0].Get<uint32>());
                    while (r->NextRow());
            for (uint32 id : drops)
                if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(id))
                    if ((t->Class == ITEM_CLASS_WEAPON || t->Class == ITEM_CLASS_ARMOR) && t->Quality >= ITEM_QUALITY_NORMAL &&
                        t->Quality <= ITEM_QUALITY_EPIC && t->InventoryType)
                        g_gear.push_back(id);
        }
        g_heirlooms.clear();
        for (auto const& [id, t] : *sObjectMgr->GetItemTemplateStore())
            if (t.Quality == ITEM_QUALITY_HEIRLOOM && (t.Class == ITEM_CLASS_WEAPON || t.Class == ITEM_CLASS_ARMOR) && t.InventoryType)
                g_heirlooms.push_back(id);
        g_mapArea.clear();
        if (QueryResult r = WorldDatabase.Query(
                "SELECT qt.`QuestSortID`, qp.`WorldMapAreaId`, COUNT(*) AS n FROM `quest_poi` qp JOIN `quest_template` qt "
                "ON qt.`ID` = qp.`QuestID` WHERE qt.`QuestSortID` > 0 AND qp.`WorldMapAreaId` > 0 "
                "GROUP BY qt.`QuestSortID`, qp.`WorldMapAreaId` ORDER BY n DESC"))
        {
            do
            {
                Field* f = r->Fetch();
                g_mapArea.emplace(f[0].Get<uint32>(), f[1].Get<uint32>());   // the most common first, emplace keeps it
            } while (r->NextRow());
        }
        g_shellOwner.clear();
        if (QueryResult r = CharacterDatabase.Query("SELECT `guid`, `shell` FROM `character_personal_journey` WHERE `state` = 3 AND `shell` <> 0"))
        {
            do
            {
                Field* f = r->Fetch();
                g_shellOwner[f[1].Get<uint32>()] = f[0].Get<uint32>();
            } while (r->NextRow());
        }
        LoadPersonas();
        LOG_INFO("server.loading", ">> Personal Journey: {} quest givers to visit, {} spawns to hunt, {} loot tables to gather from, {} pieces of gear to reward, {} shells lent.",
                 g_givers.size(), g_prey.size(), g_loot.size(), g_gear.size(), g_shellOwner.size());
    }

    void LoadConfig()
    {
        g_cfg.enabled = sConfigMgr->GetOption<bool>("PersonalJourney.Enable", true);
        g_cfg.hideStandard = sConfigMgr->GetOption<bool>("PersonalJourney.HideStandardQuests", true);
        g_cfg.shellFirst = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellFirstId", 9900001);
        g_cfg.shellsPerType = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellsPerKind", 300);
        g_cfg.scanSeconds = std::max<uint32>(3, sConfigMgr->GetOption<uint32>("PersonalJourney.ScanSeconds", 10));
        g_cfg.offerRadius = sConfigMgr->GetOption<float>("PersonalJourney.GiverRange", 40.0f);
        g_cfg.huntRadius = sConfigMgr->GetOption<float>("PersonalJourney.HuntDistance", 900.0f);
        g_cfg.bountyRadius = sConfigMgr->GetOption<float>("PersonalJourney.BountyDistance", 1500.0f);
        g_cfg.bountyMinLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.BountyMinLevel", 10);
        g_cfg.exploreRadius = sConfigMgr->GetOption<float>("PersonalJourney.ExploreDistance", 1500.0f);
        g_cfg.exploreReach = std::max(10.0f, sConfigMgr->GetOption<float>("PersonalJourney.ExploreReach", 35.0f));
        g_cfg.talk = sConfigMgr->GetOption<bool>("PersonalJourney.Talk.Enable", true);
        g_cfg.talkGuards = sConfigMgr->GetOption<bool>("PersonalJourney.Talk.Guards", true);
        g_cfg.talkTownsfolk = sConfigMgr->GetOption<bool>("PersonalJourney.Talk.Townsfolk", true);
        g_cfg.talkTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.Talk.MaxTokens", 220);
        g_cfg.heirloomEvery = sConfigMgr->GetOption<uint32>("PersonalJourney.HeirloomEvery", 12);
        g_cfg.heirloomBountyPct = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.HeirloomBountyChance", 3));
        g_cfg.talkMin = sConfigMgr->GetOption<float>("PersonalJourney.VisitMinDistance", 120.0f);
        g_cfg.talkMax = sConfigMgr->GetOption<float>("PersonalJourney.VisitFarthest", 1200.0f);
        g_cfg.declineSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.DeclineCooldown", 60);
        g_cfg.offerSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.OfferLifetime", 900);
        g_cfg.moneyPerLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.CopperPerLevel", 40);
        g_cfg.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.MaxTokens", 450);
    }

    // Tells the client add-on whether the journey is on: an addon whisper to oneself, prefix PJ.
    void SendState(Player* p, bool on)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, on ? "PJ\tON" : "PJ\tOFF");
        p->SendDirectMessage(&data);
    }


    // ---- free talk ---------------------------------------------------------------------------------------------
    // "Let's talk" in the gossip window of townsfolk and quest givers (never vendors, trainers or other services): the
    // client's own input box asks what the hero says, the model answers in the giver's voice, in the window and aloud.

    constexpr uint32 TalkSender = 0x504A;   // "PJ"
    constexpr uint32 TalkSay = 1, TalkBye = 2;
    uint32 const ServiceFlags = UNIT_NPC_FLAG_TRAINER | UNIT_NPC_FLAG_TRAINER_CLASS | UNIT_NPC_FLAG_TRAINER_PROFESSION |
        UNIT_NPC_FLAG_VENDOR | UNIT_NPC_FLAG_VENDOR_AMMO | UNIT_NPC_FLAG_VENDOR_FOOD | UNIT_NPC_FLAG_VENDOR_POISON |
        UNIT_NPC_FLAG_VENDOR_REAGENT | UNIT_NPC_FLAG_REPAIR | UNIT_NPC_FLAG_FLIGHTMASTER | UNIT_NPC_FLAG_SPIRITHEALER |
        UNIT_NPC_FLAG_SPIRITGUIDE | UNIT_NPC_FLAG_INNKEEPER | UNIT_NPC_FLAG_BANKER | UNIT_NPC_FLAG_PETITIONER |
        UNIT_NPC_FLAG_TABARDDESIGNER | UNIT_NPC_FLAG_BATTLEMASTER | UNIT_NPC_FLAG_AUCTIONEER | UNIT_NPC_FLAG_STABLEMASTER |
        UNIT_NPC_FLAG_GUILD_BANKER | UNIT_NPC_FLAG_SPELLCLICK | UNIT_NPC_FLAG_PLAYER_VEHICLE | UNIT_NPC_FLAG_MAILBOX;

    // who may be talked to, by its template alone: people of the world without a service to offer
    bool TalkKind(Creature const* c)
    {
        CreatureTemplate const* t = c->GetCreatureTemplate();
        if (!t || (t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER) || c->IsPet() ||
            c->IsTotem() || c->IsSummon() || (t->npcflag & ServiceFlags) || t->ScriptID)
            return false;
        if (t->type != CREATURE_TYPE_HUMANOID && t->type != CREATURE_TYPE_UNDEAD)
            return false;
        if (!g_cfg.talkGuards && (t->flags_extra & CREATURE_FLAG_EXTRA_GUARD))
            return false;
        FactionTemplateEntry const* f = sFactionTemplateStore.LookupEntry(t->faction);
        return f && !f->IsHostileToPlayers();
    }

    struct TalkState
    {
        std::deque<std::string> lines;   // "Hero: ..." / "Name: ...", the last few
        uint32 gen = 0;
        bool pending = false;
    };
    struct TalkDone { ObjectGuid::LowType player; ObjectGuid npc; uint32 gen; bool ok; std::string text; };

    std::map<std::pair<ObjectGuid::LowType, ObjectGuid>, TalkState> g_talks;   // world thread
    std::unordered_map<uint32, std::string> g_persona;                          // creature entry -> who they are
    std::mutex g_talkLock;
    std::vector<TalkDone> g_talkDone;                                           // filled by worker threads

    char const* RaceToken(uint32 race)
    {
        static char const* const tokens[] = { "", "Human", "Orc", "Dwarf", "NightElf", "Scourge", "Tauren", "Gnome", "Troll",
                                              "Goblin", "BloodElf", "Draenei" };
        return race < std::size(tokens) ? tokens[race] : "";
    }

    // the people the creature looks like, and its sex: from its model, for the words and for Companion Voice
    void LookOf(Creature const* c, uint32& race, uint8& gender)
    {
        race = 0;
        gender = GENDER_MALE;
        if (CreatureModelInfo const* m = sObjectMgr->GetCreatureModelInfo(c->GetDisplayId()))
            gender = m->gender;
        if (CreatureDisplayInfoEntry const* d = sCreatureDisplayInfoStore.LookupEntry(c->GetDisplayId()))
            if (CreatureDisplayInfoExtraEntry const* x = sCreatureDisplayInfoExtraStore.LookupEntry(d->ExtendedDisplayInfoID))
                race = x->DisplayRaceID;
    }

    void TalkMenu(Player* p, Creature* c, std::string const& text)
    {
        p->PlayerTalkClass->ClearMenus();
        p->PrepareGossipMenu(c, c->GetGossipMenuId(), true);
        GossipMenu& m = p->PlayerTalkClass->GetGossipMenu();
        m.AddMenuItem(-1, GOSSIP_ICON_CHAT, text.empty() ? "Let's talk." : "Say something.", TalkSender, TalkSay,
                      "What do you say?", 0, true);
        if (!text.empty())
            m.AddMenuItem(-1, GOSSIP_ICON_CHAT, "Farewell.", TalkSender, TalkBye, "", 0, false);
        if (!text.empty())
            p->PlayerTalkClass->SendDynamicGossipMenu(text, c->GetGUID());
        else if (c->GetGossipMenuId())
            p->SendPreparedGossip(c);
        else   // townsfolk without words of their own: a greeting instead of the stock "Greetings"
        {
            static char const* const hello[] = { "Hm? Something you need?", "Well met, traveller.", "Yes?",
                                                 "Busy day. What is it?", "Ah, a new face. What brings you here?" };
            p->PlayerTalkClass->SendDynamicGossipMenu(hello[Rand(0, uint32(std::size(hello)) - 1)], c->GetGUID());
        }
    }

    std::string TalkPrompt(Player* p, Creature* c, JPlayer const* jp, TalkState const& st, std::string const& said)
    {
        CreatureTemplate const* t = c->GetCreatureTemplate();
        uint32 race; uint8 gender;
        LookOf(c, race, gender);
        ChrRacesEntry const* r = sChrRacesStore.LookupEntry(race);
        std::ostringstream s;
        s << "You are " << c->GetName() << (t->SubName.empty() ? "" : " <" + t->SubName + ">") << ", "
          << (gender == GENDER_FEMALE ? "a woman" : "a man") << (r ? std::string(" of the ") + r->name[0] + " people" : "")
          << ", " << RoleWord(RoleOf(t)) << ", in " << PlaceOf(c->GetMapId(), c->GetPositionX(), c->GetPositionY(),
                                                             c->GetPositionZ()) << ", in the world of Warcraft.\n";
        auto persona = g_persona.find(c->GetEntry());
        if (persona != g_persona.end())
            s << "Who you are: " << persona->second << "\n";
        ChrRacesEntry const* hr = sChrRacesStore.LookupEntry(p->getRace());
        ChrClassesEntry const* hc = sChrClassesStore.LookupEntry(p->getClass());
        s << "Speaking with you: " << p->GetName() << ", " << (hr ? hr->name[0] : "") << " " << (hc ? hc->name[0] : "") << ".\n";
        if (jp && jp->q.shell && jp->q.giver == c->GetEntry())
            s << (jp->state == S_ACTIVE ? "They are doing a task for you: " : "You have just asked them to do a task: ")
              << jp->q.title << " (" << jp->q.objective << ").\n";
        if (!st.lines.empty())
        {
            s << "Your talk so far:\n";
            for (std::string const& l : st.lines)
                s << l << "\n";
        }
        s << p->GetName() << " says to you: \"" << said << "\"\n";
        s << "Answer as " << c->GetName() << " would, in the language they used: one to three sentences of spoken words only."
             " No actions or gestures, no asterisks, nothing the other person does, no quotation marks. Stay in the world;"
             " if asked about things beyond it, you do not know them.\n";
        s << "Reply with exactly these lines:\n";
        if (persona == g_persona.end())
            s << "PERSONA: <one sentence: your manner, your past, what you do now; invent it, fitting who you are>\n";
        s << "SAY: <your answer>\n";
        if (c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
            s << "ACTION: <work if they ask for work and you have something in mind; other if they turn down the task you"
                 " asked of them and you think of another; else none>\n";
        return s.str();
    }

    // what the hero typed: one line, no quotes that could close the prompt's, not too long
    std::string Said(char const* code)
    {
        std::string s = code ? code : "";
        for (char& ch : s)
            if (ch == '\n' || ch == '\r' || ch == '"')
                ch = ch == '"' ? '\'' : ' ';
        if (s.size() > 240)
            s.resize(240);
        return s;
    }

    void TalkAsk(Player* p, Creature* c, std::string const& said)
    {
        auto key = std::make_pair(p->GetGUID().GetCounter(), c->GetGUID());
        TalkState& st = g_talks[key];
        if (st.pending)
            return;
        auto jit = g_players.find(p->GetGUID().GetCounter());
        std::string prompt = TalkPrompt(p, c, jit != g_players.end() ? &jit->second : nullptr, st, said);
        st.lines.push_back(std::string(p->GetName()) + ": " + said);
        while (st.lines.size() > 8)
            st.lines.pop_front();
        st.pending = true;
        uint32 gen = ++st.gen;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        ObjectGuid npc = c->GetGUID();
        bool sent = CoaChatBridge::Generate(prompt, g_cfg.talkTokens, [guid, npc, gen](bool ok, std::string const& text)
        {
            std::lock_guard<std::mutex> lock(g_talkLock);
            g_talkDone.push_back({ guid, npc, gen, ok, text });
        });
        // the window stays open while they think
        p->PlayerTalkClass->ClearMenus();
        p->PlayerTalkClass->GetGossipMenu().AddMenuItem(-1, GOSSIP_ICON_CHAT, "Farewell.", TalkSender, TalkBye, "", 0, false);
        p->PlayerTalkClass->SendDynamicGossipMenu(sent ? std::string(c->GetName()) + " thinks for a moment..." :
                                                  std::string(c->GetName()) + " has nothing more to say right now.", c->GetGUID());
        if (!sent)
            st.pending = false;
    }

    // Companion Voice reads NPC lines aloud; this tells it which people and sex the speaker is (addon prefix CVOX).
    void VoiceLabel(Player* p, Creature* c)
    {
        uint32 race; uint8 gender;
        LookOf(c, race, gender);
        char const* token = RaceToken(race);
        if (!*token)
            return;
        std::string msg = std::string("CVOX\tnpc\t") + c->GetName() + "\t" + token + "\t" + (gender == GENDER_FEMALE ? "3" : "2");
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, msg);
        p->SendDirectMessage(&data);
    }

    void TalkAnswered(TalkDone const& d)
    {
        Player* p = ObjectAccessor::FindPlayerByLowGUID(d.player);
        auto it = g_talks.find({ d.player, d.npc });
        if (!p || !p->IsInWorld() || it == g_talks.end() || it->second.gen != d.gen)
            return;
        TalkState& st = it->second;
        st.pending = false;
        Creature* c = ObjectAccessor::GetCreature(*p, d.npc);
        if (!c || !c->IsAlive() || !p->IsWithinDist(c, 30.0f))
            return;
        std::string text = StripThoughts(d.text);
        std::string say = d.ok ? Line(text, "SAY") : "";
        std::string persona = d.ok ? Line(text, "PERSONA") : "";
        std::string action = d.ok ? Lower(Line(text, "ACTION")) : "";
        if (say.empty())
            say = "Hmm. Forgive me, my mind was elsewhere.";
        if (!persona.empty() && !g_persona.count(c->GetEntry()))
        {
            g_persona[c->GetEntry()] = persona;
            CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_npc` (`entry`, `persona`) VALUES ({}, '{}')",
                                      c->GetEntry(), Esc(persona));
        }
        st.lines.push_back(std::string(c->GetName()) + ": " + say);
        while (st.lines.size() > 8)
            st.lines.pop_front();
        c->SetFacingToObject(p);
        c->HandleEmoteCommand(EMOTE_ONESHOT_TALK);
        VoiceLabel(p, c);
        c->Say(say, LANG_UNIVERSAL, p);

        // a task out of the talk: only from quest givers, and only through the journey's own rules
        auto jit = g_players.find(d.player);
        if (c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) && jit != g_players.end() && jit->second.enabled)
        {
            JPlayer& jp = jit->second;
            bool fromHim = jp.q.giver == c->GetEntry();
            if (action.find("other") != std::string::npos && jp.state == S_OFFERED && fromHim)
            {
                jp.declinedType = jp.q.type;
                jp.declinedTarget = jp.q.target;
                Release(jp, d.player);
                jp.forceGiver = c->GetGUID();
                jp.nextTry = 0;
                PlayerAccess::Marks(p);
            }
            else if (action.find("work") != std::string::npos && jp.state == S_NONE)
            {
                jp.forceGiver = c->GetGUID();
                jp.nextTry = 0;
            }
        }
        TalkMenu(p, c, say);
    }

    void TalkUpdate()
    {
        std::vector<TalkDone> done;
        {
            std::lock_guard<std::mutex> lock(g_talkLock);
            done.swap(g_talkDone);
        }
        for (TalkDone const& d : done)
            TalkAnswered(d);
    }

    void LoadPersonas()
    {
        g_persona.clear();
        if (QueryResult r = CharacterDatabase.Query("SELECT `entry`, `persona` FROM `character_personal_journey_npc`"))
            do
                g_persona[r->Fetch()[0].Get<uint32>()] = r->Fetch()[1].Get<std::string>();
            while (r->NextRow());
    }

    bool Journeying(Player const* p)
    {
        if (!p || !p->GetSession() || p->GetSession()->IsBot())
            return false;
        auto it = g_players.find(p->GetGUID().GetCounter());
        return it != g_players.end() && it->second.enabled;
    }
}

class PersonalJourneyWorld : public WorldScript
{
public:
    PersonalJourneyWorld() : WorldScript("PersonalJourneyWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP,
                                                                     WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override { LoadConfig(); }
    void OnStartup() override { LoadWorldData(); }

    void OnUpdate(uint32 diff) override
    {
        if (!g_cfg.enabled)
            return;
        _timer += diff;
        if (_timer < 1000)
            return;
        _timer = 0;
        Update();
        TalkUpdate();
    }

private:
    uint32 _timer = 0;
};

// Free talk: the gossip window of townsfolk and quest givers gets "Let's talk" with the client's own input box.
class PersonalJourneyTalk : public AllCreatureScript
{
public:
    PersonalJourneyTalk() : AllCreatureScript("PersonalJourneyTalk") { }

    // silent townsfolk become clickable: a gossip window is where the talk happens
    void OnCreatureAddWorld(Creature* creature) override
    {
        if (g_cfg.enabled && g_cfg.talk && g_cfg.talkTownsfolk && creature->GetNpcFlags() == UNIT_NPC_FLAG_NONE &&
            !creature->GetMap()->Instanceable() && TalkKind(creature))
            creature->SetNpcFlag(UNIT_NPC_FLAG_GOSSIP);
    }

    bool CanCreatureGossipHello(Player* player, Creature* creature) override
    {
        if (!g_cfg.enabled || !g_cfg.talk || player->GetSession()->IsBot() || (creature->GetNpcFlags() & ServiceFlags))
            return false;
        if (!TalkKind(creature) && !(creature->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) && !creature->GetCreatureTemplate()->ScriptID))
            return false;
        TalkMenu(player, creature, "");
        return true;
    }

    bool CanCreatureGossipSelect(Player* player, Creature* /*creature*/, uint32 sender, uint32 action) override
    {
        if (sender != TalkSender)
            return false;
        if (action == TalkBye)
            CloseGossipMenuFor(player);
        return true;
    }

    bool CanCreatureGossipSelectCode(Player* player, Creature* creature, uint32 sender, uint32 /*action*/, char const* code) override
    {
        if (sender != TalkSender)
            return false;
        std::string said = Said(code);
        if (said.find_first_not_of(' ') == std::string::npos)
            TalkMenu(player, creature, "");
        else
            TalkAsk(player, creature, said);
        return true;
    }
};

// The client asks where its quests are; journey quests have no rows in quest_poi, so the answer is ours.
class PersonalJourneyServer : public ServerScript
{
public:
    PersonalJourneyServer() : ServerScript("PersonalJourneyServer", { SERVERHOOK_CAN_PACKET_RECEIVE }) { }

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != CMSG_QUEST_POI_QUERY || !g_cfg.enabled)
            return true;
        Player* p = session ? session->GetPlayer() : nullptr;
        if (!p || !p->IsInWorld())
            return true;
        WorldPacket copy(packet);
        uint32 count = 0;
        copy >> count;
        if (count > p->GetClientQuestLogSlots() || copy.size() < 4 + 4 * size_t(count))
            return true;
        std::vector<uint32> ids;
        bool mine = false;
        for (uint32 i = 0; i < count; ++i)
        {
            uint32 id = copy.read<uint32>();
            if (std::find(ids.begin(), ids.end(), id) != ids.end())
                continue;
            ids.push_back(id);
            mine = mine || g_lent.count(id);
        }
        if (!mine)
            return true;
        SendPoi(p, ids);
        return false;
    }
};

class PersonalJourneyPlayer : public PlayerScript
{
public:
    PersonalJourneyPlayer() : PlayerScript("PersonalJourneyPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT,
        PLAYERHOOK_ON_DELETE, PLAYERHOOK_CAN_TAKE_QUEST, PLAYERHOOK_ON_PLAYER_QUEST_ACCEPT, PLAYERHOOK_ON_QUEST_ABANDON,
        PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST, PLAYERHOOK_ON_QUEST_COMPUTE_EXP }) { }

    void OnPlayerLogin(Player* player) override
    {
        if (g_cfg.enabled && !player->GetSession()->IsBot())
        {
            Load(player);
            SendState(player, g_players[player->GetGUID().GetCounter()].enabled);
        }
    }

    void OnPlayerLogout(Player* player) override
    {
        for (auto t = g_talks.begin(); t != g_talks.end();)
            t = t->first.first == player->GetGUID().GetCounter() ? g_talks.erase(t) : std::next(t);
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end())
            return;
        if (it->second.state == S_ACTIVE)
        {
            auto l = g_lent.find(it->second.q.shell);
            if (l == g_lent.end() || l->second.holders.size() <= 1)   // party members still need the turn-in
                Relate(it->second.q.giver, it->second.q.ender, it->second.q.shell, false);   // the shell stays his
        }
        else
            Release(it->second, it->first);
        g_players.erase(it);
    }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        for (auto it = g_shellOwner.begin(); it != g_shellOwner.end();)
            it = it->second == guid.GetCounter() ? g_shellOwner.erase(it) : std::next(it);
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey` WHERE `guid` = {}", guid.GetCounter());
    }

    bool OnPlayerCanTakeQuest(Player const* player, Quest const* quest) override
    {
        uint32 id = quest->GetQuestId();
        if (IsShell(id))
        {
            auto it = g_shellOwner.find(id);
            if (it == g_shellOwner.end())
                return false;
            if (it->second == player->GetGUID().GetCounter())
                return true;
            // shared in a party: anyone grouped with its owner may take it too
            Player* owner = ObjectAccessor::FindPlayerByLowGUID(it->second);
            return owner && player->IsInSameGroupWith(owner);
        }
        return !(g_cfg.enabled && g_cfg.hideStandard && Journeying(player));
    }

    void OnPlayerQuestAccept(Player* player, Quest const* quest) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.q.shell != quest->GetQuestId())
        {
            auto l = g_lent.find(quest->GetQuestId());   // a party member took the owner's task
            if (l != g_lent.end())
                l->second.holders.insert(player->GetGUID().GetCounter());
            return;
        }
        it->second.state = S_ACTIVE;
        Save(it->first, it->second);
    }

    void OnPlayerQuestAbandon(Player* player, uint32 questId) override
    {
        if (!IsShell(questId))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.q.shell != questId)
        {
            Drop(questId, player->GetGUID().GetCounter());
            return;
        }
        Release(it->second, it->first);   // dropping it is turning it down: a new one comes after a while
        it->second.nextTry = GameTime::GetGameTime().count() + g_cfg.declineSeconds;
        Save(it->first, it->second);
        PlayerAccess::Marks(player);
    }

    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.q.shell != quest->GetQuestId())
        {
            Drop(quest->GetQuestId(), player->GetGUID().GetCounter());
            return;
        }
        JPlayer& jp = it->second;
        ++jp.finished;
        jp.story.push_back(jp.q.title + ": " + jp.q.objective);
        while (jp.story.size() > 6)
            jp.story.pop_front();
        Release(jp, it->first);
        jp.nextTry = GameTime::GetGameTime().count() + 4;   // the next chapter follows soon, often from the same hands
        jp.lastGiver = 0;
        Save(it->first, jp);
    }

    void OnPlayerQuestComputeXP(Player* player, Quest const* quest, uint32& xp) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        QuestXPEntry const* row = sQuestXPStore.LookupEntry(player->GetLevel());
        auto it = g_players.find(player->GetGUID().GetCounter());
        uint8 type = it != g_players.end() && it->second.q.shell == quest->GetQuestId() ? it->second.q.type : ShellType(quest->GetQuestId());
        uint32 col = type == J_TALK || type == J_EXPLORE ? 4 : type == J_BOUNTY ? 6 : 5;
        uint32 base = row ? row->Exp[col] : player->GetLevel() * 50;
        xp = base;
    }
};

class PersonalJourneyCommand : public CommandScript
{
public:
    PersonalJourneyCommand() : CommandScript("PersonalJourneyCommand") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable journey =
        {
            { "on",     HandleOn,     SEC_PLAYER, Console::No },
            { "off",    HandleOff,    SEC_PLAYER, Console::No },
            { "new",    HandleNew,    SEC_PLAYER, Console::No },
            { "status", HandleStatus, SEC_PLAYER, Console::No },
            { "sync",   HandleSync,   SEC_PLAYER, Console::No },
            { "decline", HandleDecline, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable root = { { "journey", journey } };
        return root;
    }

    static JPlayer* Of(ChatHandler* handler)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
        {
            handler->SendSysMessage("The personal journey is not available on this realm.");
            return nullptr;
        }
        return &g_players[p->GetGUID().GetCounter()];
    }

    static bool HandleOn(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp)
            return true;
        jp->enabled = true;
        jp->nextTry = 0;
        Save(handler->GetSession()->GetPlayer()->GetGUID().GetCounter(), *jp);
        handler->SendSysMessage("|cffe6c35c[Journey]|r Your own journey begins. The usual tasks are hidden from you now; look for"
                                " people near you who have something to ask.");
        PlayerAccess::Marks(handler->GetSession()->GetPlayer());
        SendState(handler->GetSession()->GetPlayer(), true);
        return true;
    }

    static bool HandleOff(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp)
            return true;
        if (jp->state != S_ACTIVE)
            Release(*jp, handler->GetSession()->GetPlayer()->GetGUID().GetCounter());
        jp->enabled = false;
        Save(handler->GetSession()->GetPlayer()->GetGUID().GetCounter(), *jp);
        handler->SendSysMessage("|cffe6c35c[Journey]|r The usual tasks are back. A journey task you hold stays in your log.");
        PlayerAccess::Marks(handler->GetSession()->GetPlayer());
        SendState(handler->GetSession()->GetPlayer(), false);
        return true;
    }

    static bool HandleNew(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp || !jp->enabled)
            return true;
        if (jp->state == S_ACTIVE)
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Finish or abandon the task you hold first.");
            return true;
        }
        Release(*jp, handler->GetSession()->GetPlayer()->GetGUID().GetCounter());
        jp->nextTry = 0;
        PlayerAccess::Marks(handler->GetSession()->GetPlayer());
        handler->SendSysMessage("|cffe6c35c[Journey]|r Someone near you will think of something else.");
        return true;
    }

    // Decline in the quest window (the add-on sends it): the offer goes, and the giver thinks of another kind of task.
    static bool HandleDecline(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp || !jp->enabled || (jp->state != S_OFFERED && jp->state != S_PENDING))
            return true;
        Player* p = handler->GetSession()->GetPlayer();
        jp->declinedType = jp->q.type;
        jp->declinedTarget = jp->q.target;
        jp->forceGiver = jp->pGiverGuid;   // the same person thinks of something else
        Release(*jp, p->GetGUID().GetCounter());
        jp->nextTry = GameTime::GetGameTime().count() + 3;
        PlayerAccess::Marks(p);
        handler->SendSysMessage("|cffe6c35c[Journey]|r Not that one, then. Give them a moment to think of something else.");
        return true;
    }

    // the add-on asks once its UI is up; the login whisper may arrive before it
    static bool HandleSync(ChatHandler* handler)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (p && g_cfg.enabled)
            SendState(p, Journeying(p));
        return true;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp)
            return true;
        static char const* const states[] = { "waiting for someone to ask", "a task is being written", "a task is offered",
                                              "on a task" };
        handler->SendSysMessage(std::string("|cffe6c35c[Journey]|r ") + (jp->enabled ? "On" : "Off") + ", " +
                                states[jp->state] + (jp->q.title.empty() ? "" : ": " + jp->q.title) + ".");
        return true;
    }
};

void AddSC_personal_journey()
{
    new PersonalJourneyWorld();
    new PersonalJourneyPlayer();
    new PersonalJourneyServer();
    new PersonalJourneyTalk();
    new PersonalJourneyCommand();
}
