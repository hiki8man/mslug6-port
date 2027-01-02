"""P3-G: identify delayed action entry and consumers of animation completion.

The addresses used as roots below are shared animation APIs. Infer task
transitions from the translated code, including functions named by symbols.
"""
import re
from collections import Counter

_HEADER = re.compile(r'^// (\w+): guest 0x(8c[0-9a-f]{6})\.\.', re.M)
_CALL = re.compile(r'        c\.pc = (0x8c[0-9a-f]+)u; (\w+)\(c, m\);')
_SET = re.compile(
    r'    c\.r\[(\d+)\] = 0x(8c[0-9a-f]{6})u;\n'
    r'    // 0x8c[0-9a-f]+: mov\.l r\1,@\(8,r(\d+)\)\n'
    r'    m\.write32\(c\.r\[\3\] \+ 8u, c\.r\[\1\]\);')
_TEST = re.compile(
    r'\n    \}\nL_8c[0-9a-f]+:;\n    // 0x8c[0-9a-f]+: tst r0,r0\n'
    r'    c\.t = \(c\.r\[0\] & c\.r\[0\]\) == 0;\n'
    r'    // 0x8c[0-9a-f]+: b[tf] ')
_EXIT = re.compile(
    r'^(L_8c[0-9a-f]+):;?\n(?:    // block [^\n]+\n)?'
    r'    // 0x8c[0-9a-f]+: add #\d+,r15\n[^\n]+\n'
    r'    // 0x8c[0-9a-f]+: lds\.l @r15\+,pr\n[^\n]+\n'
    r'    // 0x8c[0-9a-f]+: rts\n', re.M)
_PLAY = 'fn_8c078f0e'
_START = 'fn_8c078e78'


def _forwards_result(body, calls):
    if calls != [_PLAY]:
        return False
    before, after = body.split(_PLAY + '(c, m);')
    # Context wrappers save VM parameter registers, call the shared task VM,
    # copy parameters back, and return the original animation status.
    return ('0x8c3fc130u' in before and '0x8c3fc130u' in after
            and re.search(r'// 0x\w+: mov\.l r0,@\(4,r15\)', after)
            and re.search(r': mov\.l @\(4,r15\),r0\n[^\n]+\n    // [^:]+: add #', after))


def _prefix(body, vm):
    # Only a straight-line update shared by both actions can be repeated on
    # the extra pass. Do not replay decisions, events or the old animation.
    prefix = body[:vm.start()]
    if re.search(r': (?:bt|bf|bra|jmp|rts)[ /\n]|call_indirect\(', prefix):
        return None
    if any('m.write' in line and 'c.r[15]' not in line for line in prefix.splitlines()):
        return None
    # motion_only uses the R4 passed to the VM. It must have been reloaded
    # from the slot where this callback saved its incoming task pointer.
    loads = [line.strip() for line in prefix.splitlines() if 'c.r[4] =' in line]
    if not loads:
        return None
    saved = re.fullmatch(r'c\.r\[4\] = m\.read32\((c\.r\[15\](?: \+ \d+u)?)\);', loads[-1])
    first_call = _CALL.search(prefix)
    if not saved or not first_call or f'm.write32({saved[1]}, c.r[4]);' not in prefix[:first_call.start()]:
        return None
    exits = list(_EXIT.finditer(body, vm.end()))
    if len(exits) != 1 or body.count(': rts\n') != 1:
        return None
    return exits[0][1]


def _transitions(body, seq, anim, setup):
    # A stores B for later dispatch. B sets the animation, then stores and
    # immediately invokes C. A and C must share the same update through the
    # animation call. Calls made directly by A are never delayed.
    vm = next((m for m in _CALL.finditer(body) if m[2] in anim), None)
    if not vm:
        return
    chain = seq[:seq.index(vm[2])+1]
    if len(chain) < 2 or _START in chain or 'fn_8c05bb30' in chain:
        return
    exit_label = _prefix(body, vm)
    if not exit_label:
        return
    for store in _SET.finditer(body, vm.end()):
        entry = setup.get(store[2])
        if not entry:
            continue
        name, continuation = entry
        if name not in seq and continuation[:len(chain)] == chain:
            yield store, vm, exit_label


def apply(source, ns):
    headers = list(_HEADER.finditer(source))
    names = {m[2]: m[1] for m in headers}
    functions = {m[2]: (m.end(), source[m.end():headers[i+1].start()
                                       if i+1 < len(headers) else len(source)])
                 for i, m in enumerate(headers)}
    seq = {pc: [m[2] for m in _CALL.finditer(body)] for pc, (_, body) in functions.items()}
    anim = {_PLAY} | {names[pc] for pc, (_, body) in functions.items()
                      if _forwards_result(body, seq[pc])}
    setup = {}
    for pc, (_, body) in functions.items():
        if _START not in seq[pc]:
            continue
        for st in _SET.finditer(body):
            if st[2] not in names or _START + '(c, m);' not in body[:st.start()]:
                continue
            call = _CALL.search(body, st.end())
            if (call and call[2] == names[st[2]]
                    and not re.search(r': (?:b[tf]|bra|rts)[ /\n]', body[st.end():call.start()])):
                setup[pc] = names[pc], seq[st[2]]
                break

    edits = {}
    counts = Counter()
    for pc, (begin, body) in functions.items():
        if not anim.intersection(seq[pc]):
            continue
        for st, vm, label in _transitions(body, seq[pc], anim, setup):
            # Register before the guest store. Runtime checks that the write
            # changes the current task's active callback, not another object.
            edits[begin + st.start()] = (
                f"    {ns}queue_action(m, c.r[{st[3]}], 0x{pc}u, 0x{st[2]}u);\n")
            edits[begin + vm.start()] = (
                f"        if ({ns}motion_only(m, c.r[4], 0x{pc}u)) goto {label};\n")
            counts['switch'] += 1

        for vm in _CALL.finditer(body):
            if vm[2] not in anim or not _TEST.match(body, vm.end()):
                continue
            # Keep the original return label. The saved status is consumed
            # instead of running the terminal WAIT twice. Non-terminal and
            # ignored results, and direct player VM calls, remain untouched.
            at = begin + vm.start()
            args = f"m, action_task, 0x{pc}u, {vm[1]}u"
            edits[at] = edits.get(at, '') + (
                "        const auto action_task = c.r[4];\n"
                f"        if ({ns}take_completion({args})) c.r[0] = 255u;\n"
                "        else {\n    ")
            edits[begin + vm.end()] = (
                f"\n            if (c.r[0] == 255u && {ns}hold_completion({args})) c.r[0] = 0u;\n"
                "        }")
            counts['completion'] += 1
    counts['prefix'] = sum('motion_only(' in text for text in edits.values())
    expected = dict(completion=698, switch=174, prefix=131)
    if counts != expected:
        raise ValueError(f"P3-G translation changed: expected {expected}, found {dict(counts)}")
    print("P3-G action clocks:", dict(counts))
    parts = []
    last = 0
    for pos, insert in sorted(edits.items()):
        parts.extend((source[last:pos], insert))
        last = pos
    parts.append(source[last:])
    return ''.join(parts)
