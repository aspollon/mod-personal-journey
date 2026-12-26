-- mod-personal-journey: how well each land knows the hero (renown per zone), and the titles the hero was given.
CREATE TABLE IF NOT EXISTS `character_personal_journey_renown` (
  `guid` INT UNSIGNED NOT NULL,
  `zone` INT UNSIGNED NOT NULL,
  `points` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`guid`, `zone`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;

CREATE TABLE IF NOT EXISTS `character_personal_journey_titles` (
  `guid` INT UNSIGNED NOT NULL,
  `title` VARCHAR(80) NOT NULL,
  `active` TINYINT UNSIGNED NOT NULL DEFAULT 0,
  `given` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'unix time',
  PRIMARY KEY (`guid`, `title`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
