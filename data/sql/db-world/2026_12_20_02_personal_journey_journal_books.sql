-- mod-personal-journey: the diary (the journal of before, now in volumes, so more than one may be carried) and the novel.
DELETE FROM `item_template` WHERE `entry` IN (9901001, 9901002);
INSERT INTO `item_template` (`entry`, `class`, `subclass`, `SoundOverrideSubclass`, `name`, `displayid`, `Quality`, `Flags`,
  `BuyCount`, `BuyPrice`, `SellPrice`, `InventoryType`, `AllowableClass`, `AllowableRace`, `ItemLevel`, `maxcount`, `stackable`,
  `bonding`, `description`, `Material`, `VerifiedBuild`)
VALUES
(9901001, 15, 0, -1, 'Adventurer''s Journal', 7138, 1, 0, 1, 0, 0, 0, -1, -1, 1, 0, 1, 1,
  'Your own road, in your own words.', 4, 12340),
(9901002, 15, 0, -1, 'Adventurer''s Novel', 7956, 1, 0, 1, 0, 0, 0, -1, -1, 1, 0, 1, 1,
  'Your road, told as a tale.', 4, 12340);
