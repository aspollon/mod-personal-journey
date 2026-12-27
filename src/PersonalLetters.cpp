/*
 * mod-personal-journey - letters: now and then someone the hero knows writes to them. Quest givers they did tasks
 * for, and bots they talked or travelled with. The hero can answer either way: a bot by the mail's own Reply, an
 * NPC by writing to its name (the add-on frees the Reply button for it). Letters are rare by design.
 * Released under GNU AGPL v3: https://github.com/azerothcore/azerothcore-wotlk/blob/master/LICENSE-AGPL3
 */

#include "CharacterCache.h"
#include "Chat.h"
#include "CoaChatBridge.h"
#include "CommandScript.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Group.h"
#include "Log.h"
#include "Mail.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Opcodes.h"
#include "PersonalJourney.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include <algorithm>
#include <cctype>
#include <ctime>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    enum LetterKind : uint8 { LK_NPC = 0, LK_BOT = 1 };

    struct LetterConfig
    {
        bool enabled = true, npcs = true, bots = true;
        uint32 perDay = 1;            // letters a hero gets unasked in a day; answers to their own come on top
        uint32 senderDays = 3;        // one writer writes at most this often
        uint32 knownDays = 30;        // a writer the hero has not dealt with for longer has gone quiet
        uint32 chance = 20;           // percent, at each look
        uint32 lookMinutes = 30;      // how often the post looks for a letter to write
        uint32 delayMin = 20, delayMax = 120;     // minutes a letter travels
        uint32 replyMin = 30, replyMax = 180;     // minutes before an answer to the hero's letter is written
        uint32 maxTokens = 700;
    } g_lc;

    struct LetterContact
    {
        uint8 kind = LK_NPC;
        uint32 id = 0;                // creature entry, or the bot's character guid
        std::string name, about;      // about: what they last went through together
        uint32 met = 0, deeds = 0, lastLetter = 0;
    };

    struct LetterHero
    {
        std::vector<LetterContact> contacts;
        uint32 day = 0, today = 0, lastLetter = 0;
        time_t nextLook = 0;
        bool writing = false;
    };
    std::unordered_map<ObjectGuid::LowType, LetterHero> g_letterHeroes;   // world thread

    struct LetterWritten { ObjectGuid::LowType guid; uint8 kind; uint32 id; std::string name; bool reply, quick; uint32 answers; bool ok; std::string text; };
    std::mutex g_letterLock;
    std::vector<LetterWritten> g_letterDone;                              // filled by worker threads

    std::string const LetterSchema = R"({"type":"object","properties":{"subject":{"type":"string"},"body":{"type":"string"},)"
                                     R"("hero_tone":{"type":"integer"}},"required":["subject","body"]})";

    std::string LetterPartnerKey(uint8 kind, uint32 id) { return (kind == 0 ? "n" : "b") + std::to_string(id); }

    uint32 LetterNow() { return uint32(GameTime::GetGameTime().count()); }
    uint32 LetterDay() { return LetterNow() / 86400; }

    std::string LetterEsc(std::string s)
    {
        CharacterDatabase.EscapeString(s);
        return s;
    }

    std::string LetterLower(std::string s)
    {
        std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
        return s;
    }

    void LetterWhisper(Player* p, std::string const& msg)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, msg);
        p->SendDirectMessage(&data);
    }

    // the add-on frees the Reply button on these writers' letters
    void SendLetterContacts(Player* p, LetterHero const& h)
    {
        std::string names;
        for (LetterContact const& c : h.contacts)
            if (c.kind == LK_NPC && names.size() + c.name.size() < 230)
                names += (names.empty() ? "" : "\t") + c.name;   // not '|': the client reads |T, |H... as escapes
        LetterWhisper(p, "PJ\tLETTERS\t" + names);
    }

    void LoadLetters(Player* p)
    {
        LetterHero h;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (QueryResult r = CharacterDatabase.Query("SELECT `kind`, `id`, `name`, `about`, `met`, `deeds`, `last_letter` FROM "
                                                    "`character_personal_journey_contacts` WHERE `guid` = {}", guid))
            do
            {
                Field* f = r->Fetch();
                LetterContact c;
                c.kind = f[0].Get<uint8>(); c.id = f[1].Get<uint32>(); c.name = f[2].Get<std::string>(); c.about = f[3].Get<std::string>();
                c.met = f[4].Get<uint32>(); c.deeds = f[5].Get<uint32>(); c.lastLetter = f[6].Get<uint32>();
                h.contacts.push_back(c);
            } while (r->NextRow());
        if (QueryResult r = CharacterDatabase.Query("SELECT `day`, `today`, `last_letter` FROM `character_personal_journey_post` WHERE `guid` = {}", guid))
        {
            Field* f = r->Fetch();
            h.day = f[0].Get<uint32>(); h.today = f[1].Get<uint32>(); h.lastLetter = f[2].Get<uint32>();
        }
        h.nextLook = time_t(LetterNow() + 600);   // not in the first minutes of a login
        g_letterHeroes[guid] = h;
        SendLetterContacts(p, g_letterHeroes[guid]);
    }

    void SaveLetterContact(ObjectGuid::LowType guid, LetterContact const& c)
    {
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_contacts` (`guid`, `kind`, `id`, `name`, `about`, `met`, `deeds`, "
                                  "`last_letter`) VALUES ({}, {}, {}, '{}', '{}', {}, {}, {})", guid, c.kind, c.id, LetterEsc(c.name),
                                  LetterEsc(c.about.substr(0, 250)), c.met, c.deeds, c.lastLetter);
    }

    void SaveLetterPost(ObjectGuid::LowType guid, LetterHero const& h)
    {
        CharacterDatabase.Execute("REPLACE INTO `character_personal_journey_post` (`guid`, `day`, `today`, `last_letter`) VALUES ({}, {}, {}, {})",
                                  guid, h.day, h.today, h.lastLetter);
    }

    LetterContact* FindLetterContact(LetterHero& h, uint8 kind, uint32 id)
    {
        for (LetterContact& c : h.contacts)
            if (c.kind == kind && c.id == id)
                return &c;
        return nullptr;
    }

    // someone the hero dealt with: they may write later
    void MeetWriter(Player* p, uint8 kind, uint32 id, std::string const& name, std::string const& about, bool deed)
    {
        auto it = g_letterHeroes.find(p->GetGUID().GetCounter());
        if (it == g_letterHeroes.end() || name.empty())
            return;
        LetterContact* c = FindLetterContact(it->second, kind, id);
        bool const fresh = !c;
        if (fresh)
        {
            it->second.contacts.push_back(LetterContact());
            c = &it->second.contacts.back();
            c->kind = kind; c->id = id; c->name = name;
        }
        if (!fresh && !deed && c->met + 600 > LetterNow())
            return;   // a talk goes on: noted once
        c->about = about;
        c->met = LetterNow();
        if (deed)
            ++c->deeds;
        SaveLetterContact(it->first, *c);
        if (fresh && kind == LK_NPC)
            SendLetterContacts(p, it->second);
    }

    std::string LetterField(std::string const& text, char const* key)
    {
        std::string const k = std::string("\"") + key + "\"";
        size_t at = text.find(k);
        if (at == std::string::npos)
            return "";
        at = text.find(':', at + k.size());
        if (at == std::string::npos)
            return "";
        at = text.find('"', at);
        if (at == std::string::npos)
            return "";
        std::string out;
        for (size_t i = at + 1; i < text.size(); ++i)
        {
            char ch = text[i];
            if (ch == '\\' && i + 1 < text.size())
            {
                char n = text[++i];
                out += n == 'n' ? '\n' : n == 't' ? ' ' : n;
            }
            else if (ch == '"')
                break;
            else
                out += ch;
        }
        return out;
    }

    // what passed between them in letters, oldest first
    std::string LetterHistory(ObjectGuid::LowType guid, uint8 kind, uint32 id, std::string const& hero, std::string const& writer)
    {
        std::vector<std::string> lines;
        if (QueryResult r = CharacterDatabase.Query("SELECT `from_hero`, `body` FROM `character_personal_journey_letters` WHERE `guid` = {} AND "
                                                    "`kind` = {} AND `contact` = {} ORDER BY `id` DESC LIMIT 4", guid, kind, id))
            do
            {
                Field* f = r->Fetch();
                std::string body = f[1].Get<std::string>();
                if (body.size() > 500)
                    body = body.substr(0, 500) + " ...";
                lines.push_back((f[0].Get<uint8>() ? hero : writer) + " wrote: " + body);
            } while (r->NextRow());
        std::string out;
        for (auto i = lines.rbegin(); i != lines.rend(); ++i)
            out += "- " + *i + "\n";
        return out;
    }

    std::string LetterBotLine(uint32 botGuid)
    {
        CharacterCacheEntry const* e = sCharacterCache->GetCharacterCacheByGuid(ObjectGuid::Create<HighGuid::Player>(botGuid));
        if (!e)
            return "";
        ChrRacesEntry const* race = sChrRacesStore.LookupEntry(e->Race);
        ChrClassesEntry const* cls = sChrClassesStore.LookupEntry(e->Class);
        std::string line = "a level " + std::to_string(e->Level) + " " + (race ? race->name[0] : "") + " " + (cls ? cls->name[0] : "") +
                           ", an adventurer like the hero";
        if (Player* bot = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(botGuid)))
        {
            for (auto const& fn : CoaChatBridge::Personas())
                if (fn)
                {
                    std::string s = fn(bot);
                    if (!s.empty())
                        line += ". " + s;
                }
        }
        return line;
    }

    // `heroWrote`: the hero's own letter this one answers ("" for one written unasked)
    bool WriteLetter(Player* p, LetterContact const& c, std::string const& heroWrote, uint32 answers, bool quick = false)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        std::string const hero = p->GetName();
        std::ostringstream s;
        s << "You write one letter in World of Warcraft (Conquest of Azeroth), sent by mail to " << hero << ": "
          << PersonalJourney_Hero(p) << ". Write in English, in the world's own voice, no game terms like 'quest', 'level' or 'XP'.\n";
        std::string const sheet = CoaChatBridge::Sheet(p);
        if (!sheet.empty())
            s << "Who " << hero << " is, in their own words (let it colour the letter, do not retell it):" << sheet << "\n";
        if (c.kind == LK_NPC)
        {
            CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(c.id);
            s << "You are " << c.name << (t && !t->SubName.empty() ? " <" + t->SubName + ">" : std::string()) << ", someone " << hero
              << " did tasks for. The last of them: " << c.about << "\n";
            std::string known = CoaChatBridge::Recall(p, c.id, c.about, 4);
            if (!known.empty())
                s << "What you know of " << hero << " (from your own dealings, or heard - a rumour may be asked about, as something heard):\n" << known;
        }
        else
        {
            s << "You are " << c.name << ", " << LetterBotLine(c.id) << ". You know " << hero << " from the road: " << c.about << "\n";
            std::string own = CoaChatBridge::RecallPartner(p, LetterPartnerKey(c.kind, c.id), c.about, 4);
            if (!own.empty())
                s << "What you went through with " << hero << " yourself:\n" << own;
        }
        std::string const stand = CoaChatBridge::StandingLine(p, LetterPartnerKey(c.kind, c.id));
        if (!stand.empty())
            s << stand << " Let it show in the letter: warm, cool, or sharp, as you feel.\n";
        std::string const saga = PersonalJourney_SagaNow(p);
        if (!saga.empty())
            s << hero << "'s own story now (touch on it only where it concerns you, and never give away more than you could know): " << saga << "\n";
        std::string const past = LetterHistory(guid, c.kind, c.id, hero, c.name);
        if (!past.empty())
            s << "Your letters so far:\n" << past;
        if (!heroWrote.empty())
            s << hero << " just wrote to you:\n\"" << heroWrote << "\"\nAnswer it: take up what they said and asked. Also rate"
                 " how their letter made you feel about them, from -3 (insulting) through 0 to 3 (kind), as hero_tone.\n";
        else if (c.kind == LK_NPC)
            s << "Why you write now (pick what fits you): thanks or news after the task, how things stand since, a worry, a small"
                 " favour to ask, or a rumour about " << hero << " you want to hear the truth of.\n";
        else
            s << "Why you write now (pick what fits): what you have been through since you parted, a place or a danger worth a"
                 " warning, a question about how " << hero << " fares, or the wish to travel together again.\n";
        s << "Keep to how you speak (your people and your trade). At most 120 words, signed with your name. The subject: a few words,"
             " no quotes. Answer as JSON: {\"subject\": \"...\", \"body\": \"...\"" << (heroWrote.empty() ? "" : ", \"hero_tone\": 0")
          << "}.\n";

        uint8 const kind = c.kind;
        uint32 const id = c.id;
        std::string const name = c.name;
        bool const reply = !heroWrote.empty();
        return CoaChatBridge::GenerateJson(s.str(), g_lc.maxTokens, LetterSchema,
            [guid, kind, id, name, reply, quick, answers](bool ok, std::string const& text)
            {
                std::lock_guard<std::mutex> lock(g_letterLock);
                g_letterDone.push_back({ guid, kind, id, name, reply, quick, answers, ok, text });
            });
    }

    void PostLetter(LetterWritten const& w)
    {
        auto it = g_letterHeroes.find(w.guid);
        if (it != g_letterHeroes.end())
            it->second.writing = false;
        if (w.answers)   // answered or not, the hero's letter is not taken up again
            CharacterDatabase.Execute("UPDATE `character_personal_journey_letters` SET `reply_at` = 0 WHERE `id` = {}", w.answers);
        std::string subject = LetterField(w.text, "subject"), body = LetterField(w.text, "body");
        if (!w.ok || body.empty())
        {
            LOG_INFO("module", "Personal Journey: a letter from {} could not be written.", w.name);
            return;
        }
        if (subject.empty())
            subject = w.reply ? "Re: your letter" : "A letter";
        subject = subject.substr(0, 60);
        body = body.substr(0, 1500);

        Player* p = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(w.guid));
        if (p && w.reply)
        {
            std::string tone = w.text.substr(std::min(w.text.size(), w.text.find("\"hero_tone\"")));
            size_t at = tone.find_first_of("-0123456789");
            int t = at == std::string::npos ? 0 : std::atoi(tone.c_str() + at);
            CoaChatBridge::AddStanding(p, LetterPartnerKey(w.kind, w.id), w.name, std::clamp(t, -3, 3) * 10);
        }
        uint32 const delay = w.quick ? 30 : 60 * (w.reply ? urand(2, 8) : urand(g_lc.delayMin, std::max(g_lc.delayMin, g_lc.delayMax)));
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        MailSender sender = w.kind == LK_NPC ? MailSender(MAIL_CREATURE, w.id) : MailSender(MAIL_NORMAL, w.id);
        MailDraft(subject, body).SendMailTo(trans, MailReceiver(p, w.guid), sender, MAIL_CHECK_MASK_NONE, delay);
        CharacterDatabase.CommitTransaction(trans);
        CharacterDatabase.Execute("INSERT INTO `character_personal_journey_letters` (`guid`, `kind`, `contact`, `from_hero`, `subject`, `body`, `at`, "
                                  "`reply_at`) VALUES ({}, {}, {}, 0, '{}', '{}', {}, 0)", w.guid, w.kind, w.id, LetterEsc(subject), LetterEsc(body), LetterNow());
        if (it != g_letterHeroes.end())
        {
            if (LetterContact* c = FindLetterContact(it->second, w.kind, w.id))
            {
                c->lastLetter = LetterNow();
                SaveLetterContact(w.guid, *c);
            }
            if (!w.reply)
            {
                it->second.lastLetter = LetterNow();
                SaveLetterPost(w.guid, it->second);
            }
        }
        LOG_INFO("module", "Personal Journey: {} writes to {} ({}).", w.name, p ? p->GetName() : std::to_string(w.guid), subject);
        PersonalJourney_TextLog(p, "letter from " + w.name, subject + "\n" + body);
    }

    // a letter of the hero's own to one of their writers, answered after a while
    void HeroWroteLetter(Player* p, uint8 kind, uint32 id, std::string const& subject, std::string const& body)
    {
        std::string text = (subject.empty() ? "" : subject + ": ") + body;
        CharacterDatabase.Execute("INSERT INTO `character_personal_journey_letters` (`guid`, `kind`, `contact`, `from_hero`, `subject`, `body`, `at`, "
                                  "`reply_at`) VALUES ({}, {}, {}, 1, '{}', '{}', {}, {})", p->GetGUID().GetCounter(), kind, id,
                                  LetterEsc(subject.substr(0, 60)), LetterEsc(text.substr(0, 1500)), LetterNow(),
                                  LetterNow() + 60 * urand(g_lc.replyMin, std::max(g_lc.replyMin, g_lc.replyMax)));
    }

    // the hero's letters whose time for an answer has come
    void AnswerLetters(Player* p, LetterHero& h)
    {
        if (h.writing)
            return;
        QueryResult r = CharacterDatabase.Query("SELECT `id`, `kind`, `contact`, `body` FROM `character_personal_journey_letters` WHERE `guid` = {} "
                                                "AND `from_hero` = 1 AND `reply_at` > 0 AND `reply_at` <= {} ORDER BY `id` LIMIT 1",
                                                p->GetGUID().GetCounter(), LetterNow());
        if (!r)
            return;
        Field* f = r->Fetch();
        LetterContact* c = FindLetterContact(h, f[1].Get<uint8>(), f[2].Get<uint32>());
        if (!c || !WriteLetter(p, *c, f[3].Get<std::string>(), f[0].Get<uint32>()))
        {
            CharacterDatabase.Execute("UPDATE `character_personal_journey_letters` SET `reply_at` = 0 WHERE `id` = {}", f[0].Get<uint32>());
            return;
        }
        h.writing = true;
    }

    // friends write more often; a cool or sour standing less
    uint32 LetterWeight(LetterContact const& c, int32 stand)
    {
        return uint32(std::max<int32>(1, 2 + int32(std::min<uint32>(c.deeds, 5)) + stand / 60));
    }

    // `force`: a test from the command, past the day's limit and the dice
    bool LookForLetter(Player* p, LetterHero& h, bool force)
    {
        if (h.writing)
            return false;
        uint32 const now = LetterNow();
        if (h.day != LetterDay())
        {
            h.day = LetterDay();
            h.today = 0;
        }
        if (!force && (h.today >= g_lc.perDay || now < h.lastLetter + 4 * 3600 || urand(1, 100) > g_lc.chance))
            return false;
        std::vector<LetterContact*> may;
        uint32 weight = 0;
        for (LetterContact& c : h.contacts)
        {
            if ((c.kind == LK_NPC && !g_lc.npcs) || (c.kind == LK_BOT && !g_lc.bots))
                continue;
            if (!force && (now < c.lastLetter + g_lc.senderDays * 86400 || now > c.met + g_lc.knownDays * 86400))
                continue;
            int32 const stand = CoaChatBridge::Standing(p, LetterPartnerKey(c.kind, c.id));
            if (stand <= -300)
                continue;   // they want nothing more to do with the hero
            may.push_back(&c);
            weight += LetterWeight(c, stand);
        }
        if (may.empty())
            return false;
        uint32 roll = urand(1, weight);
        LetterContact* pick = may.back();
        for (LetterContact* c : may)
        {
            uint32 w = LetterWeight(*c, CoaChatBridge::Standing(p, LetterPartnerKey(c->kind, c->id)));
            if (roll <= w) { pick = c; break; }
            roll -= w;
        }
        if (!WriteLetter(p, *pick, "", 0, force))
            return false;
        h.writing = true;
        ++h.today;
        SaveLetterPost(p->GetGUID().GetCounter(), h);
        return true;
    }

    // the bots in the hero's group went through it with them
    void LetterGroupBots(Player* p, std::string const& about)
    {
        Group* g = p->GetGroup();
        if (!g)
            return;
        for (GroupReference* ref = g->GetFirstMember(); ref; ref = ref->next())
            if (Player* m = ref->GetSource())
                if (m != p && m->GetSession() && m->GetSession()->IsBot())
                {
                    MeetWriter(p, LK_BOT, m->GetGUID().GetCounter(), m->GetName(), about, true);
                    CoaChatBridge::AddStanding(p, LetterPartnerKey(LK_BOT, m->GetGUID().GetCounter()), m->GetName(), 15);
                }
    }

    std::string LetterReadString(WorldPacket& w, bool& ok)
    {
        std::string s;
        try { w >> s; } catch (...) { ok = false; }
        return s;
    }
}

void PersonalLetters_TaskDone(Player* p, uint32_t giverEntry, std::string const& giverKey, std::string const& giverName,
                              std::string const& title, std::string const& objective)
{
    CreatureTemplate const* t = sObjectMgr->GetCreatureTemplate(giverEntry);
    // the standing goes to the very person (Kerna Barrelpick), not to everyone of their kind; letters or not
    if (t)
        CoaChatBridge::AddStanding(p, giverKey.empty() ? LetterPartnerKey(LK_NPC, giverEntry) : giverKey,
                                   giverName.empty() ? t->Name : giverName, 25);
    if (!g_lc.enabled)
        return;
    std::string const about = "\"" + title + "\" - " + objective;
    if (t)
        MeetWriter(p, LK_NPC, giverEntry, t->Name, about, true);
    LetterGroupBots(p, "you did this together: " + about);
}

class PersonalLettersPlayer : public PlayerScript
{
public:
    PersonalLettersPlayer() : PlayerScript("PersonalLettersPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_LOGOUT, PLAYERHOOK_ON_DELETE,
                                                                       PLAYERHOOK_CAN_PLAYER_USE_PRIVATE_CHAT, PLAYERHOOK_CAN_SEND_MAIL }) { }

    void OnPlayerLogin(Player* player) override
    {
        if (g_lc.enabled && player->GetSession() && !player->GetSession()->IsBot())
            LoadLetters(player);
    }

    void OnPlayerLogout(Player* player) override
    {
        g_letterHeroes.erase(player->GetGUID().GetCounter());
    }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_contacts` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_letters` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_personal_journey_post` WHERE `guid` = {}", guid.GetCounter());
    }

    // a talk with a bot: it may write later
    bool OnPlayerCanUseChat(Player* player, uint32 /*type*/, uint32 /*language*/, std::string& /*msg*/, Player* receiver) override
    {
        if (receiver && receiver->GetSession() && receiver->GetSession()->IsBot() && player->GetSession() && !player->GetSession()->IsBot())
            MeetWriter(player, LK_BOT, receiver->GetGUID().GetCounter(), receiver->GetName(), "you talked with each other in " +
                 std::string(receiver->GetMap() ? receiver->GetMap()->GetMapName() : "the world"), false);
        return true;
    }

    // a letter to a bot goes out as any letter; the bot answers it later (bots never read their mail)
    bool OnPlayerCanSendMail(Player* player, ObjectGuid receiverGuid, ObjectGuid /*mailbox*/, std::string& subject, std::string& body,
                             uint32 /*money*/, uint32 /*COD*/, Item* /*item*/) override
    {
        auto it = g_letterHeroes.find(player->GetGUID().GetCounter());
        if (!g_lc.enabled || it == g_letterHeroes.end() || body.empty())
            return true;
        LetterContact* c = FindLetterContact(it->second, LK_BOT, receiverGuid.GetCounter());
        if (!c)
            return true;
        // called once for each attached item: one answer per letter
        static std::unordered_map<ObjectGuid::LowType, std::pair<uint32, size_t>> last;
        auto& l = last[it->first];
        size_t const h = std::hash<std::string>()(body);
        if (l.first + 5 > LetterNow() && l.second == h)
            return true;
        l = { LetterNow(), h };
        HeroWroteLetter(player, LK_BOT, c->id, subject, body);
        return true;
    }
};

