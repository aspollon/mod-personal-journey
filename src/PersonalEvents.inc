    // ---- world events (included into PersonalJourney.cpp's namespace) ---------------------------------------
    // Now and then something happens where a journeying hero is - in his zone, fitting what lives there and what his
    // saga is about: a raid on the village by the creatures around, a champion of theirs abroad, a captive to free, a
    // lost traveller, a feast. Public: everyone near takes part (the task lands in their quest log, marked on the map),
    // the creatures are temporary and nothing is written into the world. The module offers what is possible here; the
    // language model chooses what fits the story and writes the words. Only while the hero has a task in hand and the
    // next is already written, so an event never stands in the story's way.

    enum EvType : uint8 { E_RAID = 0, E_CHAMPION, E_RESCUE, E_LOST, E_FEAST, E_WORLDBOSS, E_SCOUTS, E_FREE, E_TYPES };   // E_FREE: a place a foe holds (PersonalWorld.inc)
    char const* const EvTypeName[E_TYPES] = { "raid", "champion", "rescue", "lost", "feast", "worldboss", "scouts", "free" };
    constexpr uint32 CreditDeed = 9909901;   // a foe of the event slain (the quest counts them)
    constexpr uint32 CreditGoal = 9909902;   // the event's goal: its leader slain, the captive or traveller reached, a dance

    struct EvCfg
    {
        bool on = true;
        uint32 chance = 4;            // percent a minute, while all is ready
        uint32 playerCooldown = 2700; // seconds between two events around one hero
        uint32 zoneCooldown = 1800;   // and in one zone
        uint32 first = 9909001, shells = 30;
        uint32 maxFoes = 24;          // (an older setting, kept for who set it)
        uint32 raidSize = 40;         // a raid's waves together, at most; it grows with the guards and heroes there
        uint32 minutes = 25;          // an event ends after this long, done or not
        uint32 peace = 3600;          // a place cleared stays peaceful this long
        uint32 revenge = 50;          // percent: a choice in the saga brings its foes down on the hero's village
        uint32 worldBoss = 10;        // percent of a max-level hero's events that may be a world boss abroad
    } g_ec;

    struct Group { bool sent = false; uint32 leader = 0; std::string key; std::vector<uint32> entries; uint32 count = 0; float x = 0, y = 0, z = 0; uint32 faction = 0, family = 0; bool wild = false; };

    struct Event
    {
        uint32 id = 0, shell = 0;
        uint8 type = E_RAID;
        uint16 map = 0;
        uint32 zone = 0, instance = 0;
        float cx = 0, cy = 0, cz = 0;   // the village, or the spot
        float sx = 0, sy = 0, sz = 0;   // where foes come from / where the captive or traveller is
        std::vector<uint32> foes;
        uint32 leader = 0, friendEntry = 0, repFaction = 0;
        std::vector<uint32> keepers;   // who walks the place once it is won back: its guards, else its plain folk
        std::string place, foeName, alert, title, text, objective, done;
        uint32 waves = 0, perWave = 0, need = 0;
        std::set<ObjectGuid> mobs, folk, fallen;   // fallen: deaths already credited, whoever dealt them
        ObjectGuid leaderGuid, friendGuid;
        bool leaderOut = false, reached = false, started = false, success = false, wild = false;
        time_t until = 0;
        std::set<ObjectGuid::LowType> members, rewarded;
        ObjectGuid::LowType hero = 0;
        uint8 level = 1;
        bool arc = false;              // part of the trouble that grows over the land
        uint32 hold = 0;               // the place it is about, when a foe holds it
        uint32 slain = 0;
        time_t nextWave = 0;
        std::set<ObjectGuid::LowType> helped;   // who took part, for the thanks
    };
    std::map<uint32, Event> g_events;            // world thread
    struct PendingRaid { time_t at; ObjectGuid::LowType hero; std::string why; Group group; bool arc; };
    std::vector<PendingRaid> g_pendingRaids;
    uint32 g_nextEvent = 1, g_nextEvShell = 0;
    std::unordered_map<uint32, time_t> g_zoneNext;
    std::unordered_map<ObjectGuid::LowType, time_t> g_heroNext;
    struct EvText { uint32 id; bool ok; std::string text; };
    std::mutex g_evLock;
    std::vector<EvText> g_evTexts;

    std::string const EventSchema = R"({"type":"object","properties":{"type":{"type":"string","enum":["raid","champion","rescue","lost","worldboss","scouts"]},)"
        R"("foe":{"type":"string"},"alert":{"type":"string"},"title":{"type":"string"},"text":{"type":"string"},)"
        R"("objective":{"type":"string"},"done":{"type":"string"}},"required":["type","alert","title","text","objective","done"]})";

    struct EvQuest : Quest
    {
        static EvQuest* Of(Quest const* q) { return static_cast<EvQuest*>(const_cast<Quest*>(q)); }
        void Set(Event const& e, int32 money)
        {
            Title = e.title;
            Details = e.text;
            Objectives = e.objective;
            OfferRewardText = e.done;
            RequestItemsText.clear();
            CompletedText.clear();
            ZoneOrSort = int32(e.zone);
            RewardMoney = money;
            RequiredNpcOrGoCount[0] = e.need;
            RequiredNpcOrGo[1] = e.type == E_SCOUTS ? 0 : int32(CreditGoal);   // scouts have no leader to slay
            RequiredNpcOrGoCount[1] = e.type == E_SCOUTS ? 0 : 1;
            ObjectiveText[0] = e.need ? (e.foeName.empty() ? std::string("Foes driven off") : e.foeName + " driven off") : "";
            ObjectiveText[1] = e.type == E_SCOUTS ? "" : e.type == E_FREE ? "Their captain slain" : e.type == E_RAID ? "Their leader slain" : e.type == E_CHAMPION || e.type == E_WORLDBOSS ? e.foeName + " slain" :
                               e.type == E_RESCUE ? "The captive freed" : e.type == E_LOST ? "The traveller found" : "Danced with the folk";
            for (uint32 i = 0; i < QUEST_REPUTATIONS_COUNT; ++i)
            {
                RewardFactionId[i] = 0;
                RewardFactionValueId[i] = 0;
                RewardFactionValueIdOverride[i] = 0;
            }
            if (e.repFaction)
            {
                RewardFactionId[0] = e.repFaction;
                RewardFactionValueId[0] = e.type == E_LOST || e.type == E_SCOUTS ? 4 : 5;
            }
        }
    };

    bool IsEventShell(uint32 id) { return id >= g_ec.first && id < g_ec.first + g_ec.shells; }

    uint32 RepFactionOf(Creature const* c)
    {
        FactionTemplateEntry const* ft = sFactionTemplateStore.LookupEntry(c->GetFaction());
        FactionEntry const* f = ft ? sFactionStore.LookupEntry(ft->faction) : nullptr;
        return f && f->reputationListID >= 0 ? f->ID : 0;
    }

    // what a band of creatures is called: a humanoid's people ("Defias Pillager" -> Defias), a beast's kind
    // ("Timber Wolf" -> Wolf)
    std::string BandOf(Creature const* c)
    {
        std::string n = c->GetName();
        CreatureTemplate const* t = c->GetCreatureTemplate();
        if (t->type == CREATURE_TYPE_BEAST)
        {
            size_t sp = n.rfind(' ');
            return sp == std::string::npos ? n : n.substr(sp + 1);
        }
        std::string first = n.substr(0, n.find(' '));
        static char const* const plain[] = { "Young", "Elder", "Large", "Small", "Greater", "Lesser", "Mangy", "Rabid", "Old",
                                             "Giant", "Frenzied", "Starving", "Feral", "Wild" };
        for (char const* w : plain)
            if (first == w)
            {
                size_t sp = n.find(' ');
                return sp == std::string::npos ? n : n.substr(sp + 1, n.find(' ', sp + 1) - sp - 1);
            }
        return first.size() >= 3 ? first : n;
    }

    TempSummon* Summon(Map* m, uint32 entry, float x, float y, float z, uint32 seconds)
    {
        Position at(x, y, z, 0.0f);   // looked at before (OpenGround, FindOpen, BesideOf)
        TempSummon* s = m->SummonCreature(entry, at, nullptr, seconds * IN_MILLISECONDS);
        if (s)
            PlainFight(s);
        return s;
    }

    // the land's mood for the model: its climate, the season, the hour - things to build a reason on
    std::string Mood(uint32 zone)
    {
        std::ostringstream o;
        tm t = Acore::Time::TimeBreakdown(GameTime::GetGameTime().count());
        static char const* const seasons[] = { "winter", "winter", "spring", "spring", "spring", "summer", "summer", "summer", "autumn",
                                               "autumn", "autumn", "winter" };
        o << "It is " << seasons[t.tm_mon % 12] << ", "
          << (t.tm_hour < 5 || t.tm_hour >= 22 ? "deep in the night" : t.tm_hour < 8 ? "early morning" : t.tm_hour < 12 ? "morning"
              : t.tm_hour < 17 ? "afternoon" : t.tm_hour < 20 ? "evening" : "nightfall");
        if (WeatherData const* w = WeatherMgr::GetWeatherData(zone))
        {
            uint32 rain = 0, snow = 0, storm = 0;
            for (auto const& c : w->data)
            {
                rain = std::max(rain, c.rainChance);
                snow = std::max(snow, c.snowChance);
                storm = std::max(storm, c.stormChance);
            }
            o << (snow >= 20 ? "; a land of snow and cold" : storm >= 20 ? "; a dry land of sand and dust storms"
                  : rain >= 30 ? "; a wet, rainy land" : "");
        }
        o << ".\n";
        return o.str();
    }

    // a foe of the event, made for the strongest hero there: 0 ordinary, 1 hard, 5 for a group
    TempSummon* Foe(Event const& e, Map* m, uint32 entry, Position const& at, uint32 seconds, uint32 size = 0)
    {
        return PutFoe(m, entry, at, seconds, uint8(std::min<uint32>(e.level + (size >= 5 ? 2 : size ? 1 : 0), 63)), int32(size));
    }

    // the strongest of a band that may lead it: a named elite or rare of the same people, near the hero's strength -
    // a dungeon's boss too (he keeps his loot; a hard fight earns it)
    uint32 LeaderFor(Group const& g, uint8 level)
    {
        // a band that is some villain's own is led by him or one like him (VanCleef the Defias, though his name does not say so)
        std::vector<uint32> named;
        for (Villain const& v : g_villains)
            if (std::any_of(v.band.begin(), v.band.end(), [&g](uint32 b) { return std::find(g.entries.begin(), g.entries.end(), b) != g.entries.end(); }))
                named.push_back(v.entry);
        if (!named.empty())
            return named[Rand(0, uint32(named.size()) - 1)];
        std::string key = Lower(g.key);
        uint32 best = 0, bestLevel = 0;
        for (auto const& [entry, t] : *sObjectMgr->GetCreatureTemplates())
        {
            if ((t.rank != CREATURE_ELITE_ELITE && t.rank != CREATURE_ELITE_RAREELITE && t.rank != CREATURE_ELITE_RARE) ||
                t.maxlevel + 2 < level || t.minlevel > uint32(level) + 6)
                continue;
            // a pack is led by a named beast of its kind, whatever its name; a people by one of their own
            if (g.family ? (t.type != CREATURE_TYPE_BEAST || t.family != g.family)
                         : (t.faction != g.faction || Lower(t.Name).find(key) == std::string::npos))
                continue;
            if (t.maxlevel > bestLevel || (t.maxlevel == bestLevel && Rand(0, 1)))
            {
                best = entry;
                bestLevel = t.maxlevel;
            }
        }
        return best;
    }

    // One of the mighty abroad: the world's own (Azuregos, Kazzak, the green dragons, Kruul) or a dungeon's master out of
    // his halls. He comes as strong as a group of the hero's level can bear: nobody has to be 55 for it.
    uint32 WorldBossFor(uint8 level)
    {
        static std::vector<uint32> const great = { 6109, 12397, 14887, 14888, 14889, 14890, 18338, 412, 448 };
        std::vector<uint32> can;
        for (uint32 e : great)
            if (sObjectMgr->GetCreatureTemplate(e))
                can.push_back(e);
        for (Boss const& b : g_bosses)
            if (level + 6 >= b.minLevel && level <= b.maxLevel + 10)
                can.push_back(b.entry);
        return can.empty() ? 0 : can[Rand(0, can.size() - 1)];
    }

    // what lives around the hero, what friendly folk stand near, where the village is
    struct Survey { std::vector<Group> groups; float tx = 0, ty = 0, tz = 0; uint32 townFolk = 0, townFaction = 0, guardsThere = 0;
                    std::vector<uint32> citizens, guards; std::string place; };

    Survey Look(Player* p)
    {
        Survey s;
        std::list<Unit*> units;
        Acore::AnyUnitInObjectRangeCheck check(p, 250.0f);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(p, units, check);
        Cell::VisitObjects(p, searcher, 250.0f);
        std::map<std::string, Group> bands;
        std::map<uint32, uint32> factions;
        std::vector<Creature*> square;
        for (Unit* u : units)
        {
            Creature* c = u->ToCreature();
            if (!c || c->IsPet() || c->IsSummon() || c->IsTotem() || c->IsTrigger() || c->IsCritter())
                continue;
            CreatureTemplate const* t = c->GetCreatureTemplate();
            bool beast = t->type == CREATURE_TYPE_BEAST;
            if (c->IsHostileTo(p) || (beast && !c->IsFriendlyTo(p)))
            {
                if (t->rank != CREATURE_ELITE_NORMAL || c->GetLevel() + 6 < p->GetLevel() || c->GetLevel() > p->GetLevel() + 4)
                    continue;
                Group& g = bands[BandOf(c)];
                g.key = BandOf(c);
                if (std::find(g.entries.begin(), g.entries.end(), c->GetEntry()) == g.entries.end())
                    g.entries.push_back(c->GetEntry());
                g.faction = t->faction;
                g.family = beast ? std::max<uint32>(t->family, 1) : 0;
                g.wild = g.wild || (beast && !c->IsHostileTo(p));
                g.x += c->GetPositionX();
                g.y += c->GetPositionY();
                g.z += c->GetPositionZ();
                ++g.count;
            }
            else if (t->type == CREATURE_TYPE_HUMANOID && c->IsFriendlyTo(p) && !LiesDead(c))
            {
                if (c->IsGuard() || HasAny(Lower(t->Name), { "guard", "mountaineer", "sentinel", "grunt", "deathguard", "defender", "militia", "brave" }))
                    ++s.guardsThere;
                bool service = c->HasNpcFlag(UNIT_NPC_FLAG_QUESTGIVER) || c->HasNpcFlag(UNIT_NPC_FLAG_VENDOR_MASK) ||
                               c->HasNpcFlag(UNIT_NPC_FLAG_INNKEEPER) || c->HasNpcFlag(UNIT_NPC_FLAG_FLIGHTMASTER) ||
                               c->HasNpcFlag(UNIT_NPC_FLAG_TRAINER);
                // indoors (Anvilmar's hall under the mountain) a village has no square to fight on
                if (service && c->IsOutdoors())
                {
                    s.tx += c->GetPositionX();
                    s.ty += c->GetPositionY();
                    s.tz += c->GetPositionZ();
                    ++s.townFolk;
                    square.push_back(c);
                    if (uint32 f = RepFactionOf(c))
                        ++factions[f];
                }
                // trainers, traders and the like are no folk to send out (three priest trainers walked after a raid)
                else if (!service && !c->HasNpcFlag(UNIT_NPC_FLAG_BANKER) && !c->HasNpcFlag(UNIT_NPC_FLAG_AUCTIONEER) &&
                         !c->HasNpcFlag(UNIT_NPC_FLAG_STABLEMASTER) && !c->HasNpcFlag(UNIT_NPC_FLAG_SPIRITHEALER) &&
                         !t->ScriptID && t->AIName.empty() &&
                         std::find(s.citizens.begin(), s.citizens.end(), c->GetEntry()) == s.citizens.end())
                {
                    s.citizens.push_back(c->GetEntry());
                    std::string n = Lower(t->Name);
                    if (c->IsGuard() || n.find("guard") != std::string::npos || n.find("mountaineer") != std::string::npos ||
                        n.find("sentinel") != std::string::npos || n.find("grunt") != std::string::npos ||
                        n.find("watch") != std::string::npos || n.find("defender") != std::string::npos ||
                        n.find("militia") != std::string::npos || n.find("brave") != std::string::npos ||
                        n.find("deathguard") != std::string::npos || n.find("peacekeeper") != std::string::npos)
                        s.guards.push_back(c->GetEntry());
                }
            }
        }
        if (s.townFolk >= 2)
        {
            s.tx /= s.townFolk;
            s.ty /= s.townFolk;
            s.tz /= s.townFolk;
            // the middle of them may be inside a house or in a pond: the one of them nearest to it stands on real ground
            Creature* mid = nullptr;
            float bestOpen = 1e9f;
            for (Creature* c : square)
            {
                float z, d = std::hypot(c->GetPositionX() - s.tx, c->GetPositionY() - s.ty);
                if (!OpenGround(p->GetMap(), c->GetPositionX(), c->GetPositionY(), c->GetPositionZ(), z, 4.0f))
                    d += 200.0f;
                if (d < bestOpen) { bestOpen = d; mid = c; }
            }
            if (mid)
            {
                s.tx = mid->GetPositionX();
                s.ty = mid->GetPositionY();
                s.tz = mid->GetPositionZ();
            }
            uint32 most = 0;
            for (auto const& [f, n] : factions)
                if (n > most)
                {
                    most = n;
                    s.townFaction = f;
                }
        }
        else
            s.townFolk = 0;
        for (auto& [k, g] : bands)
            if (g.count >= 3)
            {
                g.x /= g.count;
                g.y /= g.count;
                g.z /= g.count;
                s.groups.push_back(g);
            }
        s.place = AreaName(p->GetAreaId());
        if (s.place.empty())
            s.place = AreaName(p->GetZoneId());
        return s;
    }

    std::map<uint32, Survey> g_evSurvey;   // what was seen when an event was thought up, until its words come

    uint32 FreeEventShell()
    {
        for (uint32 i = 0; i < g_ec.shells; ++i)
        {
            uint32 id = g_ec.first + (g_nextEvShell++ % g_ec.shells);
            bool used = false;
            for (auto const& [eid, e] : g_events)
                used = used || e.shell == id;
            if (!used && sObjectMgr->GetQuestTemplate(id))
                return id;
        }
        return 0;
    }

    // Plan an event around the hero: what is possible here, for the model to choose from and put in words.
    std::vector<uint32> StoryFoes(Saga const& s);
    bool InNature(uint32 entry);
    std::unordered_map<ObjectGuid::LowType, std::deque<uint8>> g_lastEvents;   // what came last, so that something else comes next
    bool EventTry(Player* p, std::string const& foeHint, std::string const& force = "", Group const* sent = nullptr, bool arc = false)
    {
        if (!g_ec.on || !p || !p->IsInWorld() || p->GetMap()->Instanceable() || p->InBattleground())
            return false;
        AreaTableEntry const* zone = sAreaTableStore.LookupEntry(p->GetZoneId());
        AreaTableEntry const* area = sAreaTableStore.LookupEntry(p->GetAreaId());
        if ((zone && (zone->flags & AREA_FLAG_CAPITAL)) || (area && (area->flags & AREA_FLAG_CAPITAL)))
        {
            LOG_INFO("module", "Personal Journey: no event for {} - {} is a capital.", p->GetName(), zone ? zone->area_name[0] : "the zone");
            return false;   // never in the great cities
        }
        for (auto const& [id, e] : g_events)
            if (e.zone == p->GetZoneId())
                return false;
        uint32 shell = FreeEventShell();
        if (!shell)
        {
            LOG_WARN("module", "Personal Journey: no event for {} - no free event quest ({}..{}); is the events SQL in the world database?",
                     p->GetName(), g_ec.first, g_ec.first + g_ec.shells - 1);
            return false;
        }
        Survey s = Look(p);
        ObjectGuid::LowType const me = p->GetGUID().GetCounter();
        // not only who lives here: those the story sends - the band of the hero's own villain - may come from afar
        if (sent)
            s.groups = { *sent };
        else if (Saga const& sg = g_sagas[me]; !sg.acts.empty() && !sg.plot.veiled)
            if (std::vector<uint32> f = StoryFoes(sg); !f.empty())
            {
                Group g;
                g.sent = true;
                g.entries = f.size() > 4 ? std::vector<uint32>(f.begin(), f.begin() + 4) : f;
                g.key = CreatureName(f.front());
                if (size_t sp = g.key.find(' '); sp != std::string::npos && !InNature(f.front()))
                    g.key = g.key.substr(0, sp);
                g.count = 12;
                CreatureTemplate const* ft = sObjectMgr->GetCreatureTemplate(f.front());
                g.faction = ft ? ft->faction : 0;
                float const a = float(Rand(0, 628)) / 100.0f;   // from somewhere beyond the hills
                g.x = p->GetPositionX() + std::cos(a) * 300.0f;
                g.y = p->GetPositionY() + std::sin(a) * 300.0f;
                g.z = p->GetPositionZ();
                if (std::none_of(s.groups.begin(), s.groups.end(), [&g](Group const& o) { return Lower(o.key) == Lower(g.key); }))
                    s.groups.push_back(g);
            }
        std::vector<std::string> can;
        if (!s.groups.empty() && s.townFolk)
            can.push_back("raid");
        if (!s.groups.empty())
        {
            can.push_back("champion");
            can.push_back("scouts");
            if (!s.citizens.empty())
                can.push_back("rescue");
        }
        if (!s.citizens.empty())
            can.push_back("lost");
        uint32 boss = force == "worldboss" || (force.empty() && p->GetLevel() >= 10 && foeHint.empty() && Rand(1, 100) <= g_ec.worldBoss) ? WorldBossFor(p->GetLevel()) : 0;
        if (boss)
            can = { "worldboss" };   // seldom enough: when he comes, he comes
        LOG_INFO("module", "Personal Journey: event roll for {} in {}: {} kinds of foe, {} townsfolk, village {}; possible: {}.",
                 p->GetName(), zone ? zone->area_name[0] : "?", s.groups.size(), s.citizens.size(), s.townFolk ? "yes" : "no",
                 can.empty() ? std::string("nothing") : std::to_string(can.size()));
        if (can.empty())
            return false;
        if (!foeHint.empty() && force.empty())   // a choice's consequence: the foes come for the village
        {
            if (std::find(can.begin(), can.end(), "raid") == can.end())
                return false;
            can = { "raid" };
        }
        if (!force.empty())
        {
            if (std::find(can.begin(), can.end(), force) == can.end())
                return false;
            can = { force };
        }
        else if (can.size() > 1)   // what came the last two times waits
        {
            std::vector<std::string> other;
            for (std::string const& c : can)
                if (std::none_of(g_lastEvents[me].begin(), g_lastEvents[me].end(), [&c](uint8 k) { return c == EvTypeName[k]; }))
                    other.push_back(c);
            if (!other.empty())
                can = other;
        }
        Event e;
        e.id = g_nextEvent++;
        e.shell = shell;
        e.map = p->GetMapId();
        e.instance = p->GetInstanceId();
        e.zone = p->GetZoneId();
        e.hero = p->GetGUID().GetCounter();
        e.place = s.place;
        e.cx = s.townFolk ? s.tx : p->GetPositionX();
        e.cy = s.townFolk ? s.ty : p->GetPositionY();
        e.cz = s.townFolk ? s.tz : p->GetPositionZ();
        e.repFaction = s.townFaction;
        e.leader = boss;
        e.arc = arc;
        std::ostringstream o;
        o << "You are the storyteller of a living World of Warcraft world. Something is about to happen near " << s.place << " ("
          << AreaName(p->GetZoneId()) << "), where " << p->GetName() << ", " << HeroLine(p) << ", is" << (s.townFolk ? ", by the village" : " in the wilds")
          << ". Everyone near will take part.\n";
        o << SheetLine(p);
        o << Mood(p->GetZoneId());
        if (!s.groups.empty())
        {
            o << "Creatures that roam here:";
            for (Group const& g : s.groups)
                o << " " << g.key << " (" << (g.family ? "beasts, " : "") << (g.sent ? "come from elsewhere, and belong to the hero's saga" : std::to_string(g.count) + " seen") << ");";
            o << "\n";
        }
        Saga const& saga = g_sagas[p->GetGUID().GetCounter()];
        if (!saga.acts.empty())
        {
            // the saga's foe only when it roams within reach: else the model picks it and the event is dropped
            std::string sagaFoe = Lower(saga.acts.front().foe);
            bool here = false;
            for (Group const& g : s.groups)
            {
                std::istringstream words(Lower(g.key));
                for (std::string w; words >> w && !here;)
                    here = w.size() >= 4 && sagaFoe.find(w.size() >= 5 ? w.substr(0, w.size() - 1) : w) != std::string::npos;
            }
            o << "The hero's saga now: \"" << saga.title << "\", its villain " << (saga.plot.veiled ? std::string("not known yet: never name them") : saga.villain.substr(0, 200))
              << "; the act \"" << saga.acts.front().title << "\" - " << saga.acts.front().goal;
            if (here)
                o << " (foe: " << saga.acts.front().foe << ")";
            o << ".\n";
        }
        if (!foeHint.empty())
            o << (arc ? "It is part of the great trouble over this land (" : "It comes of this (") << foeHint << "). Tell it as what follows from that.\n";
        o << "What can happen here (choose one that fits the place and the story). Its cause must be plain and close at hand:"
             " what these very creatures want here (food, land, plunder, revenge, orders), or the hero's saga if its own band comes. No far-off powers, no"
             " curses or relics nobody has heard of, and never a foe that has nothing to do with the one who is said to send it:\n";
        for (std::string const& c : can)
            o << "- " << c << (c == "raid" ? ": a band of the creatures above attacks the village in waves, and at the end their leader comes"
                             : c == "champion" ? ": a strong champion of one of the bands above has come, to be hunted down"
                             : c == "rescue" ? ": someone of the village was dragged off by one of the bands and must be freed"
                             : c == "lost" ? ": a traveller is lost in the wilds nearby and must be found"
                             : c == "worldboss" ? std::string(": a mighty one of legend, ") + sObjectMgr->GetCreatureTemplate(boss)->Name +
                                                  ", has come to this land - a fight for every hero around"
                             : ": a small party of one of the bands above has been seen outside, spying out the village; whoever is near is asked to cut"
                               " them down before they report back - or the whole band will come") << "\n";
        o << "Reply with one JSON object: type (one of the above), foe (for raid, champion, rescue, scouts: the name of one band from the"
             " list, exactly, and the very creatures your title and text tell of; beasts are a pack, a nest or a brood, their leader a great one of their kind, and a captive of theirs"
             " is someone trapped or cornered by them), alert (what everyone sees flash on the screen: at most eight words, like a herald's cry), title"
             " (a quest title), text (two or three sentences: what is happening and why, in the voice of the world, no game terms),"
             " objective (one short line: what to do), done (one or two sentences when it is over, as the folk would say it).";
        e.until = GameTime::GetGameTime().count() + 120;   // the words must come back within two minutes
        uint32 id = e.id;
        g_events[id] = e;
        e.level = p->GetLevel();
        g_events[id].level = e.level;
        g_zoneNext[e.zone] = GameTime::GetGameTime().count() + g_ec.zoneCooldown;
        g_heroNext[e.hero] = GameTime::GetGameTime().count() + g_ec.playerCooldown;
        g_evSurvey[id] = s;   // kept for the answer
        if (!CoaChatBridge::GenerateJson(o.str(), 900, EventSchema, [id](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_evLock);
                g_evTexts.push_back({ id, ok, text });
            }))
        {
            g_events.erase(id);
            g_evSurvey.erase(id);
            return false;
        }
        LOG_INFO("module", "Personal Journey: an event is being thought up near {} ({}): {}.", s.place, p->GetName(),
                 foeHint.empty() ? "by chance" : "revenge");
        return true;
    }

    bool Journeying(Player const* p);

    void Alert(Event const& e, std::string const& text, bool members)
    {
        Map* m = sMapMgr->FindMap(e.map, e.instance);
        if (!m)
            return;
        m->DoForAllPlayers([&](Player* p)
        {
            if (p->GetSession()->IsBot() || (members ? !e.members.count(p->GetGUID().GetCounter()) : p->GetZoneId() != e.zone))
                return;
            p->GetSession()->SendAreaTriggerMessage(text);
            ChatHandler(p->GetSession()).SendSysMessage("|cffff6020" + text + "|r");
        });
    }

    void Mark(Event const& e)
    {
        Lent& l = g_lent[e.shell];
        l.poi.clear();
        auto wma = g_mapArea.find(e.zone);
        if (wma == g_mapArea.end())
            return;
        bool const out = e.type == E_RESCUE || e.type == E_LOST || e.type == E_SCOUTS || e.type == E_CHAMPION;
        float x = out ? e.sx : e.cx, y = out ? e.sy : e.cy;
        float r = e.type == E_LOST ? 60.0f : 35.0f;   // a lost one is only roughly known
        QuestPOI poi(0, 1, e.map, wma->second, 0, 0, 3);
        poi.points = { { int32(x - r), int32(y - r) }, { int32(x + r), int32(y - r) }, { int32(x + r), int32(y + r) }, { int32(x - r), int32(y + r) } };
        l.poi.push_back(poi);
        if (e.need)
        {
            QuestPOI deed(1, 0, e.map, wma->second, 0, 0, 3);
            deed.points = poi.points;
            l.poi.push_back(deed);
        }
    }

    // the words are back: set the event up and let it begin
    void EventBegin(EvText const& t)
    {
        auto it = g_events.find(t.id);
        auto sv = g_evSurvey.find(t.id);
        if (it == g_events.end() || sv == g_evSurvey.end())
            return;
        Event& e = it->second;
        Survey const& s = sv->second;
        Player* hero = ObjectAccessor::FindPlayerByLowGUID(e.hero);
        Map* m = sMapMgr->FindMap(e.map, e.instance);
        std::string text = StripThoughts(t.text);
        std::string type = Lower(JsonField(text, "type")), foe = JsonField(text, "foe");
        e.alert = JsonField(text, "alert");
        e.title = JsonField(text, "title");
        e.text = JsonField(text, "text");
        e.objective = JsonField(text, "objective");
        e.done = JsonField(text, "done");
        if (!t.ok || !hero || !m || e.title.empty() || e.text.empty())
        {
            g_events.erase(it);
            g_evSurvey.erase(sv);
            return;
        }
        uint8 kind = E_TYPES;
        for (uint8 k = 0; k < E_TYPES; ++k)
            if (type == EvTypeName[k])
                kind = k;
        Group const* band = nullptr;
        for (Group const& g : s.groups)
            if (Lower(g.key) == Lower(foe) || (!band && Lower(foe).find(Lower(g.key)) != std::string::npos))
                band = &g;
        // "the Frostmane" for Frostmane Troll: a longer word of the band's name in the foe or in the story
        auto mentions = [](std::string const& hay, Group const& g)
        {
            std::istringstream words(Lower(g.key));
            for (std::string w; words >> w;)
                if (w.size() >= 4 && hay.find(w.size() >= 5 ? w.substr(0, w.size() - 1) : w) != std::string::npos)
                    return true;
            return false;
        };
        for (Group const& g : s.groups)
            if (!band && mentions(Lower(foe), g))
                band = &g;
        for (Group const& g : s.groups)
            if (!band && mentions(Lower(e.title + " " + e.text + " " + e.objective), g))
                band = &g;
        if (!band && s.groups.size() == 1 && s.groups.front().sent)   // they come whatever the words call them
            band = &s.groups.front();
        // the words win over the foe field: a raid told as trolls coming must not send wolves
        {
            std::string const told = Lower(e.title + " " + e.text + " " + e.objective + " " + e.alert);
            Group const* spoken = nullptr;
            uint32 spokenOf = 0;
            for (Group const& g : s.groups)
                if (mentions(told, g))
                {
                    spoken = &g;
                    ++spokenOf;
                }
            if (spokenOf == 1 && band != spoken && !(band && mentions(told, *band)))
            {
                LOG_INFO("module", "Personal Journey: event foe \"{}\" is not who the story tells of; {} come instead.", foe, spoken->key);
                band = spoken;
            }
        }
        // a story about one band must not send another: then no event at all
        if (!band && (kind == E_RAID || kind == E_CHAMPION || kind == E_RESCUE || kind == E_SCOUTS))
        {
            LOG_INFO("module", "Personal Journey: event dropped - the story's foe \"{}\" is none of the creatures here.", foe);
            g_events.erase(it);
            g_evSurvey.erase(sv);
            return;
        }
        if ((kind == E_RAID && (!band || !s.townFolk)) || ((kind == E_CHAMPION || kind == E_RESCUE || kind == E_SCOUTS) && !band) ||
            ((kind == E_LOST || kind == E_RESCUE || kind == E_FEAST) && s.citizens.empty()) || (kind == E_FEAST && !s.townFolk) ||
            (kind == E_WORLDBOSS && !e.leader) || kind == E_TYPES || kind == E_FEAST || kind == E_FREE || hero->GetMap() != m)
        {
            g_events.erase(it);
            g_evSurvey.erase(sv);
            return;
        }
        e.type = kind;
        uint8 level = hero->GetLevel();
        uint32 nearby = 0;   // a raid grows with the people there to meet it
        uint32 bots = 0;
        m->DoForAllPlayers([&](Player* p)
        {
            if (p->IsWithinDist2d(e.cx, e.cy, 200.0f))
            {
                ++(p->GetSession()->IsBot() ? bots : nearby);
                if (!p->GetSession()->IsBot())
                    level = std::max<uint8>(level, p->GetLevel());
            }
        });
        e.level = level;
        auto drop = [&](char const* why)
        {
            LOG_INFO("module", "Personal Journey: event \"{}\" ({}) is not held - {}.", e.title, EvTypeName[kind], why);
            g_events.erase(it);
            g_evSurvey.erase(sv);
        };
        Position spot;
        if (band)
        {
            e.foes = band->entries;
            e.foeName = band->key;
            e.wild = band->wild;
            // they come from where they live, stopping short of the village, on open ground one can walk down from. No such
            // ground: no event - better none than half a band on a roof.
            float const from = std::atan2(band->y - e.cy, band->x - e.cx);
            bool found;
            if (kind == E_RAID)
                found = FindOpen(hero, e.cx, e.cy, e.cz, 55.0f, 85.0f, spot, true, from) || FindOpen(hero, e.cx, e.cy, e.cz, 40.0f, 95.0f, spot);
            else
                found = FindOpen(hero, e.cx, e.cy, e.cz, kind == E_SCOUTS ? 130.0f : 90.0f, kind == E_SCOUTS ? 220.0f : 160.0f, spot, true, from) ||
                        FindOpen(hero, e.cx, e.cy, e.cz, 80.0f, 200.0f, spot);
            if (!found)
                return drop("no open ground near from where it could be reached");
            e.sx = spot.GetPositionX(); e.sy = spot.GetPositionY(); e.sz = spot.GetPositionZ();
            if (kind != E_WORLDBOSS)
                e.leader = band->leader ? band->leader : LeaderFor(*band, level);
        }
        if (kind == E_WORLDBOSS)
        {
            band = nullptr;
            e.foes.clear();
            e.foeName = sObjectMgr->GetCreatureTemplate(e.leader)->Name;
            if (!FindOpen(hero, hero->GetPositionX(), hero->GetPositionY(), hero->GetPositionZ(), 90.0f, 170.0f, spot))
                return drop("no open ground near for so mighty a one");
            e.sx = spot.GetPositionX(); e.sy = spot.GetPositionY(); e.sz = spot.GetPositionZ();
            e.cx = e.sx;
            e.cy = e.sy;
            e.cz = e.sz;
        }
        if (kind == E_LOST)
        {
            if (!FindOpen(hero, hero->GetPositionX(), hero->GetPositionY(), hero->GetPositionZ(), 90.0f, 170.0f, spot))
                return drop("no open ground near to be lost on");
            e.sx = spot.GetPositionX(); e.sy = spot.GetPositionY(); e.sz = spot.GetPositionZ();
        }
        if (!s.citizens.empty())
            e.friendEntry = s.citizens[Rand(0, s.citizens.size() - 1)];
        e.keepers = s.guards.empty() ? s.citizens : s.guards;
        g_lastEvents[e.hero].push_back(kind);
        while (g_lastEvents[e.hero].size() > 2)
            g_lastEvents[e.hero].pop_front();
        uint32 seconds = g_ec.minutes * 60;
        switch (kind)
        {
            case E_RAID:
            {
                // enough of them that the place needs its heroes: with the guards there, the heroes and the bots
                uint32 const all = std::clamp<uint32>(14 + 2 * std::min<uint32>(s.guardsThere, 8) + 6 * std::max<uint32>(nearby, 1) + std::min<uint32>(bots, 10), 18,
                                                      std::max<uint32>(18, g_ec.raidSize));
                e.waves = 3;
                e.perWave = std::clamp<uint32>(all / 3, 6, 15);
                e.need = e.perWave * e.waves / 2;
                break;
            }
            case E_SCOUTS:
                e.need = 5 + std::min<uint32>(nearby, 3);
                for (uint32 i = 0; i < e.need + 1; ++i)
                    if (TempSummon* c = Foe(e, m, e.foes[Rand(0, e.foes.size() - 1)], BesideOf(m, spot, 10.0f), seconds))
                    {
                        c->GetMotionMaster()->MoveRandom(7.0f);
                        e.mobs.insert(c->GetGUID());
                    }
                break;
            case E_CHAMPION:
            {
                e.need = 0;
                uint32 lead = e.leader ? e.leader : e.foes.front();
                if (TempSummon* c = Foe(e, m, lead, spot, seconds, nearby >= 2 && level >= 12 ? 5 : 1))
                {
                    if (!e.leader)   // no named one of their own: the strongest of them, grown fearsome
                        c->SetObjectScale(c->GetObjectScale() * 1.3f);
                    e.leaderGuid = c->GetGUID();
                    e.leaderOut = true;
                    e.mobs.insert(c->GetGUID());
                    c->GetMotionMaster()->MoveRandom(8.0f);
                }
                for (int i = 0; i < 2; ++i)
                    if (TempSummon* c = Foe(e, m, e.foes[Rand(0, e.foes.size() - 1)], BesideOf(m, spot, 7.0f), seconds))
                        e.mobs.insert(c->GetGUID());
                break;
            }
            case E_WORLDBOSS:
                e.need = 0;
                seconds = 60 * 60;   // an hour for heroes to gather
                if (TempSummon* c = Foe(e, m, e.leader, spot, seconds, level >= 50 && nearby + bots >= 8 ? 10 : 5))
                {
                    c->SetObjectScale(c->GetObjectScale() * 1.1f);
                    e.leaderGuid = c->GetGUID();
                    e.leaderOut = true;
                    e.mobs.insert(c->GetGUID());
                    c->GetMotionMaster()->MoveRandom(15.0f);
                }
                break;
            case E_RESCUE:
            {
                e.need = 3;
                if (TempSummon* c = Summon(m, e.friendEntry, e.sx, e.sy, e.sz, seconds))
                {
                    c->SetImmuneToAll(true);
                    c->SetReactState(REACT_PASSIVE);
                    c->SetStandState(UNIT_STAND_STATE_KNEEL);
                    c->GetMotionMaster()->Clear();
                    c->StopMoving();
                    e.friendGuid = c->GetGUID();
                }
                for (int i = 0; i < 4; ++i)
                    if (TempSummon* c = Foe(e, m, e.foes[Rand(0, e.foes.size() - 1)], BesideOf(m, spot, 7.0f), seconds))
                        e.mobs.insert(c->GetGUID());
                break;
            }
            case E_LOST:
                if (TempSummon* c = Summon(m, e.friendEntry, e.sx, e.sy, e.sz, seconds))
                {
                    c->SetImmuneToAll(true);
                    c->SetReactState(REACT_PASSIVE);
                    c->SetStandState(UNIT_STAND_STATE_SIT);
                    e.friendGuid = c->GetGUID();
                }
                break;
            default:
                break;
        }
        if (kind != E_RAID && kind != E_SCOUTS && e.friendGuid.IsEmpty() && e.leaderGuid.IsEmpty())
        {
            g_events.erase(it);
            g_evSurvey.erase(sv);
            return;
        }
        e.until = GameTime::GetGameTime().count() + seconds;
        e.started = true;
        g_evSurvey.erase(sv);
        int32 money = int32(level) * 60 * (kind == E_WORLDBOSS ? 10 : kind == E_RAID ? 4 : kind == E_CHAMPION || kind == E_RESCUE ? 3 : 2);
        if (Quest const* q = sObjectMgr->GetQuestTemplate(e.shell))
            EvQuest::Of(q)->Set(e, money);
        Mark(e);
        Alert(e, e.alert.empty() ? e.title : e.alert, false);
        LOG_INFO("module", "Personal Journey: event \"{}\" ({}) begins near {}.", e.title, EvTypeName[kind], e.place);
        PersonalJourney_TextLog(hero, "event", e.title + " (" + EvTypeName[kind] + (e.foeName.empty() ? "" : ", foe " + e.foeName) + "): " +
                                e.text + " Objective: " + e.objective);
    }

    void Join(Event& e, Player* p)
    {
        ObjectGuid::LowType g = p->GetGUID().GetCounter();
        if (e.members.count(g) || e.rewarded.count(g))
            return;
        Quest const* q = sObjectMgr->GetQuestTemplate(e.shell);
        if (!q || p->GetQuestStatus(e.shell) != QUEST_STATUS_NONE || !p->CanAddQuest(q, false))
            return;
        p->AddQuest(q, nullptr);
        e.members.insert(g);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Event]|r " + e.title + ": " + e.objective);
    }

    void Leave(Event const& e, Player* p)
    {
        if (p->GetQuestStatus(e.shell) == QUEST_STATUS_NONE || p->GetQuestStatus(e.shell) == QUEST_STATUS_REWARDED)
            return;
        for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
            if (p->GetQuestSlotQuestId(slot) == e.shell)
                p->SetQuestSlot(slot, 0);
        p->RemoveActiveQuest(e.shell);
    }

    void Reward(Event& e, Player* p)
    {
        Quest const* q = sObjectMgr->GetQuestTemplate(e.shell);
        if (!q)
            return;
        p->CompleteQuest(e.shell);
        p->RewardQuest(q, 0, p);
        // the shell is shared by every event: it may be held again
        p->RemoveRewardedQuest(e.shell);
        e.members.erase(p->GetGUID().GetCounter());
        e.rewarded.insert(p->GetGUID().GetCounter());
        if (!e.done.empty())
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Event]|r " + e.done);
        CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " stood with the folk of " + e.place + " when " +
                              Lower(e.title.substr(0, 1)) + e.title.substr(1) + " came to pass: " + e.objective,
                              e.type == E_WORLDBOSS ? 9 : e.type == E_RAID ? 6 : e.type == E_CHAMPION || e.type == E_RESCUE ? 5 : 3);
        CoaChatBridge::Happened(p, "Near " + e.place + ": " + e.title + ". " + e.done);
    }

    // a place won back stays quiet for a while: folk of the village walk where the foes came from
    void Peace(Event const& e, Map* m)
    {
        if (e.keepers.empty())
            return;
        float z;
        if (!OpenGround(m, e.sx, e.sy, e.sz, z, 6.0f))
            return;
        // three of them, each a different one where the place has that many
        std::vector<uint32> pick = e.keepers;
        for (size_t i = pick.size(); i > 1; --i)
            std::swap(pick[i - 1], pick[Rand(0, uint32(i) - 1)]);
        Creature* anchor = nullptr;
        for (int i = 0; i < 3; ++i)
            if (Position walk = BesideOf(m, Position(e.sx, e.sy, e.sz, 0.0f), 7.0f); TempSummon* c = Summon(m, pick[i % pick.size()], walk.GetPositionX(), walk.GetPositionY(), walk.GetPositionZ(), g_ec.peace))
            {
                c->SetReactState(REACT_PASSIVE);
                c->GetMotionMaster()->MoveRandom(10.0f);
                anchor = c;
            }
        if (!anchor)
            return;
        // the band's own spawns near the spot stay away for as long
        for (uint32 entry : e.foes)
        {
            std::list<Creature*> some;
            anchor->GetCreatureListWithEntryInGrid(some, entry, 60.0f);
            for (Creature* c : some)
                if (!c->IsSummon() && c->IsAlive() && !c->IsInCombat())
                    c->DespawnOrUnsummon(0ms, Seconds(g_ec.peace));
        }
    }

    void WorldEventOver(Event const& e, Map* m);

    void EventEnd(Event& e, Map* m)
    {
        for (ObjectGuid g : e.mobs)
            if (Creature* c = m ? m->GetCreature(g) : nullptr)
                c->DespawnOrUnsummon(e.success || !c->IsAlive() ? 30000ms : 1000ms);
        for (ObjectGuid g : e.folk)
            if (Creature* c = m ? m->GetCreature(g) : nullptr)
                c->DespawnOrUnsummon(5000ms);
        if (Creature* c = m && !e.friendGuid.IsEmpty() ? m->GetCreature(e.friendGuid) : nullptr)
            c->DespawnOrUnsummon(e.success ? 20000ms : 1000ms);
        for (ObjectGuid::LowType g : e.members)
            if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                Leave(e, p);
        if (m && e.success && (e.type == E_RAID || e.type == E_CHAMPION))
            Peace(e, m);
        if (m)
            Alert(e, e.success ? (e.type == E_FREE ? e.place + " is free again!" : "Peace returns to " + e.place + ".")
                               : e.type == E_SCOUTS ? "The spies near " + e.place + " got away ..." : "It is over near " + e.place + ".", e.type == E_FREE && !e.success);
        for (ObjectGuid g : e.mobs)
            ForgetFoe(g);
        WorldEventOver(e, m);
        g_lent.erase(e.shell);
        LOG_INFO("module", "Personal Journey: event \"{}\" near {} ended ({}).", e.title, e.place, e.success ? "done" : "time ran out");
    }

    void EvFallen(Event& e, Creature* victim, Player* killer);
    bool HoldTick(Event& e, Map* m);

    void EventUpdate()
    {
        std::vector<EvText> texts;
        {
            std::lock_guard<std::mutex> lock(g_evLock);
            texts.swap(g_evTexts);
        }
        for (EvText const& t : texts)
            EventBegin(t);
        time_t now = GameTime::GetGameTime().count();
        for (auto it = g_events.begin(); it != g_events.end();)
        {
            Event& e = it->second;
            Map* m = sMapMgr->FindMap(e.map, e.instance);
            if (!e.started)
            {
                if (now > e.until)   // the words never came
                {
                    g_evSurvey.erase(e.id);
                    it = g_events.erase(it);
                }
                else
                    ++it;
                continue;
            }
            if (!m || now > e.until)
            {
                EventEnd(e, m);
                it = g_events.erase(it);
                continue;
            }
            // who is near takes part
            m->DoForAllPlayers([&](Player* p)
            {
                if (p->GetSession()->IsBot() || !p->IsAlive() || p->GetZoneId() != e.zone)
                    return;
                bool const out = e.type == E_RESCUE || e.type == E_LOST || e.type == E_SCOUTS || e.type == E_CHAMPION;
                float x = out ? e.sx : e.cx, y = out ? e.sy : e.cy;
                if (p->IsWithinDist2d(x, y, e.type == E_RAID || e.type == E_FREE ? 150.0f : 250.0f) || (p->GetGUID().GetCounter() == e.hero && e.type != E_FREE))
                    Join(e, p);
            });
            // the kill hook only sees a player's own blows: catch every other death here
            for (ObjectGuid g : std::vector<ObjectGuid>(e.mobs.begin(), e.mobs.end()))
                if (Creature* c = m->GetCreature(g); c && !c->IsAlive())
                    EvFallen(e, c, nullptr);
            if (e.type == E_RAID)
            {
                uint32 alive = 0;
                for (ObjectGuid g : e.mobs)
                    if (Creature* c = m->GetCreature(g))
                    {
                        alive += c->IsAlive();
                        // one stuck far off (a wall, a ledge) would hold back every later wave
                        if (c->IsAlive() && !c->IsInCombat() && c->GetGUID() != e.leaderGuid && !c->IsWithinDist2d(e.cx, e.cy, 90.0f))
                        {
                            c->GetMotionMaster()->MovePoint(0, e.cx, e.cy, e.cz);
                        }
                    }
                Position const from(e.sx, e.sy, e.sz, std::atan2(e.cy - e.sy, e.cx - e.sx));
                // the next wave comes when the last one is nearly down, or after a while in any case: they press the place
                if (e.waves && (alive <= e.perWave / 4 || (e.nextWave && now >= e.nextWave && alive < 24)))
                {
                    --e.waves;
                    e.nextWave = now + 75;
                    for (uint32 i = 0; i < e.perWave; ++i)
                        if (TempSummon* c = Foe(e, m, e.foes[Rand(0, e.foes.size() - 1)], BesideOf(m, from, 14.0f), g_ec.minutes * 60))
                        {
                            c->SetHomePosition(e.cx, e.cy, e.cz, 0.0f);
                            c->GetMotionMaster()->MovePoint(0, e.cx, e.cy, e.cz);
                            e.mobs.insert(c->GetGUID());
                        }
                }
                else if (alive <= 1 && !e.waves && !e.leaderOut)
                {
                    uint32 lead = e.leader ? e.leader : e.foes.front();
                    uint32 heroes = 0;
                    m->DoForAllPlayers([&](Player* p) { heroes += p->IsWithinDist2d(e.cx, e.cy, 150.0f) && p->IsAlive(); });
                    if (TempSummon* c = Foe(e, m, lead, from, g_ec.minutes * 60, heroes >= 3 && e.level >= 12 ? 5 : 1))
                    {
                        if (!e.leader)
                            c->SetObjectScale(c->GetObjectScale() * 1.3f);
                        c->SetHomePosition(e.cx, e.cy, e.cz, 0.0f);
                        c->GetMotionMaster()->MovePoint(0, e.cx, e.cy, e.cz);
                        e.leaderGuid = c->GetGUID();
                        e.mobs.insert(c->GetGUID());
                        for (uint32 i = 0; i < 4; ++i)
                            if (TempSummon* f = Foe(e, m, e.foes[Rand(0, e.foes.size() - 1)], BesideOf(m, from, 8.0f), g_ec.minutes * 60))
                            {
                                f->SetHomePosition(e.cx, e.cy, e.cz, 0.0f);
                                f->GetMotionMaster()->MovePoint(0, e.cx, e.cy, e.cz);
                                e.mobs.insert(f->GetGUID());
                            }
                        Alert(e, c->GetName() + " leads the last charge!", true);
                    }
                    e.leaderOut = true;
                }
            }
            if (e.type == E_SCOUTS && e.slain >= e.need)
                e.success = true;
            if (e.type == E_FREE && !HoldTick(e, m))
            {
                EventEnd(e, m);
                it = g_events.erase(it);
                continue;
            }
            if ((e.type == E_RESCUE || e.type == E_LOST) && !e.reached)
            {
                bool guards = false;
                if (e.type == E_RESCUE)
                    for (ObjectGuid g : e.mobs)
                        if (Creature* c = m->GetCreature(g))
                            guards = guards || (c->IsAlive() && c->IsWithinDist2d(e.sx, e.sy, 25.0f));
                Creature* who = m->GetCreature(e.friendGuid);
                if (who && !guards)
                    for (ObjectGuid::LowType g : e.members)
                        if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                            if (p->IsWithinDist(who, 6.0f))
                            {
                                e.reached = true;
                                who->SetStandState(UNIT_STAND_STATE_STAND);
                                who->SetFacingToObject(p);
                                who->Say(e.type == E_RESCUE ? "Thank the Light you came! I will find my way home now." :
                                                              "Oh, at last, a friendly face! I know the way from here.", LANG_UNIVERSAL);
                                who->GetMotionMaster()->MovePoint(0, e.cx, e.cy, e.cz);
                                for (ObjectGuid::LowType m2 : e.members)
                                    if (Player* q = ObjectAccessor::FindPlayerByLowGUID(m2))
                                        if (q->IsWithinDist(who, 60.0f))
                                            q->KilledMonsterCredit(CreditGoal);
                                e.success = true;
                                break;
                            }
            }
            // whoever has done it is rewarded where he stands
            for (ObjectGuid::LowType g : std::set<ObjectGuid::LowType>(e.members))
                if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                    if (p->GetQuestStatus(e.shell) == QUEST_STATUS_COMPLETE)
                        Reward(e, p);
            bool over = e.type == E_RAID || e.type == E_CHAMPION || e.type == E_WORLDBOSS || e.type == E_SCOUTS || e.type == E_FREE ? e.success : (e.type == E_RESCUE || e.type == E_LOST) && e.reached;
            if (over && e.members.empty())
            {
                EventEnd(e, m);
                it = g_events.erase(it);
                continue;
            }
            if (over && e.until > now + 120)
                e.until = now + 120;   // stragglers have two minutes to finish
            ++it;
        }
    }

    void WorldSlain(Event const& e, Creature* victim);

    // A foe's death counts for every member near it, whoever dealt the blow (pet, bot, guard).
    void EvFallen(Event& e, Creature* victim, Player* killer)
    {
        if (!e.fallen.insert(victim->GetGUID()).second)
            return;
        bool goal = victim->GetGUID() == e.leaderGuid;
        ++e.slain;
        WorldSlain(e, victim);
        for (ObjectGuid::LowType g : e.members)
            if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                if (p == killer || g == e.hero || p->IsWithinDist(victim, 150.0f))
                {
                    e.helped.insert(g);
                    p->KilledMonsterCredit(goal ? CreditGoal : CreditDeed);
                    if (goal)   // the leader comes last: the band is beaten, so nobody is left short
                        for (uint32 i = 0; i < e.need + e.perWave; ++i)
                            p->KilledMonsterCredit(CreditDeed);
                }
        if (goal)
        {
            e.success = true;
            Alert(e, std::string(victim->GetName()) + " has fallen!", true);
        }
    }

    void EventKill(Player* killer, Creature* victim)
    {
        for (auto& [id, e] : g_events)
            if (e.started && e.mobs.count(victim->GetGUID()))
            {
                EvFallen(e, victim, killer);
                return;
            }
    }

    void EventDance(Player* p)
    {
        for (auto& [id, e] : g_events)
            if (e.started && e.type == E_FEAST && e.members.count(p->GetGUID().GetCounter()) && p->IsWithinDist2d(e.cx, e.cy, 25.0f))
            {
                p->KilledMonsterCredit(CreditGoal);
                e.success = true;
            }
    }

    // the hero is on a task and the next one is written: the world may stir around him
    void EventChance(Player* p, JPlayer const& jp)
    {
        if (!g_ec.on || !g_ec.chance || jp.state != S_ACTIVE || (jp.prep && !jp.prepReady) || p->IsInCombat() || !p->IsAlive())
            return;
        time_t now = GameTime::GetGameTime().count();
        ObjectGuid::LowType g = p->GetGUID().GetCounter();
        if (now < g_heroNext[g] || now < g_zoneNext[p->GetZoneId()])
            return;
        g_heroNext[g] = now + 60;   // one roll a minute
        if (Rand(1, 100) <= g_ec.chance)
            EventTry(p, "");
    }

    // a quest of an event long over is taken from the log at login
    void EventLogin(Player* p)
    {
        for (uint32 i = 0; i < g_ec.shells; ++i)
        {
            uint32 id = g_ec.first + i;
            bool live = false;
            for (auto const& [eid, e] : g_events)
                live = live || (e.shell == id && e.members.count(p->GetGUID().GetCounter()));
            if (!live && p->GetQuestStatus(id) != QUEST_STATUS_NONE)
            {
                for (uint8 slot = 0; slot < MAX_QUEST_LOG_SIZE; ++slot)
                    if (p->GetQuestSlotQuestId(slot) == id)
                        p->SetQuestSlot(slot, 0);
                p->RemoveActiveQuest(id);
                p->RemoveRewardedQuest(id);
            }
        }
    }

    void WorldConfig();

    void EventConfig()
    {
        g_ec.on = sConfigMgr->GetOption<bool>("PersonalJourney.Events.Enable", true);
        g_ec.chance = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.Chance", 4);
        g_ec.playerCooldown = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.HeroCooldown", 2700);
        g_ec.zoneCooldown = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.ZoneCooldown", 1800);
        g_ec.maxFoes = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.Events.MaxFoes", 24), 6, 60);
        g_ec.raidSize = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.Events.RaidSize", 40), 12, 60);
        WorldConfig();
        g_ec.minutes = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.Events.Minutes", 25), 5, 120);
        g_ec.peace = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.PeaceSeconds", 3600);
        g_ec.revenge = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.Revenge", 50);
        g_ec.worldBoss = sConfigMgr->GetOption<uint32>("PersonalJourney.Events.WorldBoss", 10);
    }
