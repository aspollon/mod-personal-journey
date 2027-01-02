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
#if __has_include("AscensionAccountProgress.h")
#include "AscensionAccountProgress.h"
#endif
#include "Chat.h"
#include "CombatAI.h"
#include "Mail.h"
#include "GameEventMgr.h"
#include "Weather.h"
#include "WorldState.h"
#include "SagaWeapon.h"
#include "CoaChatBridge.h"
#include "CommandScript.h"
#include "Config.h"
#include "Creature.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "WeatherMgr.h"
#include "Timer.h"
#include "GossipDef.h"
#include "GridNotifiers.h"
#include "GridNotifiersImpl.h"
#include "Log.h"
#include "Map.h"
#include "MapMgr.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "PathGenerator.h"
#include "Opcodes.h"
#include "WorldPacket.h"
#include "Player.h"
#include "PoolMgr.h"
#include "PersonalJourney.h"
#include "ReputationMgr.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <shared_mutex>
#include <map>
#include <cmath>
#include <cstring>
#include <fstream>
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
    enum JType : uint8 { J_TALK = 0, J_KILL = 1, J_COLLECT = 2, J_BOUNTY = 3, J_EXPLORE = 4, J_DUNGEON = 5, J_PVP = 6, J_TYPES = 7 };
    // a bounty is a kill quest for one strong foe and borrows the kill shells
    uint8 ShellKind(uint8 type) { return type == J_BOUNTY || type == J_DUNGEON || type == J_PVP ? uint8(J_KILL) : type == J_EXPLORE ? uint8(3) : type; }
    constexpr uint8 ShellKinds = 4;
    constexpr uint32 ExploreCredit = 1;
    constexpr uint32 PvpCredit = 12999;   // "World Invisible Trigger": a battleground kill of an enemy player   // "Waypoint", a creature nobody meets: the explore shells' credit   // talk, kill (bounties too), collect, explore
    enum JState : uint8 { S_NONE = 0, S_PENDING = 1, S_OFFERED = 2, S_ACTIVE = 3, S_CHOOSING = 4 };   // 4: the giver laid out two ways

    struct Config
    {
        bool enabled = true;
        bool hideStandard = true;
        uint32 shellFirst = 9900001;
        uint32 shellsPerType = 300;
        uint32 scanSeconds = 10;
        float offerRadius = 40.0f;
        float huntRadius = 1500.0f;
        float bountyRadius = 2000.0f;
        uint32 bountyMinLevel = 10;
        float exploreRadius = 2500.0f;
        float exploreReach = 35.0f;
        uint32 dungeonMinLevel = 15;
        bool pvp = true;
        uint32 arcChance = 100;         // percent: a task begins a story when none goes on (100: the journey is one long story)
        uint32 heirloomEvery = 12;     // every so many finished tasks the chapter closes with an heirloom
        bool reputation = true;        // the giver's faction gains standing, as with the game's own quests
        uint32 heirloomBountyPct = 3;
        float talkMin = 120.0f;
        float talkMax = 2500.0f;
        uint32 declineSeconds = 60;
        uint32 offerSeconds = 900;
        uint32 maxSides = 2;            // favours asked in talks, beside the saga's task
        uint32 sideChance = 12, sideMinutes = 15;   // percent a minute, and minutes between, that someone near asks one unasked
        uint32 craftChance = 15;        // percent of errands that ask the hero to make something of their own trade
        bool textLog = true;            // every text the model writes goes to PersonalJourney_texts.log as well
        uint32 moneyPerLevel = 40;
        uint32 maxTokens = 2000;
        uint32 travelChance = 10;       // percent: a task sends the hero to someone in another land
        uint32 waysChance = 35;         // percent: the giver lays out two ways and the hero picks one
        uint32 travelAfter = 5;         // tasks done in one zone before a journey is all but certain
        bool plainWording = false;      // a failed answer becomes a plain stock quest instead of waiting for a real one
        uint32 itemChance[J_TYPES] = { 35, 50, 50, 90, 40, 100, 70 };   // percent of tasks that pay in an item, by kind
        uint32 choiceOdds[4] = { 35, 30, 25, 10 };                       // one, two, three or four to choose from
    } g_cfg;

    // Foes the module itself sets out for a task (PersonalStage.inc): a band, or a villain with a few of his own.
    struct Placed
    {
        uint8 kind = 0;                // 0 none, 1 a band to thin, 2 a villain
        uint16 map = 0;
        float x = 0, y = 0, z = 0;
        std::vector<uint32> foes;
        uint32 boss = 0, size = 1;     // 1 a hard foe for one, 5 for a group, 10 for a great company
        bool flees = false;            // he gets away at the last moment
        std::string name;
        uint32 helper = 0;             // who comes to help the hero, if anyone owes him
    };

    // A quest giver, a creature to hunt, an item to gather or a person to visit: what the model may pick from.
    struct Choice
    {
        uint32 entry = 0;      // creature entry, or item entry for gathering
        uint32 source = 0;     // gathering: the creature that carries it
        std::string name;
        std::string where;     // visiting: the place the person stands
        float x = 0, y = 0, z = 0; // exploring: the spot to reach; visiting: where the person stands
        uint16 map = 0;            // visiting far away: the person's map (another continent, perhaps)
        bool faraway = false;          // a journey into another land
        std::string lives;             // exploring: the creatures that really live at the spot
        Placed set;                    // foes set out for it
    };

    // Where a task being planned starts: the hero, or the person he will hand in the task he holds to.
    struct Origin { uint16 map = 0; float x = 0, y = 0, z = 0; uint32 zone = 0, area = 0; };

    struct JQuest
    {
        uint8 type = J_TALK;
        uint32 shell = 0;
        uint32 giver = 0, ender = 0, target = 0, count = 0, zone = 0;
        float tx = 0, ty = 0, tz = 0;   // exploring: the spot to reach
        uint32 target2 = 0, target3 = 0, count2 = 0, count3 = 0;   // a mixed hunt: more kinds of creature
        std::string title, text, objective, progress, done, greeting;
        std::string giverKey, giverName;   // the very person who asked (a townsperson by their spawn); not saved
        uint16 gmap = 0;             // where the giver stood when they asked (not saved)
        float gx = 0, gy = 0;
        Origin endAt;                // where the one who takes it back stands (the next task is written for there)
        std::vector<QuestPOI> poi;   // where the map shows it; worked out again on every Apply
        std::vector<uint32> rewards; // the three items to choose from
        bool side = false;           // a favour asked in a talk: beside the saga, never part of it
        bool taken = false;          // a favour: accepted (an offer not taken lapses)
        time_t offeredAt = 0;
        uint32 atone = 0;            // a favour that mends the hero's name with this people ...
        uint32 atoneGain = 0;        // ... by this much
        Placed set;                  // foes the module sets out for it
    };

    struct JPlayer
    {
        bool enabled = false;
        uint8 state = S_NONE;
        JQuest q;
        std::deque<std::string> story;   // the last quests, one line each, newest last
        uint32 finished = 0;             // journey tasks done in all
        bool pHeirloom = false;          // the task being written closes a chapter with an heirloom
        bool pMixed = false;
        uint32 arcGiver = 0, arcStep = 0, arcLen = 0;   // a story over many tasks: who began it, chapters done, 0 none / 1 going on / 2 last chapter out             // the hunt being written asks for two or three kinds at once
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
        ObjectGuid forceGiver;
        uint8 pWant = 255;              // a conversation asked for this kind of task ...
        uint8 pRole = 0;                // its part in the saga's act: 1 main, 2 local, 3 climax (0 no saga)
        std::string pAsk;               // ... in these words
        std::string pPrompt;            // kept for one more try when the answer comes back broken
        bool pRetried = false;
        std::deque<uint32> recent;      // the last targets, never offered again soon
        std::deque<uint32> recentGivers;  // who asked last (not saved)          // the next task comes from this one (a talk asked for it, or a decline)
        std::vector<Choice> pChoices;
        Origin pAt;                     // where the giver of the task being written stands
        // the next task, written while this one is done: for the place it is handed in
        std::shared_ptr<JPlayer> prep;
        uint32 prepGen = 0;
        uint32 failStreak = 0;
        uint32 zoneStreak = 0, lastZone = 0;   // tasks done in a row in one zone (not saved)
        bool pTravel = false;           // the task being written is a journey
        bool pNamed = true;             // the giver was told the hero's name: otherwise no $N in their words
        uint32 pAtone = 0;              // ... one that makes up with this people
        time_t nextAtone = 0;
        bool pSide = false;             // this copy plans a favour, not the saga's next task
        bool pCraft = false;            // the task being written asks for something the hero makes with their trade
        bool pCraftAsked = false;       // a talk asked for that
        bool pQuiet = false;            // offered beside another task (a giver's second way): no call, no wave
        bool pNoSaga = false;           // not counted as a task of the act (the second way of one task)
        JQuest alt;                     // the giver's second way, offered beside q until the hero takes one
        std::vector<JQuest> sides;      // favours on offer or in hand
        std::map<uint32, std::shared_ptr<JPlayer>> sidesWritten;   // favours being written, by generation (high bit set)
        uint32 sideSerial = 0;
        time_t nextSide = 0;            // when someone near may ask a favour of their own accord
        std::deque<uint8> lastTypes;    // kinds of the last tasks: the saga is no postal round
        time_t takePrepAt = 0;          // handed in: the prepared task is offered on the next tick          // answers in a row that could not be used: the wait grows
        bool prepReady = false, prepOk = false;
        std::string prepText;
        // two ways (way A is q.type / pChoices): written first as the giver's words, the task follows the hero's pick
        uint8 pWayType = 255;
        std::vector<Choice> pWayChoices;
        uint8 wayStage = 0;             // 1 the two ways are being written, 2 laid out and waiting for the pick
        bool wayShown = false;
        time_t wayAt = 0;
        uint32 wayPickA = 0, wayPickB = 0;
        std::string wayScene, wayA, wayB, wayStory;   // wayStory: what the quest text grows from, once picked
    };

    struct Spot { uint16 map; float x, y, z; uint32 entry; uint32 zone = 0; };
    struct Prey { uint16 map; float x, y, z; uint32 entry; uint8 minLevel, maxLevel; bool elite; bool lone = false; };

    struct Done { ObjectGuid::LowType guid; uint32 genId; bool ok; std::string text; };

    std::unordered_map<ObjectGuid::LowType, JPlayer> g_players;       // world thread
    std::unordered_map<uint32, ObjectGuid::LowType> g_shellOwner;     // world thread
    std::unordered_set<uint32> g_lifelessKind, g_lifelessSpawn;       // who lies dead from the start: entries, spawns
    bool Lifeless(uint32 spawn, uint32 entry) { return g_lifelessKind.count(entry) || g_lifelessSpawn.count(spawn); }
    std::vector<Spot> g_givers;                                       // every quest giver spawn
    std::vector<Prey> g_prey;                                         // every spawn that may be hunted
    std::unordered_map<uint32, uint32> g_preyCount;                   // entry -> how many spawns it has
    struct Boss { uint16 map; uint32 entry; uint8 minLevel, maxLevel; };
    std::vector<Boss> g_bosses;                                       // the bosses of the dungeons, with the finder's levels
    std::unordered_map<uint32, std::vector<uint32>> g_loot;           // loot id -> common plain items
    std::unordered_map<uint32, uint32> g_mapArea;                     // zone -> its WorldMapArea id
    std::unordered_map<uint32, uint32> g_continentArea;               // map -> the WorldMapArea of its continent map
    struct MapRect { uint16 map = 0; float left = 0, right = 0, top = 0, bottom = 0; };
    std::unordered_map<uint32, MapRect> g_mapRect;                    // WorldMapArea id -> the square of the world it shows
    std::unordered_map<ObjectGuid::LowType, std::string> g_marksTold; // hero -> the map marks his add-on has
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

    Origin g_at;   // world thread: the choice builders measure from here
    float Dist(float x, float y) { return std::hypot(x - g_at.x, y - g_at.y); }
    Origin OriginAt(uint16 map, float x, float y, float z)
    {
        Origin o;
        o.map = map; o.x = x; o.y = y; o.z = z;
        o.zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, map, x, y, z);
        o.area = sMapMgr->GetAreaId(PHASEMASK_NORMAL, map, x, y, z);
        return o;
    }

    // How many items a quest offers is private and fixed at load; the packets trust it, so it must match the items a
    // shell holds now. An explicit instantiation may name a private member: that is the way in.
    struct ChoiceCountTag { using type = uint32 Quest::*; friend type ChoiceCountOf(ChoiceCountTag); };
    template <typename Tag, typename Tag::type M>
    struct Robber { friend typename Tag::type ChoiceCountOf(Tag) { return M; } };
    template struct Robber<ChoiceCountTag, &Quest::_rewChoiceItemsCount>;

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
            // the log's headers: the saga's task under "Epic", favours under "Reputation" (the add-on names them)
            ZoneOrSort = j.side ? -int32(QUEST_SORT_REPUTATION) : -int32(QUEST_SORT_EPIC);
            RewardMoney = money;
            RewardMoneyDifficulty = 0;
            SuggestedPlayers = j.set.size >= 5 ? j.set.size : 0;   // shown in the log: who goes alone knows what he does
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

    // a line written for someone who knows the name, made fit for one who does not
    void Unnamed(std::string& line)
    {
        for (char const* n : { "$N", "$n" })
        {
            for (std::string const& form : { std::string(", ") + n, std::string(" ") + n + ",", std::string(" ") + n + "!" })
                for (size_t at; (at = line.find(form)) != std::string::npos;)
                    line.replace(at, form.size(), form.back() == ',' ? "," : form.back() == '!' ? "!" : "");
            for (std::string const& form : { std::string(n) + ", ", std::string(n) + "! " })
                for (size_t at; (at = line.find(form)) != std::string::npos;)
                {
                    line.erase(at, form.size());
                    if (at < line.size())
                        line[at] = char(std::toupper(uint8(line[at])));
                }
            for (size_t at; (at = line.find(n)) != std::string::npos;)
                line.replace(at, 2, "stranger");
        }
    }

    // $N as the game fills it in quest texts, for words the add-on or the chat shows as they are
    std::string Named(Player* p, std::string line, bool known)
    {
        if (!known)
        {
            Unnamed(line);
            return line;
        }
        for (char const* n : { "$N", "$n" })
            for (size_t at; (at = line.find(n)) != std::string::npos;)
                line.replace(at, 2, p->GetName());
        return line;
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
            { 2, 4, 4, 1, 3, 1, 1 },   // villager: talk, kill, collect, bounty, explore, dungeon, battleground
            { 1, 6, 1, 3, 3, 2, 3 },   // guard
            { 1, 4, 3, 2, 2, 2, 2 },   // trainer
            { 2, 3, 5, 1, 2, 1, 1 },   // merchant
        };
        return w[r][type];
    }

    // ---- what is around --------------------------------------------------------------------------------------

    // Lying dead where it was put (Narm Faulk waits for a paladin's Symbol of Life): alive to the core, dead to the eye,
    // and no one to talk to.
    bool LiesDead(Creature const* c)
    {
        return c->HasAuraType(SPELL_AURA_FEIGN_DEATH) || c->getStandState() == UNIT_STAND_STATE_DEAD ||
               c->HasUnitFlag2(UNIT_FLAG2_FEIGN_DEATH) || c->HasDynamicFlag(UNIT_DYNFLAG_DEAD);
    }

    // Will they talk to the hero at all? Friends do; and so does a people that is neutral to the hero and not at war with them,
    // if coolly: one choice against a people must not silence a whole land (Chris, 2 Jan 2027). Creatures of no people only as
    // friends: a yellow kobold can be fought, not spoken to.
    bool Talks(Player* p, FactionEntry const* f)
    {
        return f && f->CanHaveReputation() && p->GetReputationRank(f->ID) >= REP_NEUTRAL && !p->GetReputationMgr().IsAtWar(f);
    }
    bool Talks(Creature const* c, Player* p)
    {
        if (c->IsFriendlyTo(p))
            return true;
        FactionTemplateEntry const* t = c->GetFactionTemplateEntry();
        return t && !c->IsHostileTo(p) && Talks(p, sFactionStore.LookupEntry(t->faction));
    }

    struct GiverCheck
    {
        Player* p; float r;
        bool operator()(Creature* c) const
        {
            // friendly, not just "not hostile": a yellow kobold could not be spoken to, only fought (a Freeborn sees many)
            return c->IsAlive() && !LiesDead(c) && c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) && Talks(c, p) && !c->IsInCombat() &&
                   p->IsWithinDist(c, r);
        }
    };

    // Folk who may ask for help besides the usual quest givers: the innkeeper, a cook, a guard, a farmer. Not one
    // whose window would be taken by the quest (a vendor or trainer without a gossip menu).
    struct FolkCheck
    {
        Player* p; float r;
        bool operator()(Creature* c) const
        {
            if (!c->IsAlive() || LiesDead(c) || !Talks(c, p) || c->IsInCombat() || c->IsPet() || c->IsSummon() || c->IsTotem() || c->IsTrigger() ||
                !p->IsWithinDist(c, r))
                return false;
            CreatureTemplate const* t = c->GetCreatureTemplate();
            if (!t || t->type != CREATURE_TYPE_HUMANOID || (t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER))
                return false;
            uint32 f = c->GetNpcFlags();
            return (f & (UNIT_NPC_FLAG_QUESTGIVER | UNIT_NPC_FLAG_GOSSIP)) || f == UNIT_NPC_FLAG_NONE || c->IsGuard();
        }
    };

    // Someone near who asks: the usual quest givers and the folk around alike, by chance, the last few left out where
    // others are there - so the tasks do not all come from the same hands.
    Creature* FindGiver(Player* p, uint32 avoid, std::deque<uint32> const& recentGivers)
    {
        std::list<Creature*> found;
        FolkCheck check{ p, g_cfg.offerRadius };
        Acore::CreatureListSearcher<FolkCheck> searcher(p, found, check);
        Cell::VisitObjects(p, searcher, g_cfg.offerRadius);
        // never the same hands twice running while anyone else stands near, and those of the last few only when all have asked
        auto last = [&](Creature const* c) { return c->GetEntry() == avoid; };
        auto recent = [&](Creature const* c) { return last(c) || std::find(recentGivers.begin(), recentGivers.end(), c->GetEntry()) != recentGivers.end(); };
        if (!std::all_of(found.begin(), found.end(), recent))
            found.remove_if(recent);
        else if (!std::all_of(found.begin(), found.end(), last))
            found.remove_if(last);
        std::vector<std::pair<Creature*, uint32>> pick;
        uint32 total = 0;
        for (Creature* c : found)
        {
            uint32 w = c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) ? 30 : 20;
            w = w * 30 / std::max<uint32>(10, uint32(p->GetDistance(c)));   // the nearer, the likelier
            pick.emplace_back(c, std::max<uint32>(1, w));
            total += std::max<uint32>(1, w);
        }
        if (!total)
            return nullptr;
        uint32 roll = Rand(1, total);
        for (auto const& [c, w] : pick)
        {
            if (roll <= w)
                return c;
            roll -= w;
        }
        return pick.back().first;
    }

    // One of the folk asks for help: from now on he hands out and takes back tasks (his kind, until a restart, and
    // after it for as long as a task of his is held).
    void MakeGiver(Creature* c)
    {
        if (c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER))
            return;
        c->SetNpcFlag(UNIT_NPC_FLAG_QUESTGIVER);
        const_cast<CreatureTemplate*>(c->GetCreatureTemplate())->npcflag |= UNIT_NPC_FLAG_QUESTGIVER;
        g_givers.push_back({ uint16(c->GetMapId()), c->GetPositionX(), c->GetPositionY(), c->GetPositionZ(), c->GetEntry(), c->GetZoneId() });
    }

    // Is the land around a spot meant for the hero's level? World Journey writes each zone's levels into the creature
    // templates, so the creatures living there tell; with none around, the place is taken as harmless.
    bool Suits(Player* p, uint16 map, float x, float y)
    {
        uint32 n = 0, sum = 0;
        for (Prey const& s : g_prey)
            if (s.map == map && !s.elite && std::fabs(s.x - x) < 200.0f && std::fabs(s.y - y) < 200.0f)
            {
                sum += s.minLevel;
                if (++n >= 30)
                    break;
            }
        return !n || sum / n <= p->GetLevel() + 3;
    }

    // Can the hero get there on foot? Only where the navigation mesh finds a way not much longer than the straight line,
    // even inside one zone: a city's zone takes in the mountains around it.
    bool Reachable(Player* p, uint16 map, float x, float y, float z)
    {
        if (!Suits(p, map, x, y))
            return false;
        if (p->GetMapId() != g_at.map)   // planned for a land across the sea: its navigation mesh is not the hero's
            return true;
        // corner points only, so long ways fit; a way cut short still counts when it got most of the way there
        PathGenerator path(p);
        path.SetUseStraightPath(true);
        path.SetPathLengthLimit(std::max(800.0f, Dist(x, y) * 3.0f));
        float straight = Dist(x, y);
        if (!path.CalculatePath(g_at.x, g_at.y, g_at.z, x, y, z, false) || (path.GetPathType() & (PATHFIND_NOPATH | PATHFIND_SHORT | PATHFIND_SHORTCUT)))
            return false;
        Movement::PointsArray const& pts = path.GetPath();
        if (pts.empty())
            return false;
        float len = 0.0f;
        for (size_t i = 1; i < pts.size(); ++i)
            len += (pts[i] - pts[i - 1]).length();
        G3D::Vector3 const& end = pts.back();
        float left = std::sqrt((end.x - x) * (end.x - x) + (end.y - y) * (end.y - y));
        // the way out of a city through its gate is long; a mountain range or the sea finds no way at all
        if (path.GetPathType() & PATHFIND_NORMAL)
            return len <= straight * 2.5f + 400.0f;
        // most of the way, no huge detour, and not stopped at the foot of a cliff below the spot
        return left <= straight * 0.35f && len <= straight * 2.0f + 400.0f && std::fabs(end.z - z) < 15.0f;
    }

    // The side as the tale should see it; mod-freeborn's templates mark a hero who walks with no side.
    std::string SideWord(Player* p)
    {
        static uint32 const freeborn = sConfigMgr->GetOption<uint32>("Freeborn.FactionTemplate", 9910, false);
        static uint32 const outcast = sConfigMgr->GetOption<uint32>("Freeborn.OutcastFactionTemplate", 9911, false);
        if (p->GetFaction() == freeborn)
            return "a Freeborn, sworn to neither Alliance nor Horde: welcome wherever their deeds have earned it, so their"
                   " errands may lead into the lands of either side, and their choices weigh with every people";
        if (p->GetFaction() == outcast)
            return "an outcast, shunned by every people and hunted by their guards";
        return p->GetTeamId() == TEAM_ALLIANCE ? "of the Alliance" : "of the Horde";
    }

    // Friendly as the game itself judges it: standing first (a Freeborn's faction template is friend to no town),
    // the faction template only where there is no standing to ask.
    bool Welcomes(Player* p, FactionTemplateEntry const* theirs, FactionTemplateEntry const* mine)
    {
        FactionEntry const* f = sFactionStore.LookupEntry(theirs->faction);
        if (f && f->CanHaveReputation())
        {
            ReputationRank rank = p->GetReputationRank(f->ID);
            return rank >= REP_FRIENDLY || (rank >= REP_NEUTRAL && theirs->IsFriendlyTo(*mine)) || Talks(p, f);
        }
        return theirs->IsFriendlyTo(*mine);
    }

