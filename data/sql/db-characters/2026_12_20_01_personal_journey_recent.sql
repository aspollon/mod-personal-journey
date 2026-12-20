-- mod-personal-journey: the people, creatures, things and places of the last tasks, kept over a restart.
ALTER TABLE `character_personal_journey` ADD COLUMN `recent` VARCHAR(512) NOT NULL DEFAULT '' AFTER `arc_len`;
