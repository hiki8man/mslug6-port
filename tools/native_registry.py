"""Versioned, opt-in groups for a game's post-translation hook.

The adapter pins the version and any literals *outside* the translated body.
The binder still has to check every body and the paths it replaces. Invalid
configuration is an error. A different guest revision stays on the AOT path.
"""
from __future__ import annotations

from collections import Counter
from collections.abc import Mapping
from dataclasses import asdict, dataclass
import re
from typing import Callable

if __package__:
    from . import native_adx, native_bulk, native_sdk, native_switch
else:
    import native_adx
    import native_bulk
    import native_sdk
    import native_switch


_BINDERS = {
    native_sdk.Request: native_sdk.bind,
    native_sdk.Fragment: native_sdk.bind,
    native_sdk.Leaf: native_sdk.bind,
    native_sdk.ShcCopy: native_sdk.bind,
    native_sdk.TaskScan: native_sdk.bind,
    native_sdk.ReturnCall: native_sdk.bind_return_path,
    native_switch.Switch: native_switch.bind_switch,
    native_bulk.Binding: native_bulk.bind,
    native_adx.Decoder: native_adx.bind,
}


@dataclass(frozen=True)
class Group:
    """One atomic batch. Omit bind for a group using any one built-in binder."""
    name: str
    revision: str
    sites: tuple
    bind: Callable[[str, tuple], str] | None = None
    # Aligned guest addresses and expected 32-bit words in the loaded image.
    literals: tuple[tuple[int, int], ...] = ()

    def binder(self):
        if self.bind is not None:
            if not callable(self.bind):
                raise ValueError(f"invalid SDK binder for {self.name!r}")
            return self.bind
        choices = {_BINDERS.get(type(site)) for site in self.sites}
        if len(choices) != 1 or None in choices:
            raise ValueError(f"expect one known SDK binder for {self.name!r}")
        return choices.pop()


@dataclass(frozen=True)
class Unit:
    """A hook may export sdk_units = {generated_unit_name: Unit(...)}.

    Names are the game ID and any explicitly registered relocation unit IDs.
    Each unit checks its own image revision and literals, even for reused PCs.
    """
    groups: tuple[Group, ...]
    revisions: Mapping[str, str]
    read32: Callable[[int], int | None] | None = None
    strict: bool = False

    def apply(self, source):
        return register(source, self.groups, self.revisions, read32=self.read32, strict=self.strict)


@dataclass(frozen=True)
class Decision:
    name: str
    sites: int
    result: str
    detail: str = ""


@dataclass(frozen=True)
class Report:
    decisions: tuple[Decision, ...]

    def totals(self):
        """Count registered translation sites, not runtime calls."""
        result = Counter()
        for decision in self.decisions:
            result[decision.result] += decision.sites
        return result

    def summary(self):
        by_reason = self.totals()
        sites = sum(by_reason.values())
        return {"sites": sites, "bound": by_reason["bound"], "disabled": by_reason["disabled"],
                "mismatch": sites - by_reason["bound"] - by_reason["disabled"]}


def binding_report(reports, *, legacy_hook):
    """One translation-wide record. Opaque legacy hooks are never counted."""
    units = {}
    aggregate = Counter()
    for name, report in reports.items():
        summary = report.summary()
        aggregate.update(summary)
        units[name] = {"totals": summary, "groups": [asdict(d) for d in report.decisions]}
    return {"version": 1, "legacy_hook": legacy_hook, "units": units, "totals": dict(aggregate)}


def _targets(site):
    # Count an ADX decoder as one registration, but reserve both emitted bodies.
    if isinstance(site, native_adx.Decoder):
        yield site.entry, False, site.resume_digest
        yield site.entry, True, site.fp0_digest
    elif isinstance(site, native_sdk.ReturnCall):
        yield site.pc, False, site.digest
    else:
        yield site.entry, getattr(site, "fp0", False), site.digest
        if isinstance(site, native_sdk.Leaf) and site.projection is not None:
            yield site.entry, False, site.projection.resume_digest


def register(source, groups, revisions, *, read32=None, strict=False):
    """Bind each group atomically to a translation unit; return (text, report).

    revisions contains the independently identified SDK revisions for this
    image. An omitted key explicitly disables the group. read32 must return
    None on an unmapped address, not a fabricated zero. Use a strict binder
    (raise ValueError on any mismatch) and keep independent groups disjoint.
    """
    groups = tuple(groups)
    binders, claimed = {}, {}
    for g in groups:
        if (not isinstance(g.name, str) or not g.name or g.name in binders or
                not isinstance(g.revision, str) or not g.revision or not g.sites):
            raise ValueError(f"invalid or duplicate SDK group {g.name!r}")
        binders[g.name] = g.binder()
        for site in g.sites:
            for pc, fp0, digest in _targets(site):
                if (type(pc) is not int or not 0 < pc <= 0xffffffff or pc & 1 or
                        type(fp0) is not bool or not isinstance(digest, str) or
                        not re.fullmatch("[0-9a-f]{64}", digest)):
                    raise ValueError(f"invalid SDK site in {g.name!r}")
                # native_sdk.bind may observe the same body it replaces, but
                # both edits must commit together against the very same digest.
                roles = claimed.setdefault((pc, fp0), {})
                role = isinstance(site, native_sdk.Request)
                if role in roles or (roles and roles[not role] != (g.name, digest)):
                    raise ValueError(f"duplicate SDK site {pc:#010x}")
                roles[role] = g.name, digest
        for address, word in g.literals:
            if not (0 <= address <= 0xfffffffc and address % 4 == 0 and 0 <= word <= 0xffffffff):
                raise ValueError(f"invalid SDK literal in {g.name}")
    decisions = []
    for g in groups:
        reason, detail = "bound", ""
        if g.name not in revisions:
            reason = "disabled"
        elif revisions[g.name] != g.revision:
            reason, detail = "revision", f"expected {g.revision}"
        else:
            for address, word in g.literals:
                if read32 is None or read32(address) != word:
                    reason, detail = "literal", f"unverified word at {address:#010x}"
                    break
            if reason == "bound":
                try:
                    bind = binders[g.name]
                    # Their standalone APIs can retain a successful subset.
                    # Inside the registry every failure rejects the whole group.
                    if bind is native_sdk.bind or bind is native_adx.bind:
                        candidate = bind(source, g.sites, strict=True)
                    else:
                        candidate = bind(source, g.sites)
                    if not isinstance(candidate, str) or not candidate:
                        raise ValueError("empty or invalid translation")
                    if candidate == source:
                        raise ValueError("no sites bound")
                except ValueError as exc:
                    reason, detail = "translation", str(exc)
                else:
                    source = candidate
        if strict and reason not in {"bound", "disabled"}:
            raise ValueError(f"SDK {g.name} {reason} mismatch: {detail}")
        decisions.append(Decision(g.name, len(g.sites), reason, detail))
    return source, Report(tuple(decisions))
