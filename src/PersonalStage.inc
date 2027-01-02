    // ---- setting the stage (included into PersonalJourney.cpp's namespace) -------------------------------------
    // Ground a creature can really stand on, foes made for the hero who shall face them, the sky over a land, and the
    // bands and villains the module sets out for a saga's task. World thread; the hooks that temper a story foe's blows
    // run on the map threads and only read.

    // Open ground: the land itself, nothing built under or over the spot, no water, no cliff. Half a raid once stood in a
    // house and half of it on the roof, and its leader in a wall.
    bool OpenGround(Map* m, float x, float y, float nearZ, float& z, float most = 30.0f)
    {
        float const g = m->GetGridHeight(x, y);
        if (g <= INVALID_HEIGHT || std::fabs(g - nearZ) > most)
            return false;
        float const h = m->GetHeight(PHASEMASK_NORMAL, x, y, g + 2.5f, true, 12.0f);
        if (h <= INVALID_HEIGHT || std::fabs(h - g) > 1.0f)
            return false;
        float const top = m->GetHeight(PHASEMASK_NORMAL, x, y, g + 70.0f, true, 90.0f);
        if (top > g + 1.5f)
            return false;
        if (m->IsInWater(PHASEMASK_NORMAL, x, y, g + 0.5f, 2.0f) || m->IsUnderWater(PHASEMASK_NORMAL, x, y, g, 2.0f))
            return false;
        for (auto const& [dx, dy] : std::initializer_list<std::pair<float, float>>{ { 2.5f, 0.0f }, { -2.5f, 0.0f }, { 0.0f, 2.5f }, { 0.0f, -2.5f } })
            if (float const s = m->GetGridHeight(x + dx, y + dy); s <= INVALID_HEIGHT || std::fabs(s - g) > 2.6f)
                return false;
        z = g + 0.3f;
        return true;
    }

    // Can one walk from there to here? `by` only lends his eyes for the navigation mesh.
    bool CanWalk(Player* by, float x, float y, float z, float tx, float ty, float tz)
    {
        PathGenerator path(by);
        path.CalculatePath(x, y, z, tx, ty, tz, false);
        return (path.GetPathType() & PATHFIND_NORMAL) && !(path.GetPathType() & (PATHFIND_INCOMPLETE | PATHFIND_NOPATH | PATHFIND_SHORTCUT));
    }

    // A spot on open ground between two distances of a middle, from where that middle can be reached on foot.
    bool FindOpen(Player* by, float cx, float cy, float cz, float from, float to, Position& out, bool walk = true, float heading = -10.0f)
    {
        Map* m = by->GetMap();
        uint32 paths = 0;
        for (uint32 i = 0; i < 60; ++i)
        {
            float a = heading > -9.0f ? heading + (i % 2 ? 1.0f : -1.0f) * float(i / 2) * 0.11f : float(Rand(0, 628)) / 100.0f;
            float d = from + (to - from) * float(Rand(0, 100)) / 100.0f;
            float x = cx + std::cos(a) * d, y = cy + std::sin(a) * d, z;
            if (!OpenGround(m, x, y, cz, z))
                continue;
            if (walk && (++paths > 16 || !CanWalk(by, x, y, z, cx, cy, cz)))
            {
                if (paths > 16)
                    return false;
                continue;
            }
            out.Relocate(x, y, z, std::atan2(cy - y, cx - x));
            return true;
        }
        return false;
    }

    // Places for a whole band round a spot, each looked at on its own; the spot itself where nothing else is fit.
    Position BesideOf(Map* m, Position const& at, float spread)
    {
        for (uint32 i = 0; i < 12; ++i)
        {
            float a = float(Rand(0, 628)) / 100.0f, d = spread * float(Rand(20, 100)) / 100.0f;
            float x = at.GetPositionX() + std::cos(a) * d, y = at.GetPositionY() + std::sin(a) * d, z;
            if (OpenGround(m, x, y, at.GetPositionZ(), z, 8.0f) &&
                m->isInLineOfSight(at.GetPositionX(), at.GetPositionY(), at.GetPositionZ() + 2.0f, x, y, z + 2.0f, PHASEMASK_NORMAL,
                                   LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                return Position(x, y, z, at.GetOrientation());
        }
        return at;
    }

    // ---- foes of the story ---------------------------------------------------------------------------------------
    struct StoryFoe { float spell = 1.0f; float guard = 1.0f; bool flees = false; };   // blows of its spells; of town guards against it
    std::shared_mutex g_foeLock;
    std::unordered_map<ObjectGuid, StoryFoe> g_storyFoes;
    std::atomic<uint32> g_storyFoeCount{ 0 };

    std::unordered_map<uint32, std::vector<uint32>> g_smartSpells;   // creatures run by SmartAI: what they cast in a fight

    void LoadSmartSpells()
    {
        g_smartSpells.clear();
        if (QueryResult r = WorldDatabase.Query("SELECT DISTINCT `entryorguid`, `action_param1` FROM `smart_scripts` WHERE `source_type` = 0 AND "
                                                "`entryorguid` > 0 AND `action_type` = 11 AND `event_type` IN (0, 2, 9) AND `target_type` IN (1, 2, 5, 6)"))
            do
            {
                auto& list = g_smartSpells[uint32(r->Fetch()[0].Get<int32>())];
                if (list.size() < 4)
                    list.push_back(r->Fetch()[1].Get<uint32>());
            } while (r->NextRow());
    }

    void ForgetFoe(ObjectGuid g)
    {
        std::unique_lock lock(g_foeLock);
        g_storyFoes.erase(g);
        g_storyFoeCount = uint32(g_storyFoes.size());
    }

    // Makes a creature the match of a hero of this level: 0 an ordinary foe, 1 a hard one for one hero, 5 for a group, 10
    // for a great company. World Journey only ever lifts creatures; a villain of level 60 has to come down to be met at 17.
    void Tune(Creature* c, uint8 level, uint32 size, bool flees = false)
    {
        CreatureTemplate const* t = c->GetCreatureTemplate();
        CreatureBaseStats const* st = sObjectMgr->GetCreatureBaseStats(level, t->unit_class);
        CreatureBaseStats const* was = sObjectMgr->GetCreatureBaseStats(std::max<uint8>(1, t->maxlevel), t->unit_class);
        if (!st || !was)
            return;
        c->SetLevel(level);
        float const life = size >= 10 ? 75.0f : size >= 5 ? 22.0f : size >= 1 ? 3.5f : 1.0f;
        float const blow = size >= 10 ? 6.0f : size >= 5 ? 3.6f : size >= 1 ? 1.5f : 1.0f;
        uint32 const hp = std::max<uint32>(20, uint32(st->BaseHealth[0] * life));
        c->SetCreateHealth(hp);
        c->SetStatFlatModifier(UNIT_MOD_HEALTH, BASE_VALUE, float(hp));
        c->SetMaxHealth(hp);
        c->SetFullHealth();
        c->SetStatFlatModifier(UNIT_MOD_ARMOR, BASE_VALUE, std::ceil(st->BaseArmor));
        c->UpdateArmor();
        float const own = std::max(0.05f, t->DamageModifier);   // the core multiplies by it again
        float const hit = st->BaseDamage[0] * blow / own;
        for (WeaponAttackType w : { BASE_ATTACK, OFF_ATTACK, RANGED_ATTACK })
        {
            c->SetBaseWeaponDamage(w, MINDAMAGE, hit);
            c->SetBaseWeaponDamage(w, MAXDAMAGE, hit * 1.5f);
        }
        c->SetStatFlatModifier(UNIT_MOD_ATTACK_POWER, BASE_VALUE, st->AttackPower / own);
        c->SetStatFlatModifier(UNIT_MOD_ATTACK_POWER_RANGED, BASE_VALUE, st->RangedAttackPower / own);
        c->UpdateAttackPowerAndDamage(false);
        c->UpdateAttackPowerAndDamage(true);
        StoryFoe f;
        uint32 const e = std::min<uint32>(t->expansion, MAX_EXPANSIONS - 1);
        float const ratio = st->BaseDamage[0] / std::max(1.0f, was->BaseDamage[e]);
        f.spell = std::clamp(ratio * (size >= 5 ? 1.0f : 0.8f), 0.02f, 2.5f);
        f.guard = 0.15f;
        f.flees = flees;
        std::unique_lock lock(g_foeLock);
        g_storyFoes[c->GetGUID()] = f;
        g_storyFoeCount = uint32(g_storyFoes.size());
    }

    // Out of its dungeon a creature's own script has nothing to hold on to: it fights with its spells, plainly.
    void PlainFight(Creature* c)
    {
        CreatureTemplate const* t = c->GetCreatureTemplate();
        if ((!t->ScriptID && t->AIName.empty()) || c->IsImmuneToAll())
            return;
        if (auto s = g_smartSpells.find(t->Entry); s != g_smartSpells.end())
            for (size_t i = 0; i < s->second.size() && i < MAX_CREATURE_SPELLS; ++i)
                if (!c->m_spells[i])
                    c->m_spells[i] = s->second[i];
        c->AIM_Initialize(new CombatAI(c));
    }

    // size -1: as the realm has it, untouched
    TempSummon* PutFoe(Map* m, uint32 entry, Position const& at, uint32 seconds, uint8 level, int32 size, bool flees = false)
    {
        TempSummon* c = m->SummonCreature(entry, at, nullptr, seconds * IN_MILLISECONDS);
        if (!c)
            return nullptr;
        PlainFight(c);
        c->SetFaction(FACTION_MONSTER);
        c->RemoveUnitFlag(UnitFlags(UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC | UNIT_FLAG_IMMUNE_TO_NPC));
        c->ReplaceAllNpcFlags(UNIT_NPC_FLAG_NONE);
        c->SetReactState(REACT_AGGRESSIVE);
        c->SetHomePosition(at);
        if (size >= 0)
            Tune(c, level, uint32(size), flees);
        return c;
    }

    // ---- the sky over a land ---------------------------------------------------------------------------------------
    // Weather and the hour, for as long as a story holds them: a rite's black rain, fog before a betrayal, a warlock's
    // endless night. The realm can send weather to any land, and each hero's own clock is his client's.
    struct Sky { uint16 map = 0; std::string what; time_t until = 0; std::string why, lifted; time_t sent = 0; };
    std::unordered_map<uint32, Sky> g_sky;                                  // zone -> its sky
    std::unordered_map<ObjectGuid::LowType, time_t> g_night;                // heroes whose clock we turned, and when

    char const* const SkyWords = "fog, rain, storm, snow, blizzard, sandstorm, black rain, black snow, endless night, storm and endless night,"
                                 " fog and endless night";

    bool SkyState(std::string const& what, WeatherState& w, float& grade)
    {
        grade = 0.8f;
        if (HasAny(what, { "black rain", "blackrain" })) w = WEATHER_STATE_BLACKRAIN;
        else if (HasAny(what, { "black snow", "blacksnow" })) w = WEATHER_STATE_BLACKSNOW;
        else if (HasAny(what, { "storm", "thunder" }) && !HasAny(what, { "sand", "snow" })) w = WEATHER_STATE_THUNDERS;
        else if (HasAny(what, { "sand", "dust" })) w = WEATHER_STATE_HEAVY_SANDSTORM;
        else if (HasAny(what, { "blizzard" })) { w = WEATHER_STATE_HEAVY_SNOW; grade = 1.0f; }
        else if (HasAny(what, { "snow" })) w = WEATHER_STATE_MEDIUM_SNOW;
        else if (HasAny(what, { "fog", "mist" })) w = WEATHER_STATE_FOG;
        else if (HasAny(what, { "rain" })) w = WEATHER_STATE_HEAVY_RAIN;
        else return false;
        return true;
    }

    void SendClock(Player* p, time_t when)
    {
        WorldPacket data(SMSG_LOGIN_SETTIMESPEED, 4 + 4 + 4);
        data.AppendPackedTime(when);
        data << float(0.01666667f);
        data << uint32(0);
        p->SendDirectMessage(&data);
    }

    // One sky at a time over a land: the first story there keeps it until it is told.
    bool SetSky(uint32 zone, uint16 map, std::string const& what, uint32 seconds, std::string const& why, std::string const& lifted)
    {
        WeatherState w;
        float grade;
        std::string const low = Lower(what);
        if (!zone || (!SkyState(low, w, grade) && low.find("night") == std::string::npos))
            return false;
        time_t now = GameTime::GetGameTime().count();
        auto it = g_sky.find(zone);
        if (it != g_sky.end() && it->second.what != low && it->second.until > now)
            return false;
        bool fresh = it == g_sky.end();
        Sky& s = g_sky[zone];
        s.map = map;
        s.what = low;
        s.until = now + seconds;
        s.why = why;
        s.lifted = lifted;
        if (fresh && !why.empty())
            if (Map* m = sMapMgr->FindMap(map, 0))
                m->DoForAllPlayers([&](Player* p)
                {
                    if (!p->GetSession()->IsBot() && p->GetZoneId() == zone)
                        ChatHandler(p->GetSession()).SendSysMessage("|cffb090ff" + why + "|r");
                });
        return true;
    }

    void ClearSky(uint32 zone)
    {
        if (auto it = g_sky.find(zone); it != g_sky.end())
            it->second.until = 0;
    }

    void SkyUpdate()
    {
        time_t now = GameTime::GetGameTime().count();
        for (auto it = g_sky.begin(); it != g_sky.end();)
        {
            Sky& s = it->second;
            Map* m = sMapMgr->FindMap(s.map, 0);
            if (now >= s.until)
            {
                if (m)
                {
                    m->SetZoneWeather(it->first, WEATHER_STATE_FINE, 0.0f);
                    uint32 zone = it->first;
                    std::string const lifted = s.lifted;
                    if (!lifted.empty())
                        m->DoForAllPlayers([&](Player* p)
                        {
                            if (!p->GetSession()->IsBot() && p->GetZoneId() == zone)
                                ChatHandler(p->GetSession()).SendSysMessage("|cffb090ff" + lifted + "|r");
                        });
                }
                it = g_sky.erase(it);
                continue;
            }
            WeatherState w;
            float grade;
            if (m && now - s.sent >= 60 && SkyState(s.what, w, grade))
            {
                s.sent = now;
                m->SetZoneWeather(it->first, w, grade);
            }
            ++it;
        }
        // the clock: midnight for whoever stands in a land of endless night, his own hour again when he leaves it
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
        {
            if (!p || !p->IsInWorld() || !p->GetSession() || p->GetSession()->IsBot())
                continue;
            auto s = g_sky.find(p->GetZoneId());
            bool dark = s != g_sky.end() && s->second.what.find("night") != std::string::npos && !p->GetMap()->Instanceable() &&
                        s->second.map == p->GetMapId();
            auto& had = g_night[p->GetGUID().GetCounter()];
            if (dark && now - had >= 300)   // told again before the clock has gone far
            {
                tm t = Acore::Time::TimeBreakdown(now);
                t.tm_hour = 0;
                t.tm_min = 5;
                SendClock(p, mktime(&t));
                had = now;
            }
            else if (!dark && had)
            {
                SendClock(p, now);
                had = 0;
            }
        }
    }

    // ---- bands and villains set out for a task -----------------------------------------------------------------------
    constexpr uint32 CreditBand = 9909903;    // a foe set out for a saga's task brought down
    constexpr uint32 CreditVillain = 9909904; // the one who leads them

    struct Stage
    {
        Placed set;
        uint8 level = 1;
        uint32 helpers = 0;            // those who owe the hero, fighting at his side
        uint32 helperEntry = 0;
        std::set<ObjectGuid> mobs, counted;
        ObjectGuid boss;
        bool bossOut = false, over = false, spoke = false;
        time_t alone = 0, next = 0;
    };
    std::unordered_map<uint32, Stage> g_stages;   // by shell

    void StageSweep(Stage& s)
    {
        Map* m = sMapMgr->FindMap(s.set.map, 0);
        for (ObjectGuid g : s.mobs)
        {
            if (Creature* c = m ? m->GetCreature(g) : nullptr)
                c->DespawnOrUnsummon(c->IsAlive() ? 1000ms : 60000ms);
            ForgetFoe(g);
        }
        s.mobs.clear();
        s.counted.clear();
        s.boss.Clear();
        s.bossOut = false;
    }

    void StageOpen(Player* p, JQuest const& q)
    {
        if (!q.set.kind)
            return;
        Stage& s = g_stages[q.shell];
        s.set = q.set;
        s.level = p->GetLevel();
        std::string foes;
        for (uint32 e : q.set.foes)
            foes += (foes.empty() ? "" : ",") + std::to_string(e);
        std::ostringstream o;
        o << uint32(q.set.kind) << "\t" << q.set.map << "\t" << q.set.x << "\t" << q.set.y << "\t" << q.set.z << "\t" << foes << "\t" << q.set.boss
          << "\t" << q.set.size << "\t" << q.set.flees << "\t" << q.set.name << "\t" << q.set.helper;
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_placed` (`guid`, `shell`, `data`) VALUES ({}, {}, '{}')",
                                  p->GetGUID().GetCounter(), q.shell, Esc(o.str()));
        s.helperEntry = q.set.helper;
    }

    void StageLoad(ObjectGuid::LowType guid, JQuest& q)
    {
        QueryResult r = CharacterDatabase.Query("SELECT `data` FROM `character_personal_journey_placed` WHERE `guid` = {} AND `shell` = {}", guid, q.shell);
        if (!r)
            return;
        std::vector<std::string> f;
        std::istringstream in(r->Fetch()[0].Get<std::string>());
        for (std::string v; std::getline(in, v, '\t');)
            f.push_back(v);
        if (f.size() < 10)
            return;
        q.set.kind = uint8(std::atoi(f[0].c_str()));
        q.set.map = uint16(std::atoi(f[1].c_str()));
        q.set.x = float(std::atof(f[2].c_str())); q.set.y = float(std::atof(f[3].c_str())); q.set.z = float(std::atof(f[4].c_str()));
        std::istringstream foes(f[5]);
        for (std::string v; std::getline(foes, v, ',');)
            if (uint32 id = uint32(std::atoi(v.c_str())); id && sObjectMgr->GetCreatureTemplate(id))
                q.set.foes.push_back(id);
        q.set.boss = uint32(std::atoi(f[6].c_str()));
        q.set.size = uint32(std::atoi(f[7].c_str()));
        q.set.flees = f[8] == "1" || f[8] == "true";
        q.set.name = f[9];
        q.set.helper = f.size() > 10 ? uint32(std::atoi(f[10].c_str())) : 0;
    }

    void StageClose(uint32 shell)
    {
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_placed` WHERE `shell` = {}", shell);
        auto it = g_stages.find(shell);
        if (it == g_stages.end())
            return;
        StageSweep(it->second);
        g_stages.erase(it);
    }

    // where the band may stand: open ground round the spot, or - under a mountain - the very places creatures live there
    Position StagePlace(Map* m, Stage const& s, float spread)
    {
        float z;
        for (uint32 i = 0; i < 14; ++i)
        {
            float a = float(Rand(0, 628)) / 100.0f, d = spread * float(Rand(15, 100)) / 100.0f;
            float x = s.set.x + std::cos(a) * d, y = s.set.y + std::sin(a) * d;
            // in sight of the spot itself, where creatures live: not on the hill above a cave, nor behind a rock wall
            if (OpenGround(m, x, y, s.set.z, z, 9.0f) &&
                m->isInLineOfSight(s.set.x, s.set.y, s.set.z + 2.0f, x, y, z + 2.0f, PHASEMASK_NORMAL, LINEOFSIGHT_ALL_CHECKS, VMAP::ModelIgnoreFlags::Nothing))
                return Position(x, y, z, a);
        }
        std::vector<Prey const*> lair;
        for (Prey const& pr : g_prey)
            if (pr.map == s.set.map && std::fabs(pr.x - s.set.x) < 40.0f && std::fabs(pr.y - s.set.y) < 40.0f && std::fabs(pr.z - s.set.z) < 15.0f)
                lair.push_back(&pr);
        if (!lair.empty())
        {
            Prey const* at = lair[Rand(0, uint32(lair.size()) - 1)];
            return Position(at->x, at->y, at->z + 0.3f, 0.0f);
        }
        return Position(s.set.x, s.set.y, s.set.z + 0.3f, 0.0f);
    }

    void StageFallen(uint32 shell, Stage& s, Creature* c, bool boss)
    {
        auto l = g_lent.find(shell);
        if (l == g_lent.end())
            return;
        for (ObjectGuid::LowType h : l->second.holders)
            if (Player* p = ObjectAccessor::FindPlayerByLowGUID(h); p && p->IsInWorld() && p->GetMapId() == c->GetMapId() && p->IsWithinDist(c, 180.0f))
                p->KilledMonsterCredit(boss ? CreditVillain : CreditBand);
        if (boss)
            s.over = true;
    }

    // What fell in the world near a hero whose task asks for its kind: "Frostmane Troll Whelps" are all of that name, the
    // ones that live there as well as the band set out for the task (Chris, 2 Jan 2027: the whelps of the valley did not
    // count), and every variant of a creature the game keeps under several numbers. Noted in the maps' threads, counted here.
    struct Fallen { ObjectGuid::LowType by; ObjectGuid guid; uint32 entry; uint16 map; float x, y; };
    std::mutex g_fallenLock;
    std::vector<Fallen> g_fallen;

    void FallenCount()
    {
        std::vector<Fallen> fell;
        {
            std::lock_guard<std::mutex> lock(g_fallenLock);
            fell.swap(g_fallen);
        }
        for (Fallen const& f : fell)
        {
            Player* by = ObjectAccessor::FindPlayerByLowGUID(f.by);
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(f.entry);
            if (!by || !t)
                continue;
            for (auto const& [shell, l] : g_lent)
            {
                Quest const* quest = sObjectMgr->GetQuestTemplate(shell);
                if (!quest || l.holders.empty())
                    continue;
                for (uint32 i = 0; i < QUEST_OBJECTIVES_COUNT; ++i)
                {
                    int32 const want = quest->RequiredNpcOrGo[i];
                    if (want <= 0 || uint32(want) == f.entry)
                        continue;   // its own number counts by itself
                    bool same = false;
                    if (uint32(want) == CreditVillain)
                    {
                        // a leader who bears the name of his whole band (tasks from before 2 January 2027): any of them will do
                        auto s = g_stages.find(shell);
                        if (s == g_stages.end() || s->second.boss == f.guid || s->second.set.flees || CreatureName(s->second.set.boss) != t->Name)
                            continue;
                        same = std::any_of(s->second.set.foes.begin(), s->second.set.foes.end(), [&](uint32 e) { return CreatureName(e) == t->Name; });
                    }
                    else if (uint32(want) == CreditBand)
                    {
                        auto s = g_stages.find(shell);
                        if (s == g_stages.end() || s->second.mobs.count(f.guid))
                            continue;   // one of the band set out is counted by StageUpdate
                        same = std::any_of(s->second.set.foes.begin(), s->second.set.foes.end(), [&](uint32 e) { return e == f.entry || CreatureName(e) == t->Name; });
                    }
                    else
                        same = t->KillCredit[0] != uint32(want) && t->KillCredit[1] != uint32(want) && CreatureName(uint32(want)) == t->Name;
                    if (!same)
                        continue;
                    for (ObjectGuid::LowType h : l.holders)
                        if (Player* p = ObjectAccessor::FindPlayerByLowGUID(h); p && p->IsInWorld() && p->GetMapId() == f.map &&
                            p->GetDistance2d(f.x, f.y) < 100.0f && (p == by || p->IsInSameGroupWith(by)))
                            p->KilledMonsterCredit(uint32(want));
                }
            }
        }
    }

    void StageUpdate()
    {
        time_t now = GameTime::GetGameTime().count();
        for (auto& [shell, s] : g_stages)
        {
            Map* m = sMapMgr->FindMap(s.set.map, 0);
            auto l = g_lent.find(shell);
            if (!m || l == g_lent.end())
                continue;
            Player* by = nullptr;
            uint32 company = 0;
            for (ObjectGuid::LowType h : l->second.holders)
                if (Player* p = ObjectAccessor::FindPlayerByLowGUID(h); p && p->IsInWorld() && p->GetMap() == m &&
                    p->GetQuestStatus(shell) == QUEST_STATUS_INCOMPLETE && p->IsWithinDist2d(s.set.x, s.set.y, 160.0f))
                {
                    if (!by)
                        by = p;
                    ++company;
                }
            if (!by)
            {
                if (!s.mobs.empty())
                {
                    bool fight = false;
                    for (ObjectGuid g : s.mobs)
                        if (Creature* c = m->GetCreature(g))
                            fight = fight || (c->IsAlive() && c->IsInCombat());
                    if (!s.alone)
                        s.alone = now;
                    if (!fight && now - s.alone > 90)   // nobody there any more: they are gone when the hero comes back, and then here again
                        StageSweep(s);
                }
                // what fell while the task was being finished still counts below
            }
            else
                s.alone = 0;
            uint32 alive = 0;
            for (ObjectGuid g : std::vector<ObjectGuid>(s.mobs.begin(), s.mobs.end()))
            {
                Creature* c = m->GetCreature(g);
                if (!c)
                {
                    s.mobs.erase(g);
                    ForgetFoe(g);
                    if (g == s.boss && !s.over)
                        s.bossOut = false;   // gone without a fight: he comes again
                    continue;
                }
                if (c->IsAlive())
                {
                    ++alive;
                    if (g == s.boss && s.set.flees && c->IsInCombat() && c->GetHealthPct() <= 25.0f && !s.over)
                    {
                        // not the end of him: he gets away, and the saga with him
                        c->Yell("This is not over! We will meet again, and you will wish we had not.", LANG_UNIVERSAL);
                        c->CastSpell(c, 24085, true);   // a puff of smoke
                        StageFallen(shell, s, c, true);
                        c->CombatStop(true);
                        c->SetImmuneToAll(true);
                        c->DespawnOrUnsummon(1200ms);
                        s.mobs.erase(g);
                        ForgetFoe(g);
                    }
                    continue;
                }
                if (s.counted.insert(g).second)
                    StageFallen(shell, s, c, g == s.boss);
            }
            if (!by || s.over || now < s.next || s.set.foes.empty())
                continue;
            uint8 const level = by->GetLevel();
            bool const lead = s.set.kind == 2;
            uint32 const want = lead ? (s.set.size >= 10 ? 4 : s.set.size >= 5 ? 3 : 2) : 5 + company;
            if (lead && !s.bossOut)
            {
                Position at = StagePlace(m, s, 6.0f);
                if (TempSummon* c = PutFoe(m, s.set.boss, at, 2 * HOUR, uint8(std::min<uint32>(level + (s.set.size >= 5 ? 2 : 1), 63)), int32(s.set.size), s.set.flees))
                {
                    if (s.set.size >= 5)
                        c->SetObjectScale(c->GetObjectScale() * 1.15f);
                    s.boss = c->GetGUID();
                    s.mobs.insert(s.boss);
                    s.bossOut = true;
                    for (uint32 i = 0; i < want; ++i)
                        if (TempSummon* f = PutFoe(m, s.set.foes[Rand(0, uint32(s.set.foes.size()) - 1)], StagePlace(m, s, 14.0f), 2 * HOUR, level, 0))
                            s.mobs.insert(f->GetGUID());
                }
                if (s.helperEntry && !s.helpers)
                    for (uint32 i = 0; i < 2; ++i)
                    {
                        Position at2;
                        if (!FindOpen(by, by->GetPositionX(), by->GetPositionY(), by->GetPositionZ(), 4.0f, 12.0f, at2, false))
                            break;
                        if (TempSummon* f = m->SummonCreature(s.helperEntry, at2, nullptr, 20 * MINUTE * IN_MILLISECONDS))
                        {
                            f->SetFaction(by->GetFaction());
                            f->SetLevel(level);
                            f->SetReactState(REACT_AGGRESSIVE);
                            f->GetMotionMaster()->MoveFollow(by, 4.0f, float(i) * 1.5f + 2.0f);
                            if (!i)
                                f->Say("You stood by us once. Now we stand by you.", LANG_UNIVERSAL);
                            ++s.helpers;
                        }
                    }
                s.next = now + 5;
            }
            else if (!lead && alive < want)
            {
                // the first time the whole band, later in twos, as long as the hero needs them
                uint32 n = s.mobs.empty() ? want : std::min<uint32>(2, want - alive);
                for (uint32 i = 0; i < n; ++i)
                    if (TempSummon* f = PutFoe(m, s.set.foes[Rand(0, uint32(s.set.foes.size()) - 1)], StagePlace(m, s, 28.0f), 1 * HOUR, level, 0))
                    {
                        f->GetMotionMaster()->MoveRandom(6.0f);
                        s.mobs.insert(f->GetGUID());
                    }
                s.next = now + 15;
            }
        }
    }

    // A spot in the wild where a band may be set out: where creatures of the hero's strength live, away from any town.
    Prey const* CampSpot(Player* p, float from, float to, uint32 zone = 0)
    {
        int32 const lvl = p->GetLevel();
        std::vector<std::pair<float, Prey const*>> can;
        for (Prey const& s : g_prey)
        {
            if (s.map != g_at.map || s.elite || s.lone)
                continue;
            float d = Dist(s.x, s.y);
            if (d < from || d > to || int32(s.minLevel) > lvl + 3)
                continue;
            can.push_back({ d, &s });
        }
        std::sort(can.begin(), can.end());
        std::vector<Prey const*> good;
        uint32 looked = 0;
        for (size_t i = 0; i < can.size() && good.size() < 8 && looked < 60; i += 1 + Rand(0, 12))
        {
            Prey const* s = can[i].second;
            ++looked;
            if (!Suits(p, s->map, s->x, s->y) ||
                std::any_of(g_givers.begin(), g_givers.end(), [s](Spot const& g) { return g.map == s->map && std::fabs(g.x - s->x) < 90.0f && std::fabs(g.y - s->y) < 90.0f; }))
                continue;
            uint32 const z = sMapMgr->GetZoneId(PHASEMASK_NORMAL, s->map, s->x, s->y, s->z);
            if (zone && z != zone)
                continue;
            AreaTableEntry const* a = sAreaTableStore.LookupEntry(z);
            if (!a || (a->flags & AREA_FLAG_CAPITAL))
                continue;
            good.push_back(s);
        }
        return good.empty() ? nullptr : good[Rand(0, uint32(good.size()) - 1)];
    }
