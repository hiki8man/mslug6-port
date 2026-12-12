#!/usr/bin/env python3
"""Compatibility entry point. New projects use tools/prepare.py directly."""
from prepare import main


if __name__ == "__main__":
    raise SystemExit(main())
