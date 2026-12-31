"""Match SDK requests to actual TA strips offline. See docs/native-draw-trace.md."""

import argparse
import csv
import hashlib
import json
from collections import Counter, defaultdict
from dataclasses import dataclass, field
from pathlib import Path
from struct import Struct, pack, unpack

from ta_strips import canonical, parse_strips


FORMATS = ("TextureEx", "TextureHEx", "Polygon")
PROJECTED_FORMATS = ("Texture3DEx", "Texture3DHEx", "Polygon3DEx")
SDK_FORMATS = FORMATS + PROJECTED_FORMATS
TA_FORMAT = dict(zip(PROJECTED_FORMATS, FORMATS, strict=True))
PROJECTION_PATHS = ("normal", "clip", "reject")
SOURCES = ("active", "saved", "fallback", "legacy")
OUTCOMES = ("observed", "native", "declined", "disabled", "arguments",
            "budget", "source", "destination", "tracing")
WORD = Struct("<I")
RAM_MASK = (1 << 24) - 1
MAX_HINT_VERTICES = 65536
FIELDS = ("timeline", "render", "vblank", "bank", "generation", "source", "param",
          "target", "strip", "list", "header", "first", "end", "kind", "count",
          "status", "reason", "request", "site", "caller", "outcome", "route",
          "offset", "texture", "palette", "state_revision", "upload_revision",
          "pcw", "isp", "tsp", "tcw", "queue", "vertex_address", "flags",
          "header_request", "execution", "step", "mode", "palette_revision",
          "texture_revision", "last_upload_destination", "last_upload_bytes",
          "sdk_kind", "projection")
LENGTHS = {2: 1, 3: 10, 4: 3, 5: 3, 7: 0, 8: 3, 9: 1, 10: 2, 11: 2,
           12: 1, 13: 0, 14: 10, 15: 1}
REQUEST_WORDS = (4, 4, 5, 6, 5, 7, 3)
REQUEST_NAMES = ("Texture", "Palette", "RenderState", "Upload", "Begin", "Draw", "End")


def raw_events(stream):
    if stream.read(8) != b"AW3B0001":
        raise ValueError("expected AW3B0001")
    while True:
        header = stream.read(4)
        if len(header) != 4:
            raise ValueError("truncated trace (missing Finish)")
        head, = WORD.unpack(header)
        n, tag = head >> 8, head & 255
        if not (tag == 1 and n >= 3 or tag == 6 and n >= 5 or tag == 12 and n == 3
                or tag == 16 and n >= 3 or tag == 17 and n >= 2 or LENGTHS.get(tag) == n):
            raise ValueError(f"invalid event {tag} length {n}")
        payload = stream.read(n * 4)
        if len(payload) != 4 * n:
            raise ValueError("truncated trace payload")
        if tag == 16:
            _, count, path = unpack("<III", payload[:12])
            if path >= len(PROJECTION_PATHS) or n != (3 if path == 2 else 3 + 7 * count):
                raise ValueError("invalid projection record")
        if tag == 17:
            count, = WORD.unpack_from(payload, 4)
            if n != 2 + 8 * count:
                raise ValueError("invalid clipped output length")
        if tag == 13:
            if n or stream.read(1):
                raise ValueError("invalid trace footer")
            return
        yield tag, payload


def events(stream):
    for tag, payload in raw_events(stream):
        yield tag, unpack(f"<{len(payload) // 4}I", payload)


@dataclass(slots=True, eq=False)
class Call:
    number: int
    site: int
    caller: int
    kind: str
    context: tuple
    count: int = 0
    address: int = 0
    flags: int = 0
    vertices: tuple = ()
    projection: str = ""
    projected: tuple = ()
    clipped: tuple | None = None
    begin: object = None
    queue: int = 0
    expected: int = 0
    emitted: int = 0
    outcome: str = ""
    result: str = "unmatched"
    invalid: bool = False

    def origin(self):
        # Clipping away one vertex can make the total burst count equal to
        # the *input* vertex count. The 3D draw still owns its own header.
        return self.begin if self.clipped is None and self.expected == self.count else self

    def ta_kind(self):
        return TA_FORMAT.get(self.kind, self.kind)

    def output_vertices(self):
        return self.projected if self.kind in TA_FORMAT else self.vertices

    def clipped_strips(self):
        """Yield (first SQ ordinal, canonical vertices) for a validated SDK output."""
        first = 1
        vertices = []
        for i in range(0, len(self.clipped), 8):
            vertices.extend(self.clipped[i + 1:i + 8])
            if self.clipped[i] == 0xf0000000:
                yield first, vertices
                first = i // 8 + 2
                vertices = []


