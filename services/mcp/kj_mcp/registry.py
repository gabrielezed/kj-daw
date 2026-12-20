"""Translate structured operation arguments using the live registry."""

import re

from .wire import MAX_BATCH, MAX_RECORD, LiveError, quote_text

ENTITY_MAX = 9_007_199_254_740_991
ID_TYPES = {"trackId", "clipId", "sourceId", "noteId", "tempoPointId", "meterPointId", "audioAssetId",
            "patternId", "patternLaneId", "patternPlacementId", "groupId", "channelId", "slotId", "audioRegionId"}
ID_LISTS = {"noteIds", "audioRegionIds"}
FIELD_TYPES = ID_TYPES | ID_LISTS | {"automationPoints", "tick", "u32", "i32", "string"}
I32 = 2_147_483_647


def entity_id(value: str, maximum: int = ENTITY_MAX) -> str:
    if not isinstance(value, str) or not re.fullmatch(r"[1-9][0-9]{0,15}", value) or int(value) > maximum:
        raise LiveError("arguments")
    return value


def registry(result: dict) -> dict:
    try:
        if result["apiVersion"] != 1 or result["live"]["protocol"] != 1:
            raise LiveError("version")
        if result["maxRecordBytes"] != MAX_RECORD or result["live"]["maxBatch"] != MAX_BATCH:
            raise LiveError("version")
        catalog = {}
        for operation in result["commands"]:
            name = operation["name"]
            if not re.fullmatch(r"[a-z]+(?:[.-][a-z]+)+", name) or name in catalog:
                raise ValueError()
            fields = {}
            for item in operation["fields"]:
                key, kind = item["name"], item["type"]
                if not re.fullmatch(r"[a-z][A-Za-z0-9]*", key) or kind not in FIELD_TYPES or key in fields:
                    raise ValueError()
                field = {"name": key, "type": kind, "required": True}
                if kind == "string":
                    field["maxUtf8Bytes"] = int(item["maxUtf8Bytes"])
                    if "encoding" in item:
                        field["encoding"] = item["encoding"]
                elif kind in ID_LISTS:
                    field.update(minItems=int(item["minItems"]), maxItems=int(item["maxItems"]))
                elif kind == "automationPoints":
                    # A list of {"tick", "value"} objects in ascending tick order; empty clears when minItems is 0.
                    field.update(minItems=int(item.get("minItems", 0)), maxItems=int(item["maxItems"]),
                                 encoding=item["encoding"], units=item["units"])
                else:
                    field.update(minimum=int(item["minimum"]), maximum=int(item["maximum"]))
                    if "unit" in item:
                        field["unit"] = item["unit"]
                    for metadata in ("default", "silenceValue"):
                        if metadata in item:
                            field[metadata] = int(item[metadata])
                fields[key] = field
            if not fields or operation["permission"] != "project.write":
                raise ValueError()
            catalog[name] = {
                "name": name, "permission": operation["permission"],
                "fields": list(fields.values()), "errors": operation["errors"],
            }
        if not catalog:
            raise ValueError()
        return {
            "apiVersion": 1, "ticksPerQuarter": int(result["ticksPerQuarter"]),
            "maxBatch": MAX_BATCH, "maxCreated": int(result["live"]["maxCreated"]),
            "maxRecordBytes": MAX_RECORD, "operations": catalog,
            **({"effectTypes": result["effectTypes"]} if "effectTypes" in result else {}),
            **({"instrumentTypes": result["instrumentTypes"]} if "instrumentTypes" in result else {}),
        }
    except (ValueError, KeyError, TypeError):
        raise LiveError("response") from None


def field_value(field: dict, value) -> str:
    kind = field["type"]
    if kind == "string":
        return quote_text(value, field["maxUtf8Bytes"])
    if kind in ID_LISTS:
        if not isinstance(value, list) or not field["minItems"] <= len(value) <= field["maxItems"]:
            raise LiveError("arguments")
        ids = [entity_id(item) for item in value]
        if len(set(ids)) != len(ids):
            raise LiveError("arguments")
        return ",".join(ids)
    if kind == "automationPoints":
        if not isinstance(value, list) or not field.get("minItems", 0) <= len(value) <= field["maxItems"]:
            raise LiveError("arguments")
        pairs = []
        for point in value:
            if (not isinstance(point, dict) or point.keys() != {"tick", "value"} or type(point["tick"]) is not int
                    or type(point["value"]) is not int or not 0 <= point["tick"] <= ENTITY_MAX
                    or not -I32 - 1 <= point["value"] <= I32):
                raise LiveError("arguments")
            pairs.append(f'{point["tick"]}:{point["value"]}')
        return ",".join(pairs) if pairs else "none"
    if kind in ID_TYPES:
        if field.get("minimum", 1) == 0 and value == "0":
            return value
        return entity_id(value, field["maximum"])
    if type(value) is not int or not field["minimum"] <= value <= field["maximum"]:
        raise LiveError("arguments")
    return str(value)


def encode_batch(catalog: dict, operations: list[dict]) -> tuple[str, ...]:
    if not 1 <= len(operations) <= MAX_BATCH:
        raise LiveError("limit")
    records = []
    for operation in operations:
        schema = catalog.get(operation["name"])
        if schema is None:
            raise LiveError("method")
        fields = schema["fields"]
        values = operation["fields"]
        if values.keys() != {field["name"] for field in fields}:
            raise LiveError("arguments")
        record = " ".join((schema["name"], *(field_value(field, values[field["name"]]) for field in fields)))
        if len(record.encode("utf-8")) > MAX_RECORD:
            raise LiveError("limit")
        records.append(record)
    return tuple(records)
