"""Shared options and sender accounting for the two-process diagnostics."""


def add_network_options(parser):
    parser.add_argument("--lag-ms", type=int, default=24)
    parser.add_argument("--jitter-ms", type=int, default=0)
    parser.add_argument("--loss-pct", type=int, default=0)
    parser.add_argument("--burst-every", type=int, default=0)
    parser.add_argument("--burst-count", type=int, default=0)
    parser.add_argument("--net-seed", type=int, default=1)
    parser.add_argument("--realtime", action="store_true")


def network_options(args):
    options = ["--lag-ms", str(args.lag_ms)]
    if args.realtime:
        options.append("--realtime")
    # Omit new defaults for a compatibility run against an older executable.
    if any((args.jitter_ms, args.loss_pct, args.burst_every, args.burst_count, args.net_seed != 1)):
        options.extend(["--jitter-ms", str(args.jitter_ms), "--loss-pct", str(args.loss_pct),
                        "--burst-every", str(args.burst_every), "--burst-count", str(args.burst_count),
                        "--net-seed", str(args.net_seed)])
    return options


def check_network(peer, args):
    assert int(peer["net_seed"]) == args.net_seed
    packets = int(peer["packets"])
    assert packets > 0
    bursts = 0
    if args.burst_every and packets >= args.burst_every:
        periods, tail = divmod(packets, args.burst_every)
        bursts = (periods - 1) * args.burst_count + min(tail + 1, args.burst_count)
    assert int(peer["burst_lost"]) == bursts, peer
    assert 0 <= int(peer["net_lost"]) <= packets - bursts
    if args.loss_pct == 0:
        assert int(peer["net_lost"]) == 0
