# mod-personal-journey

A journey of your own instead of the quests everyone already knows. Prototype, for testing.

A character turns it on with `.journey on`. From then on he gets no standard quests (the bots keep theirs). Instead
a quest giver standing near him has something to ask: a task written for this character by the language model of
[mod-ollama-chat-coa](https://github.com/aspollon/mod-ollama-chat-coa), from his race, his class, where he is and
the story so far. One task at a time; finish it and the next chapter follows, often from the person who received you.

## Kinds of task

- **Carry word**: bring a message to someone in another place, and turn it in there.
- **Slay**: drive off creatures that live out in the land around the giver.
- **Gather**: bring things those creatures carry.
- **Explore**: go and look at a place in the land around (a farm, a mine, a camp, named as the game names it), then report back; the map marks the spot.
- **Bounty** (from level 10): bring down one strong, elite foe nearby; better paid, and best done with friends.

Every journey task can be shared: a party member gets the same task and you do it together.

Each task offers three rewards to choose from, besides money and experience: gear for your class and level (the armour you wear best, weapons you can use), white to epic - bounties more often blue or purple - or supplies where nothing fits. Every twelfth task closes a chapter: the giver hands over an heirloom of their family (account-bound, it grows with you), one you can use and do not have yet.

The world map marks where the creatures live and where to turn the task in, as with any quest.

After a message comes other work where there is any, so the journey does not turn into a postal round.

Who gives what fits their role: a guard sends you to fight, a farmer rather asks for supplies. The server picks what
is possible (people near, creatures around, people elsewhere); the model only chooses among it and writes the words.
Money and experience are the server's. Without a language model, or when it is busy, the task comes in plain wording.

## Free talk

Quest givers and townsfolk have *Let's talk* in their window (vendors, trainers, bankers, flight masters, innkeepers
and the like do not: they are there for their service). The game asks what you say; the NPC answers in the window and
aloud, in character, and remembers the last few lines. At the first talk the language model invents who the NPC is -
manner, past, what they do now - and that stays for good. A quest giver can think of a task when you ask for work, or
of another one when you tell him his is too far or too hard. Silent townsfolk become clickable for it
(`PersonalJourney.Talk.*`). With Companion Voice the NPC speaks in a voice of their people and sex.

Free talk works whether or not your own journey is on; tasks out of it only come while it is.

## The button

The client add-on `PersonalJourney` (AFK Realm copies it into the client) puts a map button on the minimap ring:
click it to turn your journey on or off, shift-drag it to slide it round the map. It lights up while the journey is on, and it only
appears on a realm that runs this module.

## Commands

- `.journey on` / `.journey off`: your own journey, or the usual quests.
- `.journey new`: someone near you thinks of something else (not while you hold a task).
- `.journey status`: where your journey stands.

*Decline* in the quest window (with the add-on) turns an offered task down: a few seconds later the giver thinks of something else, of another kind and never the same target. `.journey decline` does the same without the add-on. Abandoning a task you took turns it down too; a new one comes after a minute.

## How it works

The quests live in reserved quest ids (`data/sql/db-world`), 300 per kind from 9900001. Each is lent to one character
while he holds a task, and its texts and objective are written for him. Settings: `conf/mod_personal_journey.conf.dist`.

## License

GNU AGPL v3, like AzerothCore.
