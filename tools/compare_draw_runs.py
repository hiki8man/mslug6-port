"""Compare confirmed TA order in a trace of complete, explicitly delimited replay runs."""

import argparse
import hashlib
import json
from pathlib import Path
from struct import pack, unpack

from match_draws import raw_events


def executions(stream):
    """Keep every submission in its original order. Never assign boot work to a step."""
    current = None
    restored = started = False
    for tag, data in raw_events(stream):
        if tag in (7, 8, 11):
            if current is not None:
                yield current
                current = None
            if tag == 11:
                step, mode = unpack("<II", data)
                if mode not in (0, 1):
                    raise ValueError("cannot reconstruct the TA output of a reused step")
                current = (step, mode, restored, [], [])
                started, restored = True, False
            elif tag == 8:
                restored = True
            elif started:
                raise ValueError("reset inside replay trace")
        elif tag == 12:
            raise ValueError("gap in trace")
        elif tag in (6, 9):
            if current is None:
                if started:
                    raise ValueError("render or VBlank outside replay step")
            elif tag == 6:
                current[4].append(hashlib.sha256(data).digest())
            else:
                current[3].append(unpack("<I", data)[0])
    if current is not None:
        yield current


def compare(stream, lengths, confirmed):
    """Run lengths count Step events, including previews and later-corrected work.

    Replaying step zero and starting another test look identical on the wire.
    The harness must delimit runs and supply the confirmed length. No protocol
    confirmation is inferred from wall time, request counts or frame numbers.
    """
    if confirmed < 1 or len(lengths) < 2 or any(n < confirmed for n in lengths):
        raise ValueError("need at least two complete runs")
    it = executions(stream)
    reference = None
    discarded = previews = 0
    for run, length in enumerate(lengths, 1):
        timeline = []
        for _ in range(length):
            record = next(it, None)
            if record is None:
                raise ValueError(f"run {run} is truncated")
            step, mode, restored, vblanks, renders = record
            if mode == 1:
                previews += 1
                continue
            if step > len(timeline) or (step < len(timeline) and not restored):
                raise ValueError(f"run {run} invalid replay at step {step}")
            if len(vblanks) != 1:
                raise ValueError(f"run {run} step {step} requires one VBlank")
            discarded += len(timeline) - step
            del timeline[step:]
            timeline.append((vblanks[0], renders))
        if len(timeline) != confirmed:
            raise ValueError(f"run {run} ended after {len(timeline)} steps, expected {confirmed}")
        if reference is None:
            reference = timeline
        for i, (step, other) in enumerate(zip(timeline, reference, strict=True)):
            if step != other:
                raise ValueError(f"run {run} differs from run 1 at step {i}")
    if next(it, None) is not None:
        raise ValueError("unaccounted replay steps")
    order = hashlib.sha256()
    for frame, renders in reference:
        order.update(pack("<II", frame, len(renders)))
        for render in renders:
            order.update(render)
    return dict(runs=len(lengths), confirmed_steps=confirmed, discarded_steps=discarded,
                previews=previews, confirmed_renders=sum(len(r) for _, r in reference),
                order_sha256=order.hexdigest())


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("trace", type=Path)
    parser.add_argument("--confirmed", type=int, required=True, help="final steps per run")
    parser.add_argument("--lengths", type=int, nargs="+", required=True, help="Step events per run")
    opts = parser.parse_args()
    with opts.trace.open("rb", buffering=1 << 20) as stream:
        print(json.dumps(compare(stream, opts.lengths, opts.confirmed), indent=2))
