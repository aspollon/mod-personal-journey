/*
 * CoaChatBridge.h - the bridge between the chat modules of a Conquest of Azeroth server.
 *
 * The same file is in mod-ollama-chat-coa, mod-playerbots-auctions and mod-playerbots-immersion. None of them
 * needs another: each function below is an inline function with a static inside, so the modules that are built
 * share one of each, and a module that is not there simply leaves its part empty. Keep the copies identical.
 *
 * World thread only: register at startup, call from the world thread (Generate's callback is the one exception).
 */

#ifndef COA_CHAT_BRIDGE_H
#define COA_CHAT_BRIDGE_H

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class Player;
class Creature;

namespace CoaChatBridge
{
    // How a line goes out.
    enum Channel : uint8_t
    {
        CHANNEL_WHISPER = 0,    // to `to`
        CHANNEL_SAY     = 1,
        CHANNEL_YELL    = 2
    };

    // What the voice may change.
    enum Mode : uint8_t
    {
        MODE_EXACT = 0,         // the same message in the bot's own words: every number, item and place stays
        MODE_FREE  = 1          // the line is only an example of what the bot would say here
    };

    // A module with a line for a bot to say hands it to the voice (the language model of mod-ollama-chat-coa),
    // which says it in the bot's own words a few seconds later. False when there is no voice or it cannot take the
    // line now: then the module says the line itself, as it always did. `context` says what is going on, in a
    // sentence ("You are selling to Chris at the auction house."), or is empty.
    using VoiceFn = std::function<bool(Player* bot, Player* to, std::string const& line, uint8_t channel,
                                       uint8_t mode, std::string const& context)>;
    inline VoiceFn& Voice()
    {
        static VoiceFn fn;
        return fn;
    }

    inline bool Speak(Player* bot, Player* to, std::string const& line, uint8_t channel, uint8_t mode,
                      std::string const& context = std::string())
    {
        VoiceFn& fn = Voice();
        return fn && fn(bot, to, line, channel, mode, context);
    }

    // Who a bot is right now, as far as a module knows: "You are a beggar in Stormwind ...". The voice asks every
    // registered module and puts what they say into the bot's picture of itself. "" when the module has nothing.
    using PersonaFn = std::function<std::string(Player* bot)>;
    inline std::vector<PersonaFn>& Personas()
    {
        static std::vector<PersonaFn> fns;
        return fns;
    }

    // Whether a bot is in a conversation with a person right now. The voice keeps such a bot near the person; a
    // module that moves bots about lets it be until the conversation is over.
    using TalkingFn = std::function<bool(Player* bot)>;
    inline TalkingFn& Talking()
    {
        static TalkingFn fn;
        return fn;
    }

    inline bool IsTalking(Player* bot)
    {
        TalkingFn& fn = Talking();
        return fn && fn(bot);
    }

    // Whether a module keeps a bot at a place of its own (an Immersion resident at its spot). Such a bot stands still
    // in a conversation instead of following the person.
    using AnchoredFn = std::function<bool(Player* bot)>;
    inline std::vector<AnchoredFn>& Anchors()
    {
        static std::vector<AnchoredFn> fns;
        return fns;
    }

    // Something a bot went through with a person, for its memory: `what` in the second person, past tense ("You
    // sold Chris 20 Linen Cloth for 1g 20s."). `importance` 1 (trivial) to 10 (defining); `bond` how much it
    // changes what the bot thinks of the person, -10 to +10.
    using ExperienceFn = std::function<void(Player* bot, Player* with, std::string const& what, uint8_t importance,
                                            int8_t bond)>;
    inline ExperienceFn& Experience()
    {
        static ExperienceFn fn;
        return fn;
    }

    inline void Remember(Player* bot, Player* with, std::string const& what, uint8_t importance, int8_t bond)
    {
        ExperienceFn& fn = Experience();
        if (fn)
            fn(bot, with, what, importance, bond);
    }