@dataclass(slots=True)
class Bank:
    base: int
    generation: int
    packets: dict = field(default_factory=dict)
    unknown_words: int = 0


@dataclass(slots=True)
class Miss:
    first_vblank: int | None
    first_render: int | None
    first_strip: int | None
    last_vblank: int | None = None
    hits: int = 0


class DrawMissLog:
    """Only an explicit recorder miss identifies a missing site. TA evidence is separate."""

    def __init__(self):
        self.rows = {}

    def add(self, key, vblank, render=None, strip=None):
        row = self.rows.get(key)
        if row is None:
            row = self.rows[key] = Miss(vblank, render, strip)
        row.hits += 1
        row.last_vblank = vblank

    def site(self, site, kind, caller, vblank):
        self.add(("unregistered", site, REQUEST_NAMES[kind], f"0x{caller:08X}", "", ""), vblank)

    def packet(self, words, strip, reason, vblank, render, index):
        if strip.header < 0 or not strip.count or strip.kind == "Incomplete":
            return
        pcw = words[strip.header]
        if reason == "packet_format":
            packet = "Sprite" if pcw >> 29 == 5 else strip.kind
            category = "unsupported"
        elif reason == "no_origin":
            category, packet = "no_origin", strip.kind
        else:
            return
        self.add((category, "", "", "", packet, f"0x{pcw:08X}"), vblank, render, index)

    def write(self, stream, scope):
        writer = csv.writer(stream, delimiter="\t", lineterminator="\n")
        writer.writerow(("category", "site", "request", "caller_return", "packet", "pcw",
                         "hits", "first_vblank", "last_vblank", "first_render", "first_strip",
                         "scope"))
        for key, row in sorted(self.rows.items(), key=lambda item: (-item[1].hits, item[0])):
            writer.writerow((*key, row.hits, row.first_vblank, row.last_vblank,
                             row.first_render, row.first_strip, scope))


