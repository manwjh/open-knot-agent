"""Shared helpers for host tools (not the Knot link protocol — see knotlink).

Each module here is imported by name: `knotlib.paths`, `knotlib.prompt_parts`.
Nothing is re-exported at this level, because a second name for a constant is a
second place to change it.
"""
