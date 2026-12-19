"""SQL adapter for the classicdb / CMaNGOS Vanilla 1.12.1 world schema.

Verified against classicdb@5df7f7c28debfc8b5660e796505ef36c16b4a0bc
(Full_DB/ClassicDB_1_7_z2684.sql + updates/1451..1472). The exporter maps columns by
name; this module records the exact aliases and required columns so schema drift is
reported instead of silently substituting defaults.

Table names in the dump are unprefixed; column names are CamelCase in this source.
"""
from . import AdapterError


class MangosAdapter:
    profile_id = "vanilla"
    source_family = "mangos-classic"

    TABLE_ALIASES = {
        "creature_template": ("creature_template", "creature_template_classic"),
        "creature": ("creature", "creature_spawn"),
        "creature_loot_template": ("creature_loot_template",),
        "item_template": ("item_template",),
        "creature_questrelation": ("creature_questrelation",),
        "quest_template": ("quest_template",),
        "reference_loot_template": ("reference_loot_template",),
        "areatrigger_teleport": ("areatrigger_teleport",),
    }

    REQUIRED = ("creature_template", "creature")

    # A table is usable only if these logical fields can be found through COLUMN_ALIASES.
    REQUIRED_COLUMNS = {
        "creature_template": ("entry", "name"),
        "creature": ("id", "map", "position_x", "position_y", "position_z"),
        "creature_loot_template": ("entry", "item", "chance", "min_count_or_ref", "max_count"),
        "item_template": ("entry", "name"),
        "creature_questrelation": ("id", "quest"),
        "quest_template": ("entry", "title"),
    }

    # Logical exporter field -> accepted source columns (first match wins in the exporter).
    COLUMN_ALIASES = {
        "creature_template": {
            "entry": ("Entry", "entry"),
            "name": ("Name", "name"),
            "subname": ("SubName", "subname"),
            "display": ("ModelId1", "display_id1", "displayid", "display_id"),
            "min_level": ("MinLevel", "level_min", "min_level"),
            "max_level": ("MaxLevel", "level_max", "max_level"),
            "health_min": ("MinLevelHealth", "health_min", "minhealth"),
            "health_max": ("MaxLevelHealth", "health_max", "maxhealth"),
            "mana_min": ("MinLevelMana", "mana_min", "minmana"),
            "damage_min": ("MinMeleeDmg", "dmg_min", "mindmg"),
            "damage_max": ("MaxMeleeDmg", "dmg_max", "maxdmg"),
            "attack_time": ("MeleeBaseAttackTime", "base_attack_time", "baseattacktime"),
            "faction": ("FactionAlliance", "faction", "FactionHorde", "faction_a"),
            "rank": ("Rank", "rank"),
            "creature_type": ("CreatureType", "type", "creature_type"),
            "npc_flags": ("NpcFlags", "npc_flags", "npcflag"),
            "scale": ("Scale", "scale"),
            "speed_run": ("SpeedRun", "speed_run"),
            "detection_range": ("DetectionRange", "detection_range", "aggro_range"),
            "loot_id": ("LootId", "loot_id", "lootid"),
            "armor": ("Armor", "armor"),
        },
        "creature": {
            "guid": ("guid",),
            "id": ("id", "entry"),
            "map": ("map", "Map"),
            "position_x": ("position_x", "pos_x"),
            "position_y": ("position_y", "pos_y"),
            "position_z": ("position_z", "pos_z"),
            "orientation": ("orientation",),
            "respawn": ("spawntimesecs", "spawntimesecsmin", "spawntime"),
        },
        "creature_loot_template": {
            "entry": ("entry", "lootid"),
            "item": ("item", "Item"),
            "chance": ("ChanceOrQuestChance", "chance"),
            "min_count_or_ref": ("mincountOrRef", "mincount"),
            "max_count": ("maxcount",),
            "group": ("groupid",),
            "condition": ("condition_id",),
        },
        "item_template": {
            "entry": ("entry", "Entry"),
            "name": ("name", "Name"),
            "description": ("description", "Description"),
            "display": ("displayid", "display_id", "DisplayInfoID"),
            "quality": ("Quality", "quality"),
            "inventory_type": ("InventoryType", "inventory_type"),
            "item_level": ("ItemLevel", "item_level"),
            "required_level": ("RequiredLevel", "required_level"),
            "stackable": ("stackable", "max_stack"),
            "buy_price": ("BuyPrice", "buy_price"),
            "sell_price": ("SellPrice", "sell_price"),
            "armor": ("armor",),
            "delay": ("delay", "Delay"),
            "damage_min": ("dmg_min1", "dmg_min"),
            "damage_max": ("dmg_max1", "dmg_max"),
            "class": ("class", "class_"),
            "subclass": ("subclass", "subclass_"),
            "allowable_class": ("AllowableClass", "allowable_class"),
            "required_skill": ("RequiredSkill", "required_skill"),
            "required_skill_rank": ("RequiredSkillRank", "required_skill_rank"),
            "max_count": ("max_count", "maxcount", "unique"),
            "bonding": ("bonding", "bind_type"),
            "block": ("block",),
            "stat_type": tuple(f"stat_type{n}" for n in range(1, 11)),
            "stat_value": tuple(f"stat_value{n}" for n in range(1, 11)),
        },
        "creature_questrelation": {
            "id": ("id", "creature_id"),
            "quest": ("quest",),
        },
        "quest_template": {
            "entry": ("entry", "Entry"),
            "title": ("Title", "title"),
            "details": ("Details", "details"),
            "completion": ("CompletionText", "EndText", "OfferRewardText",
                           "completion_text", "end_text"),
            "level": ("QuestLevel", "quest_level"),
            "req_creature_1": ("ReqCreatureOrGOId1", "req_creature_or_go_id1"),
            "req_item_1": ("ReqItemId1", "req_item_id1"),
            "req_count_1": ("ReqCreatureOrGOCount1", "req_creature_or_go_count1",
                            "ReqItemCount1", "req_item_count1"),
            "objective_text_1": ("ObjectiveText1", "objective_text1"),
            "xp": ("RewardXP", "RewXP", "reward_xp"),
            "money": ("RewardMoney", "RewOrReqMoney", "reward_money"),
            "reward_item": tuple(f"RewItemId{n}" for n in range(1, 5)),
            "reward_count": tuple(f"RewItemCount{n}" for n in range(1, 5)),
            "reward_choice_item": tuple(f"RewChoiceItemId{n}" for n in range(1, 7)),
        },
    }

    def normalize(self, tables):
        normalized = {}
        lower = {name.lower(): rows for name, rows in tables.items()}
        for canonical, aliases in self.TABLE_ALIASES.items():
            for alias in aliases:
                if alias.lower() in lower:
                    normalized[canonical] = lower[alias.lower()]
                    break
        missing = [name for name in self.REQUIRED if name not in normalized]
        if missing:
            raise AdapterError(
                f"{self.source_family} dump is missing required table(s): "
                + ", ".join(missing)
            )
        return normalized

    def _has_column(self, row, aliases):
        keys = {k.lower() for k in row}
        return any(alias.lower() in keys for alias in aliases)

    def validate_columns(self, tables):
        """Return {table: [missing logical fields]} for non-empty tables.

        Empty tables carry no column information, so they are skipped rather than reported.
        This is a diagnostic used by the import report; it never invents values or aborts
        an export, because the exporter deliberately falls back per field.
        """
        normalized = self.normalize(tables)
        missing = {}
        for table, fields in self.REQUIRED_COLUMNS.items():
            rows = normalized.get(table)
            if not rows:
                continue
            aliases = self.COLUMN_ALIASES.get(table, {})
            lost = [f for f in fields if not self._has_column(rows[0], aliases.get(f, ()))]
            if lost:
                missing[table] = lost
        return missing