    // Plain text from the language model for another module: a quest, a summary. No persona and no chat rules
    // around it. `done` runs on a worker thread: hand the result to the world thread before touching any Player.
    // False when there is no model or its queue is full; then `done` is never called.
    using GenerateFn = std::function<bool(std::string const& prompt, uint32_t maxTokens,
                                          std::function<void(bool ok, std::string const& text)> done)>;
    inline GenerateFn& Generator()
    {
        static GenerateFn fn;
        return fn;
    }

    inline bool Generate(std::string const& prompt, uint32_t maxTokens,
                         std::function<void(bool ok, std::string const& text)> done)
    {
        GenerateFn& fn = Generator();
        return fn && fn(prompt, maxTokens, std::move(done));
    }

    // The same with an answer held to a JSON schema: the service fills exactly its fields (a model or service that
    // cannot do that gets the prompt as plain text, so the caller still reads loose text too).
    using GenerateJsonFn = std::function<bool(std::string const& prompt, uint32_t maxTokens, std::string const& schema,
                                              std::function<void(bool ok, std::string const& text)> done)>;
    inline GenerateJsonFn& JsonGenerator()
    {
        static GenerateJsonFn fn;
        return fn;
    }

    inline bool GenerateJson(std::string const& prompt, uint32_t maxTokens, std::string const& schema,
                             std::function<void(bool ok, std::string const& text)> done)
    {
        GenerateJsonFn& fn = JsonGenerator();
        if (fn)
            return fn(prompt, maxTokens, schema, std::move(done));
        return Generate(prompt, maxTokens, std::move(done));   // an older chat module: plain text
    }
    // The same, asked of the next model in the realm's list first: a second try after the first model wrote garbage.
    inline GenerateJsonFn& JsonGeneratorElsewhere()
    {
        static GenerateJsonFn fn;
        return fn;
    }

    inline bool GenerateJsonElsewhere(std::string const& prompt, uint32_t maxTokens, std::string const& schema,
                                      std::function<void(bool ok, std::string const& text)> done)
    {
        GenerateJsonFn& fn = JsonGeneratorElsewhere();
        if (fn)
            return fn(prompt, maxTokens, schema, std::move(done));
        return GenerateJson(prompt, maxTokens, schema, std::move(done));
    }

    // ---- the world's memory (mod-ollama-chat-coa keeps it) -----------------------------------------------------

    // Something the world may remember of a player, said in the third person, past tense ("Chris drove the troggs
    // out of the mine at Kharanos for Bromos."). `npcEntry` is the creature it was done with or for (0: none); it is
    // remembered where the player stands now. `importance` 1 (passing) to 10 (a tale told for years): it decides how
    // far, and how fast, word of it travels.
    using RecordFn = std::function<void(Player* p, uint32_t npcEntry, std::string const& what, uint8_t importance)>;
    inline RecordFn& Recorder()
    {
        static RecordFn fn;
        return fn;
    }

    inline void Record(Player* p, uint32_t npcEntry, std::string const& what, uint8_t importance)
    {
        RecordFn& fn = Recorder();
        if (fn)
            fn(p, npcEntry, what, importance);
    }

    // What the world remembers of a player that bears on this moment: what `npcEntry` went through with them
    // itself, and what is told of them where they stand, as lines for a prompt ("" when nothing). `about` is what is
    // being talked of, for the choice; at most `maxFacts` lines.
    using RecallFn = std::function<std::string(Player* p, uint32_t npcEntry, std::string const& about, uint32_t maxFacts)>;
    inline RecallFn& Recaller()
    {
        static RecallFn fn;
        return fn;
    }

    inline std::string Recall(Player* p, uint32_t npcEntry, std::string const& about, uint32_t maxFacts)
    {
        RecallFn& fn = Recaller();
        return fn ? fn(p, npcEntry, about, maxFacts) : std::string();
    }

    // ---- standing: how a bot or creature feels about a player (mod-ollama-chat-coa keeps it) ----------------------

    // -500 (hostile) to +500 (close friend). `partner` is "b<bot guid>" or "n<creature entry>", as the world's memory
    // names them; 0 when nothing passed between them or there is no such module.
    using StandingFn = std::function<int32_t(Player* p, std::string const& partner)>;
    inline StandingFn& Stander()
    {
        static StandingFn fn;
        return fn;
    }

