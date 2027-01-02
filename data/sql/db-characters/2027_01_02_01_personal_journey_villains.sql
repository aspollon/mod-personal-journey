-- mod-personal-journey: the villains an account's characters have met, so that a hero made anew meets another one.
CREATE TABLE IF NOT EXISTS `account_personal_journey_villain` (
  `account` INT UNSIGNED NOT NULL,
  `villain` INT UNSIGNED NOT NULL,
  `at` INT UNSIGNED NOT NULL DEFAULT 0,
  PRIMARY KEY (`account`, `villain`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
-- those already met
INSERT IGNORE INTO `account_personal_journey_villain` (`account`, `villain`, `at`)
SELECT `account`, `villain`, UNIX_TIMESTAMP() FROM (
  SELECT c.`account`, CAST(SUBSTRING_INDEX(SUBSTRING_INDEX(CONCAT('\n', p.`data`), '\nvillain\t', -1), '\n', 1) AS UNSIGNED) AS `villain`
  FROM `character_personal_journey_plot` p JOIN `characters` c ON c.`guid` = p.`guid`
  WHERE CONCAT('\n', p.`data`) LIKE '%\nvillain\t%') v WHERE `villain` > 0;
