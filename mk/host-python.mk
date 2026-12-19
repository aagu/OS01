# Host Python for parse-time metadata helpers. Some test harnesses shadow
# `python3` on PATH with a runner probe; verify the candidate actually runs
# Python before selecting it, falling back to a known system interpreter.
# Included by both the root project config and hosttests/Makefile so nested
# host-test makes resolve the same interpreter.
HOST_PYTHON3 ?= $(shell for py in python3 /usr/bin/python3 /usr/local/bin/python3; do p=$$(command -v "$$py" 2>/dev/null) || continue; out=$$("$$p" -c 'import sys; sys.stdout.write("os01-py-ok")' 2>/dev/null) || continue; if [ "$$out" = "os01-py-ok" ]; then printf '%s\n' "$$p"; break; fi; done)