#include "PersonalPlot.inc"

    // Text the model wrote after losing the thread (seen: "nailsnailsy same as the które which we've shared same as the
    // rest of thes"): letters of another alphabet, a three-word run said over and over, or no end to the last sentence.
    bool Garbled(std::string const& text)
    {
        if (text.empty())
            return false;
        for (unsigned char c : text)
            if (c >= 0xC4)   // past Latin-1's accents (é, ü): Polish, Cyrillic, CJK and the like
                return true;
        std::string t = text;
        while (!t.empty() && std::isspace(uint8(t.back())))
            t.pop_back();
        char last = t.empty() ? '.' : t.back();
        if (t.size() > 40 && !std::strchr(".!?\"')*~", last))
            return true;
        std::vector<std::string> words;
        std::istringstream in(Lower(t));
        for (std::string w; in >> w;)
        {
            while (!w.empty() && !std::isalpha(uint8(w.back())))
                w.pop_back();
            if (!w.empty())
                words.push_back(w);
        }
        std::map<std::string, uint32> runs;
        for (size_t i = 0; i + 2 < words.size(); ++i)
            if (++runs[words[i] + " " + words[i + 1] + " " + words[i + 2]] >= 3)
                return true;
        for (std::string const& w : words)   // a word stuttered into itself ("nailsnails")
            for (size_t n = 4; n * 2 <= w.size(); ++n)
                if (w.compare(0, n, w, n, n) == 0)
                    return true;
        return false;
    }

    // What a creature is, for the model: it described trolls and boars as "eight-legged horrors" when it had only names.
    std::string KindOf(uint32 entry)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        if (!t)
            return "";
        if (t->type == CREATURE_TYPE_BEAST)
        {
            switch (t->family)
            {
                case CREATURE_FAMILY_WOLF: return "a wolf";
                case CREATURE_FAMILY_CAT: return "a big cat";
                case CREATURE_FAMILY_SPIDER: return "a spider";
                case CREATURE_FAMILY_BEAR: return "a bear";
                case CREATURE_FAMILY_BOAR: return "a boar";
                case CREATURE_FAMILY_CROCOLISK: return "a crocolisk";
                case CREATURE_FAMILY_CARRION_BIRD: return "a vulture";
                case CREATURE_FAMILY_CRAB: return "a crab";
                case CREATURE_FAMILY_GORILLA: return "a gorilla";
                case CREATURE_FAMILY_RAPTOR: return "a raptor";
                case CREATURE_FAMILY_TALLSTRIDER: return "a tallstrider";
                case CREATURE_FAMILY_HYENA: return "a hyena";
                case CREATURE_FAMILY_BAT: return "a bat";
                case CREATURE_FAMILY_WIND_SERPENT: return "a wind serpent";
                case CREATURE_FAMILY_SCORPID: return "a scorpid";
                case CREATURE_FAMILY_TURTLE: return "a turtle";
                case CREATURE_FAMILY_SERPENT: return "a serpent";
                case CREATURE_FAMILY_RAVAGER: return "a ravager";
                case CREATURE_FAMILY_WASP: return "a wasp";
                case CREATURE_FAMILY_WORM: return "a worm";
                default: return "a beast";
            }
        }
        switch (t->type)
        {
            case CREATURE_TYPE_HUMANOID: return "a humanoid";
            case CREATURE_TYPE_UNDEAD: return "an undead";
            case CREATURE_TYPE_ELEMENTAL: return "an elemental";
            case CREATURE_TYPE_DEMON: return "a demon";
            case CREATURE_TYPE_DRAGONKIN: return "a dragonkin";
            case CREATURE_TYPE_GIANT: return "a giant";
            case CREATURE_TYPE_MECHANICAL: return "a machine";
            default: return "";
        }
    }

    // Hunting grounds come from the spawn table, not from what happens to be loaded around a town.
    std::vector<Choice> HuntChoices(Player* p, bool elite, bool loose = false)
    {
        FactionTemplateEntry const* mine = p->GetFactionTemplateEntry();
        float range = elite ? g_cfg.bountyRadius : g_cfg.huntRadius;
        int32 lvl = int32(p->GetLevel());
        struct Near { Prey const* s; float d; bool fits; };
        std::vector<Near> nearby;
        for (Prey const& s : g_prey)
        {
            if (s.map != g_at.map || s.elite != elite || s.lone || (!elite && g_preyCount[s.entry] < 3))
                continue;   // a creature that lives once or twice (a named one) is no pack to thin
            float d = Dist(s.x, s.y);
            if (d > range || d < 25.0f)
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            // hostile, or neutral (the yellow boars and wolves of a starting zone) unless they are people of a town
            if (!t || !theirs || !mine || Welcomes(p, theirs, mine) ||
                (!theirs->IsHostileTo(*mine) && t->type == CREATURE_TYPE_HUMANOID))
                continue;
            bool fits = elite ? (int32(s.maxLevel) >= lvl - 3 && int32(s.minLevel) <= lvl + 1)
                              : (int32(s.maxLevel) >= lvl - 5 && int32(s.minLevel) <= lvl + 2);
            nearby.push_back({ &s, d, fits });
        }
        bool anyFits = std::any_of(nearby.begin(), nearby.end(), [](Near const& n) { return n.fits; });
        if (elite && !anyFits)
            return {};
        // the level window may be off where World Journey rescales a zone: then simply the nearest
        std::sort(nearby.begin(), nearby.end(), [](Near const& a, Near const& b) { return a.d < b.d; });
        std::vector<Choice> out;
        uint32 tries = 0;   // each look at the navigation mesh costs a little
        for (Near const& n : nearby)
        {
            if ((anyFits && !n.fits) || std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == n.s->entry; }))
                continue;
            if (++tries > 40 || (loose ? !Suits(p, n.s->map, n.s->x, n.s->y) : !Reachable(p, n.s->map, n.s->x, n.s->y, n.s->z)))
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(n.s->entry);
            out.push_back({ n.s->entry, 0, t->Name, PlaceOf(n.s->map, n.s->x, n.s->y, n.s->z) });
            if (out.size() >= (elite ? 3u : 12u))
                break;
        }
        // the nearest dozen kinds, six of them at random: not always the same troggs
        std::shuffle(out.begin(), out.end(), g_rng);
        if (out.size() > (elite ? 3u : 6u))
            out.resize(elite ? 3u : 6u);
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
        std::vector<Spot const*> nearby, giver;
        for (Spot const& s : g_givers)
            if (s.map == g_at.map && s.entry == giverEntry)
                giver.push_back(&s);
        for (Spot const& s : g_givers)
        {
            if (s.map != g_at.map || s.entry == giverEntry)
                continue;
            float d = Dist(s.x, s.y);
            if (d < g_cfg.talkMin || d > g_cfg.talkMax)
                continue;
            // far from the giver too, not only from where the task was planned: no word carried across a square
            if (std::any_of(giver.begin(), giver.end(), [&](Spot const* g) { return std::hypot(g->x - s.x, g->y - s.y) < g_cfg.talkMin; }))
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            if (!t || !theirs || !mine || !Welcomes(p, theirs, mine))
                continue;
            nearby.push_back(&s);
        }
        std::shuffle(nearby.begin(), nearby.end(), g_rng);
        std::vector<Choice> out;
        for (Spot const* s : nearby)
        {
            if (std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == s->entry; }))
                continue;
            if (!Reachable(p, s->map, s->x, s->y, s->z))
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s->entry);
            std::string who = t->Name + (t->SubName.empty() ? "" : " <" + t->SubName + ">");
            out.push_back({ s->entry, 0, who, PlaceOf(s->map, s->x, s->y, s->z), s->x, s->y, s->z });
            if (out.size() >= 5)
                break;
        }
        return out;
    }

    // Someone in another land who needs word: any zone on any continent the hero is high enough for (World Journey
    // sets each zone's floor in its creatures), friendly people only. Not walked: boats, zeppelins and flights count.
    // Two of the nearest zones on this continent, then two from anywhere.
    std::vector<Choice> TravelChoices(Player* p, uint32 giverEntry, uint32 onlyZone = 0)
    {
        FactionTemplateEntry const* mine = p->GetFactionTemplateEntry();
        std::unordered_map<uint32, std::vector<Spot const*>> byZone;
        for (Spot const& s : g_givers)
        {
            if (!s.zone || s.zone == g_at.zone || s.entry == giverEntry || (onlyZone && s.zone != onlyZone))
                continue;
            MapEntry const* m = sMapStore.LookupEntry(s.map);
            if (!m || m->Instanceable())
                continue;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
            if (!t || !theirs || !mine || !Welcomes(p, theirs, mine))
                continue;
            byZone[s.zone].push_back(&s);
        }
        struct Z { uint32 zone; Spot const* s; float d; };
        std::vector<Z> zones;
        for (auto& [zone, list] : byZone)
        {
            Spot const* s = list[Rand(0, uint32(list.size()) - 1)];
            if (!Suits(p, s->map, s->x, s->y))
                continue;
            float d = s->map == g_at.map ? Dist(s->x, s->y) : 1e9f;
            zones.push_back({ zone, s, d });
        }
        std::sort(zones.begin(), zones.end(), [](Z const& a, Z const& b) { return a.d < b.d; });
        std::vector<Z> pick;
        for (Z const& z : zones)
            if (z.d < 1e9f && pick.size() < 2)
                pick.push_back(z);
        std::shuffle(zones.begin(), zones.end(), g_rng);
        for (Z const& z : zones)
            if (pick.size() < 4 && std::none_of(pick.begin(), pick.end(), [&](Z const& o) { return o.zone == z.zone; }))
                pick.push_back(z);
        std::vector<Choice> out;
        for (Z const& z : pick)
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(z.s->entry);
            Choice c;
            c.entry = z.s->entry;
            c.name = t->Name + (t->SubName.empty() ? "" : " <" + t->SubName + ">");
            c.where = PlaceOf(z.s->map, z.s->x, z.s->y, z.s->z);
            c.x = z.s->x; c.y = z.s->y; c.z = z.s->z;
            c.map = z.s->map;
            c.faraway = true;
            out.push_back(c);
        }
        return out;
    }

    // Places worth a look: other parts of the land around, named by the game's own area names, at a spawn there.
    // What the hero can make with a trade they learned (cooking, first aid, smithing ...): one choice per item, its
    // trade as `where`. The server knows the recipes; no add-on needed.
    std::vector<Choice> CraftChoices(Player* p)
    {
        std::vector<Choice> out;
        std::set<uint32> seen;
        for (auto const& [spellId, ps] : p->GetSpellMap())
        {
            if (!ps || ps->State == PLAYERSPELL_REMOVED || !ps->Active)
                continue;
            SpellInfo const* si = sSpellMgr->GetSpellInfo(spellId);
            if (!si)
                continue;
            uint32 item = 0;
            for (uint8 e = 0; e < MAX_SPELL_EFFECTS; ++e)
                if (si->Effects[e].Effect == SPELL_EFFECT_CREATE_ITEM && si->Effects[e].ItemType)
                    item = si->Effects[e].ItemType;
            if (!item || seen.count(item))
                continue;
            SkillLineEntry const* trade = nullptr;
            auto bounds = sSpellMgr->GetSkillLineAbilityMapBounds(spellId);
            for (auto it = bounds.first; it != bounds.second && !trade; ++it)
                if (SkillLineEntry const* sl = sSkillLineStore.LookupEntry(it->second->SkillLine))
                    if (sl->categoryId == SKILL_CATEGORY_PROFESSION || sl->categoryId == SKILL_CATEGORY_SECONDARY)
                        trade = sl;
            ItemTemplate const* t = sObjectMgr->GetItemTemplate(item);
            if (!trade || !t || t->Quality == ITEM_QUALITY_POOR)
                continue;
            seen.insert(item);
            Choice c;
            c.entry = item;
            c.name = t->Name1;
            c.where = trade->name[0] ? trade->name[0] : "a trade";
            out.push_back(c);
        }
        std::shuffle(out.begin(), out.end(), g_rng);
        if (out.size() > 6)
            out.resize(6);
        return out;
    }

    // the area is still dark on the hero's map: a scout's errand there tells something new
    bool Explored(Player* p, uint32 area)
    {
        AreaTableEntry const* a = sAreaTableStore.LookupEntry(area);
        if (!a || a->exploreFlag == 0)
            return false;
        uint32 offset = a->exploreFlag / 32;
        if (offset >= PLAYER_EXPLORED_ZONES_SIZE)
            return false;
        return p->GetUInt32Value(PLAYER_EXPLORED_ZONES_1 + offset) & (1u << (a->exploreFlag % 32));
    }

    std::vector<Choice> ExploreChoices(Player* p, bool loose = false)
    {
        uint32 here = g_at.area;
        std::vector<Spot> spots;
        for (Prey const& s : g_prey)
            if (s.map == g_at.map)
            {
                float d = Dist(s.x, s.y);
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
            if (!area || seen.count(area) || AreaName(area).empty() || Explored(p, area) ||
                (loose ? !Suits(p, s.map, s.x, s.y) : !Reachable(p, s.map, s.x, s.y, s.z)))
                continue;
            seen.insert(area);
            Choice c;
            c.entry = area;
            c.name = PlaceOf(s.map, s.x, s.y, s.z);
            c.where = c.name;
            c.x = s.x; c.y = s.y; c.z = s.z;
            // what is really there, so the story does not invent tombs and horrors
            std::vector<std::string> names;
            for (Prey const& o : g_prey)
            {
                if (o.map != s.map || names.size() >= 3 || std::hypot(o.x - s.x, o.y - s.y) > 80.0f)
                    continue;
                CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(o.entry);
                if (t && std::find(names.begin(), names.end(), t->Name) == names.end())
                    names.push_back(t->Name);
            }
            for (std::string const& n : names)
                c.lives += (c.lives.empty() ? "" : ", ") + n;
            out.push_back(c);
        }
        return out;
    }

    // A dungeon of the hero's level (the dungeon finder takes him there) and one of its bosses.
    std::vector<Choice> DungeonChoices(Player* p)
    {
        if (p->GetLevel() < g_cfg.dungeonMinLevel)
            return {};
        std::vector<Boss const*> fit;
        for (Boss const& b : g_bosses)
            if (p->GetLevel() + 1 >= b.minLevel && p->GetLevel() <= b.maxLevel + 2)
                fit.push_back(&b);
        std::shuffle(fit.begin(), fit.end(), g_rng);
        std::vector<Choice> out;
        for (Boss const* b : fit)
        {
            MapEntry const* m = sMapStore.LookupEntry(b->map);
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(b->entry);
            if (!m || !t)
                continue;
            out.push_back({ b->entry, 0, t->Name, std::string("the dungeon ") + m->name[0] });
            if (out.size() >= 4)
                break;
        }
        return out;
    }

    // A battleground: enemy players to beat. One choice; the giver tells where the fight is.
    std::vector<Choice> PvpChoices(Player* p)
    {
        if (!g_cfg.pvp || p->GetLevel() < 10)
            return {};
        Choice c;
        c.entry = PvpCredit;
        c.name = p->GetTeamId() == TEAM_ALLIANCE ? "soldiers of the Horde" : "soldiers of the Alliance";
        c.where = "a battleground (the battleground queue takes you there)";
        return { c };
    }

    // ---- the words -------------------------------------------------------------------------------------------

    // Reasoning models leave their thinking in the text: everything up to the last closing tag goes.
    std::string StripThoughts(std::string text)
    {
        for (char const* close : { "</thought>", "</think>", "</thinking>", "</reasoning>" })
        {
            size_t at = Lower(text).rfind(close);
            if (at == std::string::npos)
                continue;
            // nothing after the closing tag: the answer sat inside the block
            std::string after = text.substr(at + std::strlen(close));
            text = after.find_first_not_of(" \r\n\t") != std::string::npos ? after : text.substr(0, at);
        }
        for (char const* open : { "<thought>", "<think>", "<thinking>", "<reasoning>" })
        {
            size_t at = Lower(text).find(open);
            if (at == std::string::npos)
                continue;
            // an unclosed block after the answer is thinking that ran out of room; one opening the reply is only a
            // tag (small local models put it before everything)
            if (text.find_first_not_of(" \r\n\t") < at)
                text = text.substr(0, at);
            else
                text.erase(at, std::strlen(open));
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
        // a bare "N" is the hero's name with its $ lost
        for (size_t i = 0; i < out.size(); ++i)
            if (out[i] == 'N' && (i == 0 || !std::isalnum(uint8(out[i - 1]))) && out[i - (i ? 1 : 0)] != '$' &&
                (i + 1 == out.size() || !std::isalnum(uint8(out[i + 1]))))
                out.insert(i++, 1, '$');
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

    // The answer's form: the service holds the model to these fields; what goes in them is the model's own.
    std::string const WaysSchema = R"({"type":"object","properties":{"scene":{"type":"string"},"way_a":{"type":"string"},)"
        R"("way_b":{"type":"string"},"pick_a":{"type":"integer"},"pick_b":{"type":"integer"},)"
        R"("a_text":{"type":"string"},"a_objective":{"type":"string"},"a_progress":{"type":"string"},"a_done":{"type":"string"},)"
        R"("b_text":{"type":"string"},"b_objective":{"type":"string"},"b_progress":{"type":"string"},"b_done":{"type":"string"}},)"
        R"("required":["scene","way_a","way_b","pick_a","pick_b","a_text","a_objective","a_progress","a_done",)"
        R"("b_text","b_objective","b_progress","b_done"]})";
    std::string const QuestSchema = R"({"type":"object","properties":{"pick":{"type":"integer"},"greeting":{"type":"string"},)"
        R"("title":{"type":"string"},"text":{"type":"string"},"objective":{"type":"string"},"progress":{"type":"string"},)"
        R"("done":{"type":"string"},"story":{"type":"string","enum":["on","end"]},"aftermath":{"type":"string"},"honor":{"type":"string"}},)"
        R"("required":["pick","greeting","title","text","objective","progress","done"]})";

    // One field of a flat JSON object: a string (escapes undone) or a number as text; empty when it is not there.
    std::string JsonField(std::string const& text, char const* key)
    {
        std::string k = std::string("\"") + key + "\"";
        size_t at = text.find(k);
        if (at == std::string::npos)
            return "";
        at = text.find(':', at + k.size());
        if (at == std::string::npos)
            return "";
        at = text.find_first_not_of(" \t\r\n", at + 1);
        if (at == std::string::npos)
            return "";
        std::string out;
        if (text[at] != '"')
        {
            while (at < text.size() && (std::isdigit(uint8(text[at])) || text[at] == '-'))
                out += text[at++];
            return out;
        }
        for (size_t i = at + 1; i < text.size(); ++i)
        {
            char c = text[i];
            if (c == '"')
                return out;
            if (c == '\\' && i + 1 < text.size())
            {
                char e = text[++i];
                if (e == 'n') out += ' ';
                else if (e == 't') out += ' ';
                else if (e == 'u' && i + 4 < text.size()) { out += '\''; i += 4; }   // a curly quote, mostly
                else out += e;
                continue;
            }
            out += c;
        }
        return out;
    }

    std::string SagaSection(Player* p, uint8 role);
    bool SagaOn();

    // the player's own roleplay sheet: who they say they are; the world may know of it, it is not to be retold
    std::string SheetLine(Player* p)
    {
        std::string sheet = CoaChatBridge::Sheet(p);
        return sheet.empty() ? std::string() : "Who the hero is, in their own words (let it shape what fits them - their past, their"
                                               " people, what they care about - without retelling it):" + sheet + "\n";
    }

    // who asks, who the hero is, what went before: the head of every task prompt
    std::string TaskContext(Player* p, JPlayer const& jp, CreatureTemplate const* t, std::string const& giverName)
    {
        std::ostringstream s;
        std::string const title = giverName != t->Name ? t->Name : t->SubName;   // a named townsperson: their kind is the title
        s << "Quest giver: " << giverName << (title.empty() ? "" : " <" + title + ">") << ", "
          << RoleWord(RoleOf(t)) << ", in " << PlaceOf(g_at.map, g_at.x, g_at.y, g_at.z)
          << ".\n";
        ChrRacesEntry const* race = sChrRacesStore.LookupEntry(p->getRace());
        ChrClassesEntry const* cls = sChrClassesStore.LookupEntry(p->getClass());
        s << "The hero: a " << (race ? race->name[0] : "") << " " << (cls ? cls->name[0] : "") << ", " << SideWord(p) << ".";
        if (jp.pNamed)
            s << " Wherever you use the hero's name, write $N exactly (the game puts the name in); never give the hero any"
                 " other name.\n";
        else   // what the giver has never been told, they cannot say
            s << " The quest giver has never been told the hero's name: never write $N or any name for the hero; call them"
                 " traveller, friend or stranger, or by what can be seen of them.\n";
        s << SheetLine(p);
        if (jp.story.empty())
            s << "Their story so far: this is the start of their journey.\n";
        else
        {
            s << "Their story so far:\n";
            for (std::string const& l : jp.story)
                s << "- " << l << "\n";
        }
        s << SagaSection(p, jp.pRole);
        Creature const* gk = ObjectAccessor::GetCreature(*p, jp.pGiverGuid);
        std::string known = CoaChatBridge::RecallPartner(p, gk ? CoaChatBridge::NpcKey(gk) : "n" + std::to_string(t->Entry),
                                                         jp.story.empty() ? "" : jp.story.back(), 4);
        if (!known.empty())
            s << "What the quest giver knows of the hero (from their own dealings, or as told around here - let it colour the"
                 " words where it fits, as something heard if it is hearsay):\n" << known;
        Creature const* gc = ObjectAccessor::GetCreature(*p, jp.pGiverGuid);
        std::string const stand = CoaChatBridge::StandingLine(p, gc ? CoaChatBridge::NpcKey(gc) : "n" + std::to_string(t->Entry));
        if (!stand.empty())
            s << "The quest giver toward the hero, for the quest text: " << stand << "\n";
        if (FactionTemplateEntry const* ft = sFactionTemplateStore.LookupEntry(t->faction))
            if (FactionEntry const* f = sFactionStore.LookupEntry(ft->faction); f && f->CanHaveReputation() && p->GetReputationRank(f->ID) == REP_NEUTRAL)
                s << "The quest giver's people do not think much of the hero at present: they ask because they need someone, civil but cool, and a little"
                     " doubtful whether the hero is the right one.\n";
        if (jp.pAtone)
            s << "This task is a way to make amends. " << FactionName(jp.pAtone) << " want nothing to do with the hero (" << RankWord(p->GetReputationRank(jp.pAtone))
              << "). The quest giver has dealings with them - kin, trade or an old debt, whatever suits who they are - and is willing to put in a word: this task does"
                 " a good turn to people of " << FactionName(jp.pAtone) << ", and the quest giver will see that they hear who did it. Say plainly in the text for whom it is"
                 " and what it may mend; not all at once, but a beginning. The DONE line says that word of it goes to them.\n";
        if (!jp.pAsk.empty())
            s << "Just now, talking with the hero, the quest giver asked for help: \"" << jp.pAsk << "\". This task is that request:"
                 " tell it as following straight from the talk.\n";
        if (!jp.wayStory.empty())
            s << jp.wayStory << "\n";
        return s.str();
    }

    // the kind of task and what to choose it from
    std::string TaskMenu(JPlayer const& jp, uint8 type, std::vector<Choice> const& choices)
    {
        std::ostringstream s;
        switch (type)
        {
            case J_TALK: s << (jp.pTravel
                              ? "The task: a journey. The quest giver sends the hero ($N) to someone far away in another land,"
                                " with word, a plea or a warning that matters enough for the long road. The hero finds his own way"
                                " there (roads, boats, zeppelins, flights): do not describe the route. That person receives it and"
                                " the hero's road goes on from there; they are not the hero, so speak of them. Choose who:\n"
                              : "The task: the quest giver asks the hero ($N) to carry a message or news to someone in another"
                                " place. That person receives it; they are not the hero, so speak of them, not to them. Choose"
                                " who:\n"); break;
            case J_KILL: s << (jp.pMixed ? "The task: drive off ALL of these creatures that trouble the area; the story names"
                                           " every one of them (write PICK: 1):\n"
                                         : "The task: drive off creatures that trouble the area. Choose which:\n"); break;
            case J_BOUNTY: s << "The task: bring down one strong, dangerous foe; the hero may want companions for it. Choose which:\n"; break;
            case J_DUNGEON: s << "The task: go into a dungeon with companions and bring down its master. Choose which:\n"; break;
            case J_PVP: s << "The task: join the fighting on a battleground and defeat enemy soldiers of the other faction"
                             " there (real enemies, other adventurers).\n"; break;
            case J_EXPLORE: s << "The task: go and look at a place - scout it, find out what goes on there, see it with their own eyes -"
                                 " and come back to tell. Choose where:\n"; break;
            default: s << (jp.pCraft ? "The task: the quest giver has heard the hero knows a trade, and asks them to make something with"
                                       " it and bring it (the hero makes it themselves, from their own materials). Tell how the giver"
                                       " heard of the hero's skill and why they need it. Choose what:\n"
                                     : "The task: bring back things these creatures carry. Choose what:\n"); break;
        }
        for (size_t i = 0; i < choices.size(); ++i)
        {
            s << (i + 1) << ". " << choices[i].name;
            if (type == J_KILL || type == J_BOUNTY)
            {
                std::string kind = KindOf(choices[i].entry);
                if (!kind.empty()) s << " (" << kind << ")";
                if (!choices[i].lives.empty()) s << " - " << choices[i].lives;
                if (choices[i].set.flees) s << "; this one will get away wounded at the end: do not write of a death";
            }
            if (type == J_TALK || type == J_KILL || type == J_BOUNTY) s << (type == J_TALK ? " in " : " near ") << choices[i].where;
            if (type == J_EXPLORE) s << (choices[i].lives.empty() ? " - open land, no creatures to speak of"
                                                                  : " - what lives there: " + choices[i].lives);
            if (type == J_DUNGEON || type == J_PVP) s << " in " << choices[i].where;
            if (type == J_COLLECT) s << (jp.pCraft ? " (the hero can make it: " + choices[i].where + ")" : " (carried by " + choices[i].where + ")");
            s << "\n";
        }
        return s.str();
    }

    // Words (small letters) about somebody who would have to stand somewhere and does not: the realm sets out foes, never a
    // wounded scout. One came out of nowhere in a choice, and the whole tale was spoiled (Chris, 2 Jan 2027).
    bool AboutNobody(std::string const& words)
    {
        for (char const* who : { "wounded", "captive", "captured", "prisoner", "survivor", "hostage", "caravan", "eyewitness", "informant", "witness",
                                 "trembling", "frightened guard", "dying", "injured", "lost scout", "the scout who", "refugee", "interrogat", "question the",
                                 "lieutenant" })
            if (words.find(who) != std::string::npos)
                return true;
        return false;
    }

    std::string BuildPrompt(Player* p, JPlayer const& jp, CreatureTemplate const* t, std::string const& giverName, uint8 type,
                            std::vector<Choice> const& choices)
    {
        std::ostringstream s;
        s << "You write one quest for a World of Warcraft roleplay server. Write in English, warm and in the world's own"
             " voice, no game terms like 'quest', 'level' or 'XP'.\n";
        s << TaskContext(p, jp, t, giverName) << TaskMenu(jp, type, choices);
        s << "Speak only of the creatures and places in this list, as what they are (the kind in brackets, the names given):"
             " never turn them into something else and never add monsters, crypts, tombs or ruins the list does not name."
             " The hero will look for everyone you mention: so nobody who waits out there to be met, helped, freed or heard (a wounded scout,"
             " a captive, a survivor) unless the list names them. Nobody such exists.\n";
        if (type == J_EXPLORE)
            s << "Nothing needs to be fought or gathered there: the hero only goes, looks and comes back. Do not ask the hero to"
                 " slay, clear or collect anything.\n";
        if (jp.pHeirloom)
            s << "This task closes a long chapter of the hero's journey. The quest giver has an heirloom that has been in their"
                 " family for generations (or one their family lost, which this task brings back) and, in thanks for all the"
                 " hero has done, will hand it over when the task is done. Let the text and the DONE line tell of it.\n";
        s << "Every line is spoken by one person in the first person, from their own point of view: they say I and me,"
             " never their own name, and never speak of themselves as someone else. Do not begin any line with a speaker's"
             " name or a label.\n";
        s << "Write only words the quest giver speaks: no actions or gestures (no *nods*, no 'he smiles'), and never say"
             " what the hero does, says or feels.\n";
        if (!SagaOn() && jp.arcLen && jp.arcStep == 0)
            s << "This task begins a story that will go on over many tasks: a trouble too big for one errand.\n";
        else if (!SagaOn() && jp.arcLen)
            s << "This task is chapter " << (jp.arcStep + 1) << " of the hero's ongoing story (the earlier quests above)"
              << (t->Entry == jp.arcGiver ? ", told by the same giver" : ", now picked up by this giver, who has heard of it")
              << ". Carry it on; end it only where it has truly come to its end.\n";
        // no sample reasons here: the model copies whatever concrete example it is given into every quest
        s << "Every task needs a reason of its own that belongs to this place, this giver and these targets: who needs it"
             " done and why. Tie it to what happened before, so the tasks read as one tale that grows.\n";
        s << "The OBJECTIVE names the target plainly (who to bring word to, what to slay or gather, where to go). Never say how"
             " many anywhere: the game decides the number and shows it.\n";
        s << "The TEXT tells a little story in three to five sentences: what happened, who is affected, why it matters to"
             " the giver. The DONE line answers what the hero did and closes that story in one or two sentences.\n";
        s << "The GREETING is the first thing the giver calls out to catch the hero's eye as they pass: one short,"
             " natural sentence in the giver's own voice" << (jp.pNamed ? ", with $N," : ", without any name for the hero,")
          << " that fits who the giver is and what weighs on them.\n";
        s << "Make it fit the giver's role and, if there is one, continue their story. Do not think out loud, do not explain."
             " Reply with one JSON object and nothing else, its fields filled with your own words, like this example:\n"
             "{\"pick\": 2, \"greeting\": \"" << (jp.pNamed ? "$N, over here!" : "You there, over here!")
          << " You look like you can keep your head in a fire.\", "
             "\"title\": \"Smoke over the Old Mill\", "
             "\"text\": \"Something has been setting fires near the old mill, and my men are spread thin. Will you look into it?\", "
             "\"objective\": \"Find out who is setting fires near the old mill.\", "
             "\"progress\": \"Any news from the mill? Every night the smoke grows thicker.\", "
             "\"done\": \""
          << (type == J_TALK ? "A message for me? Ah, I had hoped for word from that quarter. Thank you, friend."
                             : "So that was the cause. You have done this town a real service.")
          << "\"" << (jp.arcLen ? ", \"story\": \"on\"" : "") << "}\n"
             "Now write the object for this quest. pick is the number of your choice from the list; done is "
          << (type == J_TALK ? "spoken by the person who receives the message, as themselves: they answer the message, never"
                               " say their own name, and the quest giver is not with them."
                             : "spoken by the quest giver.") << "\n";
        if (jp.arcLen)
            s << "story is \"on\" when the story goes on after this task, \"end\" when this task ends it.\n";
        if (SagaOn() && jp.pRole)
            s << "aftermath: one sentence, a plain fact of how things stand once this task is done (what is won, learned or"
                 " changed in this place), for the saga to go on from.\n";
        if (SagaOn() && jp.pRole == 3)
            s << "honor: a title of honour the folk here will give the hero once this is done, two to five words that name the"
                 " deed or the place (fitting how far the hero's name has spread; a newcomer earns a homely one), or empty.\n";
        return s.str();
    }

    // The giver's trouble, and two ways to meet it: the hero picks one before the task is written (Chris, 25 Dec 2026).
    std::string BuildWaysPrompt(Player* p, JPlayer const& jp, CreatureTemplate const* t, std::string const& giverName)
    {
        std::ostringstream s;
        s << "You write for a World of Warcraft roleplay server, in English, in the world's own voice, no game terms like"
             " 'quest', 'level' or 'XP'. A person has a trouble and lays out to the hero two ways to meet it; the hero picks"
             " one, and the task follows from that pick.\n";
        s << TaskContext(p, jp, t, giverName);
        s << "WAY A - " << TaskMenu(jp, jp.q.type, jp.pChoices);
        s << "WAY B - " << TaskMenu(jp, jp.pWayType, jp.pWayChoices);
        s << "Speak only of the creatures and places in these lists, as what they are; never add monsters, crypts, tombs"
             " or ruins they do not name.\n"
             "scene: the giver's own words to the hero, in the first person, four to six sentences: what troubles them"
             " and why it matters, tied to what went before; then the two ways it could be met, and what each would cost,"
             " risk or mean to someone - without telling how either ends. One cause, one trouble: both ways answer the same"
             " need. Only words the giver speaks: no actions, and never what the hero does or feels.\n"
             "way_a and way_b: what the hero would do, in the imperative, at most eight words each: they stand under the"
             " scene as the two tasks to pick, so each must say plainly what the hero takes on, never what follows from it.\n"
             "pick_a: the number of your choice from the list of way A; pick_b: from the list of way B.\n"
             "a_text: what the giver says once the hero has taken way A, two or three sentences: the task itself, with its"
             " target named, going on from the scene without telling it again. a_objective: what to do, one short line."
             " a_progress: the giver's words if the hero comes back too soon. a_done: the words when it is done (for carrying"
             " word: the receiver's, as themselves). b_text, b_objective, b_progress, b_done: the same for way B.\n"
             "Do not think out loud. Reply with one JSON object and nothing else.";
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
            case J_DUNGEON:
                if (q.title.empty()) q.title = "Into the Depths";
                if (q.text.empty()) q.text = "Deep in " + c.where.substr(4) + " sits " + c.name + ", and from there trouble spreads"
                                             " over all of us. Gather brave companions, go in, and end it.";
                if (q.objective.empty()) q.objective = "Slay " + c.name + " in " + c.where.substr(4) + ".";
                if (q.done.empty()) q.done = "You came back from there, and " + c.name + " did not. That will be sung about.";
                break;
            case J_PVP:
                if (q.title.empty()) q.title = "The Fight Beyond";
                if (q.text.empty()) q.text = "The war is not only fought out here. On the battlegrounds our people hold the line"
                                             " against the " + c.name + ", and they need every blade. Go and stand with them.";
                if (q.objective.empty()) q.objective = "Defeat " + std::to_string(q.count) + " " + c.name + " on a battleground.";
                if (q.done.empty()) q.done = "Word of how you fought has reached us already. Well done.";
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
                if (!c.source)   // something the hero makes with their own trade
                {
                    if (q.title.empty()) q.title = "A Matter of " + c.where;
                    if (q.text.empty()) q.text = "Word is you know your way around " + c.where + ". We are short of " + c.name +
                                                 " here, and nobody else can make it. Would you make some for us?";
                    if (q.objective.empty()) q.objective = "Make " + std::to_string(q.count) + " " + c.name + " and bring them.";
                    if (q.done.empty()) q.done = "Fine work, and just in time. Thank you.";
                    break;
                }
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
        return int32(type == J_TALK || type == J_EXPLORE ? m * 2 / 3 : type == J_BOUNTY || type == J_DUNGEON ? m * 3 : type == J_PVP ? m * 2 : m);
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
        // no shirts, tabards (the Scarlet tabard), festival wear or ammunition: nothing to fight in
        if (t->InventoryType == INVTYPE_BODY || t->InventoryType == INVTYPE_TABARD || t->HolidayId ||
            t->InventoryType == INVTYPE_AMMO || t->InventoryType == INVTYPE_QUIVER || t->InventoryType == INVTYPE_BAG)
            return false;
        // a piece with stats should carry the hero's own: no intellect for a warrior, no strength for a mage
        uint32 mine = 0, primaries = 0;   // bits: 1 agility, 2 strength, 4 intellect
        switch (p->getClass())
        {
            case CLASS_WARRIOR: mine = 1 | 2; break;
            case CLASS_PALADIN: mine = 2 | 4; break;
            case CLASS_HUNTER: mine = 1 | 4; break;
            case CLASS_ROGUE: mine = 1; break;
            case CLASS_PRIEST: case CLASS_MAGE: case CLASS_WARLOCK: mine = 4; break;
            case CLASS_DEATH_KNIGHT: mine = 2; break;
            case CLASS_SHAMAN: mine = 1 | 2 | 4; break;
            default: mine = 1 | 2 | 4; break;   // druids and the realm's own classes: anything
        }
        bool stats = false;
        for (uint32 i = 0; i < t->StatsCount && i < MAX_ITEM_PROTO_STATS; ++i)
        {
            if (t->ItemStat[i].ItemStatValue <= 0)
                continue;
            stats = true;
            uint32 st = t->ItemStat[i].ItemStatType;
            primaries |= st == ITEM_MOD_AGILITY ? 1 : st == ITEM_MOD_STRENGTH ? 2 : st == ITEM_MOD_INTELLECT ? 4 : 0;
        }
        if (primaries && !(primaries & mine))
            return false;
        // green and better without a single stat is a collector's piece, not a reward; a plain one needs armour at
        // least (no paper masks, no shoes that protect nothing)
        if (!stats && (quality >= ITEM_QUALITY_UNCOMMON || (t->Class == ITEM_CLASS_ARMOR && t->Armor == 0)))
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
    std::vector<uint32> PickRewards(Player* p, uint8 type, bool finale = false)
    {
        static uint32 const odds[J_TYPES][4] = { { 55, 40, 5, 0 }, { 25, 55, 17, 3 }, { 25, 55, 17, 3 }, { 0, 40, 45, 15 }, { 45, 45, 10, 0 }, { 0, 35, 50, 15 }, { 10, 50, 35, 5 } };
        uint32 const* o = odds[finale ? J_BOUNTY : type < J_TYPES ? type : 0];   // a story's end pays like a bounty
        uint32 roll = Rand(1, 100), quality = ITEM_QUALITY_NORMAL;
        for (uint32 q = 0, acc = 0; q < 4; ++q)
            if (roll <= (acc += o[q])) { quality = ITEM_QUALITY_NORMAL + q; break; }
        uint32 armour = ArmourKind(p);
        std::vector<uint32> out;
        // not every task pays in gear, and the choice is not always three: the hero should not be dressed in a day
        if (!finale && Rand(1, 100) > g_cfg.itemChance[type < J_TYPES ? type : 0])
            return out;
        uint32 want = 1;
        {
            uint32 r = Rand(1, std::max<uint32>(1, g_cfg.choiceOdds[0] + g_cfg.choiceOdds[1] + g_cfg.choiceOdds[2] + g_cfg.choiceOdds[3]));
            for (uint32 i = 0, acc = 0; i < 4; ++i)
                if (r <= (acc += g_cfg.choiceOdds[i])) { want = i + 1; break; }
        }
        if (finale)
            want = std::max<uint32>(want, 3);
        // the rolled quality first; a lower one, then a higher one, where nothing fits
        for (uint32 q : { quality, quality - 1, quality + 1, quality - 2 })
        {
            if (q < ITEM_QUALITY_NORMAL || q > ITEM_QUALITY_EPIC || out.size() >= want)
                continue;
            std::vector<ItemTemplate const*> fit;
            for (uint32 id : g_gear)
                if (ItemTemplate const* t = sObjectMgr->GetItemTemplate(id))
                    if (Fits(p, t, q, armour))
                        fit.push_back(t);
            std::shuffle(fit.begin(), fit.end(), g_rng);
            for (ItemTemplate const* t : fit)
            {
                if (out.size() >= want)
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
            if (out.size() < want && sObjectMgr->GetItemTemplate(id))
                out.push_back(id);
        return out;
    }

    // An heirloom this hero can use and has none of yet; 0 when there is none left for him.
    uint32 PickHeirloom(Player* p)
    {
#if __has_include("AscensionAccountProgress.h")
        // CoA lets heirlooms be worn only once the account has a level-60 or prestiged character
        if (!AscensionAccountProgress::HasLevelOrPrestige(p, 60))
            return 0;
#endif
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

    // the first number in a line ("10", "ten", "a dozen") becomes the real count, or goes when there is none to give
    std::string Recount(std::string line, uint32 count)
    {
        static char const* const words[] = { "two", "three", "four", "five", "six", "seven", "eight", "nine", "ten", "eleven",
                                             "twelve", "fifteen", "twenty", "a dozen", "dozen", "a score of" };
        std::string low = Lower(line);
        size_t at = std::string::npos, len = 0;
        for (size_t i = 0; i < low.size(); ++i)
            if (std::isdigit((unsigned char)low[i]) && (i == 0 || !std::isalnum((unsigned char)low[i - 1])))
            {
                size_t j = i;
                while (j < low.size() && std::isdigit((unsigned char)low[j]))
                    ++j;
                at = i, len = j - i;
                break;
            }
        for (char const* w : words)
        {
            size_t n = std::strlen(w);
            for (size_t i = low.find(w); i != std::string::npos && i < at; i = low.find(w, i + 1))
                if ((i == 0 || !std::isalpha((unsigned char)low[i - 1])) &&
                    (i + n >= low.size() || !std::isalpha((unsigned char)low[i + n])))
                {
                    at = i, len = n;
                    break;
                }
        }
        if (at == std::string::npos)
            return line;
        if (count)
            return line.replace(at, len, std::to_string(count));
        if (at + len < line.size() && line[at + len] == ' ')
            ++len;
        return line.erase(at, len);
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
                if constexpr (std::is_same_v<S, Prey>)
                    if (s.lone)
                        continue;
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
        {
            LOG_INFO("module", "Personal Journey: no world map for zone {} (map {}): creature {} is not marked.", zone, map, entry);
            return false;   // a zone without a map of its own: nothing to draw on
        }
        QuestPOI poi(id, objective, map, wma->second, 0, 0, flags);
        poi.points = { { int32(x0), int32(y0) }, { int32(x1), int32(y0) }, { int32(x1), int32(y1) }, { int32(x0), int32(y1) } };
        out.push_back(poi);
        return true;
    }

    void BuildZonePoi(Player* p, JQuest& j);

    // The zone map's areas once more on the continent map, so a task in another zone is found from there too; a
    // small area grows to a size one can see at that scale.
    void BuildPoi(Player* p, JQuest& j)
    {
        BuildZonePoi(p, j);
        size_t const n = j.poi.size();
        for (size_t i = 0; i < n; ++i)
        {
            auto c = g_continentArea.find(j.poi[i].MapId);
            if (c == g_continentArea.end() || c->second == j.poi[i].AreaId || j.poi[i].points.empty())
                continue;
            QuestPOI big = j.poi[i];
            big.Id += 16;   // ids of one quest are its own
            big.AreaId = c->second;
            int32 x0 = big.points[0].x, x1 = x0, y0 = big.points[0].y, y1 = y0;
            for (QuestPOIPoint const& pt : big.points)
            {
                x0 = std::min(x0, pt.x); x1 = std::max(x1, pt.x);
                y0 = std::min(y0, pt.y); y1 = std::max(y1, pt.y);
            }
            int32 const cx = (x0 + x1) / 2, cy = (y0 + y1) / 2, r = std::max<int32>(120, std::max(x1 - x0, y1 - y0) / 2);
            big.points = { { cx - r, cy - r }, { cx + r, cy - r }, { cx + r, cy + r }, { cx - r, cy + r } };
            j.poi.push_back(big);
        }
    }

    uint32 RepFaction(uint32 entry);

    void BuildZonePoi(Player* p, JQuest& j)
    {
        j.poi.clear();
        uint16 map = p->GetMapId();
        float x = p->GetPositionX(), y = p->GetPositionY();
        if (j.type == J_TALK)
        {
            if (j.endAt.x != 0.0f || j.endAt.y != 0.0f)   // the receiver may stand on another continent
                AreaOf(g_givers, j.ender, j.endAt.map, j.endAt.x, j.endAt.y, 1.0f, 15.0f, -1, 1, 0, j.poi);
            else
                AreaOf(g_givers, j.ender, map, x, y, 1.0f, 15.0f, -1, 1, 0, j.poi);
            return;
        }
        if (j.set.kind)   // foes set out for it: where they stand
        {
            auto wma = g_mapArea.find(sMapMgr->GetZoneId(PHASEMASK_NORMAL, j.set.map, j.set.x, j.set.y, j.set.z));
            if (wma != g_mapArea.end())
            {
                QuestPOI poi(0, 0, j.set.map, wma->second, 0, 0, 3);
                float const r = j.set.kind == 2 ? 30.0f : 45.0f;
                poi.points = { { int32(j.set.x - r), int32(j.set.y - r) }, { int32(j.set.x + r), int32(j.set.y - r) },
                               { int32(j.set.x + r), int32(j.set.y + r) }, { int32(j.set.x - r), int32(j.set.y + r) } };
                j.poi.push_back(poi);
            }
            AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
            return;
        }
        if (j.type == J_DUNGEON || j.type == J_PVP)   // another map: only the turn-in is drawn
        {
            AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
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
        if (j.type == J_BOUNTY && PeopleOf(RepFaction(entry)))   // the head of a people, in their own hall
            if (Spot const* at = LeaderSpot(entry))
                if (auto wma = g_mapArea.find(at->zone); wma != g_mapArea.end())
                {
                    QuestPOI poi(0, 0, at->map, wma->second, 0, 0, 3);
                    poi.points = { { int32(at->x - 30), int32(at->y - 30) }, { int32(at->x + 30), int32(at->y - 30) }, { int32(at->x + 30), int32(at->y + 30) },
                                   { int32(at->x - 30), int32(at->y + 30) } };
                    j.poi.push_back(poi);
                    AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
                    return;
                }
        // objective 0 is the first creature slot, 4 the first item slot
        AreaOf(g_prey, entry, map, x, y, 250.0f, 25.0f, j.type == J_COLLECT ? 4 : 0, 3, 0, j.poi);
        if (j.target2)
            AreaOf(g_prey, j.target2, map, x, y, 250.0f, 25.0f, 1, 3, 2, j.poi);
        if (j.target3)
            AreaOf(g_prey, j.target3, map, x, y, 250.0f, 25.0f, 2, 3, 3, j.poi);
        AreaOf(g_givers, j.giver, map, x, y, 1.0f, 15.0f, -1, 1, 1, j.poi);
    }

    void Whisper(Player* p, std::string const& msg);

    // One mark for the add-on: who, what, and the spot on every map that can show it - the giver's zone, the zone the
    // hero is in (the minimap reckons from that one) and the continent. Per map: id:x:y:width:height, x and y as a
    // share of the map (outside 0..1 when it lies beyond), width and height in yards.
    std::string MapMark(Player* p, char kind, uint16 map, float x, float y, std::string who, std::string what)
    {
        std::vector<uint32> areas;
        auto add = [&areas, map](std::unordered_map<uint32, uint32> const& from, uint32 key)
        {
            auto a = from.find(key);
            if (a == from.end() || std::find(areas.begin(), areas.end(), a->second) != areas.end())
                return;
            auto r = g_mapRect.find(a->second);
            if (r != g_mapRect.end() && r->second.map == map)
                areas.push_back(a->second);
        };
        float const z = p->GetMapId() == map ? p->GetPositionZ() : 0.0f;
        add(g_mapArea, sMapMgr->GetZoneId(PHASEMASK_NORMAL, map, x, y, z));
        if (p->GetMapId() == map)
            add(g_mapArea, p->GetZoneId());
        add(g_continentArea, map);
        if (areas.empty())
            return "";
        for (std::string* t : { &who, &what })   // an addon message holds little
        {
            for (char& c : *t)
                if (c == '\t' || c == '\n' || c == '\r' || c == '|')
                    c = ' ';
            if (t->size() > 48)
            {
                size_t cut = 45;
                while (cut && (static_cast<unsigned char>((*t)[cut]) & 0xC0) == 0x80)   // never inside a letter
                    --cut;
                *t = t->substr(0, cut) + "...";
            }
        }
        std::string out = std::string("PJ\tMARK\t") + kind + "\t" + who + "\t" + what + "\t";
        for (size_t i = 0; i < areas.size(); ++i)
        {
            MapRect const& r = g_mapRect[areas[i]];
            float const w = r.left - r.right, h = r.top - r.bottom;
            char b[80];
            std::snprintf(b, sizeof(b), "%s%u:%.4f:%.4f:%.0f:%.0f", i ? " " : "", areas[i], (r.left - y) / w, (r.top - x) / h, w, h);
            out += b;
        }
        return out;
    }

    // Tells the add-on where the people stand who ask something of the hero ("!") or wait for his word ("?"): the
    // game shows quest givers on the minimap only close by, and on the world map never.
    void SendMarks(Player* p, JPlayer const* jp)
    {
        std::vector<std::string> marks;
        auto name = [](JQuest const& q, uint32 entry)
        {
            if (entry == q.giver && !q.giverName.empty())
                return q.giverName;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
            return t ? t->Name : std::string();
        };
        auto put = [&](char kind, uint16 map, float x, float y, std::string const& who, std::string const& what)
        {
            if (std::string m = MapMark(p, kind, map, x, y, who, what); !m.empty())
                marks.push_back(m);
        };
        auto offered = [&](JQuest const& q)
        {
            if (q.gx != 0.0f || q.gy != 0.0f)
                put('!', q.gmap, q.gx, q.gy, name(q, q.giver), q.title);
        };
        auto done = [&](JQuest const& q)
        {
            if (!q.shell || p->GetQuestStatus(q.shell) != QUEST_STATUS_COMPLETE)
                return;
            if (q.type == J_TALK && (q.endAt.x != 0.0f || q.endAt.y != 0.0f))
                put('?', q.endAt.map, q.endAt.x, q.endAt.y, name(q, q.ender), q.title);
            else if (q.ender == q.giver && (q.gx != 0.0f || q.gy != 0.0f))
                put('?', q.gmap, q.gx, q.gy, name(q, q.ender), q.title);
            else if (Spot const* s = NearestSpawn(g_givers, q.ender, uint16(p->GetMapId()), p->GetPositionX(), p->GetPositionY()))
                put('?', s->map, s->x, s->y, name(q, q.ender), q.title);
        };
        if (jp && jp->enabled)
        {
            if (jp->state == S_OFFERED)
                offered(jp->q);
            else if (jp->state == S_CHOOSING)   // two ways laid out: no quest yet, but someone who asks
                put('!', uint16(jp->offerMap), jp->offerX, jp->offerY, jp->pGiverName, "");
            else if (jp->state == S_ACTIVE)
                done(jp->q);
            for (JQuest const& q : jp->sides)
                if (q.taken)
                    done(q);
                else
                    offered(q);
        }
        std::string all;
        for (std::string const& m : marks)
            all += m + "\n";
        std::string& told = g_marksTold[p->GetGUID().GetCounter()];
        if (told == all)
            return;
        told = all;
        Whisper(p, "PJ\tMARKS");   // the old ones go
        for (std::string const& m : marks)
            Whisper(p, m);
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

    // ---- voices -------------------------------------------------------------------------------------------------
    // The client add-on reads journey texts aloud through Companion Voice when the quest window opens: it learns the
    // task's title and the people and sex of who speaks it (addon prefix PJ).

    void Whisper(Player* p, std::string const& msg)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, msg);
        p->SendDirectMessage(&data);
    }

    // a saga's and an act's beginning, big in the middle of the screen like a raid warning but without its alarm
    // (the add-on shows it); the chat keeps a line either way
    void Herald(Player* p, std::string const& raw)
    {
        std::string const text = Named(p, raw, true);
        Whisper(p, "PJ\tHERALD\t" + text);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r |cffffd100" + text + "|r");
    }

    void SendVoice(Player* p, uint32 entry)
    {
        static char const* const tokens[] = { "", "Human", "Orc", "Dwarf", "NightElf", "Scourge", "Tauren", "Gnome", "Troll",
                                              "Goblin", "BloodElf", "Draenei" };
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        if (!t || t->Models.empty())
            return;
        uint32 display = t->Models.front().CreatureDisplayID, race = 0;
        uint8 gender = GENDER_MALE;
        if (CreatureModelInfo const* m = sObjectMgr->GetCreatureModelInfo(display))
            gender = m->gender;
        if (CreatureDisplayInfoEntry const* d = sCreatureDisplayInfoStore.LookupEntry(display))
            if (CreatureDisplayInfoExtraEntry const* x = sCreatureDisplayInfoExtraStore.LookupEntry(d->ExtendedDisplayInfoID))
                race = x->DisplayRaceID;
        // CoA's own townsfolk wear a player's model and get their looks from the realm: the model says whose it is
        if (!race)
            for (ChrRacesEntry const* r : sChrRacesStore)
                if (r->RaceID && (r->model_m == display || r->model_f == display))
                {
                    race = r->RaceID;
                    if (r->model_m != r->model_f)
                        gender = r->model_f == display ? GENDER_FEMALE : GENDER_MALE;
                    break;
                }
        Whisper(p, "PJ\tVOICE\t" + t->Name + "\t" + (race < std::size(tokens) ? tokens[race] : "") + "\t" +
                   (gender == GENDER_FEMALE ? "3" : "2"));
    }

    // The faction a creature works for, when it is one with standing (Ironforge, Stormwind, the Argent Dawn ...).
    uint32 RepFaction(uint32 entry)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        FactionTemplateEntry const* ft = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
        FactionEntry const* f = ft ? sFactionStore.LookupEntry(ft->faction) : nullptr;
        return f && f->reputationListID >= 0 ? f->ID : 0;
    }

    // Standing as the game's own quests give it (QuestFactionReward: 3 = 75, 4 = 150, 5 = 250, 6 = 350).
    void SetReputation(Quest* m, JQuest const& j)
    {
        for (uint32 i = 0; i < QUEST_REPUTATIONS_COUNT; ++i)
        {
            m->RewardFactionId[i] = 0;
            m->RewardFactionValueId[i] = 0;
            m->RewardFactionValueIdOverride[i] = 0;
        }
        if (j.atone && j.atoneGain)   // in hundredths, and right to those it was done for
        {
            m->RewardFactionId[0] = j.atone;
            m->RewardFactionValueIdOverride[0] = int32(j.atoneGain * 100);
            return;
        }
        if (!g_cfg.reputation)
            return;
        uint32 f = RepFaction(j.giver);
        uint32 other = j.ender != j.giver ? RepFaction(j.ender) : 0;
        if (!f)
            std::swap(f, other);
        if (!f)
            return;
        int32 step = j.type == J_TALK || j.type == J_EXPLORE ? 4 : j.type == J_BOUNTY || j.type == J_DUNGEON ? 6 : 5;
        m->RewardFactionId[0] = f;
        m->RewardFactionValueId[0] = step;
        if (other && other != f)   // a message carried to another people: they think well of the bearer too
        {
            m->RewardFactionId[1] = other;
            m->RewardFactionValueId[1] = step - 1;
        }
    }

    void StageOpen(Player* p, JQuest const& q);
    void StageClose(uint32 shell);

    // Writes the character's quest into his shell and tells his client. World thread.
    void Apply(Player* p, JQuest& j)
    {
        BuildPoi(p, j);
        Quest const* q = sObjectMgr->GetQuestTemplate(j.shell);
        if (!q)
            return;
        QuestAccess::Of(q)->Fill(j, MoneyFor(p, j.type) * (j.rewards.empty() ? 2 : 1));   // no item: more coin
        Quest* m = const_cast<Quest*>(q);
        uint32 offered = 0;
        for (uint32 i = 0; i < QUEST_REWARD_CHOICES_COUNT; ++i)
        {
            uint32 item = i < j.rewards.size() && i < 4 ? j.rewards[i] : 0;
            offered += item ? 1 : 0;
            m->RewardChoiceItemId[i] = item;
            m->RewardChoiceItemCount[i] = item ? std::max<uint32>(1, std::min<uint32>(5, item == 4540 || item == 4541 || item == 4542 ||
                item == 4544 || item == 4601 || item == 8950 ? 5 : (sObjectMgr->GetItemTemplate(item)->Class == ITEM_CLASS_CONSUMABLE ? 3 : 1))) : 0;
        }
        m->*ChoiceCountOf(ChoiceCountTag()) = offered;
        SetReputation(m, j);
        for (uint32 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)   // a shell may last have held a mixed hunt
        {
            m->RequiredNpcOrGo[i] = 0;
            m->RequiredNpcOrGoCount[i] = 0;
            m->ObjectiveText[i].clear();
        }
        if (j.type == J_KILL || j.type == J_BOUNTY || j.type == J_DUNGEON || j.type == J_PVP)
        {
            if (j.type == J_PVP)
                m->ObjectiveText[0] = "Enemy players defeated on a battleground";
            if (j.set.kind)
                m->ObjectiveText[0] = (j.set.name.empty() ? std::string("Foes") : j.set.name) + (j.set.flees ? " driven off" : " slain");
            m->RequiredNpcOrGo[0] = int32(j.target);
            m->RequiredNpcOrGoCount[0] = j.count;
            m->RequiredNpcOrGo[1] = int32(j.target2);
            m->RequiredNpcOrGoCount[1] = j.count2;
            m->RequiredNpcOrGo[2] = int32(j.target3);
            m->RequiredNpcOrGoCount[2] = j.count3;
        }
        else if (j.type == J_COLLECT)
        {
            m->RequiredItemId[0] = j.target;
            m->RequiredItemCount[0] = j.count;
        }
        else if (j.type == J_EXPLORE)   // a credit slot, so the log counts it and the map draws its area
        {
            m->RequiredNpcOrGo[0] = int32(ExploreCredit);
            m->RequiredNpcOrGoCount[0] = 1;
            m->ObjectiveText[0] = j.objective.size() > 60 ? j.objective.substr(0, 60) : j.objective;
        }
        StageOpen(p, j);
        g_shellOwner[j.shell] = p->GetGUID().GetCounter();
        Lent& l = g_lent[j.shell];
        l.giver = j.giver; l.ender = j.ender; l.poi = j.poi;
        l.explore = j.type == J_EXPLORE; l.map = uint16(p->GetMapId()); l.x = j.tx; l.y = j.ty; l.z = j.tz;
        l.holders.insert(p->GetGUID().GetCounter());
        Relate(j.giver, j.ender, j.shell, true);
        Whisper(p, "PJ\tTITLE\t" + j.title);
        SendVoice(p, j.giver);
        if (j.ender != j.giver)
            SendVoice(p, j.ender);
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
        StageClose(shell);
    }

    void SagaUnwritten(ObjectGuid::LowType owner, std::string const& title);

    // the giver's other way, not taken (or the offer lapsed)
    void DropAlt(JPlayer& jp, ObjectGuid::LowType owner)
    {
        if (jp.alt.shell)
        {
            g_shellOwner.erase(jp.alt.shell);
            Drop(jp.alt.shell, owner);
        }
        jp.alt = JQuest();
    }

    void Release(JPlayer& jp, ObjectGuid::LowType owner)
    {
        SagaUnwritten(owner, jp.q.title);
        if (jp.q.shell)
        {
            g_shellOwner.erase(jp.q.shell);
            Drop(jp.q.shell, owner);
        }
        DropAlt(jp, owner);
        jp.q = JQuest();
        jp.state = S_NONE;
        jp.prep.reset();
        jp.prepReady = false;
    }

    // ---- storage ---------------------------------------------------------------------------------------------

    std::string Esc(std::string s)
    {
        CharacterDatabase.EscapeString(s);
        return s;
    }

    void ClearSky(uint32 zone);
    void Follow(Player* p, std::string const& what, uint32 spurned, std::string const& chose);
    bool ArcMayBegin(Player* p, uint32 villain);
    extern char const* const SkyWords;

    // ---- the saga: one story that never ends -----------------------------------------------------------------
    // The model keeps a plan of the next few acts (title, goal, foe, where), never the whole road: when acts run low it
    // writes more, knowing what happened and what the hero chose. Every few acts a saga closes with a finale and the
    // next one begins from it. An act is a handful of tasks: main ones that carry it, small local ones between, and a
    // climax. After a climax the hero makes a choice with consequences; the story goes on from that choice.

    struct Act { std::string title, goal, foe, where, steps; uint32 zone = 0; std::string start, mood; };   // mood: the sky while it goes on; steps: " > " between; start: how things stand when it begins
    struct Saga
    {
        uint32 no = 0;                 // 0: none planned yet
        std::string title, thread, past, decisions;
        std::string from;   // where the choice being written comes from, for its window
        std::string villain, stakes, situation, cast, threads;   // the story behind it (character_personal_journey_story)
        std::unordered_map<std::string, std::string> aftermath;  // a saga task's title -> what changes once it is done
        std::unordered_map<std::string, std::string> honor;      // a climax's title -> the title of honour it earns
        std::vector<Act> acts;         // the current act first, then the planned ones
        uint32 actNo = 1;              // the current act within the saga
        uint32 written = 0;            // tasks written in the current act
        uint32 actLen = 0, mains = 0;  // how many tasks this act has (drawn when it begins); how many carried it so far
        std::string climaxTitle;       // the current act's climax, once written
        std::string question, optA, optB, factionA, factionB;   // a choice waiting for the hero
        bool planning = false, deciding = false;
        std::string choicePrompt;      // kept for one more try, should the choice only repeat an earlier one
        bool choiceRetried = false;
        bool told = false;             // the choice is told by the one the task was handed in to: nobody else may be there
        bool midAsked = false;         // one choice inside an act at most (not kept over a restart)
        bool mid = false;              // the choice being written is one inside an act
        bool chose = false;            // a choice was just made: the next task is a plain one, not two ways again
        time_t askedAt = 0;
        time_t retryAt = 0, remindAt = 0;
        uint32 fails = 0;
        Plot plot;                     // the bones the server gives it (character_personal_journey_plot)
        std::string wname, wline, wpower;   // a weapon's saga: its name, what is told of it, what it wakes to
        uint32 weapon = 0;             // ... and its entry as it is now
    };
    std::unordered_map<ObjectGuid::LowType, Saga> g_sagas;   // world thread
    struct SagaDone { ObjectGuid::LowType guid; uint8 what; bool ok; std::string text; };   // what: 0 a plan, 1 a choice, 2 the hero's own words
    std::mutex g_sagaLock;
    std::vector<SagaDone> g_sagaDone;

    struct SagaCfg { bool on = true; uint32 acts = 6, actTasks = 5; bool decisions = true; int32 decisionRep = 250; uint32 midChance = 15; uint32 weight = 600; bool journeys = true; } g_sc;

    uint32 SagaLen(Saga const& s) { return s.plot.len ? s.plot.len : g_sc.acts; }

    std::string const PlanSchema = R"({"type":"object","properties":{"saga_title":{"type":"string"},"thread":{"type":"string"},)"
        R"("villain":{"type":"string"},"stakes":{"type":"string"},"ally":{"type":"string"},"loose_end":{"type":"string"},)"
        R"("act1_title":{"type":"string"},"act1_goal":{"type":"string"},"act1_foe":{"type":"string"},"act1_where":{"type":"string"},)"
        R"("villain_pick":{"type":"integer"},"villain_letter":{"type":"string"},"weapon_name":{"type":"string"},"weapon_line":{"type":"string"},"weapon_power":{"type":"string"},)"
        R"("act1_steps":{"type":"string"},"act1_situation":{"type":"string"},"act1_sky":{"type":"string"},)"
        R"("act2_title":{"type":"string"},"act2_goal":{"type":"string"},"act2_foe":{"type":"string"},"act2_where":{"type":"string"},)"
        R"("act2_steps":{"type":"string"},"act2_situation":{"type":"string"},"act2_sky":{"type":"string"},)"
        R"("act3_title":{"type":"string"},"act3_goal":{"type":"string"},"act3_foe":{"type":"string"},"act3_where":{"type":"string"},)"
        R"("act3_steps":{"type":"string"},"act3_situation":{"type":"string"},"act3_sky":{"type":"string"}},)"
        R"("required":["saga_title","thread","act1_title","act1_goal","act1_foe","act1_where","act1_steps","act1_situation"]})";
    std::string const ChoiceSchema = R"({"type":"object","properties":{"scene":{"type":"string"},"question":{"type":"string"},)"
        R"("option_a":{"type":"string"},"option_b":{"type":"string"},"faction_a":{"type":"string"},"faction_b":{"type":"string"},)"
        R"("follows":{"type":"string"},"consequence_a":{"type":"string"},"consequence_b":{"type":"string"},"spurned_letter":{"type":"string"}},)"
        R"("required":["scene","question","option_a","option_b","consequence_a","consequence_b"]})";
    std::string const AnswerSchema = R"({"type":"object","properties":{"deed":{"type":"string"},"reply":{"type":"string"},"closer_to":{"type":"integer"},)"
        R"("faction_up":{"type":"string"},"faction_down":{"type":"string"},"consequence":{"type":"string"}},"required":["deed","reply","closer_to","consequence"]})";

    // a choice is kept as "scene\n\nquestion" (one column): the question alone is its last paragraph
    std::string AskOf(std::string const& kept)
    {
        size_t at = kept.rfind("\n\n");
        return at == std::string::npos ? kept : kept.substr(at + 2);
    }

    // the choice's source line in front of what is kept, and the rest
    std::pair<std::string, std::string> FromOf(std::string const& kept)
    {
        if (kept.rfind("[[", 0) == 0)
            if (size_t e = kept.find("]]\n\n"); e != std::string::npos)
                return { kept.substr(2, e - 2), kept.substr(e + 4) };
        return { "", kept };
    }

    // letters and digits only, small: "The Chill of the Outcasts." and "the chill of the outcasts" are one
    std::string Bare(std::string const& t)
    {
        std::string out;
        for (unsigned char c : t)
            if (std::isalnum(c) || c >= 0x80)
                out += char(std::tolower(c));
        return out;
    }

    // Was an act of this title told already, in this saga or an earlier one? `past` names each as: Act N, "title": ...
    bool ActTold(Saga const& s, std::string const& title)
    {
        std::string const want = Bare(title);
        if (want.empty())
            return false;
        std::istringstream lines(s.past);
        for (std::string l; std::getline(lines, l);)
        {
            size_t a = l.rfind("Act ", 0) == 0 ? l.find(", \"") : std::string::npos;
            size_t b = a == std::string::npos ? a : l.find("\": ", a + 3);
            if (b != std::string::npos && Bare(l.substr(a + 3, b - a - 3)) == want)
                return true;
        }
        return false;
    }

    // The acts told so far, by title, newest last.
    std::string ToldActs(Saga const& s)
    {
        std::vector<std::string> titles;
        std::istringstream lines(s.past);
        for (std::string l; std::getline(lines, l);)
        {
            size_t a = l.rfind("Act ", 0) == 0 ? l.find(", \"") : std::string::npos;
            size_t b = a == std::string::npos ? a : l.find("\": ", a + 3);
            if (b != std::string::npos)
                titles.push_back(l.substr(a + 2, b + 1 - a - 2));
        }
        std::string out;
        for (size_t i = titles.size() > 12 ? titles.size() - 12 : 0; i < titles.size(); ++i)
            out += (out.empty() ? "" : ", ") + titles[i];
        return out;
    }

    // The same question put to the hero before (each decision keeps the first 160 letters of its question)?
    bool AskedBefore(Saga const& s, std::string const& ask)
    {
        std::string const want = Bare(ask.substr(0, 160));
        if (want.size() < 20)
            return false;
        std::istringstream lines(s.decisions);
        for (std::string l; std::getline(lines, l);)
            if (size_t e = l.find(" - chose: "); e != std::string::npos && Bare(l.substr(0, e)) == want)
                return true;
        return false;
    }

    // The same dilemma in other words: two or more of its words already stood in one of the last choices ("surrender the
    // relics" came up four times in two evenings, whatever the prompt said).
    bool SameDilemma(Saga const& s, std::string const& a, std::string const& b)
    {
        auto stems = [](std::string const& t)
        {
            std::set<std::string> out;
            std::string w;
            for (char c : Lower(t) + " ")
                if (std::isalpha(static_cast<unsigned char>(c)))
                    w += c;
                else
                {
                    if (w.size() >= 5 && w != "their" && w != "these" && w != "those" && w != "chose" && w != "before" && w != "after" &&
                        w != "about" && w != "against" && w != "within" && w != "where" && w != "which" && w != "other")
                        out.insert(w.substr(0, 6));
                    w.clear();
                }
            return out;
        };
        std::set<std::string> const now = stems(a + " " + b);
        std::vector<std::string> lines;
        std::istringstream in(s.decisions);
        for (std::string l; std::getline(in, l);)
            if (size_t at = l.find(" - chose: "); at != std::string::npos)
                lines.push_back(l.substr(at + 10));
        for (size_t i = lines.size() > 4 ? lines.size() - 4 : 0; i < lines.size(); ++i)
        {
            std::set<std::string> const then = stems(lines[i]);
            if (std::count_if(now.begin(), now.end(), [&](std::string const& w) { return then.count(w) != 0; }) >= 2)
                return true;
        }
        return false;
    }

    void SaveSaga(ObjectGuid::LowType guid, Saga const& s)
    {
        std::string acts;
        for (Act const& a : s.acts)
            acts += a.title + "\t" + a.goal + "\t" + a.foe + "\t" + a.where + "\t" + a.steps + "\t" + std::to_string(a.zone) + "\t" + a.start + "\t" + a.mood + "\n";
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_story` (`guid`, `villain`, `stakes`, `situation`, `cast`, `threads`) "
            "VALUES ({}, '{}', '{}', '{}', '{}', '{}')", guid, Esc(s.villain), Esc(s.stakes), Esc(s.situation), Esc(s.cast), Esc(s.threads));
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_plot` (`guid`, `data`) VALUES ({}, '{}')", guid,
                                  Esc(PlotText(s.plot) + "wname\t" + s.wname + "\nwline\t" + s.wline + "\nwpower\t" + s.wpower + "\nweapon\t" +
                                      std::to_string(s.weapon) + "\n"));
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_saga` (`guid`, `saga_no`, `title`, `thread`, `past`, `decisions`, "
            "`acts`, `act_no`, `written`, `climax`, `question`, `option_a`, `option_b`, `faction_a`, `faction_b`, `act_len`, `mains`) VALUES "
            "({}, {}, '{}', '{}', '{}', '{}', '{}', {}, {}, '{}', '{}', '{}', '{}', '{}', '{}', {}, {})", guid, s.no, Esc(s.title), Esc(s.thread),
            Esc(s.past), Esc(s.decisions), Esc(acts), s.actNo, s.written, Esc(s.climaxTitle), Esc(s.question), Esc(s.optA), Esc(s.optB),
            Esc(s.factionA), Esc(s.factionB), s.actLen, s.mains);
    }

    void LoadSaga(ObjectGuid::LowType guid)
    {
        Saga s;
        if (QueryResult r = CharacterDatabase.Query("SELECT `saga_no`, `title`, `thread`, `past`, `decisions`, `acts`, `act_no`, `written`, "
                                                    "`climax`, `question`, `option_a`, `option_b`, `faction_a`, `faction_b`, `act_len`, `mains` FROM "
                                                    "`character_personal_journey_saga` WHERE `guid` = {}", guid))
        {
            Field* f = r->Fetch();
            s.no = f[0].Get<uint32>();
            s.title = f[1].Get<std::string>();
            s.thread = f[2].Get<std::string>();
            s.past = f[3].Get<std::string>();
            s.decisions = f[4].Get<std::string>();
            std::istringstream acts(f[5].Get<std::string>());
            for (std::string line; std::getline(acts, line);)
            {
                std::vector<std::string> part;
                std::istringstream cols(line);
                for (std::string c; std::getline(cols, c, '\t');)
                    part.push_back(c);
                if (part.size() >= 4)
                    s.acts.push_back({ part[0], part[1], part[2], part[3], part.size() >= 5 ? part[4] : "",
                                       part.size() >= 6 ? uint32(std::atoi(part[5].c_str())) : 0u, part.size() >= 7 ? part[6] : "",
                                       part.size() >= 8 ? part[7] : "" });
            }
            s.actNo = std::max<uint32>(1, f[6].Get<uint32>());
            s.written = f[7].Get<uint32>();
            s.climaxTitle = f[8].Get<std::string>();
            s.question = f[9].Get<std::string>();
            s.optA = f[10].Get<std::string>();
            s.optB = f[11].Get<std::string>();
            s.factionA = f[12].Get<std::string>();
            s.factionB = f[13].Get<std::string>();
            s.actLen = f[14].Get<uint32>();
            s.mains = f[15].Get<uint32>();
        }
        if (QueryResult r = CharacterDatabase.Query("SELECT `data` FROM `character_personal_journey_plot` WHERE `guid` = {}", guid))
        {
            std::string const data = r->Fetch()[0].Get<std::string>();
            s.plot = PlotFrom(data);
            std::istringstream in(data);
            for (std::string l; std::getline(in, l);)
                for (auto const& [key, to] : std::initializer_list<std::pair<char const*, std::string*>>{ { "wname\t", &s.wname }, { "wline\t", &s.wline }, { "wpower\t", &s.wpower } })
                    if (l.rfind(key, 0) == 0)
                        *to = l.substr(std::strlen(key));
            if (size_t at = data.find("\nweapon\t"); at != std::string::npos)
                s.weapon = uint32(std::atoi(data.c_str() + at + 8));
        }
        // plans from before acts were checked could hold the acts already told once more: those not begun yet go
        for (size_t i = s.acts.size(); i-- > 0;)
        {
            bool twice = ActTold(s, s.acts[i].title);
            for (size_t k = 0; k < i; ++k)
                twice = twice || Bare(s.acts[k].title) == Bare(s.acts[i].title);
            if (twice && (i > 0 || (!s.written && s.climaxTitle.empty() && s.question.empty())))
            {
                if (!i)
                    s.situation.clear();
                s.acts.erase(s.acts.begin() + i);
            }
        }
        bool story = false;
        if (QueryResult r = CharacterDatabase.Query("SELECT `villain`, `stakes`, `situation`, `cast`, `threads` FROM "
                                                    "`character_personal_journey_story` WHERE `guid` = {}", guid))
        {
            Field* f = r->Fetch();
            s.villain = f[0].Get<std::string>();
            s.stakes = f[1].Get<std::string>();
            s.situation = f[2].Get<std::string>();
            s.cast = f[3].Get<std::string>();
            s.threads = f[4].Get<std::string>();
            story = !s.villain.empty();
        }
        if (!story && !s.title.empty() && s.question.empty())
        {
            // a saga from before the stories had a foe, stakes and stations: it starts over, what went before is kept
            s.past += "\nThe saga \"" + s.title + "\" was set aside. (" + s.thread + ")";
            s.title.clear();
            s.thread.clear();
            s.acts.clear();
            s.actNo = 1;
            s.written = s.actLen = s.mains = 0;
            s.climaxTitle.clear();
        }
        g_sagas[guid] = s;
    }

    // what is gone before, kept short: the newest matters most
    std::string Tail(std::string const& s, size_t n) { return s.size() <= n ? s : "..." + s.substr(s.size() - n); }

    std::string HeroLine(Player* p)
    {
        ChrRacesEntry const* race = sChrRacesStore.LookupEntry(p->getRace());
        ChrClassesEntry const* cls = sChrClassesStore.LookupEntry(p->getClass());
        return std::string("a level ") + std::to_string(p->GetLevel()) + " " + (race ? race->name[0] : "") + " " +
               (cls ? cls->name[0] : "") + " " + SideWord(p) + ", now in " +
               AreaName(p->GetZoneId());
    }

    // The real creatures and places of the hero's surroundings, so a saga's foes and lands exist in the game.
    std::string NearbyWorld(Player* p)
    {
        std::vector<std::string> foes, places;
        int32 lvl = int32(p->GetLevel());
        // nearest first: the spawn table's own order would always offer the same corner of a zone
        std::vector<std::pair<float, Prey const*>> closest;
        for (Prey const& s : g_prey)
        {
            float d = std::hypot(s.x - p->GetPositionX(), s.y - p->GetPositionY());
            if (s.map != p->GetMapId() || d > 1500.0f || int32(s.maxLevel) < lvl - 6 || int32(s.minLevel) > lvl + 6 ||
                g_preyCount[s.entry] < 3)
                continue;
            closest.push_back({ d, &s });
        }
        std::sort(closest.begin(), closest.end(), [](auto const& a, auto const& b) { return a.first < b.first; });
        for (auto const& n : closest)
        {
            Prey const& s = *n.second;
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(s.entry);
            if (t && foes.size() < 16 && std::find(foes.begin(), foes.end(), t->Name) == foes.end())
                foes.push_back(t->Name);
            std::string place = AreaName(sMapMgr->GetAreaId(PHASEMASK_NORMAL, s.map, s.x, s.y, s.z));
            if (!place.empty() && places.size() < 10 && std::find(places.begin(), places.end(), place) == places.end())
                places.push_back(place);
        }
        std::string out;
        if (!foes.empty())
        {
            out += "Creatures that really live around the hero now:";
            for (size_t i = 0; i < foes.size(); ++i) out += (i ? ", " : " ") + foes[i];
            out += ".\n";
        }
        if (!places.empty())
        {
            out += "Places around the hero:";
            for (size_t i = 0; i < places.size(); ++i) out += (i ? ", " : " ") + places[i];
            out += ".\n";
        }
        return out;
    }

    // ---- renown: how well each land knows the hero, and the titles given ----------------------------------------
    // Each land keeps its own renown (Chris, 26 Dec 2026): deeds done there raise it, word carries a share to the lands
    // nearby. Stranger, known, respected, hero - a hero of a land is greeted as one and sent on to the next. All the
    // lands together are how far the hero's name has spread, and that decides how big a saga may be.
    std::unordered_map<ObjectGuid::LowType, std::unordered_map<uint32, uint32>> g_renown;
    struct Titles { std::vector<std::string> list; std::string active; };
    std::unordered_map<ObjectGuid::LowType, Titles> g_titles;
    std::unordered_map<ObjectGuid::LowType, std::set<ObjectGuid::LowType>> g_titleTold;   // viewer -> heroes told

    uint32 TierOf(uint32 points) { return points < 60 ? 0 : points < 200 ? 1 : points < 450 ? 2 : 3; }
    char const* TierName(uint32 t) { return t == 0 ? "a stranger" : t == 1 ? "known" : t == 2 ? "respected" : "a hero"; }

    uint32 RenownIn(ObjectGuid::LowType guid, uint32 zone)
    {
        auto it = g_renown.find(guid);
        if (it == g_renown.end())
            return 0;
        auto z = it->second.find(zone);
        return z == it->second.end() ? 0 : z->second;
    }

    uint32 RenownTotal(ObjectGuid::LowType guid)
    {
        uint32 sum = 0;
        if (auto it = g_renown.find(guid); it != g_renown.end())
            for (auto const& [zone, pts] : it->second)
                sum += pts;
        return sum;
    }

    std::string RenownLine(Player* p)
    {
        if (!p)
            return "";
        uint32 zone = p->GetZoneId(), t = TierOf(RenownIn(p->GetGUID().GetCounter(), zone));
        std::string where = AreaName(zone);
        if (where.empty())
            return "";
        static char const* how[4] = {
            "In %s the hero is a stranger: nobody here knows their name or deeds yet.",
            "In %s the hero is known: some folk here have heard of their help.",
            "In %s the hero is respected: people here trust them with serious matters.",
            "In %s the hero is hailed as a hero of the land: people greet them with honour and look to them." };
        char buf[256];
        std::snprintf(buf, sizeof(buf), how[t], where.c_str());
        return buf;
    }

    void LoadRenown(ObjectGuid::LowType guid)
    {
        auto& r = g_renown[guid];
        r.clear();
        if (QueryResult q = CharacterDatabase.Query("SELECT `zone`, `points` FROM `character_personal_journey_renown` WHERE `guid` = {}", guid))
            do { Field* f = q->Fetch(); r[f[0].Get<uint32>()] = f[1].Get<uint32>(); } while (q->NextRow());
        Titles& t = g_titles[guid];
        t = Titles();
        if (QueryResult q = CharacterDatabase.Query("SELECT `title`, `active` FROM `character_personal_journey_titles` WHERE `guid` = {} "
                                                    "ORDER BY `given`", guid))
            do
            {
                Field* f = q->Fetch();
                t.list.push_back(f[0].Get<std::string>());
                if (f[1].Get<uint8>())
                    t.active = t.list.back();
            } while (q->NextRow());
    }

    void TellTitle(Player* p);

    // the hero's own titles for the add-on's chooser on the character sheet: HTB (borne), HTI each, HTE
    void SendTitles(Player* p)
    {
        Titles const& t = g_titles[p->GetGUID().GetCounter()];
        Whisper(p, "PJ\tHTB\t" + t.active);
        for (std::string const& title : t.list)
            Whisper(p, "PJ\tHTI\t" + title);
        Whisper(p, "PJ\tHTE");
    }

    void GiveTitle(Player* p, std::string title, std::string const& by)
    {
        title = Clean(title);
        if (title.size() < 3 || title.size() > 60 || Garbled(title))
            return;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        Titles& t = g_titles[guid];
        if (std::find(t.list.begin(), t.list.end(), title) != t.list.end())
            return;
        t.list.push_back(title);
        bool first = t.active.empty();
        if (first)
            t.active = title;
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_titles` (`guid`, `title`, `active`, `given`) VALUES ({}, '{}', {}, {})",
                                  guid, Esc(title), first ? 1 : 0, uint32(GameTime::GetGameTime().count()));
        Herald(p, by + " names you " + title);
        PersonalJourney_TextLog(p, "title", by + " names the hero " + title);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + by + " names you |cffffd100" + title +
                                                    "|r. (Choose which you bear on your character sheet, or |cffffd100.journey title|r.)");
        SendTitles(p);
        CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " was named " + title + " by " + by + ".", 6);
        if (first)
            TellTitle(p);
    }

    // the middle of a land, from the people who live there: word travels to the lands nearest to it
    std::pair<uint16, std::pair<float, float>> ZoneMiddle(uint32 zone)
    {
        static std::unordered_map<uint32, std::pair<uint16, std::pair<float, float>>> cache;
        if (auto it = cache.find(zone); it != cache.end())
            return it->second;
        double x = 0, y = 0; uint32 n = 0; uint16 map = 0;
        for (Spot const& sp : g_givers)
            if (sp.zone == zone) { x += sp.x; y += sp.y; ++n; map = sp.map; }
        auto v = std::make_pair(map, std::make_pair(n ? float(x / n) : 0.0f, n ? float(y / n) : 0.0f));
        if (n)
            cache[zone] = v;
        return v;
    }

    void AddRenownTo(Player* p, uint32 zone, uint32 pts)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        uint32& have = g_renown[guid][zone];
        uint32 before = TierOf(have);
        have += pts;
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_renown` (`guid`, `zone`, `points`) VALUES ({}, {}, {})",
                                  guid, zone, have);
        uint32 after = TierOf(have);
        if (after <= before)
            return;
        std::string where = AreaName(zone);
        if (after == 3)
        {
            GiveTitle(p, "Hero of " + where, "The folk of " + where);
            CoaChatBridge::Happened(p, "The folk of " + where + " hail you as a hero of their land.");
        }
        else if (zone == p->GetZoneId())
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r In " + where + " you are now " + TierName(after) + ".");
    }

    // a deed done here: the land itself, and a quarter of it in the nearest lands, where word of it travels
    void AddRenown(Player* p, uint32 pts)
    {
        uint32 zone = p->GetZoneId();
        if (!zone || !pts)
            return;
        AddRenownTo(p, zone, pts);
        auto mid = ZoneMiddle(zone);
        if (!mid.first && mid.second.first == 0.0f)
            return;
        std::vector<std::pair<float, uint32>> closeBy;
        std::set<uint32> seen{ zone };
        for (Spot const& sp : g_givers)
        {
            if (!sp.zone || seen.count(sp.zone) || sp.map != mid.first)
                continue;
            seen.insert(sp.zone);
            auto other = ZoneMiddle(sp.zone);
            float d = std::hypot(other.second.first - mid.second.first, other.second.second - mid.second.second);
            if (d < 3000.0f)
                closeBy.push_back({ d, sp.zone });
        }
        std::sort(closeBy.begin(), closeBy.end());
        for (size_t i = 0; i < closeBy.size() && i < 3; ++i)
            AddRenownTo(p, closeBy[i].second, std::max<uint32>(1, pts / 4));
    }

    // the title a hero bears, told to everyone closeBy who sees them (the add-on puts it in the tooltip)
    void TellTitle(Player* p)
    {
        for (auto& [viewer, told] : g_titleTold)
            told.erase(p->GetGUID().GetCounter());
    }

    void TitleUpdate()
    {
        for (auto const& [guid, t] : g_titles)
        {
            Player* hero = ObjectAccessor::FindPlayerByLowGUID(guid);
            if (!hero || !hero->IsInWorld())
                continue;
            char g[24];
            std::snprintf(g, sizeof(g), "0x%016llX", static_cast<unsigned long long>(hero->GetGUID().GetRawValue()));
            std::list<Player*> closeBy;
            Acore::AnyPlayerInObjectRangeCheck check(hero, 100.0f);
            Acore::PlayerListSearcher<Acore::AnyPlayerInObjectRangeCheck> searcher(hero, closeBy, check);
            Cell::VisitObjects(hero, searcher, 100.0f);
            closeBy.push_back(hero);
            for (Player* v : closeBy)
            {
                if (!v->GetSession() || v->GetSession()->IsBot())
                    continue;
                auto& told = g_titleTold[v->GetGUID().GetCounter()];
                if (told.count(guid))
                    continue;
                told.insert(guid);
                Whisper(v, "PJ\tPT\t" + std::string(g) + "\t" + t.active);
            }
        }
    }

    // How far the hero's name has spread: all the lands together.
    uint32 FameOf(Player* p)
    {
        uint32 sum = RenownTotal(p->GetGUID().GetCounter());
        return sum < 120 ? 0 : sum < 600 ? 1 : sum < 2000 ? 2 : 3;
    }

    std::string FameLine(Player* p)
    {
        std::string here = RenownLine(p);
        switch (FameOf(p))
        {
            case 0: return "nobody yet - a newcomer no one has heard of. Only common folk (a farmer, a smith, a cook, a plain"
                           " guard) would ask such a one for help, and only for small matters of their own place. " + here;
            case 1: return "known in a few places. A sergeant, a merchant, a village elder may turn to the hero; matters may"
                           " reach across a land, and for the right reason even a leader may call on someone like them. " + here;
            case 2: return "known across the land. Officers, scholars and nobles seek the hero out; plots, cults and old foes"
                           " are fitting. " + here;
            default: return "a legend. Leaders and kings may call on the hero. " + here;
        }
    }

    // The lands the hero is strong enough for (World Journey's floors), nearest first, each with what the lore says of it.
    std::vector<uint32> FitZones(Player* p, size_t most)
    {
        // asked many times while a saga is planned, and a long look at the whole world each time: kept for a while
        struct Kept { time_t at = 0; uint8 level = 0; uint32 zone = 0; std::vector<uint32> all; };
        static std::unordered_map<ObjectGuid::LowType, Kept> kept;
        Kept& k = kept[p->GetGUID().GetCounter()];
        time_t const now = GameTime::GetGameTime().count();
        if (!k.all.empty() && now - k.at < 1800 && k.level == p->GetLevel() && k.zone == p->GetZoneId())
            return std::vector<uint32>(k.all.begin(), k.all.begin() + std::min(most, k.all.size()));
        std::unordered_map<uint32, float> best;
        for (Spot const& sp : g_givers)
        {
            if (!sp.zone)
                continue;
            MapEntry const* m = sMapStore.LookupEntry(sp.map);
            if (!m || m->Instanceable() || !Suits(p, sp.map, sp.x, sp.y))
                continue;
            float d = sp.map == p->GetMapId() ? std::hypot(sp.x - p->GetPositionX(), sp.y - p->GetPositionY()) : 1e7f;
            auto it = best.find(sp.zone);
            if (it == best.end() || d < it->second)
                best[sp.zone] = d;
        }
        std::vector<std::pair<float, uint32>> order;
        for (auto const& [zone, d] : best)
            order.push_back({ zone == p->GetZoneId() ? -1.0f : d, zone });
        std::sort(order.begin(), order.end());
        std::vector<uint32> out;
        for (auto const& o : order)
            if (!AreaName(o.second).empty())
                out.push_back(o.second);
        k = Kept{ now, p->GetLevel(), p->GetZoneId(), out };
        if (out.size() > most)
            out.resize(most);
        return out;
    }

    uint32 jpGiverEntry = 0;   // who asks, while a saga task's foes are chosen
    std::unordered_map<ObjectGuid::LowType, std::vector<uint32>> g_villainPick;   // the villains a plan may choose from

    std::string FitLands(Player* p)
    {
        std::string out;
        for (uint32 zone : FitZones(p, 8))
        {
            std::string lore = CoaChatBridge::ZoneLore(zone);
            out += "- " + AreaName(zone) + (lore.empty() ? "" : ": " + lore.substr(0, 260)) + "\n";
        }
        return out;
    }

    uint32 ZoneByName(Player* p, std::string const& where)
    {
        std::string w = Lower(where);
        for (uint32 zone : FitZones(p, 40))
        {
            std::string n = Lower(AreaName(zone));
            if (!n.empty() && (w.find(n) != std::string::npos || n.find(w) != std::string::npos))
                return zone;
        }
        return 0;
    }

    // What kind of saga begins: by chance, by what the hero has done and how the peoples stand to them - never the same
    // kind twice running (but for the plain hunt, and that seldom).
    void ChooseForm(Player* p, Saga& s, std::vector<uint32> const& fit)
    {
        Plot& t = s.plot;
        uint32 const last = t.lastForm;
        std::string const used = t.used;
        uint32 const power = t.power;
        std::string const deeds = t.deeds, seen = t.seen;
        bool const helped = t.helped;
        time_t const hunters = t.hunters;
        t = Plot();
        t.hunters = hunters;
        t.used = used; t.power = power; t.deeds = deeds; t.seen = seen; t.helped = helped; t.lastForm = last;
        s.wname.clear(); s.wline.clear(); s.wpower.clear();
        s.weapon = 0;
        bool const free = IsFreeborn(p);
        uint32 const lvl = p->GetLevel();
        auto fits = [&](uint32 z) { return std::find(fit.begin(), fit.end(), z) != fit.end(); };
        struct Way { uint32 w; uint8 form; uint32 faction = 0, from = 0, to = 0; std::vector<uint32> route; };
        std::vector<Way> ways;
        ways.push_back({ last == P_HUNT ? 15u : 40u, P_HUNT });
        // a people the story turns on: the one the hero has fallen out with, the one whose mind is changing, or one close by
        {
            std::map<uint32, int32> before;
            std::istringstream in(seen);
            for (std::string v; std::getline(in, v, ',');)
                if (size_t c = v.find(':'); c != std::string::npos)
                    before[uint32(std::atoi(v.c_str()))] = std::atoi(v.c_str() + c + 1);
            uint32 best = 0, weight = 0;
            for (People const& e : g_peoples)
            {
                FactionEntry const* f = sFactionStore.LookupEntry(e.faction);
                if (!f || (!free && e.horde != (p->GetTeamId() == TEAM_HORDE)) || std::none_of(e.lands.begin(), e.lands.end(), fits))
                    continue;
                int32 const now = p->GetReputationMgr().GetReputation(f);
                ReputationRank const rank = p->GetReputationRank(e.faction);
                uint32 w = 10 + Rand(0, 12);
                if (rank < REP_NEUTRAL) w += 70;
                if (auto b = before.find(e.faction); b != before.end() && std::abs(now - b->second) >= 1200) w += 40;
                if (rank >= REP_REVERED) w += 20;
                if (std::find(e.lands.begin(), e.lands.end(), p->GetZoneId()) != e.lands.end()) w += 15;
                if (w > weight) { weight = w; best = e.faction; }
            }
            if (best && last != P_PEOPLE)
                ways.push_back({ weight, P_PEOPLE, best });
        }
        // the long road: one leader's word to another, through the lands between
        if (g_sc.journeys && last != P_ROAD && s.no >= 1 && lvl >= 10)
        {
            std::vector<Way> roads;
            for (People const& a : g_peoples)
            {
                Spot const* as = LeaderSpot(a.leader);
                if (!as || as->map != p->GetMapId() || p->GetReputationRank(a.faction) < REP_FRIENDLY ||
                    std::hypot(as->x - p->GetPositionX(), as->y - p->GetPositionY()) > 6000.0f)
                    continue;
                for (People const& b : g_peoples)
                {
                    if (b.faction == a.faction || b.city == a.city || p->GetReputationRank(b.faction) < REP_NEUTRAL || !LeaderSpot(b.leader))
                        continue;
                    std::vector<uint32> r = Road(a.city, b.city);
                    if (r.size() < 4 || r.size() > 8 || !std::all_of(r.begin() + 1, r.end() - 1, fits))
                        continue;
                    if (r.size() > 6)   // the land at the first city's own door, then the one before the last, are ridden through
                        r.erase(r.begin() + 1);
                    if (r.size() > 6)
                        r.erase(r.end() - 2);
                    roads.push_back({ free && a.horde != b.horde ? 3u : 1u, P_ROAD, a.faction, a.leader, b.leader, r });
                }
            }
            uint32 sum = 0;
            for (Way const& w : roads) sum += w.w;
            if (sum)
            {
                uint32 roll = Rand(1, sum);
                for (Way w : roads)
                {
                    if (roll <= w.w) { w.w = free ? 45 : 30; ways.push_back(w); break; }
                    roll -= w.w;
                }
            }
        }
        // a weapon that grows with the hero (mod-everember forges it)
        if (last != P_WEAPON && lvl >= 5 && SagaWeapon::Forge() && SagaWeapon::Kind() && !SagaWeapon::Kind()(p).empty())
            ways.push_back({ 35, P_WEAPON });
        // the head of a people the hero has made an enemy of: their own choices led them there
        if (lvl >= 50)
            for (People const& e : g_peoples)
                if (p->GetReputationRank(e.faction) <= REP_HOSTILE && LeaderSpot(e.leader) && (free || e.horde != (p->GetTeamId() == TEAM_HORDE)))
                {
                    if (last != P_LEADER && used.find("," + std::to_string(e.leader) + ",") == std::string::npos)
                        ways.push_back({ 25, P_LEADER, e.faction });
                }
        uint32 total = 0;
        for (Way const& w : ways) total += w.w;
        uint32 roll = Rand(1, total);
        Way pick = ways.front();
        for (Way const& w : ways)
        {
            if (roll <= w.w) { pick = w; break; }
            roll -= w.w;
        }
        t.form = pick.form;
        t.faction = pick.faction;
        t.from = pick.from;
        t.to = pick.to;
        t.route = pick.route;
        t.len = pick.form == P_ROAD ? uint32(pick.route.size()) : Rand(std::min<uint32>(3, g_sc.acts), g_sc.acts);
        if (pick.form == P_PEOPLE || pick.form == P_LEADER || pick.form == P_WEAPON)
            t.len = std::max<uint32>(t.len, std::min<uint32>(4, g_sc.acts));
        t.veiled = pick.form == P_HUNT && t.len >= 4 && Rand(1, 100) <= 35;
        t.lastForm = pick.form;
        if (pick.form == P_LEADER)
            if (People const* e = PeopleOf(pick.faction))
            {
                t.villain = e->leader;
                t.side = -1;
                t.turned = true;
            }
    }

    // what each act is for, so the saga is one trail and not a string of troubles
    std::string Beat(Saga const& s, uint32 k)
    {
        uint32 const n = SagaLen(s);
        Plot const& t = s.plot;
        if (t.form == P_ROAD)
        {
            std::string const land = k <= t.route.size() ? AreaName(t.route[k - 1]) : "";
            if (k == 1)
                return "plays in " + land + ": " + CreatureName(t.from) + " has the hero called, says what this errand is and why it can be nobody"
                       " else, and someone already knows of it";
            if (k >= n)
                return "plays in " + land + ": the gates of the city, the last attempt to stop the hero, and the audience with " + CreatureName(t.to);
            return "plays in " + land + ", a stage of the road: its people have a trouble of their own that bars the way or needs the hero, those who"
                   " want the errand to fail are close, and the hero leaves with a way onward";
        }
        if (k >= n)
            return "the showdown: " + CreatureName(t.villain) + " in person; what the whole saga led to is decided";
        if (k == 1)
            return t.form == P_WEAPON ? "the beginning: how so plain a weapon comes to the hero, the first sign that there is more to it, and the first who want it"
                                      : "signs: the trouble is felt through others - a band or beasts of this land that are driven out, stirred up, paid or robbed by"
                                        " the one behind it; its end shows that someone stands behind it";
        if (k == n - 1)
            return "he strikes back: at the hero, at those who helped them or at the place they fought for; something is lost, and the way to him lies open";
        if (k == n / 2 + 1)
            return "they cross paths: the one behind it turns to the hero with an offer or a threat that touches who the hero is";
        return "closer: his own band, what they are really after, and someone who knows him";
    }

    void PlanSaga(Player* p, Saga& s)
    {
        if (s.planning || s.deciding || !s.question.empty() || GameTime::GetGameTime().count() < s.retryAt)
            return;
        if (!s.title.empty() && s.plot.form == P_OLD)   // a saga from before there was a plot: its act is told out, then a new one begins
        {
            if (!s.acts.empty())
                return;
            s.actNo = SagaLen(s) + 1;
        }
        bool fresh = s.no == 0 || s.title.empty() || (s.acts.empty() && s.actNo > SagaLen(s));
        if (fresh && !s.title.empty())
            s.past += "\nThe saga \"" + s.title + "\" came to its end. (" + s.thread + ")";
        std::vector<uint32> lands;
        if (fresh)
        {
            lands = FitZones(p, 60);
            s.actNo = 1;
            s.actLen = 0;
            s.mains = 0;
            s.title.clear();
            s.thread.clear();
            s.acts.clear();
            s.written = 0;
            s.climaxTitle.clear();
            s.situation.clear();
            s.villain.clear();
            ChooseForm(p, s, lands);
        }
        Plot& t = s.plot;
        uint32 const n = SagaLen(s);
        uint32 have = uint32(s.acts.size());
        uint32 want = std::min<uint32>(3, n + 1 - std::min(s.actNo + have, n + 1));
        // the people's question is asked half way: what comes after hangs on the answer and is not planned before it
        if (t.form == P_PEOPLE && !t.turned && !fresh)
            want = std::min<uint32>(want, n / 2 + 1 > s.actNo + have ? n / 2 + 1 - s.actNo - have : 0);
        if (fresh)
            want = std::min<uint32>(3, t.form == P_PEOPLE ? std::max<uint32>(1, n / 2) : n);
        if (!want)
            return;
        std::ostringstream o;
        o << "You are the storyteller of an endless tale in World of Warcraft (Conquest of Azeroth). It follows one hero: "
          << HeroLine(p) << ". Wherever you speak of the hero, write $N.\n" << SheetLine(p)
          << "How far the hero's name has spread: " << FameLine(p) << "\n" << RepLine(p, t.seen);
        if (!s.past.empty())
            o << "What has gone before:\n" << Tail(s.past, 1500) << "\n";
        if (!t.deeds.empty())
            o << "What the hero has really done of late (nothing else happened):\n" << DeedLines(t, 8);
        if (!s.decisions.empty())
            o << "Choices the hero made (they must matter):\n" << Tail(s.decisions, 600) << "\n";
        if (!s.cast.empty())
            o << "People the hero has met who may come back: " << Tail(s.cast, 400) << "\n";
        if (!s.threads.empty())
            o << "Threads left open by earlier sagas: " << Tail(s.threads, 400) << "\n";
        People const* e = PeopleOf(t.faction);
        g_villainPick[p->GetGUID().GetCounter()].clear();
        if (fresh)
        {
            o << "A new saga begins now. ";
            switch (t.form)
            {
                case P_ROAD:
                    o << "It is a long road: " << CreatureName(t.from) << " of " << FactionName(t.faction) << " has a word for " << CreatureName(t.to)
                      << " that cannot go by their own people, and " << (IsFreeborn(p) ? "only one who is Freeborn, sworn to neither side, can carry it through both"
                         " peoples' lands" : "it has to be someone they trust who will not be looked for") << ". Say what stands in that word and what hangs on it. The road:";
                    for (size_t i = 0; i < t.route.size(); ++i)
                        o << (i ? " > " : " ") << AreaName(t.route[i]);
                    o << ". Someone wants it never to arrive: that one is the villain.\n";
                    break;
                case P_WEAPON:
                    o << "It turns on a single weapon: a " << SagaWeapon::Kind()(p) << ", plain and worn and laughed at, that comes to the hero now and wakes as the"
                         " saga goes on - finer with every act, and at the end a weapon of legend that is the hero's alone. Tell who made it and for what, why it"
                         " sleeps, and why it answers this hero (their calling, their people, their past). weapon_name: the name it bears from first to last (two to"
                         " four words); weapon_line: one short sentence on it; weapon_power: the power it wakes to, in two or three plain words. The villain wants it"
                         " or fears it. It is the one thing of worth in this tale.\n";
                    break;
                case P_PEOPLE:
                    o << "It turns on a people: " << FactionName(t.faction) << ", who are " << RankWord(p->GetReputationRank(t.faction)) << " to the hero. Their own"
                         " trouble draws the hero in; half way the hero will have to choose whether to stand with them or against them, and the end either"
                         " mends everything between them or breaks it. So let both sides of the matter be understandable, with a real wrong on each.\n";
                    break;
                case P_LEADER:
                    o << "The hero has long been an enemy of " << FactionName(t.faction) << ". Now it comes to the very top: the saga leads to "
                      << CreatureName(t.villain) << ", step by step, through their own land and city, and the hero will need a great company at the end."
                         " Tell it from the hero's side, without making a monster of the one they face.\n";
                    break;
                default:
                    o << (!s.past.empty() ? "It grows out of what went before where that fits: an open thread, a person met, a choice that bears fruit.\n"
                                          : "It is the first of the hero's life, small and close to home at the start.\n");
                    if (t.veiled)
                        o << "For most of it nobody knows who stands behind the trouble, and the wrong one is suspected first: keep the villain's name out of the"
                             " title, the thread, and the titles and goals of the acts.\n";
                    break;
            }
            if (t.form != P_LEADER)
            {
                std::vector<uint32> own;
                if (t.form == P_ROAD)
                    own = t.route;
                else if (e)
                    own = e->lands;
                // a villain met by any character of this account is known: a hero made anew meets another (Chris, 2 Jan 2027)
                std::string known;
                if (QueryResult k = CharacterDatabase.Query("SELECT `villain` FROM `account_personal_journey_villain` WHERE `account` = {} ORDER BY `at` DESC LIMIT 40",
                                                            p->GetSession()->GetAccountId()))
                    do
                        known += std::to_string(k->Fetch()[0].Get<uint32>()) + ",";
                    while (k->NextRow());
                std::vector<Villain const*> v = VillainsFor(p, lands, (t.used.empty() ? std::string(",") : t.used) + known, own);
                if (v.empty())
                    v = VillainsFor(p, lands, t.used, own);
                if (!v.empty())
                {
                    o << "Who stands behind the trouble: choose ONE of these, who really live in the world (villain_pick is the number), the one who makes the"
                         " best story for this hero. Keep the name and what they are; invent what they want and why:\n";
                    for (size_t i = 0; i < v.size(); ++i)
                    {
                        o << (i + 1) << ". " << VillainText(*v[i]) << "\n";
                        g_villainPick[p->GetGUID().GetCounter()].push_back(v[i]->entry);
                    }
                }
            }
            o << "Give the saga a title, its thread (the great trouble behind it, two or three sentences), its villain (that one by name: what they want"
                 " and why, one or two sentences - a reason a person could have, not evil for its own sake), its stakes (what is lost if the hero"
                 " fails, and what it means to the hero themselves), an ally (one person of the place who will stand by the hero, by name and"
                 " calling) and a loose end (something the finale will leave open for a later saga). villain_letter: what the villain will write to"
                 " the hero when their paths cross, an offer or a threat in three to five sentences, in the first person, signed with the name.\n"
                 "The saga has " << n << " acts; plan its first " << want << ".\n";
        }
        else
        {
            o << "The saga \"" << s.title << "\": " << s.thread << " Its villain: " << s.villain << ". At stake: " << s.stakes
              << "\nIt has " << n << " acts; act " << s.actNo << " is going on now";
            for (size_t i = 0; i < s.acts.size(); ++i)
                o << (i ? "; then act " + std::to_string(s.actNo + i) : ": ") << " \"" << s.acts[i].title << "\" - " << s.acts[i].goal;
            o << ".\n";
            if (t.form == P_WEAPON)
                o << "It turns on the weapon " << s.wname << ", which the hero bears and which grows finer with each act.\n";
            if (t.form == P_PEOPLE && t.side)
                o << "The hero has chosen to stand " << (t.side > 0 ? "WITH " : "AGAINST ") << FactionName(t.faction) << (t.side > 0 ? "" : ": from now on their"
                     " soldiers are the foe, and whoever asks the hero for help has a grievance against them") << ".\n";
            o << "Plan the next " << want << " act(s), after those. Keep saga_title, thread, villain, stakes, ally and loose_end as they are.\n"
                 "The fields act1_" << (want > 1 ? " to act" + std::to_string(want) + "_" : std::string()) << " are for these NEW acts: act1_ is"
                 " the saga's act " << (s.actNo + have) << ", not its first one. Do not write down the acts above again.\n";
        }
        if (std::string told = ToldActs(s); !told.empty())
            o << "Acts told already: " << told << ". None of them comes again under this name or another.\n";
        uint32 const first = fresh ? 1 : s.actNo + have;
        o << "What each act is for:\n";
        for (uint32 i = 0; i < want; ++i)
            o << "- act" << (i + 1) << "_ (the saga's act " << (first + i) << " of " << n << "): " << Beat(s, first + i) << ".\n";
        o << "ONE TRAIL: every act is the next step on the same trail to the same villain. Foes may change, but never without reason: each act's end"
             " shows who sent, drove, paid or armed the ones just fought, and that is the next act's foe. After each act a reader must be able to say in"
             " one sentence how it brought the hero closer to the one behind it all.\n"
             "Build the story on people, wrongs, debts, fear, love and ambition. No artifacts, relics, tomes, ledgers, maps, blueprints, crystals, strange"
             " hums or unknown energies" << (t.form == P_WEAPON ? ", but for the weapon itself" : "") << ".\n"
             "Lands fit for the hero's strength (the first is where the hero is):\n" << FitLands(p) << NearbyWorld(p);
        if (Villain const* v = VillainOf(t.villain); v && !fresh)
            o << "The villain: " << VillainText(*v) << ".\n";
        if (t.form == P_LEADER || (t.form == P_PEOPLE && t.side < 0))
            if (auto f = g_factionFolk.find(t.faction); f != g_factionFolk.end())
            {
                o << "Their soldiers:";
                for (size_t i = 0; i < f->second.size() && i < 5; ++i)
                    o << (i ? ", " : " ") << CreatureName(f->second[i]);
                o << ".\n";
            }
        o << "The world is the World of Warcraft as its lore tells it: keep to it. The hero is what they are (people, calling, roleplay sheet): that"
             " shapes how folk meet them and why they are the one asked. Let the saga be about this hero, not about any hero.\n"
             "Each act: a title; its goal (what must be done and why, one sentence); its foe (one kind of creature from the villain's band or from"
             " the creatures named above, by its exact name); where it plays (one land from the list, by its name); its steps (three or four stations,"
             " each following from the one before, ONLY of these kinds, because nothing else can happen in this world: fight the act's foe, go and look at a"
             " place, gather what the foe carries, bring word to someone who lives there - the last one always a fight; \" > \" between them. Nobody who"
             " would have to appear for it: no wounded scout, captive, witness, guard, caravan, messenger or lieutenant - the hero would look for them and"
             " find no one); its situation (who suffers, what is short, what"
             " threatens, in two sentences); its sky: empty for most acts, or - where the story has a cause for it, a rite, a curse, a battle's eve -"
             " one of: " << SkyWords << ".\n"
             "Every act needs a moment a player would tell a friend about, and it is a fight, a discovery about the foe or a hard choice: never one that needs"
             " a person who is not in the world.\n"
             "Invent no monsters, tombs or ruins; no game terms.\n"
             "Reply with one JSON object: saga_title, thread, villain, villain_pick, stakes, ally, loose_end, villain_letter"
          << (t.form == P_WEAPON ? ", weapon_name, weapon_line, weapon_power" : "") << ", and for each new act K from 1 to " << want
          << ": actK_title, actK_goal, actK_foe, actK_where, actK_steps, actK_situation, actK_sky.";
        s.planning = true;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        // room for all acts at once: piecemeal plans lose the thread
        if (!CoaChatBridge::GenerateJson(o.str(), 3000, PlanSchema, [guid](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_sagaLock);
                g_sagaDone.push_back({ guid, 0, ok, text });
            }))
        {
            s.planning = false;
            s.retryAt = GameTime::GetGameTime().count() + 60;
        }
        else
            LOG_INFO("module", "Personal Journey: {} acts of {}'s saga are being planned (kind {}, {} acts in all).", want, p->GetName(), uint32(t.form), n);
    }

    // What may follow from a choice: only what the realm can really bring about.
    char const* const Consequences =
        "power (the hero takes something for themselves: a fine piece of gear, and those turned down are angrier for it), "
        "ally (someone is in the hero's debt and will fight beside them in the next great battle), "
        "letter (the people turned down write to the hero), "
        "hunters (hired blades will come after the hero on the road), "
        "raid (the foe strikes at the nearest village), "
        "feud (the people turned down send their own soldiers against the place the hero stood up for), "
        "occupation (the foe takes the place nearby and holds it until someone wins it back), "
        "sky (the weather itself turns: storm, fog, black rain or an endless night over the land), "
        "peace (the foe keeps away from here for a while)";

    // Is this people part of what is told (small letters)?
    bool Concerned(std::string const& faction, std::string const& told)
    {
        static std::vector<std::pair<char const*, std::vector<char const*>>> const peoples = {
            { "stormwind", { "stormwind", " human", "alliance" } }, { "ironforge", { "ironforge", " dwar", "alliance" } },
            { "darnassus", { "darnassus", "night el", "kaldorei", "alliance" } }, { "gnomeregan", { "gnom", "alliance" } },
            { "exodar", { "exodar", "draenei", "alliance" } }, { "orgrimmar", { "orgrimmar", " orc", "horde" } },
            { "thunder bluff", { "thunder bluff", "tauren", "horde" } }, { "undercity", { "undercity", "forsaken", "horde" } },
            { "darkspear", { "darkspear", "horde" } }, { "silvermoon", { "silvermoon", "blood el", "sin'dorei", "horde" } } };
        std::string const f = Lower(faction);
        for (auto const& [name, words] : peoples)
            if (f.find(name) != std::string::npos)
                return std::any_of(words.begin(), words.end(), [&](char const* w) { return told.find(w) != std::string::npos; });
        std::istringstream in(f);
        for (std::string w; in >> w;)
            if (w.size() >= 5 && told.find(w.substr(0, w.size() - 1)) != std::string::npos)
                return true;
        return false;
    }

    void AskChoice(Player* p, Saga& s, Act const& done, std::string const& how, bool mid = false, std::string const& teller = "", uint8 turn = 0)
    {
        Plot& t = s.plot;
        std::ostringstream o;
        o << "You are the storyteller of an endless tale in World of Warcraft. Its hero: " << HeroLine(p) << ".\n" << SheetLine(p)
          << "The saga \"" << s.title << "\". Its villain: " << (t.veiled && s.actNo < SagaLen(s) ? std::string("not known to the hero yet") : s.villain) << "\n"
          << "WHAT THE HERO HAS REALLY DONE, all of it - nothing else ever happened, whatever the plan says:\n" << DeedLines(t, 8)
          << RepLine(p, t.seen);
        if (!s.decisions.empty())
            o << "Choices the hero made before: " << Tail(s.decisions, 600) << "\n"
                 "Those are settled for good. This choice must be new in kind: no dilemma like one of those above, in another"
                 " dress.\n";
        std::string area = AreaName(p->GetAreaId()), zone = AreaName(p->GetZoneId());
        o << "Where the hero stands now: " << (area.empty() || area == zone ? zone : area + " in " + zone) << ".\n";
        if (turn == 1)
            o << "This is the turning point of the saga, and it is about " << FactionName(t.faction) << ": the hero must now stand WITH them or AGAINST"
                 " them. option_a is to stand with them, option_b to turn against them. Let the scene show both the wrong done to them and the wrong they"
                 " have done; someone of theirs and someone who hates them both speak to the hero. faction_a must be \"" << FactionName(t.faction)
              << "\" and faction_b empty. The player must understand that there is no easy way back.\n";
        else if (turn == 2)
            o << "The saga is at its end: " << CreatureName(t.villain) << " is beaten (" << how << "). The last word is the hero's: what becomes of what the"
                 " villain leaves behind - the band without a master, the power, the people who followed or suffered. Two ways, both understandable.\n";
        else if (mid)
            o << "The hero has just handed in this task to " << (teller.empty() ? std::string("the one who asked for it") : teller) << ": " << how << "\n"
                 "While the hero was away, something happened elsewhere that touches the saga, and " << (teller.empty() ? "that person"
                 : teller) << " tells the hero of it now, as news. Does a real dilemma come of that news, one that belongs to this saga,"
                 " this place and these people?"
                 " Only if it truly fits the story: otherwise reply with an empty question, and the tale simply goes on.\n"
                 "If it fits, the hero must make a choice with weight, as in a good roleplaying game: two ways on, both"
                 " understandable, each with a price.\n";
        else
            o << "An act has just ended: \"" << done.title << "\". The hero's last deed: " << how << "\n"
                 "Now the hero must make a choice with weight, as in a good roleplaying game: two ways on, both understandable,"
                 " each with a price.\n";
        // the one the hero stands before is the one the task was handed in to, and nobody else is there
        bool const told = turn == 0 && !teller.empty();
        if (turn != 1 && !teller.empty())
            o << "The hero stands before " << teller << ", a real person of this place, and NOBODY else is there. No one new comes, lies, kneels or waits"
                 " before the hero: no wounded scout, captive, messenger or survivor. Others are only spoken of, and only as a people or by a name that"
                 " stands above.\n";
        // the player read only the task: a choice out of nowhere cannot be weighed (Chris, 25 Dec 2026); and the plan is
        // no deed: relics "recovered" and tunnels "cleared" that nobody ever saw (2 Jan 2027)
        o << "Never say the hero saw, met, found, took, carried or did anything that is not in the list of deeds; the hero owns no relic, artifact,"
             " map, book or letter. What is new is told as news or happens now, before the hero's eyes. The choice is about people: whom to trust, help,"
             " spare, warn, follow, betray, or what to risk - never about who shall have some object.\n"
             "scene: five to eight sentences" << (told ? ", spoken by " + (teller.empty() ? std::string("the one the hero handed the task to") : teller) +
                                         " in the first person to the hero: the news, who these people are, what they want and what"
                                         " they have done"
                                       : ", speaking to the hero as \"you\": what the last deed has brought about, who"
                                         " is before the hero now, what they want and what they have done")
          << ", tied to the saga; what each way would mean for them and for the story, but not how it ends. Only creatures,"
             " peoples and places that exist in World of Warcraft; nothing the scene does not explain. Promise nothing that will not come: no new"
             " strength, no secret knowledge. No game terms.\n"
             "question: the question itself as the hero hears it from someone in the scene, one or two sentences.\n"
             "option_a and option_b: what the hero does, in the imperative, at most twelve words, clear enough to choose"
             " without the scene, never giving away what follows from it. follows: if this choice grows out of one of the"
             " hero's earlier choices, that earlier choice in a few words; otherwise empty. faction_a and faction_b: the name of a"
             " faction of Azeroth that would think better of the hero for that way - and worse for the other - (Stormwind, Ironforge, Darnassus, Gnomeregan"
             " Exiles, Orgrimmar, Thunder Bluff, Undercity, Darkspear Trolls, Argent Dawn, Cenarion Circle, Bloodsail Buccaneers,"
             " Ravenholdt ...), or empty. Only a people who have a part in the scene and care how it goes; where nobody of"
             " another people is concerned, leave it empty: troubles of one valley do not touch a city across the sea.\n"
             "consequence_a and consequence_b: what really comes of each way, ONE word from this list, the two different where you can: " << Consequences << ".\n"
             "spurned_letter: if the consequence of a way is letter, feud or hunters: what those turned down write to the hero afterwards, three or four"
             " sentences in the first person, angry, hurt or cold; otherwise empty. One JSON object.";
        t.weight = turn == 1 ? 3000 : 0;
        s.deciding = true;
        s.told = turn != 1 && !teller.empty();
        s.mid = mid;
        s.askedAt = GameTime::GetGameTime().count();
        s.choicePrompt = o.str();
        s.choiceRetried = false;
        // the window names where the choice comes from (Chris, 25 Dec 2026: news, an act's end, a consequence)
        s.from = mid ? (teller.empty() ? std::string("News, as you hand in your task") : "News from " + teller)
                     : turn == 2 ? "The end of the saga: " + s.title
                     : "The end of Act " + std::to_string(std::max<uint32>(1, s.actNo - 1)) + ": " + done.title;   // already counted on
        if (turn == 1)
            s.from = "With " + FactionName(t.faction) + " or against them - this weighs for good";
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (!CoaChatBridge::GenerateJson(o.str(), 1600, ChoiceSchema, [guid](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_sagaLock);
                g_sagaDone.push_back({ guid, 1, ok, text });
            }))
            s.deciding = false;
    }

    // How much the open choice moves the peoples: gains for the one, as much lost with the other. The turning point of a
    // people's saga moves a whole rank, up or down.
    int32 ChoiceWeight(Plot const& t) { return t.weight ? int32(t.weight) : int32(g_sc.weight); }

    // What a choice may take away: an everyday one cools a people to Neutral at most, or within Unfriendly, and never makes
    // enemies; only the turning point of a people's saga does that (Chris, 2 Jan 2027: it has to stay reversible).
    int32 LossOf(Player* p, FactionEntry const* f, int32 w, bool turning)
    {
        if (turning)
            return w;
        int32 const now = p->GetReputationMgr().GetReputation(f);
        int32 const floor = now >= 0 ? 0 : now >= -3000 ? -3000 : now;
        return std::clamp(now - floor, 0, w);
    }

    // the hero answered in their own words (.journey answer): the model finds what deed that is and what comes of it
    bool SagaAnswer(Player* p, std::string const& words)
    {
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.question.empty() || s.deciding || words.size() < 3)
            return false;
        std::ostringstream o;
        o << "You are the storyteller of a tale in World of Warcraft. Its hero: " << HeroLine(p) << ".\n" << RepLine(p, s.plot.seen)
          << "The hero stands before a choice:\n" << FromOf(s.question).second << "\n1: " << s.optA << " (" << s.factionA << " would think better of them)\n2: "
          << s.optB << " (" << s.factionB << " would think better of them)\n"
          << "Instead of taking one of the two ways as they are, the hero answers in their own words: \"" << words.substr(0, 300) << "\"\n"
             "Take the hero at their word: they may bargain, lie, threaten, refuse, play both against each other. A claim of something they cannot have or"
             " do stays an empty claim, and those before them know it.\n"
             "reply: how those before the hero answer, two or three sentences, as spoken words.\ndeed: what the hero has thereby done, in the imperative, at"
             " most fourteen words.\ncloser_to: 1 or 2, the way it is nearer to; 0 if neither.\nfaction_up and faction_down: who thinks better and who"
             " worse of the hero for it, names from the two above or empty.\nconsequence: ONE word from: " << Consequences << ".\nOne JSON object.";
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (!CoaChatBridge::GenerateJson(o.str(), 700, AnswerSchema, [guid](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_sagaLock);
                g_sagaDone.push_back({ guid, 2, ok, text });
            }))
            return false;
        s.deciding = true;
        return true;
    }

    bool SagaSettle(Player* p, Saga& s, std::string const& chose, std::string const& other, std::string const& favour, std::string const& spurned,
                    std::string const& follows, uint32 way);

    std::string RepPreview(Player* p, std::string const& favour, std::string const& spurned);

    void Present(Player* p, Saga& s)
    {
        if (s.question.empty())
            return;
        s.remindAt = GameTime::GetGameTime().count() + 600;
        // addon messages carry 255 bytes: question and options go in pieces (never inside a UTF-8 character), then
        // DECIDE; it still carries short options for an older add-on
        auto pieces = [p](char const* tag, std::string const& text)
        {
            for (size_t at = 0; at < text.size();)
            {
                size_t n = std::min<size_t>(200, text.size() - at);
                while (n > 1 && at + n < text.size() && (static_cast<unsigned char>(text[at + n]) & 0xC0) == 0x80)
                    --n;
                Whisper(p, std::string("PJ\t") + tag + "\t" + text.substr(at, n));
                at += n;
            }
        };
        // the add-on shows the words as they come: $N is the hero's name here, not the game's to fill in
        auto [from, body] = FromOf(s.question);
        std::string const ask = Named(p, body, true), a = Named(p, s.optA, true), b = Named(p, s.optB, true);
        if (!from.empty())
            Whisper(p, "PJ\tDECIDEFROM\t" + Named(p, from, true).substr(0, 200));
        pieces("DECIDEQ", ask);
        pieces("DECIDEA", a);
        pieces("DECIDEB", b);
        Whisper(p, "PJ\tDECIDEREP\t" + RepPreview(p, s.factionA, s.factionB) + "\t" + RepPreview(p, s.factionB, s.factionA));
        Whisper(p, "PJ\tDECIDE\t" + a.substr(0, 80) + "\t" + b.substr(0, 80));
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + (from.empty() ? std::string("A choice") : from) + ": " +
                                                    AskOf(ask) + " |cffffd100.journey choose 1|r: "
                                                    + a + ", |cffffd100.journey choose 2|r: " + b + ".");
    }

    uint32 FactionNamed(std::string const& name)
    {
        std::string want = Lower(name);
        if (want.size() < 4)
            return 0;
        for (uint32 i = 0; i < sFactionStore.GetNumRows(); ++i)
            if (FactionEntry const* f = sFactionStore.LookupEntry(i))
                if (f->reputationListID >= 0 && f->name[0] && Lower(f->name[0]) == want)
                    return f->ID;
        return 0;
    }

    // what a choice does to the hero's standing, before they make it: per faction "name~delta~rank now~rank after~in rank
    // after~rank size", joined by ';' (never '|': the client reads it as an escape)
    std::string RepPreview(Player* p, std::string const& favour, std::string const& spurned)
    {
        std::string out;
        auto one = [&](std::string const& name, int32 delta)
        {
            uint32 id = FactionNamed(name);
            FactionEntry const* fe = id ? sFactionStore.LookupEntry(id) : nullptr;
            if (!fe || !delta)
                return;
            int32 const now = p->GetReputationMgr().GetReputation(fe);
            if (delta < 0)
                delta = -LossOf(p, fe, -delta, g_sagas[p->GetGUID().GetCounter()].plot.weight != 0);
            if (!delta)
                return;
            int32 const after = std::clamp(now + delta, ReputationMgr::Reputation_Bottom, ReputationMgr::Reputation_Cap);
            ReputationRank const r0 = ReputationMgr::ReputationToRank(now), r1 = ReputationMgr::ReputationToRank(after);
            int32 base = ReputationMgr::Reputation_Bottom;
            for (uint8 i = 0; i < r1; ++i)
                base += ReputationMgr::PointsInRank[i];
            out += (out.empty() ? "" : ";") + std::string(fe->name[0]) + "~" + std::to_string(delta) + "~" + std::to_string(int(r0)) + "~" +
                   std::to_string(int(r1)) + "~" + std::to_string(after - base) + "~" + std::to_string(ReputationMgr::PointsInRank[r1]);
        };
        if (!g_sc.decisionRep)
            return out;
        Plot const& t = g_sagas[p->GetGUID().GetCounter()].plot;
        int32 const w = ChoiceWeight(t);
        if (t.weight)   // with a people or against them: the second way is theirs as well, the other way round
        {
            one(FactionName(t.faction), favour.empty() ? -w : w);
            return out;
        }
        one(favour, w);
        if (!Lower(spurned).empty() && Lower(spurned) != Lower(favour))
            one(spurned, -w);
        return out;
    }

    void SagaUpdate()
    {
        std::vector<SagaDone> done;
        {
            std::lock_guard<std::mutex> lock(g_sagaLock);
            done.swap(g_sagaDone);
        }
        for (SagaDone const& d : done)
        {
            auto it = g_sagas.find(d.guid);
            Player* p = ObjectAccessor::FindPlayerByLowGUID(d.guid);
            if (it == g_sagas.end() || !p)
                continue;
            Saga& s = it->second;
            std::string text = StripThoughts(d.text);
            if (d.what == 2)
            {
                s.deciding = false;
                std::string const deed = JsonField(text, "deed"), reply = JsonField(text, "reply");
                if (!d.ok || deed.size() < 4)
                {
                    ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r They only look at you. Say it another way, or take one of the two.");
                    Present(p, s);
                    continue;
                }
                uint32 const way = uint32(std::max(0, std::atoi(JsonField(text, "closer_to").c_str())));
                ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + Named(p, reply, true));
                Whisper(p, "PJ\tREPLY\t" + Named(p, reply, true).substr(0, 230));
                PersonalJourney_TextLog(p, "own words", deed + "\n" + reply + "\n(" + JsonField(text, "consequence") + ")");
                SagaSettle(p, s, deed, way == 1 ? s.optB : way == 2 ? s.optA : s.optA + " / " + s.optB, JsonField(text, "faction_up"),
                           JsonField(text, "faction_down"), JsonField(text, "consequence"), way);
                continue;
            }
            if (d.what == 1)
            {
                s.deciding = false;
                s.question = JsonField(text, "question");
                if (auto j = g_players.find(d.guid); s.mid && j != g_players.end() && j->second.state != S_NONE)
                    s.question.clear();   // the news comes too late: the next task is on offer already, the choice is dropped
                std::string scene = JsonField(text, "scene");
                if (!s.question.empty() && scene.size() >= 40)
                    s.question = scene + "\n\n" + s.question;
                std::string follows = JsonField(text, "follows");
                if (!s.question.empty())   // kept in front of the scene: "[[from]]\n\nscene\n\nquestion"
                    s.question = "[[" + (follows.size() >= 4 ? s.from + " - a consequence of your choice: " + follows.substr(0, 80)
                                                            : s.from) + "]]\n\n" + s.question;
                s.optA = JsonField(text, "option_a");
                s.optB = JsonField(text, "option_b");
                s.factionA = JsonField(text, "faction_a");
                s.factionB = JsonField(text, "faction_b");
                s.plot.consA = Lower(JsonField(text, "consequence_a")).substr(0, 30);
                s.plot.consB = Lower(JsonField(text, "consequence_b")).substr(0, 30);
                s.plot.spurned = JsonField(text, "spurned_letter").substr(0, 900);
                if (s.plot.weight)   // the turning point: with the people or against them, whatever the model wrote there
                {
                    s.factionA = FactionName(s.plot.faction);
                    s.factionB.clear();
                }
                else
                {
                    // help for a dwarf scout in a dwarf valley cost standing in Orgrimmar, which had no part in it at all
                    // (Chris, 2 Jan 2027): only a people the scene speaks of thinks better or worse of the hero
                    std::string const told = Lower(scene + " " + s.question + " " + s.optA + " " + s.optB);
                    for (std::string* f : { &s.factionA, &s.factionB })
                        if (!f->empty() && !Concerned(*f, told))
                            f->clear();
                }
                // somebody lies there whom nobody ever saw: told anew, and if he will not go away, no choice at all
                bool const nobody = d.ok && s.told && !s.plot.weight && AboutNobody(Lower(s.question + " " + s.optA + " " + s.optB));
                if (nobody)
                    LOG_INFO("module", "Personal Journey: a choice for {} brought in somebody who is not there (\"{}\" / \"{}\").", p->GetName(), s.optA, s.optB);
                bool const again = nobody || (d.ok && !s.optA.empty() && !s.optB.empty() && !s.plot.weight && SameDilemma(s, s.optA, s.optB));
                if (again && !s.choiceRetried && !s.choicePrompt.empty())
                {
                    s.choiceRetried = true;
                    ObjectGuid::LowType guid = d.guid;
                    std::string const prompt = s.choicePrompt + "\nYour first idea was: \"" + s.optA + "\" or \"" + s.optB + (nobody ?
                        "\". It brings in somebody who is not there (wounded, captive, a survivor or the like). Think of a choice between the people and dangers the"
                        " hero really knows from the list of deeds." : "\". That repeats"
                        " an earlier choice. Think of another matter altogether, with none of those things in it.");
                    if (CoaChatBridge::GenerateJson(prompt, 1400, ChoiceSchema, [guid](bool ok, std::string const& t)
                        {
                            std::lock_guard<std::mutex> lock(g_sagaLock);
                            g_sagaDone.push_back({ guid, 1, ok, t });
                        }))
                    {
                        s.deciding = true;
                        s.question.clear(); s.optA.clear(); s.optB.clear(); s.factionA.clear(); s.factionB.clear();
                        continue;
                    }
                }
                if (!d.ok || again || s.question.size() < 10 || s.optA.empty() || s.optB.empty() || AskedBefore(s, AskOf(s.question)))
                {
                    s.question.clear();   // no choice this time: the story simply goes on
                    if (s.plot.weight)
                    {
                        s.plot.turned = false;   // the turning point has to come: asked again at the next act's end
                        s.plot.weight = 0;
                        if (s.acts.empty() && s.actNo <= SagaLen(s))
                        {
                            s.plot.turned = true;   // nothing planned to go on with: they stay with the people
                            s.plot.side = 1;
                        }
                    }
                    PlanSaga(p, s);
                }
                else
                {
                    PersonalJourney_TextLog(p, "choice", s.question + "\n1: " + s.optA + " (" + s.plot.consA + ")\n2: " + s.optB + " (" + s.plot.consB + ")");
                    Present(p, s);
                }
                SaveSaga(d.guid, s);
                continue;
            }
            s.planning = false;
            std::string title = JsonField(text, "saga_title"), thread = JsonField(text, "thread");
            uint32 got = 0, twice = 0;
            for (int i = 1; i <= 3; ++i)
            {
                std::string k = "act" + std::to_string(i) + "_";
                Act a{ JsonField(text, (k + "title").c_str()), JsonField(text, (k + "goal").c_str()), JsonField(text, (k + "foe").c_str()),
                       JsonField(text, (k + "where").c_str()), JsonField(text, (k + "steps").c_str()), 0,
                       JsonField(text, (k + "situation").c_str()), JsonField(text, (k + "sky").c_str()) };
                for (std::string* f : { &a.title, &a.goal, &a.foe, &a.where, &a.steps, &a.start, &a.mood })   // one line a field when kept
                    std::replace_if(f->begin(), f->end(), [](char c) { return c == '\t' || c == '\n' || c == '\r'; }, ' ');
                a.zone = ZoneByName(p, a.where);
                if (a.title.empty() || a.goal.empty() || s.actNo + s.acts.size() > SagaLen(s))
                    break;   // the model may write more acts than were asked for
                if (ActTold(s, a.title) || std::any_of(s.acts.begin(), s.acts.end(), [&a](Act const& o)
                    { return Bare(o.title) == Bare(a.title) || Bare(o.goal) == Bare(a.goal); }))
                {
                    ++twice;   // the model wrote down the saga so far once more: not told twice
                    continue;
                }
                if (s.plot.form == P_ROAD)   // the road is the server's: each act plays in its land
                    if (size_t at = s.actNo + s.acts.size() - 1; at < s.plot.route.size())
                    {
                        a.zone = s.plot.route[at];
                        a.where = AreaName(a.zone);
                    }
                s.acts.push_back(a);
                ++got;
            }
            if (twice)
                LOG_INFO("module", "Personal Journey: {} planned act(s) for {} were told already and are left out.", twice, p->GetName());
            if (!d.ok || !got)
            {
                if (twice && s.acts.empty() && !s.title.empty() && s.fails >= 3)
                    s.actNo = SagaLen(s) + 1;   // nothing new comes to the model for this saga: the next one begins
                s.retryAt = GameTime::GetGameTime().count() + std::min<uint32>(600, 30u << std::min<uint32>(s.fails++, 4));
                continue;
            }
            s.fails = 0;
            if (s.title.empty())
            {
                ++s.no;
                s.title = title.empty() ? "The Long Road" : title;
                s.thread = thread;
                s.villain = JsonField(text, "villain");
                s.stakes = JsonField(text, "stakes");
                if (s.villain.empty())
                    s.villain = "unknown yet";
                {
                    Plot& t = s.plot;
                    auto const& from = g_villainPick[d.guid];
                    if (!t.villain && !from.empty())
                    {
                        uint32 pick = uint32(std::max(1, std::atoi(JsonField(text, "villain_pick").c_str())));
                        // the name told wins over the number: models miscount
                        for (size_t k = 0; k < from.size(); ++k)
                            if (Lower(s.villain).find(Lower(CreatureName(from[k]))) != std::string::npos)
                                pick = uint32(k + 1);
                        t.villain = from[std::min<size_t>(pick, from.size()) - 1];
                        if (Lower(s.villain).find(Lower(CreatureName(t.villain)).substr(0, 5)) == std::string::npos)
                            s.villain = CreatureName(t.villain) + ": " + s.villain;
                    }
                    if (t.villain)
                        CharacterDatabase.Execute("REPLACE INTO `account_personal_journey_villain` (`account`, `villain`, `at`) VALUES ({}, {}, {})",
                                                  p->GetSession()->GetAccountId(), t.villain, uint32(GameTime::GetGameTime().count()));
                    if (t.villain)
                        t.used = (t.used.empty() ? "," : t.used) + std::to_string(t.villain) + ",";
                    while (std::count(t.used.begin(), t.used.end(), ',') > 12)
                        t.used.erase(0, t.used.find(',', 1));
                    t.letter = JsonField(text, "villain_letter").substr(0, 1200);
                    t.seen = RepSnapshot(p);
                    if (t.form == P_WEAPON)
                    {
                        s.wname = Clean(JsonField(text, "weapon_name")).substr(0, 48);
                        s.wline = Clean(JsonField(text, "weapon_line")).substr(0, 160);
                        s.wpower = Clean(JsonField(text, "weapon_power")).substr(0, 60);
                        if (s.wname.size() < 3)
                            s.wname = "The Sleeper";
                        s.weapon = SagaWeapon::Forge() ? SagaWeapon::Forge()(p, s.wname, s.wline, "", 1, 0) : 0;
                        if (s.weapon)
                            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r |cffffffff" + s.wname + "|r has found its way to you. It does not look like much.");
                    }
                }
                std::string ally = JsonField(text, "ally"), loose = JsonField(text, "loose_end");
                if (!ally.empty())
                    s.cast = Tail(s.cast + (s.cast.empty() ? "" : "; ") + ally + " (saga \"" + s.title + "\")", 600);
                if (!loose.empty())
                    s.threads = Tail(s.threads + (s.threads.empty() ? "" : "; ") + loose + " (left open by \"" + s.title + "\")", 600);
                s.situation = s.acts.empty() ? "" : s.acts.front().start;
                Herald(p, "A new saga begins: " + s.title);
                CoaChatBridge::Happened(p, "A new chapter of your life began: " + s.title + ". " + s.thread);
            }
            if (s.situation.empty() && !s.acts.empty() && !s.written)
                s.situation = s.acts.front().start;   // the next act was not planned yet when the last one ended
            LOG_INFO("module", "Personal Journey: {} new act(s) for {}'s saga \"{}\".", got, p->GetName(), s.title);
            {
                std::string plan = s.title + ": " + s.thread + "\nVillain: " + s.villain + "\nStakes: " + s.stakes + "\nSituation: " + s.situation;
                for (size_t i = s.acts.size() - got; i < s.acts.size(); ++i)
                    plan += "\nAct: " + s.acts[i].title + " - " + s.acts[i].goal + " (foe " + s.acts[i].foe + ", in " + s.acts[i].where +
                            ")\n  Steps: " + s.acts[i].steps + "\n  Starts: " + s.acts[i].start;
                PersonalJourney_TextLog(p, "saga plan", plan);
            }
            SaveSaga(d.guid, s);
        }
        time_t now = GameTime::GetGameTime().count();
        for (auto& [guid, s] : g_sagas)
            if (!s.question.empty() && now >= s.remindAt)
                if (Player* p = ObjectAccessor::FindPlayerByLowGUID(guid))
                    Present(p, s);
    }

    // One thing at a time (Chris, 2 Jan 2027: a choice came up over a task not taken yet): while a choice is being written or
    // waits for the hero, nobody offers the next task. News inside an act does not hold the story up for long, should the
    // model be slow.
    bool ChoiceOpen(ObjectGuid::LowType guid)
    {
        auto it = g_sagas.find(guid);
        if (!g_sc.on || it == g_sagas.end())
            return false;
        Saga const& s = it->second;
        return !s.question.empty() || (s.deciding && !(s.mid && GameTime::GetGameTime().count() - s.askedAt > 75));
    }

    // May a task be written now, and which part of the act is it (1 main, 2 local, 3 climax)? 0: not yet.
    uint8 SagaRole(Player* p)
    {
        if (!g_sc.on)
            return 1;
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (!s.question.empty() || s.deciding)
            return 0;   // the hero has a choice to make first
        if (s.acts.empty())
        {
            PlanSaga(p, s);
            return 0;
        }
        if (s.acts.size() < 2)
            PlanSaga(p, s);   // more acts, in the background
        if (!s.climaxTitle.empty())
            return 0;   // the climax is out; the act waits for it
        if (!s.actLen)   // no fixed pattern: each act is a little longer or shorter
            s.actLen = s.plot.form == P_ROAD ? 3u : std::max<uint32>(3, g_sc.actTasks - 1 + Rand(0, 2));   // on the road nobody stays long
        if (!s.written)
            return 1;   // an act begins with its own trail, a long road with the one who sends the hero
        uint32 n = s.written, left = s.actLen > n ? s.actLen - n : 0;
        uint32 const need = s.actLen >= 4 ? 2 : 1;   // stations walked before the climax: with one alone it came out of nowhere
        if (left <= 1)
            return s.mains >= need ? 3 : 1;
        if (s.mains < need && left <= 1 + need - s.mains)
            return 1;
        return Rand(1, 100) <= 70 ? 1 : 2;   // the saga carries most of it; everyday needs come between and as favours
    }

    std::string SagaSection(Player* p, uint8 role)
    {
        if (!g_sc.on || !role)
            return "";
        Saga const& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.acts.empty())
            return "";
        Act const& a = s.acts.front();
        std::ostringstream o;
        if (role != 3)
            o << "The task's title is its own: never the act's name, nor one of an earlier task.\n";
        o << "The hero's saga: \"" << s.title << "\". " << s.thread << "\n";
        Plot const& t = s.plot;
        if (!s.villain.empty())
            o << "Behind it: " << s.villain << " At stake: " << s.stakes << "\n";
        if (t.veiled && s.actNo < SagaLen(s))
            o << "The hero does NOT know who stands behind it, and the giver does not either: never say that name; a hint, a description, a wrong guess at most.\n";
        if (t.form == P_PEOPLE && t.side)
            o << "The hero stands " << (t.side > 0 ? "WITH " : "AGAINST ") << FactionName(t.faction) << " in this.\n";
        if (t.form == P_WEAPON)
            o << "The hero bears " << s.wname << ", the weapon this saga is about.\n";
        if (t.form == P_ROAD)
            o << "The hero carries a sealed word from " << CreatureName(t.from) << " to " << CreatureName(t.to) << "; few should know of it.\n";
        if (!t.deeds.empty())
            o << "WHAT THE HERO HAS REALLY DONE (speak of nothing else as done by them - no thing recovered, no place cleared that is not here):\n" << DeedLines(t, 6);
        o << "How far the hero's name has spread: " << FameLine(p) << " The giver speaks to the hero as such a one.\n";
        if (!s.past.empty())
            o << "Before: " << Tail(s.past, 500) << "\n";
        if (!s.decisions.empty())
            o << "The hero chose: " << Tail(s.decisions, 300) << "\n(The hero heard what led to those choices already: never"
                 " tell it again, go on from what came of them.)\n";
        if (!s.cast.empty())
            o << "People of the hero's tale (one may be the giver's friend, or be spoken of): " << Tail(s.cast, 300) << "\n";
        o << "Now act " << s.actNo << " of " << SagaLen(s) << ": \"" << a.title << "\" - " << a.goal << " (foe: " << a.foe
          << "; where: " << a.where << ").\n";
        // No stations from the plan here: they were full of captives to question, totems to burn and wounded scouts, and the
        // texts told of them while the realm wanted something else (Chris, 2 Jan 2027). What really can be done is in the
        // list of targets; the act's goal, how things stand and the hero's deeds make the tale of it.
        if (!s.situation.empty())
            o << "How things stand now, after what the hero has done so far: " << Tail(s.situation, 600) << "\n";
        o << "The act's foe and place are the story's background. The task's own targets are only those in the list below:"
             " never ask the hero to fight or find the act's foe unless it is in that list; let the listed targets serve the"
             " act's trouble, be stirred up or driven by it.\n"
             "The task grows out of how things stand now: the giver says what the hero's last deed changed and why this is"
             " needed next. Never thank the hero for one thing and then ask for an unrelated one.\n";
        if (role == 3 && s.actNo >= SagaLen(s))
            o << "This task is the END OF THE WHOLE SAGA" << (t.form == P_ROAD ? ": the audience the long road led to. " + CreatureName(t.to) + " receives the word; the DONE"
                 " lines are theirs, and the answer hangs on what the hero did on the way. Make it solemn.\n"
                 : ": the hero goes to meet " + CreatureName(t.villain) + " themselves. Name them, say what it was all for, what the hero risks and that they should"
                   " not go alone if it is more than one can do. The DONE lines close the saga.\n");
        else if (role == 3)
            o << "This task is the act's climax, its last task: the decisive blow against the act's trouble here, through"
                 " the targets below, the end of this act. It is a fight to the death with those named below: TEXT and OBJECTIVE name"
                 " them and send the hero to fight them, never to speak with, question or find someone else. Make it feel like that.\n";
        else if (role == 2)
            o << "This task is an everyday need of this place, but one that comes of how things stand now (what the trouble has"
                 " cost, broken or made short): not a step of the act, yet part of the same story.\n";
        else
            o << "This task carries the act a step towards its goal, by what can be done with the targets below and by nothing else: no captive, totem,"
                 " ritual, cache, caravan or camp that the list does not name.\n";
        return o.str();
    }

    // a task was handed out: count it in the act
    void SagaWritten(Player* p, uint8 role, std::string const& title, std::string const& aftermath, std::string const& honor)
    {
        if (!g_sc.on || !role)
            return;
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (!aftermath.empty())
            s.aftermath[title] = aftermath.substr(0, 300);
        if (role == 3 && !honor.empty())
            s.honor[title] = honor.substr(0, 60);
        if (!s.written && !s.acts.empty())
            Herald(p, "Act " + std::to_string(s.actNo) + ": " + s.acts.front().title);
        ++s.written;
        s.chose = false;
        if (role == 1)
            ++s.mains;
        if (role == 3)
            s.climaxTitle = title;
        SaveSaga(p->GetGUID().GetCounter(), s);
    }

    // a task was handed in: the climax ends the act (and maybe the saga); a choice follows
    void SagaDoneTask(Player* p, std::string const& title, std::string const& objective, std::string const& teller)
    {
        if (!g_sc.on)
            return;
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.acts.empty())
            return;
        // what the deed changed is how things stand now: the next task grows from it
        if (auto af = s.aftermath.find(title); af != s.aftermath.end())
        {
            s.situation = Tail(s.situation + (s.situation.empty() ? "" : " ") + af->second, 700);
            PersonalJourney_TextLog(p, "what came of \"" + title + "\"", af->second);
            s.aftermath.erase(af);
            SaveSaga(p->GetGUID().GetCounter(), s);
        }
        if (s.climaxTitle.empty() || title != s.climaxTitle)
        {
            // inside an act a choice comes now and then, where the deed gives rise to one; the model may decline
            // never in a saga's first act, where the hero is still finding out what it is about
            if (g_sc.decisions && g_sc.midChance && s.actNo > 1 && !s.midAsked && s.question.empty() && !s.deciding &&
                Rand(1, 100) <= g_sc.midChance)
            {
                s.midAsked = true;
                AskChoice(p, s, s.acts.front(), title + ": " + objective, true, teller);
            }
            return;
        }
        if (auto h = s.honor.find(title); h != s.honor.end())
        {
            GiveTitle(p, h->second, teller.empty() ? std::string("The folk here") : teller);
            s.honor.erase(h);
        }
        Act done = s.acts.front();
        if (!done.mood.empty())
            ClearSky(done.zone);   // the curse is broken with the act
        s.acts.erase(s.acts.begin());
        if (s.plot.form == P_OLD)
        {
            s.acts.clear();
            s.actNo = SagaLen(s);
        }
        s.situation = s.acts.empty() ? "" : s.acts.front().start;   // the next act begins where things stand there
        s.past += "\nAct " + std::to_string(s.actNo) + ", \"" + done.title + "\": " + done.goal + " - " + objective + " (done)";
        CoaChatBridge::Happened(p, "An act of your saga ended: " + done.title + ".");
        CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " ended the trouble of \"" + done.title + "\": " + done.goal, 6);
        ++s.actNo;
        s.written = 0;
        s.actLen = 0;
        s.mains = 0;
        s.midAsked = false;
        s.climaxTitle.clear();
        Plot& t = s.plot;
        uint32 const n = SagaLen(s);
        bool const ended = s.actNo > n;
        if (t.form == P_WEAPON && s.weapon && SagaWeapon::Forge())
        {
            uint32 const quality = ended ? 4u : std::min<uint32>(3, 1 + (3 * (s.actNo - 1) + n / 2) / n);
            if (uint32 now = SagaWeapon::Forge()(p, s.wname, s.wline, ended || quality >= 3 ? s.wpower : "", quality, s.weapon))
            {
                s.weapon = now;
                Herald(p, s.wname + (ended ? " is awake at last" : " stirs in your hand"));
                PersonalJourney_TextLog(p, "weapon", s.wname + " (" + std::to_string(now) + ", quality " + std::to_string(quality) + ")");
            }
        }
        if (ended)
        {
            Herald(p, "The saga " + s.title + " has come to its end.");
            CoaChatBridge::Happened(p, "Your saga \"" + s.title + "\" came to its end.");
            CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " brought the saga of \"" + s.title + "\" to its end: " + s.thread, 8);
            s.acts.clear();
            t.helped = false;
            // a people's saga ends with their mind made up; a road well travelled is remembered at both its ends
            auto weigh = [p](uint32 faction, int32 delta)
            {
                if (FactionEntry const* f = sFactionStore.LookupEntry(faction))
                    p->GetReputationMgr().ModifyReputation(f, float(delta));
            };
            if (t.form == P_PEOPLE)
                weigh(t.faction, t.side < 0 ? -3000 : 3000);
            else if (t.form == P_LEADER)
                weigh(t.faction, -3000);
            else if (t.form == P_ROAD)
                for (People const& e : g_peoples)
                    if (e.leader == t.from || e.leader == t.to)
                        weigh(e.faction, 2000);
        }
        // half way the villain crosses the hero's path, in writing
        if (!ended && !t.met && !t.letter.empty() && t.villain && s.actNo >= n / 2 + 1)
        {
            t.met = true;
            t.veiled = false;
            PostLetter(p, t.villain, t.form == P_LEADER ? "To an enemy" : "To " + std::string(p->GetName()), t.letter, 120);
        }
        // and when enough of his own have fallen, the trouble reaches the whole land
        if (!ended && !t.arced && t.form != P_ROAD && s.actNo > n / 2 && t.slain >= 8 && ArcMayBegin(p, t.villain))
            t.arced = true;
        bool const turn = t.form == P_PEOPLE && !t.turned && !ended && s.actNo > n / 2;
        if (turn)
            t.turned = true;
        if (g_sc.decisions || turn)
            AskChoice(p, s, done, objective, false, teller, turn ? 1 : ended && t.villain && t.form != P_ROAD ? 2 : 0);
        else
            PlanSaga(p, s);
        SaveSaga(p->GetGUID().GetCounter(), s);
    }

    // A choice is made, one of the two ways or the hero's own: standing, memory, and what comes of it.
    bool SagaSettle(Player* p, Saga& s, std::string const& chose, std::string const& other, std::string const& favour, std::string const& spurned,
                    std::string const& follows, uint32 way)
    {
        Plot& t = s.plot;
        s.decisions += "\n" + AskOf(s.question).substr(0, 160) + " - chose: " + chose + " (not: " + other + ")";
        int32 const w = ChoiceWeight(t);
        bool const turning = t.weight != 0;
        uint32 up = FactionNamed(favour), down = FactionNamed(spurned);
        if (turning)
        {
            t.side = way == 2 ? -1 : 1;
            up = t.side > 0 ? t.faction : 0;
            down = t.side < 0 ? t.faction : 0;
        }
        if (up && w)
            p->GetReputationMgr().ModifyReputation(sFactionStore.LookupEntry(up), float(w));
        if (down && w && down != up)
        {
            FactionEntry const* f = sFactionStore.LookupEntry(down);
            if (int32 const loss = LossOf(p, f, w, turning))
                p->GetReputationMgr().ModifyReputation(f, -float(loss), !turning);   // an everyday choice is theirs alone to resent, not their allies'
        }
        CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " chose to " + Lower(chose) + " rather than " + Lower(other) + ".", turning ? 8 : 6);
        CoaChatBridge::Happened(p, "You made a choice: " + chose + ", not " + Lower(other) + ".");
        t.weight = 0;
        s.question.clear();
        s.optA.clear();
        s.optB.clear();
        Whisper(p, "PJ\tDECIDED");
        Follow(p, Lower(follows), down ? down : t.faction, chose);   // before a new saga begins: it is this one's foes that come
        PlanSaga(p, s);
        SaveSaga(p->GetGUID().GetCounter(), s);
        // the task written ahead knows nothing of the choice: a new one grows out of it
        s.chose = true;
        if (auto j = g_players.find(p->GetGUID().GetCounter()); j != g_players.end() && j->second.state == S_NONE)
        {
            j->second.prep.reset();
            j->second.prepReady = false;
            j->second.takePrepAt = 0;
            j->second.nextTry = GameTime::GetGameTime().count() + 1;
        }
        return true;
    }

    bool SagaChoose(Player* p, uint32 which)
    {
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.question.empty() || s.deciding || (which != 1 && which != 2))
            return false;
        bool const a = which == 1;
        std::string const chose = a ? s.optA : s.optB, other = a ? s.optB : s.optA, favour = a ? s.factionA : s.factionB,
                          spurned = a ? s.factionB : s.factionA, follows = a ? s.plot.consA : s.plot.consB;
        return SagaSettle(p, s, chose, other, favour, spurned, follows, which);
    }

    bool SagaOn() { return g_sc.on; }

    // a task given up or lapsed: if it was the act's climax, the act needs another
    void SagaUnwritten(ObjectGuid::LowType owner, std::string const& title)
    {
        auto it = g_sagas.find(owner);
        if (it == g_sagas.end() || title.empty() || it->second.climaxTitle != title)
            return;
        it->second.climaxTitle.clear();
        it->second.written = it->second.written ? it->second.written - 1 : 0;
        SaveSaga(owner, it->second);
    }

#include "PersonalStage.inc"
#include "PersonalEvents.inc"
#include "PersonalWorld.inc"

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
        std::string recent;
        for (uint32 r : jp.recent)
            recent += (recent.empty() ? "" : ",") + std::to_string(r);
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey` (`guid`, `enabled`, `state`, `type`, `shell`, "
                                  "`giver`, `ender`, `target`, `count`, `zone`, `title`, `text`, `objective`, `progress`, `done`, `story`, `rewards`, `finished`, `tx`, `ty`, `tz`, `target2`, `count2`, `target3`, `count3`, `arc_giver`, `arc_step`, `arc_len`, `recent`) "
                                  "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}', '{}', '{}', '{}', '{}', '{}', '{}', {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}')",
                                  guid, jp.enabled ? 1 : 0, state, q.type, state == S_ACTIVE ? q.shell : 0, q.giver, q.ender,
                                  q.target, q.count, q.zone, Esc(q.title), Esc(q.text), Esc(q.objective), Esc(q.progress),
                                  Esc(q.done), Esc(story), rewards, jp.finished, q.tx, q.ty, q.tz, q.target2, q.count2,
                                  q.target3, q.count3, jp.arcGiver, jp.arcStep, jp.arcLen, recent);
    }

    void LoadSides(Player* p, JPlayer& jp);

    // A word to carry to someone who lies dead, from before such people were left out: the one who sent it hears it instead.
    void RescueTalk(JQuest& q)
    {
        if (q.type != J_TALK || !g_lifelessKind.count(q.ender) || g_lifelessKind.count(q.giver))
            return;
        CreatureTemplate const* dead = sObjectMgr->GetCreatureTemplate(q.ender);
        CreatureTemplate const* giver = sObjectMgr->GetCreatureTemplate(q.giver);
        if (!dead || !giver)
            return;
        q.objective = dead->Name + " is dead. Return to " + giver->Name + " with the news.";
        q.progress = "You are back? Did you find " + dead->Name + "?";
        q.done = "Dead, then. I feared as much. Thank you for bringing me the truth.";
        q.ender = q.target = q.giver;
        q.endAt = Origin();
        const_cast<CreatureTemplate*>(giver)->npcflag |= UNIT_NPC_FLAG_QUESTGIVER;
    }

    void Load(Player* p)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        JPlayer& jp = g_players[guid];
        jp = JPlayer();
        LoadSaga(guid);
        LoadRenown(guid);
        QueryResult r = CharacterDatabase.Query("SELECT `enabled`, `state`, `type`, `shell`, `giver`, `ender`, `target`, `count`, "
                                                "`zone`, `title`, `text`, `objective`, `progress`, `done`, `story`, `rewards`, `finished`, `tx`, `ty`, `tz`, `target2`, `count2`, `target3`, `count3`, `arc_giver`, `arc_step`, `arc_len`, `recent` "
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
        q.target2 = f[20].Get<uint32>(); q.count2 = f[21].Get<uint32>(); q.target3 = f[22].Get<uint32>(); q.count3 = f[23].Get<uint32>();
        jp.arcGiver = f[24].Get<uint32>(); jp.arcStep = f[25].Get<uint32>(); jp.arcLen = f[26].Get<uint32>();
        {
            std::stringstream list(f[27].Get<std::string>());
            for (std::string v; std::getline(list, v, ',');)
                if (uint32 id = uint32(std::atoi(v.c_str())))
                    jp.recent.push_back(id);
        }
        std::istringstream rw(f[15].Get<std::string>());
        for (std::string r; std::getline(rw, r, ',');)
            if (uint32 id = uint32(std::strtoul(r.c_str(), nullptr, 10)); id && sObjectMgr->GetItemTemplate(id))
                q.rewards.push_back(id);
        auto owner = g_shellOwner.find(q.shell);
        bool mine = owner == g_shellOwner.end() || owner->second == guid;
        if (state == S_ACTIVE && q.shell && mine && p->GetQuestStatus(q.shell) != QUEST_STATUS_NONE)
        {
            jp.state = S_ACTIVE;
            RescueTalk(q);
            StageLoad(guid, q);
            Apply(p, q);
        }
        else
            jp.q = JQuest();
        LoadSides(p, jp);
        jp.nextTry = GameTime::GetGameTime().count() + 5;
    }

    // Do these words (small letters) send the hero to speak with someone?
    bool AsksToTalk(std::string const& words)
    {
        for (char const* ask : { "speak with", "speak to the", "talk to", "talk with", "question the", "interrogate", "seek out the wounded",
                                 "confront the wounded", "find the wounded", "meet with", "seek counsel" })
            if (words.find(ask) != std::string::npos)
                return true;
        return false;
    }

    // Do these words (small letters) name this foe: in full, or by a first name none of his band bears ("Grik'nir")?
    bool Names(std::string const& words, Choice const& c)
    {
        std::string n = Lower(c.name.substr(0, std::min(c.name.find(" <"), c.name.find(", "))));
        if (n.empty() || words.find(n) != std::string::npos)
            return true;
        std::string const first = n.substr(0, n.find(' '));
        if (first.size() < 4 || first.size() == n.size() || words.find(first) == std::string::npos)
            return false;
        return std::none_of(c.set.foes.begin(), c.set.foes.end(), [&](uint32 e)
            { return e != c.entry && Lower(CreatureName(e)).find(first) != std::string::npos; }) &&
            first != "captain" && first != "chief" && first != "lord" && first != "lady" && first != "elder" && first != "young" && first != "great";
    }

    // Is this the act's own name (kept for its climax), or that of one of the last tasks? Four in a row were called
    // "Stolen Tomes" like their act, and what came of each is kept by its title.
    bool TitleTaken(Player* p, JPlayer const& jp, std::string const& title)
    {
        std::string const want = Bare(title);
        if (g_sc.on && jp.pRole != 3 && !jp.pNoSaga)
            if (auto it = g_sagas.find(p->GetGUID().GetCounter()); it != g_sagas.end() && !it->second.acts.empty() &&
                Bare(it->second.acts.front().title) == want)
                return true;
        for (std::string const& l : jp.story)   // "title (for X in Y) ..."
            if (Bare(l.substr(0, l.find(" (for "))) == want)
                return true;
        return false;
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
        if (Creature const* who = ObjectAccessor::GetCreature(*p, jp.pGiverGuid))
        {
            q.giverKey = CoaChatBridge::NpcKey(who);
            q.giverName = CoaChatBridge::NpcName(who);
            q.gmap = uint16(who->GetMapId());
            q.gx = who->GetPositionX();
            q.gy = who->GetPositionY();
        }
        if (!jp.pNamed)
            for (std::string* line : { &q.greeting, &q.text, &q.objective, &q.progress, &q.done })
                Unnamed(*line);
        if (jp.pSide)   // a favour from a talk: beside the saga's task, on the hero's own record
        {
            auto real = g_players.find(p->GetGUID().GetCounter());
            if (real == g_players.end())
                return;
            q.side = true;
            q.offeredAt = GameTime::GetGameTime().count();
            if (jp.pAtone)
                if (FactionEntry const* f = sFactionStore.LookupEntry(jp.pAtone))
                {
                    // the deeper the grudge, the more the first steps count: some five tasks up from Unfriendly, a score from the bottom
                    q.atone = jp.pAtone;
                    q.atoneGain = uint32(std::max<int32>(600, -p->GetReputationMgr().GetReputation(f) / 6));
                }
            real->second.sides.push_back(q);
            PersonalJourney_TextLog(p, "favour from " + jp.pGiverName, q.title + "\n" + q.text + "\nObjective: " + q.objective + "\nDone: " + q.done);
            Apply(p, real->second.sides.back());
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + jp.pGiverName + (jp.pAtone ? " knows a way to mend your name with " +
                                                        FactionName(jp.pAtone) + "." : std::string(" asks a favour of you.")));
            return;
        }
        jp.q = q;
        jp.state = S_OFFERED;
        jp.offeredAt = GameTime::GetGameTime().count();
        // the offer lapses when the hero walks far from the giver (not from where he stood when the words were done)
        Creature* at = ObjectAccessor::GetCreature(*p, jp.pGiverGuid);
        jp.offerMap = p->GetMapId();
        jp.offerX = at ? at->GetPositionX() : p->GetPositionX();
        jp.offerY = at ? at->GetPositionY() : p->GetPositionY();
        jp.lastGiver = q.giver;
        Apply(p, jp.q);
        LOG_INFO("module", "Personal Journey: {} offers {} \"{}\".", jp.pGiverName, p->GetName(), q.title);
        PersonalJourney_TextLog(p, "quest from " + jp.pGiverName + (jp.pRole == 3 ? " (act climax)" : jp.pRole == 1 ? " (saga step)" :
                                   jp.pRole == 2 ? " (local errand)" : jp.pSide ? " (favour)" : ""),
                                q.title + "\n" + q.text + "\nObjective: " + q.objective + "\nDone: " + q.done);
        if (jp.pQuiet)
            return;
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + jp.pGiverName + " has something to ask of you.");
        // the giver turns to the hero and waves him over, so he is found even behind a cart or a wall
        if (Creature* c = ObjectAccessor::GetCreature(*p, jp.pGiverGuid))
            if (c->IsAlive() && !c->IsInCombat() && c->IsWithinDist(p, 80.0f))
            {
                c->SetFacingToObject(p);
                c->HandleEmoteCommand(EMOTE_ONESHOT_WAVE);
                // the model's own call; a few plain ones when it gave none
                static char const* const plain[] = { "$N! A moment of your time, if you would.", "$N, over here!",
                    "You there, $N! I could use someone like you.", "$N! Have you a moment?", "Hold a moment, $N. I need a hand." };
                static char const* const stranger[] = { "You there! A moment of your time, if you would.", "Over here, friend!",
                    "Traveller! I could use someone like you.", "You! Have you a moment?", "Hold a moment, stranger. I need a hand." };
                std::string line = q.greeting.size() >= 6 && q.greeting.size() <= 160 ? q.greeting
                                 : jp.pNamed ? plain[Rand(0, 4)] : stranger[Rand(0, 4)];
                // called by the name of the one the task is about ("Tarek Blackstone!"): a plain call instead
                for (Choice const& ch : jp.pChoices)
                {
                    std::string who = Lower(ch.name.substr(0, ch.name.find(' ')));
                    if (who.size() >= 3 && Lower(line).find(who) != std::string::npos)
                    {
                        line = jp.pNamed ? plain[Rand(0, 4)] : stranger[Rand(0, 4)];
                        break;
                    }
                }
                for (size_t at; (at = line.find("$N")) != std::string::npos;)
                    line.replace(at, 2, p->GetName());
                for (size_t at; (at = line.find("$n")) != std::string::npos;)
                    line.replace(at, 2, p->GetName());
                c->Say(line, LANG_UNIVERSAL, p);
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
        // Gemma at times thinks aloud before the answer: the object is the one around the last "title"
        std::string obj = text;
        if (size_t t = text.rfind("\"title\""); t != std::string::npos)
            if (size_t b = text.rfind('{', t); b != std::string::npos)
                obj = text.substr(b);
        bool json = ok && obj.find('{') != std::string::npos &&
                    (!JsonField(obj, "text").empty() || !JsonField(obj, "title").empty());
        if (json)
        {
            std::string const& text = obj;
            pick = uint32(std::atoi(JsonField(text, "pick").c_str()));
            q.greeting = Clean(JsonField(text, "greeting"));
            q.title = Clean(JsonField(text, "title"));
            q.text = Clean(JsonField(text, "text"));
            q.objective = Clean(JsonField(text, "objective"));
            q.progress = Clean(JsonField(text, "progress"));
            q.done = Clean(JsonField(text, "done"));
        }
        else if (ok)
        {
            pick = uint32(std::atoi(Line(text, "PICK").c_str()));
            q.title = Line(text, "TITLE");
            q.text = Line(text, "TEXT");
            q.objective = Line(text, "OBJECTIVE");
            q.progress = Line(text, "PROGRESS");
            q.done = Line(text, "DONE");
            if (q.text.empty())
            {
                // small local models drop the TEXT key and just tell the story: take the lines without a key
                std::istringstream in(text);
                std::string loose;
                for (std::string line; std::getline(in, line);)
                {
                    std::string l = Lower(line);
                    size_t colon = l.find(':');
                    bool keyed = colon != std::string::npos && colon < 12 && l.find(' ') > colon;
                    if (!keyed && line.find_first_not_of(" \r\t") != std::string::npos)
                        loose += (loose.empty() ? "" : " ") + line;
                }
                q.text = Clean(loose);
            }
        }
        if (Lower(q.title + q.text).find("old mill") != std::string::npos)   // the prompt's example, copied
            q.title = q.text = q.objective = q.progress = q.done = "";
        // a speaker's label ("Merrick: ..." or "Merrick, ...") at the front is the model writing a script, not a line
        auto unlabel = [&](std::string& line, std::string const& who)
        {
            std::string first = who.substr(0, who.find(' '));
            for (std::string const& n : { who, first })
            {
                if (n.empty() || Lower(line).rfind(Lower(n), 0) != 0 || line.size() <= n.size() ||
                    (line[n.size()] != ':' && line[n.size()] != ','))
                    continue;   // only a label: "Merrick needs help" is a sentence about him
                size_t at = n.size();
                while (at < line.size() && (line[at] == ':' || line[at] == ',' || line[at] == ' ' || line[at] == '-'))
                    ++at;
                if (at > n.size() && at < line.size())
                {
                    line = line.substr(at);
                    line[0] = char(std::toupper(uint8(line[0])));
                }
                break;
            }
        };
        unlabel(q.text, jp.pGiverName);
        unlabel(q.progress, jp.pGiverName);
        unlabel(q.done, jp.pGiverName);
        if (jp.q.type == J_TALK && !jp.pChoices.empty())
            for (Choice const& ch : jp.pChoices)
                unlabel(q.done, ch.name.substr(0, ch.name.find(" <")));
        bool whole = q.text.size() >= 60 && !q.done.empty() && !q.objective.empty();
        if (whole)
        {
            // the giver speaks as himself: his own name in his lines means the model wrote them as someone else
            // a rank or a kind first ("Cleric Stonelight", "Coldridge Mountaineer") is a word the story may well use
            std::string self = Lower(jp.pGiverName.substr(0, jp.pGiverName.find(' ')));
            static std::set<std::string> const ranks = { "cleric", "captain", "brother", "sister", "father", "mother",
                "sergeant", "lieutenant", "commander", "guard", "apprentice", "master", "high", "elder", "old", "young", "lord",
                "lady", "king", "queen", "priest", "priestess", "magistrate", "marshal", "deputy", "warden", "keeper", "coldridge",
                "ironforge", "stormwind", "general", "scout", "mountaineer", "innkeeper", "foreman", "grand", "great", "chief" };
            if (ranks.count(self) && jp.pGiverName.find(' ') != std::string::npos)
                self = Lower(jp.pGiverName.substr(jp.pGiverName.rfind(' ') + 1));
            std::string low = Lower(q.text + " " + q.progress + (jp.q.type == J_TALK ? "" : " " + q.done));
            for (size_t at = low.find(self); self.size() > 2 && at != std::string::npos; at = low.find(self, at + 1))
                if ((at == 0 || !std::isalpha(uint8(low[at - 1]))) &&
                    (at + self.size() == low.size() || !std::isalpha(uint8(low[at + self.size()]))))
                {
                    whole = false;
                    break;
                }
        }
        if (whole && jp.q.type != J_PVP)
        {
            // the story must be about the targets offered: a mixed hunt names all of them, any other task at least one
            std::string body = Lower(q.title + " " + q.text + " " + q.objective);
            // a target counts as named when one of its longer words is there ("the fanatics" for Radiant Fanatic)
            uint32 named = 0;
            for (Choice const& ch : jp.pChoices)
            {
                std::string n = Lower(ch.name.substr(0, ch.name.find(" <")));
                n = n.substr(0, n.find(", "));
                std::istringstream words(n);
                for (std::string w; words >> w;)
                {
                    while (!w.empty() && !std::isalpha(uint8(w.back())))
                        w.pop_back();
                    // short words whole ("boar"), longer ones without their ending ("fanatics")
                    // and the parts any beast gives: "meat" must not let a story of wolf meat pass for boar meat
                    static std::set<std::string> const parts = { "meat", "flesh", "hide", "pelt", "skin", "fang", "claw",
                        "tooth", "teeth", "scale", "wing", "blood", "feather", "horn", "bone", "tail", "heart", "essence",
                        "dust", "shard", "fragment", "piece", "chunk", "bundle", "sample", "egg", "leather", "scrap", "stringy",
                        "tough", "tender", "chunky", "thick", "ruined", "broken", "lean" };
                    if (w.size() < 4 || w == "young" || w == "small" || w == "large" || w == "elder" || parts.count(w))
                        continue;
                    if (body.find(w.size() >= 5 ? w.substr(0, w.size() - 1) : w) != std::string::npos)
                    {
                        ++named;
                        break;
                    }
                }
            }
            whole = jp.pMixed ? named >= std::min<size_t>(2, jp.pChoices.size()) : named >= 1;
        }
        // one foe to bring down: the words must name him and nobody else will do. "Speak with the wounded scout" was the
        // errand once, while the realm wanted a troll dead.
        if (whole && (jp.q.type == J_BOUNTY || jp.q.type == J_DUNGEON))
        {
            std::string const body = Lower(q.text + " " + q.objective);
            whole = std::any_of(jp.pChoices.begin(), jp.pChoices.end(), [&](Choice const& ch) { return Names(body, ch); });
            if (!whole)
                LOG_INFO("module", "Personal Journey: the quest \"{}\" for {} did not name its foe ({}): written anew.", q.title,
                         p->GetName(), jp.pChoices.empty() ? "-" : jp.pChoices.front().name);
        }
        // only a word to carry ends in a talk: a hunt, a gathering or a look at a place must not ask for one
        if (whole && jp.q.type != J_TALK && (AsksToTalk(Lower(q.text + " " + q.objective)) ||
            (AboutNobody(Lower(q.objective)) && std::none_of(jp.pChoices.begin(), jp.pChoices.end(), [](Choice const& ch) { return AboutNobody(Lower(ch.name)); }))))
        {
            LOG_INFO("module", "Personal Journey: the quest \"{}\" for {} asked for a talk where there is none: written anew.", q.title, p->GetName());
            whole = false;
        }
        // a model can lose the thread: words of another language, a phrase over and over, a text cut off mid-word
        if (whole && (Garbled(q.text) || Garbled(q.objective) || Garbled(q.done)))
        {
            LOG_INFO("module", "Personal Journey: a garbled quest text for {} was thrown away.", p->GetName());
            whole = false;
        }
        if (!whole && !jp.pRetried && !jp.pPrompt.empty())
        {
            // one more try before the plain wording: a half-written quest reads worse than either
            jp.pRetried = true;
            uint32 gen = ++jp.genId;
            ObjectGuid::LowType guid = p->GetGUID().GetCounter();
            std::string again = jp.pPrompt + "Your last answer could not be used. Reply with the JSON object only, every"
                                             " field filled - and tell of the creatures,"
                                             " people or places listed above by their names, no others; each speaker says I, never their own name.\n";
            if (jp.q.type != J_TALK)
                again += " Nobody is to be spoken with or questioned in this task: say in TEXT and OBJECTIVE what is to be done to the targets listed.\n";
            // the realm's next model first: the one that just wrote garbage would likely do it again
            if (CoaChatBridge::GenerateJsonElsewhere(again, g_cfg.maxTokens, QuestSchema, [guid, gen](bool ok2, std::string const& t2)
                {
                    std::lock_guard<std::mutex> lock(g_doneLock);
                    g_done.push_back({ guid, gen, ok2, t2 });
                }))
                return;
        }
        if (!whole && !g_cfg.plainWording)
        {
            // no stock quest: the giver offers nothing until the model has written a real one
            // an answer that did not fit is tried again soon; only a silent service gets a growing wait
            uint32 wait = ok ? 10 : std::min<uint32>(300, 30u << std::min<uint32>(jp.failStreak, 4));
            if (!ok)
                ++jp.failStreak;
            std::string seen = text.find_first_not_of(" \r\n\t") == std::string::npos ? raw : text;
            if (seen.size() > 500)   // its start and its end: thinking aloud comes first, the answer last
                seen = seen.substr(0, 200) + " [...] " + seen.substr(seen.size() - 300);
            std::replace(seen.begin(), seen.end(), '\n', '|');
            LOG_INFO("module", "Personal Journey: no usable quest for {} ({}: title '{}', {} chars of text, done {}); trying again"
                     " in {} s. Answer: {}", p->GetName(), ok ? "the answer did not fit" : "no answer", q.title, q.text.size(),
                     q.done.empty() ? "missing" : "ok", wait, ok ? seen : "-");
            jp.state = S_NONE;
            jp.pRetried = false;
            jp.forceGiver = jp.pGiverGuid;
            jp.nextTry = GameTime::GetGameTime().count() + wait;
            return;
        }
        if (whole)
            jp.failStreak = 0;
        if (!whole)   // all from the plain wording, so the story hangs together
        {
            std::string seen = (text.find_first_not_of(" \r\n\t") == std::string::npos ? raw : text).substr(0, 400);
            std::replace(seen.begin(), seen.end(), '\n', '|');
            LOG_INFO("module", "Personal Journey: plain wording for {} ({}): title '{}', {} chars of text, done {}; answer: {}",
                     p->GetName(), ok ? "the answer did not fit" : "no answer", q.title, q.text.size(), q.done.empty() ? "missing" : "ok",
                     ok ? seen : "-");
            q.title = q.text = q.objective = q.progress = q.done = "";
        }
        // the choice the words are about wins over the number: models miscount, and a story about troggs must not
        // ask for guards
        {
            std::string body = Lower(q.title + " " + q.text + " " + q.objective);
            uint32 named = 0, hits = 0;
            for (uint32 i = 0; i < jp.pChoices.size(); ++i)
            {
                std::string n = Lower(jp.pChoices[i].name.substr(0, jp.pChoices[i].name.find(" <")));
                n = n.substr(0, n.find(", "));
                if (n.size() > 3 && (body.find(n) != std::string::npos || body.find(n.substr(0, n.size() - 1)) != std::string::npos))
                {
                    named = i + 1;
                    ++hits;
                }
            }
            if (jp.pMixed)
                pick = 1;
            else if (hits == 1)
                pick = named;
            else if (hits > 1 && pick >= 1 && pick <= jp.pChoices.size())
            {
                std::string n = Lower(jp.pChoices[pick - 1].name);
                if (body.find(n.substr(0, std::min<size_t>(n.size(), 6))) == std::string::npos)
                    pick = named;   // the number points at one the words never mention
            }
        }
        if (pick < 1 || pick > jp.pChoices.size())
            pick = 1;
        Choice const& c = jp.pChoices[pick - 1];
        if (jp.q.type == J_TALK && !q.done.empty())
        {
            // the receiver speaks the DONE line: naming himself ("I'll send for Bromos") means it was written as the giver
            std::string self = Lower(c.name.substr(0, c.name.find(' ')));
            std::string low = Lower(q.done);
            for (size_t at = low.find(self); !self.empty() && at != std::string::npos; at = low.find(self, at + 1))
                if ((at == 0 || !std::isalpha(uint8(low[at - 1]))) &&
                    (at + self.size() == low.size() || !std::isalpha(uint8(low[at + self.size()]))))
                {
                    q.done = "Word from " + jp.pGiverName + "? Thank you for bringing it all this way, $N. I will see to it.";
                    break;
                }
        }
        bool storyEnds = false;
        if (jp.arcLen == 1 && ok)
        {
            std::string low = Lower(text);
            size_t at = low.rfind("story:");   // read raw: "on" and "end" are too short for Line()'s checks
            bool saysEnd = json ? Lower(JsonField(text, "story")) == "end"
                                : at != std::string::npos && low.substr(at + 6, 12).find("end") != std::string::npos;
            storyEnds = (jp.arcStep > 0 && saysEnd) || jp.arcStep >= 99;
        }
        if (storyEnds)
            jp.arcLen = 2;   // the last chapter is out
        jp.recent.push_back(c.entry);
        if (c.source)   // gathering from a creature is fighting it: not hunted next, nor the other way round
            jp.recent.push_back(c.source);
        for (uint32 f : c.set.foes)
            if (f != c.entry)
                jp.recent.push_back(f);
        if (jp.pMixed)
            for (size_t i = 1; i < jp.pChoices.size(); ++i)
                jp.recent.push_back(jp.pChoices[i].entry);
        while (jp.recent.size() > 40)   // people, creatures, things, places: not soon again, not after a restart either
            jp.recent.pop_front();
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
        else if (q.type == J_KILL && jp.pMixed)
        {
            q.ender = jp.pGiver;
            q.target = jp.pChoices[0].entry;
            q.count = Rand(3, 5);
            q.target2 = jp.pChoices[1].entry;
            q.count2 = Rand(3, 5);
            if (jp.pChoices.size() > 2)
            {
                q.target3 = jp.pChoices[2].entry;
                q.count3 = Rand(2, 4);
            }
        }
        else
        {
            q.ender = jp.pGiver;
            q.target = c.entry;
            q.count = q.type == J_BOUNTY || q.type == J_DUNGEON ? 1 : q.type == J_PVP ? Rand(5, 10) : q.type == J_KILL ? Rand(5, 9) : Rand(4, 7);
            if (jp.pCraft)   // food and bandages by the stack, crafted gear one or two
            {
                ItemTemplate const* t = sObjectMgr->GetItemTemplate(c.entry);
                q.count = t && t->GetMaxStackSize() >= 5 ? Rand(5, 10) : Rand(1, 2);
            }
        }
        if (c.set.kind && (q.type == J_KILL || q.type == J_BOUNTY))
        {
            q.set = c.set;
            q.target = c.set.kind == 2 ? CreditVillain : CreditBand;
            q.count = c.set.kind == 2 ? 1 : Rand(6, 10);
            q.target2 = q.count2 = q.target3 = q.count3 = 0;
        }
        // what the quest log shows says whom to fight
        if ((q.type == J_BOUNTY || q.type == J_DUNGEON) && !q.objective.empty() && !Names(Lower(q.objective), c))
            q.objective = "Slay " + c.name.substr(0, c.name.find(" <")) + (q.type == J_BOUNTY ? " near " + c.where : std::string()) + ".";
        else if (q.type == J_KILL && !jp.pMixed && !q.objective.empty())
        {
            // a hunt may say "wolves" or "the whelps": one longer word of the name is enough
            std::string const low = Lower(q.objective);
            bool told = false;
            std::istringstream words(Lower(c.name));
            for (std::string w; words >> w;)
                told = told || (w.size() >= 4 && low.find(w.substr(0, w.size() - 1)) != std::string::npos) || (w.size() == 3 && low.find(w) != std::string::npos);
            if (!told)
                q.objective = "Slay " + c.name + " near " + c.where + ".";
        }
        // a number the words made up must not quarrel with the count the game shows
        if (q.type == J_KILL || q.type == J_COLLECT || q.type == J_PVP)
            q.objective = Recount(q.objective, jp.pMixed ? 0 : q.count);   // the story text may speak of "two days"
        q.endAt = q.type == J_TALK ? OriginAt(c.faraway ? c.map : jp.pAt.map, c.x, c.y, c.z) : jp.pAt;
        if (q.title.size() > 60)
            q.title.resize(60);
        if (!q.title.empty() && !jp.pMixed && TitleTaken(p, jp, q.title))
        {
            std::string const who = c.name.substr(0, std::min(c.name.find(" <"), c.name.find(", ")));
            std::string const where = c.where.substr(0, c.where.find(", "));
            std::vector<std::string> plain;
            switch (q.type)
            {
                case J_TALK: plain = { "Word for " + who, "A Message to " + who, who + " Must Know" }; break;
                case J_KILL:
                case J_BOUNTY: plain = { "Trouble near " + where, "No Peace at " + where, "A Stand at " + where, "The Threat to " + where, "Blades for " + where }; break;
                case J_EXPLORE: plain = { "Eyes on " + who, "What Stirs at " + who, "The Way to " + who }; break;
                case J_COLLECT: plain = { who + " Wanted", "In Need of " + who, "What We Lack" }; break;
                case J_DUNGEON: plain = { "The End of " + who }; break;
                default: break;
            }
            if (!plain.empty())   // one not had before, where there is one
            {
                size_t const from = Rand(0, uint32(plain.size()) - 1);
                for (size_t i = 0; i < plain.size(); ++i)
                    if (q.title = plain[(from + i) % plain.size()]; !TitleTaken(p, jp, q.title))
                        break;
            }
            if (q.title.size() > 60)
                q.title.resize(60);
        }
        if (jp.pMixed && q.title.empty())
        {
            std::string names = jp.pChoices[0].name + (jp.pChoices.size() > 2 ? ", " + jp.pChoices[1].name + " and " +
                                jp.pChoices[2].name : " and " + jp.pChoices[1].name);
            q.title = "Trouble on Every Side";
            q.text = "It is not one pest out there, it is all of them at once: " + names + ". Every day they come closer to"
                     " our homes, and we cannot be everywhere. Drive them back, all of them.";
            q.objective = "Slay what troubles the land: " + names + ".";
            q.progress = "Still out there, all of them? Hurry, please.";
            q.done = "All of them driven back? Then we can sleep a little easier tonight. Thank you.";
        }
        Fallback(q, q.type, jp.pGiverName, c);
        q.rewards = PickRewards(p, q.type, jp.arcLen == 2);
        if (jp.pHeirloom)
            if (uint32 h = PickHeirloom(p))
            {
                // the chapter's end: the family's heirloom first, the other choices after it
                std::vector<uint32> rest = q.rewards;
                q.rewards = { h };
                for (uint32 r : rest)
                    if (q.rewards.size() < 4)
                        q.rewards.push_back(r);
            }
        if (!jp.pNoSaga)
            SagaWritten(p, jp.pRole, q.title, Clean(JsonField(text, "aftermath")), Clean(JsonField(text, "honor")));
        Offer(p, jp, q);
    }

    // ---- what the saga's own tasks are about ----------------------------------------------------------------------
    // The kinds of creature this act is about: the villain's band, and the foe the act names; a people's soldiers where
    // the hero stands against them.
    std::vector<uint32> StoryFoes(Saga const& s)
    {
        std::vector<uint32> out;
        Plot const& t = s.plot;
        if (t.side < 0)
        {
            if (auto f = g_factionFolk.find(t.faction); f != g_factionFolk.end())
                out.assign(f->second.begin(), f->second.begin() + std::min<size_t>(4, f->second.size()));
            return out;
        }
        std::string const foe = s.acts.empty() ? "" : Lower(s.acts.front().foe);
        // the very name first: "Frostmane Troll Whelp" also holds the name "Frostmane Troll", which is somebody else
        size_t best = 0;
        if (foe.size() >= 4)
            for (auto const& [entry, n] : g_preyCount)
                if (n >= 3)
                    if (std::string const name = Lower(CreatureName(entry)); name.size() >= 4 && name.size() >= best && foe.find(name) != std::string::npos)
                    {
                        if (name.size() > best)
                            out.clear();
                        best = name.size();
                        out.push_back(entry);
                    }
        if (out.empty())
            if (Villain const* v = VillainOf(t.villain))
                out = v->band;
        return out;
    }

    bool InNature(uint32 entry)   // beasts and the like stand about anywhere; a people needs a reason to be there, which the words give
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        return t && t->type == CREATURE_TYPE_BEAST;
    }

    bool Had(JPlayer const& jp, uint32 entry) { return std::find(jp.recent.begin(), jp.recent.end(), entry) != jp.recent.end(); }

    // A band of the act's foes set out within reach, where none live; kind 0 when there is no fit ground. Not those the hero
    // has just fought: then others who follow the same villain, and nobody when all of them have had their turn (unless the
    // task cannot do without: again).
    Choice BandNearby(Player* p, Saga const& s, JPlayer const& jp, bool again = false)
    {
        Choice c;
        std::vector<uint32> foes = StoryFoes(s);
        std::vector<uint32> const all = foes;
        auto had = [&](uint32 e) { return Had(jp, e); };
        foes.erase(std::remove_if(foes.begin(), foes.end(), had), foes.end());
        if (foes.empty() && s.plot.side >= 0)
            if (Villain const* v = VillainOf(s.plot.villain))
            {
                foes = v->band;
                foes.erase(std::remove_if(foes.begin(), foes.end(), had), foes.end());
            }
        if (foes.empty() && again)
            foes = all;
        if (foes.empty())
            return c;
        Prey const* at = CampSpot(p, 180.0f, 900.0f);
        if (!at)
            at = CampSpot(p, 180.0f, 2600.0f);
        if (!at)
            return c;
        c.entry = foes.front();
        c.name = CreatureName(c.entry);
        c.where = PlaceOf(at->map, at->x, at->y, at->z);
        c.set.kind = 1;
        c.set.map = at->map; c.set.x = at->x; c.set.y = at->y; c.set.z = at->z;
        // one kind of foe, the one the task names: the hero must know whom to fight
        for (uint32 e : foes)
            if (CreatureName(e) == c.name && c.set.foes.size() < 3)
                c.set.foes.push_back(e);
        c.set.name = c.name;
        return c;
    }

    // One foe to end an act with: a lieutenant of the villain, the villain himself at the end of it all.
    Choice VillainNearby(Player* p, Saga const& s, bool last)
    {
        Choice c;
        Plot const& t = s.plot;
        std::vector<uint32> foes = StoryFoes(s);
        if (foes.empty())
            if (Villain const* v = VillainOf(t.villain))
                foes = v->band;
        uint32 boss = last ? t.villain : 0;
        bool flees = false;
        uint32 const n = SagaLen(s);
        if (!boss && !foes.empty())
        {
            // someone with a name among them; now and then the villain himself, who gets away
            if (t.villain && t.side >= 0 && !t.veiled && s.actNo > n / 2 && Rand(1, 100) <= 45)
            {
                boss = t.villain;
                flees = true;
            }
            else
            {
                std::vector<uint32> named;
                for (Villain const& v : g_villains)
                    if (v.entry != t.villain && std::any_of(v.band.begin(), v.band.end(), [&](uint32 b) { return std::find(foes.begin(), foes.end(), b) != foes.end(); }))
                        named.push_back(v.entry);
                // nobody with a name among them: no single foe then (one "Frostmane Troll Whelp" among dozens, and only he
                // counted), but a last fight against the band: see StoryTargets
                if (!named.empty())
                    boss = named[Rand(0, uint32(named.size()) - 1)];
            }
        }
        if (!boss)
            return c;
        Prey const* at = CampSpot(p, 220.0f, 1300.0f);
        if (!at)
            at = CampSpot(p, 200.0f, 3200.0f);
        if (!at)
            return c;
        if (foes.empty())
            foes = { boss };
        uint32 const lvl = p->GetLevel(), roll = Rand(1, 100);
        c.entry = boss;
        c.name = CreatureName(boss);
        c.where = PlaceOf(at->map, at->x, at->y, at->z);
        c.set.kind = 2;
        c.set.map = at->map; c.set.x = at->x; c.set.y = at->y; c.set.z = at->z;
        c.set.foes = foes.size() > 3 ? std::vector<uint32>(foes.begin(), foes.begin() + 3) : foes;
        c.set.boss = boss;
        c.set.flees = flees;
        c.set.size = last ? (roll <= 20 || lvl < 10 ? 1 : lvl >= 40 && roll > 85 ? 10 : 5) : (lvl >= 12 && roll <= 25 ? 5 : 1);
        c.set.name = c.name;
        c.lives = c.set.size >= 10 ? "far too strong for a few: a great company is needed" : c.set.size >= 5 ? "too strong for one alone: the hero should bring companions"
                                                                                                            : "a hard fight, but one hero can win it";
        if (t.helped)
            if (auto f = g_factionFolk.find(RepFaction(jpGiverEntry)); f != g_factionFolk.end() && !f->second.empty())
                c.set.helper = f->second[Rand(0, uint32(f->second.size()) - 1)];
        return c;
    }

    // The saga's own steps are about the saga's own foes: those who live near, else a band of them set out within reach; an
    // act ends in a fight, and a long road begins and ends with an audience. True: someone fixed is to be sought out.
    bool StoryTargets(Player* p, JPlayer& jp, CreatureTemplate const* gt, std::vector<Choice> (&kinds)[J_TYPES])
    {
        Saga const& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.acts.empty() || s.plot.form == P_OLD)
        {
            if (jp.pRole == 3)   // an old saga's climax too is a fight, never a letter
            {
                kinds[J_TALK].clear();
                if (kinds[J_BOUNTY].empty() && kinds[J_DUNGEON].empty() && kinds[J_KILL].empty() && !s.acts.empty())
                    if (Choice c = BandNearby(p, s, jp, true); c.set.kind)
                        kinds[J_KILL] = { c };
                jp.pWant = !kinds[J_BOUNTY].empty() ? uint8(J_BOUNTY) : !kinds[J_DUNGEON].empty() ? uint8(J_DUNGEON) : uint8(J_KILL);
            }
            return false;
        }
        jpGiverEntry = gt->Entry;
        Plot const& t = s.plot;
        uint32 const n = SagaLen(s);
        bool const last = s.actNo >= n;
        auto audience = [&](uint32 leader)
        {
            Spot const* at = LeaderSpot(leader);
            CreatureTemplate const* lt = sObjectMgr->GetCreatureTemplate(leader);
            if (!at || !lt || leader == gt->Entry)
                return false;
            Choice c;
            c.entry = leader;
            c.name = lt->Name + (lt->SubName.empty() ? "" : " <" + lt->SubName + ">");
            c.where = PlaceOf(at->map, at->x, at->y, at->z);
            c.x = at->x; c.y = at->y; c.z = at->z;
            c.map = at->map;
            c.faraway = true;
            for (auto& k : kinds)
                k.clear();
            kinds[J_TALK] = { c };
            const_cast<CreatureTemplate*>(lt)->npcflag |= UNIT_NPC_FLAG_QUESTGIVER;
            return true;
        };
        if (t.form == P_ROAD)
        {
            if (s.actNo == 1 && !s.written && audience(t.from))
                return true;
            if (last && jp.pRole == 3 && audience(t.to))
                return true;
        }
        if (jp.pRole == 3)
        {
            jp.pWant = J_BOUNTY;
            kinds[J_TALK].clear();
            Villain const* v = VillainOf(t.villain);
            auto master = std::find_if(g_bosses.begin(), g_bosses.end(), [&](Boss const& b) { return b.entry == t.villain; });
            if (last && v && v->dungeon && master != g_bosses.end() && p->GetLevel() + 2 >= master->minLevel && p->GetLevel() <= master->maxLevel + 4 && Rand(1, 100) <= 75)
            {
                // into his own halls
                Choice c;
                c.entry = t.villain;
                c.name = CreatureName(t.villain);
                c.where = "the dungeon " + v->lair;
                kinds[J_DUNGEON] = { c };
                jp.pWant = J_DUNGEON;
                return false;
            }
            if (last && t.form == P_LEADER)
            {
                // the head of a people stands in their own hall, as the realm has them: nobody is set out
                Spot const* at = LeaderSpot(t.villain);
                Choice c;
                c.entry = t.villain;
                c.name = CreatureName(t.villain);
                c.where = at ? PlaceOf(at->map, at->x, at->y, at->z) : "their city";
                c.lives = "in the middle of their own city, guarded: only a great company can do it";
                kinds[J_BOUNTY] = { c };
                return false;
            }
            Choice c = VillainNearby(p, s, last);
            if (c.set.kind)
                kinds[J_BOUNTY] = { c };
            else if (Choice band = last ? Choice() : BandNearby(p, s, jp, true); band.set.kind)
            {
                kinds[J_KILL] = { band };
                jp.pWant = J_KILL;
                return false;
            }
            else if (!kinds[J_BOUNTY].empty() || !kinds[J_DUNGEON].empty())
                jp.pWant = !kinds[J_BOUNTY].empty() ? uint8(J_BOUNTY) : uint8(J_DUNGEON);
            else
            {
                jp.pRole = 1;   // no ground for a fight from here: the climax waits for the next one who asks
                jp.pWant = 255;
            }
            if (c.set.kind || jp.pRole == 3)
                return false;
        }
        // a step: the act's foes, near or set out around; to scout, to gather from them, seldom a word to carry
        std::vector<uint32> const foes = StoryFoes(s);
        auto ours = [&](uint32 e) { return std::find(foes.begin(), foes.end(), e) != foes.end(); };
        std::vector<Choice> around;   // never the ones just fought: an act is no row of the same hunt
        for (Choice const& c : kinds[J_KILL])
            if (ours(c.entry) && !Had(jp, c.entry))
                around.push_back(c);
        std::vector<Choice> carried;
        for (Choice const& c : kinds[J_COLLECT])
            if (ours(c.source) && !Had(jp, c.source))
                carried.push_back(c);
        if (around.empty() && !foes.empty())
            if (Choice c = BandNearby(p, s, jp); c.set.kind)
                around.push_back(c);
        bool const look = !kinds[J_EXPLORE].empty() || !kinds[J_TALK].empty();
        bool const fought = !jp.lastTypes.empty() && (jp.lastTypes.back() == J_KILL || jp.lastTypes.back() == J_BOUNTY || jp.lastTypes.back() == J_DUNGEON);
        if (around.empty() || (fought && look && Rand(1, 100) <= 75))
        {
            // after a fight, or when this act's foes have had their turn, the trail goes on otherwise: a look ahead, a word to
            // someone, something taken from foes not fought yet; only where none of that can be had, what else lives here
            if (look || !carried.empty())
            {
                kinds[J_KILL].clear();
                kinds[J_COLLECT] = carried;
                kinds[J_BOUNTY].clear();
                kinds[J_DUNGEON].clear();
            }
        }
        else
        {
            kinds[J_KILL] = around;
            kinds[J_COLLECT] = carried;
            kinds[J_BOUNTY].clear();
            kinds[J_DUNGEON].clear();
            // the trail is mostly walked sword in hand; now and then a look ahead first
            if (Rand(1, 100) <= 65)
            {
                kinds[J_TALK].clear();
                kinds[J_EXPLORE].clear();
            }
        }
        return false;
    }

    // Everything a task needs but the words: kind, choices, giver; the prompt for the model. Measured from g_at.
    // Empty when there is nothing to offer around there.
    // whether this giver was ever told the hero's name (a giver not standing here: by their kind)
    bool KnowsHero(Player* p, CreatureTemplate const* gt, ObjectGuid giverGuid)
    {
        Creature const* c = giverGuid.IsEmpty() ? nullptr : ObjectAccessor::GetCreature(*p, giverGuid);
        return CoaChatBridge::KnowsName(p, c ? CoaChatBridge::NpcKey(c) : "n" + std::to_string(gt->Entry));
    }

    std::string Plan(Player* p, JPlayer& jp, CreatureTemplate const* gt, std::string const& giverName, ObjectGuid giverGuid)
    {
        jp.pNamed = KnowsHero(p, gt, giverGuid);
        bool const asked = jp.pWant < J_TYPES || !jp.pAsk.empty();   // a task asked for in a talk has its way already
        jp.pCraft = false;
        jp.pWayType = 255;
        jp.pWayChoices.clear();
        jp.wayStage = 0;
        jp.wayStory.clear();
        jp.pRole = g_sc.on && !jp.pSide ? SagaRole(p) : 0;
        if (g_sc.on && !jp.pRole && !jp.pSide)
            return "";   // the saga is still being planned, or the hero has a choice to make
        if (!g_sc.on && !jp.pSide && !jp.arcLen && Rand(1, 100) <= g_cfg.arcChance)
        {
            jp.arcGiver = gt->Entry;
            jp.arcLen = 1;
            jp.arcStep = 0;
        }
        Role role = RoleOf(gt);
        std::vector<Choice> prey = HuntChoices(p, false);
        std::vector<Choice> kinds[J_TYPES] = { VisitChoices(p, gt->Entry), prey, GatherChoices(prey),
                                               p->GetLevel() >= g_cfg.bountyMinLevel ? HuntChoices(p, true) : std::vector<Choice>(),
                                               ExploreChoices(p), DungeonChoices(p), PvpChoices(p) };
        // inside a city or a mine the way out often fails the path check, and only messages to carry were left: look again
        // without it
        if (kinds[J_KILL].empty() && kinds[J_COLLECT].empty() && kinds[J_EXPLORE].empty())
        {
            kinds[J_KILL] = HuntChoices(p, false, true);
            kinds[J_COLLECT] = GatherChoices(kinds[J_KILL]);
            kinds[J_EXPLORE] = ExploreChoices(p, true);
        }
        // after a message, a different kind of work: the journey should not be a postal round
        if (jp.lastType == J_TALK && (!kinds[J_KILL].empty() || !kinds[J_COLLECT].empty() || !kinds[J_EXPLORE].empty() ||
                                      !kinds[J_DUNGEON].empty()))
            kinds[J_TALK].clear();
        bool anyFresh = false;
        std::array<bool, J_TYPES> stale{};
        for (uint8 t = 0; t < J_TYPES; ++t)   // not the same person, creature, thing or place again soon
        {
            auto& k = kinds[t];
            auto seen = [&](Choice const& c)
            {
                return c.entry == jp.declinedTarget || Had(jp, c.entry) || (c.source && Had(jp, c.source));
            };
            std::vector<Choice> fresh;
            for (Choice const& c : k)
                if (!seen(c))
                    fresh.push_back(c);
            stale[t] = !k.empty() && fresh.empty();
            if (!fresh.empty())
            {
                k = fresh;
                anyFresh = true;
            }
            else if (k.size() > 1)   // all of them seen: the one longest ago
            {
                auto age = [&](Choice const& c)
                {
                    size_t at = 0;
                    for (size_t i = 0; i < jp.recent.size(); ++i)
                        if (jp.recent[i] == c.entry || (c.source && jp.recent[i] == c.source))
                            at = i + 1;
                    return at;
                };
                k = { *std::min_element(k.begin(), k.end(), [&](Choice const& a, Choice const& b) { return age(a) < age(b); }) };
            }
        }
        for (uint8 t = 0; t < J_TYPES; ++t)   // a kind of work with only old targets waits while another has new ones
            if (stale[t] && anyFresh && jp.pWant != t)
                kinds[t].clear();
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
        // the kind just done steps back three times in four, where another kind is possible
        if (jp.lastType < J_TYPES && !kinds[jp.lastType].empty() && Rand(1, 4) > 1)
        {
            bool other = false;
            for (uint8 t = 0; t < J_TYPES; ++t)
                other = other || (t != jp.lastType && !kinds[t].empty());
            if (other)
                kinds[jp.lastType].clear();
        }
        // no postal round: one letter in four tasks at most, where anything else can be had
        if (std::find(jp.lastTypes.begin(), jp.lastTypes.end(), uint8(J_TALK)) != jp.lastTypes.end() && !jp.pSide)
            for (uint8 t = 0; t < J_TYPES; ++t)
                if (t != J_TALK && t != J_PVP && !kinds[t].empty())
                {
                    kinds[J_TALK].clear();
                    break;
                }
        bool const story = g_sc.on && !jp.pSide && (jp.pRole == 1 || jp.pRole == 3) && jp.pWant >= J_TYPES;
        bool fixedTalk = false;
        if (story)
            fixedTalk = StoryTargets(p, jp, gt, kinds);
        else if (jp.pRole == 2 && kinds[J_KILL].empty() && kinds[J_COLLECT].empty() && kinds[J_EXPLORE].empty())
            if (Choice c = BandNearby(p, g_sagas[p->GetGUID().GetCounter()], jp, kinds[J_TALK].empty()); c.set.kind)
                kinds[J_KILL] = { c };
        if (jp.pCraftAsked)   // a talk asked the hero to make something of their trade
        {
            std::vector<Choice> made = CraftChoices(p);
            if (!made.empty())
            {
                kinds[J_COLLECT] = made;
                jp.pWant = J_COLLECT;
                jp.pCraft = true;
            }
        }
        // the talk named one of the real targets it was offered: that one, not merely its kind
        if (jp.pWant < J_TYPES && !jp.pAsk.empty() && !kinds[jp.pWant].empty())
        {
            std::string const asked = Lower(jp.pAsk);
            std::vector<Choice> named;
            for (Choice const& ch : kinds[jp.pWant])
            {
                std::string n = Lower(ch.name.substr(0, ch.name.find(" <")));
                if (n.size() >= 4 && asked.find(n) != std::string::npos)
                    named.push_back(ch);
            }
            if (!named.empty())
                kinds[jp.pWant] = named;
        }
        if (jp.pWant < J_TYPES && !kinds[jp.pWant].empty())   // what the giver asked for in the talk
            for (uint8 t = 0; t < J_TYPES; ++t)
                if (t != jp.pWant)
                    kinds[t].clear();
        if (story)   // a battleground is an errand, never a step of the trail
            kinds[J_PVP].clear();
        uint32 total = 0;
        for (uint8 t = 0; t < J_TYPES; ++t)
            if (!kinds[t].empty())
                total += Weight(role, t);
        LOG_INFO("module", "Personal Journey: {} at {} - talk {}, hunt {}, gather {}, bounty {}, explore {}, dungeon {}, battleground {} "
                 "(found {} hunting grounds, last kind {})", p->GetName(), giverName, kinds[0].size(), kinds[1].size(), kinds[2].size(),
                 kinds[3].size(), kinds[4].size(), kinds[5].size(), kinds[6].size(), prey.size(), uint32(jp.lastType));
        if (!total)
            return "";
        uint32 roll = Rand(1, total);
        uint8 type = 0;
        for (uint8 t = 0; t < J_TYPES; ++t)
        {
            if (kinds[t].empty())
                continue;
            if (roll <= Weight(role, t)) { type = t; break; }
            roll -= Weight(role, t);
        }
        // now and then, and almost surely after many tasks in one zone, a journey to another land instead
        jp.pTravel = fixedTalk;
        // the act plays in another land: its next station begins with the road there
        if (SagaOn() && jp.pRole == 1 && jp.pWant >= J_TYPES && !jp.pSide)
        {
            Saga const& sg = g_sagas[p->GetGUID().GetCounter()];
            if (!fixedTalk && !sg.acts.empty() && sg.acts.front().zone && sg.acts.front().zone != g_at.zone)
            {
                std::vector<Choice> road = TravelChoices(p, gt->Entry, sg.acts.front().zone);
                if (!road.empty())
                {
                    type = J_TALK;
                    kinds[J_TALK] = road;
                    jp.pTravel = true;
                }
            }
        }
        if (!jp.pTravel && !fixedTalk && !(g_sc.on && jp.pRole == 1) && !jp.pSide && (g_cfg.travelChance || jp.zoneStreak >= g_cfg.travelAfter) && jp.pWant >= J_TYPES && jp.pRole != 3)
        {
            bool go = jp.zoneStreak >= g_cfg.travelAfter ? Rand(1, 100) <= 70 : Rand(1, 100) <= g_cfg.travelChance;
            if (go)
            {
                std::vector<Choice> faraway = TravelChoices(p, gt->Entry);
                if (!faraway.empty())
                {
                    type = J_TALK;
                    kinds[J_TALK] = faraway;
                    jp.pTravel = true;
                }
            }
        }
        // now and then an errand for the hero's own trade: "we hear you can cook - bake us some bread"
        if (!jp.pTravel && jp.pRole != 1 && jp.pRole != 3 && !jp.pHeirloom &&
            !jp.pCraft && !asked && g_cfg.craftChance && Rand(1, 100) <= g_cfg.craftChance)
        {
            std::vector<Choice> made = CraftChoices(p);
            if (!made.empty())
            {
                type = J_COLLECT;
                kinds[J_COLLECT] = made;
                jp.pCraft = true;
            }
        }
        jp.pCraftAsked = false;
        jp.pMixed = type == J_KILL && kinds[J_KILL].size() >= 2 && Rand(1, 100) <= 35 &&
                    std::none_of(kinds[J_KILL].begin(), kinds[J_KILL].end(), [](Choice const& c) { return c.set.kind != 0; });
        if (jp.pMixed)   // a mixed hunt: two or three of the kinds around, all of them asked for
            kinds[J_KILL].resize(std::min<size_t>(kinds[J_KILL].size(), Rand(2, 3)));
        jp.q = JQuest();
        jp.q.type = type;
        jp.lastType = type;
        jp.lastTypes.push_back(type);
        while (jp.lastTypes.size() > 3)
            jp.lastTypes.pop_front();
        jp.pGiver = gt->Entry;
        jp.pGiverName = giverName;
        jp.pGiverGuid = giverGuid;
        jp.pAt = g_at;
        jp.pChoices = kinds[type];
        jp.pHeirloom = !jp.pSide && ((g_cfg.heirloomEvery && (jp.finished + 1) % g_cfg.heirloomEvery == 0) ||
                       (type == J_BOUNTY && g_cfg.heirloomBountyPct && Rand(1, 100) <= g_cfg.heirloomBountyPct));
        if (jp.pHeirloom && !PickHeirloom(p))
            jp.pHeirloom = false;   // nothing left that fits him: an ordinary chapter
        // now and then two ways: another kind of work beside this one (hunting and gathering the same beasts is no choice)
        // (not among a new hero's first two tasks, nor right after a choice: one thing to decide at a time)
        if (g_cfg.waysChance && jp.finished >= 2 && !g_sagas[p->GetGUID().GetCounter()].chose && !asked && !jp.pSide && !fixedTalk && !jp.pTravel && !jp.pMixed && !jp.pCraft && jp.pRole != 3 && !jp.pHeirloom &&
            (type == J_KILL || type == J_COLLECT || type == J_EXPLORE || type == J_TALK) && Rand(1, 100) <= g_cfg.waysChance)
        {
            std::vector<uint8> other;
            if (std::none_of(jp.pChoices.begin(), jp.pChoices.end(), [](Choice const& c) { return c.set.kind != 0; }))
            for (uint8 t : { uint8(J_KILL), uint8(J_COLLECT), uint8(J_EXPLORE), uint8(J_TALK) })
                if (t != type && !kinds[t].empty() && !((type == J_KILL && t == J_COLLECT) || (type == J_COLLECT && t == J_KILL)))
                    other.push_back(t);
            if (!other.empty())
            {
                jp.pWayType = other[Rand(0, uint32(other.size()) - 1)];
                jp.pWayChoices = kinds[jp.pWayType];
            }
        }
        std::string prompt = jp.pWayType < J_TYPES ? BuildWaysPrompt(p, jp, gt, giverName)
                                                   : BuildPrompt(p, jp, gt, giverName, type, jp.pChoices);
        jp.pWant = 255;
        jp.pAsk.clear();
        jp.pPrompt = prompt;
        jp.pRetried = false;
        return prompt;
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
        if (!giver && jp.arcLen)   // a story goes on with the one who began it, while they are near
        {
            std::list<Creature*> found;
            GiverCheck check{ p, g_cfg.offerRadius };
            Acore::CreatureListSearcher<GiverCheck> searcher(p, found, check);
            Cell::VisitObjects(p, searcher, g_cfg.offerRadius);
            for (Creature* c : found)
                if (c->GetEntry() == jp.arcGiver)
                    giver = c;
        }
        if (!giver)
            giver = FindGiver(p, jp.lastGiver, jp.recentGivers);   // far from them, whoever is near picks the story up
        if (giver)
        {
            MakeGiver(giver);
            jp.recentGivers.push_back(giver->GetEntry());
            while (jp.recentGivers.size() > 4)
                jp.recentGivers.pop_front();
        }
        if (!giver)
        {
            jp.nextTry = now + g_cfg.scanSeconds;
            return;
        }
        g_at = OriginAt(giver->GetMapId(), giver->GetPositionX(), giver->GetPositionY(), giver->GetPositionZ());
        jp.q = JQuest();
        std::string prompt = Plan(p, jp, giver->GetCreatureTemplate(), CoaChatBridge::NpcName(giver), giver->GetGUID());
        if (prompt.empty())
        {
            jp.nextTry = now + g_cfg.scanSeconds * 3;
            return;
        }
        CoaChatBridge::NpcMet(p, giver);
        jp.state = S_PENDING;
        jp.wayStage = jp.pWayType < J_TYPES ? 1 : 0;
        uint32 gen = ++jp.genId;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        bool sent = CoaChatBridge::GenerateJson(prompt, g_cfg.maxTokens, jp.wayStage ? WaysSchema : QuestSchema, [guid, gen](bool ok, std::string const& text)
        {
            std::lock_guard<std::mutex> lock(g_doneLock);
            g_done.push_back({ guid, gen, ok, text });
        });
        if (!sent)   // no model, or its queue is full: the quest is written from the plain wording
        {
            jp.wayStage = 0;
            Finish(p, jp, false, "");
        }
    }

    // While the hero does a task, the next one is written for the person he hands it in to: it is ready when he
    // comes back, and that person tells the next chapter. Planned on a copy of him as he will be then.
    void Prepare(Player* p, JPlayer& jp)
    {
        jp.prep.reset();
        jp.prepReady = false;
        JQuest const& now = jp.q;
        CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(now.ender);
        if (!gt || (now.endAt.x == 0.0f && now.endAt.y == 0.0f))
        {
            LOG_INFO("module", "Personal Journey: no hand-in place known for {}'s task; the next one is written later.", p->GetName());
            return;
        }
        auto fut = std::make_shared<JPlayer>(jp);
        fut->prep.reset();
        ++fut->finished;
        if (fut->arcLen == 2)
            fut->arcLen = fut->arcStep = 0;
        else if (fut->arcLen)
            ++fut->arcStep;
        CreatureTemplate const* og = sObjectMgr->GetCreatureTemplate(now.giver);
        fut->story.push_back(now.title + " (for " + (og ? og->Name : std::string("someone")) + " in " +
                             AreaName(now.endAt.zone) + "): " + now.objective + " - done.");
        while (fut->story.size() > 10)
            fut->story.pop_front();
        fut->lastGiver = 0;
        fut->q = JQuest();
        g_at = now.endAt;
        // now and then someone else near takes the story up: a row of tasks from the same hands is fine, but not for ever, or the
        // hero is known to a few alone (Chris, 2 Jan 2027). The longer the row, the likelier; never more than four
        uint32 row = 0;
        for (size_t i = jp.recentGivers.size(); i-- > 0 && jp.recentGivers[i] == now.ender;)
            ++row;
        bool const handOver = row >= 4 || Rand(1, 100) <= (row <= 1 ? 20u : row == 2 ? 40u : 65u);
        std::string name = gt->Name;
        ObjectGuid whoGuid;
        if (handOver && now.type != J_TALK && !fut->arcLen && p->GetMapId() == now.endAt.map && p->GetDistance2d(now.endAt.x, now.endAt.y) < 30.0f)
            if (Creature* other = FindGiver(p, now.ender, jp.recentGivers); other && other->GetEntry() != now.ender)
            {
                MakeGiver(other);
                gt = other->GetCreatureTemplate();
                name = CoaChatBridge::NpcName(other);
                whoGuid = other->GetGUID();
                g_at = OriginAt(other->GetMapId(), other->GetPositionX(), other->GetPositionY(), other->GetPositionZ());
            }
        fut->recentGivers.push_back(gt->Entry);
        while (fut->recentGivers.size() > 4)
            fut->recentGivers.pop_front();
        if (Plan(p, *fut, gt, name, whoGuid).empty())
        {
            LOG_INFO("module", "Personal Journey: nothing to prepare for {} around {} ({}).", p->GetName(), gt->Name, AreaName(now.endAt.zone));
            return;
        }
        LOG_INFO("module", "Personal Journey: the next task for {} is being written for {} ({}).", p->GetName(), name, AreaName(now.endAt.zone));
        fut->q.type = fut->lastType;
        uint32 gen = ++jp.genId;
        jp.prep = fut;
        jp.prepGen = gen;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (!CoaChatBridge::GenerateJson(fut->pPrompt, g_cfg.maxTokens, fut->pWayType < J_TYPES ? WaysSchema : QuestSchema,
                                         [guid, gen](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_doneLock);
                g_done.push_back({ guid, gen, ok, text });
            }))
        {
            jp.prepReady = true;   // no model now: the plain wording, at once
            jp.prepOk = false;
        }
    }

    // ---- favours: tasks asked in a talk, beside the saga ------------------------------------------------------

    JQuest* SideOf(JPlayer& jp, uint32 shell)
    {
        for (JQuest& q : jp.sides)
            if (q.shell == shell)
                return &q;
        return nullptr;
    }

    void SaveSides(ObjectGuid::LowType guid, JPlayer const& jp)
    {
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_side` WHERE `guid` = {}", guid);
        for (JQuest const& q : jp.sides)
        {
            if (!q.taken)
                continue;   // an offer not taken is not kept over a logout
            std::string rewards;
            for (uint32 r : q.rewards)
                rewards += (rewards.empty() ? "" : ",") + std::to_string(r);
            CharacterDatabase.Execute("INSERT INTO `character_personal_journey_side` (`guid`, `shell`, `type`, `giver`, `ender`, `target`, "
                                      "`count`, `target2`, `count2`, `target3`, `count3`, `tx`, `ty`, `tz`, `title`, `text`, `objective`, "
                                      "`progress`, `done`, `rewards`, `giver_key`, `giver_name`, `atone`, `atone_gain`) VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, "
                                      "{}, {}, {}, {}, {}, '{}', '{}', '{}', '{}', '{}', '{}', '{}', '{}', {}, {})",
                                      guid, q.shell, q.type, q.giver, q.ender, q.target, q.count, q.target2, q.count2, q.target3,
                                      q.count3, q.tx, q.ty, q.tz, Esc(q.title), Esc(q.text), Esc(q.objective), Esc(q.progress),
                                      Esc(q.done), rewards, Esc(q.giverKey), Esc(q.giverName), q.atone, q.atoneGain);
        }
    }

    void LoadSides(Player* p, JPlayer& jp)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        QueryResult r = CharacterDatabase.Query("SELECT `shell`, `type`, `giver`, `ender`, `target`, `count`, `target2`, `count2`, "
                                                "`target3`, `count3`, `tx`, `ty`, `tz`, `title`, `text`, `objective`, `progress`, "
                                                "`done`, `rewards`, `giver_key`, `giver_name`, `atone`, `atone_gain` FROM `character_personal_journey_side` "
                                                "WHERE `guid` = {}", guid);
        if (!r)
            return;
        do
        {
            Field* f = r->Fetch();
            JQuest q;
            q.side = q.taken = true;
            q.shell = f[0].Get<uint32>(); q.type = f[1].Get<uint8>(); q.giver = f[2].Get<uint32>(); q.ender = f[3].Get<uint32>();
            q.target = f[4].Get<uint32>(); q.count = f[5].Get<uint32>(); q.target2 = f[6].Get<uint32>(); q.count2 = f[7].Get<uint32>();
            q.target3 = f[8].Get<uint32>(); q.count3 = f[9].Get<uint32>();
            q.tx = f[10].Get<float>(); q.ty = f[11].Get<float>(); q.tz = f[12].Get<float>();
            q.title = f[13].Get<std::string>(); q.text = f[14].Get<std::string>(); q.objective = f[15].Get<std::string>();
            q.progress = f[16].Get<std::string>(); q.done = f[17].Get<std::string>();
            std::istringstream rw(f[18].Get<std::string>());
            for (std::string x; std::getline(rw, x, ',');)
                if (uint32 id = uint32(std::strtoul(x.c_str(), nullptr, 10)); id && sObjectMgr->GetItemTemplate(id))
                    q.rewards.push_back(id);
            q.giverKey = f[19].Get<std::string>(); q.giverName = f[20].Get<std::string>();
            q.atone = f[21].Get<uint32>(); q.atoneGain = f[22].Get<uint32>();
            auto owner = g_shellOwner.find(q.shell);
            if ((owner == g_shellOwner.end() || owner->second == guid) && p->GetQuestStatus(q.shell) != QUEST_STATUS_NONE)
            {
                RescueTalk(q);
                jp.sides.push_back(q);
                Apply(p, jp.sides.back());
            }
        } while (r->NextRow());
    }

    // one favour let go: its shell goes back
    void ReleaseSide(JPlayer& jp, ObjectGuid::LowType owner, uint32 shell)
    {
        g_shellOwner.erase(shell);
        Drop(shell, owner);
        jp.sides.erase(std::remove_if(jp.sides.begin(), jp.sides.end(), [shell](JQuest const& q) { return q.shell == shell; }),
                       jp.sides.end());
    }

    uint32 SidesInUse(JPlayer const& jp) { return uint32(jp.sides.size() + jp.sidesWritten.size()); }

    // A favour asked in a talk while the saga's task is in hand: written on a copy of the hero, offered beside it.
    bool StartSide(Player* p, JPlayer& jp, Creature* giver, uint8 want, std::string const& ask, uint32 atone = 0)
    {
        auto tmp = std::make_shared<JPlayer>(jp);
        tmp->sides.clear();
        tmp->sidesWritten.clear();
        tmp->prep.reset();
        tmp->pSide = true;
        tmp->q = JQuest();
        tmp->state = S_NONE;
        tmp->pWant = want;
        tmp->pAsk = ask.substr(0, 200);
        tmp->pAtone = atone;
        MakeGiver(giver);
        g_at = OriginAt(giver->GetMapId(), giver->GetPositionX(), giver->GetPositionY(), giver->GetPositionZ());
        std::string prompt = Plan(p, *tmp, giver->GetCreatureTemplate(), CoaChatBridge::NpcName(giver), giver->GetGUID());
        if (prompt.empty())
            return false;
        tmp->pRetried = true;   // a favour that comes out broken is let go, not tried again on the saga's line
        uint32 gen = 0x80000000u | (++jp.sideSerial & 0x7FFFFFFFu);
        jp.sidesWritten[gen] = tmp;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (!CoaChatBridge::GenerateJson(prompt, g_cfg.maxTokens, QuestSchema, [guid, gen](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_doneLock);
                g_done.push_back({ guid, gen, ok, text });
            }))
        {
            jp.sidesWritten.erase(gen);
            return false;
        }
        LOG_INFO("module", "Personal Journey: {} asks {} a favour{}{}", giver->GetName(), p->GetName(), atone ? " to make up with " : ask.empty() ? "" : " in a talk: ",
                 atone ? FactionName(atone) : ask);
        return true;
    }

    // A people the hero has fallen out with, and who may be made up with: their own side's, or any for a Freeborn. Those of this
    // land first, else the one it takes least to win back. None while a task for that is open already.
    uint32 Spurned(Player* p, JPlayer const& jp)
    {
        for (JQuest const& q : jp.sides)
            if (q.atone)
                return 0;
        for (auto const& [gen, tmp] : jp.sidesWritten)
            if (tmp->pAtone)
                return 0;
        uint32 best = 0;
        int32 most = 0;
        for (People const& e : g_peoples)
        {
            FactionEntry const* f = sFactionStore.LookupEntry(e.faction);
            if (!f || (!IsFreeborn(p) && e.horde != (p->GetTeamId(true) == TEAM_HORDE)) || p->GetReputationRank(e.faction) >= REP_NEUTRAL)
                continue;
            int32 w = 50000 + p->GetReputationMgr().GetReputation(f);
            if (std::find(e.lands.begin(), e.lands.end(), p->GetZoneId()) != e.lands.end())
                w += 50000;
            if (w > most) { most = w; best = e.faction; }
        }
        return best;
    }

    // While the saga goes on, folk of the place have troubles of their own: now and then one of them asks unasked. Chris
    // never had a favour in two weeks - they came only out of a talk.
    void SideChance(Player* p, JPlayer& jp)
    {
        time_t now = GameTime::GetGameTime().count();
        uint32 const spurned = now >= jp.nextAtone ? Spurned(p, jp) : 0;
        if ((!g_cfg.sideChance && !spurned) || jp.state != S_ACTIVE || now < jp.nextSide || SidesInUse(jp) >= g_cfg.maxSides || (jp.prep && !jp.prepReady))
            return;
        if (!p->IsAlive() || p->IsInCombat() || p->IsMounted() || p->GetMap()->Instanceable() || p->IsBeingTeleported())
            return;
        if (!jp.nextSide)
        {
            jp.nextSide = now + 120;   // not the moment the hero arrives
            return;
        }
        jp.nextSide = now + 60;
        if (Rand(1, 100) > (spurned ? std::max<uint32>(50, g_cfg.sideChance) : g_cfg.sideChance))
            return;
        Creature* who = FindGiver(p, jp.q.giver, jp.recentGivers);
        if (!who || who->GetEntry() == jp.q.ender || who->GetEntry() == jp.q.giver)
            return;
        if (StartSide(p, jp, who, 255, "", spurned))
        {
            jp.nextSide = now + g_cfg.sideMinutes * MINUTE;
            if (spurned)
                jp.nextAtone = now + 15 * MINUTE;
            jp.recentGivers.push_back(who->GetEntry());
        }
    }

    // the task prompt in pPrompt goes to the model; its answer comes back to Finish
    void WriteTask(Player* p, JPlayer& jp)
    {
        jp.state = S_PENDING;
        jp.pRetried = false;
        uint32 gen = ++jp.genId;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (!CoaChatBridge::GenerateJson(jp.pPrompt, g_cfg.maxTokens, QuestSchema, [guid, gen](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_doneLock);
                g_done.push_back({ guid, gen, ok, text });
            }))
            Finish(p, jp, false, "");
    }

    // The two ways as the giver tells them: in the choice window, once no saga choice is open in it.
    void ShowWays(Player* p, JPlayer& jp)
    {
        Saga const& saga = g_sagas[p->GetGUID().GetCounter()];
        if (saga.deciding || !saga.question.empty())
            return;
        auto pieces = [p](char const* tag, std::string const& text)
        {
            for (size_t at = 0; at < text.size();)
            {
                size_t n = std::min<size_t>(200, text.size() - at);
                while (n > 1 && at + n < text.size() && (static_cast<unsigned char>(text[at + n]) & 0xC0) == 0x80)
                    --n;
                Whisper(p, std::string("PJ\t") + tag + "\t" + text.substr(at, n));
                at += n;
            }
        };
        std::string const scene = Named(p, jp.wayScene, jp.pNamed), a = Named(p, jp.wayA, true), b = Named(p, jp.wayB, true);
        pieces("WAYQ", scene);
        pieces("WAYA", a);
        pieces("WAYB", b);
        Whisper(p, "PJ\tWAY\t" + jp.pGiverName.substr(0, 60));
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + jp.pGiverName + ": " + scene +
                                                    " |cffffd100.journey way 1|r: " + a + ", |cffffd100.journey way 2|r: " + b + ".");
        jp.wayShown = true;
    }

    std::string JsonQuote(std::string const& v)
    {
        std::string o = "\"";
        for (char c : v)
            if (c == '"' || c == '\\')
                o += std::string("\\") + c;
            else if (c == '\n')
                o += "\\n";
            else if (uint8(c) >= 0x20)
                o += c;
        return o + "\"";
    }

    // The giver's two ways are written: the scene goes to the giver's talk window, both ways stand under it as their
    // tasks, named after what the hero would do (Chris, 25 Dec 2026). Broken, the first way becomes the task as usual.
    void WaysReady(Player* p, JPlayer& jp, bool ok, std::string const& raw)
    {
        std::string text = StripThoughts(raw);
        jp.wayScene = JsonField(text, "scene");
        jp.wayA = Clean(JsonField(text, "way_a"));
        jp.wayB = Clean(JsonField(text, "way_b"));
        jp.wayPickA = uint32(std::max(1, std::atoi(JsonField(text, "pick_a").c_str()))) - 1;
        jp.wayPickB = uint32(std::max(1, std::atoi(JsonField(text, "pick_b").c_str()))) - 1;
        auto asTask = [&](char const* why)
        {
            LOG_INFO("module", "Personal Journey: the two ways for {} could not be used ({}); the first is written as the task.",
                     p->GetName(), why);
            jp.wayStage = 0;
            CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(jp.pGiver);
            if (!gt)
            {
                jp.state = S_NONE;
                return;
            }
            g_at = jp.pAt;
            jp.pPrompt = BuildPrompt(p, jp, gt, jp.pGiverName, jp.q.type, jp.pChoices);
            WriteTask(p, jp);
        };
        if (!ok || jp.wayScene.size() < 40 || jp.wayA.empty() || jp.wayB.empty() || Garbled(jp.wayScene) || jp.pChoices.empty() ||
            jp.pWayChoices.empty() || Lower(jp.wayA) == Lower(jp.wayB))
            return asTask(ok ? "the answer did not fit" : "no answer");
        auto words = [&](char k, std::string const& title, uint32 pick)
        {
            std::string pre(1, k);
            return "{\"pick\":" + std::to_string(pick + 1) + ",\"greeting\":\"\",\"title\":" + JsonQuote(title) +
                   ",\"text\":" + JsonQuote(JsonField(text, (pre + "_text").c_str())) +
                   ",\"objective\":" + JsonQuote(JsonField(text, (pre + "_objective").c_str())) +
                   ",\"progress\":" + JsonQuote(JsonField(text, (pre + "_progress").c_str())) +
                   ",\"done\":" + JsonQuote(JsonField(text, (pre + "_done").c_str())) + "}";
        };
        // both ways written on copies: a whole one goes on offer, then the other beside it
        JPlayer a = jp;
        a.wayStage = 0;
        a.pRetried = true;   // no second asking for one way alone
        Finish(p, a, true, words('a', jp.wayA, jp.wayPickA));
        if (a.state != S_OFFERED)
            return asTask("way A's words");
        JPlayer b = a;
        b.q = JQuest();
        b.q.type = jp.pWayType;
        b.pChoices = jp.pWayChoices;
        b.pMixed = b.pCraft = b.pHeirloom = false;
        b.pQuiet = b.pNoSaga = true;
        b.state = S_PENDING;
        Finish(p, b, true, words('b', jp.wayB, jp.wayPickB));
        if (b.state != S_OFFERED)
        {
            Release(a, p->GetGUID().GetCounter());
            return asTask("way B's words");
        }
        jp = a;
        jp.alt = b.q;
        jp.recent = b.recent;
        jp.wayStage = 0;
        // the add-on puts the scene where the giver's greeting stands, while these two tasks are listed under it
        std::string const scene = Named(p, jp.wayScene, jp.pNamed);
        for (size_t at = 0; at < scene.size();)
        {
            size_t n = std::min<size_t>(200, scene.size() - at);
            while (n > 1 && at + n < scene.size() && (static_cast<unsigned char>(scene[at + n]) & 0xC0) == 0x80)
                --n;
            Whisper(p, "PJ\tWSQ\t" + scene.substr(at, n));
            at += n;
        }
        char guid[24];
        std::snprintf(guid, sizeof(guid), "0x%016llX", static_cast<unsigned long long>(jp.pGiverGuid.GetRawValue()));
        Whisper(p, "PJ\tWSNPC\t" + std::string(guid) + "\t" + jp.q.title + "\t" + jp.alt.title);
        LOG_INFO("module", "Personal Journey: {} offers {} two ways: \"{}\" or \"{}\".", jp.pGiverName, p->GetName(), jp.q.title,
                 jp.alt.title);
        PersonalJourney_TextLog(p, "two ways from " + jp.pGiverName, jp.wayScene);
    }

    // One of the giver's two ways was taken: that one is the task, the other goes away, and the pick is remembered.
    void TakeWay(Player* p, JPlayer& jp, uint32 shell)
    {
        if (shell != jp.q.shell && shell != jp.alt.shell)
            return;
        bool second = shell == jp.alt.shell;
        if (second)
            std::swap(jp.q, jp.alt);
        std::string const took = jp.q.title, left = jp.alt.title;
        DropAlt(jp, p->GetGUID().GetCounter());
        PlayerAccess::Marks(p);
        Whisper(p, "PJ\tWSGONE");   // the deed itself is told when it is done, not when it is taken on
        if (g_sc.on)
        {
            Saga& saga = g_sagas[p->GetGUID().GetCounter()];
            saga.decisions += "\nFor " + jp.pGiverName + ": " + took + " (not: " + left + ")";
            SaveSaga(p->GetGUID().GetCounter(), saga);
        }
    }

    // .journey way 1|2: the hero picks one of the giver's ways, and the task is written from it
    bool PickWay(Player* p, uint32 which)
    {
        auto it = g_players.find(p->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.state != S_CHOOSING || it->second.wayStage != 2 || (which != 1 && which != 2))
            return false;
        JPlayer& jp = it->second;
        CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(jp.pGiver);
        if (!gt)
            return false;
        uint8 type = which == 1 ? jp.q.type : jp.pWayType;
        std::vector<Choice> const& from = which == 1 ? jp.pChoices : jp.pWayChoices;
        uint32 pick = std::min<uint32>(which == 1 ? jp.wayPickA : jp.wayPickB, uint32(from.size()) - 1);
        Choice chosen = from[pick];
        std::string const& took = which == 1 ? jp.wayA : jp.wayB;
        std::string const& left = which == 1 ? jp.wayB : jp.wayA;
        jp.pChoices = { chosen };
        jp.q = JQuest();
        jp.q.type = type;
        jp.lastType = type;
        jp.wayStage = 0;
        jp.wayStory = "The quest giver has just told the hero of their trouble: \"" + jp.wayScene + "\" They named two ways, and"
                      " the hero chose: \"" + took + "\" (not: \"" + left + "\"). This task is that way: the text follows on from"
                      " that talk and that choice, without telling the trouble all over again.";
        g_at = jp.pAt;
        jp.pPrompt = BuildPrompt(p, jp, gt, jp.pGiverName, type, jp.pChoices);
        jp.wayStory.clear();
        CoaChatBridge::Record(p, jp.pGiver, std::string(p->GetName()) + " chose to " + Lower(took) + " for " + jp.pGiverName +
                              ", rather than " + Lower(left) + ".", 3);
        if (g_sc.on)
        {
            Saga& saga = g_sagas[p->GetGUID().GetCounter()];
            saga.decisions += "\nFor " + jp.pGiverName + ": " + took + " (not: " + left + ")";
            SaveSaga(p->GetGUID().GetCounter(), saga);
        }
        WriteTask(p, jp);
        return true;
    }

    // Handed in to the one the next task was written for: it is offered right away (or as soon as it is written).
    bool TakePrepared(Player* p, JPlayer& jp)
    {
        std::shared_ptr<JPlayer> fut = jp.prep;
        jp.prep.reset();
        if (!fut)
            return false;
        Creature* giver = nullptr;
        std::list<Creature*> found;
        GiverCheck check{ p, 60.0f };
        Acore::CreatureListSearcher<GiverCheck> searcher(p, found, check);
        Cell::VisitObjects(p, searcher, 60.0f);
        for (Creature* c : found)
            if (c->GetEntry() == fut->pGiver)
                giver = c;
        if (!giver)
        {
            LOG_INFO("module", "Personal Journey: {} handed in away from {}; the prepared task is dropped.", p->GetName(), fut->pGiverName);
            return false;
        }
        LOG_INFO("module", "Personal Journey: offering {} the prepared task from {} ({}).", p->GetName(), fut->pGiverName,
                 jp.prepReady ? "written" : "still being written");
        jp.q = JQuest();
        jp.q.type = fut->q.type;
        jp.lastType = fut->lastType;
        jp.lastTypes = fut->lastTypes;
        jp.recentGivers = fut->recentGivers;
        jp.declinedType = 255;
        jp.declinedTarget = 0;
        jp.pGiver = fut->pGiver;
        jp.pGiverName = CoaChatBridge::NpcName(giver);
        jp.pGiverGuid = giver->GetGUID();
        jp.pNamed = CoaChatBridge::KnowsName(p, CoaChatBridge::NpcKey(giver));   // written ahead by their kind; now by them
        CoaChatBridge::NpcMet(p, giver);   // a task from them: the hero knows their name now
        jp.pAt = fut->pAt;
        jp.pChoices = fut->pChoices;
        jp.pMixed = fut->pMixed;
        jp.pHeirloom = fut->pHeirloom;
        jp.pPrompt = fut->pPrompt;
        jp.pRetried = false;
        jp.arcGiver = fut->arcGiver;
        jp.arcLen = fut->arcLen;
        jp.arcStep = fut->arcStep;
        jp.pRole = fut->pRole;
        jp.pWayType = fut->pWayType;
        jp.pWayChoices = fut->pWayChoices;
        jp.wayStage = jp.pWayType < J_TYPES ? 1 : 0;
        jp.wayStory.clear();
        jp.state = S_PENDING;
        jp.genId = jp.prepGen;
        if (jp.prepReady)
        {
            if (jp.wayStage)
                WaysReady(p, jp, jp.prepOk, jp.prepText);
            else
                Finish(p, jp, jp.prepOk, jp.prepText);
        }
        return true;
    }

    void Update()
    {
        SagaUpdate();
        EventUpdate();
        FallenCount();
        StageUpdate();
        WorldUpdate();
        SkyUpdate();
        static uint32 titleTick = 0;
        if (++titleTick % 5 == 0)
            TitleUpdate();
        std::vector<Done> done;
        {
            std::lock_guard<std::mutex> lock(g_doneLock);
            done.swap(g_done);
        }
        for (Done const& d : done)
        {
            auto it = g_players.find(d.guid);
            Player* p = ObjectAccessor::FindPlayerByLowGUID(d.guid);
            if (d.genId & 0x80000000u)   // a favour
            {
                if (it == g_players.end())
                    continue;
                auto w = it->second.sidesWritten.find(d.genId);
                if (w == it->second.sidesWritten.end())
                    continue;
                std::shared_ptr<JPlayer> tmp = w->second;
                it->second.sidesWritten.erase(w);
                if (p && p->IsInWorld())
                    Finish(p, *tmp, d.ok, d.text);   // Offer puts it among the hero's favours
                continue;
            }
            if (it != g_players.end() && it->second.prep && d.genId == it->second.prepGen)
            {
                it->second.prepReady = true;   // kept until the task in hand is handed in
                it->second.prepOk = d.ok;
                it->second.prepText = d.text;
                continue;
            }
            if (it == g_players.end() || !p || it->second.state != S_PENDING || it->second.genId != d.genId)
                continue;
            if (it->second.wayStage == 1)
                WaysReady(p, it->second, d.ok, d.text);
            else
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
                {
                    p->KilledMonsterCredit(ExploreCredit);
                    p->AreaExploredOrEventHappens(shell);
                }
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
            bool const choosing = ChoiceOpen(guid);
            if (jp.takePrepAt && now >= jp.takePrepAt && !choosing)
            {
                jp.takePrepAt = 0;
                if (jp.state == S_NONE && TakePrepared(p, jp))
                    continue;
                jp.prep.reset();
                jp.prepReady = false;
            }
            if (jp.state == S_ACTIVE)
                EventChance(p, jp);
            SagaSurround(p, jp);
            SideChance(p, jp);
            for (size_t i = jp.sides.size(); i-- > 0;)   // a favour not taken lapses like any offer
                if (!jp.sides[i].taken && now - jp.sides[i].offeredAt > time_t(g_cfg.offerSeconds))
                {
                    ReleaseSide(jp, guid, jp.sides[i].shell);
                    PlayerAccess::Marks(p);
                }
            if (jp.state == S_CHOOSING)
            {
                bool away = p->GetMapId() != jp.offerMap || p->GetDistance2d(jp.offerX, jp.offerY) > 150.0f;
                if (away || now - jp.wayAt > time_t(g_cfg.offerSeconds))
                {
                    jp.state = S_NONE;
                    jp.wayStage = 0;
                    Whisper(p, "PJ\tWAYGONE");
                    jp.nextTry = now + 20;
                }
                else if (!jp.wayShown)
                    ShowWays(p, jp);   // held back while a saga choice was open
                continue;
            }
            if (jp.state == S_OFFERED)
            {
                // an offer not taken lapses: after a while, or once the hero has walked on
                bool away = p->GetMapId() != jp.offerMap || p->GetDistance2d(jp.offerX, jp.offerY) > 150.0f;
                if (away || now - jp.offeredAt > time_t(g_cfg.offerSeconds))
                {
                    if (jp.alt.shell)
                        Whisper(p, "PJ\tWSGONE");
                    Release(jp, guid);
                    jp.nextTry = now + 20;
                    PlayerAccess::Marks(p);
                }
                continue;
            }
            if (jp.state != S_NONE || now < jp.nextTry || choosing)
                continue;
            if (!p->IsAlive() || p->IsInCombat() || p->GetMap()->Instanceable() || p->IsBeingTeleported())
            {
                jp.nextTry = now + g_cfg.scanSeconds;
                continue;
            }
            Start(p, jp);
        }
        for (auto const& [guid, jp] : g_players)
            if (Player* p = ObjectAccessor::FindPlayerByLowGUID(guid); p && p->IsInWorld() && !p->IsBeingTeleported())
                SendMarks(p, &jp);
    }

    // ---- start-up data ---------------------------------------------------------------------------------------

    // The same from the tables, for those no one stands near: kinds and spawns that lie dead from the moment they appear
    // (a death aura or posture of theirs, or a script that casts it), and kinds whose script takes their voice at once.
    void LoadLifeless()
    {
        g_lifelessKind.clear();
        g_lifelessSpawn.clear();
        auto feigns = [](uint32 spell)
        {
            SpellInfo const* info = spell ? sSpellMgr->GetSpellInfo(spell) : nullptr;
            return info && info->HasAura(SPELL_AURA_FEIGN_DEATH);
        };
        for (bool kind : { true, false })
        {
            std::unordered_set<uint32>& set = kind ? g_lifelessKind : g_lifelessSpawn;
            if (QueryResult r = WorldDatabase.Query("SELECT `{}`, `bytes1`, COALESCE(`auras`, '') FROM `{}` WHERE (`bytes1` & 255) = 7 OR `auras` <> ''",
                                                    kind ? "entry" : "guid", kind ? "creature_template_addon" : "creature_addon"))
                do
                {
                    Field* f = r->Fetch();
                    bool dead = (f[1].Get<uint32>() & 255) == UNIT_STAND_STATE_DEAD;
                    std::istringstream auras(f[2].Get<std::string>());
                    for (std::string a; !dead && auras >> a;)
                        dead = feigns(uint32(std::strtoul(a.c_str(), nullptr, 10)));
                    if (dead)
                        set.insert(f[0].Get<uint32>());
                } while (r->NextRow());
        }
        // SmartAI: 25 reset, 11 respawn, 37 start, 61 linked to one of these; 11 casts a spell, 81 sets the npc flags
        if (QueryResult r = WorldDatabase.Query("SELECT `entryorguid`, `event_type`, `action_type`, `action_param1` FROM `smart_scripts` "
                                                "WHERE `source_type` = 0 AND `target_type` = 1 AND ((`action_type` = 11 AND `event_type` IN (11, 25, 37, 61)) "
                                                "OR (`action_type` = 81 AND `action_param1` = 0 AND `event_type` IN (11, 25, 37)))"))
            do
            {
                Field* f = r->Fetch();
                int64 who = f[0].Get<int32>();
                if (f[2].Get<uint32>() == 81 || feigns(f[3].Get<uint32>()))
                    (who > 0 ? g_lifelessKind : g_lifelessSpawn).insert(uint32(who > 0 ? who : -who));
            } while (r->NextRow());
        LOG_INFO("server.loading", ">> Personal Journey: {} kinds and {} spawns lie dead or never speak; no one is sent to them.",
                 g_lifelessKind.size(), g_lifelessSpawn.size());
    }

    void LoadWorldData()
    {
        LoadLifeless();
        // spawns that only stand during a world event (Scourge Invasion, Hallow's End...): mostly not there to be found
        std::unordered_set<uint32> seasonal;
        if (QueryResult r = WorldDatabase.Query("SELECT `guid` FROM `game_event_creature` WHERE `eventEntry` > 0"))
            do
                seasonal.insert(r->Fetch()[0].Get<uint32>());
            while (r->NextRow());
        g_givers.clear();
        // folk who hand out a task held over a restart must still take it back
        if (QueryResult r = CharacterDatabase.Query("SELECT DISTINCT `giver` FROM `character_personal_journey` UNION SELECT DISTINCT `ender` FROM `character_personal_journey`"))
            do
            {
                if (CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(r->Fetch()[0].Get<uint32>()))
                    const_cast<CreatureTemplate*>(t)->npcflag |= UNIT_NPC_FLAG_QUESTGIVER;
            } while (r->NextRow());
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
            if (t && (t->npcflag & UNIT_NPC_FLAG_QUESTGIVER) && !(t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER) &&
                !seasonal.contains(spawnId) && !Lifeless(spawnId, data.id))
                g_givers.push_back({ data.mapid, data.posX, data.posY, data.posZ, data.id, 0 });
        }
        {
            // each giver's zone from the spawn table (filled by the database), for journeys into other lands
            std::unordered_map<uint32, uint32> zoneOf;
            if (QueryResult r = WorldDatabase.Query("SELECT `guid`, `zoneId` FROM `creature` WHERE `zoneId` <> 0"))
                do
                    zoneOf[r->Fetch()[0].Get<uint32>()] = r->Fetch()[1].Get<uint32>();
                while (r->NextRow());
            size_t i = 0;
            for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
            {
                CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
                if (t && (t->npcflag & UNIT_NPC_FLAG_QUESTGIVER) && !(t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER) &&
                    !seasonal.contains(spawnId) && !Lifeless(spawnId, data.id) && i < g_givers.size())
                    g_givers[i++].zone = zoneOf[spawnId];
            }
        }
        g_bosses.clear();
        {
            std::unordered_map<uint32, std::pair<uint8, uint8>> band;   // dungeon map -> the finder's levels (normal mode)
            for (LFGDungeonEntry const* d : sLFGDungeonStore)
                if (d && d->TypeID == 1 && d->Difficulty == 0 && d->MinLevel && d->MaxLevel <= 80)
                {
                    auto& b = band.try_emplace(d->MapID, uint8(d->MinLevel), uint8(d->MaxLevel)).first->second;
                    b.first = std::min<uint8>(b.first, d->MinLevel);
                    b.second = std::max<uint8>(b.second, d->MaxLevel);
                }
            std::set<std::pair<uint16, uint32>> seen;
            for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
            {
                auto b = band.find(data.mapid);
                CreatureTemplate const* t = b != band.end() ? sObjectMgr->GetCreatureTemplate(data.id) : nullptr;
                // only who is there on every visit: no rare foe, none of several that take turns, no guest of a holiday
                if (t && (t->flags_extra & CREATURE_FLAG_EXTRA_DUNGEON_BOSS) && t->rank != CREATURE_ELITE_RARE && t->rank != CREATURE_ELITE_RAREELITE &&
                    (data.spawnMask & 1) && (data.phaseMask & 1) && !seasonal.contains(spawnId) && !sPoolMgr->IsPartOfAPool<Creature>(spawnId) &&
                    seen.insert({ data.mapid, data.id }).second)
                    g_bosses.push_back({ data.mapid, data.id, b->second.first, b->second.second });
            }
        }
        g_prey.clear();
        g_preyCount.clear();
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
            if (!t || t->npcflag || (t->flags_extra & (CREATURE_FLAG_EXTRA_TRIGGER | CREATURE_FLAG_EXTRA_CIVILIAN)) ||
                (t->unit_flags & (UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE)) ||
                t->type == CREATURE_TYPE_CRITTER || t->type == CREATURE_TYPE_NOT_SPECIFIED || t->type == CREATURE_TYPE_TOTEM ||
                (t->rank != CREATURE_ELITE_NORMAL && t->rank != CREATURE_ELITE_ELITE))
                continue;
            MapEntry const* m = sMapStore.LookupEntry(data.mapid);
            if (!m || m->Instanceable() || seasonal.contains(spawnId) || Lifeless(spawnId, data.id))
                continue;
            ++g_preyCount[data.id];
            g_prey.push_back({ data.mapid, data.posX, data.posY, data.posZ, data.id, t->minlevel, t->maxlevel,
                               t->rank == CREATURE_ELITE_ELITE });
        }
        // a spawn with none of its kind nearby is a stray, often on a ledge or a mountain top: never the hunting ground
        {
            std::unordered_map<uint32, std::vector<size_t>> byEntry;
            for (size_t i = 0; i < g_prey.size(); ++i)
                byEntry[g_prey[i].entry].push_back(i);
            for (auto const& [entry, idx] : byEntry)
                for (size_t a : idx)
                {
                    Prey& pa = g_prey[a];
                    uint32 kin = 0;
                    for (size_t b : idx)
                        if (b != a && g_prey[b].map == pa.map && std::fabs(g_prey[b].x - pa.x) < 60.0f &&
                            std::fabs(g_prey[b].y - pa.y) < 60.0f && std::fabs(g_prey[b].z - pa.z) < 30.0f && ++kin >= 2)
                            break;
                    pa.lone = kin < 2 && !pa.elite;
                }
        }
        LoadVillains();
        LoadWorld();
        LoadSmartSpells();
        g_loot.clear();
        if (QueryResult r = WorldDatabase.Query(
                "SELECT clt.`Entry`, clt.`Item` FROM `creature_loot_template` clt JOIN `item_template` it ON it.`entry` = clt.`Item` "
                "WHERE clt.`Reference` = 0 AND clt.`QuestRequired` = 0 AND clt.`Chance` >= 25 AND it.`class` IN (7, 15) "
                "AND it.`Quality` = 1 AND it.`startquest` = 0"))   // no grey junk: Junk to Gold sells it on loot
        {
            do
            {
                Field* f = r->Fetch();
                g_loot[f[0].Get<uint32>()].push_back(f[1].Get<uint32>());
            } while (r->NextRow());
        }
        g_gear.clear();
        {
            // What creatures drop, their reference tables followed: no chests or world-placed finds (Worldforged),
            // no holiday bags (costumes, circlets). Read table by table: an IN (... UNION ...) subquery ran for hours.
            std::unordered_set<uint32> drops, refs;
            std::unordered_map<uint32, std::vector<std::pair<uint32, uint32>>> refRows;   // entry -> (item, reference)
            if (QueryResult r = WorldDatabase.Query("SELECT `Entry`, `Item`, `Reference` FROM `reference_loot_template`"))
                do
                    refRows[r->Fetch()[0].Get<uint32>()].emplace_back(r->Fetch()[1].Get<uint32>(), r->Fetch()[2].Get<uint32>());
                while (r->NextRow());
            std::vector<uint32> open;
            if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT `Item`, `Reference` FROM `creature_loot_template`"))
                do
                {
                    uint32 item = r->Fetch()[0].Get<uint32>(), ref = r->Fetch()[1].Get<uint32>();
                    if (ref)
                        open.push_back(ref);
                    else
                        drops.insert(item);
                } while (r->NextRow());
            while (!open.empty())
            {
                uint32 ref = open.back();
                open.pop_back();
                if (!refs.insert(ref).second)
                    continue;
                auto it = refRows.find(ref);
                if (it != refRows.end())
                    for (auto const& [item, sub] : it->second)
                    {
                        if (sub)
                            open.push_back(sub);
                        else
                            drops.insert(item);
                    }
            }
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
        g_continentArea.clear();
        g_mapRect.clear();
        struct Rect { uint16 map; uint32 zone; float left, right, top, bottom; };
        std::vector<Rect> rects;   // each zone's square on the world map, for givers the spawn table gives no zone
        // zone -> world map, from the server's own WorldMapArea.dbc (the core does not load it); quest_poi below fills gaps
        {
            std::string dir = sConfigMgr->GetOption<std::string>("DataDir", "./");
            if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
                dir += '/';
            std::ifstream f(dir + "dbc/WorldMapArea.dbc", std::ios::binary);
            uint32 head[5] = {};
            if (f && f.read(reinterpret_cast<char*>(head), sizeof(head)) && head[0] == 0x43424457 && head[3] >= 12)
            {
                std::vector<char> row(head[3]);
                for (uint32 i = 0; i < head[1] && f.read(row.data(), head[3]); ++i)
                {
                    uint32 id, map, zone;
                    std::memcpy(&id, row.data(), 4);
                    std::memcpy(&map, row.data() + 4, 4);
                    std::memcpy(&zone, row.data() + 8, 4);
                    if (zone)
                        g_mapArea.emplace(zone, id);
                    else
                        g_continentArea.emplace(map, id);   // the first row of a map without a zone: its continent
                    float b[4];   // left (largest y), right, top (largest x), bottom
                    std::memcpy(b, row.data() + 16, 16);
                    if (b[0] > b[1] && b[2] > b[3])
                        g_mapRect[id] = { uint16(map), b[0], b[1], b[2], b[3] };
                    if (zone && b[0] > b[1] && b[2] > b[3])
                        rects.push_back({ uint16(map), zone, b[0], b[1], b[2], b[3] });
                }
            }
            else
                LOG_WARN("server.loading", ">> Personal Journey: {}dbc/WorldMapArea.dbc not read; map areas from quest_poi only.", dir);
        }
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
        for (Spot& sp : g_givers)
        {
            if (sp.zone)
                continue;
            float best = 1e30f;
            for (Rect const& r : rects)
                if (r.map == sp.map && sp.y <= r.left && sp.y >= r.right && sp.x <= r.top && sp.x >= r.bottom)
                {
                    float area = (r.left - r.right) * (r.top - r.bottom);   // the smallest square that holds it
                    if (area < best) { best = area; sp.zone = r.zone; }
                }
        }
        {
            size_t known = std::count_if(g_givers.begin(), g_givers.end(), [](Spot const& sp) { return sp.zone != 0; });
            LOG_INFO("server.loading", ">> Personal Journey: {} of {} quest givers have a zone for journeys.", known, g_givers.size());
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
        LOG_INFO("server.loading", ">> Personal Journey: {} quest givers to visit, {} spawns to hunt, {} loot tables to gather from, {} pieces of gear to reward, {} zone maps, {} shells lent.",
                 g_givers.size(), g_prey.size(), g_loot.size(), g_gear.size(), g_mapArea.size(), g_shellOwner.size());
    }

    void LoadConfig()
    {
        g_cfg.enabled = sConfigMgr->GetOption<bool>("PersonalJourney.Enable", true);
        g_cfg.hideStandard = sConfigMgr->GetOption<bool>("PersonalJourney.HideStandardQuests", true);
        g_cfg.shellFirst = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellFirstId", 9900001);
        g_cfg.shellsPerType = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellsPerKind", 300);
        g_cfg.scanSeconds = std::max<uint32>(3, sConfigMgr->GetOption<uint32>("PersonalJourney.ScanSeconds", 10));
        g_cfg.offerRadius = sConfigMgr->GetOption<float>("PersonalJourney.GiverRange", 40.0f);
        g_cfg.huntRadius = sConfigMgr->GetOption<float>("PersonalJourney.Range.Hunt", 1500.0f);
        g_cfg.bountyRadius = sConfigMgr->GetOption<float>("PersonalJourney.Range.Bounty", 2000.0f);
        g_cfg.bountyMinLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.BountyMinLevel", 10);
        g_cfg.exploreRadius = sConfigMgr->GetOption<float>("PersonalJourney.Range.Explore", 2500.0f);
        g_cfg.exploreReach = std::max(10.0f, sConfigMgr->GetOption<float>("PersonalJourney.ExploreReach", 35.0f));
        g_cfg.dungeonMinLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.DungeonMinLevel", 15);
        g_cfg.pvp = sConfigMgr->GetOption<bool>("PersonalJourney.Battlegrounds", true);
        g_cfg.arcChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.Saga", 100));
        g_sc.on = sConfigMgr->GetOption<bool>("PersonalJourney.Saga.Plan", true);
        g_sc.acts = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.Saga.Acts", 6), 2, 12);
        g_sc.actTasks = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.Saga.ActTasks", 5), 2, 15);
        g_sc.decisions = sConfigMgr->GetOption<bool>("PersonalJourney.Saga.Choices", true);
        g_sc.decisionRep = sConfigMgr->GetOption<int32>("PersonalJourney.Saga.ChoiceReputation", 250);
        g_sc.weight = std::min<uint32>(6000, sConfigMgr->GetOption<uint32>("PersonalJourney.Saga.ChoiceWeight", 600));
        g_sc.journeys = sConfigMgr->GetOption<bool>("PersonalJourney.Saga.LongRoads", true);
        g_cfg.sideChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.SideTasks.Chance", 12));
        g_cfg.sideMinutes = sConfigMgr->GetOption<uint32>("PersonalJourney.SideTasks.Minutes", 15);
        g_sc.midChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.Saga.MidActChoice", 15));
        EventConfig();
        g_cfg.heirloomEvery = sConfigMgr->GetOption<uint32>("PersonalJourney.HeirloomEvery", 12);
        g_cfg.reputation = sConfigMgr->GetOption<bool>("PersonalJourney.Reputation", true);
        g_cfg.heirloomBountyPct = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.HeirloomBountyChance", 3));
        g_cfg.talkMin = sConfigMgr->GetOption<float>("PersonalJourney.VisitMinDistance", 120.0f);
        g_cfg.talkMax = sConfigMgr->GetOption<float>("PersonalJourney.Range.Visit", 2500.0f);
        g_cfg.declineSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.DeclineCooldown", 60);
        g_cfg.offerSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.OfferLifetime", 900);
        g_cfg.maxSides = std::min<uint32>(5, sConfigMgr->GetOption<uint32>("PersonalJourney.SideTasks.Max", 2));
        g_cfg.craftChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.Craft.Chance", 15));
        g_cfg.textLog = sConfigMgr->GetOption<bool>("PersonalJourney.TextLog", true);
        g_cfg.moneyPerLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.CopperPerLevel", 40);
        g_cfg.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.Writer.MaxTokens", 2000);
        g_cfg.plainWording = sConfigMgr->GetOption<bool>("PersonalJourney.PlainWording", false);
        g_cfg.travelChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.Travel.Chance", 10));
        g_cfg.waysChance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.TwoWays.Chance", 35));
        g_cfg.travelAfter = sConfigMgr->GetOption<uint32>("PersonalJourney.Travel.After", 5);
        {
            // "35,50,..." in the order talk, slay, gather, bounty, scout, dungeon, battleground
            std::stringstream list(sConfigMgr->GetOption<std::string>("PersonalJourney.Reward.ItemChance", "35,50,50,90,40,100,70"));
            std::string v;
            for (uint32 k = 0; k < J_TYPES && std::getline(list, v, ','); ++k)
                g_cfg.itemChance[k] = std::min<uint32>(100, uint32(std::atoi(v.c_str())));
            std::stringstream odds(sConfigMgr->GetOption<std::string>("PersonalJourney.Reward.Choices", "35,30,25,10"));
            for (uint32 k = 0; k < 4 && std::getline(odds, v, ','); ++k)
                g_cfg.choiceOdds[k] = uint32(std::atoi(v.c_str()));
        }
    }

    // Tells the client add-on whether the journey is on: an addon whisper to oneself, prefix PJ.
    void SendState(Player* p, bool on)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, on ? "PJ\tON" : "PJ\tOFF");
        p->SendDirectMessage(&data);
        g_marksTold.erase(p->GetGUID().GetCounter());   // a fresh add-on: the map marks again
        SendTitles(p);
        if (on && g_cfg.hideStandard)
            Whisper(p, "PJ\tNOOFFERS");   // boxes from before go
    }


    // A creature asked the hero for help in a conversation (mod-ollama-chat-coa): the next task is that request, from
    // that creature, written now. Not while a task is being written, offered or done.
    // The real things a talk may ask for around the hero (kept a minute: the path checks behind them cost).
    std::string TaskOptions(Player* p)
    {
        struct Cached { time_t at = 0; uint16 map = 0; float x = 0, y = 0; std::string text; };
        static std::unordered_map<ObjectGuid::LowType, Cached> cache;
        time_t now = GameTime::GetGameTime().count();
        Cached& c = cache[p->GetGUID().GetCounter()];
        if (now - c.at < 60 && c.map == p->GetMapId() && std::hypot(c.x - p->GetPositionX(), c.y - p->GetPositionY()) < 60.0f)
            return c.text;
        Origin keep = g_at;
        g_at = OriginAt(p->GetMapId(), p->GetPositionX(), p->GetPositionY(), p->GetPositionZ());
        std::vector<Choice> prey = HuntChoices(p, false);
        std::vector<Choice> gather = GatherChoices(prey), visit = VisitChoices(p, 0), explore = ExploreChoices(p);
        g_at = keep;
        std::ostringstream o;
        auto line = [&o](char const* kind, std::vector<Choice> const& list, auto describe)
        {
            if (list.empty())
                return;
            o << kind << ": ";
            for (size_t i = 0; i < list.size() && i < 4; ++i)
                o << (i ? "; " : "") << describe(list[i]);
            o << "\n";
        };
        line("hunt", prey, [](Choice const& ch) { return ch.name + " near " + ch.where; });
        line("gather", gather, [](Choice const& ch) { return ch.name + " (carried by " + ch.where + ")"; });
        line("deliver", visit, [](Choice const& ch) { return "word to " + ch.name + " in " + ch.where; });
        line("scout", explore, [](Choice const& ch) { return ch.name; });
        line("make", CraftChoices(p), [](Choice const& ch) { return ch.name + " (the hero's " + ch.where + ")"; });
        c = Cached{ now, uint16(p->GetMapId()), p->GetPositionX(), p->GetPositionY(), o.str() };
        return c.text;
    }

    bool TakeTask(Player* p, Creature* giver, std::string const& kind, std::string const& ask)
    {
        if (!p || !giver || !p->GetSession() || p->GetSession()->IsBot())
            return false;
        auto it = g_players.find(p->GetGUID().GetCounter());
        if (it == g_players.end() || !it->second.enabled)
            return false;
        JPlayer& jp = it->second;
        bool const craft = kind.find("make") != std::string::npos || kind.find("craft") != std::string::npos ||
                           kind.find("cook") != std::string::npos;
        uint8 want = craft ? J_COLLECT : kind.find("hunt") != std::string::npos ? J_KILL : kind.find("gather") != std::string::npos ? J_COLLECT :
                     kind.find("deliver") != std::string::npos ? J_TALK : kind.find("scout") != std::string::npos ? J_EXPLORE :
                     kind.find("bounty") != std::string::npos ? J_BOUNTY : 255;
        jp.pCraftAsked = craft;
        if (jp.state != S_NONE)   // the saga's task is in hand: a favour beside it, while there is room
        {
            bool started = SidesInUse(jp) < g_cfg.maxSides && StartSide(p, jp, giver, want, ask);
            jp.pCraftAsked = false;   // the copy took it along
            return started;
        }
        MakeGiver(giver);   // anyone may ask for help
        jp.prep.reset();
        jp.prepReady = false;
        jp.takePrepAt = 0;
        jp.forceGiver = giver->GetGUID();
        jp.pWant = want;
        jp.pAsk = ask.substr(0, 200);
        LOG_INFO("module", "Personal Journey: {} asked {} for help in a talk ({}): {}", giver->GetName(), p->GetName(), kind, ask);
        Start(p, jp);
        return jp.state == S_PENDING;
    }

    bool Journeying(Player const* p)
    {
        if (!p || !p->GetSession() || p->GetSession()->IsBot())
            return false;
        auto it = g_players.find(p->GetGUID().GetCounter());
        return it != g_players.end() && it->second.enabled;
    }
}

void PersonalJourney_TextLog(Player* p, std::string const& kind, std::string const& text)
{
    if (!g_cfg.textLog || text.empty())
        return;
    static std::mutex lock;
    std::lock_guard<std::mutex> guard(lock);
    std::string dir = sConfigMgr->GetOption<std::string>("LogsDir", "");
    if (!dir.empty() && dir.back() != '/' && dir.back() != '\\')
        dir += '/';
    std::ofstream out(dir + "PersonalJourney_texts.log", std::ios::app);
    if (!out)
        return;
    time_t now = time(nullptr);
    char when[32];
    std::strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", std::localtime(&now));
    out << "=== " << when << "  " << (p ? p->GetName() : std::string("?")) << " (level " << (p ? p->GetLevel() : 0) << ", "
        << (p ? AreaName(p->GetZoneId()) : std::string()) << ") - " << kind << "\n" << text << "\n\n";
}

class PersonalJourneyWorld : public WorldScript
{
public:
    PersonalJourneyWorld() : WorldScript("PersonalJourneyWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_STARTUP,
                                                                     WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override { LoadConfig(); }
    void OnStartup() override
    {
        LoadWorldData();
        CoaChatBridge::TaskTaker() = TakeTask;
        CoaChatBridge::TaskOptioner() = TaskOptions;
        CoaChatBridge::RenownLiner() = RenownLine;
        CoaChatBridge::RenownLister() = [](Player* p)
        {
            std::string out;
            if (auto it = g_renown.find(p->GetGUID().GetCounter()); it != g_renown.end())
                for (auto const& [zone, pts] : it->second)
                    if (std::string n = AreaName(zone); !n.empty() && pts)
                        out += n + "\t" + std::to_string(pts) + "\n";
            return out;
        };
        CoaChatBridge::TaskReadier() = [](Player* p)
        {
            auto it = p ? g_players.find(p->GetGUID().GetCounter()) : g_players.end();
            return it != g_players.end() && it->second.enabled && p->GetSession() && !p->GetSession()->IsBot() &&
                   (it->second.state == S_NONE || SidesInUse(it->second) < g_cfg.maxSides);
        };
    }

    void OnUpdate(uint32 diff) override
    {
        if (!g_cfg.enabled)
            return;
        _timer += diff;
        if (_timer < 1000)
            return;
        _timer = 0;
        Update();
    }

private:
    uint32 _timer = 0;
};

// SMSG 0x927: { uint32 quest, uint32 0 offer | 1 complete }
constexpr uint16 SMSG_AUTO_QUEST = 0x0927;
std::mutex g_heldLock;
std::unordered_map<uint32, std::set<uint32>> g_held;   // offers that came before the journey was loaded

static void AnswerHeld(Player* p)
{
    std::set<uint32> held;
    {
        std::lock_guard<std::mutex> lock(g_heldLock);
        auto it = g_held.find(p->GetGUID().GetCounter());
        if (it == g_held.end())
            return;
        held.swap(it->second);
        g_held.erase(it);
    }
    for (uint32 quest : held)   // passes the hook again, which knows by now
    {
        WorldPacket offer(SMSG_AUTO_QUEST, 8);
        offer << quest << uint32(0);
        p->SendDirectMessage(&offer);
    }
}

// The client asks where its quests are; journey quests have no rows in quest_poi, so the answer is ours.
class PersonalJourneyServer : public ServerScript
{
public:
    PersonalJourneyServer() : ServerScript("PersonalJourneyServer", { SERVERHOOK_CAN_PACKET_RECEIVE, SERVERHOOK_CAN_PACKET_SEND }) { }

    // CoA's "Quest Discovered!" box (Hero's Call, Warchief's Command, Pale Reach): on a journey the quest cannot be
    // taken and the box cannot be sent away, so it does not come. At the login the call boards speak before the journey
    // is loaded: such an offer waits until it is known whether there is one.
    bool CanPacketSend(WorldSession* session, WorldPacket const& packet) override
    {
        if (packet.GetOpcode() != SMSG_AUTO_QUEST || packet.size() < 8 || !g_cfg.enabled || !g_cfg.hideStandard || !session || session->IsBot())
            return true;
        uint32 const quest = packet.read<uint32>(0), kind = packet.read<uint32>(4);
        Player* p = session->GetPlayer();
        if (kind != 0 || IsShell(quest) || !p)   // 1: a quest one has is done
            return true;
        uint32 const me = p->GetGUID().GetCounter();
        if (!g_players.count(me))
        {
            std::lock_guard<std::mutex> lock(g_heldLock);
            g_held[me].insert(quest);
            return false;
        }
        return !Journeying(p);
    }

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
        PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST, PLAYERHOOK_ON_QUEST_COMPUTE_EXP, PLAYERHOOK_ON_CREATURE_KILL,
        PLAYERHOOK_ON_PVP_KILL, PLAYERHOOK_ON_TEXT_EMOTE }) { }

    void OnPlayerCreatureKill(Player* killer, Creature* killed) override
    {
        if (killer && killed && !g_events.empty())
            EventKill(killer, killed);
    }

    void OnPlayerTextEmote(Player* player, uint32 textEmote, uint32 /*emoteNum*/, ObjectGuid /*guid*/) override
    {
        if (textEmote == TEXT_EMOTE_DANCE && !g_events.empty())
            EventDance(player);
    }

    void OnPlayerLogin(Player* player) override
    {
        // shells once done, from the time they were repeatable (or a crash right after a turn-in): free to be lent again
        std::vector<uint32> stale;
        for (uint32 id : player->getRewardedQuests())
            if (IsShell(id))
                stale.push_back(id);
        for (uint32 id : stale)
            player->RemoveRewardedQuest(id, false);
        if (g_cfg.enabled && !player->GetSession()->IsBot())
        {
            EventLogin(player);
            Load(player);
            SendState(player, g_players[player->GetGUID().GetCounter()].enabled);
            AnswerHeld(player);
        }
    }

    void OnPlayerLogout(Player* player) override
    {
        g_titleTold.erase(player->GetGUID().GetCounter());
        g_marksTold.erase(player->GetGUID().GetCounter());
        for (auto& [viewer, told] : g_titleTold)
            told.erase(player->GetGUID().GetCounter());
        g_titles.erase(player->GetGUID().GetCounter());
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
        for (JQuest const& q : it->second.sides)   // favours in hand stay his, offers go back
        {
            auto l = g_lent.find(q.shell);
            if (q.taken && (l == g_lent.end() || l->second.holders.size() <= 1))
                Relate(q.giver, q.ender, q.shell, false);
            else if (!q.taken)
            {
                g_shellOwner.erase(q.shell);
                Drop(q.shell, it->first);
            }
        }
        g_players.erase(it);
        g_sagas.erase(player->GetGUID().GetCounter());
    }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        for (auto it = g_shellOwner.begin(); it != g_shellOwner.end();)
            it = it->second == guid.GetCounter() ? g_shellOwner.erase(it) : std::next(it);
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_saga` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_story` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_side` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_plot` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_placed` WHERE `guid` = {}", guid.GetCounter());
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
        if (it != g_players.end())
            if (JQuest* side = SideOf(it->second, quest->GetQuestId()))
            {
                side->taken = true;
                SaveSides(it->first, it->second);
                return;
            }
        if (it != g_players.end() && it->second.alt.shell)
            TakeWay(player, it->second, quest->GetQuestId());
        if (it == g_players.end() || it->second.q.shell != quest->GetQuestId())
        {
            auto l = g_lent.find(quest->GetQuestId());   // a party member took the owner's task
            if (l != g_lent.end())
                l->second.holders.insert(player->GetGUID().GetCounter());
            return;
        }
        it->second.state = S_ACTIVE;
        Save(it->first, it->second);
        Prepare(player, it->second);
    }

    void OnPlayerQuestAbandon(Player* player, uint32 questId) override
    {
        if (IsEventShell(questId))   // not interested: the event goes on without him
        {
            for (auto& [id, e] : g_events)
                if (e.shell == questId)
                {
                    e.members.erase(player->GetGUID().GetCounter());
                    e.rewarded.insert(player->GetGUID().GetCounter());
                }
            return;
        }
        if (!IsShell(questId))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it != g_players.end() && SideOf(it->second, questId))   // a favour dropped: nothing more to it
        {
            ReleaseSide(it->second, it->first, questId);
            SaveSides(it->first, it->second);
            PlayerAccess::Marks(player);
            return;
        }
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

    // a battleground kill of an enemy player counts for a battleground task (killer's own log only)
    void OnPlayerPVPKill(Player* killer, Player* killed) override
    {
        if (g_cfg.enabled && killer && killed && killer != killed && killer->InBattleground() &&
            killer->GetTeamId() != killed->GetTeamId())
            killer->KilledMonsterCredit(PvpCredit);
    }

    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        player->RemoveRewardedQuest(quest->GetQuestId());   // the shell will be another task one day
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it != g_players.end())
            if (JQuest* side = SideOf(it->second, quest->GetQuestId()))
            {
                // a favour done: the one who asked remembers it and thinks better of the hero; the saga goes on untouched
                JQuest q = *side;
                CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(q.giver);
                std::string const whom = !q.giverName.empty() ? q.giverName : gt ? gt->Name : std::string("someone");
                std::string const deed = std::string(player->GetName()) + " did " + whom + " a favour in " +
                                         AreaName(player->GetZoneId()) + ": \"" + q.title + "\" - " + q.objective;
                if (!q.giverKey.empty())
                    CoaChatBridge::RecordPartner(player, q.giverKey, deed, 3);
                else
                    CoaChatBridge::Record(player, q.giver, deed, 3);
                PersonalLetters_TaskDone(player, q.giver, q.giverKey, whom, q.title, q.objective);
                AddRenown(player, 8);
                if (q.atone)
                {
                    CoaChatBridge::Record(player, 0, std::string(player->GetName()) + " did " + FactionName(q.atone) + " a good turn to make amends: " + q.objective, 5);
                    ChatHandler(player->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r Word of it goes to " + FactionName(q.atone) + ".");
                }
                ReleaseSide(it->second, it->first, q.shell);
                SaveSides(it->first, it->second);
                return;
            }
        if (it == g_players.end() || it->second.q.shell != quest->GetQuestId())
        {
            Drop(quest->GetQuestId(), player->GetGUID().GetCounter());
            return;
        }
        JPlayer& jp = it->second;
        ++jp.finished;
        if (g_sc.on)   // what was really done, in the realm's own words
        {
            JQuest const& q = jp.q;
            Plot& t = g_sagas[player->GetGUID().GetCounter()].plot;
            CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(q.giver);
            std::string const whom = !q.giverName.empty() ? q.giverName : gt ? gt->Name : std::string("someone");
            std::string const here = AreaName(player->GetZoneId());
            std::string what;
            auto slew = [&](uint32 e, uint32 n) { return n && e ? std::to_string(n) + " " + CreatureName(e) : std::string(); };
            switch (q.type)
            {
                case J_TALK: what = "carried word from " + whom + " to " + CreatureName(q.ender) + " in " + here; break;
                case J_KILL: what = "fought and slew " + (q.set.kind ? std::to_string(q.count) + " of the " + q.set.name : slew(q.target, q.count) +
                                    (q.target2 ? ", " + slew(q.target2, q.count2) : "") + (q.target3 ? ", " + slew(q.target3, q.count3) : "")) + " for " + whom + " in " + here; break;
                case J_COLLECT:
                {
                    ItemTemplate const* i = sObjectMgr->GetItemTemplate(q.target);
                    what = "brought " + whom + " " + std::to_string(q.count) + " " + (i ? i->Name1 : "things") + " in " + here;
                    break;
                }
                case J_BOUNTY: what = (q.set.flees ? "beat and drove off " : "slew ") + (q.set.kind ? q.set.name : CreatureName(q.target)) + (q.set.flees ? ", who got away," : "") +
                                      " for " + whom + " in " + here; break;
                case J_DUNGEON: what = "went into a dungeon and slew " + CreatureName(q.target) + " for " + whom; break;
                case J_PVP: what = "fought on a battleground for " + whom; break;
                default: what = "scouted for " + whom + ": " + q.objective; break;
            }
            AddDeed(t, what);
            if (q.type == J_KILL || q.type == J_BOUNTY || q.type == J_DUNGEON)
                t.slain += q.type == J_KILL ? q.count : 3;
            if (q.type == J_BOUNTY && q.set.helper)
                t.helped = false;   // the debt is paid
        }
        {
            // who takes the task back tells any news: the one standing here, by their own name
            std::string teller;
            std::list<Creature*> around;
            GiverCheck check{ player, 30.0f };
            Acore::CreatureListSearcher<GiverCheck> searcher(player, around, check);
            Cell::VisitObjects(player, searcher, 30.0f);
            for (Creature* c : around)
                if (c->GetEntry() == jp.q.ender)
                    teller = CoaChatBridge::NpcName(c);
            if (teller.empty())
                if (CreatureTemplate const* et = sObjectMgr->GetCreatureTemplate(jp.q.ender))
                    teller = et->Name;
            Saga const& sg = g_sagas[player->GetGUID().GetCounter()];
            AddRenown(player, !sg.climaxTitle.empty() && sg.climaxTitle == jp.q.title ? 60 : 15);
            SagaDoneTask(player, jp.q.title, jp.q.objective, teller);
        }
        jp.zoneStreak = player->GetZoneId() == jp.lastZone ? jp.zoneStreak + 1 : 1;
        jp.lastZone = player->GetZoneId();
        if (jp.arcLen == 2)
            jp.arcLen = jp.arcStep = 0;   // the story is told
        else if (jp.arcLen)
            ++jp.arcStep;
        {
            CreatureTemplate const* gt = sObjectMgr->GetCreatureTemplate(jp.q.giver);
            jp.story.push_back(jp.q.title + " (for " + (gt ? gt->Name : std::string("someone")) + " in " +
                               AreaName(player->GetZoneId()) + "): " + jp.q.objective + " - done.");
            // the world remembers it, and word of the bigger deeds travels
            static uint8 const weight[J_TYPES] = { 2, 3, 3, 5, 2, 5, 3 };
            std::string const whom = !jp.q.giverName.empty() ? jp.q.giverName : gt ? gt->Name : std::string("someone");
            std::string const deed = std::string(player->GetName()) + " did a task for " + whom + " in " +
                                     AreaName(player->GetZoneId()) + ": \"" + jp.q.title + "\" - " + jp.q.objective;
            // the one who asked remembers it as theirs; a townsperson by their own key, not everyone of their kind
            if (!jp.q.giverKey.empty())
                CoaChatBridge::RecordPartner(player, jp.q.giverKey, deed, weight[jp.q.type < J_TYPES ? jp.q.type : 0]);
            else
                CoaChatBridge::Record(player, jp.q.giver, deed, weight[jp.q.type < J_TYPES ? jp.q.type : 0]);
            PersonalLetters_TaskDone(player, jp.q.giver, jp.q.giverKey, whom, jp.q.title, jp.q.objective);
        }
        while (jp.story.size() > 10)
            jp.story.pop_front();
        std::shared_ptr<JPlayer> fut = jp.prep;
        bool ready = jp.prepReady;
        Release(jp, it->first);
        jp.nextTry = GameTime::GetGameTime().count() + 4;   // the next chapter follows soon, often from the same hands
        jp.lastGiver = 0;
        Save(it->first, jp);
        jp.prep = fut;
        jp.prepReady = ready;
        jp.takePrepAt = jp.enabled && fut ? GameTime::GetGameTime().count() + 1 : 0;   // after the reward window is done
        if (!fut)
            LOG_INFO("module", "Personal Journey: {} handed in with no task prepared.", player->GetName());
    }

    void OnPlayerQuestComputeXP(Player* player, Quest const* quest, uint32& xp) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        QuestXPEntry const* row = sQuestXPStore.LookupEntry(player->GetLevel());
        auto it = g_players.find(player->GetGUID().GetCounter());
        JQuest const* side = it != g_players.end() ? SideOf(it->second, quest->GetQuestId()) : nullptr;
        uint8 type = side ? side->type : it != g_players.end() && it->second.q.shell == quest->GetQuestId() ? it->second.q.type
                                                                                                                 : ShellType(quest->GetQuestId());
        uint32 col = type == J_TALK || type == J_EXPLORE ? 4 : type == J_BOUNTY || type == J_DUNGEON || type == J_PVP ? 6 : 5;
        uint32 base = row ? row->Exp[col] : player->GetLevel() * 50;
        xp = base;
    }
};