// A letter to an NPC the hero knows: no character has that name, so the mail handler would refuse it. Taken here.
class PersonalLettersServer : public ServerScript
{
public:
    PersonalLettersServer() : ServerScript("PersonalLettersServer", { SERVERHOOK_CAN_PACKET_RECEIVE }) { }

    bool CanPacketReceive(WorldSession* session, WorldPacket const& packet) override   // the const one: ScriptMgr calls only that
    {
        if (packet.GetOpcode() != CMSG_SEND_MAIL || !g_lc.enabled || !session)
            return true;
        Player* p = session->GetPlayer();
        if (!p)
            return true;
        auto it = g_letterHeroes.find(p->GetGUID().GetCounter());
        if (it == g_letterHeroes.end())
            return true;
        WorldPacket w(packet);
        w.rpos(0);
        bool ok = true;
        ObjectGuid mailbox;
        try { w >> mailbox; } catch (...) { return true; }
        std::string const to = LetterLower(LetterReadString(w, ok));
        std::string const subject = LetterReadString(w, ok);
        std::string const body = LetterReadString(w, ok);
        if (!ok || to.empty())
            return true;
        // the client may tidy the name like a character's (no spaces, first letter only capital, cut at a space):
        // compare letters alone, a cut name by its start, and with several such writers take the latest
        auto letters = [](std::string const& t)
        {
            std::string o;
            for (char ch : t)
                if (std::isalpha(static_cast<unsigned char>(ch)))
                    o += char(std::tolower(static_cast<unsigned char>(ch)));
            return o;
        };
        std::string const want = letters(to);
        if (want.empty())
            return true;
        LetterContact const* best = nullptr;
        for (LetterContact const& c : it->second.contacts)
        {
            if (c.kind != LK_NPC)
                continue;
            std::string const have = letters(c.name);
            if ((have == want || (want.size() >= 4 && have.compare(0, want.size(), want) == 0)) && (!best || c.lastLetter > best->lastLetter))
                best = &c;
        }
        if (!best)
        {
            LOG_INFO("module", "Personal Journey: {} wrote to \"{}\", who is none of the writers they know.", p->GetName(), to);
            return true;
        }
        if (!body.empty())
            HeroWroteLetter(p, LK_NPC, best->id, subject, body);
        p->SendMailResult(0, MAIL_SEND, MAIL_OK);
        return false;   // attachments and money stay with the hero: a courier only carries words
    }
};