    inline int32_t Standing(Player* p, std::string const& partner)
    {
        StandingFn& fn = Stander();
        return fn && p ? fn(p, partner) : 0;
    }

    // The same as words for a prompt written to the partner: how it feels about the player, and whether it knows
    // their name; "" without the module.
    using StandingLineFn = std::function<std::string(Player* p, std::string const& partner)>;
    inline StandingLineFn& StandingLiner()
    {
        static StandingLineFn fn;
        return fn;
    }

    inline std::string StandingLine(Player* p, std::string const& partner)
    {
        StandingLineFn& fn = StandingLiner();
        return fn && p ? fn(p, partner) : std::string();
    }

    // Record for one partner by its key ("s<spawn>" for a townsperson with a name of its own, "n<entry>", "b<guid>").
    using PartnerRecordFn = std::function<void(Player* p, std::string const& partner, std::string const& what, uint8_t importance)>;
    inline PartnerRecordFn& PartnerRecorder()
    {
        static PartnerRecordFn fn;
        return fn;
    }

    inline void RecordPartner(Player* p, std::string const& partner, std::string const& what, uint8_t importance)
    {
        PartnerRecordFn& fn = PartnerRecorder();
        if (fn && p)
            fn(p, partner, what, importance);
    }

    // Whether the partner was ever told the player's name (true without the module: nothing keeps it from them).
    using NameKnownFn = std::function<bool(Player* p, std::string const& partner)>;
    inline NameKnownFn& NameKnower()
    {
        static NameKnownFn fn;
        return fn;
    }

    inline bool KnowsName(Player* p, std::string const& partner)
    {
        NameKnownFn& fn = NameKnower();
        return fn && p ? fn(p, partner) : true;
    }

    // Something between them changes it: a task done for the partner (+25), a kind or a rude letter. `name` is the
    // partner's. Whoever shares a deed or a letter knows the player's name from then on.
    using StandingAddFn = std::function<void(Player* p, std::string const& partner, std::string const& name, int32_t delta)>;
    inline StandingAddFn& StandingAdder()
    {
        static StandingAddFn fn;
        return fn;
    }

    inline void AddStanding(Player* p, std::string const& partner, std::string const& name, int32_t delta)
    {
        StandingAddFn& fn = StandingAdder();
        if (fn && p)
            fn(p, partner, name, delta);
    }

    // What one partner itself went through with the player (its own memories, not hearsay), as lines for a prompt.
    using PartnerRecallFn = std::function<std::string(Player* p, std::string const& partner, std::string const& about, uint32_t maxFacts)>;
    inline PartnerRecallFn& PartnerRecaller()
    {
        static PartnerRecallFn fn;
        return fn;
    }

    inline std::string RecallPartner(Player* p, std::string const& partner, std::string const& about, uint32_t maxFacts)
    {
        PartnerRecallFn& fn = PartnerRecaller();
        return fn && p ? fn(p, partner, about, maxFacts) : std::string();
    }

    // Who a player says they are, from their roleplay sheet (name, title, home, manner, past), as one line for a
    // prompt; "" without a sheet.
    using SheetFn = std::function<std::string(Player* p)>;
    inline SheetFn& Sheeter()
    {
        static SheetFn fn;
        return fn;
    }

    inline std::string Sheet(Player* p)
    {
        SheetFn& fn = Sheeter();
        return fn && p ? fn(p) : std::string();
    }

    // Something a player lived through that a journal may note: a conversation, in a sentence ("You talked with
    // Bromos about the troggs in the mine."). Every registered listener hears it.
    using HappenedFn = std::function<void(Player* p, std::string const& what)>;
    inline std::vector<HappenedFn>& Listeners()
    {
        static std::vector<HappenedFn> fns;
        return fns;
    }

    inline void Happened(Player* p, std::string const& what)
    {
        for (auto const& fn : Listeners())
            if (fn)
                fn(p, what);
    }

    // A townsperson's own name ("Brogan Stonehelm" for one of many Coldridge Mountaineers), or the creature's name;
    // and the key the world's memory and standing keep them under ("s<spawn>" or "n<entry>").
    using NpcNameFn = std::function<std::string(Creature const* c)>;
    inline NpcNameFn& NpcNamer()
    {
        static NpcNameFn fn;
        return fn;
    }

