-- mod-personal-journey: mixed hunts (up to three kinds of creature) and stories told over several tasks.
ALTER TABLE `character_personal_journey` ADD COLUMN `target2` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `tz`,
  ADD COLUMN `count2` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `target2`,
  ADD COLUMN `target3` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `count2`,
  ADD COLUMN `count3` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `target3`,
  ADD COLUMN `arc_giver` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `count3`,
  ADD COLUMN `arc_step` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `arc_giver`,
  ADD COLUMN `arc_len` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `arc_step`;
