-- mod-personal-journey: the journal's books, diary and novel, in volumes (which entries each holds, its title).
CREATE TABLE IF NOT EXISTS `character_journal_book` (
  `guid` INT UNSIGNED NOT NULL,
  `style` TINYINT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0 diary, 1 novel',
  `volume` INT UNSIGNED NOT NULL,
  `title` VARCHAR(80) NOT NULL DEFAULT '' COMMENT 'empty: the first page''s title',
  `item` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT 'the book item that carries it',
  `first_n` INT UNSIGNED NOT NULL DEFAULT 0,
  `last_n` INT UNSIGNED NOT NULL DEFAULT 0 COMMENT '0: the open volume',
  PRIMARY KEY (`guid`, `style`, `volume`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
