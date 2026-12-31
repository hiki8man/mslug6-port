"""Walk one raw PVR on_render stream in submission order, before vertex decoding."""

from collections.abc import Iterator, Sequence
from dataclasses import dataclass


@dataclass(frozen=True, slots=True)
class Strip:
    """Offsets are uint32 indices. [first, end) spans count complete vertex packets
    and any intervening commands. A truncated packet is included in the range only.
    Orphan vertices have header and list_type -1.
    """

    header: int
    first: int
    end: int
    kind: str
    list_type: int
    count: int


def _polygon_layout(pcw: int) -> tuple[int, int, str]:
    """Header and vertex sizes in words, and the comparable Ninja vertex layout."""
    # Match DisplayList::handle_header, header_is_64 and vertex_is_64. A second
    # half is payload even when its first word looks like a control word.
    volume = bool(pcw & 0x40)
    color = (pcw >> 4) & 3
    textured = bool(pcw & 8)
    offset = textured and bool(pcw & 4)
    header = 16 if color == 2 and (volume or offset) else 8
    vertex = 16 if textured and (color == 1 or volume) else 8
    # The SDK snapshots have full-width UV words and packed colors. Converting
    # UV16, intensity or floating colors here would lose the original bits.
    if volume or color or (textured and pcw & 1):
        return header, vertex, "Unsupported"
    if not textured:
        return header, vertex, "Polygon"
    return header, vertex, "TextureHEx" if offset else "TextureEx"


def parse_strips(words: Sequence[int], *, include_empty: bool = False) -> Iterator[Strip]:
    """Yield raw strips, preserving unsupported and incomplete ranges for reporting.

    An explicit end-of-strip is required for comparison. A new header or end
    of list can flush an open polygon in DisplayList, but cannot prove the SDK
    emitted its last vertex. Empty headers alone are normal list setup. When
    requested, report a complete polygon header followed by no vertices and
    an explicit list boundary as a zero-count span. A truncated stream never
    suffices to prove that a clipped draw had no output.
    """
    header = list_type = -1
    vertex_words = 8
    kind = "Incomplete"
    independent = False
    fresh = False
    i = first = end = count = 0
    size = len(words)
    while i < size:
        pcw = words[i]
        packet = pcw >> 29
        if packet in (0, 4, 5):
            if count:
                yield Strip(header, first, end, "Incomplete", list_type, count)
                count = 0
            if (include_empty and fresh and i + 8 <= size
                    and kind not in ("Incomplete", "Unsupported")):
                yield Strip(header, i, i, kind, list_type, 0)
            fresh = packet != 0
            if packet == 0:  # end of list
                header = list_type = -1
                vertex_words = 8
                kind = "Incomplete"
                independent = False
                i += 8
                continue
            header = i
            list_type = (pcw >> 24) & 7
            independent = packet == 5 or list_type in (1, 3)
            if list_type >= 5:  # DisplayList rejects this header
                header_words, vertex_words, kind = 8, 8, "Unsupported"
            elif independent:
                header_words, vertex_words, kind = 8, 16, "Unsupported"
            else:
                header_words, vertex_words, kind = _polygon_layout(pcw)
            i += header_words
            if i > size:
                yield Strip(header, size, size, "Incomplete", list_type, 0)
                return
        elif packet == 7:
            fresh = False
            if not count:
                first = i
            end = i + vertex_words
            if end > size:
                yield Strip(header, first, size, "Incomplete", list_type, count)
                return
            count += 1
            # Each sprite or modifier vertex is a whole primitive. Ordinary
            # polygons keep their header across end-of-strip boundaries.
            if independent or pcw & 0x10000000:
                result = kind if independent or count >= 3 else "Incomplete"
                yield Strip(header, first, end, result, list_type, count)
                count = 0
            i = end
        else:
            # User tile clip and object list set leave the header in force.
            # Reserved commands make the state uncertain until the next header.
            if packet not in (1, 2):
                kind = "Incomplete"
            i += 8
    if count:
        yield Strip(header, first, end, "Incomplete", list_type, count)


def canonical(words: Sequence[int], strip: Strip) -> tuple[int, ...]:
    """Return the flat sdk::Vertex words for a comparable strip from this stream."""
    if strip.kind not in ("Polygon", "TextureEx", "TextureHEx"):
        raise ValueError(f"cannot compare {strip.kind} strip")
    if not 0 <= strip.header < strip.first < strip.end <= len(words):
        raise ValueError("strip outside TA stream")
    textured = strip.kind != "Polygon"
    offset = strip.kind == "TextureHEx"
    vertices = []
    for i in range(strip.first, strip.end, 8):
        if words[i] >> 29 != 7:
            continue  # intervening clip / object list commands
        # Both Ninja emitters leave ignored SQ words unspecified. Polygon
        # skips UV and writes color to slot 6. Only HEx supplies slot 7.
        vertices.extend((words[i + 1], words[i + 2], words[i + 3],
                         words[i + 4] if textured else 0, words[i + 5] if textured else 0,
                         words[i + 6], words[i + 7] if offset else 0))
    return tuple(vertices)
