    // ---- the world that changes (included into PersonalJourney.cpp's namespace) ---------------------------------
    // Two things outlive an event. A place can fall: its guards and plain folk are gone, its foes walk there, a few who
    // fled sit by a fire outside - until someone wins it back, or after some days its people do it themselves. And one
    // great trouble at a time may grow over a land in stages, a day or so each: signs, raids, the assault, the battle
    // that decides it, and what comes after. It never comes out of nowhere: a saga's villain brings it once enough of his
    // own have fallen to the hero, or a choice does. Everyone on the realm sees the same.

    struct WorldCfg { bool on = true; uint32 stageHours = 24, holdDays = 3, holds = 2; bool great = true; } g_wc;

    struct Hold
    {
        uint32 id = 0, zone = 0;
        uint16 map = 0;
        float x = 0, y = 0, z = 0;
        std::string place, foeName;
        std::vector<uint32> foes, folk;    // who holds it; who fled
        uint32 boss = 0, left = 30;        // how many of them there still are
        time_t until = 0;
        std::map<ObjectGuid, bool> hidden; // townsfolk out of sight (true), or spared by the foe and still to be spoken to
        std::vector<ObjectGuid> fires;
        time_t alone = 0, looked = 0;
    };
    std::map<uint32, Hold> g_holds;
    uint32 g_nextHold = 1;

    struct Arc
    {
        uint32 stage = 0;                  // 0 none; 1 signs, 2 raids, 3 the assault, 4 the battle that decides it, 5 after
        std::string theme, place, foeName, cause;
        uint32 zone = 0, villain = 0, hold = 0;
        uint16 map = 0;
        float x = 0, y = 0, z = 0;
        std::vector<uint32> foes, folk;
        time_t until = 0, stir = 0;
        uint32 slain = 0;
        bool great = false;                // the realm's own great invasion was called up with it
        std::set<ObjectGuid::LowType> helped;
    };
    Arc g_arc;

    void WorldConfig()
    {
        g_wc.on = sConfigMgr->GetOption<bool>("PersonalJourney.World.Enable", true);
        g_wc.stageHours = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.World.StageHours", 24), 1, 240);
        g_wc.holdDays = std::clamp<uint32>(sConfigMgr->GetOption<uint32>("PersonalJourney.World.HoldDays", 3), 1, 30);
        g_wc.holds = std::min<uint32>(6, sConfigMgr->GetOption<uint32>("PersonalJourney.World.Holds", 2));
        g_wc.great = sConfigMgr->GetOption<bool>("PersonalJourney.World.GreatInvasions", true);
    }

    std::string NumList(std::vector<uint32> const& v)
    {
        std::string out;
        for (uint32 e : v)
            out += (out.empty() ? "" : ",") + std::to_string(e);
        return out;
    }

    std::vector<uint32> NumsOf(std::string const& s)
    {
        std::vector<uint32> out;
        std::istringstream in(s);
        for (std::string v; std::getline(in, v, ',');)
            if (uint32 id = uint32(std::atoi(v.c_str())))
                out.push_back(id);
        return out;
    }

    void SaveHold(Hold const& h)
    {
        std::ostringstream o;
        o << h.zone << "\t" << h.map << "\t" << h.x << "\t" << h.y << "\t" << h.z << "\t" << h.place << "\t" << h.foeName << "\t" << NumList(h.foes) << "\t"
          << NumList(h.folk) << "\t" << h.boss << "\t" << h.left << "\t" << uint64(h.until) << "\t.";
        CharacterDatabase.Execute("REPLACE INTO `personal_journey_world` (`kind`, `id`, `data`) VALUES ('hold', {}, '{}')", h.id, Esc(o.str()));
    }

    void SaveArc()
    {
        Arc const& a = g_arc;
        if (!a.stage)
        {
            CharacterDatabase.Execute("DELETE FROM `personal_journey_world` WHERE `kind` = 'arc'");
            return;
        }
        std::vector<uint32> helped(a.helped.begin(), a.helped.end());
        std::ostringstream o;
        o << a.stage << "\t" << a.theme << "\t" << a.place << "\t" << a.foeName << "\t" << a.cause << "\t" << a.zone << "\t" << a.villain << "\t" << a.hold << "\t"
          << a.map << "\t" << a.x << "\t" << a.y << "\t" << a.z << "\t" << NumList(a.foes) << "\t" << NumList(a.folk) << "\t" << uint64(a.until) << "\t" << a.slain
          << "\t" << a.great << "\t" << NumList(helped) << "\t.";
        CharacterDatabase.Execute("REPLACE INTO `personal_journey_world` (`kind`, `id`, `data`) VALUES ('arc', 1, '{}')", Esc(o.str()));
    }

    void LoadWorld()
    {
        g_holds.clear();
        g_arc = Arc();
        QueryResult r = CharacterDatabase.Query("SELECT `kind`, `id`, `data` FROM `personal_journey_world`");
        if (!r)
            return;
        do
        {
            std::vector<std::string> f;
            std::istringstream in(r->Fetch()[2].Get<std::string>());
            for (std::string v; std::getline(in, v, '\t');)
                f.push_back(v);
            auto u = [&f](size_t i) { return uint32(std::strtoul(f[i].c_str(), nullptr, 10)); };
            auto d = [&f](size_t i) { return float(std::atof(f[i].c_str())); };
            if (r->Fetch()[0].Get<std::string>() == "hold" && f.size() >= 12)
            {
                Hold h;
                h.id = r->Fetch()[1].Get<uint32>();
                h.zone = u(0); h.map = uint16(u(1)); h.x = d(2); h.y = d(3); h.z = d(4); h.place = f[5]; h.foeName = f[6];
                h.foes = NumsOf(f[7]); h.folk = NumsOf(f[8]); h.boss = u(9); h.left = u(10); h.until = time_t(u(11));
                g_nextHold = std::max(g_nextHold, h.id + 1);
                if (!h.foes.empty())
                    g_holds[h.id] = h;
            }
            else if (f.size() >= 18)
            {
                Arc& a = g_arc;
                a.stage = u(0); a.theme = f[1]; a.place = f[2]; a.foeName = f[3]; a.cause = f[4]; a.zone = u(5); a.villain = u(6); a.hold = u(7);
                a.map = uint16(u(8)); a.x = d(9); a.y = d(10); a.z = d(11); a.foes = NumsOf(f[12]); a.folk = NumsOf(f[13]); a.until = time_t(u(14));
                a.slain = u(15); a.great = u(16) != 0;
                for (uint32 g : NumsOf(f[17]))
                    a.helped.insert(g);
            }
        } while (r->NextRow());
        LOG_INFO("server.loading", ">> Personal Journey: {} places held by a foe, {}.", g_holds.size(),
                 g_arc.stage ? "a great trouble over " + AreaName(g_arc.zone) + " in its stage " + std::to_string(g_arc.stage) : std::string("no great trouble abroad"));
    }

    // word that goes through a whole land, or through every land
    void Tell(uint32 zone, std::string const& text, bool flash)
    {
        for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
            if (p && p->IsInWorld() && p->GetSession() && !p->GetSession()->IsBot() && (!zone || p->GetZoneId() == zone))
            {
                if (flash)
                    p->GetSession()->SendAreaTriggerMessage(text);
                ChatHandler(p->GetSession()).SendSysMessage("|cffff8040" + text + "|r");
            }
    }

    // Where a place may fall: never a great city, never where the young begin, and not every place at once.
    bool MayFall(uint32 zone, uint16 map, float x, float y, float z)
    {
        static std::set<uint32> const cradles = { 9, 132, 188, 256, 363, 220, 221, 154, 3526, 3431, 2117 };
        uint32 const area = sMapMgr->GetAreaId(PHASEMASK_NORMAL, map, x, y, z);
        AreaTableEntry const* a = sAreaTableStore.LookupEntry(area);
        AreaTableEntry const* zn = sAreaTableStore.LookupEntry(zone);
        if (!zn || (zn->flags & AREA_FLAG_CAPITAL) || (a && (a->flags & AREA_FLAG_CAPITAL)) || cradles.count(area) || cradles.count(zone) ||
            (zone >= 10138 && zone <= 10146) || (a && cradles.count(a->zone)))
            return false;
        for (auto const& [id, h] : g_holds)
            if (h.zone == zone || (h.map == map && std::hypot(h.x - x, h.y - y) < 500.0f))
                return false;
        return true;
    }

    Group ArcGroup()
    {
        Group g;
        g.sent = true;
        g.entries = g_arc.foes;
        g.key = g_arc.foeName;
        g.count = 20;
        g.leader = g_arc.villain;
        CreatureTemplate const* t = g_arc.foes.empty() ? nullptr : sObjectMgr->GetCreatureTemplate(g_arc.foes.front());
        g.faction = t ? t->faction : 0;
        float const a = float(Rand(0, 628)) / 100.0f;
        g.x = g_arc.x + std::cos(a) * 300.0f;
        g.y = g_arc.y + std::sin(a) * 300.0f;
        g.z = g_arc.z;
        return g;
    }

    uint32 TakePlace(uint32 zone, uint16 map, float x, float y, float z, std::string const& place, std::string const& foeName,
                     std::vector<uint32> const& foes, std::vector<uint32> const& folk, uint32 boss)
    {
        if (!g_wc.on || foes.empty() || g_holds.size() >= g_wc.holds || !MayFall(zone, map, x, y, z))
            return 0;
        Hold h;
        h.id = g_nextHold++;
        h.zone = zone; h.map = map; h.x = x; h.y = y; h.z = z;
        h.place = place; h.foeName = foeName;
        h.foes = foes; h.folk = folk;
        h.boss = boss ? boss : foes.front();
        h.left = 26;
        h.until = GameTime::GetGameTime().count() + g_wc.holdDays * DAY;
        g_holds[h.id] = h;
        SaveHold(h);
        Tell(0, place + " in " + AreaName(zone) + " has fallen to the " + foeName + "!", true);
        LOG_INFO("module", "Personal Journey: {} ({}) has fallen to {}.", place, AreaName(zone), foeName);
        return h.id;
    }

    // the townsfolk of a held place: those one needs (traders, flight masters, whoever takes a task back) stay and are
    // spared, the others are out of sight
    void HideFolk(Hold& h, Map* m, Player* by)
    {
        std::list<Unit*> units;
        float const r = by->GetDistance2d(h.x, h.y) + 80.0f;
        Acore::AnyUnitInObjectRangeCheck check(by, r);
        Acore::UnitListSearcher<Acore::AnyUnitInObjectRangeCheck> searcher(by, units, check);
        Cell::VisitObjects(by, searcher, r);
        for (Unit* u : units)
        {
            Creature* c = u->ToCreature();
            if (!c || c->IsSummon() || c->IsPet() || c->IsTotem() || c->IsTrigger() || c->IsCritter() || !c->IsAlive() || h.hidden.count(c->GetGUID()) ||
                c->GetDistance2d(h.x, h.y) > 75.0f || c->IsHostileTo(by) || c->GetCreatureTemplate()->type == CREATURE_TYPE_BEAST)
                continue;
            bool const needed = (c->GetNpcFlags() & ~uint32(UNIT_NPC_FLAG_GOSSIP)) != 0;
            h.hidden[c->GetGUID()] = !needed;
            c->CombatStop(true);
            if (needed)
                c->SetImmuneToNPC(true);
            else
            {
                c->SetImmuneToAll(true);
                c->SetVisible(false);
            }
        }
        (void)m;
    }

    void ShowFolk(Hold& h, Map* m)
    {
        for (auto const& [g, gone] : h.hidden)
            if (Creature* c = m ? m->GetCreature(g) : nullptr)
            {
                uint32 const own = c->GetCreatureTemplate()->unit_flags;
                c->SetImmuneToNPC((own & UNIT_FLAG_IMMUNE_TO_NPC) != 0);
                if (gone)
                {
                    c->SetImmuneToPC((own & UNIT_FLAG_IMMUNE_TO_PC) != 0);
                    c->SetVisible(true);
                }
            }
        h.hidden.clear();
        for (ObjectGuid g : h.fires)
            if (GameObject* o = m ? m->GetGameObject(g) : nullptr)
                o->Delete();
        h.fires.clear();
    }

    // a hero comes near a held place: its foes stand there, and everyone near may help to win it back
    void HoldOpen(Hold& h, Map* m, Player* by)
    {
        uint32 const shell = FreeEventShell();
        if (!shell)
            return;
        Event e;
        e.id = g_nextEvent++;
        e.shell = shell;
        e.type = E_FREE;
        e.map = h.map;
        e.zone = h.zone;
        e.hero = by->GetGUID().GetCounter();
        e.place = h.place;
        e.cx = e.sx = h.x; e.cy = e.sy = h.y; e.cz = e.sz = h.z;
        e.foes = h.foes;
        e.leader = h.boss;
        e.foeName = h.foeName;
        e.need = std::max<uint32>(4, h.left);
        e.level = by->GetLevel();
        e.hold = h.id;
        e.title = "The Fall of " + h.place;
        e.text = h.place + " is lost. The " + h.foeName + " walk its paths and sit at its hearths, and those who could flee wait outside for someone to bring them home.";
        e.objective = "Drive the " + h.foeName + " out of " + h.place + " and slay their captain.";
        e.done = h.place + " is free, and its people come home. They will not forget who opened the gate for them.";
        e.until = GameTime::GetGameTime().count() + 3 * HOUR;
        e.started = true;
        if (Quest const* q = sObjectMgr->GetQuestTemplate(shell))
            EvQuest::Of(q)->Set(e, int32(e.level) * 400);
        Mark(e);
        g_events[e.id] = e;
        HideFolk(h, m, by);
        // those who fled, and the fires: theirs outside, and what burns in the place
        Position camp;
        if (!h.folk.empty() && FindOpen(by, h.x, h.y, h.z, 110.0f, 190.0f, camp))
        {
            for (uint32 i = 0; i < 4; ++i)
                if (TempSummon* c = m->SummonCreature(h.folk[Rand(0, uint32(h.folk.size()) - 1)], BesideOf(m, camp, 5.0f), nullptr, 3 * HOUR * IN_MILLISECONDS))
                {
                    c->SetImmuneToAll(true);
                    c->SetReactState(REACT_PASSIVE);
                    c->SetStandState(UNIT_STAND_STATE_SIT);
                    g_events[e.id].folk.insert(c->GetGUID());
                }
            if (GameObject* o = m->SummonGameObject(1798, camp.GetPositionX(), camp.GetPositionY(), camp.GetPositionZ(), 0, 0, 0, 0, 1, 3 * HOUR))
                h.fires.push_back(o->GetGUID());
        }
        for (uint32 i = 0; i < 3; ++i)
        {
            Position at = BesideOf(m, Position(h.x, h.y, h.z, 0.0f), 32.0f);
            if (at.GetExactDist2d(h.x, h.y) > 4.0f)
                if (GameObject* o = m->SummonGameObject(1798, at.GetPositionX(), at.GetPositionY(), at.GetPositionZ(), 0, 0, 0, 0, 1, 3 * HOUR))
                    h.fires.push_back(o->GetGUID());
        }
        by->GetSession()->SendAreaTriggerMessage(h.place + " is in the hands of the " + h.foeName + ".");
    }

    // one second of a held place while heroes are near; false when nobody is there any more
    bool HoldTick(Event& e, Map* m)
    {
        auto it = g_holds.find(e.hold);
        if (it == g_holds.end())
            return false;
        Hold& h = it->second;
        if (e.success)
            return true;
        time_t const now = GameTime::GetGameTime().count();
        Player* by = nullptr;
        uint32 company = 0;
        m->DoForAllPlayers([&](Player* p)
        {
            if (!p->IsWithinDist2d(h.x, h.y, 260.0f))
                return;
            company += p->IsAlive();
            if (!p->GetSession()->IsBot())
            {
                by = p;
                e.level = std::max<uint8>(e.level, p->GetLevel());
            }
        });
        if (!by)
        {
            if (!h.alone)
                h.alone = now;
            if (now - h.alone < 120)
                return true;
            h.alone = 0;
            h.left = std::max<uint32>(5, e.need > e.slain ? e.need - e.slain : 5);   // what was won stays won
            SaveHold(h);
            return false;
        }
        h.alone = 0;
        if (now - h.looked >= 10)
        {
            h.looked = now;
            HideFolk(h, m, by);
        }
        uint32 alive = 0;
        for (ObjectGuid g : e.mobs)
            if (Creature* c = m->GetCreature(g))
                alive += c->IsAlive();
        uint32 const open = e.need > e.slain ? e.need - e.slain : 0;
        uint32 const want = std::min<uint32>(14, open);
        if (!e.leaderOut && alive < want && now >= e.nextWave)
        {
            uint32 n = e.mobs.empty() ? want : std::min<uint32>(3, want - alive);
            for (uint32 i = 0; i < n; ++i)
            {
                Position at = BesideOf(m, Position(h.x, h.y, h.z, 0.0f), 48.0f);
                if (TempSummon* c = Foe(e, m, e.foes[Rand(0, uint32(e.foes.size()) - 1)], at, 3 * HOUR))
                {
                    c->GetMotionMaster()->MoveRandom(9.0f);
                    e.mobs.insert(c->GetGUID());
                }
            }
            e.nextWave = now + 25;
        }
        if (!open && !e.leaderOut)
        {
            e.leaderOut = true;
            if (TempSummon* c = Foe(e, m, e.leader, BesideOf(m, Position(h.x, h.y, h.z, 0.0f), 12.0f), 3 * HOUR, company >= 3 && e.level >= 12 ? 5 : 1))
            {
                c->SetObjectScale(c->GetObjectScale() * 1.15f);
                e.leaderGuid = c->GetGUID();
                e.mobs.insert(c->GetGUID());
                Alert(e, c->GetName() + " comes out to hold " + h.place + "!", true);
                c->Yell("This place is mine! Come and take it from me, if you dare!", LANG_UNIVERSAL);
            }
            else
                e.success = true;
        }
        else if (e.leaderOut && !e.leaderGuid.IsEmpty() && !m->GetCreature(e.leaderGuid) && !e.success)
            e.leaderOut = false;   // gone without a fight: again
        return true;
    }

    // ---- the great trouble ------------------------------------------------------------------------------------------
    void ArcSky()
    {
        Arc const& a = g_arc;
        if (!a.stage || a.stage > 4)
            return;
        std::string what;
        if (a.theme == "undead")
            what = a.stage == 1 ? "fog" : a.stage == 2 ? "black rain" : "black rain and endless night";
        else if (a.theme == "demon")
            what = a.stage <= 2 ? "fog" : "storm and endless night";
        else if (a.theme == "elemental")
            what = a.stage == 1 ? "rain" : "storm";
        else
            what = a.stage == 1 ? "fog" : a.stage >= 3 ? "storm" : "";
        if (!what.empty())
            SetSky(a.zone, a.map, what, 200, "", "The sky over " + AreaName(a.zone) + " clears.");
    }

    void ArcStage(uint32 stage)
    {
        Arc& a = g_arc;
        time_t const now = GameTime::GetGameTime().count();
        a.stage = stage;
        a.until = now + g_wc.stageHours * HOUR;
        a.stir = now + 60;
        if (auto sky = g_sky.find(a.zone); sky != g_sky.end() && stage < 5)
            sky->second.lifted.clear();   // it only changes, it does not clear
        ClearSky(a.zone);
        std::string const land = AreaName(a.zone);
        switch (stage)
        {
            case 1:
                Tell(a.zone, "Something is wrong in " + land + ". Riders speak of the " + a.foeName + " gathering, and nobody knows why.", false);
                // others hear of it too, so that it does not come out of nowhere for them
                for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                    if (p && p->IsInWorld() && Journeying(p) && p->GetZoneId() != a.zone && !a.folk.empty())
                        PostLetter(p, a.folk.front(), "Word from " + a.place, "To whoever still has a sword and a good heart,\n\nwe see fires on the hills around " + a.place +
                            " at night. The " + a.foeName + " are gathering, more of them than anyone here remembers. Perhaps it is nothing. I do not believe it is"
                            " nothing.\n\nIf your road ever leads through " + land + ", look in on us.\n", 300);
                break;
            case 2: Tell(0, "The " + a.foeName + " are raiding in " + land + "!", false); break;
            case 3: Tell(0, "The " + a.foeName + " march on " + a.place + " in " + land + "!", true); break;
            case 4:
                Tell(0, a.hold ? a.place + " is lost, and " + land + " calls for anyone who will help to win it back."
                               : (a.villain ? CreatureName(a.villain) : "Their captain") + " comes to " + a.place + " to end it. So do they who would stop it.", true);
                break;
            default:
                a.until = now + 6 * HOUR;
                Tell(0, "It is over in " + land + ". " + a.place + (a.hold && g_holds.count(a.hold) ? " is still in the hands of the " + a.foeName + "." : " still stands."), false);
                for (ObjectGuid::LowType g : a.helped)
                    if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                    {
                        if (!a.folk.empty())
                            PostLetter(p, a.folk.front(), "From the people of " + a.place, "$N,\n\nwe counted heads tonight, and there were more of them than any of us had dared to"
                                " hope. That is your doing, and everyone here knows it. There is a place at our fire for you, whenever you want it.\n\nThe people of " + a.place + "\n", 600);
                        AddRenownTo(p, a.zone, 60);
                        CoaChatBridge::Record(p, 0, std::string(p->GetName()) + " stood with " + a.place + " when the " + a.foeName + " came over " + land + ".", 9);
                    }
                if (a.great)
                {
                    if (a.theme == "undead")
                        sWorldState->SetScourgeInvasionState(STATE_0_DISABLED);
                    else if (a.theme == "elemental")
                        sGameEventMgr->StopEvent(13, true);
                    a.great = false;
                }
                break;
        }
        // heroes strong enough for it: the realm's own great invasions come with it
        if (stage == 3 && g_wc.great && !a.great)
        {
            bool strong = false;
            for (auto const& [guid, p] : ObjectAccessor::GetPlayers())
                strong = strong || (p && p->IsInWorld() && Journeying(p) && p->GetLevel() >= 55);
            if (strong && a.theme == "undead")
            {
                a.great = true;
                sWorldState->SetScourgeInvasionState(STATE_1_ENABLED);
                Tell(0, "Necropolises darken the sky over Azeroth. The Scourge has come!", true);
            }
            else if (strong && a.theme == "elemental")
            {
                a.great = true;
                sGameEventMgr->StartEvent(13, true);
                Tell(0, "The elements themselves rise: in Kalimdor their lords walk the land.", true);
            }
        }
        if (stage == 2 && a.theme == "undead" && a.zone == 10)
            sGameEventMgr->StartEvent(85, true);   // Stitches goes for Darkshire
        SaveArc();
        LOG_INFO("module", "Personal Journey: the trouble of {} over {} is in its stage {}.", a.foeName, land, stage);
    }

    bool ArcBegin(Player* p, uint32 villain, std::vector<uint32> const& foes, std::string const& foeName, std::string const& cause, uint32 stage)
    {
        if (!g_wc.on || g_arc.stage || foes.empty() || !p->IsInWorld() || p->GetMap()->Instanceable())
            return false;
        Survey s = Look(p);
        if (!s.townFolk || !MayFall(p->GetZoneId(), uint16(p->GetMapId()), s.tx, s.ty, s.tz))
            return false;
        Arc a;
        a.zone = p->GetZoneId();
        a.map = uint16(p->GetMapId());
        a.x = s.tx; a.y = s.ty; a.z = s.tz;
        a.place = s.place;
        a.villain = villain;
        a.foes = foes.size() > 5 ? std::vector<uint32>(foes.begin(), foes.begin() + 5) : foes;
        a.foeName = foeName;
        a.cause = cause.substr(0, 120);
        std::replace_if(a.cause.begin(), a.cause.end(), [](char c) { return c == '\t' || c == '\n'; }, ' ');
        a.folk = s.citizens.size() > 4 ? std::vector<uint32>(s.citizens.begin(), s.citizens.begin() + 4) : s.citizens;
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(villain ? villain : foes.front());
        a.theme = !t ? "war" : t->type == CREATURE_TYPE_UNDEAD ? "undead" : t->type == CREATURE_TYPE_DEMON ? "demon" : t->type == CREATURE_TYPE_ELEMENTAL ? "elemental" : "war";
        g_arc = a;
        ArcStage(stage);
        return true;
    }

    // the name a band goes by: the word its kinds share, else the first kind's own
    std::string BandName(std::vector<uint32> const& foes)
    {
        if (foes.empty())
            return "foe";
        std::string const n = CreatureName(foes.front());
        std::string const w = n.substr(0, n.find(' '));
        if (foes.size() >= 2 && n.find(' ') != std::string::npos &&
            std::count_if(foes.begin(), foes.end(), [&w](uint32 e) { return CreatureName(e).rfind(w, 0) == 0; }) * 2 > int(foes.size()))
            return w;
        return n + (n.back() == 's' ? "" : "s");
    }

    bool ArcMayBegin(Player* p, uint32 villain)
    {
        Saga const& s = g_sagas[p->GetGUID().GetCounter()];
        std::vector<uint32> foes;
        if (s.plot.side < 0)
            foes = StoryFoes(s);
        else if (Villain const* v = VillainOf(villain))
            foes = v->band;
        return ArcBegin(p, s.plot.form == P_LEADER ? 0 : villain, foes, s.plot.side < 0 ? "soldiers of " + FactionName(s.plot.faction) : BandName(foes),
                        "the saga \"" + s.title + "\"", 1);
    }

    void WorldSlain(Event const& e, Creature* /*victim*/)
    {
        if (!g_arc.stage || e.zone != g_arc.zone || (!e.arc && e.hold != g_arc.hold))
            return;
        ++g_arc.slain;
        for (ObjectGuid::LowType g : e.members)
            g_arc.helped.insert(g);
    }

    void WorldEventOver(Event const& e, Map* m)
    {
        time_t const now = GameTime::GetGameTime().count();
        if (e.type == E_FREE)
            if (auto it = g_holds.find(e.hold); it != g_holds.end())
            {
                ShowFolk(it->second, m);
                if (e.success)
                {
                    Tell(0, it->second.place + " in " + AreaName(it->second.zone) + " has been won back from the " + it->second.foeName + "!", true);
                    CharacterDatabase.Execute("DELETE FROM `personal_journey_world` WHERE `kind` = 'hold' AND `id` = {}", it->first);
                    for (ObjectGuid::LowType g : e.helped)
                        if (Player* p = ObjectAccessor::FindPlayerByLowGUID(g))
                            AddRenownTo(p, it->second.zone, 40);
                    bool const arc = g_arc.stage == 4 && g_arc.hold == it->first;
                    g_holds.erase(it);
                    if (arc)
                    {
                        g_arc.hold = 0;
                        ArcStage(5);
                    }
                }
            }
        // spies who got away: the band itself comes
        if (e.type == E_SCOUTS && !e.success && !e.arc && m)
            if (Player* p = ObjectAccessor::FindPlayerByLowGUID(e.hero); p && p->IsInWorld() && p->GetZoneId() == e.zone)
            {
                Group g;
                g.sent = true;
                g.entries = e.foes;
                g.key = e.foeName;
                g.count = 15;
                g.x = e.sx; g.y = e.sy; g.z = e.sz;
                CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(e.foes.front());
                g.faction = t ? t->faction : 0;
                g_pendingRaids.push_back({ now + 120, e.hero, "their spies came back with word of how the village is guarded", g, false });
            }
        if (!e.arc || !g_arc.stage || e.zone != g_arc.zone)
            return;
        switch (g_arc.stage)
        {
            case 1: case 2:
                if (e.success)
                    g_arc.until = std::min<time_t>(g_arc.until, now + 10 * MINUTE);   // who fights brings it to a head
                break;
            case 3:
                if (e.success)
                    ArcStage(4);
                else if (!e.helped.empty() || Rand(1, 100) <= 60)
                {
                    g_arc.hold = TakePlace(g_arc.zone, g_arc.map, g_arc.x, g_arc.y, g_arc.z, g_arc.place, g_arc.foeName, g_arc.foes, g_arc.folk, g_arc.villain);
                    ArcStage(4);
                }
                break;
            case 4:
                if (e.success && !g_arc.hold)
                    ArcStage(5);
                break;
            default: break;
        }
        SaveArc();
    }

    void WorldUpdate()
    {
        static uint32 tick = 0;
        if (++tick % 5)
            return;
        time_t const now = GameTime::GetGameTime().count();
        for (size_t i = g_pendingRaids.size(); i-- > 0;)
            if (now >= g_pendingRaids[i].at)
            {
                PendingRaid r = g_pendingRaids[i];
                g_pendingRaids.erase(g_pendingRaids.begin() + i);
                if (Player* p = ObjectAccessor::FindPlayerByLowGUID(r.hero); p && p->IsInWorld() && p->IsAlive() && !p->IsInFlight())
                    EventTry(p, r.why, "raid", &r.group, r.arc);
            }
        // held places
        for (auto it = g_holds.begin(); it != g_holds.end();)
        {
            Hold& h = it->second;
            bool open = false;
            for (auto const& [id, e] : g_events)
                open = open || e.hold == h.id;
            Map* m = sMapMgr->FindMap(h.map, 0);
            if (!open && now >= h.until)
            {
                Tell(h.zone, "The people of " + h.place + " have taken their home back from the " + h.foeName + " themselves.", false);
                CharacterDatabase.Execute("DELETE FROM `personal_journey_world` WHERE `kind` = 'hold' AND `id` = {}", h.id);
                if (g_arc.hold == h.id)
                {
                    g_arc.hold = 0;
                    if (g_arc.stage == 4)
                        ArcStage(5);
                }
                it = g_holds.erase(it);
                continue;
            }
            if (!open && m)
            {
                Player* by = nullptr;
                m->DoForAllPlayers([&](Player* p)
                {
                    if (!by && !p->GetSession()->IsBot() && p->IsAlive() && !p->IsInFlight() && !p->IsGameMaster() && p->IsWithinDist2d(h.x, h.y, 200.0f))
                        by = p;
                });
                if (by)
                    HoldOpen(h, m, by);
            }
            ++it;
        }
        // the great trouble
        Arc& a = g_arc;
        if (!a.stage)
            return;
        if (tick % 60 == 0)
            ArcSky();
        bool busy = false;
        for (auto const& [id, e] : g_events)
            busy = busy || e.zone == a.zone;
        if (now >= a.until && !busy)
        {
            if (a.stage >= 5)
            {
                a = Arc();
                SaveArc();
                return;
            }
            if (a.stage == 3)   // nobody stood in the way
                a.hold = TakePlace(a.zone, a.map, a.x, a.y, a.z, a.place, a.foeName, a.foes, a.folk, a.villain);
            if (a.stage == 4 && a.hold)
            {
                a.until = now + HOUR;   // it lasts as long as the place is held
                return;
            }
            ArcStage(a.stage + 1);
            return;
        }
        if (a.stage >= 5 || a.hold || busy || now < a.stir)
            return;
        Map* m = sMapMgr->FindMap(a.map, 0);
        Player* by = nullptr;
        if (m)
            m->DoForAllPlayers([&](Player* p)
            {
                if (!by && !p->GetSession()->IsBot() && p->IsAlive() && !p->IsInFlight() && !p->IsInCombat() && Journeying(p) && p->IsWithinDist2d(a.x, a.y, 180.0f))
                    by = p;
            });
        if (!by)
            return;
        Group g = ArcGroup();
        char const* const kind = a.stage == 1 ? "scouts" : a.stage == 2 ? (Rand(0, 1) ? "champion" : "scouts") : "raid";
        char const* const why = a.stage == 1 ? "the first of them are seen near the village" : a.stage == 2 ? "they test the village, band after band" :
                                a.stage == 3 ? "this is the great assault they have been gathering for" : "their captain himself leads them, and today it is decided";
        if (a.stage < 4)
            g.leader = 0;   // he comes last
        a.stir = now + (EventTry(by, why, kind, &g, true) ? 20 * MINUTE : 3 * MINUTE);
    }

    // ---- what comes of a choice ----------------------------------------------------------------------------------------
    void GiveOfPower(Player* p, Plot& t)
    {
        ++t.power;
        std::vector<uint32> can = PickRewards(p, J_DUNGEON, true);
        uint32 best = 0;
        for (uint32 id : can)
            if (ItemTemplate const* i = sObjectMgr->GetItemTemplate(id); i && i->InventoryType && (!best || i->Quality > sObjectMgr->GetItemTemplate(best)->Quality))
                best = id;
        // the further one goes that way, the better it pays
        for (uint32 i = 0; i < 1 + std::min<uint32>(t.power, 4) * 2; ++i)
            for (uint32 id : PickRewards(p, J_DUNGEON, true))
                if (ItemTemplate const* x = sObjectMgr->GetItemTemplate(id); x && x->InventoryType && (!best || x->Quality > sObjectMgr->GetItemTemplate(best)->Quality))
                    best = id;
        if (!best)
            return;
        ItemPosCountVec at;
        if (p->CanStoreNewItem(NULL_BAG, NULL_SLOT, at, best, 1) == EQUIP_ERR_OK)
        {
            if (Item* i = p->StoreNewItem(at, best, true))
                p->SendNewItem(i, 1, true, false);
        }
        else
            p->SendItemRetrievalMail(best, 1);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r You took something for yourself. It was not given gladly.");
    }

    void Follow(Player* p, std::string const& what, uint32 spurned, std::string const& chose)
    {
        Saga& s = g_sagas[p->GetGUID().GetCounter()];
        Plot& t = s.plot;
        time_t const now = GameTime::GetGameTime().count();
        People const* them = PeopleOf(spurned);
        uint32 const pen = them ? them->leader : t.villain;
        auto letter = [&](uint32 delay)
        {
            if (!t.spurned.empty() && pen)
                PostLetter(p, pen, them ? "From " + FactionName(spurned) : "You chose", t.spurned, delay);
        };
        auto group = [&](std::vector<uint32> const& foes, std::string const& name)
        {
            Group g;
            g.sent = true;
            g.entries = foes;
            g.key = name;
            g.count = 15;
            CreatureTemplate const* ft = sObjectMgr->GetCreatureTemplate(foes.front());
            g.faction = ft ? ft->faction : 0;
            float const a = float(Rand(0, 628)) / 100.0f;
            g.x = p->GetPositionX() + std::cos(a) * 300.0f;
            g.y = p->GetPositionY() + std::sin(a) * 300.0f;
            g.z = p->GetPositionZ();
            return g;
        };
        std::vector<uint32> const foes = StoryFoes(s);
        std::vector<uint32> soldiers;
        if (auto f = g_factionFolk.find(spurned); f != g_factionFolk.end())
            soldiers = f->second.size() > 4 ? std::vector<uint32>(f->second.begin(), f->second.begin() + 4) : f->second;
        LOG_INFO("module", "Personal Journey: {} chose \"{}\"; what follows: {}.", p->GetName(), chose, what.empty() ? "nothing" : what);
        if (what.find("power") != std::string::npos)
        {
            GiveOfPower(p, t);
            if (spurned && g_sc.weight)
                if (FactionEntry const* f = sFactionStore.LookupEntry(spurned))
                    if (int32 const loss = LossOf(p, f, int32(g_sc.weight) / 2, false))
                        p->GetReputationMgr().ModifyReputation(f, -float(loss), true);
        }
        else if (what.find("ally") != std::string::npos)
        {
            t.helped = true;
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r Someone is in your debt now, and will remember it when it counts.");
        }
        else if (what.find("hunter") != std::string::npos)
        {
            t.hunters = now + Rand(8, 30) * MINUTE;
            letter(240);
        }
        else if (what.find("feud") != std::string::npos && !soldiers.empty())
        {
            letter(120);
            if (!ArcBegin(p, 0, soldiers, "soldiers of " + FactionName(spurned), chose, 2))
                g_pendingRaids.push_back({ now + 240, p->GetGUID().GetCounter(), chose, group(soldiers, "soldiers of " + FactionName(spurned)), false });
        }
        else if (what.find("occupation") != std::string::npos && !foes.empty())
        {
            if (!ArcBegin(p, t.form == P_LEADER ? 0 : t.villain, foes, BandName(foes), chose, 3))
                g_pendingRaids.push_back({ now + 120, p->GetGUID().GetCounter(), chose, group(foes, BandName(foes)), false });
        }
        else if (what.find("raid") != std::string::npos && !foes.empty())
            g_pendingRaids.push_back({ now + 90, p->GetGUID().GetCounter(), chose, group(foes, BandName(foes)), false });
        else if (what.find("sky") != std::string::npos)
        {
            static char const* const skies[] = { "fog", "storm", "black rain", "endless night", "storm and endless night", "fog and endless night" };
            std::string const land = AreaName(p->GetZoneId());
            SetSky(p->GetZoneId(), uint16(p->GetMapId()), skies[Rand(0, 5)], 50 * MINUTE, "The sky over " + land + " changes, as if it had heard.", "The sky over " + land + " clears.");
        }
        else if (what.find("peace") != std::string::npos)
        {
            g_zoneNext[p->GetZoneId()] = now + 4 * HOUR;
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journey]|r It is quiet around here now, and it will stay so for a while.");
        }
        else
            letter(900);
    }

    // ---- what the saga brings along while the hero goes his way ---------------------------------------------------------
    void SagaSurround(Player* p, JPlayer const& jp)
    {
        if (!g_sc.on || p->GetMap()->Instanceable() || !p->IsAlive())
            return;
        auto it = g_sagas.find(p->GetGUID().GetCounter());
        if (it == g_sagas.end())
            return;
        Saga& s = it->second;
        time_t const now = GameTime::GetGameTime().count();
        // the act's own sky, as long as it goes on and the hero is in its land
        if (!s.acts.empty() && !s.acts.front().mood.empty() && s.written && jp.enabled && s.acts.front().zone == p->GetZoneId())
        {
            std::string const land = AreaName(p->GetZoneId());
            SetSky(p->GetZoneId(), uint16(p->GetMapId()), s.acts.front().mood, 240, "The sky over " + land + " changes. " + s.acts.front().title + " ...",
                   "The sky over " + land + " clears.");
        }
        // hired blades on the road, away from any town
        if (!s.plot.hunters || now < s.plot.hunters || p->IsInCombat() || p->IsInFlight() || p->IsBeingTeleported() || p->IsGameMaster() || !p->IsOutdoors() || p->HasStealthAura())
            return;
        s.plot.hunters = now + 60;
        for (Spot const& g : g_givers)
            if (g.map == p->GetMapId() && std::fabs(g.x - p->GetPositionX()) < 110.0f && std::fabs(g.y - p->GetPositionY()) < 110.0f)
                return;
        std::vector<uint32> blades;
        for (auto const& [entry, n] : g_preyCount)
            if (CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry); t && t->type == CREATURE_TYPE_HUMANOID && t->rank == CREATURE_ELITE_NORMAL &&
                HasAny(Lower(t->Name), { "mercenary", "bounty hunter", "assassin", "rogue", "enforcer", "thug", "bandit", "cutpurse", "highwayman", "brigand" }))
                blades.push_back(entry);
        if (blades.empty())
            blades = StoryFoes(s);
        if (blades.empty())
        {
            s.plot.hunters = 0;
            return;
        }
        Position at;
        if (!FindOpen(p, p->GetPositionX(), p->GetPositionY(), p->GetPositionZ(), 16.0f, 28.0f, at))
            return;
        s.plot.hunters = 0;
        uint32 const kind = blades[Rand(0, uint32(blades.size()) - 1)];
        for (uint32 i = 0; i < (p->GetGroup() ? 3u : 2u); ++i)
            if (TempSummon* c = PutFoe(p->GetMap(), kind, BesideOf(p->GetMap(), at, 4.0f), 5 * MINUTE, p->GetLevel(), 0))
            {
                if (!i)
                    c->Yell("There! That is the one we were paid for!", LANG_UNIVERSAL);
                c->AI()->AttackStart(p);
            }
        SaveSaga(p->GetGUID().GetCounter(), s);
    }

    // .journey world ...: what goes on, for everyone; the rest to try it out
    void WorldCommand(ChatHandler* handler, Player* p, std::string const& what)
    {
        time_t const now = GameTime::GetGameTime().count();
        bool const gm = handler->GetSession()->GetSecurity() >= SEC_GAMEMASTER;
        auto say = [handler](std::string const& t) { handler->SendSysMessage("|cffff8040[World]|r " + t); };
        if (gm && !what.empty())
        {
            if (what == "begin")
            {
                std::vector<Villain const*> v;
                Saga const& s = g_sagas[p->GetGUID().GetCounter()];
                if (Villain const* own = VillainOf(s.plot.villain))
                    v = { own };
                else
                    v = VillainsFor(p, FitZones(p, 60), "", {});
                say(!v.empty() && ArcBegin(p, v.front()->entry, v.front()->band, BandName(v.front()->band), "a game master", 1)
                    ? "It begins." : "Nothing can begin here: stand in a village that may fall, with no other trouble abroad.");
            }
            else if (what == "next" && g_arc.stage)
            {
                for (auto& [id, e] : g_events)
                    if (e.zone == g_arc.zone)
                    {
                        e.until = 0;
                        e.arc = false;
                    }
                if (g_arc.stage >= 5)
                {
                    g_arc = Arc();
                    SaveArc();
                }
                else
                    ArcStage(g_arc.stage + 1);
            }
            else if (what == "end")
            {
                if (g_arc.stage)
                    ArcStage(5);
                g_arc = Arc();
                SaveArc();
                say("The great trouble is over.");
            }
            else if (what == "fall")
            {
                Survey s = Look(p);
                std::vector<uint32> foes = StoryFoes(g_sagas[p->GetGUID().GetCounter()]);
                if (foes.empty() && !s.groups.empty())
                    foes = s.groups.front().entries;
                say(s.townFolk && TakePlace(p->GetZoneId(), uint16(p->GetMapId()), s.tx, s.ty, s.tz, s.place, BandName(foes), foes, s.citizens,
                                            g_sagas[p->GetGUID().GetCounter()].plot.villain) ? "So be it." : "This place cannot fall.");
            }
            else if (what == "free")
            {
                for (auto& [id, h] : g_holds)
                    h.until = 0;
                for (auto& [id, e] : g_events)
                    if (e.hold)
                        e.until = 0;
                say("The places held go back to their people.");
            }
            else if (what.rfind("sky", 0) == 0)
                say(SetSky(p->GetZoneId(), uint16(p->GetMapId()), what.substr(3), 10 * MINUTE, "The sky changes.", "The sky clears.")
                    ? "For ten minutes." : std::string("One of: ") + SkyWords + " (and no other sky over this land yet).");
            else
                say("begin, next, end, fall, free, sky <" + std::string(SkyWords) + ">");
        }
        static char const* const stages[] = { "", "signs", "raids", "the assault", "the battle that decides it", "what comes after" };
        if (g_arc.stage)
            say("The " + g_arc.foeName + " over " + AreaName(g_arc.zone) + " (" + g_arc.place + "): " + stages[std::min<uint32>(g_arc.stage, 5)] + ", " +
                std::to_string(std::max<int64>(0, int64(g_arc.until - now)) / HOUR) + " hours at most until it goes on.");
        for (auto const& [id, h] : g_holds)
            say(h.place + " in " + AreaName(h.zone) + " is held by the " + h.foeName + ", some " + std::to_string(h.left) + " of them.");
        if (!g_arc.stage && g_holds.empty())
            say("No great trouble is abroad.");
    }