    inline NpcNameFn& NpcKeyer()
    {
        static NpcNameFn fn;
        return fn;
    }

    // templates: this header only forward-declares Creature
    template <class C>
    inline std::string NpcName(C const* c)
    {
        NpcNameFn& fn = NpcNamer();
        return fn && c ? fn(c) : (c ? std::string(c->GetName()) : std::string());
    }

    template <class C>
    inline std::string NpcKey(C const* c)
    {
        NpcNameFn& fn = NpcKeyer();
        return fn && c ? fn(c) : (c ? "n" + std::to_string(c->GetEntry()) : std::string());
    }

    // The player got to know a townsperson (a task from them): their own name shows from now on.
    using NpcMetFn = std::function<void(Player* p, Creature const* c)>;
    inline NpcMetFn& NpcMeeter()
    {
        static NpcMetFn fn;
        return fn;
    }

    inline void NpcMet(Player* p, Creature const* c)
    {
        NpcMetFn& fn = NpcMeeter();
        if (fn && p && c)
            fn(p, c);
    }

    // A conversation turned into a request: `giver` asked the player for help. `kind` is hunt, gather, deliver,
    // scout or bounty; `ask` what they need, in their words. The quest module writes it as a task from `giver`.
    // False when it cannot take one now (no journey, a task already on offer ...).
    using TaskFn = std::function<bool(Player* p, Creature* giver, std::string const& kind, std::string const& ask)>;
    inline TaskFn& TaskTaker()
    {
        static TaskFn fn;
        return fn;
    }

    inline bool OfferTask(Player* p, Creature* giver, std::string const& kind, std::string const& ask)
    {
        TaskFn& fn = TaskTaker();
        return fn && fn(p, giver, kind, ask);
    }

    // Whether OfferTask could take one now: the talk may only ask for help when a task can follow from it.
    using TaskReadyFn = std::function<bool(Player* p)>;
    inline TaskReadyFn& TaskReadier()
    {
        static TaskReadyFn fn;
        return fn;
    }

    inline bool CanOfferTask(Player* p)
    {
        TaskReadyFn& fn = TaskReadier();
        return fn && p && fn(p);
    }

    // What a request from the talk could really be around the player, one kind per line ("hunt: Frostmane Troll near
    // Frostmane Hold"); "" when nothing. A speaker may only ask for these, never for things it makes up.
    using TaskOptionsFn = std::function<std::string(Player* p)>;
    inline TaskOptionsFn& TaskOptioner()
    {
        static TaskOptionsFn fn;
        return fn;
    }

    inline std::string TaskOptions(Player* p)
    {
        TaskOptionsFn& fn = TaskOptioner();
        return fn && p ? fn(p) : std::string();
    }

    // How well the land the player stands in knows them (mod-personal-journey keeps renown per land); "" if unknown.
    using RenownLineFn = std::function<std::string(Player* p)>;
    inline RenownLineFn& RenownLiner()
    {
        static RenownLineFn fn;
        return fn;
    }

    inline std::string RenownLine(Player* p)
    {
        RenownLineFn& fn = RenownLiner();
        return fn && p ? fn(p) : std::string();
    }

    // Every land that knows the player, one "zone name<TAB>points" a line (mod-personal-journey); "" if none.
    using RenownListFn = std::function<std::string(Player* p)>;
    inline RenownListFn& RenownLister()
    {
        static RenownListFn fn;
        return fn;
    }

    inline std::string RenownList(Player* p)
    {
        RenownListFn& fn = RenownLister();
        return fn && p ? fn(p) : std::string();
    }

    // The lore of a zone by its id (mod-ollama-chat-coa keeps it for the bots): two or three sentences, "" if none.
    using ZoneLoreFn = std::function<std::string(uint32_t zoneId)>;
    inline ZoneLoreFn& ZoneLorer()
    {
        static ZoneLoreFn fn;
        return fn;
    }

    inline std::string ZoneLore(uint32_t zoneId)
    {
        ZoneLoreFn& fn = ZoneLorer();
        return fn ? fn(zoneId) : std::string();
    }
}

#endif
