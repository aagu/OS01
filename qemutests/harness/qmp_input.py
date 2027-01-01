"""QMP input-send-event payload builders shared by GUI QEMU suites."""

from __future__ import annotations


def qmp_key_event(down: bool, qcode: str) -> dict:
    """The exact ``input-send-event`` payload for a key edge."""
    return {
        "type": "key",
        "data": {"down": down, "key": {"type": "qcode", "data": qcode}},
    }


def qmp_rel_event(axis: str, value: int) -> dict:
    """The exact ``input-send-event`` payload for a relative motion axis."""
    return {"type": "rel", "data": {"axis": axis, "value": value}}


def qmp_btn_event(down: bool, button: str) -> dict:
    """The exact ``input-send-event`` payload for a mouse button edge."""
    return {"type": "btn", "data": {"down": down, "button": button}}
