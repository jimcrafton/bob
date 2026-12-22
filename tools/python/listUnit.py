"""Lists what a bob unit declares and the messages it sends (docs/python.md).

    python -I tools/python/listUnit.py <file.bob> [module dir ...]

The `bob` module (bob.*.pyd) must be on sys.path: set PYTHONPATH to the build's bin
folder, or pass it with --module-dir.
"""

import argparse
import sys


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("source")
    parser.add_argument("module_paths", nargs="*", help="where imports are looked up, after the source's folder")
    parser.add_argument("--module-dir", help="the folder holding bob.*.pyd")
    parser.add_argument("--sends", action="store_true", help="list every send site, with how it's compiled")
    args = parser.parse_args()
    if args.module_dir:
        sys.path.insert(0, args.module_dir)
    import bob

    unit = bob.analyze(args.source, module_paths=args.module_paths)
    print(f"{unit.kind} {unit.name}: {len(unit.classes)} classes, {len(unit.records)} records, "
          f"{len(unit.enums)} enums, {len(unit.sends)} sends")
    for diagnostic in unit.diagnostics:
        print(f"  {diagnostic}")
    for cls in unit.classes:
        traits = [name for name, on in (("protocol", cls.is_protocol), ("shareable", cls.is_shareable),
                                        ("synchronized", cls.is_synchronized)) if on]
        base = f" inherits {cls.superclass.name}" if cls.superclass else ""
        print(f"class {cls.name}{base}" + (f" [{', '.join(traits)}]" if traits else ""))
        for field in cls.fields:
            lock = f" @[{field.lock}]" if field.lock else ""
            print(f"  field{lock} {field.name}: {field.type}")
        for special in (cls.init, cls.destroy):
            if special:
                print(f"  msg {special.selector}  ({len(special.sends)} sends)")
        for message in cls.class_messages + cls.messages:
            parts = ["msg" if message.is_instance else "class msg", message.selector]
            parts += [f"{p.name}:{p.type}" for p in message.parameters]
            if message.result:
                parts.append(f"[{message.result}]")
            print(f"  {' '.join(parts)}  ({len(message.sends)} sends)")
    for message in unit.messages:
        print(f"program msg {message.selector}  ({len(message.sends)} sends)")
    if args.sends:
        for send in unit.sends:
            target = f" -> {send.target!r}" if send.target else ""
            print(f"  {send.line}:{send.column} '{send.selector}' {send.kind}{target}")
    return 0 if unit.ok else 1


if __name__ == "__main__":
    sys.exit(main())
