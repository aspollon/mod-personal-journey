    // ---- the plot behind a saga (included into PersonalJourney.cpp's namespace) --------------------------------
    // Chris, 2 Jan 2027: the sagas read well and told nothing - a villain who was nowhere in the game, every act another
    // foe, half the climaxes a letter to carry. So the bones are the server's now: a villain who really lives in the
    // world and the band that is his, the peoples' true standing with the hero, the road a long journey takes, and a
    // list of what the hero has really done. The model puts the flesh on them: why, who, how it is told.

    struct Villain
    {
        uint32 entry = 0;
        uint16 map = 0;
        float x = 0, y = 0, z = 0;
        uint32 zone = 0;
        uint8 level = 1;
        bool dungeon = false;             // the master of a dungeon; x/y/z are then his band's nearest ground outside
        std::string lair;                 // the dungeon's name
        std::vector<uint32> band;         // the kinds of his own people that roam the open world
    };
    std::vector<Villain> g_villains;
    std::unordered_map<uint32, std::vector<uint32>> g_factionFolk;   // a faction -> its guards and soldiers (entries)

    Villain const* VillainOf(uint32 entry)
    {
        for (Villain const& v : g_villains)
            if (v.entry == entry)
                return &v;
        return nullptr;
    }

    // the peoples whose standing makes a saga: their leader, and the lands that are theirs
    struct People { uint32 faction; uint32 leader; uint32 city; bool horde; std::vector<uint32> lands; };
    std::vector<People> const g_peoples = {
        { 72, 29611, 1519, false, { 12, 40, 44, 10 } },   // Stormwind
        { 47, 2784, 1537, false, { 1, 38, 11 } },         // Ironforge
        { 54, 7937, 1537, false, { 1, 38 } },             // Gnomeregan Exiles
        { 69, 7999, 1657, false, { 141, 148, 331 } },     // Darnassus
        { 930, 17468, 3557, false, { 3524, 3525 } },      // Exodar
        { 76, 4949, 1637, true, { 14, 17, 331 } },        // Orgrimmar
        { 530, 10540, 1637, true, { 14, 17 } },           // Darkspear Trolls
        { 81, 3057, 1638, true, { 215, 17, 406 } },       // Thunder Bluff
        { 68, 10181, 1497, true, { 85, 130, 267 } },      // Undercity
        { 911, 16802, 3487, true, { 3430, 3433 } },       // Silvermoon City
    };

    People const* PeopleOf(uint32 faction)
    {
        for (People const& e : g_peoples)
            if (e.faction == faction)
                return &e;
        return nullptr;
    }

    std::string FactionName(uint32 id)
    {
        FactionEntry const* f = sFactionStore.LookupEntry(id);
        return f && f->name[0] ? f->name[0] : "";
    }

    std::string CreatureName(uint32 entry)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(entry);
        return t ? t->Name : "";
    }

    Spot const* LeaderSpot(uint32 entry)
    {
        static std::unordered_map<uint32, Spot> cache;
        if (auto it = cache.find(entry); it != cache.end())
            return it->second.entry ? &it->second : nullptr;
        Spot s{};
        for (auto const& [spawnId, d] : sObjectMgr->GetAllCreatureData())
            if (d.id == entry)
            {
                s = { uint16(d.mapid), d.posX, d.posY, d.posZ, entry, 0 };
                s.zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, d.mapid, d.posX, d.posY, d.posZ);
                break;
            }
        cache[entry] = s;
        return s.entry ? &cache[entry] : nullptr;
    }

    char const* RankWord(ReputationRank r)
    {
        static char const* const w[] = { "hated", "hostile", "unfriendly", "neutral", "friendly", "honored", "revered", "exalted" };
        return w[std::min<uint32>(uint32(r), 7)];
    }

    bool IsFreeborn(Player* p)
    {
        return SideWord(p).rfind("a Freeborn", 0) == 0;
    }

    // The peoples' true standing with the hero; `seen` holds it as it was when the last saga was planned.
    std::string RepLine(Player* p, std::string const& seen)
    {
        std::map<uint32, int32> before;
        std::istringstream in(seen);
        for (std::string v; std::getline(in, v, ',');)
            if (size_t c = v.find(':'); c != std::string::npos)
                before[uint32(std::atoi(v.c_str()))] = std::atoi(v.c_str() + c + 1);
        std::string line = "How the peoples stand to the hero, truly:";
        for (People const& e : g_peoples)
        {
            FactionEntry const* f = sFactionStore.LookupEntry(e.faction);
            if (!f)
                continue;
            int32 now = p->GetReputationMgr().GetReputation(f);
            line += std::string(" ") + f->name[0] + " " + RankWord(p->GetReputationRank(e.faction));
            if (auto b = before.find(e.faction); b != before.end() && std::abs(now - b->second) >= 400)
                line += now > b->second ? " (warming of late)" : " (souring of late)";
            line += ";";
        }
        return line + " Folk treat the hero accordingly, and a story may turn on it.\n";
    }

    std::string RepSnapshot(Player* p)
    {
        std::string out;
        for (People const& e : g_peoples)
            if (FactionEntry const* f = sFactionStore.LookupEntry(e.faction))
                out += (out.empty() ? "" : ",") + std::to_string(e.faction) + ":" + std::to_string(p->GetReputationMgr().GetReputation(f));
        return out;
    }

    // ---- roads between the lands: which lands lie on the way from one city to another --------------------------
    std::map<uint32, std::vector<uint32>> const g_roads = {
        { 1537, { 1 } }, { 1, { 1537, 38 } }, { 38, { 1, 11, 3 } }, { 11, { 38, 45, 15, 148 } }, { 45, { 11, 267, 47 } },
        { 267, { 45, 130, 36 } }, { 130, { 267, 85 } }, { 85, { 130, 1497 } }, { 1497, { 85, 14 } },
        { 1519, { 12, 148 } }, { 12, { 1519, 40, 44, 10 } }, { 40, { 12, 10 } }, { 10, { 12, 40, 44, 33 } }, { 44, { 12, 10, 46 } },
        { 33, { 10, 17 } }, { 46, { 44, 51 } }, { 51, { 46, 3 } }, { 3, { 51, 38 } },
        { 15, { 11, 17 } }, { 17, { 15, 14, 215, 331, 406, 33 } }, { 14, { 17, 1637, 1497 } }, { 1637, { 14 } },
        { 215, { 17, 1638 } }, { 1638, { 215 } }, { 331, { 17, 148, 406 } }, { 406, { 331, 17 } },
        { 148, { 331, 11, 141, 1519 } }, { 141, { 148, 1657 } }, { 1657, { 141 } }, { 47, { 45 } }, { 36, { 267 } },
    };

    std::vector<uint32> Road(uint32 from, uint32 to)
    {
        std::map<uint32, uint32> came{ { from, from } };
        std::deque<uint32> open{ from };
        while (!open.empty() && !came.count(to))
        {
            uint32 at = open.front();
            open.pop_front();
            if (auto r = g_roads.find(at); r != g_roads.end())
                for (uint32 n : r->second)
                    if (!came.count(n) && (n == to || !g_roads.count(n) || g_roads.at(n).size() > 1))   // never through another city
                    {
                        came[n] = at;
                        open.push_back(n);
                    }
        }
        std::vector<uint32> out;
        if (!came.count(to))
            return out;
        for (uint32 at = to; at != from; at = came[at])
            out.push_back(at);
        out.push_back(from);
        std::reverse(out.begin(), out.end());
        return out;
    }

    // ---- start-up: who may stand behind a saga -----------------------------------------------------------------
    void LoadVillains()
    {
        g_villains.clear();
        g_factionFolk.clear();
        static std::set<std::string> const titles = { "captain", "lord", "lady", "king", "queen", "overlord", "warlord", "boss", "chief",
            "chieftain", "commander", "foreman", "baron", "baroness", "archmage", "high", "grand", "general", "sergeant", "lieutenant",
            "master", "prince", "princess", "marshal", "overseer", "emperor", "magister", "sister", "brother", "father", "mother", "old",
            "duke", "count", "doctor", "professor", "ambassador" };
        auto first = [](std::string const& n) { return Lower(n.substr(0, n.find(' '))); };
        std::unordered_map<std::string, std::set<uint32>> kin;      // first word of a name -> how many kinds bear it
        std::unordered_map<uint32, uint32> spawns;
        for (auto const& [spawnId, d] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(d.id);
            if (!t)
                continue;
            ++spawns[d.id];
            kin[first(t->Name)].insert(d.id);
            // the soldiers of each people, for the day the hero stands against them
            if (t->type == CREATURE_TYPE_HUMANOID && t->rank != CREATURE_ELITE_WORLDBOSS)
                if (FactionTemplateEntry const* ft = sFactionTemplateStore.LookupEntry(t->faction))
                    if (PeopleOf(ft->faction) &&
                        HasAny(Lower(t->Name), { "guard", "sentinel", "grunt", "soldier", "footman", "mountaineer", "watchman", "defender",
                                                 "brave", "peacekeeper", "militia", "marksman", "rifleman" }) &&
                        !(t->flags_extra & CREATURE_FLAG_EXTRA_TRIGGER))
                    {
                        auto& list = g_factionFolk[ft->faction];
                        if (std::find(list.begin(), list.end(), d.id) == list.end())
                            list.push_back(d.id);
                    }
        }
        auto named = [&](CreatureTemplate const* t)
        {
            std::string const& n = t->Name;
            if (n.size() < 4 || n.find('[') != std::string::npos || n.find('(') != std::string::npos || n.find("Trigger") != std::string::npos)
                return false;
            if (n.find(' ') == std::string::npos)
                return kin[first(n)].size() == 1;
            if (n.find(" the ") != std::string::npos || titles.count(first(n)))
                return true;
            return kin[first(n)].size() < 3 && (t->rank != CREATURE_ELITE_NORMAL || !t->SubName.empty());
        };
        auto fightable = [](CreatureTemplate const* t)
        {
            return !t->npcflag && !(t->flags_extra & (CREATURE_FLAG_EXTRA_TRIGGER | CREATURE_FLAG_EXTRA_CIVILIAN)) &&
                   !(t->unit_flags & (UNIT_FLAG_NON_ATTACKABLE | UNIT_FLAG_NOT_SELECTABLE | UNIT_FLAG_IMMUNE_TO_PC)) &&
                   (t->type == CREATURE_TYPE_HUMANOID || t->type == CREATURE_TYPE_UNDEAD || t->type == CREATURE_TYPE_DEMON ||
                    t->type == CREATURE_TYPE_DRAGONKIN || t->type == CREATURE_TYPE_GIANT || t->type == CREATURE_TYPE_ELEMENTAL);
        };
        std::set<uint32> had;
        for (auto const& [spawnId, d] : sObjectMgr->GetAllCreatureData())
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(d.id);
            MapEntry const* m = sMapStore.LookupEntry(d.mapid);
            if (!t || !m || m->Instanceable() || had.count(d.id) || spawns[d.id] != 1 || t->rank == CREATURE_ELITE_WORLDBOSS ||
                !fightable(t) || !named(t) || Lifeless(spawnId, d.id) || !(d.phaseMask & 1))
                continue;
            Villain v;
            v.entry = d.id;
            v.map = d.mapid;
            v.x = d.posX; v.y = d.posY; v.z = d.posZ;
            v.level = t->maxlevel;
            FactionTemplateEntry const* ft = sFactionTemplateStore.LookupEntry(t->faction);
            std::unordered_map<uint32, uint32> around;
            for (Prey const& s : g_prey)
                if (s.map == v.map && std::fabs(s.x - v.x) < 180.0f && std::fabs(s.y - v.y) < 180.0f && g_preyCount[s.entry] >= 3)
                    if (CreatureTemplate const* o = sObjectMgr->GetCreatureTemplate(s.entry); o && o->type == t->type)
                        if (FactionTemplateEntry const* of = sFactionTemplateStore.LookupEntry(o->faction);
                            o->faction == t->faction || (of && ft && of->faction == ft->faction && ft->faction != 14))
                            ++around[s.entry];
            std::vector<std::pair<uint32, uint32>> order;
            for (auto const& [e, n] : around)
                order.push_back({ n, e });
            std::sort(order.rbegin(), order.rend());
            for (auto const& [n, e] : order)
                if (v.band.size() < 5)
                    v.band.push_back(e);
            if (v.band.empty())
                continue;
            had.insert(d.id);
            g_villains.push_back(v);
        }
        // the masters of dungeons whose people roam outside as well (VanCleef and the Defias of Westfall)
        std::unordered_map<uint16, std::map<std::string, std::set<uint32>>> inside;
        for (auto const& [spawnId, d] : sObjectMgr->GetAllCreatureData())
            if (std::any_of(g_bosses.begin(), g_bosses.end(), [&](Boss const& b) { return b.map == d.mapid; }))
                if (CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(d.id); t && fightable(t) && t->Name.find(' ') != std::string::npos)
                    inside[d.mapid][first(t->Name)].insert(d.id);
        for (Boss const& b : g_bosses)
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(b.entry);
            MapEntry const* m = sMapStore.LookupEntry(b.map);
            if (!t || !m || had.count(b.entry))
                continue;
            std::string best;
            size_t kinds = 1;
            for (auto const& [word, list] : inside[b.map])
                if (list.size() > kinds && word.size() >= 4 && !titles.count(word) &&
                    std::any_of(g_prey.begin(), g_prey.end(), [&](Prey const& s) { return first(CreatureName(s.entry)) == word; }))
                {
                    best = word;
                    kinds = list.size();
                }
            if (best.empty())
                continue;
            Villain v;
            v.entry = b.entry;
            v.level = t->maxlevel;
            v.dungeon = true;
            v.lair = m->name[0];
            Prey const* closest = nullptr;
            for (Prey const& s : g_prey)
                if (g_preyCount[s.entry] >= 3 && first(CreatureName(s.entry)) == best)
                {
                    if (!closest || std::abs(int(s.maxLevel) - int(b.minLevel)) < std::abs(int(closest->maxLevel) - int(b.minLevel)))
                        closest = &s;
                    if (v.band.size() < 6 && std::find(v.band.begin(), v.band.end(), s.entry) == v.band.end())
                        v.band.push_back(s.entry);
                }
            if (!closest)
                continue;
            v.map = closest->map; v.x = closest->x; v.y = closest->y; v.z = closest->z;
            had.insert(b.entry);
            g_villains.push_back(v);
        }
        LOG_INFO("server.loading", ">> Personal Journey: {} villains with a band of their own may stand behind a saga.", g_villains.size());
    }

    uint32 VillainZone(Villain const& v)
    {
        if (!v.zone)
            const_cast<Villain&>(v).zone = sMapMgr->GetZoneId(PHASEMASK_NORMAL, v.map, v.x, v.y, v.z);
        return v.zone;
    }

    // Who could stand behind a saga of this hero: near his strength now and a little above (he grows on the way), in a
    // land he can walk, no friend of his. `lands`: only there, where any are (a people's own lands).
    std::vector<Villain const*> VillainsFor(Player* p, std::vector<uint32> const& fit, std::string const& used, std::vector<uint32> const& lands)
    {
        FactionTemplateEntry const* mine = p->GetFactionTemplateEntry();
        int32 const lvl = p->GetLevel();
        std::vector<std::pair<float, Villain const*>> can;
        for (bool wide : { false, true })   // the module makes them the hero's match when it comes to it: only the land must fit
        {
            int32 const under = wide ? 16 : 5, over = wide ? 14 : 8;
            for (Villain const& v : g_villains)
            {
                if (int32(v.level) < lvl - under || int32(v.level) > lvl + over || used.find("," + std::to_string(v.entry) + ",") != std::string::npos)
                    continue;
                CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(v.entry);
                FactionTemplateEntry const* theirs = t ? sFactionTemplateStore.LookupEntry(t->faction) : nullptr;
                if (!theirs || !mine || (!v.dungeon && Welcomes(p, theirs, mine)))
                    continue;
                uint32 zone = VillainZone(v);
                if (std::find(fit.begin(), fit.end(), zone) == fit.end())
                    continue;
                float d = v.map == p->GetMapId() ? std::hypot(v.x - p->GetPositionX(), v.y - p->GetPositionY()) : 9000.0f;
                if (!lands.empty() && std::find(lands.begin(), lands.end(), zone) == lands.end())
                    d += 20000.0f;
                can.push_back({ d + float(Rand(0, 1500)), &v });
            }
            if (can.size() >= 3)
                break;
        }
        std::sort(can.begin(), can.end());
        std::vector<Villain const*> out;
        for (auto const& [d, v] : can)
            if (out.size() < 6 && std::find(out.begin(), out.end(), v) == out.end())
                out.push_back(v);
        return out;
    }

    std::string KindOf(uint32 entry);

    std::string VillainText(Villain const& v)
    {
        CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(v.entry);
        std::string out = t ? t->Name : "?";
        if (t && !t->SubName.empty())
            out += " <" + t->SubName + ">";
        std::string kind = KindOf(v.entry);
        if (!kind.empty())
            out += " (" + kind + ")";
        out += v.dungeon ? ", master of " + v.lair + ", whose people roam " + AreaName(VillainZone(v)) : " in " + PlaceOf(v.map, v.x, v.y, v.z);
        out += "; the band:";
        for (size_t i = 0; i < v.band.size(); ++i)
            out += (i ? ", " : " ") + CreatureName(v.band[i]);
        return out;
    }

    // ---- what is kept of a plot ---------------------------------------------------------------------------------
    enum PlotForm : uint8 { P_OLD = 0, P_HUNT = 1, P_PEOPLE = 2, P_ROAD = 3, P_LEADER = 4, P_WEAPON = 5 };

    struct Plot
    {
        uint8 form = P_OLD;
        uint32 villain = 0;
        uint32 faction = 0;            // the people a saga turns on
        int32 side = 0;                // for them (1), against them (-1), not chosen yet (0)
        uint32 len = 0;                // acts of this saga
        uint32 from = 0, to = 0;       // a long road: the leader who sends the hero, and the one who receives him
        std::vector<uint32> route;     // its lands, one an act
        std::string deeds;             // what the hero has really done, a line each
        std::string seen;              // the peoples' standing when this saga was planned
        std::string used;              // ",entry,entry," villains of earlier sagas
        std::string letter;            // what the villain writes to the hero when they cross his path
        std::string consA, consB;      // what follows from the two ways of an open choice
        std::string spurned;           // what the people turned down will write
        uint32 weight = 0;             // how much standing the open choice moves (0: the usual)
        uint32 power = 0;              // times the hero chose power for themselves
        uint32 slain = 0;              // foes of this saga's villain brought down
        uint32 lastForm = 0;
        bool veiled = false;           // the hero does not know yet who is behind it
        bool helped = false;           // someone owes the hero: they come to the next great fight
        bool turned = false;           // the people's question was asked
        bool met = false;              // the villain's letter was sent
        bool arced = false;            // this saga's trouble has reached the whole land
        time_t hunters = 0;            // when hired blades catch up with the hero
    };

    std::string PlotText(Plot const& t)
    {
        auto flat = [](std::string s) { std::replace_if(s.begin(), s.end(), [](char c) { return c == '\t' || c == '\r'; }, ' '); return s; };
        std::string route, deeds = flat(t.deeds), letter = flat(t.letter), sp = flat(t.spurned);
        for (uint32 z : t.route)
            route += (route.empty() ? "" : ",") + std::to_string(z);
        for (std::string* s : { &deeds, &letter, &sp })
            std::replace(s->begin(), s->end(), '\n', '\x1f');
        std::ostringstream o;
        o << "form\t" << uint32(t.form) << "\nvillain\t" << t.villain << "\nfaction\t" << t.faction << "\nside\t" << t.side << "\nlen\t" << t.len
          << "\nfrom\t" << t.from << "\nto\t" << t.to << "\nroute\t" << route << "\ndeeds\t" << deeds << "\nseen\t" << t.seen << "\nused\t" << t.used
          << "\nletter\t" << letter << "\nconsA\t" << t.consA << "\nconsB\t" << t.consB << "\nspurned\t" << sp << "\nweight\t" << t.weight
          << "\npower\t" << t.power << "\nslain\t" << t.slain << "\nlastForm\t" << t.lastForm << "\nveiled\t" << t.veiled << "\nhelped\t" << t.helped << "\nturned\t"
          << t.turned << "\nmet\t" << t.met << "\narced\t" << t.arced << "\nhunters\t" << uint64(t.hunters) << "\n";
        return o.str();
    }

    Plot PlotFrom(std::string const& text)
    {
        Plot t;
        std::map<std::string, std::string> f;
        std::istringstream in(text);
        for (std::string l; std::getline(in, l);)
            if (size_t c = l.find('\t'); c != std::string::npos)
                f[l.substr(0, c)] = l.substr(c + 1);
        auto num = [&](char const* k) { return uint32(std::strtoul(f[k].c_str(), nullptr, 10)); };
        auto text2 = [&](char const* k) { std::string s = f[k]; std::replace(s.begin(), s.end(), '\x1f', '\n'); return s; };
        t.form = uint8(num("form")); t.villain = num("villain"); t.faction = num("faction"); t.side = std::atoi(f["side"].c_str());
        t.len = num("len"); t.from = num("from"); t.to = num("to");
        std::istringstream r(f["route"]);
        for (std::string z; std::getline(r, z, ',');)
            if (uint32 id = uint32(std::atoi(z.c_str())))
                t.route.push_back(id);
        t.deeds = text2("deeds"); t.seen = f["seen"]; t.used = f["used"]; t.letter = text2("letter");
        t.consA = f["consA"]; t.consB = f["consB"]; t.spurned = text2("spurned"); t.weight = num("weight"); t.power = num("power");
        t.slain = num("slain"); t.lastForm = num("lastForm"); t.helped = num("helped"); t.veiled = num("veiled"); t.turned = num("turned"); t.met = num("met");
        t.arced = num("arced"); t.hunters = time_t(num("hunters"));
        return t;
    }

    // one more thing the hero has really done; the last dozen are kept
    void AddDeed(Plot& t, std::string const& what)
    {
        t.deeds += (t.deeds.empty() ? "" : "\n") + what;
        while (std::count(t.deeds.begin(), t.deeds.end(), '\n') > 13)
            t.deeds.erase(0, t.deeds.find('\n') + 1);
    }

    std::string DeedLines(Plot const& t, size_t most)
    {
        std::vector<std::string> l;
        std::istringstream in(t.deeds);
        for (std::string s; std::getline(in, s);)
            l.push_back(s);
        std::string out;
        for (size_t i = l.size() > most ? l.size() - most : 0; i < l.size(); ++i)
            out += "- " + l[i] + "\n";
        return out;
    }

    // a letter in the post, in plain words already written
    void PostLetter(Player* p, uint32 from, std::string const& subject, std::string const& body, uint32 delay)
    {
        if (body.size() < 20)
            return;
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        MailDraft(subject.substr(0, 60), Named(p, body, true)).SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()),
            MailSender(MAIL_CREATURE, from), MAIL_CHECK_MASK_NONE, delay);
        CharacterDatabase.CommitTransaction(trans);
    }
