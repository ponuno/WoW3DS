"""SQL adapter for the Turtle WoW 1.18.1 world schema.

Verified against tortoise-wow@48cb227f2cb698920dc2f60eeadd6546243eb75e:
sql/base/tw_world_*.sql (190 files) followed by sql/database_updates/world/*.sql
(155 dated updates). Inside the dumps the tables are unprefixed, but the files and the
upstream tw_world database use the ``tw_world_`` prefix, so both spellings are accepted.

Column names are lower_snake_case; the logical aliases below map them onto the same
exporter fields as the Vanilla adapter.
"""
from . import AdapterError
from .mangos import MangosAdapter


class TurtleAdapter(MangosAdapter):
    profile_id = "turtle"
    source_family = "turtle-wow"

    TABLE_ALIASES = {
        "creature_template": ("creature_template", "tw_world_creature_template"),
        "creature": ("creature", "tw_world_creature"),
        "creature_loot_template": ("creature_loot_template", "tw_world_creature_loot_template"),
        "item_template": ("item_template", "tw_world_item_template"),
        "creature_questrelation": ("creature_questrelation", "tw_world_creature_questrelation"),
        "quest_template": ("quest_template", "tw_world_quest_template"),
        "reference_loot_template": ("reference_loot_template", "tw_world_reference_loot_template"),
        "areatrigger_teleport": ("areatrigger_teleport", "tw_world_areatrigger_teleport"),
    }

    def normalize(self, tables):
        try:
            return super().normalize(tables)
        except AdapterError as exc:
            names = ", ".join(sorted(tables.keys())[:40])
            raise AdapterError(
                "Turtle SQL schema is missing required world table(s); expected "
                "creature_template and creature (optionally tw_world_-prefixed). "
                f"Tables seen: {names}"
            ) from exc
