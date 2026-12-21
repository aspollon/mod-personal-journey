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
#include "Mail.h"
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
        uint32 item = 9901001;        // the diary
        uint32 novelItem = 9901002;
        uint32 maxTokens = 2500;
        uint32 maxEvents = 40;        // what one entry is written from, the newest
        uint32 bookChars = 7500;      // what one volume holds (an item text carries about 8000)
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

    // ---- the books ---------------------------------------------------------------------------------------------
    // Two kinds of book, diary and novel, each in volumes. A volume holds what one item text can carry; an entry
    // that does not fit any more opens the next volume whole. Closed volumes keep their text; the open one grows.

    struct Book { uint8 style; uint32 volume; std::string title; uint32 item; uint32 first; uint32 last; };

    uint32 ItemOf(uint8 style) { return style == 1 ? g_jc.novelItem : g_jc.item; }
    char const* StyleWord(uint8 style) { return style == 1 ? "Novel" : "Diary"; }

    std::vector<Book> Books(ObjectGuid::LowType guid)
    {
        std::vector<Book> out;
        if (QueryResult r = CharacterDatabase.Query("SELECT `style`, `volume`, `title`, `item`, `first_n`, `last_n` FROM "
                                                    "`character_journal_book` WHERE `guid` = {} ORDER BY `style`, `volume`", guid))
            do
            {
                Field* f = r->Fetch();
                out.push_back({ f[0].Get<uint8>(), f[1].Get<uint32>(), f[2].Get<std::string>(), f[3].Get<uint32>(),
                                f[4].Get<uint32>(), f[5].Get<uint32>() });
            } while (r->NextRow());
        return out;
    }

    void SaveBook(ObjectGuid::LowType guid, Book const& b)
    {
        CharacterDatabase.DirectExecute("REPLACE INTO `character_journal_book` (`guid`, `style`, `volume`, `title`, `item`, `first_n`, "
                                        "`last_n`) VALUES ({}, {}, {}, '{}', {}, {}, {})", guid, b.style, b.volume, JEsc(b.title),
                                        b.item, b.first, b.last);
    }

    // a diary page carries its date; a novel's chapter only its number, as in a printed book
    std::string EntryText(uint32 n, uint32 at32, std::string const& title, std::string const& text, uint32 chapter = 0)
    {
        if (chapter)
            return "~ Chapter " + std::to_string(chapter) + " ~\n" + title + "\n\n" + Paragraphs(text) + "\n\n";
        time_t at = time_t(at32);
        char day[32] = {};
        std::tm tm{};
#ifdef _WIN32
        localtime_s(&tm, &at);
#else
        localtime_r(&at, &tm);
#endif
        std::strftime(day, sizeof(day), "%d %B %Y", &tm);
        return "~ " + std::to_string(n) + " - " + day + " ~\n" + title + "\n\n" + Paragraphs(text) + "\n\n";
    }

    // the entries of one style from `first` on (up to `last`, 0 = no end), oldest first: n and its page text
    std::vector<std::pair<uint32, std::string>> Entries(ObjectGuid::LowType guid, uint8 style, uint32 first, uint32 last)
    {
        std::vector<std::pair<uint32, std::string>> out;
        uint32 chapter = 0;
        if (style == 1)
            if (QueryResult r = CharacterDatabase.Query("SELECT COUNT(*) FROM `character_journal` WHERE `guid` = {} AND `style` = 1 AND "
                                                        "`n` < {}", guid, first))
                chapter = uint32(r->Fetch()[0].Get<uint64>());
        if (QueryResult r = CharacterDatabase.Query("SELECT `n`, `at`, `title`, `text` FROM `character_journal` WHERE `guid` = {} AND "
                                                    "`style` = {} AND `n` >= {} AND `n` <= {} ORDER BY `n`", guid, style, first,
                                                    last ? last : 0xFFFFFFFFu))
            do
            {
                Field* f = r->Fetch();
                out.emplace_back(f[0].Get<uint32>(), EntryText(f[0].Get<uint32>(), f[1].Get<uint32>(), f[2].Get<std::string>(),
                                                               f[3].Get<std::string>(), style == 1 ? ++chapter : 0));
            } while (r->NextRow());
        return out;
    }

    std::string FirstTitle(ObjectGuid::LowType guid, Book const& b)
    {
        if (QueryResult r = CharacterDatabase.Query("SELECT `title` FROM `character_journal` WHERE `guid` = {} AND `style` = {} AND "
                                                    "`n` >= {} ORDER BY `n` LIMIT 1", guid, b.style, b.first))
            return r->Fetch()[0].Get<std::string>();
        return "";
    }

    std::string Head(Player* p, Book const& b)
    {
        std::string title = !b.title.empty() ? b.title : FirstTitle(p->GetGUID().GetCounter(), b);
        if (title.empty())
            title = b.style == 1 ? "A Tale Yet Untold" : "Pages Yet Unwritten";
        // the second line is read by the add-on (which book is open)
        return title + "\nThe " + StyleWord(b.style) + " of " + p->GetName() + ", Volume " + std::to_string(b.volume) + "\n\n";
    }

    std::string BookText(Player* p, Book const& b)
    {
        std::string out = Head(p, b);
        auto entries = Entries(p->GetGUID().GetCounter(), b.style, b.first, b.last);
        if (entries.empty())
            return out + (b.style == 1 ? "No chapter is written yet." : "The pages are still empty. Whatever happens on the road ahead can be written down here.");
        for (auto const& e : entries)
            out += e.second;
        return out;
    }

    // client bag and slot of an item (0-4 bags, -1 the bank, 5-11 bank bags), for the add-on's tooltips
    bool ClientPos(Item* it, int& bag, int& slot)
    {
        uint8 b = it->GetBagSlot(), s = it->GetSlot();
        if (b == INVENTORY_SLOT_BAG_0 && s >= INVENTORY_SLOT_ITEM_START && s < INVENTORY_SLOT_ITEM_END) { bag = 0; slot = s - INVENTORY_SLOT_ITEM_START + 1; }
        else if (b == INVENTORY_SLOT_BAG_0 && s >= BANK_SLOT_ITEM_START && s < BANK_SLOT_ITEM_END) { bag = -1; slot = s - BANK_SLOT_ITEM_START + 1; }
        else if (b >= INVENTORY_SLOT_BAG_START && b < INVENTORY_SLOT_BAG_END) { bag = b - INVENTORY_SLOT_BAG_START + 1; slot = s + 1; }
        else if (b >= BANK_SLOT_BAG_START && b < BANK_SLOT_BAG_END) { bag = b - BANK_SLOT_BAG_START + 5; slot = s + 1; }
        else return false;
        return true;
    }

    Item* Held(Player* p, Book const& b)
    {
        if (!b.item)
            return nullptr;
        Item* it = p->GetItemByGuid(ObjectGuid::Create<HighGuid::Item>(b.item));
        return it && it->GetEntry() == ItemOf(b.style) ? it : nullptr;
    }

    void SendBooks(Player* p)
    {
        JWhisper(p, "PJ\tJOURNAL\tBOOKS");
        for (Book const& b : Books(p->GetGUID().GetCounter()))
        {
            int bag = 0, slot = 0;
            Item* it = Held(p, b);
            if (!it || !ClientPos(it, bag, slot))
                continue;
            std::string title = Head(p, b);
            title = title.substr(0, title.find('\n')).substr(0, 80);
            JWhisper(p, "PJ\tJOURNAL\tBOOK\t" + std::to_string(bag) + "\t" + std::to_string(slot) + "\t" + std::to_string(b.style) +
                        "\t" + std::to_string(b.volume) + "\t" + title);
        }
    }

    // A new book in the bags, or by mail when they are full. Its text goes with it.
    uint32 Give(Player* p, uint32 entry, std::string const& text)
    {
        ItemPosCountVec dest;
        if (p->CanStoreNewItem(NULL_BAG, NULL_SLOT, dest, entry, 1) == EQUIP_ERR_OK)
            if (Item* it = p->StoreNewItem(dest, entry, true))
            {
                it->SetFlag(ITEM_FIELD_FLAGS, ITEM_FLAG_MAIL_TEXT_MASK);   // read like a letter: its own text
                it->SetText(text);
                it->SetState(ITEM_CHANGED, p);
                return it->GetGUID().GetCounter();
            }
        Item* it = Item::CreateItem(entry, 1, p);
        if (!it)
            return 0;
        it->SetFlag(ITEM_FIELD_FLAGS, ITEM_FLAG_MAIL_TEXT_MASK);
        it->SetText(text);
        CharacterDatabaseTransaction trans = CharacterDatabase.BeginTransaction();
        it->SaveToDB(trans);
        MailDraft("Your journal", "Your bags were full, so the book was sent here.").AddItem(it)
            .SendMailTo(trans, MailReceiver(p, p->GetGUID().GetCounter()), MailSender(p));
        CharacterDatabase.CommitTransaction(trans);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r Your bags are full: the book waits in your mailbox.");
        return it->GetGUID().GetCounter();
    }

    // Brings one volume's book up to date. The client keeps a book's text once read, so a changed text in the bags
    // means a new book in the old one's place. A book in the bank only gets its text (rare: a closed volume's title).
    void Refresh(Player* p, Book& b, bool give)
    {
        std::string text = BookText(p, b);
        Item* it = Held(p, b);
        if (!it)
        {
            if (give)
            {
                b.item = Give(p, ItemOf(b.style), text);
                SaveBook(p->GetGUID().GetCounter(), b);
            }
            return;
        }
        if (it->GetText() == text)
            return;
        if (Player::IsInventoryPos(it->GetBagSlot(), it->GetSlot()))
        {
            uint8 bag = it->GetBagSlot(), slot = it->GetSlot();
            p->DestroyItem(bag, slot, true);
            ItemPosCountVec dest;
            Item* fresh = nullptr;
            if (p->CanStoreNewItem(bag, slot, dest, ItemOf(b.style), 1) == EQUIP_ERR_OK)
                fresh = p->StoreNewItem(dest, ItemOf(b.style), true);
            if (fresh)
            {
                fresh->SetFlag(ITEM_FIELD_FLAGS, ITEM_FLAG_MAIL_TEXT_MASK);
                fresh->SetText(text);
                fresh->SetState(ITEM_CHANGED, p);
                b.item = fresh->GetGUID().GetCounter();
            }
            else
                b.item = Give(p, ItemOf(b.style), text);
            SaveBook(p->GetGUID().GetCounter(), b);
            return;
        }
        it->SetText(text);
        it->SetState(ITEM_CHANGED, p);
    }

    // The volumes a style's entries fill, from the first on: each entry whole in the volume it starts.
    std::vector<Book> Pack(Player* p, uint8 style, uint32 startVolume, uint32 from)
    {
        std::vector<Book> out;
        Book cur{ style, startVolume, "", 0, from, 0 };
        size_t size = 0;
        for (auto const& [n, text] : Entries(p->GetGUID().GetCounter(), style, from, 0))
        {
            if (size && size + text.size() > g_jc.bookChars - 200)
            {
                out.push_back(cur);
                cur = Book{ style, cur.volume + 1, "", 0, n, 0 };
                size = 0;
            }
            if (!size)
                cur.first = n;
            size += text.size();
            cur.last = n;
        }
        cur.last = 0;   // the last volume stays open
        out.push_back(cur);
        return out;
    }

    // First login with volumes: the one old book is split into diary and novel volumes, all of them handed out.
    void Bind(Player* p)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        for (uint8 style = 0; style < 2; ++style)
        {
            bool any = CharacterDatabase.Query("SELECT 1 FROM `character_journal` WHERE `guid` = {} AND `style` = {} LIMIT 1", guid, style) != nullptr;
            if (style == 1 && !any)
                continue;   // the novel begins with its first chapter
            for (Book& b : Pack(p, style, 1, 0))
            {
                SaveBook(guid, b);
                Refresh(p, b, true);
            }
        }
    }

    void Carry(Player* p)
    {
        if (!g_jc.enabled || !sObjectMgr->GetItemTemplate(g_jc.item) || !sObjectMgr->GetItemTemplate(g_jc.novelItem))
            return;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        std::vector<Book> books = Books(guid);
        if (books.empty())
        {
            // the single book of before (or none yet) goes; its entries come back as volumes
            p->DestroyItemCount(g_jc.item, 100, true, false);
            Bind(p);
        }
        else
        {
            bool diary = false;
            uint32 next = 1;
            for (Book& b : books)
            {
                Refresh(p, b, b.last == 0);   // the open volumes are always carried; a closed one thrown away stays away
                if (b.style == 0)
                {
                    diary = diary || b.last == 0;
                    next = std::max(next, b.volume + 1);
                }
            }
            if (!diary)
            {
                uint32 from = 1;
                if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`n`) FROM `character_journal` WHERE `guid` = {}", guid))
                    from = r->Fetch()[0].Get<uint32>() + 1;
                Book fresh{ 0, next, "", 0, from, 0 };
                SaveBook(guid, fresh);
                Refresh(p, fresh, true);
            }
        }
        SendBooks(p);
    }

    // a new entry: into its style's open volume, or whole into the next one when it does not fit any more
    void Place(Player* p, uint8 style, uint32 n)
    {
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        Book open{ style, 0, "", 0, 0, 0 };
        for (Book const& b : Books(guid))
            if (b.style == style && b.last == 0)
                open = b;
        if (!open.volume)
        {
            open = Book{ style, 1, "", 0, n, 0 };
            SaveBook(guid, open);
        }
        else if (BookText(p, open).size() > g_jc.bookChars && n > open.first)
        {
            uint32 prev = open.first;
            if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`n`) FROM `character_journal` WHERE `guid` = {} AND `style` = {} AND `n` < {}",
                                                        guid, style, n))
                prev = r->Fetch()[0].Get<uint32>();
            open.last = prev;
            SaveBook(guid, open);
            Refresh(p, open, false);
            open = Book{ style, open.volume + 1, "", 0, n, 0 };
            SaveBook(guid, open);
            ChatHandler(p->GetSession()).SendSysMessage(("|cffe6c35c[Journal]|r Your " + std::string(StyleWord(style)) +
                " is full: a new volume, Volume " + std::to_string(open.volume) + ", begins with this page.").c_str());
        }
        Refresh(p, open, true);
        SendBooks(p);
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
        if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`up_to`) FROM `character_journal` WHERE `guid` = {} AND `style` = {}", guid, style))
            since = r->Fetch()[0].Get<uint32>();
        std::vector<std::pair<uint32, std::string>> events;
        if (QueryResult r = CharacterDatabase.Query("SELECT `id`, `what` FROM `character_journal_event` WHERE `guid` = {} AND `id` > {} "
                                                    "ORDER BY `id` DESC LIMIT {}", guid, since, g_jc.maxEvents))
            do
                events.emplace_back(r->Fetch()[0].Get<uint32>(), r->Fetch()[1].Get<std::string>());
            while (r->NextRow());
        bool first = !CharacterDatabase.Query("SELECT 1 FROM `character_journal` WHERE `guid` = {} AND `style` = {} LIMIT 1", guid, style);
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
        if (QueryResult r = CharacterDatabase.Query("SELECT `text` FROM `character_journal` WHERE `guid` = {} AND `style` = {} ORDER BY `n` DESC LIMIT 1", guid, style))
        {
            last = r->Fetch()[0].Get<std::string>();
            if (last.size() > 400)
                last = last.substr(last.size() - 400);
        }
        std::string name = p->GetName();
        std::ostringstream s;
        std::string const who = std::string(p->getGender() == GENDER_FEMALE ? "female " : "male ") + RaceWord(p->getRace()) + " " +
                                ClassWord(p->getClass());
        std::string const sheet = CoaChatBridge::Sheet(p);
        if (style == 1)
            s << "You are a fantasy novelist writing the next chapter of a novel about " << name << ", a " << who
              << " of World of Warcraft.\n"
                 "Write it as a novel, not as a report: third person (" << name << ", " << (p->getGender() == GENDER_FEMALE ? "she" : "he")
              << "), past tense, never \"I\" and never \"today\". Build one or two scenes the reader can see and hear: where "
              << name << " stands, the light and the cold, what is done step by step, and people who speak in their own words, in"
                 " quotation marks. Show feelings through deeds and looks instead of naming them. Give the chapter an evocative"
                 " title and end it on an image or a turn that pulls the reader on.\n";
        else
            s << "You are " << name << ", a " << who << " of World of Warcraft, writing in your own diary at the end of the day.\n"
                 "Write it as a diary, not as a story: first person, your own private voice, plain and personal, as you would"
                 " scribble it by candlelight. Say what you did briefly, and spend the words on what you think of it: what"
                 " worried or amused you, what you think of the people you met, what aches, what you hope for tomorrow. Short"
                 " sentences and an aside or two are fine; no dialogue scenes. The title is a few plain words about the day.\n";
        if (!sheet.empty())
            s << "Who " << name << " is, in their own words (let it colour the voice, do not retell it):" << sheet << "\n";
        s << "What happened since the last entry, in order:\n";
        for (auto const& [id, what] : events)
            s << "- " << what << "\n";
        if (!last.empty())
            s << (style == 1 ? "The last chapter ended like this: \"" : "The last diary entry ended like this: \"") << last << "\"\n";
        s << "Tell only these events; leave out what is missing between them. You may add feelings, weather and small details"
             " of the road, but no new deeds, people or places. Keep the names as given. No game words (quest, level,"
             " experience, objective, reward, NPC, spawn). "
          << (style == 1 ? "350 to 550 words" : "150 to 300 words")
          << ", in paragraphs with a blank line between them (\\n\\n in the JSON).\n"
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
        Place(p, d.style, n);
        ChatHandler(p->GetSession()).SendSysMessage("|cffe6c35c[Journal]|r A new page: \"" + title + "\". Open your " +
                                                    (d.style == 1 ? "novel" : "diary") + " to read it.");
        JWhisper(p, "PJ\tJOURNAL\tDONE\t" + title);
    }
}

