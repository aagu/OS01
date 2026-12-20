# Lightweight governance targets (no product profile/component evaluation).

DEBT_BASE ?=
DEBT_OUTPUT ?= build/debt
DEBT_PREVIOUS ?=

.PHONY: check-debt report-debt
check-debt:
	python3 $(base)/tools/debt_check.py --root $(base) $(if $(DEBT_BASE),--base $(DEBT_BASE))

report-debt:
	python3 $(base)/tools/debt_report.py --root $(base) --output $(DEBT_OUTPUT) $(if $(DEBT_PREVIOUS),--previous $(DEBT_PREVIOUS))
