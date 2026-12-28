-- mod-personal-journey: the shells are plain quests now, no longer repeatable ones. The game marks a repeatable quest
-- with a blue question mark and leaves it off the minimap; these get the yellow exclamation mark. The module itself
-- clears a finished shell from the hero's record, so it can be lent to him again.
UPDATE `quest_template_addon` SET `SpecialFlags` = `SpecialFlags` & ~1 WHERE `ID` BETWEEN 9900001 AND 9901200;