// A story foe's spells are as strong as he is now, not as he was made; town guards do not cut a whole raid down in ten
// seconds; and one who is to get away does not die of the last blow. Map threads: reads only.
class PersonalJourneyFoes : public UnitScript
{
public:
    PersonalJourneyFoes() : UnitScript("PersonalJourneyFoes", true, { UNITHOOK_ON_DAMAGE, UNITHOOK_MODIFY_SPELL_DAMAGE_TAKEN,
                                                                      UNITHOOK_MODIFY_PERIODIC_DAMAGE_AURAS_TICK, UNITHOOK_ON_UNIT_DEATH }) { }

    // whoever was hunted counts by their name, not only those set out for the task: see FallenCount
    void OnUnitDeath(Unit* unit, Unit* /*killer*/) override
    {
        Creature* c = unit && g_cfg.enabled ? unit->ToCreature() : nullptr;
        if (!c || c->IsPet() || c->IsControlledByPlayer() || c->GetMap()->Instanceable())
            return;
        Player* by = c->GetLootRecipient();
        if (!by || (by->GetSession()->IsBot() && !by->GetGroup()))
            return;
        std::lock_guard<std::mutex> lock(g_fallenLock);
        g_fallen.push_back({ by->GetGUID().GetCounter(), c->GetGUID(), c->GetEntry(), uint16(c->GetMapId()), c->GetPositionX(), c->GetPositionY() });
    }

