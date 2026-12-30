"""Explicit inputs for repository qualification fixtures, not tool discovery."""

import os
import sys


def require_tool_inputs(specifications):
    """Retain explicit values or use the named test-only environment inputs.

    Presence does not establish compatibility, integrity or backend success.
    The original fixture and Engine must still validate and execute every tool.
    Relative paths retain the fixture's existing working-directory semantics.
    Missing configuration is NOT RUN; no process or network request is made.
    """
    values = []
    missing = []
    for name, explicit in specifications:
        value = str(explicit) if explicit is not None else os.environ.get(name, "")
        values.append(value)
        if not value:
            missing.append(name)
    if missing:
        print("NOT RUN: explicit qualification configuration is required: " + ", ".join(missing), file=sys.stderr)
        raise SystemExit(77)
    return values
