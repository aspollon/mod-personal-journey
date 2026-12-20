/*
 * mod-personal-journey - the journal: every character carries a book of his own deeds. On request the language
 * model turns what happened since the last entry into a diary entry or a novel chapter; the entries are kept, and
 * the book itself reads them back (its text travels with the item, as a letter's does).
 * Released under GNU AGPL v3: https://github.com/azerothcore/azerothcore-wotlk/blob/master/LICENSE-AGPL3
 */

#include "Chat.h"
#include "CoaChatBridge.h"
#include "CommandScript.h"
#include "Config.h"
#include "DBCStores.h"
#include "DatabaseEnv.h"
#include "GameTime.h"
#include "Item.h"
#include "Log.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Player.h"
#include "QuestDef.h"
#include "ScriptMgr.h"
#include "WorldPacket.h"
#include "WorldSession.h"

#include <algorithm>
#include <ctime>
#include <mutex>
#include <set>
#include <sstream>
#include <unordered_map>
#include <string>
#include <vector>

using namespace Acore::ChatCommands;

namespace
{
    struct JournalConfig
    {
        bool enabled = true;
        uint32 item = 9901001;
        uint32 maxTokens = 2500;
        uint32 maxEvents = 40;        // what one entry is written from, the newest
        uint32 bookChars = 7500;      // what the book shows, the newest entries that fit (all stay in the database)
    } g_jc;

    struct JournalDone { ObjectGuid::LowType guid; bool ok; std::string text; uint8 style; uint32 upTo; };
    std::mutex g_jDoneLock;
    std::vector<JournalDone> g_jDone;                       // filled by worker threads
    std::set<ObjectGuid::LowType> g_jWriting;               // world thread: one entry at a time per character
    std::unordered_map<ObjectGuid::LowType, uint32> g_jLastZone;

    std::string JEsc(std::string s)
    {
        CharacterDatabase.EscapeString(s);
        return s;
    }

    void JWhisper(Player* p, std::string const& msg)
    {
        WorldPacket data;
        ChatHandler::BuildChatPacket(data, CHAT_MSG_WHISPER, LANG_ADDON, p, p, msg);
        p->SendDirectMessage(&data);
    }

    std::string ZoneName(uint32 id)
    {
        AreaTableEntry const* a = sAreaTableStore.LookupEntry(id);
        return a && a->area_name[0] ? a->area_name[0] : "";
    }

    // something worth a line in the next entry
    void Note(Player* p, std::string const& what)
    {
        if (!g_jc.enabled || !p || p->GetSession()->IsBot() || what.empty())
            return;
        CharacterDatabase.Execute("INSERT INTO `character_journal_event` (`guid`, `at`, `what`) VALUES ({}, {}, '{}')",
                                  p->GetGUID().GetCounter(), uint32(GameTime::GetGameTime().count()), JEsc(what.substr(0, 900)));
    }

    // An entry written as one block (models forget the blank lines): a paragraph every four sentences.
    std::string Paragraphs(std::string const& text)
    {
        if (text.find('\n') != std::string::npos)
            return text;
        std::string out;
        uint32 sentences = 0;
        for (size_t i = 0; i < text.size(); ++i)
        {
            out += text[i];
            bool end = (text[i] == '.' || text[i] == '!' || text[i] == '?') && i + 1 < text.size() && text[i + 1] == ' ';
            if (end && ++sentences % 4 == 0)
            {
                out += "\n\n";
                ++i;   // the space after it
            }
        }
        return out;
    }

    // Read from the first page on: the oldest entry that still fits first, the newest on the last page.
    std::string BookText(Player* p)
    {
        std::string head = "The Journal of " + std::string(p->GetName()) + "\n\n";
        QueryResult r = CharacterDatabase.Query("SELECT `n`, `at`, `title`, `text` FROM `character_journal` WHERE `guid` = {} "
                                                "ORDER BY `n` DESC", p->GetGUID().GetCounter());
        if (!r)
            return head + "The pages are still empty. Whatever happens on the road ahead can be written down here.";
        std::vector<std::string> entries;   // newest first, as many as the book holds
        size_t size = head.size();
        bool more = false;
        do
        {
            Field* f = r->Fetch();
            time_t at = time_t(f[1].Get<uint32>());
            char day[32] = {};
            std::tm tm{};
#ifdef _WIN32
            localtime_s(&tm, &at);
#else
            localtime_r(&at, &tm);
#endif
            std::strftime(day, sizeof(day), "%d %B %Y", &tm);
            std::string entry = "~ " + std::to_string(f[0].Get<uint32>()) + " - " + day + " ~\n" + f[2].Get<std::string>() + "\n\n" +
                                Paragraphs(f[3].Get<std::string>()) + "\n\n";
            if (size + entry.size() > g_jc.bookChars - 60)
            {
                more = true;
                break;
            }
            size += entry.size();
            entries.push_back(std::move(entry));
        } while (r->NextRow());
        std::string out = head;
        if (more)
            out += "(The earlier pages are bound away; the road goes on from here.)\n\n";
        for (auto it = entries.rbegin(); it != entries.rend(); ++it)
            out += *it;
        return out;
    }

