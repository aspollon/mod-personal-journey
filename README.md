# mod-personal-journey

A journey of your own instead of the quests everyone already knows. Prototype, for testing.

A character turns it on with `.journey on`. From then on he gets no standard quests (the bots keep theirs). Instead
a quest giver standing near him has something to ask: a task written for this character by the language model of
[mod-ollama-chat-coa](https://github.com/aspollon/mod-ollama-chat-coa), from his race, his class, where he is and
the story so far. One task at a time; finish it and the next chapter follows, often from the person who received you.

## Kinds of task

- **Carry word**: bring a message to someone in another place, and turn it in there.
- **Slay**: drive off creatures around the giver.
- **Gather**: bring things those creatures carry.

Who gives what fits their role: a guard sends you to fight, a farmer rather asks for supplies. The server picks what
is possible (people near, creatures around, people elsewhere); the model only chooses among it and writes the words.
Money and experience are the server's. Without a language model, or when it is busy, the task comes in plain wording.

## Commands

- `.journey on` / `.journey off`: your own journey, or the usual quests.
- `.journey new`: someone near you thinks of something else (not while you hold a task).
- `.journey status`: where your journey stands.

Abandoning a journey task turns it down; a new one comes after a minute.

## How it works

The quests live in reserved quest ids (`data/sql/db-world`), 300 per kind from 9900001. Each is lent to one character
while he holds a task, and its texts and objective are written for him. Settings: `conf/mod_personal_journey.conf.dist`.

## License

GNU AGPL v3, like AzerothCore.
