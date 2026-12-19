-- mod-personal-journey: who a talking NPC is (written by the language model at the first talk, then kept).
CREATE TABLE IF NOT EXISTS `character_personal_journey_npc` (
  `entry`   INT UNSIGNED NOT NULL,
  `persona` TEXT NOT NULL,
  PRIMARY KEY (`entry`)
) ENGINE=InnoDB DEFAULT CHARSET=utf8mb4;
