# mod-personal-journey

A journey of your own instead of the quests everyone already knows. First release: wishes and ideas are welcome.

Every hero lives one saga that never ends: the language model plans the next few acts ahead (a goal, a foe, a land), each act a handful of tasks - main ones, small local errands between them, and a climax - and after every act the hero makes a choice that the story, the world's memory and the factions remember. Every few acts a saga closes and the next grows out of it. Its title, and each act as it begins, appear big in the middle of the screen like a raid warning, without its alarm. `.journey saga` shows where it stands. Tasks come from all sorts of folk around - the innkeeper, a cook, a guard - not only the usual quest givers.

Now and then the world stirs where a hero journeys: a raid on the village (waves, then their leader - a dungeon's boss, if one fits), a champion abroad, a captive to free, a lost traveller, spies to cut down before they report back, and now and then one of the mighty, made the match of a group of your level. They stand only on open ground one can reach. Public: everyone near gets the task, marked on the map. A choice in the saga may bring its foes down on the village.

With the world's memory of mod-ollama-chat-coa, quest givers know what the hero has done (and what is told of him), every task done is remembered and talked of, creatures you talk to may ask for help that becomes your next task, and the conversations along the road go into the journal.

Installed through [AFK Realm](https://github.com/aspollon/AFK-Realm) (Manage › Modules › Manage modules), which brings mod-ollama-chat-coa along and has a setup page for it. The quests are best with a free Google AI Studio key (Ollama chat page › *Get a free Google key …*); a local model works as the last fallback, with much more varying quality.

A character turns it on with `.journey on`. From then on he gets no standard quests (the bots keep theirs). Instead
a quest giver standing near him has something to ask: a task written for this character by the language model of
[mod-ollama-chat-coa](https://github.com/aspollon/mod-ollama-chat-coa), from his race, his class, where he is and
the story so far. One task at a time; finish it and the next chapter follows, often from the person who received you.

## Kinds of task

- **Carry word**: bring a message to someone in another place, and turn it in there.
- **Slay**: drive off creatures that live out in the land around the giver.
- **Gather**: bring things those creatures carry.
- **Explore**: go and look at a place in the land around (a farm, a mine, a camp, named as the game names it), then report back; the map marks the spot.
- **Dungeon** (from level 15): go into a dungeon of your level - the dungeon finder takes you there - and slay one of its bosses.
- **Battleground** (from level 10): defeat enemy players on a battleground.
- **Bounty** (from level 10): bring down one strong, elite foe nearby; better paid, and best done with friends.

Every journey task can be shared: a party member gets the same task and you do it together.

Each task offers three rewards to choose from, besides money and experience: gear for your class and level (the armour you wear best, weapons you can use), white to epic - bounties more often blue or purple - or supplies where nothing fits. Every twelfth task closes a chapter: the giver hands over an heirloom of their family (account-bound, it grows with you), one you can use and do not have yet.

The world map marks where the creatures live and where to turn the task in, as with any quest.

A hunt may ask for two or three kinds of creature at once. The journey is one long tale: every task gives its reason and ties into what came before, and stories follow one another, each going on for as long as it carries - one task or a hundred - until the language model ends it; the last chapter pays like a bounty. Far from the one who began a story, whoever is near picks it up. Tasks lead into neighbouring zones too, where the hero can walk and the creatures suit his level. Now and then - and almost surely after five tasks in one zone - a task is a journey: word for someone in another land, on this continent or across the sea, wherever the hero is high enough to go; that person gives the next task, and the tale goes on there.

Not every task pays in gear: coin and experience always, an item only now and then (more often for a bounty or a dungeon, always at the end of a story), and then one to four to choose from. Rewards come only from what creatures drop - no chests, world-placed finds or holiday bags - and suit the hero's class: no shirts, tabards or costumes.

While the hero does a task, the next one is already being written, for the person he hands it in to: it is offered the moment he turns in, and that person tells the next chapter, greeting him in words of their own. The answer is held to a fixed form (a JSON schema), so even a small local model cannot leave a field out; what goes into the fields is all the model's. Personal Journey needs mod-ollama-chat-coa from 2026-12-20 on for that form; an older one still works, with free text.

After a message comes other work where there is any, so the journey does not turn into a postal round.

Who gives what fits their role: a guard sends you to fight, a farmer rather asks for supplies. The server picks what
is possible (people near, creatures around, people elsewhere); the model only chooses among it and writes the words.
Money and experience are the server's. Without a language model, or when it is busy, the task comes in plain wording.

**Two ways.** Now and then (`PersonalJourney.TwoWays.Chance`, 35%) the giver first tells of a trouble in their own
words and names two ways to meet it, each a different kind of work (hunt the beasts, or carry word to someone who can
help). Talk to them: their window tells the trouble where their greeting would stand, and the two ways are listed
under it as their tasks, named after what you would do. Taking one is your pick; the other goes away. The pick is
remembered by the saga and by the people around.

**Saga choices.** At an act's end, and now and then when you hand in a task (`PersonalJourney.Saga.MidActChoice`, 15%),
the saga asks for a choice in a window of its own. Its top line says where it comes from: news someone tells you, the
end of an act, or a consequence of an earlier choice.

**Sagas with a story.** Behind each saga stands a villain who really lives in the game's world, with a band of their
own; the language model gives them a motive and ties them to you. Every act is the next step on the same trail, every act
ends in a fight, and the saga in the villain's last stand - out in the land, in their dungeon, alone or with a group (the
task says so, and the log shows how many). Foes that do not live where the story needs them are set out there, made for
your level. What you have really done is kept as a list, and the tale may speak of nothing else as your deed. Which kind
of saga begins is chance and your own doing:

- a **hunt** for someone whose name may long stay unknown;
- a **people's saga** that turns on one of the great factions, chosen by how they stand to you: half way you take their
  side or turn against them, and the end mends or breaks it;
- a **long road**: one leader's word to another, through the lands between, an act in each of them;
- a **weapon** that comes to you plain and worn and grows with every act into one of legend (needs mod-everember);
- and, for those of level 50 who have made an enemy of a whole people, the road to its **leader**.

Each act has three or four stations that follow from one another, and a situation that every deed changes - the next task
grows from what the last one brought. An act may bring its own **sky**: storm, fog, black rain, an endless night that only
lifts when the act is won. How far your name has spread decides who asks you and how big the matter is: common
folk first, kings much later. `.journey saga` shows it all. Scouting only sends you where your map is still dark,
word is never carried a few steps, and the world hears of a deed only once it is done.

**Renown and titles.** Every land keeps its own renown: deeds done there raise it, and word carries a share to the
lands nearby. Stranger, known, respected, hero - the people treat you accordingly, and a hero of a land is named so.
All lands together are how far your name has spread, which decides how big a saga may be. An act's climax may earn a
title of honour the folk invent; `.journey title` lists them and picks the one you bear (shown in your tooltip),
`.journey renown` shows the lands.

**Trades.** Now and then an everyday errand asks you to make something with a trade you learned - bread for the
village, bandages for the guards (`PersonalJourney.Craft.Chance`, 15%). The server reads your trades and recipes
itself, and someone in a talk may ask for it too.

**What comes of a choice.** Every way of a saga's choice has a real consequence: a fine piece of gear taken for yourself,
someone in your debt who fights beside you in the next great battle, a bitter letter, hired blades on the road, a raid, a
people's soldiers sent against the place you stood up for, the fall of a village, a changed sky, or peace for a while. And
instead of taking one of the two ways you can say what you do in your own words (`.journey answer`, or the line under the
two ways).

**The world that changes.** A saga's villain, once hard pressed, or a choice may bring a great trouble over a land, for
everyone on the realm: signs first, then raids, the assault on a village, and the battle that decides it, each a day long
or less where heroes fight. A village nobody defends falls and stays in its foe's hands until it is won back
(`PersonalJourney.World.*`; `.journey world` tells what goes on). With heroes of level 55 and more, the undead bring the
realm's own Scourge Invasion with them, the elements the Elemental Invasions.

**Favours.** Folk near you ask a favour of their own accord now and then while the saga's task is in hand
(`PersonalJourney.SideTasks.Chance`). Someone you talk with (mod-ollama-chat-coa) may ask you for help too, but only with something that is really
around: creatures to hunt, things to gather, people to bring word to, places to scout. While the saga's task is in hand,
the request becomes a favour beside it (`PersonalJourney.SideTasks.Max`, 2 at once). Favours stand under their own
header in the quest log ("Favours", the saga's task under "Saga"), never move the saga on, and the one who asked
remembers them and thinks better of you.

**Choices in the saga.** When an act ends, and now and then when you hand a task in, the saga asks a choice of weight.
It first tells the scene that leads to it; news that comes in between is told by the one you hand the task to, never as
something you are supposed to have lived through.

## The button

The client add-on `PersonalJourney` (AFK Realm copies it into the client) puts a map button on the minimap ring:
click it to turn your journey on or off, shift-drag it to slide it round the map. It lights up while the journey is on, and it only
appears on a realm that runs this module.

## Finding who asks

Whoever has a task for you carries the yellow exclamation mark, and whoever waits for your word the yellow question mark,
like any quest giver. The add-on also shows them on the world map (zone and continent) and on the minimap: at its edge while
they are further off, so you know which way to go; point at a sign for the name, the task and the distance.

## Voices

With Companion Voice (AFK Realm's Voices), the add-on reads a journey task's text aloud when its window opens -
offer, progress and turn-in - in a voice of the speaker's people and sex.

## Commands

- `.journey on` / `.journey off`: your own journey, or the usual quests.
- `.journey new`: someone near you thinks of something else (not while you hold a task).
- `.journey restart`: your tale from its first line, as for a new hero; level, things and standing stay.
- `.journey status`: where your journey stands.
- `.journey choose 1|2`, `.journey way 1|2`: answer a saga choice or a giver's two ways without the add-on.
- `.journey answer <words>`: answer a saga choice in your own words.
- `.journey replan`: lay the saga you are on aside and begin a new one (your deeds and choices stay remembered).
- `.journey world`: the great trouble abroad and the places held by a foe.
- Game masters, to see things work: `.journey event raid|scouts|champion|rescue|lost|worldboss`,
  `.journey world begin|next|end|fall|free|sky <weather>`.

*Decline* in the quest window (with the add-on) turns an offered task down: a few seconds later the giver thinks of something else, of another kind and never the same target. `.journey decline` does the same without the add-on. Abandoning a task you took turns it down too; a new one comes after a minute.

## Letters

Now and then someone the hero knows writes to them by mail, written by the language model for this hero and this
moment:

- **Quest givers** the hero did journey tasks for: thanks or news after the task, how things stand since, a worry, a small
  favour, or a rumour about the hero they want the truth of (what the world tells of the hero, from mod-ollama-chat-coa).
- **Bots** the hero talked with or did tasks with in a group: their own adventures, a warning, a question about how the
  hero fares, the wish to travel together again.

The hero can answer, and the answer comes back after a while and takes up what they wrote. A bot is answered with the
mail's own Reply. An NPC's letter has its Reply button freed by the add-on; the letter goes to the NPC's name and the
server takes it (words only: items and money stay with the hero). The letters so far go into every new one, so a
correspondence grows. How the writer feels about the hero (mod-ollama-chat-coa's standing) sets the tone: a friend writes
warmly and more often, someone the hero treated badly coolly, and someone hostile not at all. A task done for a quest
giver raises their standing, and the hero's own letters raise or lower it by their tone.

Letters are rare on purpose: one a day unasked at most (answers to the hero's own come on top), never two within four
hours, one writer at most every three days, and nobody writes who has not dealt with the hero for a month. All of it is in
the `PersonalJourney.Letters.*` settings. `.letters status` lists who may write; `.letters test` (GM) has a letter written
now, in the mailbox half a minute after it is done.

## How it works

The quests live in reserved quest ids (`data/sql/db-world`), 300 per kind from 9900001. Each is lent to one character
while he holds a task, and its texts and objective are written for him. Settings: `conf/mod_personal_journey.conf.dist`.

## License

GNU AGPL v3, like AzerothCore.

## The journal

Every character carries an Adventurer's Journal, his diary. The road is noted as it goes - tasks finished, places reached, growing stronger - and with a book open the player writes the next entry: a diary page in the character's own voice, or a chapter of a novel about them, written by the language model from what happened since the last one. The novel has a book of its own (the Adventurer's Novel, given with the first chapter). The books fill in volumes: an entry that no longer fits begins the next volume whole, and every volume reads from its first page on. A volume can be given a title (the *Title* button in the book), which stands on its first page and, with the add-on, in its tooltip. A button copies the text out (for Discord and the like). *Rewrite* tears out the newest diary page or novel chapter and writes it again from the same days. Throwing a book away takes its entries out of the database with it. Commands: `.journal diary`, `.journal novel`, `.journal title diary|novel <volume> <title>`, `.journal rewrite diary|novel`, or `/journal` in the add-on.