    // Every character carries the book; its text is brought up to date (the client asks for it when it is opened).
    void Refresh(Player* p, bool renew = false)
    {
        if (!g_jc.enabled || !sObjectMgr->GetItemTemplate(g_jc.item))
            return;
        Item* book = p->GetItemByEntry(g_jc.item);
        std::string text = BookText(p);
        if (book && !renew && book->GetText() != text)
            renew = true;   // changed while away (an update that reorders the pages): the client still holds the old text
        if (book && renew)
        {
            // the client keeps a book's text once read: a new page needs a new book, in the old one's place
            uint8 bag = book->GetBagSlot(), slot = book->GetSlot();
            p->DestroyItem(bag, slot, true);
            ItemPosCountVec dest;
            if (p->CanStoreNewItem(bag, slot, dest, g_jc.item, 1) == EQUIP_ERR_OK)
                p->StoreNewItem(dest, g_jc.item, true);
            book = p->GetItemByEntry(g_jc.item);
        }
        if (!book)
        {
            if (!p->AddItem(g_jc.item, 1))
                return;
            book = p->GetItemByEntry(g_jc.item);
            if (!book)
                return;
        }
        book->SetFlag(ITEM_FIELD_FLAGS, ITEM_FLAG_MAIL_TEXT_MASK);   // read like a letter: its own text
        book->SetText(text);
        book->SetState(ITEM_CHANGED, p);
    }

    // ---- writing an entry ------------------------------------------------------------------------------------

    std::string const EntrySchema = R"({"type":"object","properties":{"title":{"type":"string"},"text":{"type":"string"}},)"
                                    R"("required":["title","text"]})";

    std::string Field1(std::string const& text, char const* key)
    {
        std::string k = std::string("\"") + key + "\"";
        size_t at = text.rfind(k);
        if (at == std::string::npos || (at = text.find(':', at + k.size())) == std::string::npos ||
            (at = text.find('"', at)) == std::string::npos)
            return "";
        std::string out;
        for (size_t i = at + 1; i < text.size(); ++i)
        {
            char c = text[i];
            if (c == '"')
                return out;
            if (c == '\\' && i + 1 < text.size())
            {
                char e = text[++i];
                out += e == 'n' ? '\n' : e == 't' ? ' ' : e == 'u' ? '\'' : e;
                if (e == 'u')
                    i += 4;
                continue;
            }
            out += c;
        }
        return out;
    }

    char const* RaceWord(uint8 race)
    {
        ChrRacesEntry const* r = sChrRacesStore.LookupEntry(race);
        return r && r->name[0] ? r->name[0] : "adventurer";
    }

    char const* ClassWord(uint8 cls)
    {
        ChrClassesEntry const* c = sChrClassesStore.LookupEntry(cls);
        return c && c->name[0] ? c->name[0] : "adventurer";
    }

