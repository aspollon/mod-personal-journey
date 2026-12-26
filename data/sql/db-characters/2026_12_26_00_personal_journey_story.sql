-- mod-personal-journey: what makes a saga a story - its foe and stakes, how things stand in the current act, and what
-- is carried on to the next saga (a friend made, a thread left open).
CREATE TABLE IF NOT EXISTS `character_personal_journey_story` (
  `guid` INT UNSIGNED NOT NULL,
  `villain` TEXT COMMENT 'who stands behind the saga''s trouble, and why',
  `stakes` TEXT COMMENT 'what is lost if the hero fails',
  `situation` TEXT COMMENT 'how things stand now in the current act; each deed adds what came of it',
  `cast` TEXT COMMENT 'people met who may come back',
  `threads` TEXT COMMENT 'threads left open for a later saga',
  PRIMARY KEY (`guid`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
