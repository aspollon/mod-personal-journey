-- mod-personal-journey: the plot behind a saga (its real villain, the people it turns on, the road it takes, what the
-- hero has really done), and what goes on in the world: places held by a foe, and the one great trouble that grows.
CREATE TABLE IF NOT EXISTS `character_personal_journey_plot` (
  `guid` INT UNSIGNED NOT NULL,
  `data` MEDIUMTEXT COMMENT 'name, tab, value - a line each',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
CREATE TABLE IF NOT EXISTS `character_personal_journey_placed` (
  `guid` INT UNSIGNED NOT NULL,
  `shell` INT UNSIGNED NOT NULL,
  `data` TEXT COMMENT 'the foes the module sets out for a task',
  PRIMARY KEY (`guid`, `shell`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
CREATE TABLE IF NOT EXISTS `personal_journey_world` (
  `kind` VARCHAR(8) NOT NULL COMMENT 'hold: a place a foe has taken; arc: the trouble that grows over a land',
  `id` INT UNSIGNED NOT NULL,
  `data` TEXT,
  PRIMARY KEY (`kind`, `id`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