class PersonalLettersWorld : public WorldScript
{
public:
    PersonalLettersWorld() : WorldScript("PersonalLettersWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        g_lc.enabled = sConfigMgr->GetOption<bool>("PersonalJourney.Letters.Enable", true);
        g_lc.npcs = sConfigMgr->GetOption<bool>("PersonalJourney.Letters.FromNpcs", true);
        g_lc.bots = sConfigMgr->GetOption<bool>("PersonalJourney.Letters.FromBots", true);
        g_lc.perDay = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.PerDay", 1);
        g_lc.senderDays = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.SenderDays", 3);
        g_lc.knownDays = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.KnownDays", 30);
        g_lc.chance = std::min<uint32>(100, sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.Chance", 20));
        g_lc.lookMinutes = std::max<uint32>(1, sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.LookMinutes", 30));
        g_lc.delayMin = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.DelayMin", 20);
        g_lc.delayMax = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.DelayMax", 120);
        g_lc.replyMin = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.ReplyMin", 30);
        g_lc.replyMax = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.ReplyMax", 180);
        g_lc.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.Letters.MaxTokens", 700);
    }

    void OnUpdate(uint32 diff) override
    {
        std::vector<LetterWritten> done;
        {
            std::lock_guard<std::mutex> lock(g_letterLock);
            done.swap(g_letterDone);
        }
        for (LetterWritten const& w : done)
            PostLetter(w);
        if (!g_lc.enabled)
            return;
        _timer += diff;
        if (_timer < 10000)
            return;
        _timer = 0;
        time_t const now = time_t(LetterNow());
        for (auto& [guid, h] : g_letterHeroes)
        {
            Player* p = ObjectAccessor::FindConnectedPlayer(ObjectGuid::Create<HighGuid::Player>(guid));
            if (!p || !p->IsInWorld())
                continue;
            AnswerLetters(p, h);
            if (now < h.nextLook)
                continue;
            h.nextLook = now + g_lc.lookMinutes * 60;
            if (PersonalJourney_On(p))
                LookForLetter(p, h, false);
        }
    }

private:
    uint32 _timer = 0;
};

class PersonalLettersCommand : public CommandScript
{
public:
    PersonalLettersCommand() : CommandScript("PersonalLettersCommand") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable letters =
        {
            { "status", HandleStatus, SEC_PLAYER, Console::No },
            { "test", HandleTest, SEC_GAMEMASTER, Console::No },
        };
        static ChatCommandTable root = { { "letters", letters } };
        return root;
    }

    static bool HandleStatus(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        auto it = g_letterHeroes.find(p->GetGUID().GetCounter());
        if (!g_lc.enabled || it == g_letterHeroes.end())
        {
            handler->SendSysMessage("Letters are off.");
            return true;
        }
        handler->PSendSysMessage("Letters today: {} of {}. Who may write to you:", it->second.today, g_lc.perDay);
        uint32 const now = LetterNow();
        for (LetterContact const& c : it->second.contacts)
        {
            bool const quiet = now > c.met + g_lc.knownDays * 86400;
            handler->PSendSysMessage("  {} ({}){}", c.name, c.kind == LK_NPC ? "NPC" : "bot", quiet ? ", gone quiet" : "");
        }
        return true;
    }

    static bool HandleTest(ChatHandler* handler)
    {
        Player* p = handler->GetSession()->GetPlayer();
        auto it = g_letterHeroes.find(p->GetGUID().GetCounter());
        if (it == g_letterHeroes.end() || !LookForLetter(p, it->second, true))
            handler->SendSysMessage("No letter now: nobody knows you yet, or one is being written.");
        else
            handler->SendSysMessage("A letter is being written; it arrives in a while.");
        return true;
    }
};

void AddSC_personal_letters()
{
    new PersonalLettersPlayer();
    new PersonalLettersServer();
    new PersonalLettersWorld();
    new PersonalLettersCommand();
}