    static bool Find(Unit const* u, StoryFoe& f)
    {
        if (!g_storyFoeCount.load(std::memory_order_relaxed) || !u || !u->IsCreature())
            return false;
        std::shared_lock lock(g_foeLock);
        auto it = g_storyFoes.find(u->GetGUID());
        if (it == g_storyFoes.end())
            return false;
        f = it->second;
        return true;
    }

    void ModifySpellDamageTaken(Unit*, Unit* attacker, int32& damage, SpellInfo const*) override
    {
        if (StoryFoe f; damage > 0 && Find(attacker, f))
            damage = std::max<int32>(1, int32(damage * f.spell));
    }

    void ModifyPeriodicDamageAurasTick(Unit*, Unit* attacker, uint32& damage, SpellInfo const*) override
    {
        if (StoryFoe f; damage > 0 && Find(attacker, f))
            damage = std::max<uint32>(1, uint32(damage * f.spell));
    }

    void OnDamage(Unit* attacker, Unit* victim, uint32& damage) override
    {
        StoryFoe f;
        if (!damage || !Find(victim, f))
            return;
        if (attacker && attacker->IsCreature() && !attacker->GetCharmerOrOwnerPlayerOrPlayerItself())
            damage = std::max<uint32>(1, uint32(damage * f.guard));
        if (f.flees && damage >= victim->GetHealth())
            damage = victim->GetHealth() > 1 ? victim->GetHealth() - 1 : 0;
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
            { "choose", HandleChoose, SEC_PLAYER, Console::No },
            { "way", HandleWay, SEC_PLAYER, Console::No },
            { "title", HandleTitle, SEC_PLAYER, Console::No },
            { "renown", HandleRenown, SEC_PLAYER, Console::No },
            { "saga",   HandleSaga,   SEC_PLAYER, Console::No },
            { "replan", HandleReplan, SEC_PLAYER, Console::No },
            { "restart", HandleRestart, SEC_PLAYER, Console::No },
            { "answer", HandleAnswer, SEC_PLAYER, Console::No },
            { "world",  HandleWorld,  SEC_PLAYER, Console::No },
            { "event",  HandleEvent,  SEC_GAMEMASTER, Console::No },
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
    static bool HandleDecline(ChatHandler* handler, Optional<Acore::ChatCommands::Tail> title)
    {
        JPlayer* jp = Of(handler);
        // the quest window named which: a favour on offer goes, the saga's task stays
        std::string const named = title ? std::string(*title) : std::string();
        if (jp && !named.empty())
            for (JQuest const& q : jp->sides)
                if (!q.taken && q.title == named)
                {
                    Player* p = handler->GetSession()->GetPlayer();
                    ReleaseSide(*jp, p->GetGUID().GetCounter(), q.shell);
                    PlayerAccess::Marks(p);
                    handler->SendSysMessage("|cffe6c35c[Journey]|r Not that favour, then.");
                    return true;
                }
        if (!jp || !jp->enabled || (jp->state != S_OFFERED && jp->state != S_PENDING))
            return true;
        // one of two ways put back: the hero is still choosing (walking away lets both lapse)
        if (jp->alt.shell && (named.empty() || named == jp->q.title || named == jp->alt.title))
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

    // .journey choose 1|2: the hero's answer to the saga's question
    static bool HandleChoose(ChatHandler* handler, uint32 which)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        if (!SagaChoose(p, which))
            handler->SendSysMessage("|cffe6c35c[Journey]|r There is no choice to make right now.");
        else
            handler->SendSysMessage("|cffe6c35c[Journey]|r So be it. The story goes on from there.");
        return true;
    }

    // .journey way 1|2: which of the quest giver's two ways the hero takes
    // .journey title [n]: the titles the hero was given, and which one they bear (0: none)
    static bool HandleTitle(ChatHandler* handler, Optional<uint32> which)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        Titles& t = g_titles[p->GetGUID().GetCounter()];
        if (t.list.empty())
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Nobody has given you a title yet.");
            return true;
        }
        if (which)
        {
            if (*which > t.list.size())
                return true;
            t.active = *which ? t.list[*which - 1] : std::string();
            CharacterDatabase.Execute("UPDATE `character_personal_journey_titles` SET `active` = (`title` = '{}') WHERE `guid` = {}",
                                      Esc(t.active), p->GetGUID().GetCounter());
            TellTitle(p);
            SendTitles(p);
            handler->SendSysMessage("|cffe6c35c[Journey]|r " + (t.active.empty() ? std::string("You bear no title now.") : "You now bear the title |cffffd100" + t.active + "|r."));
            return true;
        }
        for (size_t i = 0; i < t.list.size(); ++i)
            handler->SendSysMessage("|cffe6c35c[Journey]|r " + std::to_string(i + 1) + ". " + t.list[i] + (t.list[i] == t.active ? " |cffffd100(borne)|r" : ""));
        handler->SendSysMessage("|cffe6c35c[Journey]|r |cffffd100.journey title <number>|r to bear one, 0 for none.");
        return true;
    }

    // .journey renown: how well the lands know the hero
    static bool HandleRenown(ChatHandler* handler)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        auto it = g_renown.find(p->GetGUID().GetCounter());
        if (it == g_renown.end() || it->second.empty())
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r No land knows your name yet.");
            return true;
        }
        std::vector<std::pair<uint32, uint32>> list(it->second.begin(), it->second.end());
        std::sort(list.begin(), list.end(), [](auto const& a, auto const& b) { return a.second > b.second; });
        for (auto const& [zone, pts] : list)
            if (!AreaName(zone).empty())
                handler->SendSysMessage("|cffe6c35c[Journey]|r " + AreaName(zone) + ": " + TierName(TierOf(pts)) + " (" + std::to_string(pts) + ")");
        return true;
    }

    static bool HandleWay(ChatHandler* handler, uint32 which)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        if (!PickWay(p, which))
            handler->SendSysMessage("|cffe6c35c[Journey]|r Nobody is waiting for your answer right now.");
        else
            handler->SendSysMessage("|cffe6c35c[Journey]|r So be it. They tell you what is needed.");
        return true;
    }

    // .journey saga: where the hero's saga stands
    static bool HandleSaga(ChatHandler* handler)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        Saga const& s = g_sagas[p->GetGUID().GetCounter()];
        if (!g_sc.on || s.title.empty())
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Your saga has not begun yet.");
            return true;
        }
        handler->SendSysMessage("|cffe6c35c[Journey]|r Saga " + std::to_string(s.no) + ": |cffffd100" + s.title + "|r. " + s.thread);
        if (s.plot.veiled && s.actNo < SagaLen(s))
            handler->SendSysMessage("|cffe6c35c[Journey]|r Who is behind it, nobody can say yet.");
        else if (!s.villain.empty())
            handler->SendSysMessage("|cffe6c35c[Journey]|r Behind it: " + Named(p, s.villain, true) + " At stake: " + Named(p, s.stakes, true));
        if (!s.acts.empty())
        {
            Act const& a = s.acts.front();
            handler->SendSysMessage("|cffe6c35c[Journey]|r Act " + std::to_string(s.actNo) + " of " + std::to_string(SagaLen(s)) + ": " +
                                    a.title + " - " + Named(p, a.goal, true) + (a.where.empty() ? "" : " (" + a.where + ")"));
            if (!a.steps.empty())
                handler->SendSysMessage("|cffe6c35c[Journey]|r The road ahead: " + Named(p, a.steps, true));
        }
        if (!s.situation.empty())
            handler->SendSysMessage("|cffe6c35c[Journey]|r How things stand: " + Named(p, s.situation.size() > 400 ? "..." + s.situation.substr(s.situation.size() - 400) : s.situation, true));
        if (!s.question.empty())
            handler->SendSysMessage("|cffe6c35c[Journey]|r A choice waits: " + AskOf(s.question) + " (.journey choose 1: " + s.optA +
                                    ", .journey choose 2: " + s.optB + ")");
        return true;
    }

    // A saga planned before its acts were tied to the real world (or one the hero dislikes): plan it again from here.
    static bool HandleReplan(ChatHandler* handler)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled || !g_sc.on)
            return true;
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        if (s.planning || s.deciding)
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Your saga is being written right now; try again in a moment.");
            return true;
        }
        if (!s.title.empty())
            s.past += "\nThe saga \"" + s.title + "\" was set aside. (" + s.thread + ")";
        for (Act const& a : s.acts)
            ClearSky(a.zone);
        s.title.clear();
        s.thread.clear();
        s.acts.clear();
        s.question.clear();
        s.actNo = 1;
        s.actLen = 0;
        s.mains = 0;
        s.written = 0;
        s.climaxTitle.clear();
        s.retryAt = 0;
        SaveSaga(p->GetGUID().GetCounter(), s);
        PlanSaga(p, s);
        handler->SendSysMessage("|cffe6c35c[Journey]|r A new saga is being written for you; your deeds so far stay remembered.");
        return true;
    }

    // .journey restart: the whole tale from its first line, as for a new hero; the hero keeps level, things and standing
    static bool HandleRestart(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp || !jp->enabled || !g_sc.on)
            return true;
        Player* p = handler->GetSession()->GetPlayer();
        ObjectGuid::LowType const guid = p->GetGUID().GetCounter();
        Saga& s = g_sagas[guid];
        if (jp->state == S_ACTIVE)
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Finish or abandon the task you hold first.");
            return true;
        }
        if (s.planning || s.deciding)
        {
            handler->SendSysMessage("|cffe6c35c[Journey]|r Your saga is being written right now; try again in a moment.");
            return true;
        }
        for (Act const& a : s.acts)
            ClearSky(a.zone);
        Release(*jp, guid);
        jp->story.clear();
        jp->arcGiver = jp->arcStep = jp->arcLen = 0;
        jp->lastTypes.clear();
        jp->prep.reset();
        jp->prepReady = false;
        jp->nextTry = 0;
        Save(guid, *jp);
        s = Saga();
        SaveSaga(guid, s);
        PlanSaga(p, s);
        PlayerAccess::Marks(p);
        handler->SendSysMessage("|cffe6c35c[Journey]|r Your tale begins anew, from its first line. You keep your level, your things and your standing.");
        return true;
    }

    // .journey answer <words>: the hero answers the saga's question in their own words
    static bool HandleAnswer(ChatHandler* handler, Acore::ChatCommands::Tail words)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        if (!SagaAnswer(p, std::string(words)))
            handler->SendSysMessage("|cffe6c35c[Journey]|r There is no choice to answer right now.");
        else
            handler->SendSysMessage("|cffe6c35c[Journey]|r You speak, and they weigh your words ...");
        return true;
    }

    // .journey world [begin|next|end|fall|free]: what goes on in the world; the rest for game masters
    static bool HandleWorld(ChatHandler* handler, Optional<Acore::ChatCommands::Tail> what)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (p && g_cfg.enabled)
            WorldCommand(handler, p, what ? Lower(std::string(*what)) : "");
        return true;
    }

    // .journey event [raid|champion|rescue|lost|scouts|worldboss]: one of them here and now, to see it work
    static bool HandleEvent(ChatHandler* handler, Optional<Acore::ChatCommands::Tail> what)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_cfg.enabled)
            return true;
        g_zoneNext.erase(p->GetZoneId());
        handler->SendSysMessage(EventTry(p, "", what ? Lower(std::string(*what)) : "") ? "|cffe6c35c[Event]|r Something is coming; its words are being written."
                                                                                      : "|cffe6c35c[Event]|r Nothing of that kind can happen here (see the log).");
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

bool PersonalJourney_On(Player* p)
{
    auto it = g_players.find(p->GetGUID().GetCounter());
    return g_cfg.enabled && it != g_players.end() && it->second.enabled;
}

std::string PersonalJourney_Hero(Player* p)
{
    return HeroLine(p);
}

std::string PersonalJourney_SagaNow(Player* p)
{
    auto it = g_sagas.find(p->GetGUID().GetCounter());
    if (it == g_sagas.end() || !it->second.no || it->second.title.empty())
        return "";
    Saga const& s = it->second;
    std::string line = "The saga of \"" + s.title + "\": " + s.thread;
    if (!s.acts.empty())
        line += " Now, in act " + std::to_string(s.actNo) + " (\"" + s.acts[0].title + "\"): " + s.acts[0].goal;
    return line;
}

void AddSC_personal_journey()
{
    new PersonalJourneyWorld();
    new PersonalJourneyPlayer();
    new PersonalJourneyServer();
    new PersonalJourneyFoes();
    new PersonalJourneyCommand();
}
