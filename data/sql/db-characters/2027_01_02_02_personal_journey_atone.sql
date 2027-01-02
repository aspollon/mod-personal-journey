-- mod-personal-journey: a favour may mend the hero's name with a people: which one, and by how much.
ALTER TABLE `character_personal_journey_side`
  ADD COLUMN `atone` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `giver_name`,
  ADD COLUMN `atone_gain` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `atone`;
