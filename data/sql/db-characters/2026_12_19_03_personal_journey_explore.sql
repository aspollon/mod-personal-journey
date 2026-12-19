-- mod-personal-journey: the spot an exploring task sends the hero to.
ALTER TABLE `character_personal_journey` ADD COLUMN `tx` FLOAT NOT NULL DEFAULT 0 AFTER `finished`,
  ADD COLUMN `ty` FLOAT NOT NULL DEFAULT 0 AFTER `tx`, ADD COLUMN `tz` FLOAT NOT NULL DEFAULT 0 AFTER `ty`;