class Matcher:
    """Track guest RAM by physical burst, and TA ownership by actual list generation."""

    call_type = Call

    def __init__(self, output=None, frame=None, request=None, miss_log=None):
        self.output = output
        self.miss_log = miss_log
        self.export_frame = frame
        self.lookup = request
        self.selected = None
        self.matches = []
        self.timeline = self.serial = self.generation = self.ordinal = 0
        self.execution = 0
        self.draws = defaultdict(Counter)
        self.strips = defaultdict(Counter)
        self.reasons = Counter()
        self.renders = Counter()
        self.paths = Counter()
        self.outcomes = defaultdict(Counter)
        self.projections = defaultdict(Counter)
        self.projection_digest = hashlib.sha256()
        self.clip_outputs = Counter()
        self.clip_digest = hashlib.sha256()
        self.events = Counter()
        self.digest = hashlib.sha256()
        self.stack = []
        self.reset()

    def new_bank(self, base, unknown=0):
        self.generation += 1
        return Bank(base, self.generation, unknown_words=unknown)

    def reset(self, base=0, unknown=0):
        self.timeline += 1
        self.vblank = None
        self.gap = False
        self.step = self.mode = None
        self.bank = self.new_bank(base, unknown)
        self.saved = {}
        self.ram = {}
        self.stack.clear()
        self.batch = self.writer = None
        self.clear_context()
        self.candidates = defaultdict(set)
        self.hint_vertices = 0
        self.hints_suppressed = False

    def clear_context(self):
        self.texture = self.palette = None
        self.states = {}
        self.upload = (None, None)
        self.palette_version = self.texture_version = 0
        self.state_version = self.upload_version = 0

    def hint(self, call):
        # Hints expire after one render. An overflow suppresses all hints
        # because a partial index can falsely suggest unique geometry.
        if not self.hints_suppressed:
            self.hint_vertices += call.count
            if self.hint_vertices <= MAX_HINT_VERTICES:
                self.candidates[call.ta_kind(), call.output_vertices()].add(call)
            else:
                self.candidates.clear()
                self.hints_suppressed = True

    def request(self, args):
        self.ordinal += 1
        site, kind, caller, *fields = args
        if kind >= len(REQUEST_WORDS) or (len(args) != REQUEST_WORDS[kind] and
                                         not (kind == 5 and len(args) >= 7)):
            raise ValueError(f"invalid SDK request {kind} length {len(args)}")
        self.writer = None
        current = None
        if kind == 0:
            self.texture, = fields
            self.texture_version = self.ordinal
        elif kind == 1:
            self.palette, = fields
            self.palette_version = self.ordinal
        elif kind == 2:
            if self.lookup:
                self.states[fields[0]] = fields[1]
            self.state_version = self.ordinal
        elif kind == 3:
            # An upload is an invalidation hint, never proof of texture identity.
            self.upload = tuple(fields[1:])
            self.upload_version = self.ordinal
        elif kind == 6:
            self.batch = None
        elif kind in (4, 5):
            fmt = SDK_FORMATS[fields[0]] if fields[0] < len(SDK_FORMATS) else "Unsupported"
            context = (self.texture, self.palette, self.state_version, self.upload_version,
                       self.palette_version, self.texture_version, *self.upload)
            current = self.call_type(self.ordinal, site, caller, fmt, context)
            if kind == 4:
                current.flags = fields[1]
                self.batch = current
            else:
                current.begin = self.batch
                current.count, current.address, current.flags = fields[1:4]
                current.vertices = tuple(fields[4:])
                if fmt == "Unsupported":
                    current.result = "unsupported"
                elif current.count < 3 or len(current.vertices) != current.count * 7:
                    current.result = "incomplete"
                elif fmt in FORMATS:
                    # Object-space coordinates are never valid TA candidates.
                    self.hint(current)
                self.draws[fmt][current.result] += 1
                if self.lookup == self.ordinal:
                    self.selected = current
                    self.selected_states = self.states.copy()
        else:
            raise ValueError(f"unknown SDK kind {kind}")
        self.stack.append(current)

    def destination(self, queue, bursts):
        self.writer = self.stack[-1] if self.stack else None
        if not self.writer:
            return
        call = self.writer
        call.queue, call.expected = queue, bursts
        if (queue & 0xfc00001f != 0xe0000000 or bursts > (0xe4000000 - queue) // 32
                or bursts not in (call.count, call.count + 1) or not bursts):
            call.invalid = True
            self.writer = None

    def project(self, args):
        queue, count, path = args[:3]
        call = self.writer
        # An AOT fallback can run after the native outcome. Bind it to the
        # reviewed whole-call cursor, never to a prior request by content.
        if not call or call.kind not in TA_FORMAT:
            raise ValueError("projection without a 3D destination")
        if (call.projection or queue != call.queue or count != call.count
                or call.expected != count + 1 or call.emitted > (0 if path == 2 else 1)):
            raise ValueError("projection does not match the pending 3D draw")
        call.projection = PROJECTION_PATHS[path]
        self.projections[call.kind][call.projection] += 1
        self.projection_digest.update(pack(f"<{len(args)}I", *args))
        if path == 2:
            self.mark(call, "rejected")
            self.writer = None
            return
        call.projected = args[3:]
        # Transformation changes XYZ. The upload into the scratch buffer
        # must preserve UV and both packed colors in the original order.
        if (call.result == "incomplete" or any(call.vertices[i:i+4] != call.projected[i:i+4]
                                               for i in range(3, len(call.projected), 7))):
            self.mark(call, "incomplete")
            call.invalid = True
        elif path == 0:
            self.hint(call)

    def clipped(self, args):
        queue, count = args[:2]
        call = self.writer
        if (not call or call.projection != "clip" or call.clipped is not None
                or call.queue != queue or call.emitted != 1
                or call.count < 3 or count > 4 * (call.count - 2)
                or count + 1 > (0xe4000000 - queue) // 32):
            raise ValueError("clipped output does not match the pending 3D header")
        # The SDK emits markers independently of the real SQ writes. Reject
        # invalid topology before creating any candidate commands.
        length = strips = 0
        kind = call.ta_kind()
        for i in range(2, len(args), 8):
            if ((kind == "Polygon" and (args[i + 4] or args[i + 5]))
                    or (kind != "TextureHEx" and args[i + 7])):
                raise ValueError("noncanonical clipped attributes")
            length += 1
            if args[i] == 0xf0000000 and length >= 3:
                length = 0
                strips += 1
            elif args[i] != 0xe0000000:
                raise ValueError("invalid clipped strip marker or length")
        if strips > call.count - 2:
            raise ValueError("more clipped strips than source triangles")
        if length:
            raise ValueError("unterminated clipped strip")
        call.clipped = args[2:]
        call.expected = count + 1
        if not count:
            self.writer = None
        self.clip_outputs.update(draws=1, empty=int(not count), vertices=count, strips=strips)
        self.clip_digest.update(pack(f"<{len(args)}I", *args))

    def store(self, args, direct):
        offset, queue, *data = args
        if not direct:
            self.ram.pop(offset, None)
        call = self.writer
        if not call or queue != call.queue + call.emitted * 32:
            return
        # No address guess across a second SDK request. A fallback may emit after
        # its decision but must still write the exact reviewed sequence of PREFs.
        packet = (call, call.emitted, tuple(data), None if direct else offset)
        if direct:
            self.bank.packets[offset] = packet
        else:
            self.ram[offset] = packet
        call.emitted += 1
        if call.emitted == call.expected:
            self.writer = None

    def dma(self, first, address, count):
        if first % 8 or address % 32 or count > 0x200000:
            raise ValueError("invalid DMA range")
        for index in range(count):
            src = address + index * 32
            if src >> 26 != 3:
                break
            # Consume a version only once. A subsequent DMA of the same addresses
            # without another observed PREF is not independent proof of origin.
            packet = self.ram.pop(src & RAM_MASK, None)
            if packet is not None:
                self.bank.packets[first + index * 8] = packet

    def transition(self, base, mode, size):
        if mode == 0 and size:
            self.saved[self.bank.base] = self.bank
        self.bank = self.new_bank(self.bank.base if mode == 1 else base)

    def take(self, base, source):
        if source == 1:
            return self.saved.pop(base, None)
        bank = self.bank
        if source == 0:
            self.saved.pop(base, None)
        if source != 3:
            self.bank = self.new_bank(bank.base)
        if bank.base != base:
            return None
        return bank

    def mark(self, call, status):
        if not call.count or call.result == "confirmed" or call.result == status:
            return
        if status != "confirmed" and call.result in ("incomplete", "unsupported"):
            return
        stats = self.draws[call.kind]
        stats[call.result] -= 1
        stats[status] += 1
        call.result = status
        if status == "confirmed":
            key = (call.ta_kind(), call.output_vertices())
            pending = self.candidates.get(key)
            if pending:
                pending.discard(call)
                if not pending:
                    del self.candidates[key]

    @staticmethod
    def check_clip(bank, words, header, draw):
        # Check the entire output before confirming even its first strip.
        # Clipping can create multiple strips and a later one may be corrupt.
        if draw.emitted != draw.expected:
            return "short_write"
        end = header + draw.expected * 8
        if end > len(words) or (end < len(words) and words[end] >> 29 == 7):
            return "clip_topology"
        kind = draw.ta_kind()
        for ordinal in range(1, draw.expected):
            pos = header + 8 * ordinal
            src = bank.packets.get(pos)
            if not src or src[0] is not draw or src[1] != ordinal:
                return "mixed_writers"
            expected = draw.clipped[pos - header - 8:pos - header]
            for packet, reason in ((src[2], "vertex_mismatch"),
                                   (words[pos:pos + 8], "changed_packet")):
                if (packet[:4] != expected[:4] or packet[6] != expected[6]
                        or (kind != "Polygon" and packet[4:6] != expected[4:6])
                        or (kind == "TextureHEx" and packet[7] != expected[7])):
                    return reason
        return None

    def classify(self, bank, words, strip):
        if strip.kind not in FORMATS:
            return strip.kind.lower(), "packet_format", None
        if bank is None or strip.header < bank.unknown_words:
            return "incomplete", "missing_history", None
        head = bank.packets.get(strip.header)
        lanes = 3 if strip.kind == "Polygon" else 4
        if head and head[0].projection == "clip":
            draw = head[0]
            if (head[1] or draw.invalid or not draw.outcome or draw.ta_kind() != strip.kind
                    or head[2][:lanes] != words[strip.header:strip.header + lanes]):
                return "incomplete", "clip_header", None
            if not strip.count:
                if draw.clipped:
                    return "incomplete", "clip_output_missing", None
                if draw.emitted != 1:
                    # At the end of a list the next consecutive PREF can be
                    # its terminator. Require the entire burst in both SQ
                    # and TA, including the otherwise unused trailing words.
                    end = bank.packets.get(strip.first)
                    offset = None if head[3] is None else head[3] + 32
                    if (draw.emitted != 2 or strip.first != strip.header + 8
                            or not end or end[0] is not draw or end[1] != 1 or end[3] != offset
                            or end[2][0] != 0 or end[2] != words[strip.first:strip.first + 8]):
                        return "incomplete", "clip_output_missing", None
                self.mark(draw, "header_only")
                return "header_only", "clip_empty_eol" if draw.emitted == 2 else "clip_empty", draw
            if draw.clipped is not None:
                if strip.header not in self.clip_checks:
                    self.clip_checks[strip.header] = self.check_clip(bank, words, strip.header, draw)
                problem = self.clip_checks[strip.header]
                if problem:
                    return "unmatched", problem, None
                if strip.end > strip.header + 8 * draw.expected:
                    return "unmatched", "clip_topology", None
                self.mark(draw, "confirmed")
                packet = bank.packets[strip.first]
                return "confirmed", "sq_direct" if packet[3] is None else "sq_dma", draw
            # Older traces have no SDK snapshot of the intersection vertices.
            self.mark(draw, "clipped")
            return "clipped", "clip_geometry", draw
        if not strip.count:
            return "unmatched", "empty_header", None
        vertices = canonical(words, strip)
        packet = bank.packets.get(strip.first)
        if not packet:
            if self.hints_suppressed:
                return "unmatched", "hint_limit", None
            # A hint is not a reusable mapping. Never reinterpret an earlier
            # unmatched draw just because another list has the same geometry.
            candidates = self.candidates.pop((strip.kind, vertices), ())
            if not candidates:
                return "unmatched", "no_origin", None
            status = "content_only" if len(candidates) == 1 else "ambiguous"
            for possible in candidates:
                self.mark(possible, status)
            return status, "no_origin", None
        draw = packet[0]
        origin = draw.origin()
        if draw.kind in TA_FORMAT and draw.projection != "normal":
            self.mark(draw, "incomplete")
            return "incomplete", "missing_projection", None
        if draw.result in ("unsupported", "incomplete") or not head or not origin:
            self.mark(draw, "incomplete")
            return "incomplete", "missing_header_or_snapshot", None
        if head[0] is not origin or head[1] != 0 or origin.ta_kind() != strip.kind:
            return "unmatched", "header_owner", None
        if origin.invalid or draw.invalid or not origin.outcome or not draw.outcome:
            return "incomplete", "unfinished", None
        if head[2][:lanes] != words[strip.header:strip.header + lanes]:
            return "unmatched", "changed_state", None
        if (draw.ta_kind() != strip.kind or draw.count != strip.count
                or draw.output_vertices() != vertices
                or strip.end - strip.first != 8 * strip.count):
            return "unmatched", "vertex_mismatch", None
        if draw.emitted != draw.expected or origin.emitted != origin.expected:
            return "incomplete", "short_write", None
        for j in range(strip.count):
            pos = strip.first + j * 8
            src = bank.packets.get(pos)
            if not src or src[0] is not draw or src[1] != j + (origin is draw):
                return "unmatched", "mixed_writers", None
            # Polygon leaves UV behind, and only HEx writes a second color.
            flushed = src[2]
            if (flushed[:4] != words[pos:pos + 4] or flushed[6] != words[pos + 6]
                    or (strip.kind != "Polygon" and flushed[4:6] != words[pos + 4:pos + 6])
                    or (strip.kind == "TextureHEx" and flushed[7] != words[pos + 7])):
                return "unmatched", "changed_packet", None
        self.mark(draw, "confirmed")
        return "confirmed", "sq_direct" if packet[3] is None else "sq_dma", draw

    def render(self, args):
        frame, base, target, param, source = args[:5]
        if source >= len(SOURCES):
            raise ValueError(f"invalid TA source {source}")
        words = args[5:]
        bank = self.take(base, source)
        self.clip_checks = {}
        self.serial += 1
        self.renders[SOURCES[source]] += 1
        i = -1
        for strip in parse_strips(words, include_empty=True):
            # Empty list setup is not a strip and must not shift strip IDs.
            if strip.count == 0 and strip.kind in FORMATS:
                status, reason, call = self.classify(bank, words, strip)
                if call and call.number == self.lookup:
                    self.matches.append(dict(timeline=self.timeline, render=self.serial, vblank=frame,
                                             strip=None, header=strip.header, reason=reason))
                continue
            i += 1
            status, reason, call = self.classify(bank, words, strip)
            if self.miss_log and status != "confirmed":
                self.miss_log.packet(words, strip, reason, frame, self.serial, i)
            self.strips[strip.kind][status] += 1
            self.reasons[reason] += 1
            if status == "confirmed":
                self.paths[call.outcome] += 1
            number = call.number if call else 0
            if call and number == self.lookup:
                self.matches.append(dict(timeline=self.timeline, render=self.serial, vblank=frame,
                                         strip=i, header=strip.header, first=strip.first, end=strip.end,
                                         reason=reason, header_words=words[strip.header:strip.header + 4]))
            self.digest.update(f"{self.timeline}/{self.serial}/{i}/{number}/{status}\n".encode())
            if self.output and self.export_frame in (None, frame):
                header = words[strip.header:strip.header + 4] if strip.header >= 0 else ()
                packet = bank.packets.get(strip.first) if bank else None
                context = call.origin().context if call else (None,) * 8
                self.output((self.timeline, self.serial, frame, base, bank.generation if bank else 0,
                             SOURCES[source], param, target, i, strip.list_type, strip.header,
                             strip.first, strip.end, strip.kind, strip.count, status, reason,
                             number, call.site if call else None, call.caller if call else None,
                             call.outcome if call else None, "segmented" if call and call.origin()
                             is not call else "whole" if call else None, packet[3] if packet else None,
                             *context[:4],
                             *(hex(x) for x in header), call.queue if call else None,
                             call.address if call else None, call.flags if call else None,
                             call.origin().number if call else None, self.execution,
                             self.step, self.mode, *context[4:], call.kind if call else None,
                             call.projection if call else None))
        # RAM and saved-list provenance survive until actual consumption.
        # Only unproven content hints expire at this boundary.
        self.candidates.clear()
        self.hint_vertices = 0
        self.hints_suppressed = False

    def consume(self, tag, args):
        self.events[tag] += 1
        if tag == 1:
            self.gap = False
            self.request(args)
        elif tag == 2:
            if not self.stack or args[0] >= len(OUTCOMES):
                raise ValueError("orphan or invalid outcome")
            call = self.stack.pop()
            if call:
                call.outcome = OUTCOMES[args[0]]
                if call.count:
                    self.outcomes[call.kind][call.outcome] += 1
        elif tag in (3, 14):
            self.store(args, tag == 14)
        elif tag == 4:
            self.dma(*args)
        elif tag == 5:
            self.transition(*args)
        elif tag == 6:
            self.render(args)
        elif tag in (7, 8):
            self.reset(*args[:2])
        elif tag == 9:
            self.vblank, = args  # Does not end a batch or consume a list.
        elif tag == 10:
            if not self.gap:
                self.destination(*args)
        elif tag == 11:
            self.execution += 1
            self.step, self.mode = args
        elif tag == 12:
            # A one-word gap can mean overflow, including in old recordings.
            # Only the extended payload proves an observer saw an unknown site.
            if len(args) == 3:
                if args[1] >= len(REQUEST_NAMES):
                    raise ValueError("invalid unregistered SDK kind")
                if self.miss_log:
                    self.miss_log.site(*args, self.vblank)
            self.gap = True
            self.bank = self.new_bank(self.bank.base, 0xffffffff)
            self.ram.clear()
            self.saved.clear()
            self.candidates.clear()
            self.hint_vertices = 0
            self.hints_suppressed = False
            self.writer = self.batch = None
            self.clear_context()
        elif tag == 15:
            self.ram.pop(args[0], None)
        elif tag == 16:
            # The dropped entry has no matching Request or Outcome. Its
            # projection is not evidence for any surrounding SDK call.
            if not self.gap:
                self.project(args)
        elif tag == 17:
            if not self.gap:
                self.clipped(args)
        else:
            raise ValueError(f"unknown event {tag}")

    def analyze(self, stream):
        for tag, args in events(stream):
            self.consume(tag, args)
        if self.stack:
            raise ValueError("incomplete SDK call")
        result = dict(scope="all_executions" if self.events[11] else "forward",
                      events=self.events, renders=self.renders, draws=self.draws, strips=self.strips,
                      reasons=self.reasons, paths=self.paths, outcomes=self.outcomes,
                      mapping_sha256=self.digest.hexdigest())
        if self.projections:
            result.update(projections=self.projections,
                          projection_sha256=self.projection_digest.hexdigest())
        if self.clip_outputs:
            result.update(clip_outputs=self.clip_outputs, clip_output_sha256=self.clip_digest.hexdigest())
        if self.lookup is not None:
            draw = self.selected
            if not draw:
                raise ValueError(f"no Draw request {self.lookup}")
            result["request"] = dict(number=draw.number, kind=draw.kind, site=draw.site,
                                     caller=draw.caller, flags=draw.flags, count=draw.count,
                                     address=draw.address, vertices=draw.vertices, queue=draw.queue,
                                     status=draw.result, outcome=draw.outcome,
                                     states_at_draw=self.selected_states, matches=self.matches)
            if draw.kind in TA_FORMAT:
                result["request"].update(projection=draw.projection, projected=draw.projected)
            if draw.clipped is not None:
                result["request"]["clip_output"] = draw.clipped
        return result


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--csv", type=Path)
    parser.add_argument("--frame", type=int, help="only export rows for this VBlank")
    parser.add_argument("--request", type=int, help="inspect one Draw by its CSV request number")
    parser.add_argument("--json", type=Path)
    parser.add_argument("--miss-log", type=Path, help="new TSV of missing sites and TA candidates")
    opts = parser.parse_args()
    misses = DrawMissLog() if opts.miss_log else None
    if opts.miss_log and (opts.miss_log.exists() or any(
            path and path.resolve() == opts.miss_log.resolve() for path in (opts.csv, opts.json))):
        parser.error("choose a new, separate miss log path")
    with opts.trace.open("rb", buffering=1024 * 1024) as stream:
        if opts.csv:
            with opts.csv.open("w", newline="", encoding="utf-8") as f:
                writer = csv.writer(f)
                writer.writerow(FIELDS)
                result = Matcher(writer.writerow, opts.frame, opts.request, misses).analyze(stream)
        else:
            result = Matcher(request=opts.request, miss_log=misses).analyze(stream)
    if misses:
        with opts.miss_log.open("x", newline="", encoding="utf-8") as log:
            misses.write(log, result["scope"])
    summary = json.dumps(result, indent=2, sort_keys=True)
    if opts.json:
        opts.json.write_text(summary + "\n", encoding="utf-8")
    print(summary)


if __name__ == "__main__":
    main()