class PersonalJournalPlayer : public PlayerScript
{
public:
    PersonalJournalPlayer() : PlayerScript("PersonalJournalPlayer", { PLAYERHOOK_ON_LOGIN, PLAYERHOOK_ON_PLAYER_COMPLETE_QUEST,
        PLAYERHOOK_ON_LEVEL_CHANGED, PLAYERHOOK_ON_UPDATE_ZONE, PLAYERHOOK_ON_DELETE, PLAYERHOOK_ON_AFTER_DESTROY_ITEM }) { }

    void OnPlayerDelete(ObjectGuid guid, uint32 /*accountId*/) override
    {
        CharacterDatabase.Execute("DELETE FROM `character_journal` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_journal_event` WHERE `guid` = {}", guid.GetCounter());
        CharacterDatabase.Execute("DELETE FROM `character_journal_book` WHERE `guid` = {}", guid.GetCounter());
    }

    void OnPlayerLogin(Player* player) override
    {
        if (g_jc.enabled && !player->GetSession()->IsBot())
            Carry(player);
    }

    // A book thrown away takes its pages along: the volume's entries leave the database too. An open volume begins
    // again empty (the diary at once), so nothing of what was destroyed comes back.
    void OnPlayerAfterDestroyItem(Player* player, uint32 itemEntry, ObjectGuid::LowType itemGuid, uint32 /*count*/) override
    {
        if (!g_jc.enabled || (itemEntry != g_jc.item && itemEntry != g_jc.novelItem))
            return;
        ObjectGuid::LowType guid = player->GetGUID().GetCounter();
        for (Book b : Books(guid))
        {
            if (b.item != itemGuid)
                continue;
            CharacterDatabase.DirectExecute("DELETE FROM `character_journal` WHERE `guid` = {} AND `style` = {} AND `n` >= {} AND `n` <= {}",
                                            guid, b.style, b.first, b.last ? b.last : 0xFFFFFFFFu);
            CharacterDatabase.DirectExecute("DELETE FROM `character_journal_book` WHERE `guid` = {} AND `style` = {} AND `volume` = {}",
                                            guid, b.style, b.volume);
            ChatHandler(player->GetSession()).SendSysMessage(("|cffe6c35c[Journal]|r Volume " + std::to_string(b.volume) +
                " of your " + (b.style == 1 ? "novel" : "diary") + " is gone, its pages with it.").c_str());
            if (b.last == 0 && b.style == 0)
            {
                // a fresh diary, numbered after the volumes that are left
                uint32 next = 1;
                for (Book const& o : Books(guid))
                    if (o.style == 0)
                        next = std::max(next, o.volume + 1);
                uint32 from = 1;
                if (QueryResult r = CharacterDatabase.Query("SELECT MAX(`n`) FROM `character_journal` WHERE `guid` = {}", guid))
                    from = r->Fetch()[0].Get<uint32>() + 1;
                Book fresh{ 0, next, "", 0, from, 0 };
                SaveBook(guid, fresh);
                Refresh(player, fresh, true);
            }
            SendBooks(player);
            return;
        }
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
        g_jc.novelItem = sConfigMgr->GetOption<uint32>("PersonalJourney.Journal.NovelItem", 9901002);
        g_jc.maxTokens = sConfigMgr->GetOption<uint32>("PersonalJourney.Journal.MaxTokens", 2500);
        static bool listening = false;   // conversations along the road, summed up by the chat module
        if (!listening)
        {
            listening = true;
            CoaChatBridge::Listeners().push_back([](Player* p, std::string const& what) { Note(p, what); });
        }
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
            { "books", HandleBooks, SEC_PLAYER, Console::No },
            { "title", HandleTitle, SEC_PLAYER, Console::No },
            { "rewrite", HandleRewrite, SEC_PLAYER, Console::No },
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

    // .journal rewrite diary|novel: the newest entry is torn out and written again from the same days
    static bool HandleRewrite(ChatHandler* handler, std::string style)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_jc.enabled)
            return true;
        ObjectGuid::LowType guid = p->GetGUID().GetCounter();
        uint8 st = (style == "novel" || style == "Novel") ? 1 : 0;
        if (g_jWriting.count(guid))
        {
            handler->SendSysMessage("|cffe6c35c[Journal]|r You are still writing the last entry.");
            return true;
        }
        QueryResult r = CharacterDatabase.Query("SELECT MAX(`n`) FROM `character_journal` WHERE `guid` = {} AND `style` = {}", guid, st);
        uint32 n = r ? r->Fetch()[0].Get<uint32>() : 0;
        if (!n)
        {
            handler->SendSysMessage("|cffe6c35c[Journal]|r There is nothing written yet to write again.");
            return true;
        }
        CharacterDatabase.DirectExecute("DELETE FROM `character_journal` WHERE `guid` = {} AND `n` = {}", guid, n);
        for (Book b : Books(guid))
            if (b.style == st && b.first <= n && (b.last == 0 || b.last >= n))
            {
                Refresh(p, b, false);
                SaveBook(guid, b);
            }
        SendBooks(p);
        handler->SendSysMessage(st == 1 ? "|cffe6c35c[Journal]|r You strike out the last chapter."
                                        : "|cffe6c35c[Journal]|r You tear out the last page.");
        Write(p, st);
        return true;
    }

    // the add-on asks where the books are, for their tooltips
    static bool HandleBooks(ChatHandler* handler)
    {
        if (Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr)
            SendBooks(p);
        return true;
    }

    // .journal title diary|novel <volume> <title>; an empty title gives the volume its first page's title again
    static bool HandleTitle(ChatHandler* handler, std::string style, uint32 volume, Tail title)
    {
        Player* p = handler->GetSession() ? handler->GetSession()->GetPlayer() : nullptr;
        if (!p || !g_jc.enabled)
            return true;
        uint8 st = (style == "novel" || style == "Novel") ? 1 : 0;
        std::string t(title);
        t.erase(std::remove_if(t.begin(), t.end(), [](char c) { return c == '\t' || c == '\n' || c == '|'; }), t.end());
        for (Book b : Books(p->GetGUID().GetCounter()))
            if (b.style == st && b.volume == volume)
            {
                b.title = t.substr(0, 80);
                SaveBook(p->GetGUID().GetCounter(), b);
                Refresh(p, b, false);
                SendBooks(p);
                handler->SendSysMessage("|cffe6c35c[Journal]|r The book has its title.");
                JWhisper(p, "PJ\tJOURNAL\tTITLED");
                return true;
            }
        handler->SendSysMessage("|cffe6c35c[Journal]|r You carry no such volume.");
        return true;
    }
};

void AddSC_personal_journal()
{
    new PersonalJournalPlayer();
    new PersonalJournalWorld();
    new PersonalJournalCommand();
}
