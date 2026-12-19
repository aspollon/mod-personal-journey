-- mod-personal-journey: each hero's journey, his current task and the story so far.
CREATE TABLE IF NOT EXISTS `character_personal_journey` (
  `guid` INT UNSIGNED NOT NULL,
  `enabled` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `state` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `type` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `shell` INT UNSIGNED NOT NULL DEFAULT 0,
  `giver` INT UNSIGNED NOT NULL DEFAULT 0,
  `ender` INT UNSIGNED NOT NULL DEFAULT 0,
  `target` INT UNSIGNED NOT NULL DEFAULT 0,
  `count` INT UNSIGNED NOT NULL DEFAULT 0,
  `zone` INT UNSIGNED NOT NULL DEFAULT 0,
  `title` VARCHAR(255) NOT NULL DEFAULT '',
  `text` TEXT NOT NULL,
  `objective` TEXT NOT NULL,
  `progress` TEXT NOT NULL,
  `done` TEXT NOT NULL,
  `story` TEXT NOT NULL,
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