    bool Write(Player* p, uint8 style)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        if (g_jWriting.count(guid))
            return false;
        uint32 since = 0;
        if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`up_to`) FROM `character_journal` WHERE `guid` = {}", guid))
            since = r->Fetch()[0].Get<uint32>();
        std::vector<std::pair<uint32, std::string>> events;
        if (QueryResult r = CharacterDatabase.Query("SELECT `id`, `what` FROM `character_journal_event` WHERE `guid` = {} AND `id` > {} "
                                                    "ORDER BY `id` DESC LIMIT {}", guid, since, g_jc.maxEvents))
            do
                events.emplace_back(r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<std::string>());
            while (r->NextRow());
        bool first = !CharacterDatabase.Query("SELECT 1 FROM `character_journal` WHERE `guid` = {} LIMIT 1", guid);
        if (events.empty() && first)
        {
            // the first page of a journey begun before the journal existed: its story so far
            if (QueryResult r = CharacterDatabase.Query("SELECT `story` FROM `character_personal_journey` WHERE `guid` = {}", guid))
            {
                std::istringstream in(r->Fetch()[0].Get<std::string>());
                for (std::string line; std::getline(in, line);)
                    if (!line.empty())
                        events.emplace_back(0, "Earlier: " + line);
            }
            std::reverse(events.begin(), events.end());   // put back in order by the reverse below
        }
        if (events.empty())
        {
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r Nothing new has happened since your last entry.");
            return true;
        }
        std::reverse(events.begin(), events.end());
        std::string last;
        if (QueryResult r = CharacterDatabase.Query("SELECT `text` FROM `character_journal` WHERE `guid` = {} ORDER BY `n` DESC LIMIT 1", guid))
        {
            last = r->Fetch()[0].Get<std::string>();
            if (last.size() > 400)
                last = last.substr(last.size() - 400);
        }
        std::string name = p->GetName();
        std::ostringstream s;
        s << "You write for the personal journal of " << name << ", a " << (p->getGender() == GENDER_FEMALE ? "female " : "male ")
          << RaceWord(p->getRace()) << " " << ClassWord(p->getClass()) << " of World of Warcraft.\n";
        if (style == 1)
            s << "Write the next chapter of a novel about " << name << ": third person, past tense, vivid but plain prose,"
                 " with a chapter title.\n";
        else
            s << "Write " << name << "'s diary entry: first person, past tense, as " << name << " would write it at the end of"
                 " the day, in their own voice. Begin with \"Today\" or a few words about the day.\n";
        s << "What happened since the last entry, in order:\n";
        for (auto const& [id, what] : events)
            s << "- " << what << "\n";
        if (!last.empty())
            s << "The last entry ended like this: \"" << last << "\"\n";
        s << "Tell only these events, joined into one flowing account; leave out what is missing between them. You may add"
             " feelings, weather and small details of the road, but no new deeds, people or places. Keep the names as given."
             " No game words (quest, level, experience, objective, reward, NPC, spawn). 250 to 450 words, in paragraphs of"
             " three to five sentences with a blank line between them (\\n\\n in the JSON).\n"
             "Reply with one JSON object and nothing else: {\"title\": \"...\", \"text\": \"...\"}\n";
        uint32 upTo = events.back().first;
        g_jWriting.insert(guid);
        bool sent = CoaChatBridge::GenerateJson(s.str(), g_jc.maxTokens, EntrySchema, [guid, style, upTo](bool ok, std::string const& t)
        {
            std::lock_guard<std::mutex> lock(g_jDoneLock);
            g_jDone.push_back({ guid, ok, t, style, upTo });
        });
        if (!sent)
        {
            g_jWriting.erase(guid);
            ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r No language model is free right now; try again in a moment.");
            return true;
        }
        ChatHandler(p->GetSession()).SendSysMessage(style == 1 ? "|cffe6c35c[Journal]|r You take up your pen and begin a new chapter..."
                                                               : "|cffe6c35c[Journal]|r You take up your pen and write about your day...");
        JWhisper(p, "PJ\tJOURNAL\tWRITING");
        return true;
    }

    void Delivered(JournalDone const& d)
    {
        g_jWriting.erase(d.guid);
        Player* p = ObjectAccessor::FindPlayerByLowGUID(d.guid);
        std::string text = d.text, title;
        if (d.ok)
        {
            // thinking aloud may come first: the object is the one around the last "title"
            title = Field1(text, "title");
            std::string body = Field1(text, "text");
            if (body.size() < 200 && text.find('{') == std::string::npos)
                body = text;   // a model that answered in plain prose
            text = body;
        }
        while (!text.empty() && (text.back() == ' ' || text.back() == '\n'))
            text.pop_back();
        if (!d.ok || text.size() < 200)
        {
            if (p)
            {
                ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r The words would not come. Try again in a moment.");
                JWhisper(p, "PJ\tJOURNAL\tFAILED");
            }
            LOG_INFO("module", "Personal Journey: no journal entry for {} ({}).", d.guid, d.ok ? "the answer did not fit" : "no answer");
            return;
        }
        if (title.empty())
            title = d.style == 1 ? "A New Chapter" : "Of This Day";
        uint32 n = 1;
        if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`n`) FROM `character_journal` WHERE `guid` = {}", d.guid))
            n = r->Fetch()[0].Get<uint32>() + 1;
        CharacterDatabase.DirectExecute("INSERT INTO `character_journal` (`guid`, `n`, `at`, `style`, `title`, `text`, `up_to`) "
                                        "VALUES ({}, {}, {}, {}, '{}', '{}', {})", d.guid, n, uint32(GameTime::GetGameTime().count()),
                                        d.style, JEsc(title.substr(0, 120)), JEsc(text), d.upTo);
        if (!p)
            return;
        Refresh(p, true);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r A new page: \"" + title + "\". Open your journal to read it.");
        JWhisper(p, "PJ\tJOURNAL\tDONE\t" + title);
    }
}

