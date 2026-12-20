-- mod-personal-journey: journal entries and what they are written from.
CREATE TABLE IF NOT EXISTS `character_journal` (
  `guid` INT UNSIGNED NOT NULL,
  `n` INT UNSIGNED NOT NULL,
  `at` INT UNSIGNED NOT NULL DEFAULT 0,
  `style` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 diary, 1 novel',
  `title` VARCHAR(120) NOT NULL DEFAULT '',
  `text` TEXT NOT NULL,
  `up_to` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the last event this entry tells',
  PRIMARY KEY (`guid`, `n`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_journal_event` (
  `id` INT UNSIGNED NOT NULL AUTO_INCREMENT,
  `guid` INT UNSIGNED NOT NULL,
  `at` INT UNSIGNED NOT NULL DEFAULT 0,
  `what` VARCHAR(1000) NOT NULL DEFAULT '',
  PRIMARY KEY (`id`),
  KEY `guid` (`guid`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
