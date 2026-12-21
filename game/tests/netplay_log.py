"""Check the live game records after the common two-peer rollback test."""

LOOPBACK_START = 3200
DEFAULT_DIFFICULTY = 5  # Diagnostic override only. The lobby still defaults to 4.


def add_arguments(parser):
    parser.add_argument("--difficulty", type=int, choices=range(1, 9), default=DEFAULT_DIFFICULTY)
    parser.add_argument("--blood", type=int, choices=(0, 1))


def host_args(args):
    result = ["--difficulty", str(args.difficulty)]
    if args.blood is not None:
        result += ["--blood", str(args.blood)]
    return result


def check_peers(logs, args):
    difficulty = args.difficulty
    blood = 1 if args.blood is None else args.blood
    for text in logs:
        ready = next(line for line in text.splitlines() if line.startswith("LAN ready "))
        assert f"difficulty={difficulty}" in ready.split(), ready
        assert f"blood={blood}" in ready.split(), ready
    expected = (f"mslug6 LAN rules: region=OTHER language=ENGLISH difficulty={difficulty} "
                f"blood={'on' if blood else 'off'} credits=on level=on")
    applied = []
    for text in logs:
        rules = [line for line in text.splitlines() if line.startswith("mslug6 LAN rules:")]
        for line in rules:
            print(line, flush=True)
        assert all(line == expected for line in rules), rules
        applied.append(bool(rules))
    # Short probes may end before the guest decodes its arcade records.
    assert applied[0] == applied[1], applied
    if args.start is None or args.start >= 1600:
        assert applied[0], "missing live game settings check"
    elif not applied[0]:
        print("No game settings hook observed. Checked the handshake only.")
