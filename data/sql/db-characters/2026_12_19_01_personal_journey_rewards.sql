-- mod-personal-journey: the reward items of a hero's current task.
ALTER TABLE `character_personal_journey` ADD COLUMN `rewards` VARCHAR(64) NOT NULL DEFAULT '' AFTER `story`;
