-- mod-personal-journey: two more credits the module hands out, as creatures nobody meets: a foe set out for a saga's
-- task brought down, and the one who leads them.
DELETE FROM `creature_template` WHERE `entry` IN (9909903, 9909904);
INSERT INTO `creature_template` (`entry`, `name`, `minlevel`, `maxlevel`, `faction`, `unit_class`, `flags_extra`) VALUES
(9909903, 'Foe of the saga', 1, 1, 35, 1, 128),
(9909904, 'Villain of the saga', 1, 1, 35, 1, 128);
DELETE FROM `creature_template_model` WHERE `CreatureID` IN (9909903, 9909904);
INSERT INTO `creature_template_model` (`CreatureID`, `Idx`, `CreatureDisplayID`, `DisplayScale`, `Probability`) VALUES
(9909903, 0, 11686, 1, 1),
(9909904, 0, 11686, 1, 1);
