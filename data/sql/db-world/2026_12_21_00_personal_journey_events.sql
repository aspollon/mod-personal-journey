-- mod-personal-journey: world events. Quest shells 9909001-9909030, one for each event going on, given to everyone who
-- takes part; two credits the module hands out (a foe of the event slain, the event's goal reached), as creatures
-- nobody meets.
DELETE FROM `quest_template` WHERE `ID` BETWEEN 9909001 AND 9909030;
DELETE FROM `quest_template_addon` WHERE `ID` BETWEEN 9909001 AND 9909030;
INSERT INTO `quest_template` (`ID`, `QuestType`, `QuestLevel`, `MinLevel`, `QuestSortID`, `RewardXPDifficulty`, `RewardMoney`, `LogTitle`, `LogDescription`, `QuestDescription`, `AreaDescription`, `QuestCompletionLog`, `RequiredNpcOrGo1`, `RequiredNpcOrGoCount1`, `RequiredNpcOrGo2`, `RequiredNpcOrGoCount2`, `Flags`) VALUES
(9909001,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909002,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909003,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909004,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909005,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909006,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909007,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909008,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909009,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909010,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909011,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909012,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909013,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909014,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909015,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909016,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909017,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909018,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909019,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909020,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909021,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909022,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909023,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909024,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909025,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909026,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909027,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909028,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909029,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0),
(9909030,2,-1,1,0,5,0,'An Event','','','','',9909901,1,9909902,1,0);

DELETE FROM `creature_template` WHERE `entry` IN (9909901, 9909902);
INSERT INTO `creature_template` (`entry`, `name`, `minlevel`, `maxlevel`, `faction`, `unit_class`, `flags_extra`) VALUES
(9909901, 'Foe of the event', 1, 1, 35, 1, 128),
(9909902, 'Goal of the event', 1, 1, 35, 1, 128);
DELETE FROM `creature_template_model` WHERE `CreatureID` IN (9909901, 9909902);
INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`) VALUES
(9909901, 0, 11686, 1, 1),
(9909902, 0, 11686, 1, 1);
