-- mod-personal-journey: exploring tasks get a credit slot (creature 1, "Waypoint", which nobody meets), so the quest
-- log counts the scouting and the world map draws the place to scout.
UPDATE `quest_template` SET `RequiredNpcOrGo1` = 1, `RequiredNpcOrGoCount1` = 1 WHERE `ID` BETWEEN 9900901 AND 9901200;
