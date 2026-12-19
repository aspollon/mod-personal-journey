-- mod-personal-journey: shells can be shared in a party, and offer three items to choose from.
-- The items are placeholders here; the module writes each hero's own choice into his shell.
UPDATE `quest_template` SET `Flags` = `Flags` | 8,
  `RewardChoiceItemID1` = 118, `RewardChoiceItemQuantity1` = 1,
  `RewardChoiceItemID2` = 118, `RewardChoiceItemQuantity2` = 1,
  `RewardChoiceItemID3` = 118, `RewardChoiceItemQuantity3` = 1
WHERE `ID` BETWEEN 9900001 AND 9900900;
