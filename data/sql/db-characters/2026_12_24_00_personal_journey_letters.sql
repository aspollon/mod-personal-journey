-- mod-personal-journey: letters - who may write to each hero, the letters that passed, and how many came today.
CREATE TABLE IF NOT EXISTS `character_personal_journey_contacts` (
  `guid` INT UNSIGNED NOT NULL,
  `kind` TINYINT UNSIGNED NOT NULL COMMENT '0 an NPC (id: creature entry), 1 a bot (id: its character guid)',
  `id` INT UNSIGNED NOT NULL,
  `name` VARCHAR(64) NOT NULL DEFAULT '',
  `about` VARCHAR(255) NOT NULL DEFAULT '' COMMENT 'what they last went through together',
  `met` INT UNSIGNED NOT NULL DEFAULT 0,
  `deeds` INT UNSIGNED NOT NULL DEFAULT 0,
  `last_letter` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`, `kind`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_personal_journey_letters` (
  `id` INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `guid` INT UNSIGNED NOT NULL,
  `kind` TINYINT UNSIGNED NOT NULL,
  `contact` INT UNSIGNED NOT NULL,
  `from_hero` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `subject` VARCHAR(64) NOT NULL DEFAULT '',
  `body` TEXT,
  `at` INT UNSIGNED NOT NULL DEFAULT 0,
  `reply_at` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the hero''s letter: when its answer is written (0 answered)',
  PRIMARY KEY (`id`),
  KEY `idx_guid` (`guid`, `kind`, `contact`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_personal_journey_post` (
  `guid` INT UNSIGNED NOT NULL,
  `day` INT UNSIGNED NOT NULL DEFAULT 0,
  `today` INT UNSIGNED NOT NULL DEFAULT 0,
  `last_letter` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
