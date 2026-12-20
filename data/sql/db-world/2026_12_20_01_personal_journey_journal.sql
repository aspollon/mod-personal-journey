-- mod-personal-journey: the journal every character carries (its text is the character's own, kept per item).
DELETE FROM `item_template` WHERE `entry` = 9901001;
INSERT INTO `item_template` (`entry`, `class`, `subclass`, `SoundOverrideSubclass`, `name`, `displayid`, `Quality`, `Flags`,
  `BuyCount`, `BuyPrice`, `SellPrice`, `InventoryType`, `AllowableClass`, `AllowableRace`, `ItemLevel`, `maxcount`, `stackable`,
  `bonding`, `description`, `Material`, `VerifiedBuild`)
VALUES (9901001, 15, 0, -1, 'Adventurer''s Journal', 7138, 1, 0, 1, 0, 0, 0, -1, -1, 1, 1, 1, 1,
  'Your own road, in your own words.', 4, 12340);
