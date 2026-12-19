#!/usr/bin/env python3
"""w3gru.py - compatibility name for the W3GR reference module.

The implementation lives in `w3gr.py` (container, quantisation, fixed-point forward and golden
vectors). The Companion AI 2.0 specification lists `w3gru.py`, so this module re-exports the same
API and CLI for scripts that use that name.
"""
import sys
from w3gr import *  # noqa: F401,F403
from w3gr import main

if __name__ == "__main__":
    sys.exit(main(sys.argv))
