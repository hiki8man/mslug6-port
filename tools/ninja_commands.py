"""Generate verified Ninja triangle strips from a forward AW3B0001 recording.

Use the SDK vertex snapshots, the SQ header at Begin/Draw and the submission
order established by 3B. Never infer a draw from a header without vertices.
"""

import argparse
from collections import Counter
from dataclasses import dataclass
import hashlib
import json
from pathlib import Path
from struct import Struct, pack, unpack

from match_draws import Call, FORMATS, Matcher, TA_FORMAT

HEADER = Struct("<8sIII")
STRIP = Struct("<10I")
SEQUENCE = Struct("<8sQIQI")
MAX_WORDS = 4 << 20


@dataclass(slots=True, eq=False)
class CommandCall(Call):
    material: tuple = ()
    command: bytes = b""
    clipped_commands: dict | None = None

    @staticmethod
    def encode(material, vertices):
        return (STRIP.pack(*material, 0, 0, 0, 0, 0, len(vertices) // 7)
                + pack(f"<{len(vertices)}I", *vertices))

    def prepare(self):
        # Before the first vertex burst, with no access to a TA list. A
        # segmented draw gets its material from the earlier Begin. A 3D
        # projection can arrive on either side of the header in AOT.
        if (not self.count or self.invalid or self.command or self.count < 3
                or self.ta_kind() not in FORMATS or self.result == "incomplete"
                or (self.kind in TA_FORMAT and self.projection != "normal")):
            return False
        origin = self.origin()
        if not origin or not origin.material or origin.invalid:
            return False
        vertices = self.output_vertices()
        if len(vertices) != 7 * self.count:
            return False
        self.command = self.encode(origin.material, vertices)
        return True

    def command_at(self, strip):
        if self.clipped_commands is not None:
            return self.clipped_commands.get((strip.first - strip.header) // 8)
        return self.command


class Commands(Matcher):
    call_type = CommandCall

    def __init__(self, frame, expected, groups):
        super().__init__()
        self.frame = frame
        self.expected = expected
        self.groups = groups
        self.payload = None
        self.prepared = Counter()
        self.generated = Counter()
        self.skipped = Counter()
        self.complete = 0
        self.empty = 0
        self.digest_commands = hashlib.sha256()

    def destination(self, queue, bursts):
        super().destination(queue, bursts)
        call = self.writer
        if call and bursts == call.count and call.prepare():
            self.prepared[call.kind] += 1

    def project(self, args):
        super().project(args)
        call = self.writer
        if call and call.prepare():
            self.prepared[call.kind] += 1

    def clipped(self, args):
        super().clipped(args)
        call = self.writer
        if call and not call.invalid and call.material:
            # The header was already flushed. Generate every strip before
            # observing its first SQ vertex or reading the TA submission.
            call.clipped_commands = {
                first: call.encode(call.material, vertices)
                for first, vertices in call.clipped_strips()
            }
            self.prepared[call.kind] += len(call.clipped_commands)

    def store(self, args, direct):
        call = self.writer
        header = call and not call.emitted and call.expected == call.count + 1
        super().store(args, direct)
        if header and call.emitted == 1:
            call.material = args[2:6]
            if call.prepare():
                self.prepared[call.kind] += 1

    def classify(self, bank, words, strip):
        status, reason, call = super().classify(bank, words, strip)
        if not strip.count and status == "header_only":
            self.empty += 1
        elif not strip.count and reason == "empty_header":
            pass  # List setup. There is no corresponding draw to issue.
        elif status != "confirmed":
            self.block(reason)
        elif not (command := call.command_at(strip)):
            self.block("missing_command")
        elif call.origin().material[0] & 0x30000:
            self.block("user_clip")
        else:
            # TA selects and orders candidates. It never supplies vertex
            # data or material. Display-only labels are attached here.
            offset = len(self.data)
            self.data.extend(command)
            if self.selected_draw and self.groups:
                self.data[offset + 32:offset + 36] = pack("<I", self.groups[strip.header // 8])
            self.generated[call.kind] += 1
            self.count += 1
        return status, reason, call

    def block(self, reason):
        self.skipped[reason] += 1
        self.blocked.add(reason)

    def render(self, args):
        frame = args[0]
        n = len(args) - 5
        if n > MAX_WORDS or n % 8:
            raise ValueError("invalid render length")
        self.selected_draw = frame == self.frame
        if self.selected_draw:
            if self.payload is not None:
                raise ValueError("multiple submissions in selected VBlank")
            if self.expected is not None and self.expected != args[5:]:
                raise ValueError("TA stream differs from selected sequence")
            if self.groups and len(self.groups) != n // 8:
                raise ValueError("sprite group count differs from TA packet count")
        self.data = bytearray()
        self.count = 0
        self.blocked = set()
        super().render(args)
        if self.blocked:
            if self.selected_draw:
                raise ValueError("incomplete command submission: " + ", ".join(sorted(self.blocked)))
            return
        self.complete += 1
        header = HEADER.pack(b"AWCM0001", frame, n, self.count)
        self.digest_commands.update(header)
        self.digest_commands.update(self.data)
        if self.selected_draw:
            self.payload = header + self.data


def generate(stream, frame=None, expected=None, groups=()):
    """Count all requests. Optionally return one self-contained geometry batch."""
    run = Commands(frame, expected, groups)
    run.analyze(stream)
    if any(run.events[tag] for tag in (8, 11, 12)) or run.events[7] > 1:
        raise ValueError("need one forward trace without restores, replay steps or capture gaps")
    if frame is not None and run.payload is None:
        raise ValueError("no submission in selected VBlank")
    report = dict(submissions=run.serial, complete=run.complete, prepared=run.prepared,
                  commands=run.generated,
                  skipped=run.skipped, empty_clip_headers=run.empty,
                  complete_sha256=run.digest_commands.hexdigest())
    return report, run.payload


def sequence(stream):
    # One submission only. The existing C++ reader validates the full sequence
    # including VRAM, registers and target before any command reaches the GPU.
    header = stream.read(SEQUENCE.size)
    if len(header) != SEQUENCE.size:
        raise ValueError("truncated sequence header")
    magic, frame, count, _, n = SEQUENCE.unpack(header)
    if magic != b"AWSEQ001" or count != 1 or frame > 0xFFFFFFFF or n > MAX_WORDS or n % 8:
        raise ValueError("expected one AWSEQ001 submission")
    stream.seek(0x2000, 1)
    raw = stream.read(n * 4)
    if len(raw) != n * 4:
        raise ValueError("truncated TA data")
    return frame, unpack(f"<{n}I", raw)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--sequence", type=Path)
    parser.add_argument("--groups", type=Path, help="optional matching per-packet .ta.sprites")
    parser.add_argument("--out", type=Path, help="new .awcm file for the selected sequence")
    args = parser.parse_args()
    if bool(args.sequence) != bool(args.out) or (args.groups and not args.sequence):
        parser.error("use --sequence FILE [--groups FILE] --out FILE together")
    frame, expected, groups = None, None, ()
    try:
        if args.sequence:
            with args.sequence.open("rb") as file:
                frame, expected = sequence(file)
            if args.groups and args.groups.stat().st_size:
                if args.groups.stat().st_size != len(expected) // 2:
                    raise ValueError("incorrect size for sprite metadata")
                groups = unpack(f"<{len(expected) // 8}I", args.groups.read_bytes())
        with args.trace.open("rb", buffering=1024 * 1024) as trace:
            report, payload = generate(trace, frame, expected, groups)
        if payload is not None:
            with args.out.open("xb") as out:
                out.write(payload)
            report.update(vblank=frame, exported=HEADER.unpack_from(payload)[3])
        print(json.dumps(report, indent=2))
    except (ValueError, OSError) as error:
        parser.error(str(error))


if __name__ == "__main__":
    main()
