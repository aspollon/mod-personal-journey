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
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "WorldSession.h"

#include <algorithm>
#include <deque>
#include <mutex>
#include <random>
#include <sstream>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    enum JType : uint8 { J_TALK = 0, J_KILL = 1, J_COLLECT = 2, J_TYPES = 3 };
    enum JState : uint8 { S_NONE = 0, S_PENDING = 1, S_OFFERED = 2, S_ACTIVE = 3 };

    struct Config
    {
        bool enabled = true;
        bool hideStandard = true;
        uint32 shellFirst = 9900001;
        uint32 shellsPerType = 300;
        uint32 scanSeconds = 10;
        float offerRadius = 40.0f;
        float huntRadius = 160.0f;
        float talkMin = 120.0f;
        float talkMax = 2500.0f;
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
    };

    struct JQuest
    {
        uint8 type = J_TALK;
        uint32 shell = 0;
        uint32 giver = 0, ender = 0, target = 0, count = 0, zone = 0;
        std::string title, text, objective, progress, done;
    };

    struct JPlayer
    {
        bool enabled = false;
        uint8 state = S_NONE;
        JQuest q;
        std::deque<std::string> story;   // the last quests, one line each, newest last
        time_t nextTry = 0, offeredAt = 0;
        uint32 lastGiver = 0, genId = 0, offerMap = 0;
        float offerX = 0, offerY = 0;
        // what the pending generation chose from
        uint32 pGiver = 0;
        std::string pGiverName;
        std::vector<Choice> pChoices;
    };

    struct Spot { uint16 map; float x, y, z; uint32 entry; };

    struct Done { ObjectGuid::LowType guid; uint32 genId; bool ok; std::string text; };

    std::unordered_map<ObjectGuid::LowType, JPlayer> g_players;       // world thread
    std::unordered_map<uint32, ObjectGuid::LowType> g_shellOwner;     // world thread
    std::vector<Spot> g_givers;                                       // every quest giver spawn
    std::unordered_map<uint32, std::vector<uint32>> g_loot;           // loot id -> common plain items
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

    bool IsShell(uint32 id) { return id >= g_cfg.shellFirst && id < g_cfg.shellFirst + g_cfg.shellsPerType * J_TYPES; }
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
            { 4, 2, 4 },   // villager: talk, kill, collect
            { 2, 6, 1 },   // guard
            { 3, 3, 3 },   // trainer
            { 4, 1, 4 },   // merchant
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

    struct PreyCheck
    {
        Player* p; float r;
        bool operator()(Creature* c) const
        {
            CreatureTemplate const* t = c->GetCreatureTemplate();
            if (!c->IsAlive() || !c->IsHostileTo(p) || c->IsCritter() || c->IsPet() || c->IsTotem() || c->IsGuardian())
                return false;
            if (t->rank != CREATURE_ELITE_NORMAL || t->type == CREATURE_TYPE_CRITTER || t->type == CREATURE_TYPE_NOT_SPECIFIED)
                return false;
            int32 d = int32(c->GetLevel()) - int32(p->GetLevel());
            return d >= -4 && d <= 2 && p->IsWithinDist(c, r);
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

    std::vector<Choice> HuntChoices(Player* p)
    {
        std::list<Creature*> found;
        PreyCheck check{ p, g_cfg.huntRadius };
        Acore::CreatureListSearcher<PreyCheck> searcher(p, found, check);
        Cell::VisitObjects(p, searcher, g_cfg.huntRadius);
        std::vector<Choice> out;
        for (Creature* c : found)
        {
            if (std::any_of(out.begin(), out.end(), [&](Choice const& o) { return o.entry == c->GetEntry(); }))
                continue;
            out.push_back({ c->GetEntry(), 0, c->GetName(), "" });
            if (out.size() >= 6)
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
                out.push_back({ item, c.entry, i->Name1, c.name });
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

    // ---- the words -------------------------------------------------------------------------------------------

    std::string Line(std::string const& text, char const* key)
    {
        std::istringstream in(text);
        std::string line, k = Lower(key);
        while (std::getline(in, line))
        {
            std::string l = line;
            while (!l.empty() && (l[0] == '*' || l[0] == ' ' || l[0] == '-' || l[0] == '#'))
                l.erase(0, 1);
            if (Lower(l).rfind(k + ":", 0) != 0)
                continue;
            std::string v = l.substr(k.size() + 1);
            while (!v.empty() && (v[0] == ' ' || v[0] == '*' || v[0] == '"'))
                v.erase(0, 1);
            while (!v.empty() && (v.back() == ' ' || v.back() == '*' || v.back() == '"' || v.back() == '\r'))
                v.pop_back();
            return v;
        }
        return "";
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
            default: s << "The task: bring back things these creatures carry. Choose what:\n"; break;
        }
        for (size_t i = 0; i < choices.size(); ++i)
        {
            s << (i + 1) << ". " << choices[i].name;
            if (type == J_TALK) s << " in " << choices[i].where;
            if (type == J_COLLECT) s << " (carried by " << choices[i].where << ")";
            s << "\n";
        }
        s << "Make it fit the giver's role and, if there is one, continue their story. Reply with exactly these lines and"
             " nothing else:\n"
             "PICK: <number from the list>\n"
             "TITLE: <title, at most 6 words>\n"
             "TEXT: <what the quest giver says to the hero, 2 to 4 sentences>\n"
             "OBJECTIVE: <one short sentence: what the hero must do>\n"
             "PROGRESS: <one sentence the quest giver says if the hero returns before it is done>\n"
             "DONE: <one or two sentences said when the hero completes it"
          << (type == J_TALK ? ", spoken by the person who receives the message" : ", spoken by the quest giver") << ">\n";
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
        uint32 first = g_cfg.shellFirst + type * g_cfg.shellsPerType;
        for (uint32 id = first; id < first + g_cfg.shellsPerType; ++id)
            if (!g_shellOwner.count(id) && sObjectMgr->GetQuestTemplate(id))
                return id;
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
        return int32(type == J_TALK ? m * 2 / 3 : m);
    }

    // Writes the character's quest into his shell and tells his client. World thread.
    void Apply(Player* p, JQuest const& j)
    {
        Quest const* q = sObjectMgr->GetQuestTemplate(j.shell);
        if (!q)
            return;
        QuestAccess::Of(q)->Fill(j, MoneyFor(p, j.type));
        Quest* m = const_cast<Quest*>(q);
        if (j.type == J_KILL)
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
        Relate(j.giver, j.ender, j.shell, true);
        p->PlayerTalkClass->SendQuestQueryResponse(q);
        PlayerAccess::Marks(p);
    }

    void Release(JPlayer& jp)
    {
        if (jp.q.shell)
        {
            Relate(jp.q.giver, jp.q.ender, jp.q.shell, false);
            g_shellOwner.erase(jp.q.shell);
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
        uint8 state = jp.state == S_ACTIVE ? S_ACTIVE : S_NONE;
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey` (`guid`, `enabled`, `state`, `type`, `shell`, "
                                  "`giver`, `ender`, `target`, `count`, `zone`, `title`, `text`, `objective`, `progress`, `done`, `story`) "
                                  "VALUES ({}, {}, {}, {}, {}, {}, {}, {}, {}, {}, '{}', '{}', '{}', '{}', '{}', '{}')",
                                  guid, jp.enabled ? 1 : 0, state, q.type, state == S_ACTIVE ? q.shell : 0, q.giver, q.ender,
                                  q.target, q.count, q.zone, Esc(q.title), Esc(q.text), Esc(q.objective), Esc(q.progress),
                                  Esc(q.done), Esc(story));
    }

    void Load(Player* p)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        JPlayer& jp = g_players[guid];
        jp = JPlayer();
        QueryResult r = CharacterDatabase.Query("SELECT `enabled`, `state`, `type`, `shell`, `giver`, `ender`, `target`, `count`, "
                                                "`zone`, `title`, `text`, `objective`, `progress`, `done`, `story` "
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
        Apply(p, q);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r " + jp.pGiverName + " has something to ask of you.");
    }

    // The model's answer (or none) turned into the quest. World thread.
    void Finish(Player* p, JPlayer& jp, bool ok, std::string const& text)
    {
        if (jp.pChoices.empty())
        {
            jp.state = S_NONE;
            return;
        }
        uint32 pick = 1;
        JQuest q;
        if (ok)
        {
            pick = uint32(std::atoi(Line(text, "PICK").c_str()));
            q.title = Line(text, "TITLE");
            q.text = Line(text, "TEXT");
            q.objective = Line(text, "OBJECTIVE");
            q.progress = Line(text, "PROGRESS");
            q.done = Line(text, "DONE");
        }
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
        else
        {
            q.ender = jp.pGiver;
            q.target = c.entry;
            q.count = q.type == J_KILL ? Rand(5, 9) : Rand(4, 7);
        }
        if (q.title.size() > 60)
            q.title.resize(60);
        Fallback(q, q.type, jp.pGiverName, c);
        Offer(p, jp, q);
    }

    void Start(Player* p, JPlayer& jp)
    {
        time_t now = GameTime::GetGameTime().count();
        Creature* giver = FindGiver(p, jp.lastGiver);
        if (!giver)
        {
            jp.nextTry = now + g_cfg.scanSeconds;
            return;
        }
        Role role = RoleOf(giver->GetCreatureTemplate());
        std::vector<Choice> prey = HuntChoices(p);
        std::vector<Choice> kinds[J_TYPES] = { VisitChoices(p, giver->GetEntry()), prey, GatherChoices(prey) };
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
        jp.pGiver = giver->GetEntry();
        jp.pGiverName = giver->GetName();
        jp.pChoices = kinds[type];
        jp.state = S_PENDING;
        uint32 gen = ++jp.genId;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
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
                    Release(jp);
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

    void LoadWorldData()
    {
        g_givers.clear();
        for (auto const& [spawnId, data] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(data.id);
            if (t && (t->npcflag & UNIT_NPC_FLAG_QUESTGIVER) && !(t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER))
                g_givers.push_back({ data.mapid, data.posX, data.posY, data.posZ, data.id });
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
        g_shellOwner.clear();
        if (QueryResult r = CharacterDatabase.Query("SELECT `guid`, `shell` FROM `character_personal_journey` WHERE `state` = 3 AND `shell` <> 0"))
        {
            do
            {
                Field* f = r->Fetch();
                g_shellOwner[f[1].Get<uint32>()] = f[0].Get<uint32>();
            } while (r->NextRow());
        }
        LOG_INFO("server.loading", ">> Personal Journey: {} quest givers to visit, {} loot tables to gather from, {} shells lent.",
                 g_givers.size(), g_loot.size(), g_shellOwner.size());
    }

    void LoadConfig()
    {
        g_cfg.enabled = sConfigMgr->GetOption<bool>("PersonalJourney.Enable", true);
        g_cfg.hideStandard = sConfigMgr->GetOption<bool>("PersonalJourney.HideStandardQuests", true);
        g_cfg.shellFirst = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellFirstId", 9900001);
        g_cfg.shellsPerType = sConfigMgr->GetOption<uint32>("PersonalJourney.ShellsPerKind", 300);
        g_cfg.scanSeconds = std::max<uint32>(3, sConfigMgr->GetOption<uint32>("PersonalJourney.ScanSeconds", 10));
        g_cfg.offerRadius = sConfigMgr->GetOption<float>("PersonalJourney.GiverRange", 40.0f);
        g_cfg.huntRadius = sConfigMgr->GetOption<float>("PersonalJourney.HuntRange", 160.0f);
        g_cfg.talkMin = sConfigMgr->GetOption<float>("PersonalJourney.VisitMinDistance", 120.0f);
        g_cfg.talkMax = sConfigMgr->GetOption<float>("PersonalJourney.VisitMaxDistance", 2500.0f);
        g_cfg.declineSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.DeclineCooldown", 60);
        g_cfg.offerSeconds = sConfigMgr->GetOption<uint32>("PersonalJourney.OfferLifetime", 900);
        g_cfg.moneyPerLevel = sConfigMgr->GetOption<uint32>("PersonalJourney.CopperPerLevel", 40);
        g_cfg.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.MaxTokens", 450);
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
    }

private:
    uint32 _timer = 0;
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
            Load(player);
    }

    void OnPlayerLogout(Player* player) override
    {
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end())
            return;
        if (it->second.state == S_ACTIVE)
            Relate(it->second.q.giver, it->second.q.ender, it->second.q.shell, false);   // the shell stays his
        else
            Release(it->second);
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
            return it != g_shellOwner.end() && it->second == player->GetGUID().GetCounter();
        }
        return !(g_cfg.enabled && g_cfg.hideStandard && Journeying(player));
    }

    void OnPlayerQuestAccept(Player* player, Quest const* quest) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.q.shell != quest->GetQuestId())
            return;
        it->second.state = S_ACTIVE;
        Save(it->first, it->second);
    }

    void OnPlayerQuestAbandon(Player* player, uint32 questId) override
    {
        if (!IsShell(questId))
            return;
        auto it = g_players.find(player->GetGUID().GetCounter());
        if (it == g_players.end() || it->second.q.shell != questId)
            return;
        Release(it->second);   // dropping it is turning it down: a new one comes after a while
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
            return;
        JPlayer& jp = it->second;
        jp.story.push_back(jp.q.title + ": " + jp.q.objective);
        while (jp.story.size() > 6)
            jp.story.pop_front();
        Release(jp);
        jp.nextTry = GameTime::GetGameTime().count() + 4;   // the next chapter follows soon, often from the same hands
        jp.lastGiver = 0;
        Save(it->first, jp);
    }

    void OnPlayerQuestComputeXP(Player* player, Quest const* quest, uint32& xp) override
    {
        if (!IsShell(quest->GetQuestId()))
            return;
        QuestXPEntry const* row = sQuestXPStore.LookupEntry(player->GetLevel());
        uint32 base = row ? row->Exp[ShellType(quest->GetQuestId()) == J_TALK ? 4 : 5] : player->GetLevel() * 50;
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
        return true;
    }

    static bool HandleOff(ChatHandler* handler)
    {
        JPlayer* jp = Of(handler);
        if (!jp)
            return true;
        if (jp->state != S_ACTIVE)
            Release(*jp);
        jp->enabled = false;
        Save(handler->GetSession()->GetPlayer()->GetGUID().GetCounter(), *jp);
        handler->SendSysMessage("|cffe6c35c[Journey]|r The usual tasks are back. A journey task you hold stays in your log.");
        PlayerAccess::Marks(handler->GetSession()->GetPlayer());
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
        Release(*jp);
        jp->nextTry = 0;
        PlayerAccess::Marks(handler->GetSession()->GetPlayer());
        handler->SendSysMessage("|cffe6c35c[Journey]|r Someone near you will think of something else.");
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
    new PersonalJourneyCommand();
}
