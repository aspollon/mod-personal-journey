-- mod-personal-journey: each hero's saga - the acts planned ahead, what went before, the choices made, a choice waiting.
CREATE TABLE IF NOT EXISTS `character_personal_journey_saga` (
  `guid` INT UNSIGNED NOT NULL,
  `saga_no` INT UNSIGNED NOT NULL DEFAULT 0,
  `title` VARCHAR(120) NOT NULL DEFAULT '',
  `thread` TEXT,
  `past` TEXT,
  `decisions` TEXT,
  `acts` TEXT COMMENT 'one act a line: title, goal, foe, where (tab between)',
  `act_no` INT UNSIGNED NOT NULL DEFAULT 1,
  `written` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'tasks written in the current act',
  `climax` VARCHAR(120) NOT NULL DEFAULT '' COMMENT 'the title of the act''s climax, once written',
  `question` TEXT,
  `option_a` VARCHAR(120) NOT NULL DEFAULT '',
  `option_b` VARCHAR(120) NOT NULL DEFAULT '',
  `faction_a` VARCHAR(60) NOT NULL DEFAULT '',
  `faction_b` VARCHAR(60) NOT NULL DEFAULT '',
  `act_len` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'tasks in the current act, drawn when it begins',
  `mains` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'main tasks written in it',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