class PersonalJournalPlayer : public PlayerScript
{
public:
    PersonalJournalPlayer() : PlayerScript("PersonalJournalPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
        PLAYERHOOK_ON_LEVEL_CHANGED, PLAYERHOOK_ON_UPDATE_ZONE, PLAYERHOOK_ON_DELETE }) { }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        CharacterDatabase.Execute("DELETE FROM `character_journal` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_journal_event` WHERE `guid` = {}", guid.GetCounter());
    }

    void OnPlayerLogin(Player* player) override
    {
        if (g_jc.enabled && !player->GetSession()->IsBot())
            Refresh(player);
    }

    void OnPlayerCompleteQuest(Player* player, Quest const* quest) override
    {
        std::string what = "Finished the task \"" + quest->GetTitle() + "\" in " + ZoneName(player->GetZoneId());
        if (!quest->GetObjectives().empty())
            what += ": " + quest->GetObjectives();
        std::string story = quest->GetDetails();
        if (!story.empty())
            what += " (the story: " + story.substr(0, 400) + ")";
        Note(player, what);
    }

    void OnPlayerLevelChanged(Player* player, uint8 oldLevel) override
    {
        if (player->GetLevel() > oldLevel)
            Note(player, "Felt stronger and surer of hand than before (grew in strength).");
    }

    void OnPlayerUpdateZone(Player* player, uint32 newZone, uint32 /*newArea*/) override
    {
        if (!g_jc.enabled || player->GetSession()->IsBot() || !newZone)
            return;
        uint32& last = g_jLastZone[player->GetGUID().GetCounter()];
        if (last && last != newZone)
            Note(player, "Travelled on to " + ZoneName(newZone) + ".");
        last = newZone;
    }
};

class PersonalJournalWorld : public WorldScript
{
public:
    PersonalJournalWorld() : WorldScript("PersonalJournalWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD, WORLDHOOK_ON_UPDATE }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        g_jc.enabled = sConfigMgr->GetOption<bool>("PersonalJourney.Journal.Enable", true);
        g_jc.item = sConfigMgr->GetOption<uint32>("PersonalJourney.Journal.Item", 9901001);
        g_jc.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.Journal.MaxTokens", 2500);
    }

    void OnUpdate(uint32 /*diff*/) override
    {
        std::vector<JournalDone> done;
        {
            std::lock_guard<std::mutex> lock(g_jDoneLock);
            done.swap(g_jDone);
        }
        for (JournalDone const& d : done)
            Delivered(d);
    }
};

class PersonalJournalCommand : public CommandScript
{
public:
    PersonalJournalCommand() : CommandScript("PersonalJournalCommand") { }

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable journal =
        {
            { "diary", HandleDiary, SEC_PLAYER, Console::No },
            { "novel", HandleNovel, SEC_PLAYER, Console::No },
        };
        static ChatCommandTable root = { { "journal", journal } };
        return root;
    }

    static bool Go(ChatHandler* handler, uint8 style)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_jc.enabled)
            return true;
        if (!Write(p, style))
            handler->SendSysMessage("|cffe6c35c[Journal]|r You are still writing the last entry.");
        return true;
    }

    static bool HandleDiary(ChatHandler* handler) { return Go(handler, 0); }
    static bool HandleNovel(ChatHandler* handler) { return Go(handler, 1); }
};

void AddSC_personal_journal()
{
    new PersonalJournalPlayer();
    new PersonalJournalWorld();
    new PersonalJournalCommand();
}
