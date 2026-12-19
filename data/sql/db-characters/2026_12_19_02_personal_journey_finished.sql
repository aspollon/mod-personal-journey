-- mod-personal-journey: how many journey tasks a hero has finished (every so many close a chapter with an heirloom).
ALTER TABLE `character_personal_journey` ADD COLUMN `finished` INT UNSIGNED NOT NULL DEFAULT 0 AFTER `rewards`;
